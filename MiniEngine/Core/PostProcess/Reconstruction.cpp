#include "pch.h"
#include "Reconstruction.h"
#include "SpatialUpscalerBackend.h"
#include "DlssBackend.h"
#include "DeviceCaps.h"
#include "BufferManager.h"
#include "CommandContext.h"
#include "EngineTuning.h"
#include "PostEffects.h"
#include "Util/CommandLineArg.h"
#include "imgui.h"
#include "CompiledShaders/ReconstructionFallbackCS.h"
#include "CompiledShaders/ReconstructionDiagnosticsCS.h"
#include <algorithm>
#include <array>
#include <cmath>

namespace Reconstruction
{
    using namespace Graphics;
    using TemporalEffects::Mode;

    NumVar g_ToasterRenderScale("Graphics/Toaster Render Scale", 0.45f, 0.25f, 1.0f, 0.05f);
    static const char* kToasterResPresetLabels[] = { "Scale", "540p", "600p", "720p", "Native" };
    EnumVar g_ToasterResPreset("Graphics/Toaster Resolution Preset", 0, _countof(kToasterResPresetLabels), kToasterResPresetLabels);
    namespace
    {
        std::unique_ptr<DlssBackend::Context> s_Backend;
        SpatialUpscalerBackend s_SpatialUpscaler;
        ReconstructionSettings s_Settings;
        Status s_Status;
        PixelSize s_Output = {}, s_Render = {};
        std::array<PixelSize, 7> s_SupportedSizes = {};
        float s_LastToasterScale = -1.0f;
        int32_t s_LastToasterResPreset = -1;
        uint32_t s_ExplicitRenderWidth = 0u;
        uint32_t s_ExplicitRenderHeight = 0u;
        uint32_t s_TargetRenderHeight = 0u;
        bool s_Dirty = true;
        bool s_Failed = false;
        RootSignature s_DiagnosticsRoot;
        ComputePSO s_DiagnosticsPSO(L"Reconstruction: Diagnostics");
        ColorBuffer s_DiagnosticsBuffer;
        uint64_t s_DiagnosticsFrame = UINT64_MAX;
        uint64_t s_DiagnosticsPresentedFrame = UINT64_MAX;
        enum DiagnosticView { DiagnosticOff, Depth, Motion, Exposure, InputColor, OutputColor };
        int s_DiagnosticView = DiagnosticOff;
        float s_MotionRange = 32.0f;
        float s_DepthRange = 100.0f;
        const char* const DiagnosticNames[] = {"Off", "Depth (linear)", "Motion vectors (RG16F)",
            "Exposure (EV)", "Color before reconstruction", "Color after reconstruction"};
        const char* const ModeNames[] = {"Off", "TAA", "DLAA", "DLSS Quality",
            "DLSS Balanced", "DLSS Performance", "DLSS Ultra Performance"};

        void SpatialFallback()
        {
            auto& context = ComputeContext::Begin(L"Reconstruction Spatial Fallback");
            s_SpatialUpscaler.UpscaleAndSharpen(context, g_SceneColorBuffer, g_ReconstructionOutput);
            context.Finish();
        }
    }

    UpscalerBackendKind SelectUpscalerByCaps(const Graphics::DeviceCaps& caps)
    {
        if (caps.Tier == Graphics::FeatureTier::Compatibility || caps.Tier == Graphics::FeatureTier::Baker)
            return UpscalerBackendKind::Spatial;

        if (s_Backend && s_Backend->GetStatus().available)
            return UpscalerBackendKind::DLSS;

        return UpscalerBackendKind::TAA;
    }

