#include "StaticHlodRenderer.h"
#include "HlodRuntimeManager.h"
#include "BufferManager.h"
#include "GraphicsCommon.h"
#include "GraphicsCore.h"
#include "GpuBuffer.h"
#include "PipelineState.h"
#include "ProgramBinder.h"
#include "ProgramUtils.h"
#include "EngineProfiling.h"
#include "EngineTuning.h"
#include "Utility.h"

#include <memory>

namespace StaticHlodRenderer
{
    namespace
    {
        BoolVar s_TintStaticHlod("Renderer/HLOD/Tint Static HLOD", false);
        BoolVar s_UseBindlessMaterials("Renderer/HLOD/Use Bindless Materials", true);
        BoolVar s_UseBindlessOrm("Renderer/HLOD/Use Bindless ORM", false);

        std::shared_ptr<Program> s_Program;
        GraphicsPSO s_PSO(L"StaticHlod: GBuffer PSO");
        StructuredBuffer s_VertexBuffer;
        ByteAddressBuffer s_IndexBuffer;

        bool s_Initialized = false;
        bool s_Loaded = false;
        RenderStats s_Stats = {};
        std::vector<HlodRuntimeManager::ActiveStaticHlodCluster> s_ActiveScratch;
        std::vector<HlodRuntimeManager::ActiveStaticHlodCluster> s_VisibleScratch;

        // 8-corner clip-space AABB frustum test: immune to Reversed-Z and plane-sign conventions.
        // Conservatively keeps any cluster with a corner behind the camera (w <= 0).
        bool IsAabbVisibleInClipSpace(const Math::Matrix4& vp, const float bMin[3], const float bMax[3])
        {
            uint32_t outLeft = 0u;
            uint32_t outRight = 0u;
            uint32_t outBottom = 0u;
            uint32_t outTop = 0u;
            uint32_t outNear = 0u;
            uint32_t outFar = 0u;

            for (uint32_t c = 0u; c < 8u; ++c)
            {
                const float px = (c & 1u) ? bMax[0] : bMin[0];
                const float py = (c & 2u) ? bMax[1] : bMin[1];
                const float pz = (c & 4u) ? bMax[2] : bMin[2];
                const Math::Vector4 clip = vp * Math::Vector4(px, py, pz, 1.0f);
                const float x = static_cast<float>(clip.GetX());
                const float y = static_cast<float>(clip.GetY());
                const float z = static_cast<float>(clip.GetZ());
                const float w = static_cast<float>(clip.GetW());
                if (w <= 0.0f)
                    return true;
                if (x < -w) ++outLeft;
                if (x >  w) ++outRight;
                if (y < -w) ++outBottom;
                if (y >  w) ++outTop;
                if (z < 0.0f) ++outNear;
                if (z >  w) ++outFar;
            }

            return !(outLeft == 8u || outRight == 8u || outBottom == 8u || outTop == 8u || outNear == 8u || outFar == 8u);
        }
    }

    void Initialize()
    {
        if (s_Initialized)
            return;

        ProgramDesc desc = ProgramUtils::MakeGraphicsDesc(
            Renderer::GetModelShaderPath("VirtualGeometry/StaticHlodGBuffer.slang"),
            "vertexMain",
            "pixelMain",
            ProgramUtils::BindlessMode::ResourceAndSamplerHeap);
        desc.AddRootBufferSRV("g_HlodVertices");

        s_Program = ProgramUtils::GetProgram(desc, "StaticHlod: GBuffer");
        if (!s_Program)
        {
            Utility::Printf("[StaticHlodRenderer] Failed to load StaticHlodGBuffer program; static HLOD rendering disabled.\n");
            s_Initialized = true;
            return;
        }

        const DXGI_FORMAT rtvFormats[5] = {
            Graphics::g_SceneColorBuffer.GetFormat(),
            Graphics::g_GBufferA.GetFormat(),
            Graphics::g_GBufferB.GetFormat(),
            Graphics::g_GBufferC.GetFormat(),
            Graphics::g_GBufferLM.GetFormat()
        };

        s_PSO.SetRasterizerState(Graphics::RasterizerTwoSided);
        s_PSO.SetDepthStencilState(Graphics::DepthStateReadWrite);
        s_PSO.SetBlendState(Graphics::BlendDisable);
        s_PSO.SetInputLayout(0, nullptr);
        s_PSO.SetPrimitiveTopologyType(D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE);
        s_PSO.SetRenderTargetFormats(5, rtvFormats, Graphics::g_SceneDepthBuffer.GetFormat());
        ProgramUtils::SetProgram(s_PSO, *s_Program);
        s_PSO.Finalize();

        s_Initialized = true;
    }

