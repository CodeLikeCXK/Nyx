#pragma once

#include "pch.h"
#include "IDagCuller.h"
#include "GpuBuffer.h"
#include "PipelineState.h"
#include "DeviceCaps.h"
#include <cstdint>
#include <memory>

class Program;

namespace Renderer
{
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

    private:
        BfsDagCullBudget m_Budget = {};
        uint32_t m_MaxBvhDepth = 16u;
        uint32_t m_MaxCandidateMeshlets = 1024u * 1024u;
        uint32_t m_MaxVisibleMeshlets = 512u * 1024u;
        bool m_Initialized = false;

        StructuredBuffer m_LevelDispatchArgsGpu;
        IndirectArgsBuffer m_DrawInstancedArgsGpu;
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
