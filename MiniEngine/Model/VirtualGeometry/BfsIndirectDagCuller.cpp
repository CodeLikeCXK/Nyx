#include "BfsIndirectDagCuller.h"
#include "Renderer.h"
#include "CommandContext.h"
#include "CommandBucketer.h"
#include "GeometryStreaming.h"
#include "ModelInstanceManager.h"
#include "ProgramBinder.h"
#include "ProgramUtils.h"
#include "EngineProfiling.h"

namespace Renderer
{
    void BfsIndirectDagCuller::Initialize(const Graphics::DeviceCaps& caps)
    {
        if (m_Initialized)
            return;

        if (caps.IsUMA || caps.Tier == Graphics::FeatureTier::Compatibility)
        {
            m_Budget.MaxNodesCapacity = 256u * 1024u;
            m_Budget.MaxCandidateMeshlets = 1024u * 1024u;
            m_Budget.MaxVisibleMeshlets = 512u * 1024u;
            m_Budget.MaxBvhDepth = 16u;
        }
        else
        {
            m_Budget.MaxNodesCapacity = MAX_NODES;
            m_Budget.MaxCandidateMeshlets = MAX_CANDIDATE_MESHLETS;
            m_Budget.MaxVisibleMeshlets = MAX_VISIBLE_MESHLETS;
            m_Budget.MaxBvhDepth = 20u;
        }

        m_MaxBvhDepth = m_Budget.MaxBvhDepth;
        m_MaxCandidateMeshlets = m_Budget.MaxCandidateMeshlets;
        m_MaxVisibleMeshlets = m_Budget.MaxVisibleMeshlets;

        m_LevelDispatchArgsGpu.Create(L"BfsDagCull: DispatchArgs", 2u, sizeof(D3D12_DISPATCH_ARGUMENTS));
        m_DrawInstancedArgsGpu.Create(L"BfsDagCull: DrawInstancedArgs", 2u, sizeof(D3D12_DRAW_ARGUMENTS));

        const std::string shaderPath = Renderer::GetModelShaderPath("VirtualGeometry/BfsDagCull.slang");

        ProgramDesc beginPassDesc = ProgramUtils::MakeComputeDesc(
            shaderPath, "bfsBeginPassMain", ProgramUtils::BindlessMode::None);
        beginPassDesc.AddRootBufferUAV("g_TaskQueueStateUAV");
        m_BfsBeginPassProgram = ProgramUtils::GetProgram(beginPassDesc, "BfsDagCull: BeginPass");

        ProgramDesc advanceLevelDesc = ProgramUtils::MakeComputeDesc(
            shaderPath, "bfsAdvanceLevelMain", ProgramUtils::BindlessMode::None);
        advanceLevelDesc.AddRootBufferUAV("g_TaskQueueStateUAV");
        m_BfsAdvanceLevelProgram = ProgramUtils::GetProgram(advanceLevelDesc, "BfsDagCull: AdvanceLevel");

        ProgramDesc expandDesc = ProgramUtils::MakeComputeDesc(
            shaderPath, "bfsExpandNodesMain", ProgramUtils::BindlessMode::ResourceHeap);
        expandDesc.AddRootBufferUAV("g_TaskQueueStateUAV");
        expandDesc.AddRootBufferUAV("g_TaskQueueUAV");
        expandDesc.AddRootBufferUAV("g_CandidateMeshletUAV");
        expandDesc.AddRootBufferUAV("g_VisibleMeshletUAV");
        m_BfsExpandNodesProgram = ProgramUtils::GetProgram(expandDesc, "BfsDagCull: ExpandNodes");

        ProgramDesc cullMeshletsDesc = ProgramUtils::MakeComputeDesc(
            shaderPath, "bfsCullMeshletsMain", ProgramUtils::BindlessMode::ResourceHeap);
        cullMeshletsDesc.AddRootBufferUAV("g_TaskQueueStateUAV");
        cullMeshletsDesc.AddRootBufferUAV("g_TaskQueueUAV");
        cullMeshletsDesc.AddRootBufferUAV("g_CandidateMeshletUAV");
        cullMeshletsDesc.AddRootBufferUAV("g_VisibleMeshletUAV");
        m_BfsCullMeshletsProgram = ProgramUtils::GetProgram(cullMeshletsDesc, "BfsDagCull: CullMeshlets");

        ProgramDesc buildArgsDesc = ProgramUtils::MakeComputeDesc(
            shaderPath, "buildDrawInstancedArgsMain", ProgramUtils::BindlessMode::None);
        buildArgsDesc.AddRootBufferSRV("g_TaskQueueStateSRV");
        buildArgsDesc.AddRootBufferUAV("g_DrawInstancedArgsUAV");
        m_BuildDrawArgsProgram = ProgramUtils::GetProgram(buildArgsDesc, "BfsDagCull: BuildDrawArgs");

        if (m_BfsBeginPassProgram)
        {
            ProgramUtils::SetProgram(m_BfsBeginPassPSO, *m_BfsBeginPassProgram);
            m_BfsBeginPassPSO.Finalize();
        }
        if (m_BfsAdvanceLevelProgram)
        {
            ProgramUtils::SetProgram(m_BfsAdvanceLevelPSO, *m_BfsAdvanceLevelProgram);
            m_BfsAdvanceLevelPSO.Finalize();
        }
        if (m_BfsExpandNodesProgram)
        {
            ProgramUtils::SetProgram(m_BfsExpandNodesPSO, *m_BfsExpandNodesProgram);
            m_BfsExpandNodesPSO.Finalize();
        }
        if (m_BfsCullMeshletsProgram)
        {
            ProgramUtils::SetProgram(m_BfsCullMeshletsPSO, *m_BfsCullMeshletsProgram);
            m_BfsCullMeshletsPSO.Finalize();
        }
        if (m_BuildDrawArgsProgram)
        {
            ProgramUtils::SetProgram(m_BuildDrawArgsPSO, *m_BuildDrawArgsProgram);
            m_BuildDrawArgsPSO.Finalize();
        }

        m_Initialized = true;
    }

