#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include "VectorMath.h"

namespace Renderer
{
    struct DirectionalSunParams
    {
        Math::Vector3 Direction{ 0.0f, -1.0f, 0.0f };
        Math::Vector3 Color{ 1.0f, 1.0f, 1.0f };
        float Intensity = 1.0f;
        float AngularDiameterDeg = 0.533f;
    };

    struct SceneManifest
    {
        static constexpr uint32_t kCurrentVersion = 1;

        uint32_t Version = kCurrentVersion;
        std::string MiniAssetHash;
        std::string VlmArchiveHash;
        std::string ProbeArchiveHash;
        Math::Vector3 BakedSunDirection{ 0.0f, -1.0f, 0.0f };
        Math::Vector3 BakedSunColor{ 1.0f, 1.0f, 1.0f };
        float BakedSunAngularDiameter = 0.533f;
        float BakedSunToSkyRatio = 1.0f;
        std::vector<uint8_t> StaticInstanceFlags;

        bool LoadFromJson(const std::wstring& path);
        bool SaveToJson(const std::wstring& path) const;
        bool ValidateAgainstScene(
            const DirectionalSunParams& sunParams,
            const std::string& miniHash,
            std::string& outReason) const;
        bool IsValid() const { return Version == kCurrentVersion && !MiniAssetHash.empty(); }

        static std::wstring GetDefaultManifestPathForAsset(const std::wstring& assetPath);
        static std::string ComputeFileQuickHash(const std::wstring& path);
    };
}
