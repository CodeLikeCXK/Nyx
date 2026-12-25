#include "BfsIndirectDagCuller.h"
#include "Renderer.h"
#include "CommandContext.h"
#include "CommandBucketer.h"
#include "GeometryStreaming.h"
#include "ModelInstanceManager.h"
#include "ProgramBinder.h"
#include "ProgramUtils.h"
#include "EngineProfiling.h"
#include "EngineTuning.h"
#include "GraphicsCore.h"
#include "Display.h"
#include <algorithm>

namespace
{
    BoolVar s_EnableDualCurveLod("Renderer/Dual LOD/Enable Dual Curve", true);
    NumVar s_LodErrorNear("Renderer/Dual LOD/Error Near (px)", 1.40f, 0.25f, 8.0f, 0.25f);
    NumVar s_LodErrorFar("Renderer/Dual LOD/Error Far (px)", 4.25f, 0.50f, 16.0f, 0.25f);
    NumVar s_LodDistNear("Renderer/Dual LOD/Dist Near (m)", 14.0f, 1.0f, 100.0f, 1.0f);
    NumVar s_LodDistFar("Renderer/Dual LOD/Dist Far (m)", 75.0f, 10.0f, 300.0f, 5.0f);
    NumVar s_NearAdaptiveWeight("Renderer/Dual LOD/Near Adaptive Weight", 0.20f, 0.0f, 1.0f, 0.05f);

    BoolVar s_EnableFrameTimeLod("Renderer/FrameTime LOD/Enable", true);
    NumVar s_TargetMainRenderMs("Renderer/FrameTime LOD/Target Main Render (ms)", 24.0f, 8.0f, 50.0f, 1.0f);
    NumVar s_MaxFrameTimeLodScale("Renderer/FrameTime LOD/Max Scale", 2.75f, 1.0f, 5.0f, 0.25f);

    BoolVar s_EnableNodeHzbCull("Renderer/BFS/Enable Node HZB Cull", true);
    BoolVar s_EnableMeshletHzbCull("Renderer/BFS/Enable Meshlet HZB Cull", true);
    BoolVar s_EnableBfsDebugStats("Renderer/BFS/Enable Debug Stats", false);
    NumVar s_MinMeshletExtentPx("Renderer/BFS/Min Meshlet Extent (px)", 1.0f, 0.25f, 16.0f, 0.25f);
    NumVar s_MinNodeExtentPx("Renderer/BFS/Min Node Extent (px)", 0.5f, 0.0f, 16.0f, 0.25f);
    BoolVar s_LodBeforePrevHzb("Renderer/BFS/LOD Before PrevHZB", true);
    BoolVar s_UsePass1OcclusionMask("Renderer/BFS/Use Pass1 Occlusion Mask", true);
    BoolVar s_EnableTieredCull("Renderer/BFS/Enable Tiered Cull", true);
    NumVar s_Tier2LodScale("Renderer/BFS/Tier2 LOD Scale", 1.65f, 1.0f, 4.0f, 0.05f);
    NumVar s_Tier3LodScale("Renderer/BFS/Tier3 LOD Scale", 2.40f, 1.0f, 6.0f, 0.10f);
    NumVar s_Tier2MinExtentPx("Renderer/BFS/Tier2 Min Extent (px)", 2.0f, 0.5f, 8.0f, 0.25f);
    NumVar s_Tier3MinExtentPx("Renderer/BFS/Tier3 Min Extent (px)", 3.25f, 0.5f, 12.0f, 0.25f);
}

namespace Renderer
{
    void BfsIndirectDagCuller::SetCliOverrides(int nodeHzb, int meshletHzb, int debugStats, int lodBeforeHzb, int pass1Mask, int tieredCull)
    {
        if (nodeHzb == 0) s_EnableNodeHzbCull = false;
        else if (nodeHzb == 1) s_EnableNodeHzbCull = true;

        if (meshletHzb == 0) s_EnableMeshletHzbCull = false;
        else if (meshletHzb == 1) s_EnableMeshletHzbCull = true;

        if (debugStats == 0) s_EnableBfsDebugStats = false;
        else if (debugStats == 1) s_EnableBfsDebugStats = true;

        if (lodBeforeHzb == 0) s_LodBeforePrevHzb = false;
        else if (lodBeforeHzb == 1) s_LodBeforePrevHzb = true;

        if (pass1Mask == 0) s_UsePass1OcclusionMask = false;
        else if (pass1Mask == 1) s_UsePass1OcclusionMask = true;

        if (tieredCull == 0) s_EnableTieredCull = false;
        else if (tieredCull == 1) s_EnableTieredCull = true;
    }

