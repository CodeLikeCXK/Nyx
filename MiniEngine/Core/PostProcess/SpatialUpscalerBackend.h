#pragma once

#include "PipelineState.h"
#include "RootSignature.h"

class ColorBuffer;
class ComputeContext;

namespace Reconstruction
{
    class SpatialUpscalerBackend
    {
    public:
        SpatialUpscalerBackend() = default;
        ~SpatialUpscalerBackend() { Shutdown(); }

        SpatialUpscalerBackend(const SpatialUpscalerBackend&) = delete;
        SpatialUpscalerBackend& operator=(const SpatialUpscalerBackend&) = delete;

        void Initialize();
        void Shutdown();
        bool IsInitialized() const { return m_Initialized; }

        void SetSharpness(float sharpness) { m_Sharpness = sharpness; }
        float GetSharpness() const { return m_Sharpness; }

        void UpscaleAndSharpen(ComputeContext& ctx, ColorBuffer& srcColor, ColorBuffer& dstColor);

    private:
        RootSignature m_RootSig;
        ComputePSO m_EasuPSO{ L"SpatialUpscaler: EASU" };
        ComputePSO m_RcasPSO{ L"SpatialUpscaler: RCAS" };
        bool m_Initialized = false;
        float m_Sharpness = 0.25f;
    };
}
