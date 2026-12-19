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

        m_OpaqueCmdIndicesGpu.Create(L"VisRasterizer: OpaqueCmdIndices", maxVisibleMeshlets, sizeof(uint32_t));
        m_AlphaCmdIndicesGpu.Create(L"VisRasterizer: AlphaCmdIndices", maxVisibleMeshlets, sizeof(uint32_t));
        m_SplitDrawArgsGpu.Create(L"VisRasterizer: SplitDrawArgs", 2u, sizeof(D3D12_DRAW_ARGUMENTS));

        m_DrawIndirectSig.Reset(1);
        m_DrawIndirectSig[0].Draw();
        m_DrawIndirectSig.Finalize();

        const std::string bfsPath = Renderer::GetModelShaderPath("VirtualGeometry/BfsDagCull.slang");
        ProgramDesc splitDesc = ProgramUtils::MakeComputeDesc(
            bfsPath, "splitVisibleQueueMain", ProgramUtils::BindlessMode::ResourceHeap);
        splitDesc.AddRootBufferSRV("g_TaskQueueStateSRV");
        splitDesc.AddRootBufferUAV("g_OpaqueCmdIndicesUAV");
        splitDesc.AddRootBufferUAV("g_AlphaCmdIndicesUAV");
        splitDesc.AddRootBufferUAV("g_SplitDrawArgsUAV");
        m_SplitQueueProgram = ProgramUtils::GetProgram(splitDesc, "BfsDagCull: SplitVisibleQueue");
        if (m_SplitQueueProgram)
        {
            ProgramUtils::SetProgram(m_SplitQueuePSO, *m_SplitQueueProgram);
            m_SplitQueuePSO.Finalize();
        }

        const std::string shaderPath = Renderer::GetModelShaderPath("VirtualGeometry/VBufferVS.slang");

        ProgramDesc opaqueDesc = ProgramUtils::MakeGraphicsDesc(
            shaderPath,
            "vertexMain",
            "pixelMain",
            ProgramUtils::BindlessMode::ResourceAndSamplerHeap);
        opaqueDesc.AddRootBufferSRV("g_CommandIndexList");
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
        m_OpaqueCmdIndicesGpu.Destroy();
        m_AlphaCmdIndicesGpu.Destroy();
        m_SplitDrawArgsGpu.Destroy();
        m_DrawIndirectSig.Destroy();
        m_OpaqueProgram.reset();
        m_AlphaTestProgram.reset();
        m_SplitQueueProgram.reset();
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

    void VertexPullingVisRasterizer::SplitAlphaTestQueue(
        GraphicsContext& ctx,
        const FrameConstants& frame,
        uint32_t passIdx)
    {
        if (!m_SplitQueueProgram)
            return;

        ComputeContext& computeCtx = ctx.GetComputeContext();
        computeCtx.TransitionResource(DrawCommandManager::GetTaskQueueStateGPU(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        computeCtx.TransitionResource(DrawCommandManager::GetVisibleMeshletBufferGPU(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        computeCtx.TransitionResource(m_OpaqueCmdIndicesGpu, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        computeCtx.TransitionResource(m_AlphaCmdIndicesGpu, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        computeCtx.TransitionResource(m_SplitDrawArgsGpu, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        computeCtx.FlushResourceBarriers();

        computeCtx.ClearBufferUAV(m_SplitDrawArgsGpu, 2u * sizeof(D3D12_DRAW_ARGUMENTS), 0u);
        computeCtx.InsertUAVBarrier(m_SplitDrawArgsGpu);

        computeCtx.SetDescriptorHeap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, Renderer::s_TextureHeap.GetHeapPointer());
        computeCtx.SetDescriptorHeap(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, Renderer::s_SamplerHeap.GetHeapPointer());

        ProgramBinder binder(*m_SplitQueueProgram, computeCtx);
        binder.SetRootSignature();
        computeCtx.SetPipelineState(m_SplitQueuePSO);

        ProgramVar cb = binder["g_BfsDagCull"];
        cb["PassIndex"].Set(passIdx);
        cb["MaxVisibleMeshlets"].Set(m_MaxVisibleMeshlets);

        ProgramVar commonCb = binder["g_CommonResources"];
        commonCb["BindlessResourcesBaseIndex"].Set(frame.BindlessResourcesBaseIndex);
        commonCb["FrameIndexMod2"].Set(frame.FrameIndexMod2);

        binder["g_TaskQueueStateSRV"].SetRootBufferSRV(DrawCommandManager::GetTaskQueueStateGPU());
        binder["g_OpaqueCmdIndicesUAV"].SetRootBufferUAV(m_OpaqueCmdIndicesGpu);
        binder["g_AlphaCmdIndicesUAV"].SetRootBufferUAV(m_AlphaCmdIndicesGpu);
        binder["g_SplitDrawArgsUAV"].SetRootBufferUAV(m_SplitDrawArgsGpu);
        binder.Apply();

        computeCtx.Dispatch1D(64u * DAG_CULL_GROUP_SIZE, DAG_CULL_GROUP_SIZE);

        computeCtx.TransitionResource(m_OpaqueCmdIndicesGpu, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        computeCtx.TransitionResource(m_AlphaCmdIndicesGpu, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        computeCtx.TransitionResource(m_SplitDrawArgsGpu, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    }

    void VertexPullingVisRasterizer::RasterizeVisibility(
        GraphicsContext& ctx,
        const RenderView& view,
        const FrameConstants& frame,
        uint32_t passIdx)
    {
        if (!m_Initialized || !m_OpaqueProgram || !m_SplitQueueProgram || m_DrawArgsBuffer == nullptr)
            return;

        ScopedTimer prof(L"Vertex Pulling VisBuffer (SM 6.2)", ctx);
        const ViewConstants& vc = view.GetConstants();
        EnsureTargets(vc.ViewportWidth, vc.ViewportHeight);

        SplitAlphaTestQueue(ctx, frame, passIdx);

        ctx.TransitionResource(m_VisBufferR32, D3D12_RESOURCE_STATE_RENDER_TARGET);
        ctx.TransitionResource(g_SceneDepthBuffer, D3D12_RESOURCE_STATE_DEPTH_WRITE);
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

        // Pass A: Opaque single-sided geometry (no discard, HW backface cull, full Early-Z / LRZ).
        {
            ProgramBinder binder(*m_OpaqueProgram, ctx);
            binder.SetRootSignature();
            ctx.SetPipelineState(m_OpaqueVsPsPSO);

            ProgramVar cb = binder["g_VBufferVS"];
            cb["ViewProjMatrix"].Set(vc.ViewProjMatrix);
            cb["CommandStartOffset"].Set(passIdx);
            cb["MaxVisibleMeshlets"].Set(m_MaxVisibleMeshlets);

            ProgramVar commonCb = binder["g_CommonResources"];
            commonCb["BindlessResourcesBaseIndex"].Set(frame.BindlessResourcesBaseIndex);
            commonCb["FrameIndexMod2"].Set(frame.FrameIndexMod2);
            binder["g_CommandIndexList"].SetRootBufferSRV(m_OpaqueCmdIndicesGpu);
            binder.Apply();

            ctx.ExecuteIndirect(m_DrawIndirectSig, m_SplitDrawArgsGpu, 0u, 1u);
        }

        // Pass B: Alpha-test / two-sided / mirrored geometry (two-sided + discard).
        if (m_AlphaTestProgram)
        {
            ProgramBinder binder(*m_AlphaTestProgram, ctx);
            binder.SetRootSignature();
            ctx.SetPipelineState(m_AlphaTestVsPsPSO);

            ProgramVar cb = binder["g_VBufferVS"];
            cb["ViewProjMatrix"].Set(vc.ViewProjMatrix);
            cb["CommandStartOffset"].Set(passIdx);
            cb["MaxVisibleMeshlets"].Set(m_MaxVisibleMeshlets);

            ProgramVar commonCb = binder["g_CommonResources"];
            commonCb["BindlessResourcesBaseIndex"].Set(frame.BindlessResourcesBaseIndex);
            commonCb["FrameIndexMod2"].Set(frame.FrameIndexMod2);
            binder["g_CommandIndexList"].SetRootBufferSRV(m_AlphaCmdIndicesGpu);
            binder.Apply();

            ctx.ExecuteIndirect(m_DrawIndirectSig, m_SplitDrawArgsGpu, sizeof(D3D12_DRAW_ARGUMENTS), 1u);
        }
    }
}
