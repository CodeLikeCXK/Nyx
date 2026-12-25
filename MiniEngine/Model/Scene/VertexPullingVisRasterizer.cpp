#include "VertexPullingVisRasterizer.h"
#include "Renderer.h"
#include "BufferManager.h"
#include "CommandContext.h"
#include "CommandBucketer.h"
#include "GraphicsCommon.h"
#include "ProgramBinder.h"
#include "ProgramUtils.h"
#include "EngineProfiling.h"

namespace Renderer
{
    using namespace Graphics;

    void VertexPullingVisRasterizer::Initialize(uint32_t maxVisibleMeshlets)
    {
        if (m_Initialized)
            return;

        m_MaxVisibleMeshlets = maxVisibleMeshlets;

        m_DrawIndirectSig.Reset(1);
        m_DrawIndirectSig[0].Draw();
        m_DrawIndirectSig.Finalize();

        const std::string shaderPath = Renderer::GetModelShaderPath("VirtualGeometry/VBufferVS.slang");

        ProgramDesc opaqueDesc = ProgramUtils::MakeGraphicsDesc(
            shaderPath,
            "vertexMain",
            "pixelMain",
            ProgramUtils::BindlessMode::ResourceAndSamplerHeap);
        m_OpaqueProgram = ProgramUtils::GetProgram(opaqueDesc, "VisRasterizer: VBufferVS Opaque");
        if (m_OpaqueProgram)
        {
            // Zero-discard opaque fast path: enable hardware backface culling and Early-Z/LRZ.
            m_OpaqueVsPsPSO.SetRasterizerState(RasterizerDefault);
            m_OpaqueVsPsPSO.SetDepthStencilState(DepthStateReadWrite);
            m_OpaqueVsPsPSO.SetBlendState(BlendDisable);
            m_OpaqueVsPsPSO.SetPrimitiveTopologyType(D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE);
            DXGI_FORMAT rtFormat = DXGI_FORMAT_R32_UINT;
            m_OpaqueVsPsPSO.SetRenderTargetFormats(1, &rtFormat, g_SceneDepthBuffer.GetFormat());
            ProgramUtils::SetProgram(m_OpaqueVsPsPSO, *m_OpaqueProgram);
            m_OpaqueVsPsPSO.Finalize();
        }

        ProgramDesc alphaDesc = opaqueDesc;
        alphaDesc.AddDefine("ALPHA_TEST", "1");
        m_AlphaTestProgram = ProgramUtils::GetProgram(alphaDesc, "VisRasterizer: VBufferVS AlphaTest");
        if (m_AlphaTestProgram)
        {
            m_AlphaTestVsPsPSO.SetRasterizerState(RasterizerTwoSided);
            m_AlphaTestVsPsPSO.SetDepthStencilState(DepthStateReadWrite);
            m_AlphaTestVsPsPSO.SetBlendState(BlendDisable);
            m_AlphaTestVsPsPSO.SetPrimitiveTopologyType(D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE);
            DXGI_FORMAT rtFormat = DXGI_FORMAT_R32_UINT;
            m_AlphaTestVsPsPSO.SetRenderTargetFormats(1, &rtFormat, g_SceneDepthBuffer.GetFormat());
            ProgramUtils::SetProgram(m_AlphaTestVsPsPSO, *m_AlphaTestProgram);
            m_AlphaTestVsPsPSO.Finalize();
        }

        EnsureTargets(g_SceneColorBuffer.GetWidth(), g_SceneColorBuffer.GetHeight());
        m_Initialized = true;
    }

    void VertexPullingVisRasterizer::Shutdown()
    {
        m_VisBufferR32.Destroy();
        m_DrawIndirectSig.Destroy();
        m_OpaqueProgram.reset();
        m_AlphaTestProgram.reset();
        m_DrawArgsBuffer = nullptr;
        m_Initialized = false;
    }

    void VertexPullingVisRasterizer::EnsureTargets(uint32_t width, uint32_t height)
    {
        if (width == 0 || height == 0)
            return;

        if (m_VisBufferR32.GetResource() != nullptr &&
            m_VisBufferR32.GetWidth() == width &&
            m_VisBufferR32.GetHeight() == height)
        {
            return;
        }

        m_VisBufferR32.Create(L"VisBuffer R32_UINT (SM 6.2)", width, height, 1, DXGI_FORMAT_R32_UINT);
    }

    void VertexPullingVisRasterizer::SplitAlphaTestQueue(GraphicsContext& ctx)
    {
        // Partitioning is now performed in-place inside bfsCullMeshletsMain (zero extra compute pass).
        (void)ctx;
    }

