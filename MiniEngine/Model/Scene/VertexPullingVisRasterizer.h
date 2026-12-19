#pragma once

#include "pch.h"
#include "IVisBufferRasterizer.h"
#include "ColorBuffer.h"
#include "GpuBuffer.h"
#include "CommandSignature.h"
#include "PipelineState.h"
#include <cstdint>
#include <memory>

class Program;
class GpuBuffer;

namespace Renderer
{
    class VertexPullingVisRasterizer final : public IVisBufferRasterizer
    {
    public:
        VertexPullingVisRasterizer() = default;
        ~VertexPullingVisRasterizer() override { Shutdown(); }

        void Initialize(uint32_t maxVisibleMeshlets = 512u * 1024u);
        void Shutdown();

        void EnsureTargets(uint32_t width, uint32_t height);
        void SetDrawIndirectArgsBuffer(GpuBuffer* argsBuffer) { m_DrawArgsBuffer = argsBuffer; }

        void RasterizeVisibility(
            GraphicsContext& ctx,
            const RenderView& view,
            const FrameConstants& frame,
            uint32_t passIdx) override;

        bool UsesHardwareDepth() const override { return true; }
        const char* GetName() const override { return "VertexPullingVisRasterizer (SM 6.2 R32_UINT)"; }

        ColorBuffer& GetVisBufferR32() { return m_VisBufferR32; }
        const ColorBuffer& GetVisBufferR32() const { return m_VisBufferR32; }

    private:
        void SplitAlphaTestQueue(GraphicsContext& ctx, const FrameConstants& frame, uint32_t passIdx);

        ColorBuffer m_VisBufferR32;
        StructuredBuffer m_OpaqueCmdIndicesGpu;
        StructuredBuffer m_AlphaCmdIndicesGpu;
        IndirectArgsBuffer m_SplitDrawArgsGpu;
        GraphicsPSO m_OpaqueVsPsPSO{ L"VisRasterizer: Opaque VS/PS R32" };
        GraphicsPSO m_AlphaTestVsPsPSO{ L"VisRasterizer: AlphaTest VS/PS R32" };
        ComputePSO m_SplitQueuePSO{ L"VisRasterizer: Split Opaque/AlphaTest Queue" };
        CommandSignature m_DrawIndirectSig;
        std::shared_ptr<Program> m_OpaqueProgram;
        std::shared_ptr<Program> m_AlphaTestProgram;
        std::shared_ptr<Program> m_SplitQueueProgram;
        GpuBuffer* m_DrawArgsBuffer = nullptr;
        uint32_t m_MaxVisibleMeshlets = 512u * 1024u;
        bool m_Initialized = false;
    };
}