    bool BfsIndirectDagCuller::IsNodeHzbEnabled()
    {
        return static_cast<bool>(s_EnableNodeHzbCull);
    }

    bool BfsIndirectDagCuller::IsMeshletHzbEnabled()
    {
        return static_cast<bool>(s_EnableMeshletHzbCull);
    }

    bool BfsIndirectDagCuller::IsDebugStatsEnabled()
    {
        return static_cast<bool>(s_EnableBfsDebugStats);
    }

    bool BfsIndirectDagCuller::IsLodBeforeHzbEnabled()
    {
        return static_cast<bool>(s_LodBeforePrevHzb);
    }

    bool BfsIndirectDagCuller::IsPass1MaskEnabled()
    {
        return static_cast<bool>(s_UsePass1OcclusionMask);
    }

    bool BfsIndirectDagCuller::IsTieredCullEnabled()
    {
        return static_cast<bool>(s_EnableTieredCull);
    }

    void BfsIndirectDagCuller::Initialize(const Graphics::DeviceCaps& caps)
    {
        if (m_Initialized)
            return;

        if (caps.IsUMA || caps.Tier == Graphics::FeatureTier::Compatibility)
        {
            m_Budget.MaxNodesCapacity = std::min<uint32_t>(1024u * 1024u, MAX_NODES / 2u);
            m_Budget.MaxCandidateMeshlets = std::min<uint32_t>(1024u * 1024u, MAX_CANDIDATE_MESHLETS / 4u);
            m_Budget.MaxVisibleMeshlets = 1024u * 1024u;
            m_Budget.MaxBvhDepth = 16u;
        }
        else
        {
            m_Budget.MaxNodesCapacity = MAX_NODES / 2u;
            m_Budget.MaxCandidateMeshlets = MAX_CANDIDATE_MESHLETS / 4u;
            m_Budget.MaxVisibleMeshlets = MAX_VISIBLE_MESHLETS;
            m_Budget.MaxBvhDepth = 20u;
        }

        m_MaxBvhDepth = m_Budget.MaxBvhDepth;
        m_MaxCandidateMeshlets = m_Budget.MaxCandidateMeshlets;
        m_MaxVisibleMeshlets = m_Budget.MaxVisibleMeshlets;
        m_MinScreenExtentPixels = 1.0f;

        SamplerDesc pointSamplerDesc;
        pointSamplerDesc.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
        pointSamplerDesc.SetTextureAddressMode(D3D12_TEXTURE_ADDRESS_MODE_CLAMP);

        m_LevelDispatchArgsGpu.Create(L"BfsDagCull: DispatchArgs", 2u, sizeof(D3D12_DISPATCH_ARGUMENTS));
        m_DrawInstancedArgsGpu.Create(L"BfsDagCull: DrawInstancedArgs", VIS_TOTAL_BUCKETS, sizeof(D3D12_DRAW_ARGUMENTS));

        const std::string shaderPath = Renderer::GetModelShaderPath("VirtualGeometry/BfsDagCull.slang");

        ProgramDesc beginPassDesc = ProgramUtils::MakeComputeDesc(
            shaderPath, "bfsBeginPassMain", ProgramUtils::BindlessMode::None);
        beginPassDesc.AddRootBufferUAV("g_TaskQueueStateUAV");
        beginPassDesc.AddRootBufferUAV("g_LevelDispatchArgsUAV");
        m_BfsBeginPassProgram = ProgramUtils::GetProgram(beginPassDesc, "BfsDagCull: BeginPass");

        ProgramDesc advanceLevelDesc = ProgramUtils::MakeComputeDesc(
            shaderPath, "bfsAdvanceLevelMain", ProgramUtils::BindlessMode::None);
        advanceLevelDesc.AddRootBufferUAV("g_TaskQueueStateUAV");
        advanceLevelDesc.AddRootBufferUAV("g_LevelDispatchArgsUAV");
        m_BfsAdvanceLevelProgram = ProgramUtils::GetProgram(advanceLevelDesc, "BfsDagCull: AdvanceLevel");

        ProgramDesc expandDesc = ProgramUtils::MakeComputeDesc(
            shaderPath, "bfsExpandNodesMain", ProgramUtils::BindlessMode::ResourceHeap);
        expandDesc.AddStaticSampler("g_HZBSampler", pointSamplerDesc);
        expandDesc.AddRootBufferUAV("g_TaskQueueStateUAV");
        expandDesc.AddRootBufferUAV("g_TaskQueueUAV");
        expandDesc.AddRootBufferUAV("g_CandidateMeshletUAV");
        expandDesc.AddRootBufferUAV("g_VisibleMeshletUAV");
        m_BfsExpandNodesProgram = ProgramUtils::GetProgram(expandDesc, "BfsDagCull: ExpandNodes");

        ProgramDesc cullMeshletsDesc = ProgramUtils::MakeComputeDesc(
            shaderPath, "bfsCullMeshletsMain", ProgramUtils::BindlessMode::ResourceHeap);
        cullMeshletsDesc.AddStaticSampler("g_HZBSampler", pointSamplerDesc);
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

        for (uint32_t i = 0u; i < 3u; ++i)
        {
            m_StatsReadback[i].Create(L"BfsDagCull: StatsReadback", 1u, sizeof(QueueState));
            m_StatsReadbackFrame[i] = UINT64_MAX;
        }
        m_LastVisCullStats = {};

        m_Initialized = true;
    }