    void Initialize()
    {
        if (s_Backend)
            return;
        s_Backend = std::make_unique<DlssBackend::Context>();
        s_SpatialUpscaler.Initialize();
        s_Settings = {};
        s_Status = {};
        s_Dirty = true;
        s_LastToasterScale = -1.0f;
        s_LastToasterResPreset = -1;
        s_ExplicitRenderWidth = 0u;
        s_ExplicitRenderHeight = 0u;
        s_TargetRenderHeight = 0u;
        float cliScale = 0.0f;
        if (CommandLineArgs::GetFloat(L"renderScale", cliScale) && cliScale > 0.0f)
        {
            g_ToasterRenderScale = std::clamp(cliScale, 0.25f, 1.0f);
            g_ToasterResPreset = 0;
        }
        uint32_t cliTargetHeight = 0u;
        if (CommandLineArgs::GetInteger(L"targetHeight", cliTargetHeight) && cliTargetHeight >= 180u)
        {
            SetTargetRenderHeight(cliTargetHeight);
        }
        std::wstring cliRenderRes;
        if (CommandLineArgs::GetString(L"renderRes", cliRenderRes) && !cliRenderRes.empty())
        {
            uint32_t rw = 0u, rh = 0u;
            if (swscanf_s(cliRenderRes.c_str(), L"%ux%u", &rw, &rh) == 2 ||
                swscanf_s(cliRenderRes.c_str(), L"%uX%u", &rw, &rh) == 2)
            {
                if (rw >= 320u && rh >= 180u)
                    SetTargetRenderResolution(rw, rh);
            }
        }
        s_Failed = false;
        s_Output = s_Render = {};
        s_SupportedSizes = {};
        s_DiagnosticsRoot.Reset(3, 0);
        s_DiagnosticsRoot[0].InitAsConstants(0, 8);
        s_DiagnosticsRoot[1].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 0, 2);
        s_DiagnosticsRoot[2].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 0, 1);
        s_DiagnosticsRoot.Finalize(L"Reconstruction Diagnostics");
        s_DiagnosticsPSO.SetRootSignature(s_DiagnosticsRoot);
        s_DiagnosticsPSO.SetComputeShader(g_pReconstructionDiagnosticsCS, sizeof(g_pReconstructionDiagnosticsCS));
        s_DiagnosticsPSO.Finalize();
        s_DiagnosticView = DiagnosticOff;
        s_DiagnosticsFrame = UINT64_MAX;
        s_DiagnosticsPresentedFrame = UINT64_MAX;
    }

    void Shutdown()
    {
        s_SpatialUpscaler.Shutdown();
        if (s_Backend)
            s_Backend->Shutdown();
        s_Backend.reset();
        s_DiagnosticsBuffer.Destroy();
        s_DiagnosticsFrame = UINT64_MAX;
        s_DiagnosticsPresentedFrame = UINT64_MAX;
    }

    void SetTargetRenderResolution(uint32_t width, uint32_t height)
    {
        s_ExplicitRenderWidth = std::max(320u, width) & ~1u;
        s_ExplicitRenderHeight = std::max(180u, height) & ~1u;
        s_TargetRenderHeight = 0u;
        g_ToasterResPreset = 0;
        s_Dirty = true;
        TemporalEffects::InvalidateHistory(TemporalEffects::ResetReason::RenderInterrupted);
    }

    void SetTargetRenderHeight(uint32_t height)
    {
        s_ExplicitRenderWidth = 0u;
        s_ExplicitRenderHeight = 0u;
        s_TargetRenderHeight = std::max(180u, height) & ~1u;
        if (s_TargetRenderHeight == 540u)
            g_ToasterResPreset = 1;
        else if (s_TargetRenderHeight == 600u)
            g_ToasterResPreset = 2;
        else if (s_TargetRenderHeight == 720u)
            g_ToasterResPreset = 3;
        else
            g_ToasterResPreset = 0;
        s_Dirty = true;
        TemporalEffects::InvalidateHistory(TemporalEffects::ResetReason::RenderInterrupted);
    }

    void CycleToasterResolutionPreset()
    {
        s_ExplicitRenderWidth = 0u;
        s_ExplicitRenderHeight = 0u;
        s_TargetRenderHeight = 0u;
        const int32_t cur = static_cast<int32_t>(g_ToasterResPreset);
        // Cycle 540p (1) -> 600p (2) -> 720p (3) -> Native (4) -> 540p (1)
        const int32_t next = (cur < 1 || cur >= 4) ? 1 : (cur + 1);
        g_ToasterResPreset = next;
        s_Dirty = true;
        TemporalEffects::InvalidateHistory(TemporalEffects::ResetReason::RenderInterrupted);
    }

    const char* GetToasterResolutionPresetLabel()
    {
        const int32_t cur = std::clamp(static_cast<int32_t>(g_ToasterResPreset), 0, static_cast<int32_t>(_countof(kToasterResPresetLabels)) - 1);
        return kToasterResPresetLabels[cur];
    }

    void SetSettings(const ReconstructionSettings& settings)
    {
        if (settings.mode < Mode::Off || settings.mode > Mode::DLSSUltraPerformance ||
            !std::isfinite(settings.materialMipBiasOffset))
            return;
        if (s_Settings.mode != settings.mode)
            s_Dirty = true;
        if (s_Settings.materialMipBiasOffset != settings.materialMipBiasOffset)
            TemporalEffects::InvalidateHistory(TemporalEffects::ResetReason::Manual);
        s_Settings = settings;
    }

    const ReconstructionSettings& GetSettings() { return s_Settings; }
    const Status& GetStatus() { return s_Status; }
    bool IsInitialized() { return s_Backend != nullptr; }

    float GetMaterialMipBias()
    {
        const auto& frame = TemporalEffects::GetFrameState();
        if (!TemporalEffects::UsesDlss() || !frame.resolution.renderSize.IsValid() ||
            !frame.resolution.outputSize.IsValid())
            return 0.0f;
        return std::log2(float(frame.resolution.renderSize.width) / frame.resolution.outputSize.width)
            - 1.0f + s_Settings.materialMipBiasOffset;
    }

    PixelSize PrepareFrame(PixelSize output, bool nativeDebugView)
    {
        ASSERT(s_Backend != nullptr);
        if (nativeDebugView != s_Status.nativeDebugView)
        {
            s_Status.nativeDebugView = nativeDebugView;
            s_Dirty = true;
            TemporalEffects::InvalidateHistory(TemporalEffects::ResetReason::DebugViewChanged);
        }

        const Graphics::DeviceCaps& caps = Graphics::GetDeviceCaps();
        if (SelectUpscalerByCaps(caps) == UpscalerBackendKind::Spatial)
        {
            const float reqScale = std::clamp(static_cast<float>(g_ToasterRenderScale), 0.25f, 1.0f);
            const int32_t reqPreset = static_cast<int32_t>(g_ToasterResPreset);
            if (reqScale != s_LastToasterScale || reqPreset != s_LastToasterResPreset)
            {
                s_LastToasterScale = reqScale;
                s_LastToasterResPreset = reqPreset;
                s_Dirty = true;
            }

            s_Output = output;
            s_Failed = false;
            s_Status.reason.clear();
            s_Status.actualMode = Mode::Off;
            TemporalEffects::EnableTAA = false;
            s_Backend->ReleaseFeature();

            if (!nativeDebugView && output.IsValid())
            {
                // Priority 1: explicit -renderRes WxH when preset == Scale (0)
                if (reqPreset == 0 && s_ExplicitRenderWidth > 0u && s_ExplicitRenderHeight > 0u)
                {
                    const uint32_t rw = std::clamp(s_ExplicitRenderWidth, 320u, output.width) & ~1u;
                    const uint32_t rh = std::clamp(s_ExplicitRenderHeight, 180u, output.height) & ~1u;
                    if (rw < output.width || rh < output.height)
                    {
                        s_Render = { rw, rh };
                        s_Status.spatialFallback = true;
                        s_Dirty = false;
                        return s_Render;
                    }
                    s_Render = {};
                    s_Status.spatialFallback = false;
                    s_Dirty = false;
                    return {};
                }

                // Priority 2: preset (540p / 600p / 720p / Native) or explicit -targetHeight
                uint32_t targetH = 0u;
                if (reqPreset == 1) targetH = 540u;
                else if (reqPreset == 2) targetH = 600u;
                else if (reqPreset == 3) targetH = 720u;
                else if (reqPreset == 4)
                {
                    s_Render = {};
                    s_Status.spatialFallback = false;
                    s_Dirty = false;
                    return {};
                }
                else if (s_TargetRenderHeight > 0u)
                {
                    targetH = s_TargetRenderHeight;
                }

                if (targetH > 0u)
                {
                    if (targetH >= output.height)
                    {
                        s_Render = {};
                        s_Status.spatialFallback = false;
                        s_Dirty = false;
                        return {};
                    }
                    const uint32_t rh = std::max(180u, targetH) & ~1u;
                    const uint32_t rw = std::clamp(
                        static_cast<uint32_t>(std::round(static_cast<double>(output.width) * static_cast<double>(rh) / static_cast<double>(output.height))),
                        320u,
                        output.width) & ~1u;
                    s_Render = { rw, rh };
                    s_Status.spatialFallback = true;
                    s_Dirty = false;
                    return s_Render;
                }

                // Priority 3: legacy g_ToasterRenderScale ratio
                if (reqScale < 0.99f)
                {
                    uint32_t rw = std::max(320u, static_cast<uint32_t>(std::round(output.width * reqScale)) & ~1u);
                    uint32_t rh = std::max(180u, static_cast<uint32_t>(std::round(output.height * reqScale)) & ~1u);
                    if (reqScale <= 0.50f && rh > 720u)
                    {
                        rh = 720u;
                        rw = std::max(320u, static_cast<uint32_t>(std::round(static_cast<double>(output.width) * 720.0 / output.height)) & ~1u);
                    }
                    s_Render = { rw, rh };
                    s_Status.spatialFallback = true;
                    s_Dirty = false;
                    return s_Render;
                }
            }

            s_Render = {};
            s_Status.spatialFallback = false;
            s_Dirty = false;
            return {};
        }

        const Mode effectiveMode = nativeDebugView ? Mode::Off : s_Settings.mode;
        if (s_Dirty || output != s_Output)
        {
            s_Failed = false;
            s_Status.reason.clear();
            // Keep the UI's capability results when switching between native modes.
            if (output != s_Output || effectiveMode >= Mode::DLAA)
                for (int i = int(Mode::DLAA); i <= int(Mode::DLSSUltraPerformance); ++i)
                    s_SupportedSizes[i] = s_Backend->QueryRenderSize(static_cast<Mode>(i), output);
            s_Output = output;
            s_Render = effectiveMode >= Mode::DLAA ? s_SupportedSizes[int(effectiveMode)] : PixelSize{};
            if (effectiveMode >= Mode::DLAA &&
                (!s_Render.IsValid() || !s_Backend->Configure(effectiveMode, {s_Render, output})))
            {
                s_Failed = true;
                s_Status.reason = s_Backend->GetStatus().reason;
                if (s_Status.reason.empty())
                    s_Status.reason = "This DLSS mode is unavailable at the selected output size.";
            }
            s_Dirty = false;
        }
        s_Status.spatialFallback = false;
        s_Status.actualMode = s_Failed ? Mode::TAA : effectiveMode;
        if (s_Status.actualMode < Mode::DLAA)
            s_Backend->ReleaseFeature();
        // Keep legacy controls/consumers consistent with this frame's mutually exclusive mode.
        TemporalEffects::EnableTAA = s_Status.actualMode == Mode::TAA;
        return s_Status.actualMode >= Mode::DLAA ? s_Render : PixelSize{};
    }

    void Render(bool hasScene)
    {
        if (s_Status.spatialFallback && g_ReconstructionOutput.GetResource() != nullptr)
        {
            // Deferred until after PostEffects so tone mapping + bloom run at low render resolution.
            return;
        }
        if (!s_Backend || s_Status.actualMode < Mode::DLAA)
            return;
        if (!hasScene)
        {
            SpatialFallback();
            s_Status.spatialFallback = true;
            return;
        }
        if (!s_Backend->Evaluate(g_SceneColorBuffer, g_SceneDepthBuffer, g_ReconstructionVelocity,
            PostEffects::GetExposureTexture(), g_ReconstructionOutput,
            TemporalEffects::GetFrameState(), GetFrameTime()))
        {
            s_Failed = true;
            s_Status.reason = s_Backend->GetStatus().reason;
            s_Status.spatialFallback = true;
            // Finish this frame at the allocated output size; switch modes at the next frame boundary.
            SpatialFallback();
            TemporalEffects::InvalidateHistory(TemporalEffects::ResetReason::RenderInterrupted);
        }
    }

    bool UsesPostBeforeSpatialUpscale()
    {
        return s_Status.spatialFallback && g_ReconstructionOutput.GetResource() != nullptr;
    }

    void RenderPostSpatialUpscale()
    {
        if (UsesPostBeforeSpatialUpscale())
            SpatialFallback();
    }

    void CaptureDiagnostics(float nearClip, float farClip)
    {
        if (!s_Backend || s_DiagnosticView == DiagnosticOff || s_Status.nativeDebugView)
            return;
        const auto output = Display::GetFrameResolution().outputSize;
        // Output-size changes have already drained the GPU in ApplyFrameResolution.
        // Keep this allocation across view toggles to avoid per-frame allocation/waits.
        if (!s_DiagnosticsBuffer.GetResource() || s_DiagnosticsBuffer.GetWidth() != output.width ||
            s_DiagnosticsBuffer.GetHeight() != output.height)
            s_DiagnosticsBuffer.Create(L"Reconstruction Diagnostics", output.width, output.height, 1,
                DXGI_FORMAT_R16G16B16A16_FLOAT);

        GpuResource* source = &g_SceneColorBuffer;
        D3D12_CPU_DESCRIPTOR_HANDLE sourceSRV = g_SceneColorBuffer.GetSRV();
        if (s_DiagnosticView == Depth)
        {
            source = &g_SceneDepthBuffer;
            sourceSRV = g_SceneDepthBuffer.GetDepthSRV();
        }
        else if (s_DiagnosticView == Motion)
        {
            source = &g_ReconstructionVelocity;
            sourceSRV = g_ReconstructionVelocity.GetSRV();
        }
        else if (s_DiagnosticView == Exposure)
        {
            source = &PostEffects::GetExposureTexture();
            sourceSRV = PostEffects::GetExposureTexture().GetSRV();
        }
        else if (s_DiagnosticView == OutputColor && g_ReconstructionOutput.GetResource())
        {
            source = &g_ReconstructionOutput;
            sourceSRV = g_ReconstructionOutput.GetSRV();
        }
        auto& context = ComputeContext::Begin(L"Reconstruction Diagnostics");
        context.SetRootSignature(s_DiagnosticsRoot);
        context.SetPipelineState(s_DiagnosticsPSO);
        const struct
        {
            uint32_t view, width, height;
            float nearClip, farClip, motionRange, depthRange, padding;
        } constants = {uint32_t(s_DiagnosticView), output.width, output.height,
            nearClip, farClip, s_MotionRange, s_DepthRange, 0.0f};
        static_assert(sizeof(constants) == 32);
        context.SetConstantArray(0, 8, &constants);
        context.TransitionResource(*source, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        context.TransitionResource(PostEffects::GetExposureTexture(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        context.TransitionResource(s_DiagnosticsBuffer, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        const D3D12_CPU_DESCRIPTOR_HANDLE inputs[] = {sourceSRV, PostEffects::GetExposureTexture().GetSRV()};
        context.SetDynamicDescriptors(1, 0, 2, inputs);
        context.SetDynamicDescriptor(2, 0, s_DiagnosticsBuffer.GetUAV());
        context.Dispatch2D(output.width, output.height);
        context.Finish();
        s_DiagnosticsFrame = GetFrameCount();
    }

    void PresentDiagnostics(CommandContext& context, ColorBuffer& frameColor)
    {
        if (s_DiagnosticsFrame == GetFrameCount())
        {
            context.CopyBuffer(frameColor, s_DiagnosticsBuffer);
            s_DiagnosticsPresentedFrame = GetFrameCount();
        }
    }

    bool IsDiagnosticsPresentedThisFrame()
    {
        return s_Backend != nullptr && s_DiagnosticsPresentedFrame == GetFrameCount();
    }

    void DrawSettings()
    {
        if (!s_Backend)
            return;
        if (ImGui::BeginCombo("Anti-aliasing", ModeNames[int(s_Settings.mode)]))
        {
            for (int i = 0; i < int(_countof(ModeNames)); ++i)
            {
                if (i >= int(Mode::DLAA) && !s_SupportedSizes[i].IsValid())
                    continue;
                if (ImGui::Selectable(ModeNames[i], i == int(s_Settings.mode)))
                {
                    auto settings = s_Settings;
                    settings.mode = static_cast<Mode>(i);
                    SetSettings(settings);
                }
            }
            ImGui::EndCombo();
        }
        ImGui::Text("Active: %s", s_Status.spatialFallback ? "Spatial fallback" : ModeNames[int(s_Status.actualMode)]);
        const auto& resolution = Display::GetFrameResolution();
        ImGui::Text("Input: %u x %u   Output: %u x %u", resolution.renderSize.width,
            resolution.renderSize.height, resolution.outputSize.width, resolution.outputSize.height);
        if (s_Status.nativeDebugView)
            ImGui::TextWrapped("Debug view uses native resolution with AA off. The selected mode resumes in Lit view.");
        if (s_Settings.mode >= Mode::DLAA)
        {
            auto settings = s_Settings;
            if (ImGui::SliderFloat("Material Mip Bias Offset", &settings.materialMipBiasOffset, -2.0f, 2.0f))
                SetSettings(settings);
            ImGui::Text("Active material mip bias: %.2f", GetMaterialMipBias());
        }
        const auto& reason = s_Status.reason.empty() ? s_Backend->GetStatus().reason : s_Status.reason;
        if (!reason.empty())
            ImGui::TextWrapped("%s", reason.c_str());
        if (s_Failed && ImGui::Button("Retry DLSS"))
        {
            s_Backend->Shutdown();
            s_Dirty = true;
        }
        if (ImGui::TreeNode("Reconstruction Diagnostics"))
        {
            ImGui::Combo("View", &s_DiagnosticView, DiagnosticNames, _countof(DiagnosticNames));
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("AA stays active. Magenta = non-finite input. Disable when profiling.");
            if (s_DiagnosticView == Depth)
                ImGui::SliderFloat("Depth range (world units)", &s_DepthRange, 0.1f, 10000.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
            if (s_DiagnosticView == Motion)
            {
                ImGui::SliderFloat("Motion range (render pixels)", &s_MotionRange, 1.0f, 512.0f, "%.0f", ImGuiSliderFlags_Logarithmic);
                ImGui::TextDisabled("RG = XY motion; 0.5 = zero.");
            }
            if (s_DiagnosticView == Exposure)
                ImGui::TextDisabled("Gray: -10 to +10 EV.");
            if (s_DiagnosticView >= InputColor)
                ImGui::TextDisabled("Same exposure + Reinhard mapping.");
            if (s_DiagnosticView >= InputColor && s_Status.actualMode < Mode::DLAA)
                ImGui::TextDisabled("Native mode: both colors use the scene result.");
            if (s_Status.nativeDebugView)
                ImGui::TextWrapped("Select Lit to use reconstruction diagnostics.");
            ImGui::TreePop();
        }
    }
}
