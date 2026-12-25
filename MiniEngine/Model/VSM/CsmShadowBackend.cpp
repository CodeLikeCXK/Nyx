#include "CsmShadowBackend.h"
#include "Renderer.h"
#include "BfsIndirectDagCuller.h"
#include "CommandBucketer.h"
#include "SceneManifest.h"
#include "CommandContext.h"
#include "GraphicsCommon.h"
#include "ProgramBinder.h"
#include "ProgramUtils.h"
#include "EngineProfiling.h"
#include <algorithm>
#include <cmath>

namespace Renderer
{
    void CsmShadowBackend::Initialize(uint32_t cascadeCount, bool dynamicCastersOnly)
    {
        if (m_Initialized)
            return;

        m_CascadeCount = std::clamp(cascadeCount, 1u, kMaxCascades);
        m_DynamicCastersOnly = dynamicCastersOnly;
        m_CascadeAtlas1024.Create(
            L"CSM Cascade Atlas (1024px)",
            kCascadeSize * m_CascadeCount,
            kCascadeSize);

        m_DrawIndirectSig.Reset(1);
        m_DrawIndirectSig[0].Draw();
        m_DrawIndirectSig.Finalize();

        ProgramDesc depthDesc = ProgramUtils::MakeGraphicsDesc(
            Renderer::GetModelShaderPath("VirtualGeometry/VBufferVS.slang"),
            "vertexMain",
            "depthPixelMain",
            ProgramUtils::BindlessMode::ResourceAndSamplerHeap);
        depthDesc.AddDefine("DEPTH_ONLY", "1");
        m_ShadowDepthProgram = ProgramUtils::GetProgram(depthDesc, "CsmShadow: VBufferVS DepthOnly");
        if (m_ShadowDepthProgram)
        {
            m_ShadowDepthPSO.SetRasterizerState(Graphics::RasterizerShadowTwoSided);
            m_ShadowDepthPSO.SetDepthStencilState(Graphics::DepthStateReadWrite);
            m_ShadowDepthPSO.SetBlendState(Graphics::BlendDisable);
            m_ShadowDepthPSO.SetPrimitiveTopologyType(D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE);
            m_ShadowDepthPSO.SetRenderTargetFormats(0, nullptr, SHADOW_FORMAT);
            ProgramUtils::SetProgram(m_ShadowDepthPSO, *m_ShadowDepthProgram);
            m_ShadowDepthPSO.Finalize();
        }

        m_ShadowValid = false;
        m_Initialized = true;
    }

    void CsmShadowBackend::Shutdown()
    {
        m_CascadeAtlas1024.Destroy();
        m_DrawIndirectSig.Destroy();
        m_ShadowDepthProgram.reset();
        m_ShadowValid = false;
        m_Initialized = false;
    }

    void CsmShadowBackend::PrepareShadowViews(
        GraphicsContext& ctx,
        const RenderView& view,
        const DirectionalSunParams& sun)
    {
        (void)ctx;
        if (!m_Initialized)
            Initialize();

        const ViewConstants& vc = view.GetConstants();
        const Math::Vector3 viewerPos(vc.ViewerPos.GetX(), vc.ViewerPos.GetY(), vc.ViewerPos.GetZ());
        const Math::BaseCamera* cam = view.GetCamera();
        const Math::Vector3 camForward = (cam != nullptr) ? cam->GetForwardVec() : Math::Vector3(0.0f, 0.0f, -1.0f);

        // sun.Direction points toward the sun; lightForward is the ray travel direction.
        const Math::Vector3 lightForward = Math::Normalize(-sun.Direction);
        const Math::Vector3 refUp = (std::fabs(static_cast<float>(lightForward.GetY())) > 0.99f)
            ? Math::Vector3(Math::kZUnitVector)
            : Math::Vector3(Math::kYUnitVector);
        const Math::Vector3 lightRight = Math::Normalize(Math::Cross(lightForward, refUp));
        const Math::Vector3 lightUp = Math::Cross(lightRight, lightForward);
        const Math::Matrix3 camBasis(lightRight, lightUp, -lightForward);

        for (uint32_t c = 0; c < m_CascadeCount; ++c)
        {
            const float halfExtent = m_SplitDepths[c];
            const float zHalf = std::max(halfExtent * 4.0f, 180.0f);
            const Math::Vector3 focus = viewerPos + camForward * (halfExtent * 0.45f);

            // Snap cascade center to light-space texel increments to suppress shadow shimmering.
            const float texelSize = (2.0f * halfExtent) / static_cast<float>(kCascadeSize);
            const float projX = static_cast<float>(Math::Dot(focus, lightRight));
            const float projY = static_cast<float>(Math::Dot(focus, lightUp));
            const float projZ = static_cast<float>(Math::Dot(focus, lightForward));
            const float snapX = std::floor(projX / texelSize) * texelSize;
            const float snapY = std::floor(projY / texelSize) * texelSize;
            const Math::Vector3 snappedCenter = lightRight * snapX + lightUp * snapY + lightForward * projZ;

            const Math::OrthogonalTransform camToWorld(camBasis, snappedCenter);
            const Math::Matrix4 lightView = Math::Matrix4(~camToWorld);
            const float invE = 1.0f / halfExtent;
            const float invDepth = 1.0f / (2.0f * zHalf);
            const Math::Matrix4 lightProj(
                Math::Vector4(invE, 0.0f, 0.0f, 0.0f),
                Math::Vector4(0.0f, invE, 0.0f, 0.0f),
                Math::Vector4(0.0f, 0.0f, invDepth, 0.0f),
                Math::Vector4(0.0f, 0.0f, 0.5f, 1.0f));
            m_CascadeMatrices[c] = lightProj * lightView;
        }
    }

