#pragma once

#include "TemporalEffects.h"
#include <string>

struct ReconstructionSettings
{
    TemporalEffects::Mode mode = TemporalEffects::Mode::DLSSQuality;
    float materialMipBiasOffset = 1.0f;
};

namespace Graphics
{
    struct DeviceCaps;
}

namespace Reconstruction
{
    enum class UpscalerBackendKind : uint8_t
    {
        DLSS = 0,
        TAA = 1,
        Spatial = 2
    };

    UpscalerBackendKind SelectUpscalerByCaps(const Graphics::DeviceCaps& caps);

    struct Status
    {
        TemporalEffects::Mode actualMode = TemporalEffects::Mode::TAA;
        bool spatialFallback = false;
        bool nativeDebugView = false;
        std::string reason;
    };

    void Initialize();
    void Shutdown();
    bool IsInitialized();
    void SetTargetRenderResolution(uint32_t width, uint32_t height);
    void SetTargetRenderHeight(uint32_t height);
    void CycleToasterResolutionPreset();
    const char* GetToasterResolutionPresetLabel();
    void SetSettings(const ReconstructionSettings& settings);
    const ReconstructionSettings& GetSettings();
    const Status& GetStatus();
    // Before Display::ApplyFrameResolution, camera updates and temporal BeginFrame.
    PixelSize PrepareFrame(PixelSize output, bool nativeDebugView = false);
    float GetMaterialMipBias();
    // After submitting the scene. Writes the output even on failure or an empty scene.
    void Render(bool hasScene = true);
    bool UsesPostBeforeSpatialUpscale();
    void RenderPostSpatialUpscale();
    // Capture before post effects, then display after post effects without changing temporal inputs.
    void CaptureDiagnostics(float nearClip, float farClip);
    void PresentDiagnostics(CommandContext& context, ColorBuffer& frameColor);
    bool IsDiagnosticsPresentedThisFrame();
    void DrawSettings();
}
