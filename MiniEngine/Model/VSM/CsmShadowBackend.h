#pragma once

#include "pch.h"
#include "IShadowBackend.h"
#include "ShadowBuffer.h"
#include "PipelineState.h"
#include "CommandSignature.h"
#include "VectorMath.h"
#include <array>
#include <cstdint>
#include <memory>

class Program;

namespace Renderer
{
    class CsmShadowBackend final : public IShadowBackend
    {
    public:
        static constexpr uint32_t kMaxCascades = 2u;
        static constexpr uint32_t kCascadeSize = 1024u;

        CsmShadowBackend() = default;
        ~CsmShadowBackend() override { Shutdown(); }

        void Initialize(uint32_t cascadeCount = kMaxCascades, bool dynamicCastersOnly = true);
        void Shutdown();

        void SetDynamicCastersOnly(bool dynamicOnly) { m_DynamicCastersOnly = dynamicOnly; }
        bool IsDynamicCastersOnly() const { return m_DynamicCastersOnly; }
        void SetSkipRenderForPureBaked(bool skip) { m_SkipRenderForPureBaked = skip; }
        bool IsSkipRenderForPureBaked() const { return m_SkipRenderForPureBaked; }
        void SetHasDynamicCasters(bool hasDynamic) { m_HasDynamicCasters = hasDynamic; }
        bool HasDynamicCasters() const { return m_HasDynamicCasters; }
        void SetMaxVisibleMeshlets(uint32_t maxMeshlets) { m_MaxVisibleMeshlets = maxMeshlets; }

        void PrepareShadowViews(
            GraphicsContext& ctx,
            const RenderView& view,
            const DirectionalSunParams& sun) override;

        void RenderShadows(
            GraphicsContext& ctx,
            const FrameConstants& frame) override;

        void BindSamplingResources(
            ComputeContext& ctx,
            ProgramBinder& binder) override;

        const char* GetName() const override { return "CsmShadowBackend (SM 6.2)"; }

        void RenderDynamicCastersOnly(GraphicsContext& ctx, const FrameConstants& frame);
        ShadowBuffer& GetCascadeAtlas() { return m_CascadeAtlas1024; }
        const ShadowBuffer& GetCascadeAtlas() const { return m_CascadeAtlas1024; }
        bool IsShadowValid() const { return m_ShadowValid; }

    private:
        void RenderCascadeDepths(GraphicsContext& ctx, const FrameConstants& frame, const wchar_t* timerName);

        uint32_t m_CascadeCount = kMaxCascades;
        ShadowBuffer m_CascadeAtlas1024;
        GraphicsPSO m_ShadowDepthPSO{ L"CSM Shadow Depth PSO (SM 6.2)" };
        std::shared_ptr<Program> m_ShadowDepthProgram;
        CommandSignature m_DrawIndirectSig{ 1 };
        bool m_DynamicCastersOnly = true;
        bool m_HasDynamicCasters = false;
        bool m_SkipRenderForPureBaked = false;
        bool m_ShadowValid = false;
        bool m_Initialized = false;
        uint32_t m_MaxVisibleMeshlets = 65536u;
        std::array<Math::Matrix4, kMaxCascades> m_CascadeMatrices = {
            Math::Matrix4(Math::kIdentity),
            Math::Matrix4(Math::kIdentity)
        };
        std::array<float, kMaxCascades> m_SplitDepths = { 22.0f, 88.0f };
    };
}