    bool UploadGeometry(
        const std::vector<Renderer::StaticHlodVertex>& vertices,
        const std::vector<uint32_t>& indices)
    {
        Unload();
        if (Graphics::g_Device == nullptr || vertices.empty() || indices.size() < 3u)
            return false;

        s_VertexBuffer.Create(
            L"StaticHlod VertexBuffer",
            static_cast<uint32_t>(vertices.size()),
            sizeof(Renderer::StaticHlodVertex),
            vertices.data());
        s_IndexBuffer.Create(
            L"StaticHlod IndexBuffer",
            static_cast<uint32_t>(indices.size()),
            sizeof(uint32_t),
            indices.data());

        if (s_VertexBuffer.GetResource() == nullptr || s_IndexBuffer.GetResource() == nullptr)
        {
            Unload();
            return false;
        }

        s_Loaded = true;
        s_Stats.TotalVertices = static_cast<uint32_t>(vertices.size());
        s_Stats.TotalIndices = static_cast<uint32_t>(indices.size());
        s_Stats.Loaded = true;
        return true;
    }

    void Unload()
    {
        s_VertexBuffer.Destroy();
        s_IndexBuffer.Destroy();
        s_ActiveScratch.clear();
        s_VisibleScratch.clear();
        s_Loaded = false;
        s_Stats = {};
    }

    void Shutdown()
    {
        Unload();
        s_Program.reset();
        s_Initialized = false;
    }

    void SetUseBindlessMaterials(bool enabled)
    {
        s_UseBindlessMaterials = enabled;
    }

    void SetUseBindlessOrm(bool enabled)
    {
        s_UseBindlessOrm = enabled;
    }

    bool IsLoaded()
    {
        return s_Loaded;
    }