    void CsmShadowBackend::RenderCascadeDepths(
        GraphicsContext& ctx,
        const FrameConstants& frame,
        const wchar_t* timerName)
    {
        if (!m_Initialized || m_SkipRenderForPureBaked || !m_ShadowDepthProgram)
        {
            m_ShadowValid = false;
            return;
        }

        BfsIndirectDagCuller* bfsCuller = Renderer::GetBfsDagCuller();
        if (bfsCuller == nullptr)
        {
            m_ShadowValid = false;
            return;
        }

        ScopedTimer prof(timerName, ctx);

        // Build combined indirect draw arguments for all visible meshlets from Pass 0 + Pass 1.
        bfsCuller->EmitDrawInstancedArgs(ctx, 2u);

        ctx.TransitionResource(m_CascadeAtlas1024, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        ctx.TransitionResource(bfsCuller->GetDrawInstancedArgsBuffer(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        ctx.TransitionResource(DrawCommandManager::GetVisibleMeshletBufferGPU(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        ctx.TransitionResource(DrawCommandManager::GetVisibleMeshletRasterMetaGPU(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        ctx.FlushResourceBarriers();

        ctx.ClearDepth(m_CascadeAtlas1024);
        ctx.SetDepthStencilTarget(m_CascadeAtlas1024.GetDSV());
        ctx.SetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx.SetDescriptorHeap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, Renderer::s_TextureHeap.GetHeapPointer());
        ctx.SetDescriptorHeap(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, Renderer::s_SamplerHeap.GetHeapPointer());

        for (uint32_t c = 0; c < m_CascadeCount; ++c)
        {
            D3D12_VIEWPORT vp = {};
            vp.TopLeftX = static_cast<float>(c * kCascadeSize);
            vp.TopLeftY = 0.0f;
            vp.Width = static_cast<float>(kCascadeSize);
            vp.Height = static_cast<float>(kCascadeSize);
            vp.MinDepth = 0.0f;
            vp.MaxDepth = 1.0f;

            D3D12_RECT scissor = {};
            scissor.left = static_cast<LONG>(c * kCascadeSize + 1u);
            scissor.top = 1;
            scissor.right = static_cast<LONG>((c + 1u) * kCascadeSize - 1u);
            scissor.bottom = static_cast<LONG>(kCascadeSize - 1u);
            ctx.SetViewportAndScissor(vp, scissor);

            for (uint32_t part = 0u; part < VIS_TOTAL_BUCKETS; ++part)
            {
                ProgramBinder binder(*m_ShadowDepthProgram, ctx);
                binder.SetRootSignature();
                ctx.SetPipelineState(m_ShadowDepthPSO);

                ProgramVar cb = binder["g_VBufferVS"];
                cb["ViewProjMatrix"].Set(m_CascadeMatrices[c]);
                cb["CommandStartOffset"].Set(part);
                cb["MaxVisibleMeshlets"].Set(m_MaxVisibleMeshlets);

                ProgramVar commonCb = binder["g_CommonResources"];
                commonCb["BindlessResourcesBaseIndex"].Set(frame.BindlessResourcesBaseIndex);
                commonCb["FrameIndexMod2"].Set(frame.FrameIndexMod2);
                binder.Apply();

                ctx.ExecuteIndirect(
                    m_DrawIndirectSig,
                    bfsCuller->GetDrawInstancedArgsBuffer(),
                    part * sizeof(D3D12_DRAW_ARGUMENTS),
                    1u);
            }
        }

        ctx.TransitionResource(m_CascadeAtlas1024, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        ctx.FlushResourceBarriers();
        Renderer::SetBindlessResourceDescriptor(SRV_CSM_ATLAS, m_CascadeAtlas1024.GetDepthSRV());
        m_ShadowValid = true;
    }

    void CsmShadowBackend::RenderDynamicCastersOnly(
        GraphicsContext& ctx,
        const FrameConstants& frame)
    {
        RenderCascadeDepths(ctx, frame, L"CSM Render Dynamic Casters");
    }

    void CsmShadowBackend::RenderShadows(
        GraphicsContext& ctx,
        const FrameConstants& frame)
    {
        if (!m_Initialized)
            return;

        if (m_DynamicCastersOnly)
        {
            if (!m_HasDynamicCasters)
            {
                m_ShadowValid = false;
                return;
            }
            RenderCascadeDepths(ctx, frame, L"CSM Render Hybrid");
            return;
        }

        RenderCascadeDepths(ctx, frame, L"CSM Render DynamicFallback");
    }

    void CsmShadowBackend::BindSamplingResources(
        ComputeContext& ctx,
        ProgramBinder& binder)
    {
        if (m_Initialized && m_ShadowValid)
        {
            ctx.TransitionResource(m_CascadeAtlas1024, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }

        ProgramVar csmCb = binder["g_CsmConstants"];
        if (csmCb.IsValid())
        {
            for (uint32_t c = 0; c < kMaxCascades; ++c)
                csmCb["CascadeViewProj"][c].Set(m_CascadeMatrices[c]);
            const float invW = 1.0f / static_cast<float>(kCascadeSize * m_CascadeCount);
            const float invH = 1.0f / static_cast<float>(kCascadeSize);
            csmCb["AtlasInvSize"].Set(DirectX::XMFLOAT2(invW, invH));
            csmCb["CascadeCount"].Set(m_CascadeCount);
            csmCb["Enabled"].Set((m_Initialized && m_ShadowValid) ? 1u : 0u);
            csmCb["NormalBias"].Set(0.08f);
        }
    }
}
