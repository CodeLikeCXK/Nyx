#include "VirtualLightmapSystem.h"
#include "Shaders/Common/BindlessIndices.h.slang"
#include "GraphicsCore.h"
#include "GraphicsCommon.h"
#include "LightmapUvGenerator.h"
#include "ProgramBinder.h"
#include "Renderer.h"
#include "TextureStreaming.h"
#include "ToasterSoftwareVtSystem.h"
#include "Utility.h"
#include <algorithm>
#include <filesystem>
#include <fstream>

namespace Renderer
{
    bool VirtualLightmapSystem::LoadBakedLightArchive(
        const std::wstring& vlmPath,
        const SceneManifest& manifest,
        std::string* outError)
    {
        Shutdown();

        if (!manifest.VlmArchiveHash.empty())
        {
            const std::string actualHash = SceneManifest::ComputeFileQuickHash(vlmPath);
            if (!actualHash.empty() && actualHash != manifest.VlmArchiveHash)
            {
                if (outError != nullptr)
                    *outError = "VLM archive hash mismatch against SceneManifest";
                return false;
            }
        }

        auto container = std::make_shared<Graphics::NyxVtContainer>();
        std::string openErr;
        if (container->Open(vlmPath, &openErr) != Graphics::NyxVtOpenStatus::Ok)
        {
            if (outError != nullptr)
                *outError = openErr.empty() ? "Failed to open VLM .nyxvt archive" : openErr;
            return false;
        }

        if (container->GetTextureCount() < 2u || !container->HasLightingMetadata())
        {
            if (outError != nullptr)
                *outError = "Archive is missing lockstep Layer 0/1 textures or VLM metadata header";
            return false;
        }

        if (!container->GetLightingHeader(m_LightingHeader))
        {
            if (outError != nullptr)
                *outError = "Failed to read VLM lighting header";
            return false;
        }

        m_VlmContainer = container;

        uint32_t minMipW = 0u;
        uint32_t minMipH = 0u;
        container->ReadStaticMinMipMap(0u, m_StaticMinMipCpu, minMipW, minMipH);

        // Upload coarse tail mips (256x256 fallback) + Instance LUT v2 + attach Software VT streamer.
        if (Graphics::g_Device != nullptr && Renderer::s_TextureHeap.GetHeapPointer() != nullptr)
        {
            m_VlmLayer0Tex = TextureManager::LoadNyxVtTexture(
                m_VlmContainer, 0u, Graphics::kBlackOpaque2D, false, 256u);
            m_VlmLayer1Tex = TextureManager::LoadNyxVtTexture(
                m_VlmContainer, 1u, Graphics::kWhiteOpaque2D, false, 256u);

            if (m_VlmLayer0Tex.IsValid())
                Renderer::SetBindlessResourceDescriptor(SRV_VLM_LAYER0, m_VlmLayer0Tex.GetSRV());
            if (m_VlmLayer1Tex.IsValid())
                Renderer::SetBindlessResourceDescriptor(SRV_VLM_LAYER1, m_VlmLayer1Tex.GetSRV());

            TextureStreaming::AttachVlmContainer(m_VlmContainer);

            const std::wstring lutPath = Utility::RemoveExtension(vlmPath) + L".lut.bin";
            std::ifstream lutIfs(std::filesystem::path(lutPath), std::ios::binary);
            if (lutIfs.is_open())
            {
                struct VlmInstanceLutFileHeader
                {
                    uint32_t Magic = 0u;
                    uint32_t Version = 0u;
                    uint32_t EntryCount = 0u;
                    uint32_t Reserved = 0u;
                } lutHdr;
                lutIfs.read(reinterpret_cast<char*>(&lutHdr), sizeof(lutHdr));
                if (lutIfs.good() &&
                    lutHdr.Magic == kVlmChartLutMagic &&
                    lutHdr.Version == kVlmChartLutVersion &&
                    lutHdr.EntryCount > 0u)
                {
                    std::vector<VlmInstanceTransform> entries(lutHdr.EntryCount);
                    lutIfs.read(
                        reinterpret_cast<char*>(entries.data()),
                        entries.size() * sizeof(VlmInstanceTransform));
                    if (lutIfs.good())
                    {
                        m_VlmInstanceLutBuffer.Create(
                            L"BakedGI: VlmInstanceLutBuffer",
                            static_cast<uint32_t>(entries.size()),
                            sizeof(VlmInstanceTransform),
                            entries.data());
                        if (m_VlmInstanceLutBuffer.GetResource() != nullptr)
                        {
                            Renderer::SetBindlessResourceDescriptor(
                                SRV_VLM_INSTANCE_LUT,
                                m_VlmInstanceLutBuffer.GetSRV());
                            m_InstanceCount = lutHdr.EntryCount;
                        }
                    }
                }
            }

            m_HasGpuResources =
                m_VlmLayer0Tex.IsValid() &&
                m_VlmLayer1Tex.IsValid() &&
                m_InstanceCount > 0u &&
                m_VlmInstanceLutBuffer.GetResource() != nullptr;
        }

        m_Loaded = true;
        return true;
    }

