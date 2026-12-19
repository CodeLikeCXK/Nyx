#include "ToasterSoftwareVtSystem.h"
#include "Shaders/Common/BindlessIndices.h.slang"
#include "CommandContext.h"
#include "CommandListManager.h"
#include "DeviceCaps.h"
#include "GraphicsCommon.h"
#include "GraphicsCore.h"
#include "Model.h"
#include "Renderer.h"
#include "Utility.h"
#include <algorithm>
#include <cstring>
#include <intrin.h>

namespace TextureStreaming
{
    namespace
    {
        uint32_t AlignUpU32(uint32_t value, uint32_t alignment)
        {
            return (value + alignment - 1u) & ~(alignment - 1u);
        }

        uint64_t ComputeTileUploadSliceBytes(const Graphics::NyxVtTextureDesc& desc)
        {
            const uint32_t blocksX = std::max(1u, (desc.TileWidthTexels + 3u) / 4u);
            const uint32_t blocksY = std::max(1u, (desc.TileHeightTexels + 3u) / 4u);
            // Both BC6H_UF16 and BC7_UNORM are 16 bytes per 4x4 block.
            const uint32_t rowPitch = AlignUpU32(blocksX * 16u, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
            const uint32_t singleLayerBytes = AlignUpU32(rowPitch * blocksY, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
            return static_cast<uint64_t>(singleLayerBytes);
        }
    }

    void ToasterSoftwareVtSystem::EnsureFeedbackResources()
    {
        if (m_Feedback.Initialized || Graphics::g_Device == nullptr)
            return;

        m_Feedback.SwFeedbackMaskUAV.Create(
            L"ToasterSwVtFeedbackMaskUAV",
            m_Feedback.MaxFeedbackWords,
            sizeof(uint32_t),
            nullptr);

        for (uint32_t i = 0u; i < SoftwareFeedbackReadback::kMaxSlots; ++i)
        {
            m_Feedback.ReadbackRing[i].Create(
                L"ToasterSwVtFeedbackReadback",
                m_Feedback.MaxFeedbackWords,
                sizeof(uint32_t));
            m_Feedback.FenceValues[i] = 0ull;
        }

        m_ZeroFeedbackUpload.Create(
            L"ToasterSwVtZeroFeedbackUpload",
            static_cast<size_t>(m_Feedback.MaxFeedbackWords) * sizeof(uint32_t));
        if (void* mapped = m_ZeroFeedbackUpload.Map())
        {
            std::memset(mapped, 0, static_cast<size_t>(m_Feedback.MaxFeedbackWords) * sizeof(uint32_t));
            m_ZeroFeedbackUpload.Unmap();
        }

        if (Renderer::s_TextureHeap.GetHeapPointer() != nullptr)
        {
            Renderer::SetBindlessResourceDescriptor(
                UAV_SW_VT_FEEDBACK,
                m_Feedback.SwFeedbackMaskUAV.GetUAV());
        }

        m_Feedback.WriteSlot = 0u;
        m_Feedback.Initialized = true;
    }

    void ToasterSoftwareVtSystem::Initialize(const Model& model, const Graphics::DeviceCaps& caps)
    {
        (void)model;
        (void)caps;
        EnsureFeedbackResources();
        m_Initialized = true;
    }

    void ToasterSoftwareVtSystem::ReleaseVlmGpuResources()
    {
        m_VlmPhysPool0.Destroy();
        m_VlmPhysPool1.Destroy();
        m_VlmPageTable.Destroy();

        for (uint32_t i = 0u; i < SoftwareFeedbackReadback::kMaxSlots; ++i)
        {
            m_TileUploadRing[i].Destroy();
            m_PageTableUploadRing[i].Destroy();
            m_UploadFenceValues[i] = 0ull;
        }

        m_PoolSlots.fill(VlmPoolSlot{});
        m_PageTableMips.clear();
        m_PendingTileQueue.clear();
        m_MipBaseTileOffset.clear();
        m_TotalStreamableTiles = 0u;
        m_VlmVirtualWidth = 0u;
        m_VlmVirtualHeight = 0u;
        m_VlmFirstTailMip = 0u;
        m_VlmPageTableMips = 0u;
        m_ResidentVlmTiles = 0u;
        m_VlmPoolBytes = 0u;
        m_PageTableDirty = false;
        m_VlmActive = false;
        m_VlmContainer.reset();

        if (Graphics::g_Device != nullptr && Renderer::s_TextureHeap.GetHeapPointer() != nullptr)
        {
            Renderer::SetBindlessResourceDescriptor(SRV_VLM_PHYS_POOL0, Graphics::GetDefaultTexture(Graphics::kBlackOpaque2D));
            Renderer::SetBindlessResourceDescriptor(SRV_VLM_PHYS_POOL1, Graphics::GetDefaultTexture(Graphics::kWhiteOpaque2D));
            Renderer::SetBindlessResourceDescriptor(SRV_VLM_PAGE_TABLE, Graphics::GetDefaultTexture(Graphics::kBlackOpaque2D));
        }
    }

    void ToasterSoftwareVtSystem::Shutdown()
    {
        ReleaseVlmGpuResources();
        m_PageTable.PageTableR16G16.Destroy();
        m_PageTable.Initialized = false;

        m_Feedback.SwFeedbackMaskUAV.Destroy();
        for (uint32_t i = 0u; i < SoftwareFeedbackReadback::kMaxSlots; ++i)
        {
            m_Feedback.ReadbackRing[i].Destroy();
            m_Feedback.FenceValues[i] = 0ull;
        }
        m_ZeroFeedbackUpload.Destroy();
        m_Feedback.Initialized = false;
        m_PendingReadbackSlot = UINT32_MAX;
        m_PendingUploadSlot = UINT32_MAX;
        m_Initialized = false;
    }

    bool ToasterSoftwareVtSystem::AttachVlmContainer(const std::shared_ptr<Graphics::NyxVtContainer>& container)
    {
        ReleaseVlmGpuResources();
        EnsureFeedbackResources();

        if (!container || container->GetTextureCount() < 2u || Graphics::g_Device == nullptr)
            return false;

        Graphics::NyxVtTextureDesc desc0{};
        Graphics::NyxVtTextureDesc desc1{};
        if (!container->GetTextureDesc(0u, desc0) || !container->GetTextureDesc(1u, desc1))
            return false;

        if (desc0.FirstTailMip == 0u || desc0.TileWidthTexels == 0u || desc0.TileHeightTexels == 0u)
            return false;

        m_VlmContainer = container;
        m_VlmVirtualWidth = desc0.Width;
        m_VlmVirtualHeight = desc0.Height;
        m_VlmTileWidth = desc0.TileWidthTexels;
        m_VlmTileHeight = desc0.TileHeightTexels;
        m_VlmFirstTailMip = desc0.FirstTailMip;
        m_VlmPageTableMips = std::max(1u, desc0.FirstTailMip);

        const uint32_t poolWidth = kVlmPoolTilesX * m_VlmTileWidth;
        const uint32_t poolHeight = kVlmPoolTilesY * m_VlmTileHeight;

        D3D12_HEAP_PROPERTIES defaultHeap{};
        defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;

        auto createPoolTex = [&](const wchar_t* name, DXGI_FORMAT fmt, GpuResource& outRes) -> bool
        {
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            rd.Width = poolWidth;
            rd.Height = poolHeight;
            rd.DepthOrArraySize = 1;
            rd.MipLevels = 1;
            rd.Format = fmt;
            rd.SampleDesc.Count = 1;
            rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
            rd.Flags = D3D12_RESOURCE_FLAG_NONE;

            Microsoft::WRL::ComPtr<ID3D12Resource> rawRes;
            if (FAILED(Graphics::g_Device->CreateCommittedResource(
                    &defaultHeap,
                    D3D12_HEAP_FLAG_NONE,
                    &rd,
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                    nullptr,
                    IID_PPV_ARGS(&rawRes))))
            {
                return false;
            }
            rawRes->SetName(name);
            outRes = GpuResource(rawRes.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            return true;
        };

        const DXGI_FORMAT fmt0 = (desc0.Format != DXGI_FORMAT_UNKNOWN) ? desc0.Format : DXGI_FORMAT_BC6H_UF16;
        const DXGI_FORMAT fmt1 = (desc1.Format != DXGI_FORMAT_UNKNOWN) ? desc1.Format : DXGI_FORMAT_BC7_UNORM;
        if (!createPoolTex(L"VlmSwVtPhysPool0", fmt0, m_VlmPhysPool0) ||
            !createPoolTex(L"VlmSwVtPhysPool1", fmt1, m_VlmPhysPool1))
        {
            ReleaseVlmGpuResources();
            return false;
        }

        const uint32_t ptW = std::max(1u, m_VlmVirtualWidth / m_VlmTileWidth);
        const uint32_t ptH = std::max(1u, m_VlmVirtualHeight / m_VlmTileHeight);

        D3D12_RESOURCE_DESC ptDesc{};
        ptDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        ptDesc.Width = ptW;
        ptDesc.Height = ptH;
        ptDesc.DepthOrArraySize = 1;
        ptDesc.MipLevels = static_cast<UINT16>(m_VlmPageTableMips);
        ptDesc.Format = DXGI_FORMAT_R16G16_UINT;
        ptDesc.SampleDesc.Count = 1;
        ptDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        ptDesc.Flags = D3D12_RESOURCE_FLAG_NONE;

        Microsoft::WRL::ComPtr<ID3D12Resource> ptRaw;
        if (FAILED(Graphics::g_Device->CreateCommittedResource(
                &defaultHeap,
                D3D12_HEAP_FLAG_NONE,
                &ptDesc,
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                nullptr,
                IID_PPV_ARGS(&ptRaw))))
        {
            ReleaseVlmGpuResources();
            return false;
        }
        ptRaw->SetName(L"VlmSwVtPageTable");
        m_VlmPageTable = GpuResource(ptRaw.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

        // Allocate CPU SRVs once and create views on the newly attached textures.
        if (m_VlmPhysPool0Srv.ptr == D3D12_GPU_VIRTUAL_ADDRESS_UNKNOWN)
            m_VlmPhysPool0Srv = Graphics::AllocateDescriptor(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        if (m_VlmPhysPool1Srv.ptr == D3D12_GPU_VIRTUAL_ADDRESS_UNKNOWN)
            m_VlmPhysPool1Srv = Graphics::AllocateDescriptor(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        if (m_VlmPageTableSrv.ptr == D3D12_GPU_VIRTUAL_ADDRESS_UNKNOWN)
            m_VlmPageTableSrv = Graphics::AllocateDescriptor(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

        auto create2DSrv = [](ID3D12Resource* res, DXGI_FORMAT fmt, UINT mips, D3D12_CPU_DESCRIPTOR_HANDLE handle)
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
            srv.Format = fmt;
            srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            srv.Texture2D.MipLevels = mips;
            Graphics::g_Device->CreateShaderResourceView(res, &srv, handle);
        };

        create2DSrv(m_VlmPhysPool0.GetResource(), fmt0, 1u, m_VlmPhysPool0Srv);
        create2DSrv(m_VlmPhysPool1.GetResource(), fmt1, 1u, m_VlmPhysPool1Srv);
        create2DSrv(m_VlmPageTable.GetResource(), DXGI_FORMAT_R16G16_UINT, m_VlmPageTableMips, m_VlmPageTableSrv);

        if (Renderer::s_TextureHeap.GetHeapPointer() != nullptr)
        {
            Renderer::SetBindlessResourceDescriptor(SRV_VLM_PHYS_POOL0, m_VlmPhysPool0Srv);
            Renderer::SetBindlessResourceDescriptor(SRV_VLM_PHYS_POOL1, m_VlmPhysPool1Srv);
            Renderer::SetBindlessResourceDescriptor(SRV_VLM_PAGE_TABLE, m_VlmPageTableSrv);
            Renderer::SetBindlessResourceDescriptor(UAV_SW_VT_FEEDBACK, m_Feedback.SwFeedbackMaskUAV.GetUAV());
        }

        // Build CPU mirror of the mipmapped page table & mip linear tile offsets.
        m_PageTableMips.resize(m_VlmPageTableMips);
        m_MipBaseTileOffset.resize(m_VlmPageTableMips, 0u);
        uint32_t runningTileOffset = 0u;
        uint32_t ptUploadCursor = 0u;
        for (uint32_t m = 0u; m < m_VlmPageTableMips; ++m)
        {
            PageTableMipCpu& mipCpu = m_PageTableMips[m];
            mipCpu.Width = std::max(1u, ptW >> m);
            mipCpu.Height = std::max(1u, ptH >> m);
            mipCpu.RowPitch = AlignUpU32(mipCpu.Width * sizeof(uint32_t), D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
            ptUploadCursor = AlignUpU32(ptUploadCursor, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
            mipCpu.OffsetBytes = ptUploadCursor;
            ptUploadCursor += mipCpu.RowPitch * mipCpu.Height;
            mipCpu.PackedR16G16.assign(
                static_cast<size_t>(mipCpu.Width) * mipCpu.Height,
                (m & 0xFFFFu) << 16);

            m_MipBaseTileOffset[m] = runningTileOffset;
            runningTileOffset += mipCpu.Width * mipCpu.Height;
        }
        m_TotalStreamableTiles = runningTileOffset;

        const uint64_t layerSliceBytes = ComputeTileUploadSliceBytes(desc0);
        const uint64_t tileRingBytes = static_cast<uint64_t>(kMaxUploadsPerFrame) * 2ull * layerSliceBytes;
        const uint64_t ptRingBytes = std::max<uint64_t>(ptUploadCursor, 4096ull);
        for (uint32_t i = 0u; i < SoftwareFeedbackReadback::kMaxSlots; ++i)
        {
            m_TileUploadRing[i].Create(L"VlmSwVtTileUploadRing", static_cast<size_t>(tileRingBytes));
            m_PageTableUploadRing[i].Create(L"VlmSwVtPageTableUploadRing", static_cast<size_t>(ptRingBytes));
            m_UploadFenceValues[i] = 0ull;
        }

        // Physical pool VRAM footprint = 2 layers * 2048 * 1024 * 1 B/texel (BC6H & BC7) + page table.
        m_VlmPoolBytes = static_cast<uint64_t>(kVlmPoolCapacity) * 2ull * layerSliceBytes + ptUploadCursor;
        m_PageTableDirty = true;
        m_VlmActive = true;
        m_Initialized = true;

        // Pre-seed coarsest streamable mip so frame 0 has coarse tiles queued immediately.
        const uint32_t seedMip = m_VlmPageTableMips - 1u;
        const PageTableMipCpu& seedCpu = m_PageTableMips[seedMip];
        for (uint32_t ty = 0u; ty < seedCpu.Height; ++ty)
        {
            for (uint32_t tx = 0u; tx < seedCpu.Width; ++tx)
                QueueRequestedTile(seedMip, tx, ty);
        }

        Utility::Printf(
            "ToasterSoftwareVtSystem: VLM Software VT attached (%ux%u, FirstTailMip=%u, Pool=%ux%u=%u slots, %.2f MiB)\n",
            m_VlmVirtualWidth,
            m_VlmVirtualHeight,
            m_VlmFirstTailMip,
            kVlmPoolTilesX,
            kVlmPoolTilesY,
            kVlmPoolCapacity,
            static_cast<double>(m_VlmPoolBytes) / (1024.0 * 1024.0));
        return true;
    }

    void ToasterSoftwareVtSystem::DetachVlmContainer()
    {
        ReleaseVlmGpuResources();
    }

    void ToasterSoftwareVtSystem::TransitionVlmResourcesToShaderResource(CommandContext& ctx)
    {
        if (!m_VlmActive)
            return;
        ctx.TransitionResource(m_VlmPhysPool0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        ctx.TransitionResource(m_VlmPhysPool1, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        ctx.TransitionResource(m_VlmPageTable, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }

    bool ToasterSoftwareVtSystem::BeginFeedbackCapture(CommandContext& ctx)
    {
        if (!m_Initialized || !m_Feedback.Initialized)
            return false;

        m_FrameCounter++;

        // Clear bitmask using persistent zero UploadBuffer (safe across command queues without CPU UAV heap).
        ctx.TransitionResource(m_Feedback.SwFeedbackMaskUAV, D3D12_RESOURCE_STATE_COPY_DEST);
        ctx.FlushResourceBarriers();
        ctx.CopyBufferRegion(
            m_Feedback.SwFeedbackMaskUAV,
            0u,
            m_ZeroFeedbackUpload,
            0u,
            static_cast<size_t>(m_Feedback.MaxFeedbackWords) * sizeof(uint32_t));
        ctx.TransitionResource(m_Feedback.SwFeedbackMaskUAV, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        return true;
    }

    void ToasterSoftwareVtSystem::QueueRequestedTile(uint32_t mip, uint32_t tileX, uint32_t tileY)
    {
        if (mip >= m_VlmPageTableMips)
            return;
        const PageTableMipCpu& ptMip = m_PageTableMips[mip];
        if (tileX >= ptMip.Width || tileY >= ptMip.Height)
            return;

        if (FindSlotForTile(mip, tileX, tileY) >= 0)
            return;

        for (const PendingVlmTile& pending : m_PendingTileQueue)
        {
            if (pending.Mip == mip && pending.TileX == tileX && pending.TileY == tileY)
                return;
        }
        m_PendingTileQueue.push_back({ mip, tileX, tileY });
    }

    int32_t ToasterSoftwareVtSystem::FindSlotForTile(uint32_t mip, uint32_t tileX, uint32_t tileY) const
    {
        for (uint32_t i = 0u; i < kVlmPoolCapacity; ++i)
        {
            const VlmPoolSlot& s = m_PoolSlots[i];
            if (s.Occupied && s.Mip == mip && s.TileX == tileX && s.TileY == tileY)
                return static_cast<int32_t>(i);
        }
        return -1;
    }

    uint32_t ToasterSoftwareVtSystem::AllocateOrEvictSlot()
    {
        uint32_t bestIdx = UINT32_MAX;
        uint64_t oldestFrame = UINT64_MAX;
        for (uint32_t i = 0u; i < kVlmPoolCapacity; ++i)
        {
            const VlmPoolSlot& s = m_PoolSlots[i];
            if (!s.Occupied)
                return i;
            if (m_FrameCounter >= s.LastUsedFrame && (m_FrameCounter - s.LastUsedFrame) <= 4u)
                continue;
            if (s.LastUsedFrame < oldestFrame)
            {
                oldestFrame = s.LastUsedFrame;
                bestIdx = i;
            }
        }

        if (bestIdx == UINT32_MAX)
            return UINT32_MAX;

        // Evict oldest inactive resident slot from page table.
        VlmPoolSlot& evicted = m_PoolSlots[bestIdx];
        SetPageTableEntry(evicted.Mip, evicted.TileX, evicted.TileY, 0u);
        evicted.Occupied = false;
        if (m_ResidentVlmTiles > 0u)
            --m_ResidentVlmTiles;
        return bestIdx;
    }

    void ToasterSoftwareVtSystem::SetPageTableEntry(uint32_t mip, uint32_t tileX, uint32_t tileY, uint16_t rVal)
    {
        if (mip >= m_PageTableMips.size())
            return;
        PageTableMipCpu& ptMip = m_PageTableMips[mip];
        if (tileX >= ptMip.Width || tileY >= ptMip.Height)
            return;

        ptMip.PackedR16G16[static_cast<size_t>(tileY) * ptMip.Width + tileX] =
            ((mip & 0xFFFFu) << 16) | static_cast<uint32_t>(rVal);
        m_PageTableDirty = true;
    }

    void ToasterSoftwareVtSystem::ProcessCompletedReadbacks()
    {
        if (!m_VlmActive || m_TotalStreamableTiles == 0u)
            return;

        const uint32_t maxValidWords = std::min(
            m_Feedback.MaxFeedbackWords,
            (m_TotalStreamableTiles + 31u) / 32u);

        for (uint32_t s = 0u; s < SoftwareFeedbackReadback::kMaxSlots; ++s)
        {
            const uint64_t fence = m_Feedback.FenceValues[s];
            if (fence == 0ull || !Graphics::g_CommandManager.IsFenceComplete(fence))
                continue;

            const uint32_t* words = static_cast<const uint32_t*>(m_Feedback.ReadbackRing[s].Map());
            if (words != nullptr)
            {
                if (m_PendingTileQueue.size() > kVlmPoolCapacity)
                    m_PendingTileQueue.clear();
                for (uint32_t w = 0u; w < maxValidWords; ++w)
                {
                    uint32_t mask = words[w];
                    while (mask != 0u)
                    {
                        unsigned long bit = 0;
                        _BitScanForward(&bit, mask);
                        mask &= (mask - 1u);

                        const uint32_t linearTileIdx = w * 32u + static_cast<uint32_t>(bit);
                        if (linearTileIdx >= m_TotalStreamableTiles)
                            continue;

                        // Decode linearTileIdx into (mip, tileX, tileY).
                        uint32_t foundMip = 0u;
                        for (uint32_t m = 0u; m < m_VlmPageTableMips; ++m)
                        {
                            const uint32_t base = m_MipBaseTileOffset[m];
                            const uint32_t mipTiles = m_PageTableMips[m].Width * m_PageTableMips[m].Height;
                            if (linearTileIdx >= base && linearTileIdx < base + mipTiles)
                            {
                                foundMip = m;
                                const uint32_t localIdx = linearTileIdx - base;
                                const uint32_t tx = localIdx % m_PageTableMips[m].Width;
                                const uint32_t ty = localIdx / m_PageTableMips[m].Width;
                                const int32_t existing = FindSlotForTile(foundMip, tx, ty);
                                if (existing >= 0)
                                    m_PoolSlots[existing].LastUsedFrame = m_FrameCounter;
                                else
                                    QueueRequestedTile(foundMip, tx, ty);
                                break;
                            }
                        }
                    }
                }
                m_Feedback.ReadbackRing[s].Unmap();
            }

            m_Feedback.FenceValues[s] = 0ull;
        }
    }

    bool ToasterSoftwareVtSystem::ResolveFeedbackAndStream(CommandContext& ctx)
    {
        if (!m_Initialized || !m_Feedback.Initialized)
            return false;

        // 1. Drain completed readback buffers into LRU hits and pending upload queue.
        ProcessCompletedReadbacks();

        // 2. Enqueue copy of this frame's feedback mask into an idle ReadbackRing slot.
        const uint32_t rbSlot = m_Feedback.WriteSlot;
        if (m_Feedback.FenceValues[rbSlot] == 0ull)
        {
            ctx.TransitionResource(m_Feedback.SwFeedbackMaskUAV, D3D12_RESOURCE_STATE_COPY_SOURCE);
            ctx.FlushResourceBarriers();
            ctx.CopyBufferRegion(
                m_Feedback.ReadbackRing[rbSlot],
                0u,
                m_Feedback.SwFeedbackMaskUAV,
                0u,
                static_cast<size_t>(m_Feedback.MaxFeedbackWords) * sizeof(uint32_t));
            ctx.TransitionResource(m_Feedback.SwFeedbackMaskUAV, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_PendingReadbackSlot = rbSlot;
            m_Feedback.WriteSlot = (rbSlot + 1u) % SoftwareFeedbackReadback::kMaxSlots;
        }

        if (!m_VlmActive || !m_VlmContainer)
            return true;

        // 3. Pick a GPU-idle upload ring slot for lockstep tiles & page table updates.
        uint32_t uploadSlot = UINT32_MAX;
        for (uint32_t k = 0u; k < SoftwareFeedbackReadback::kMaxSlots; ++k)
        {
            const uint32_t cand = (m_UploadRingCursor + k) % SoftwareFeedbackReadback::kMaxSlots;
            const uint64_t uf = m_UploadFenceValues[cand];
            if (uf == 0ull || Graphics::g_CommandManager.IsFenceComplete(uf))
            {
                m_UploadFenceValues[cand] = 0ull;
                uploadSlot = cand;
                break;
            }
        }
        if (uploadSlot == UINT32_MAX)
            return true;

        // Sort pending queue coarsest mip first so large coverage fills in on initial frames.
        if (m_PendingTileQueue.size() > 1u)
        {
            std::stable_sort(
                m_PendingTileQueue.begin(),
                m_PendingTileQueue.end(),
                [](const PendingVlmTile& a, const PendingVlmTile& b) { return a.Mip > b.Mip; });
        }

        struct UploadedTileJob
        {
            uint32_t SlotIdx = 0u;
            uint32_t Offset0 = 0u;
            uint32_t Offset1 = 0u;
            uint32_t RowPitch = 0u;
        };
        std::vector<UploadedTileJob> jobs;
        jobs.reserve(kMaxUploadsPerFrame);

        Graphics::NyxVtTextureDesc desc0{};
        m_VlmContainer->GetTextureDesc(0u, desc0);
        const uint32_t blocksX = std::max(1u, (m_VlmTileWidth + 3u) / 4u);
        const uint32_t blocksY = std::max(1u, (m_VlmTileHeight + 3u) / 4u);
        const uint32_t tightRowBytes = blocksX * 16u;
        const uint32_t alignedRowPitch = AlignUpU32(tightRowBytes, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
        const uint32_t layerSliceBytes = AlignUpU32(alignedRowPitch * blocksY, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);

        uint8_t* tileUploadPtr = static_cast<uint8_t*>(m_TileUploadRing[uploadSlot].Map());
        if (tileUploadPtr != nullptr)
        {
            std::vector<uint8_t> buf0;
            std::vector<uint8_t> buf1;
            uint32_t uploadCursor = 0u;

            while (!m_PendingTileQueue.empty() && jobs.size() < kMaxUploadsPerFrame)
            {
                const PendingVlmTile req = m_PendingTileQueue.front();
                m_PendingTileQueue.erase(m_PendingTileQueue.begin());

                if (FindSlotForTile(req.Mip, req.TileX, req.TileY) >= 0)
                    continue;

                if (!m_VlmContainer->ReadLockstepTilePair(0u, req.Mip, req.TileX, req.TileY, buf0, buf1))
                    continue;

                if (buf0.size() < static_cast<size_t>(tightRowBytes) * blocksY ||
                    buf1.size() < static_cast<size_t>(tightRowBytes) * blocksY)
                {
                    continue;
                }

                const uint32_t slotIdx = AllocateOrEvictSlot();
                if (slotIdx == UINT32_MAX)
                    break;
                VlmPoolSlot& slot = m_PoolSlots[slotIdx];
                slot.Occupied = true;
                slot.Mip = req.Mip;
                slot.TileX = req.TileX;
                slot.TileY = req.TileY;
                slot.LastUsedFrame = m_FrameCounter;
                ++m_ResidentVlmTiles;

                const uint32_t slotX = slotIdx % kVlmPoolTilesX;
                const uint32_t slotY = slotIdx / kVlmPoolTilesX;
                const uint16_t packedR = static_cast<uint16_t>(
                    0x8000u | ((slotY & 0x7Fu) << 8) | (slotX & 0xFFu));
                SetPageTableEntry(req.Mip, req.TileX, req.TileY, packedR);

                auto copyLayerToRing = [&](const std::vector<uint8_t>& srcBytes, uint32_t dstOffset)
                {
                    for (uint32_t row = 0u; row < blocksY; ++row)
                    {
                        std::memcpy(
                            tileUploadPtr + dstOffset + row * alignedRowPitch,
                            srcBytes.data() + static_cast<size_t>(row) * tightRowBytes,
                            tightRowBytes);
                    }
                };

                const uint32_t off0 = uploadCursor;
                copyLayerToRing(buf0, off0);
                uploadCursor += layerSliceBytes;

                const uint32_t off1 = uploadCursor;
                copyLayerToRing(buf1, off1);
                uploadCursor += layerSliceBytes;

                jobs.push_back({ slotIdx, off0, off1, alignedRowPitch });
            }
            m_TileUploadRing[uploadSlot].Unmap();
        }

        const DXGI_FORMAT fmt0 = (desc0.Format != DXGI_FORMAT_UNKNOWN) ? desc0.Format : DXGI_FORMAT_BC6H_UF16;
        Graphics::NyxVtTextureDesc desc1{};
        m_VlmContainer->GetTextureDesc(1u, desc1);
        const DXGI_FORMAT fmt1 = (desc1.Format != DXGI_FORMAT_UNKNOWN) ? desc1.Format : DXGI_FORMAT_BC7_UNORM;

        bool usedUploadRing = false;
        if (!jobs.empty())
        {
            ctx.TransitionResource(m_VlmPhysPool0, D3D12_RESOURCE_STATE_COPY_DEST);
            ctx.TransitionResource(m_VlmPhysPool1, D3D12_RESOURCE_STATE_COPY_DEST);
            ctx.FlushResourceBarriers();

            for (const UploadedTileJob& j : jobs)
            {
                const uint32_t dstX = (j.SlotIdx % kVlmPoolTilesX) * m_VlmTileWidth;
                const uint32_t dstY = (j.SlotIdx / kVlmPoolTilesX) * m_VlmTileHeight;

                auto copyTileLayer = [&](GpuResource& dstPool, DXGI_FORMAT fmt, uint32_t srcOffset)
                {
                    D3D12_TEXTURE_COPY_LOCATION srcLoc{};
                    srcLoc.pResource = m_TileUploadRing[uploadSlot].GetResource();
                    srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                    srcLoc.PlacedFootprint.Offset = srcOffset;
                    srcLoc.PlacedFootprint.Footprint.Format = fmt;
                    srcLoc.PlacedFootprint.Footprint.Width = m_VlmTileWidth;
                    srcLoc.PlacedFootprint.Footprint.Height = m_VlmTileHeight;
                    srcLoc.PlacedFootprint.Footprint.Depth = 1u;
                    srcLoc.PlacedFootprint.Footprint.RowPitch = j.RowPitch;

                    D3D12_TEXTURE_COPY_LOCATION dstLoc{};
                    dstLoc.pResource = dstPool.GetResource();
                    dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                    dstLoc.SubresourceIndex = 0u;

                    D3D12_BOX srcBox{ 0u, 0u, 0u, m_VlmTileWidth, m_VlmTileHeight, 1u };
                    ctx.GetCommandList()->CopyTextureRegion(&dstLoc, dstX, dstY, 0u, &srcLoc, &srcBox);
                };

                copyTileLayer(m_VlmPhysPool0, fmt0, j.Offset0);
                copyTileLayer(m_VlmPhysPool1, fmt1, j.Offset1);
            }

            ctx.TransitionResource(m_VlmPhysPool0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            ctx.TransitionResource(m_VlmPhysPool1, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            usedUploadRing = true;
        }

        if (m_PageTableDirty)
        {
            uint8_t* ptUploadPtr = static_cast<uint8_t*>(m_PageTableUploadRing[uploadSlot].Map());
            if (ptUploadPtr != nullptr)
            {
                for (uint32_t m = 0u; m < m_VlmPageTableMips; ++m)
                {
                    const PageTableMipCpu& mipCpu = m_PageTableMips[m];
                    for (uint32_t y = 0u; y < mipCpu.Height; ++y)
                    {
                        std::memcpy(
                            ptUploadPtr + mipCpu.OffsetBytes + static_cast<size_t>(y) * mipCpu.RowPitch,
                            &mipCpu.PackedR16G16[static_cast<size_t>(y) * mipCpu.Width],
                            static_cast<size_t>(mipCpu.Width) * sizeof(uint32_t));
                    }
                }
                m_PageTableUploadRing[uploadSlot].Unmap();

                ctx.TransitionResource(m_VlmPageTable, D3D12_RESOURCE_STATE_COPY_DEST);
                ctx.FlushResourceBarriers();

                for (uint32_t m = 0u; m < m_VlmPageTableMips; ++m)
                {
                    const PageTableMipCpu& mipCpu = m_PageTableMips[m];
                    D3D12_TEXTURE_COPY_LOCATION srcLoc{};
                    srcLoc.pResource = m_PageTableUploadRing[uploadSlot].GetResource();
                    srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                    srcLoc.PlacedFootprint.Offset = mipCpu.OffsetBytes;
                    srcLoc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R16G16_UINT;
                    srcLoc.PlacedFootprint.Footprint.Width = mipCpu.Width;
                    srcLoc.PlacedFootprint.Footprint.Height = mipCpu.Height;
                    srcLoc.PlacedFootprint.Footprint.Depth = 1u;
                    srcLoc.PlacedFootprint.Footprint.RowPitch = mipCpu.RowPitch;

                    D3D12_TEXTURE_COPY_LOCATION dstLoc{};
                    dstLoc.pResource = m_VlmPageTable.GetResource();
                    dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                    dstLoc.SubresourceIndex = m;

                    ctx.GetCommandList()->CopyTextureRegion(&dstLoc, 0u, 0u, 0u, &srcLoc, nullptr);
                }

                ctx.TransitionResource(m_VlmPageTable, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_PageTableDirty = false;
                usedUploadRing = true;
            }
        }

        if (usedUploadRing)
        {
            m_PendingUploadSlot = uploadSlot;
            m_UploadRingCursor = (uploadSlot + 1u) % SoftwareFeedbackReadback::kMaxSlots;
        }

        return true;
    }

    void ToasterSoftwareVtSystem::NotifyFrameSubmitted(uint64_t fenceValue)
    {
        if (fenceValue == 0ull)
            return;
        if (m_PendingReadbackSlot < SoftwareFeedbackReadback::kMaxSlots)
        {
            m_Feedback.FenceValues[m_PendingReadbackSlot] = fenceValue;
            m_PendingReadbackSlot = UINT32_MAX;
        }
        if (m_PendingUploadSlot < SoftwareFeedbackReadback::kMaxSlots)
        {
            m_UploadFenceValues[m_PendingUploadSlot] = fenceValue;
            m_PendingUploadSlot = UINT32_MAX;
        }
    }

    bool ToasterSoftwareVtSystem::MapLockstepTilePair(uint32_t pairId, uint32_t mip, uint32_t tileIdx)
    {
        (void)pairId;
        if (!m_VlmActive || mip >= m_VlmPageTableMips)
            return false;
        const uint32_t w = m_PageTableMips[mip].Width;
        if (w == 0u)
            return false;
        QueueRequestedTile(mip, tileIdx % w, tileIdx / w);
        return true;
    }
}