    void BfsIndirectDagCuller::Shutdown()
    {
        for (uint32_t i = 0u; i < 3u; ++i)
        {
            m_StatsReadback[i].Destroy();
            m_StatsReadbackFrame[i] = UINT64_MAX;
        }
        m_LastVisCullStats = {};
        m_LevelDispatchArgsGpu.Destroy();
        m_DrawInstancedArgsGpu.Destroy();
        m_BfsBeginPassProgram.reset();
        m_BfsAdvanceLevelProgram.reset();
        m_BfsExpandNodesProgram.reset();
        m_BfsCullMeshletsProgram.reset();
        m_BuildDrawArgsProgram.reset();
        m_LastLodUpdateFrame = UINT64_MAX;
        m_SmoothedMainRenderMs = 0.0f;
        m_FrameTimeLodScale = 1.0f;
        m_Initialized = false;
    }

    void BfsIndirectDagCuller::UpdateFrameTimeLodScale()
    {
        const uint64_t frameCount = Graphics::GetFrameCount();
        if (m_LastLodUpdateFrame == frameCount)
            return;
        m_LastLodUpdateFrame = frameCount;

        if (!static_cast<bool>(s_EnableFrameTimeLod))
        {
            m_FrameTimeLodScale = 1.0f;
            m_SmoothedMainRenderMs = 0.0f;
            return;
        }

        float measuredMs = EngineProfiling::GetBlockGpuTimeMs(L"Main Render");
        if (measuredMs <= 0.05f)
            measuredMs = EngineProfiling::GetTotalGpuTimeMs();

        if (measuredMs > 0.05f && measuredMs < 2000.0f)
        {
            m_SmoothedMainRenderMs = (m_SmoothedMainRenderMs <= 0.0f)
                ? measuredMs
                : (0.85f * m_SmoothedMainRenderMs + 0.15f * measuredMs);

            const float targetMs = std::max(static_cast<float>(s_TargetMainRenderMs), 4.0f);
            const float maxScale = std::max(static_cast<float>(s_MaxFrameTimeLodScale), 1.0f);

            if (m_SmoothedMainRenderMs > targetMs * 1.05f)
                m_FrameTimeLodScale = std::min(maxScale, m_FrameTimeLodScale + 0.04f);
            else if (m_SmoothedMainRenderMs < targetMs * 0.90f)
                m_FrameTimeLodScale = std::max(1.0f, m_FrameTimeLodScale - 0.015f);

            m_FrameTimeLodScale = std::clamp(m_FrameTimeLodScale, 1.0f, maxScale);
        }
    }

