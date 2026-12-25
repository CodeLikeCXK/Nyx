#pragma once

#include "pch.h"
#include "IDagCuller.h"
#include "Renderer.h"
#include "GpuBuffer.h"
#include "ReadbackBuffer.h"
#include "PipelineState.h"
#include "DeviceCaps.h"
#include <cstdint>
#include <memory>

class Program;

namespace Renderer
{
    struct DualCurveLodConfig
    {
        float LodErrorNear = 1.25f;
        float LodErrorFar = 5.5f;
        float LodDistNear = 12.0f;
        float LodDistFar = 60.0f;
        float NearAdaptiveWeight = 0.20f;
    };

    struct BfsDagCullBudget
    {
        uint32_t MaxNodesCapacity = 256u * 1024u;
        uint32_t MaxCandidateMeshlets = 1024u * 1024u;
        uint32_t MaxVisibleMeshlets = 512u * 1024u;
        uint32_t MaxBvhDepth = 16u;
    };

    class BfsIndirectDagCuller final : public IDagCuller
    {
    public:
        BfsIndirectDagCuller() = default;
        ~BfsIndirectDagCuller() override { Shutdown(); }

        void Initialize(const Graphics::DeviceCaps& caps);
        void Shutdown();

        void CullScene(
            GraphicsContext& ctx,
            const RenderView& view,
            const FrameConstants& frame,
            const HZBResources* hzb,
            uint32_t passIdx) override;

        void EmitDrawInstancedArgs(GraphicsContext& ctx, uint32_t passIdx);

        const char* GetName() const override { return "BfsIndirectDagCuller (SM 6.2)"; }
        const BfsDagCullBudget& GetBudget() const { return m_Budget; }
        GpuBuffer& GetDrawInstancedArgsBuffer() { return m_DrawInstancedArgsGpu; }
        float GetFrameTimeLodScale() const { return m_FrameTimeLodScale; }
        void CaptureAndReadbackStats(GraphicsContext& ctx);
        const VisCullStats& GetLastVisCullStats() const { return m_LastVisCullStats; }

        static void SetCliOverrides(int nodeHzb, int meshletHzb, int debugStats, int lodBeforeHzb = -1, int pass1Mask = -1, int tieredCull = -1);
        static bool IsNodeHzbEnabled();
        static bool IsMeshletHzbEnabled();
        static bool IsDebugStatsEnabled();
        static bool IsLodBeforeHzbEnabled();
        static bool IsPass1MaskEnabled();
        static bool IsTieredCullEnabled();

    private:
        void UpdateFrameTimeLodScale();

        BfsDagCullBudget m_Budget = {};
        uint32_t m_MaxBvhDepth = 16u;
        uint32_t m_MaxCandidateMeshlets = 1024u * 1024u;
        uint32_t m_MaxVisibleMeshlets = 512u * 1024u;
        float m_MinScreenExtentPixels = 1.0f;
        uint64_t m_LastLodUpdateFrame = UINT64_MAX;
        float m_SmoothedMainRenderMs = 0.0f;
        float m_FrameTimeLodScale = 1.0f;
        ReadbackBuffer m_StatsReadback[3];
        uint64_t m_StatsReadbackFrame[3] = { UINT64_MAX, UINT64_MAX, UINT64_MAX };
        VisCullStats m_LastVisCullStats = {};
        bool m_Initialized = false;

        IndirectArgsBuffer m_LevelDispatchArgsGpu;
        IndirectArgsBuffer m_DrawInstancedArgsGpu;
        DualCurveLodConfig m_DualLodConfig = {};
        std::shared_ptr<Program> m_BfsBeginPassProgram;
        std::shared_ptr<Program> m_BfsAdvanceLevelProgram;
        std::shared_ptr<Program> m_BfsExpandNodesProgram;
        std::shared_ptr<Program> m_BfsCullMeshletsProgram;
        std::shared_ptr<Program> m_BuildDrawArgsProgram;
        ComputePSO m_BfsBeginPassPSO{ L"BfsDagCull: Begin Pass" };
        ComputePSO m_BfsAdvanceLevelPSO{ L"BfsDagCull: Advance Level" };
        ComputePSO m_BfsExpandNodesPSO{ L"BfsDagCull: Expand Nodes" };
        ComputePSO m_BfsCullMeshletsPSO{ L"BfsDagCull: Cull Meshlets" };
        ComputePSO m_BuildDrawArgsPSO{ L"BfsDagCull: Build DrawArgs" };
    };
}