    void BfsIndirectDagCuller::Shutdown()
    {
        m_LevelDispatchArgsGpu.Destroy();
        m_DrawInstancedArgsGpu.Destroy();
        m_BfsBeginPassProgram.reset();
        m_BfsAdvanceLevelProgram.reset();
        m_BfsExpandNodesProgram.reset();
        m_BfsCullMeshletsProgram.reset();
        m_BuildDrawArgsProgram.reset();
        m_Initialized = false;
    }

    void BfsIndirectDagCuller::CullScene(
        GraphicsContext& ctx,
        const RenderView& view,
        const FrameConstants& frame,
        const HZBResources* hzb,
        uint32_t passIdx)
    {
        (void)hzb;
        if (!m_Initialized || !m_BfsExpandNodesProgram || !m_BfsCullMeshletsProgram)
            return;

        ScopedTimer prof(L"BFS Indirect DAG Cull (SM 6.2)", ctx);
        ComputeContext& computeCtx = ctx.GetComputeContext();
        computeCtx.SetDescriptorHeap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, Renderer::s_TextureHeap.GetHeapPointer());
        computeCtx.SetDescriptorHeap(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, Renderer::s_SamplerHeap.GetHeapPointer());

        computeCtx.TransitionResource(DrawCommandManager::GetTaskQueueStateGPU(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        computeCtx.TransitionResource(DrawCommandManager::GetTaskQueueGPU(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        computeCtx.TransitionResource(DrawCommandManager::GetCandidateMeshletGPU(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        computeCtx.TransitionResource(DrawCommandManager::GetVisibleMeshletBufferGPU(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        computeCtx.TransitionResource(GeometryStreaming::m_GeometryStreamingRequestMaskGPU, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        computeCtx.FlushResourceBarriers();

        const ViewConstants& vc = view.GetConstants();
        const uint32_t maxGroupsPerLevel = 64u;

        auto bindBfsConstants = [&](ProgramBinder& binder, uint32_t depthLevel)
        {
            ProgramVar cb = binder["g_BfsDagCull"];
            cb["ViewProjMatrix"].Set(vc.ViewProjMatrix);
            cb["ViewerPos"].Set(vc.ViewerPos);
            cb["LodScale"].Set(vc.LodScale);
            cb["PixelErrorThreshold"].Set(Renderer::GetPixelErrorThreshold() * GeometryStreaming::GetAdaptiveLodScale());
            cb["ViewportWidth"].Set(vc.ViewportWidth);
            cb["ViewportHeight"].Set(vc.ViewportHeight);
            cb["PassIndex"].Set(passIdx);
            cb["BvhLevel"].Set(depthLevel);
            cb["MaxNodesCapacity"].Set(m_Budget.MaxNodesCapacity);
            cb["MaxCandidateMeshlets"].Set(m_MaxCandidateMeshlets);
            cb["MaxVisibleMeshlets"].Set(m_MaxVisibleMeshlets);
        };

        if (m_BfsBeginPassProgram)
        {
            ProgramBinder binder(*m_BfsBeginPassProgram, computeCtx);
            binder.SetRootSignature();
            computeCtx.SetPipelineState(m_BfsBeginPassPSO);
            bindBfsConstants(binder, 0u);
            binder["g_TaskQueueStateUAV"].SetRootBufferUAV(DrawCommandManager::GetTaskQueueStateGPU());
            binder.Apply();
            computeCtx.Dispatch(1u, 1u, 1u);
            computeCtx.InsertUAVBarrier(DrawCommandManager::GetTaskQueueStateGPU());
        }

        for (uint32_t depthLevel = 0; depthLevel < m_MaxBvhDepth; ++depthLevel)
        {
            ProgramBinder binder(*m_BfsExpandNodesProgram, computeCtx);
            binder.SetRootSignature();
            computeCtx.SetPipelineState(m_BfsExpandNodesPSO);
            bindBfsConstants(binder, depthLevel);

            ProgramVar commonCb = binder["g_CommonResources"];
            commonCb["BindlessResourcesBaseIndex"].Set(frame.BindlessResourcesBaseIndex);
            commonCb["FrameIndexMod2"].Set(frame.FrameIndexMod2);

            binder["g_TaskQueueStateUAV"].SetRootBufferUAV(DrawCommandManager::GetTaskQueueStateGPU());
            binder["g_TaskQueueUAV"].SetRootBufferUAV(DrawCommandManager::GetTaskQueueGPU());
            binder["g_CandidateMeshletUAV"].SetRootBufferUAV(DrawCommandManager::GetCandidateMeshletGPU());
            binder["g_VisibleMeshletUAV"].SetRootBufferUAV(DrawCommandManager::GetVisibleMeshletBufferGPU());
            binder.Apply();

            computeCtx.Dispatch1D(maxGroupsPerLevel * DAG_CULL_GROUP_SIZE, DAG_CULL_GROUP_SIZE);
            computeCtx.InsertUAVBarrier(DrawCommandManager::GetTaskQueueStateGPU());
            computeCtx.InsertUAVBarrier(DrawCommandManager::GetTaskQueueGPU());

            if (m_BfsAdvanceLevelProgram)
            {
                ProgramBinder advBinder(*m_BfsAdvanceLevelProgram, computeCtx);
                advBinder.SetRootSignature();
                computeCtx.SetPipelineState(m_BfsAdvanceLevelPSO);
                bindBfsConstants(advBinder, depthLevel);
                advBinder["g_TaskQueueStateUAV"].SetRootBufferUAV(DrawCommandManager::GetTaskQueueStateGPU());
                advBinder.Apply();
                computeCtx.Dispatch(1u, 1u, 1u);
                computeCtx.InsertUAVBarrier(DrawCommandManager::GetTaskQueueStateGPU());
            }
        }

        {
            ProgramBinder binder(*m_BfsCullMeshletsProgram, computeCtx);
            binder.SetRootSignature();
            computeCtx.SetPipelineState(m_BfsCullMeshletsPSO);

            ProgramVar cb = binder["g_BfsDagCull"];
            cb["ViewProjMatrix"].Set(vc.ViewProjMatrix);
            cb["ViewerPos"].Set(vc.ViewerPos);
            cb["LodScale"].Set(vc.LodScale);
            cb["PixelErrorThreshold"].Set(Renderer::GetPixelErrorThreshold() * GeometryStreaming::GetAdaptiveLodScale());
            cb["ViewportWidth"].Set(vc.ViewportWidth);
            cb["ViewportHeight"].Set(vc.ViewportHeight);
            cb["PassIndex"].Set(passIdx);
            cb["BvhLevel"].Set(0u);
            cb["MaxNodesCapacity"].Set(m_Budget.MaxNodesCapacity);
            cb["MaxCandidateMeshlets"].Set(m_MaxCandidateMeshlets);
            cb["MaxVisibleMeshlets"].Set(m_MaxVisibleMeshlets);

            ProgramVar commonCb = binder["g_CommonResources"];
            commonCb["BindlessResourcesBaseIndex"].Set(frame.BindlessResourcesBaseIndex);
            commonCb["FrameIndexMod2"].Set(frame.FrameIndexMod2);

            binder["g_TaskQueueStateUAV"].SetRootBufferUAV(DrawCommandManager::GetTaskQueueStateGPU());
            binder["g_TaskQueueUAV"].SetRootBufferUAV(DrawCommandManager::GetTaskQueueGPU());
            binder["g_CandidateMeshletUAV"].SetRootBufferUAV(DrawCommandManager::GetCandidateMeshletGPU());
            binder["g_VisibleMeshletUAV"].SetRootBufferUAV(DrawCommandManager::GetVisibleMeshletBufferGPU());
            binder.Apply();

            computeCtx.Dispatch1D(maxGroupsPerLevel * DAG_CULL_GROUP_SIZE, DAG_CULL_GROUP_SIZE);
        }

        EmitDrawInstancedArgs(ctx, passIdx);
    }

    void BfsIndirectDagCuller::EmitDrawInstancedArgs(GraphicsContext& ctx, uint32_t passIdx)
    {
        if (!m_Initialized || !m_BuildDrawArgsProgram)
            return;

        ComputeContext& computeCtx = ctx.GetComputeContext();
        computeCtx.TransitionResource(DrawCommandManager::GetTaskQueueStateGPU(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        computeCtx.TransitionResource(m_DrawInstancedArgsGpu, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        computeCtx.FlushResourceBarriers();

        ProgramBinder binder(*m_BuildDrawArgsProgram, computeCtx);
        binder.SetRootSignature();
        computeCtx.SetPipelineState(m_BuildDrawArgsPSO);

        ProgramVar cb = binder["g_BfsDagCull"];
        cb["PassIndex"].Set(passIdx);
        cb["MaxVisibleMeshlets"].Set(m_MaxVisibleMeshlets);

        binder["g_TaskQueueStateSRV"].SetRootBufferSRV(DrawCommandManager::GetTaskQueueStateGPU());
        binder["g_DrawInstancedArgsUAV"].SetRootBufferUAV(m_DrawInstancedArgsGpu);
        binder.Apply();

        computeCtx.Dispatch(1u, 1u, 1u);
        computeCtx.TransitionResource(m_DrawInstancedArgsGpu, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    }
}