    void BfsIndirectDagCuller::CullScene(
        GraphicsContext& ctx,
        const RenderView& view,
        const FrameConstants& frame,
        const HZBResources* hzb,
        uint32_t passIdx)
    {
        if (!m_Initialized || !m_BfsExpandNodesProgram || !m_BfsCullMeshletsProgram)
            return;

        UpdateFrameTimeLodScale();

        ScopedTimer prof(L"BFS Indirect DAG Cull (SM 6.2)", ctx);
        ComputeContext& computeCtx = ctx.GetComputeContext();
        computeCtx.SetDescriptorHeap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, Renderer::s_TextureHeap.GetHeapPointer());
        computeCtx.SetDescriptorHeap(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, Renderer::s_SamplerHeap.GetHeapPointer());

        const bool useHzb = (hzb != nullptr && hzb->IsValid());
        computeCtx.TransitionResource(DrawCommandManager::GetTaskQueueStateGPU(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        computeCtx.TransitionResource(DrawCommandManager::GetTaskQueueGPU(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        computeCtx.TransitionResource(DrawCommandManager::GetCandidateMeshletGPU(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        computeCtx.TransitionResource(DrawCommandManager::GetVisibleMeshletBufferGPU(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        computeCtx.TransitionResource(DrawCommandManager::GetVisibleMeshletRasterMetaGPU(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        computeCtx.TransitionResource(GeometryStreaming::m_GeometryStreamingRequestMaskGPU, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (useHzb)
        {
            computeCtx.TransitionResource(*hzb->Previous, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            computeCtx.TransitionResource(*hzb->Current, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        computeCtx.InsertUAVBarrier(DrawCommandManager::GetTaskQueueStateGPU());
        computeCtx.InsertUAVBarrier(DrawCommandManager::GetTaskQueueGPU());
        computeCtx.InsertUAVBarrier(DrawCommandManager::GetCandidateMeshletGPU());
        computeCtx.FlushResourceBarriers();

        const ViewConstants& vc = view.GetConstants();
        const float adaptiveScale = std::max(GeometryStreaming::GetAdaptiveLodScale(), m_FrameTimeLodScale);
        const float baseErr = Renderer::GetPixelErrorThreshold();
        const float errNear = s_EnableDualCurveLod
            ? std::min(static_cast<float>(s_LodErrorNear) * (1.0f + (adaptiveScale - 1.0f) * static_cast<float>(s_NearAdaptiveWeight)), 2.50f)
            : std::min(baseErr * adaptiveScale, 10.50f);
        const float errFar = s_EnableDualCurveLod
            ? std::min(static_cast<float>(s_LodErrorFar) * adaptiveScale, 10.50f)
            : std::min(baseErr * adaptiveScale, 10.50f);
        const float distNear = static_cast<float>(s_LodDistNear);
        const float distFar = std::max(static_cast<float>(s_LodDistFar), distNear + 1.0f);

        auto bindBfsConstants = [&](ProgramBinder& binder, uint32_t depthLevel)
        {
            ProgramVar cb = binder["g_BfsDagCull"];
            cb["ViewProjMatrix"].Set(vc.ViewProjMatrix);
            cb["ViewerPos"].Set(vc.ViewerPos);
            cb["LodScale"].Set(vc.LodScale);
            cb["PixelErrorThreshold"].Set(baseErr * adaptiveScale);
            cb["ViewportWidth"].Set(vc.ViewportWidth);
            cb["ViewportHeight"].Set(vc.ViewportHeight);
            cb["PassIndex"].Set(passIdx);
            cb["BvhLevel"].Set(depthLevel);
            cb["MaxNodesCapacity"].Set(m_Budget.MaxNodesCapacity);
            cb["MaxCandidateMeshlets"].Set(m_MaxCandidateMeshlets);
            cb["MaxVisibleMeshlets"].Set(m_MaxVisibleMeshlets);
        };

        auto bindBfsHzbConstants = [&](ProgramBinder& binder)
        {
            ProgramVar cb = binder["g_BfsDagCull"];
            cb["PrevViewProjMatrix"].Set(vc.PrevViewProjMatrix);
            cb["LodErrorNear"].Set(errNear);
            cb["LodErrorFar"].Set(errFar);
            cb["LodDistNear"].Set(distNear);
            cb["LodDistFar"].Set(distFar);
            cb["HasHistory"].Set(view.HasHistory() ? 1u : 0u);
            const uint32_t cullFlags =
                (useHzb ? 8u : 0u) |
                ((useHzb && static_cast<bool>(s_EnableNodeHzbCull)) ? 1u : 0u) |
                ((useHzb && static_cast<bool>(s_EnableMeshletHzbCull)) ? 2u : 0u) |
                (static_cast<bool>(s_EnableBfsDebugStats) ? 4u : 0u) |
                (static_cast<bool>(s_UsePass1OcclusionMask) ? 16u : 0u) |
                (static_cast<bool>(s_LodBeforePrevHzb) ? 32u : 0u) |
                (static_cast<bool>(s_EnableTieredCull) ? 64u : 0u);
            cb["EnableHzbCull"].Set(cullFlags);
            cb["MinScreenExtentPixels"].Set(static_cast<float>(s_MinMeshletExtentPx));
            cb["MinNodeExtentPixels"].Set(static_cast<float>(s_MinNodeExtentPx));
            cb["Tier2LodScale"].Set(static_cast<float>(s_Tier2LodScale));
            cb["Tier3LodScale"].Set(static_cast<float>(s_Tier3LodScale));
            cb["Tier2MinExtentPixels"].Set(static_cast<float>(s_Tier2MinExtentPx));
            cb["Tier3MinExtentPixels"].Set(static_cast<float>(s_Tier3MinExtentPx));
            cb["HZBSizeAndInv"].Set(vc.HZBSizeAndInv);
            cb["PreviousHZB"].Set(SlangDescriptorHandle{ useHzb ? hzb->PreviousSRVIndex : 0u, 0u });
            cb["CurrentHZB"].Set(SlangDescriptorHandle{ useHzb ? hzb->CurrentSRVIndex : 0u, 0u });
        };

        if (m_BfsBeginPassProgram)
        {
            ScopedTimer _tBegin(L"BFS BeginPass", ctx);
            computeCtx.TransitionResource(m_LevelDispatchArgsGpu, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            computeCtx.FlushResourceBarriers();
            ProgramBinder binder(*m_BfsBeginPassProgram, computeCtx);
            binder.SetRootSignature();
            computeCtx.SetPipelineState(m_BfsBeginPassPSO);
            bindBfsConstants(binder, 0u);
            binder["g_TaskQueueStateUAV"].SetRootBufferUAV(DrawCommandManager::GetTaskQueueStateGPU());
            binder["g_LevelDispatchArgsUAV"].SetRootBufferUAV(m_LevelDispatchArgsGpu);
            binder.Apply();
            computeCtx.Dispatch(1u, 1u, 1u);
            computeCtx.InsertUAVBarrier(DrawCommandManager::GetTaskQueueStateGPU());
            computeCtx.TransitionResource(m_LevelDispatchArgsGpu, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
            computeCtx.FlushResourceBarriers();
        }

        {
            ScopedTimer _tExpand(L"BFS Expand+Advance", ctx);
            for (uint32_t depthLevel = 0; depthLevel < m_MaxBvhDepth; ++depthLevel)
            {
                ProgramBinder binder(*m_BfsExpandNodesProgram, computeCtx);
                binder.SetRootSignature();
                computeCtx.SetPipelineState(m_BfsExpandNodesPSO);
                bindBfsConstants(binder, depthLevel);
                bindBfsHzbConstants(binder);

                ProgramVar commonCb = binder["g_CommonResources"];
                commonCb["BindlessResourcesBaseIndex"].Set(frame.BindlessResourcesBaseIndex);
                commonCb["FrameIndexMod2"].Set(frame.FrameIndexMod2);

                binder["g_TaskQueueStateUAV"].SetRootBufferUAV(DrawCommandManager::GetTaskQueueStateGPU());
                binder["g_TaskQueueUAV"].SetRootBufferUAV(DrawCommandManager::GetTaskQueueGPU());
                binder["g_CandidateMeshletUAV"].SetRootBufferUAV(DrawCommandManager::GetCandidateMeshletGPU());
                binder["g_VisibleMeshletUAV"].SetRootBufferUAV(DrawCommandManager::GetVisibleMeshletBufferGPU());
                binder.Apply();

                computeCtx.DispatchIndirect(m_LevelDispatchArgsGpu, 0u);
                computeCtx.InsertUAVBarrier(DrawCommandManager::GetTaskQueueStateGPU());
                computeCtx.InsertUAVBarrier(DrawCommandManager::GetTaskQueueGPU());

                if (m_BfsAdvanceLevelProgram)
                {
                    computeCtx.TransitionResource(m_LevelDispatchArgsGpu, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    computeCtx.FlushResourceBarriers();
                    ProgramBinder advBinder(*m_BfsAdvanceLevelProgram, computeCtx);
                    advBinder.SetRootSignature();
                    computeCtx.SetPipelineState(m_BfsAdvanceLevelPSO);
                    bindBfsConstants(advBinder, depthLevel);
                    advBinder["g_TaskQueueStateUAV"].SetRootBufferUAV(DrawCommandManager::GetTaskQueueStateGPU());
                    advBinder["g_LevelDispatchArgsUAV"].SetRootBufferUAV(m_LevelDispatchArgsGpu);
                    advBinder.Apply();
                    computeCtx.Dispatch(1u, 1u, 1u);
                    computeCtx.InsertUAVBarrier(DrawCommandManager::GetTaskQueueStateGPU());
                    computeCtx.TransitionResource(m_LevelDispatchArgsGpu, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                    computeCtx.FlushResourceBarriers();
                }
            }
        }

        {
            ScopedTimer _tCullM(L"BFS CullMeshlets", ctx);
            computeCtx.InsertUAVBarrier(DrawCommandManager::GetCandidateMeshletGPU());
            computeCtx.InsertUAVBarrier(DrawCommandManager::GetTaskQueueStateGPU());
            computeCtx.FlushResourceBarriers();

            ProgramBinder binder(*m_BfsCullMeshletsProgram, computeCtx);
            binder.SetRootSignature();
            computeCtx.SetPipelineState(m_BfsCullMeshletsPSO);

            bindBfsConstants(binder, 0u);
            bindBfsHzbConstants(binder);

            ProgramVar commonCb = binder["g_CommonResources"];
            commonCb["BindlessResourcesBaseIndex"].Set(frame.BindlessResourcesBaseIndex);
            commonCb["FrameIndexMod2"].Set(frame.FrameIndexMod2);

            binder["g_TaskQueueStateUAV"].SetRootBufferUAV(DrawCommandManager::GetTaskQueueStateGPU());
            binder["g_TaskQueueUAV"].SetRootBufferUAV(DrawCommandManager::GetTaskQueueGPU());
            binder["g_CandidateMeshletUAV"].SetRootBufferUAV(DrawCommandManager::GetCandidateMeshletGPU());
            binder["g_VisibleMeshletUAV"].SetRootBufferUAV(DrawCommandManager::GetVisibleMeshletBufferGPU());
            binder.Apply();

            computeCtx.DispatchIndirect(m_LevelDispatchArgsGpu, sizeof(D3D12_DISPATCH_ARGUMENTS));
            computeCtx.InsertUAVBarrier(DrawCommandManager::GetVisibleMeshletBufferGPU());
            computeCtx.InsertUAVBarrier(DrawCommandManager::GetVisibleMeshletRasterMetaGPU());
        }

        EmitDrawInstancedArgs(ctx, passIdx);
    }

    void BfsIndirectDagCuller::EmitDrawInstancedArgs(GraphicsContext& ctx, uint32_t passIdx)
    {
        if (!m_Initialized || !m_BuildDrawArgsProgram)
            return;

        ScopedTimer _tArgs(L"BFS BuildDrawArgs", ctx);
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

    void BfsIndirectDagCuller::CaptureAndReadbackStats(GraphicsContext& ctx)
    {
        if (!m_Initialized)
            return;

        const uint64_t frame = Graphics::GetFrameCount();
        const uint32_t writeSlot = static_cast<uint32_t>(frame % 3u);
        const uint32_t readSlot = static_cast<uint32_t>((frame + 1u) % 3u);

        if (m_StatsReadbackFrame[readSlot] != UINT64_MAX && frame >= m_StatsReadbackFrame[readSlot] + 2u)
        {
            if (const auto* qs = static_cast<const QueueState*>(m_StatsReadback[readSlot].Map()))
            {
                uint32_t p0Opq = 0u, p0Alp = 0u, p1Opq = 0u, p1Alp = 0u;
                for (uint32_t b = 0u; b < VIS_TOTAL_BUCKETS; ++b)
                {
                    const uint32_t bCap = GetVisBucketCap(b, m_MaxVisibleMeshlets);
                    const uint32_t c0 = std::min(qs->BucketCounts[b], bCap);
                    const uint32_t c1 = std::min(qs->BucketCounts[VIS_TOTAL_BUCKETS + b], bCap - c0);
                    if (b < 3u)
                    {
                        p0Opq += c0;
                        p1Opq += c1;
                    }
                    else
                    {
                        p0Alp += c0;
                        p1Alp += c1;
                    }
                }

                m_LastVisCullStats.Pass0OpaqueMeshlets = p0Opq;
                m_LastVisCullStats.Pass0AlphaMeshlets = p0Alp;
                m_LastVisCullStats.Pass1OpaqueMeshlets = p1Opq;
                m_LastVisCullStats.Pass1AlphaMeshlets = p1Alp;
                m_LastVisCullStats.Pass0CandidateGroups = qs->PassState[0].CandidateMeshletWriteOffset;
                m_LastVisCullStats.Pass1CandidateGroups = qs->PassState[1].CandidateMeshletWriteOffset;
                m_LastVisCullStats.Pass0NodesWritten = qs->PassState[0].NodeWriteOffset;
                m_LastVisCullStats.Pass1NodesWritten = qs->PassState[1].NodeWriteOffset;
                m_LastVisCullStats.OpaqueSingleSided = qs->DebugCategoryCounts[0];
                m_LastVisCullStats.AlphaTestMeshlets = qs->DebugCategoryCounts[1];
                m_LastVisCullStats.OpaqueTwoSided = qs->DebugCategoryCounts[2];
                m_LastVisCullStats.MirroredMeshlets = qs->DebugCategoryCounts[3];
                for (uint32_t b = 0u; b < 4u; ++b)
                    m_LastVisCullStats.TriHist[b] = qs->DebugTriHistogram[b];
                m_LastVisCullStats.OverflowOpaque = qs->OverflowCounts[0];
                m_LastVisCullStats.OverflowSpecial = qs->OverflowCounts[1];
                m_LastVisCullStats.OverflowCandidates = qs->OverflowCounts[2];
                m_LastVisCullStats.OverflowNodes = qs->OverflowCounts[3];
                m_LastVisCullStats.DebugStatsEnabled = static_cast<bool>(s_EnableBfsDebugStats);
                m_LastVisCullStats.Valid = true;
                m_StatsReadback[readSlot].Unmap();
            }
        }

        if (m_StatsReadback[writeSlot].GetResource() != nullptr)
        {
            const uint32_t srcBytes = static_cast<uint32_t>(DrawCommandManager::GetTaskQueueStateGPU().GetBufferSize());
            ASSERT(srcBytes >= sizeof(QueueState));
            const uint32_t copyBytes = std::min<uint32_t>(static_cast<uint32_t>(sizeof(QueueState)), srcBytes);
            if (copyBytes > 0u)
            {
                ctx.TransitionResource(DrawCommandManager::GetTaskQueueStateGPU(), D3D12_RESOURCE_STATE_COPY_SOURCE);
                ctx.FlushResourceBarriers();
                ctx.CopyBufferRegion(m_StatsReadback[writeSlot], 0u, DrawCommandManager::GetTaskQueueStateGPU(), 0u, copyBytes);
                m_StatsReadbackFrame[writeSlot] = frame;
            }
        }
    }
}