    void VertexPullingVisRasterizer::RasterizeVisibility(
        GraphicsContext& ctx,
        const RenderView& view,
        const FrameConstants& frame,
        uint32_t passIdx)
    {
        if (!m_Initialized || !m_OpaqueProgram || m_DrawArgsBuffer == nullptr)
            return;

        ScopedTimer prof(L"Vertex Pulling VisBuffer (SM 6.2)", ctx);
        const ViewConstants& vc = view.GetConstants();
        EnsureTargets(vc.ViewportWidth, vc.ViewportHeight);

        ctx.TransitionResource(m_VisBufferR32, D3D12_RESOURCE_STATE_RENDER_TARGET);
        ctx.TransitionResource(g_SceneDepthBuffer, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        ctx.TransitionResource(*m_DrawArgsBuffer, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        ctx.TransitionResource(DrawCommandManager::GetTaskQueueStateGPU(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        ctx.TransitionResource(DrawCommandManager::GetVisibleMeshletBufferGPU(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        ctx.TransitionResource(DrawCommandManager::GetVisibleMeshletRasterMetaGPU(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        ctx.FlushResourceBarriers();

        if (passIdx == 0)
        {
            const float clearVal[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            m_VisBufferR32.SetClearColor(Color(clearVal[0], clearVal[1], clearVal[2], clearVal[3]));
            ctx.ClearColor(m_VisBufferR32);
            ctx.ClearDepth(g_SceneDepthBuffer);
        }

        ctx.SetRenderTarget(m_VisBufferR32.GetRTV(), g_SceneDepthBuffer.GetDSV());
        ctx.SetViewportAndScissor(view.GetViewport(), view.GetScissor());
        ctx.SetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx.SetDescriptorHeap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, Renderer::s_TextureHeap.GetHeapPointer());
        ctx.SetDescriptorHeap(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, Renderer::s_SamplerHeap.GetHeapPointer());

        // Pass A: Opaque single-sided unflipped geometry (buckets 0..2: <=32, <=64, <=84 tris) — zero discard, HW backface cull, full Early-Z/LRZ.
        {
            ScopedTimer _tOpaque(L"Vis Opaque Raster", ctx);
            for (uint32_t b = 0u; b < VIS_TRI_BUCKETS_PER_QUEUE; ++b)
            {
                ProgramBinder binder(*m_OpaqueProgram, ctx);
                binder.SetRootSignature();
                ctx.SetPipelineState(m_OpaqueVsPsPSO);

                ProgramVar cb = binder["g_VBufferVS"];
                cb["ViewProjMatrix"].Set(vc.ViewProjMatrix);
                cb["CommandStartOffset"].Set(passIdx * VIS_TOTAL_BUCKETS + b);
                cb["MaxVisibleMeshlets"].Set(m_MaxVisibleMeshlets);

                ProgramVar commonCb = binder["g_CommonResources"];
                commonCb["BindlessResourcesBaseIndex"].Set(frame.BindlessResourcesBaseIndex);
                commonCb["FrameIndexMod2"].Set(frame.FrameIndexMod2);
                binder.Apply();

                ctx.ExecuteIndirect(m_DrawIndirectSig, *m_DrawArgsBuffer, b * sizeof(D3D12_DRAW_ARGUMENTS), 1u);
            }
        }

        // Pass B: Alpha-test / two-sided / mirrored geometry (buckets 3..5: <=32, <=64, <=84 tris).
        if (m_AlphaTestProgram)
        {
            ScopedTimer _tAlpha(L"Vis AlphaTest/2Sided Raster", ctx);
            for (uint32_t b = VIS_TRI_BUCKETS_PER_QUEUE; b < VIS_TOTAL_BUCKETS; ++b)
            {
                ProgramBinder binder(*m_AlphaTestProgram, ctx);
                binder.SetRootSignature();
                ctx.SetPipelineState(m_AlphaTestVsPsPSO);

                ProgramVar cb = binder["g_VBufferVS"];
                cb["ViewProjMatrix"].Set(vc.ViewProjMatrix);
                cb["CommandStartOffset"].Set(passIdx * VIS_TOTAL_BUCKETS + b);
                cb["MaxVisibleMeshlets"].Set(m_MaxVisibleMeshlets);

                ProgramVar commonCb = binder["g_CommonResources"];
                commonCb["BindlessResourcesBaseIndex"].Set(frame.BindlessResourcesBaseIndex);
                commonCb["FrameIndexMod2"].Set(frame.FrameIndexMod2);
                binder.Apply();

                ctx.ExecuteIndirect(m_DrawIndirectSig, *m_DrawArgsBuffer, b * sizeof(D3D12_DRAW_ARGUMENTS), 1u);
            }
        }

        SplitAlphaTestQueue(ctx);
    }
}
