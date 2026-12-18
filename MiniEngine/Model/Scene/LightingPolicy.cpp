#include "LightingPolicy.h"
#include "DeviceCaps.h"
#include "Utility.h"

namespace Renderer
{
    const char* LightingModeToString(LightingMode mode)
    {
        switch (mode)
        {
        case LightingMode::Baked:           return "Baked";
        case LightingMode::Hybrid:          return "Hybrid";
        case LightingMode::DynamicFallback: return "DynamicFallback";
        default:                            return "Unknown";
        }
    }

    bool TryParseLightingMode(const std::wstring& name, LightingMode& outMode)
    {
        const std::wstring lower = Utility::ToLower(name);
        if (lower == L"baked")
        {
            outMode = LightingMode::Baked;
            return true;
        }
        if (lower == L"hybrid")
        {
            outMode = LightingMode::Hybrid;
            return true;
        }
        if (lower == L"dynamicfallback" || lower == L"dynamic_fallback" || lower == L"dynamic")
        {
            outMode = LightingMode::DynamicFallback;
            return true;
        }
        return false;
    }

    void LightingPolicy::SetMode(LightingMode mode)
    {
        if (m_RequestedMode != mode)
        {
            m_RequestedMode = mode;
            m_RequiresPsoRebuild = true;
        }
    }

    LightingMode LightingPolicy::ResolveMode(
        const Graphics::DeviceCaps& caps,
        const SceneManifest* manifest,
        const DirectionalSunParams& sunParams,
        const std::string& miniAssetHash)
    {
        const LightingMode previousEffective = Mode;
        FallbackReason.clear();

        if (m_RequestedMode == LightingMode::DynamicFallback)
        {
            Mode = LightingMode::DynamicFallback;
            EnableDynamicLocalLights = true;
            EnableCharacterContactAO = false;
            FallbackReason = "requested DynamicFallback mode";
            if (Mode != previousEffective)
                m_RequiresPsoRebuild = true;
            return Mode;
        }

        if (manifest == nullptr || !manifest->IsValid())
        {
            Mode = LightingMode::DynamicFallback;
            EnableDynamicLocalLights = true;
            EnableCharacterContactAO = false;
            FallbackReason = "no valid scene manifest";
            if (Mode != previousEffective)
                m_RequiresPsoRebuild = true;
            return Mode;
        }

        std::string reason;
        if (!manifest->ValidateAgainstScene(sunParams, miniAssetHash, reason))
        {
            Mode = LightingMode::DynamicFallback;
            EnableDynamicLocalLights = true;
            EnableCharacterContactAO = false;
            FallbackReason = reason;
            if (Mode != previousEffective)
                m_RequiresPsoRebuild = true;
            return Mode;
        }

        if (caps.Tier == Graphics::FeatureTier::Baker)
        {
            Mode = LightingMode::DynamicFallback;
            EnableDynamicLocalLights = true;
            EnableCharacterContactAO = false;
            FallbackReason = "baker tier does not execute full lighting runtime";
            if (Mode != previousEffective)
                m_RequiresPsoRebuild = true;
            return Mode;
        }

        Mode = m_RequestedMode;
        EnableDynamicLocalLights = (Mode != LightingMode::Baked);
        EnableCharacterContactAO = (Mode == LightingMode::Hybrid);
        if (Mode != previousEffective)
            m_RequiresPsoRebuild = true;
        return Mode;
    }
}
