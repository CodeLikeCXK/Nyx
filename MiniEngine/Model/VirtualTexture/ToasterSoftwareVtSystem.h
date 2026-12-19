#pragma once

#include "pch.h"
#include "IVtSystem.h"
#include "ColorBuffer.h"
#include "GpuBuffer.h"
#include "GpuResource.h"
#include "NyxVtContainer.h"
#include "ReadbackBuffer.h"
#include "UploadBuffer.h"
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace TextureStreaming
{
    struct SoftwarePageTable
    {
        ColorBuffer PageTableR16G16;
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t MipCount = 0;
        bool Initialized = false;
    };

    struct SoftwareFeedbackReadback
    {
        static constexpr uint32_t kMaxSlots = 3u;
        ByteAddressBuffer SwFeedbackMaskUAV;
        ReadbackBuffer ReadbackRing[kMaxSlots];
        uint64_t FenceValues[kMaxSlots] = {};
        uint32_t WriteSlot = 0;
        uint32_t MaxFeedbackWords = 4096u;
        bool Initialized = false;
    };

    class ToasterSoftwareVtSystem final : public IVtSystem
    {
    public:
        static constexpr uint32_t kVlmPoolTilesX = 16u;
        static constexpr uint32_t kVlmPoolTilesY = 8u;
        static constexpr uint32_t kVlmPoolCapacity = kVlmPoolTilesX * kVlmPoolTilesY; // 128 lockstep tile pairs (16 MiB)
        static constexpr uint32_t kMaxUploadsPerFrame = 8u;

        ToasterSoftwareVtSystem() = default;
        ~ToasterSoftwareVtSystem() override { Shutdown(); }

        void Initialize(const Model& model, const Graphics::DeviceCaps& caps) override;
        void Shutdown() override;

        bool BeginFeedbackCapture(CommandContext& ctx) override;
        bool ResolveFeedbackAndStream(CommandContext& ctx) override;
        bool MapLockstepTilePair(uint32_t pairId, uint32_t mip, uint32_t tileIdx) override;
        const char* GetName() const override { return "ToasterSoftwareVtSystem (SM 6.2 SW PageTable)"; }

        // Software VT VLM Lockstep Streaming (Route B)
        bool AttachVlmContainer(const std::shared_ptr<Graphics::NyxVtContainer>& container);
        void DetachVlmContainer();
        void NotifyFrameSubmitted(uint64_t fenceValue);
        void TransitionVlmResourcesToShaderResource(CommandContext& ctx);

        bool IsVlmActive() const { return m_VlmActive; }
        uint32_t GetVlmVirtualWidth() const { return m_VlmVirtualWidth; }
        uint32_t GetVlmVirtualHeight() const { return m_VlmVirtualHeight; }
        uint32_t GetVlmFirstTailMip() const { return m_VlmFirstTailMip; }
        uint32_t GetVlmPoolTilesX() const { return kVlmPoolTilesX; }
        uint32_t GetVlmPoolTilesY() const { return kVlmPoolTilesY; }
        uint32_t GetVlmTileSizeTexels() const { return m_VlmTileWidth; }
        uint32_t GetResidentVlmTiles() const { return m_ResidentVlmTiles; }
        uint32_t GetVlmCapacityTiles() const { return m_VlmActive ? kVlmPoolCapacity : 0u; }
        uint64_t GetVlmPoolBytes() const { return m_VlmPoolBytes; }
        bool HasFeedbackResources() const { return m_Feedback.Initialized; }

        const SoftwarePageTable& GetPageTable() const { return m_PageTable; }
        const SoftwareFeedbackReadback& GetFeedback() const { return m_Feedback; }

    private:
        struct VlmPoolSlot
        {
            bool Occupied = false;
            uint32_t Mip = 0u;
            uint32_t TileX = 0u;
            uint32_t TileY = 0u;
            uint64_t LastUsedFrame = 0u;
        };

        struct PageTableMipCpu
        {
            uint32_t Width = 0u;
            uint32_t Height = 0u;
            uint32_t RowPitch = 0u;
            uint32_t OffsetBytes = 0u;
            std::vector<uint32_t> PackedR16G16;
        };

        struct PendingVlmTile
        {
            uint32_t Mip = 0u;
            uint32_t TileX = 0u;
            uint32_t TileY = 0u;
        };

        void EnsureFeedbackResources();
        void ReleaseVlmGpuResources();
        void ProcessCompletedReadbacks();
        void QueueRequestedTile(uint32_t mip, uint32_t tileX, uint32_t tileY);
        int32_t FindSlotForTile(uint32_t mip, uint32_t tileX, uint32_t tileY) const;
        uint32_t AllocateOrEvictSlot();
        void SetPageTableEntry(uint32_t mip, uint32_t tileX, uint32_t tileY, uint16_t rVal);

        SoftwarePageTable m_PageTable{};
        SoftwareFeedbackReadback m_Feedback{};
        UploadBuffer m_ZeroFeedbackUpload;
        bool m_Initialized = false;

        // VLM Software VT state
        std::shared_ptr<Graphics::NyxVtContainer> m_VlmContainer;
        GpuResource m_VlmPhysPool0;
        GpuResource m_VlmPhysPool1;
        GpuResource m_VlmPageTable;
        D3D12_CPU_DESCRIPTOR_HANDLE m_VlmPhysPool0Srv{ D3D12_GPU_VIRTUAL_ADDRESS_UNKNOWN };
        D3D12_CPU_DESCRIPTOR_HANDLE m_VlmPhysPool1Srv{ D3D12_GPU_VIRTUAL_ADDRESS_UNKNOWN };
        D3D12_CPU_DESCRIPTOR_HANDLE m_VlmPageTableSrv{ D3D12_GPU_VIRTUAL_ADDRESS_UNKNOWN };

        UploadBuffer m_TileUploadRing[SoftwareFeedbackReadback::kMaxSlots];
        UploadBuffer m_PageTableUploadRing[SoftwareFeedbackReadback::kMaxSlots];
        uint64_t m_UploadFenceValues[SoftwareFeedbackReadback::kMaxSlots] = {};
        uint32_t m_UploadRingCursor = 0u;

        uint32_t m_PendingReadbackSlot = UINT32_MAX;
        uint32_t m_PendingUploadSlot = UINT32_MAX;

        std::array<VlmPoolSlot, kVlmPoolCapacity> m_PoolSlots{};
        std::vector<PageTableMipCpu> m_PageTableMips;
        std::vector<PendingVlmTile> m_PendingTileQueue;
        std::vector<uint32_t> m_MipBaseTileOffset;
        uint32_t m_TotalStreamableTiles = 0u;

        uint32_t m_VlmVirtualWidth = 0u;
        uint32_t m_VlmVirtualHeight = 0u;
        uint32_t m_VlmTileWidth = 256u;
        uint32_t m_VlmTileHeight = 256u;
        uint32_t m_VlmFirstTailMip = 0u;
        uint32_t m_VlmPageTableMips = 0u;
        uint32_t m_ResidentVlmTiles = 0u;
        uint64_t m_VlmPoolBytes = 0u;
        uint64_t m_FrameCounter = 0u;
        bool m_PageTableDirty = false;
        bool m_VlmActive = false;
    };
}
