#pragma once

#include "pch.h"
#include "GpuBuffer.h"
#include "NyxVtContainer.h"
#include "TextureManager.h"
#include "SceneManifest.h"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class ProgramBinder;

namespace Renderer
{
    class VirtualLightmapSystem
    {
    public:
        VirtualLightmapSystem() = default;
        ~VirtualLightmapSystem() { Shutdown(); }

        bool LoadBakedLightArchive(
            const std::wstring& vlmPath,
            const SceneManifest& manifest,
            std::string* outError = nullptr);

        void BindToResolvePass(ProgramBinder& binder) const;
        void Shutdown();

        bool IsLoaded() const { return m_Loaded; }
        bool HasGpuResources() const { return m_HasGpuResources; }
        uint32_t GetInstanceCount() const { return m_InstanceCount; }
        const StructuredBuffer& GetInstanceLutBuffer() const { return m_VlmInstanceLutBuffer; }
        const Graphics::NyxVtLightingHeader& GetLightingHeader() const { return m_LightingHeader; }
        uint32_t GetPoolCapMiB() const { return m_PoolCapMiB; }
        void SetPoolCapMiB(uint32_t capMiB) { m_PoolCapMiB = capMiB; }
        const std::vector<uint8_t>& GetStaticMinMipCpu() const { return m_StaticMinMipCpu; }

    private:
        std::shared_ptr<Graphics::NyxVtContainer> m_VlmContainer;
        TextureRef m_StaticMinMipMap;
        TextureRef m_VlmLayer0Tex;
        TextureRef m_VlmLayer1Tex;
        StructuredBuffer m_VlmInstanceLutBuffer;
        uint32_t m_InstanceCount = 0u;
        uint32_t m_PoolCapMiB = 32u;
        Graphics::NyxVtLightingHeader m_LightingHeader = {};
        std::vector<uint8_t> m_StaticMinMipCpu;
        bool m_HasGpuResources = false;
        bool m_Loaded = false;
    };
}
