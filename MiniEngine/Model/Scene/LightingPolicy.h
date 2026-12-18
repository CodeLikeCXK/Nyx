#pragma once

#include <cstdint>
#include <string>

#include "SceneManifest.h"

namespace Graphics
{
    struct DeviceCaps;
}

namespace Renderer
{
    enum class LightingMode : uint8_t
    {
        Baked = 0,
        Hybrid = 1,
        DynamicFallback = 2
    };

    const char* LightingModeToString(LightingMode mode);
    bool TryParseLightingMode(const std::wstring& name, LightingMode& outMode);

    class LightingPolicy
    {
    public:
        LightingMode Mode = LightingMode::Hybrid;
        bool EnableDynamicLocalLights = true;
        bool EnableCharacterContactAO = true;
        std::string FallbackReason;

        LightingMode ResolveMode(
            const Graphics::DeviceCaps& caps,
            const SceneManifest* manifest,
            const DirectionalSunParams& sunParams,
            const std::string& miniAssetHash);

        void SetMode(LightingMode mode);
        LightingMode GetRequestedMode() const { return m_RequestedMode; }
        LightingMode GetEffectiveMode() const { return Mode; }

        bool RequiresPsoRebuild() const { return m_RequiresPsoRebuild; }
        void ClearPsoRebuildFlag() { m_RequiresPsoRebuild = false; }

    private:
        LightingMode m_RequestedMode = LightingMode::Hybrid;
        bool m_RequiresPsoRebuild = false;
    };
}