    bool RenderToGBuffer(
        GraphicsContext& gfxContext,
        const Renderer::RenderView& view,
        const Renderer::FrameConstants& frame)
    {
        if (!s_Initialized || !s_Program || !s_Loaded || !HlodRuntimeManager::IsStaticHlodActive())
        {
            s_Stats.DrawnClusters = 0u;
            s_Stats.ActiveClusters = 0u;
            s_Stats.DrawnTriangles = 0u;
            s_Stats.TotalClusters = HlodRuntimeManager::GetClusterCount();
            return false;
        }

        HlodRuntimeManager::GetActiveStaticHlodClusters(s_ActiveScratch);
        s_Stats.TotalClusters = HlodRuntimeManager::GetClusterCount();
        s_Stats.ActiveClusters = static_cast<uint32_t>(s_ActiveScratch.size());
        if (s_ActiveScratch.empty())
        {
            s_Stats.DrawnClusters = 0u;
            s_Stats.DrawnTriangles = 0u;
            return false;
        }

        const Math::Matrix4& viewProj = view.GetConstants().ViewProjMatrix;
        s_VisibleScratch.clear();
        s_VisibleScratch.reserve(s_ActiveScratch.size());
        uint32_t totalDrawnTris = 0u;
        for (const auto& c : s_ActiveScratch)
        {
            if (c.IndexCount < 3u)
                continue;
            if (!IsAabbVisibleInClipSpace(viewProj, c.BBoxMin, c.BBoxMax))
                continue;
            s_VisibleScratch.push_back(c);
            totalDrawnTris += c.IndexCount / 3u;
        }

        s_Stats.DrawnClusters = static_cast<uint32_t>(s_VisibleScratch.size());
        s_Stats.DrawnTriangles = totalDrawnTris;
        if (s_VisibleScratch.empty())
            return false;

        ScopedTimer _prof(L"Static HLOD GBuffer", gfxContext);

        gfxContext.TransitionResource(Graphics::g_SceneColorBuffer, D3D12_RESOURCE_STATE_RENDER_TARGET);
        gfxContext.TransitionResource(Graphics::g_GBufferA, D3D12_RESOURCE_STATE_RENDER_TARGET);
        gfxContext.TransitionResource(Graphics::g_GBufferB, D3D12_RESOURCE_STATE_RENDER_TARGET);
        gfxContext.TransitionResource(Graphics::g_GBufferC, D3D12_RESOURCE_STATE_RENDER_TARGET);
        gfxContext.TransitionResource(Graphics::g_GBufferLM, D3D12_RESOURCE_STATE_RENDER_TARGET);
        gfxContext.TransitionResource(Graphics::g_SceneDepthBuffer, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        gfxContext.TransitionResource(s_VertexBuffer, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        gfxContext.TransitionResource(s_IndexBuffer, D3D12_RESOURCE_STATE_INDEX_BUFFER);
        gfxContext.FlushResourceBarriers();

        const D3D12_CPU_DESCRIPTOR_HANDLE rtvs[5] = {
            Graphics::g_SceneColorBuffer.GetRTV(),
            Graphics::g_GBufferA.GetRTV(),
            Graphics::g_GBufferB.GetRTV(),
            Graphics::g_GBufferC.GetRTV(),
            Graphics::g_GBufferLM.GetRTV()
        };
        gfxContext.SetRenderTargets(5, rtvs, Graphics::g_SceneDepthBuffer.GetDSV());
        gfxContext.SetViewportAndScissor(0, 0, Graphics::g_SceneDepthBuffer.GetWidth(), Graphics::g_SceneDepthBuffer.GetHeight());
        gfxContext.SetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        gfxContext.SetIndexBuffer(s_IndexBuffer.IndexBufferView(0, static_cast<uint32_t>(s_IndexBuffer.GetBufferSize()), true));

        const uint32_t viewMode = Renderer::GetViewMode();
        const bool tintEnabled = static_cast<bool>(s_TintStaticHlod);
        const bool useBindlessMats = static_cast<bool>(s_UseBindlessMaterials);
        const bool useBindlessOrm = static_cast<bool>(s_UseBindlessOrm);
        const float matGradScale = view.GetConstants().MaterialGradientScale;
        const bool perClusterConstants = tintEnabled || (viewMode >= 1u && viewMode <= 6u);

        gfxContext.SetDescriptorHeap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, Renderer::s_TextureHeap.GetHeapPointer());
        gfxContext.SetDescriptorHeap(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, Renderer::s_SamplerHeap.GetHeapPointer());

        ProgramBinder binder(*s_Program, gfxContext);
        binder.SetRootSignature();
        gfxContext.SetPipelineState(s_PSO);
        binder.SetRootBufferSRV("g_HlodVertices", s_VertexBuffer);

        ProgramVar commonResources = binder["g_CommonResources"];
        commonResources["BindlessResourcesBaseIndex"].Set(frame.BindlessResourcesBaseIndex);
        commonResources["FrameIndexMod2"].Set(frame.FrameIndexMod2);

        if (!perClusterConstants)
        {
            ProgramVar cb = binder["g_StaticHlod"];
            cb["ViewProjMatrix"].Set(viewProj);
            cb["ViewMode"].Set(viewMode);
            cb["TintEnabled"].Set(0u);
            cb["ClusterId"].Set(0u);
            cb["UseBindlessMaterials"].Set(useBindlessMats ? 1u : 0u);
            cb["UseBindlessOrm"].Set(useBindlessOrm ? 1u : 0u);
            cb["MaterialGradientScale"].Set(matGradScale);
            binder.Apply();

            for (const auto& c : s_VisibleScratch)
            {
                gfxContext.DrawIndexed(c.IndexCount, c.IndexOffset, 0);
            }
        }
        else
        {
            for (const auto& c : s_VisibleScratch)
            {
                ProgramVar cb = binder["g_StaticHlod"];
                cb["ViewProjMatrix"].Set(viewProj);
                cb["ViewMode"].Set(viewMode);
                cb["TintEnabled"].Set(tintEnabled ? 1u : 0u);
                cb["ClusterId"].Set(c.Id);
                cb["UseBindlessMaterials"].Set(useBindlessMats ? 1u : 0u);
                cb["UseBindlessOrm"].Set(useBindlessOrm ? 1u : 0u);
                cb["MaterialGradientScale"].Set(matGradScale);
                binder.Apply();
                gfxContext.DrawIndexed(c.IndexCount, c.IndexOffset, 0);
            }
        }

        return true;
    }

    RenderStats GetStats()
    {
        return s_Stats;
    }
}