    void VirtualLightmapSystem::BindToResolvePass(ProgramBinder& binder) const
    {
        if (!m_Loaded)
            return;

        const auto* swVt = TextureStreaming::GetToasterSoftwareVtSystem();
        const bool swVtActive = (swVt != nullptr && swVt->IsVlmActive());

        ProgramVar vlmCb = binder["g_VlmConstants"];
        if (vlmCb.IsValid())
        {
            vlmCb["VlmLoaded"].Set(m_HasGpuResources ? 1u : 0u);
            vlmCb["VirtualWidth"].Set(swVtActive ? swVt->GetVlmVirtualWidth() : 256u);
            vlmCb["VirtualHeight"].Set(swVtActive ? swVt->GetVlmVirtualHeight() : 256u);
            vlmCb["FirstTailMip"].Set(swVtActive ? swVt->GetVlmFirstTailMip() : 0u);
            vlmCb["PhysPoolTilesX"].Set(swVtActive ? swVt->GetVlmPoolTilesX() : 8u);
            vlmCb["PhysPoolTilesY"].Set(swVtActive ? swVt->GetVlmPoolTilesY() : 4u);
            vlmCb["TileSizeTexels"].Set(swVtActive ? swVt->GetVlmTileSizeTexels() : 256u);
            vlmCb["SwVtActive"].Set(swVtActive ? 1u : 0u);
            vlmCb["SunToSkyRatio"].Set(m_LightingHeader.SunToSkyRatio);
        }
    }

    void VirtualLightmapSystem::Shutdown()
    {
        TextureStreaming::DetachVlmContainer();

        if (Graphics::g_Device != nullptr && Renderer::s_TextureHeap.GetHeapPointer() != nullptr)
        {
            Renderer::SetBindlessResourceDescriptor(SRV_VLM_LAYER0, Graphics::GetDefaultTexture(Graphics::kBlackOpaque2D));
            Renderer::SetBindlessResourceDescriptor(SRV_VLM_LAYER1, Graphics::GetDefaultTexture(Graphics::kWhiteOpaque2D));
            Renderer::SetBindlessResourceDescriptor(SRV_VLM_INSTANCE_LUT, Graphics::GetDefaultTexture(Graphics::kBlackOpaque2D));
        }

        m_VlmContainer.reset();
        m_StaticMinMipMap = nullptr;
        m_VlmLayer0Tex = nullptr;
        m_VlmLayer1Tex = nullptr;
        m_VlmInstanceLutBuffer.Destroy();
        m_InstanceCount = 0u;
        m_StaticMinMipCpu.clear();
        m_LightingHeader = {};
        m_HasGpuResources = false;
        m_Loaded = false;
    }
}
