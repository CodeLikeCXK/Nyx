#include "SceneManifest.h"
#include "Utility.h"
#include "Hash.h"
#include "json.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace Renderer
{
    namespace
    {
        void StoreVec3(const Math::Vector3& v, float out[3])
        {
            out[0] = static_cast<float>(v.GetX());
            out[1] = static_cast<float>(v.GetY());
            out[2] = static_cast<float>(v.GetZ());
        }

        Math::Vector3 NormalizeSafe(const Math::Vector3& v)
        {
            const float x = static_cast<float>(v.GetX());
            const float y = static_cast<float>(v.GetY());
            const float z = static_cast<float>(v.GetZ());
            const float lenSq = x * x + y * y + z * z;
            if (lenSq <= 1e-8f)
                return Math::Vector3(0.0f, -1.0f, 0.0f);
            const float invLen = 1.0f / std::sqrt(lenSq);
            return Math::Vector3(x * invLen, y * invLen, z * invLen);
        }

        float DotVec3(const Math::Vector3& a, const Math::Vector3& b)
        {
            return static_cast<float>(a.GetX()) * static_cast<float>(b.GetX()) +
                   static_cast<float>(a.GetY()) * static_cast<float>(b.GetY()) +
                   static_cast<float>(a.GetZ()) * static_cast<float>(b.GetZ());
        }
    }

    bool SceneManifest::LoadFromJson(const std::wstring& path)
    {
        std::ifstream ifs(std::filesystem::path(path), std::ios::binary);
        if (!ifs.is_open())
            return false;

        try
        {
            nlohmann::json root = nlohmann::json::parse(ifs);
            Version = root.value("version", 0u);
            MiniAssetHash = root.value("miniAssetHash", std::string{});
            VlmArchiveHash = root.value("vlmArchiveHash", std::string{});
            ProbeArchiveHash = root.value("probeArchiveHash", std::string{});

            if (root.contains("bakedSunDirection") && root["bakedSunDirection"].is_array() && root["bakedSunDirection"].size() == 3)
            {
                BakedSunDirection = Math::Vector3(
                    root["bakedSunDirection"][0].get<float>(),
                    root["bakedSunDirection"][1].get<float>(),
                    root["bakedSunDirection"][2].get<float>());
            }
            if (root.contains("bakedSunColor") && root["bakedSunColor"].is_array() && root["bakedSunColor"].size() == 3)
            {
                BakedSunColor = Math::Vector3(
                    root["bakedSunColor"][0].get<float>(),
                    root["bakedSunColor"][1].get<float>(),
                    root["bakedSunColor"][2].get<float>());
            }

            BakedSunAngularDiameter = root.value("bakedSunAngularDiameter", 0.533f);
            BakedSunToSkyRatio = root.value("bakedSunToSkyRatio", 1.0f);

            StaticInstanceFlags.clear();
            if (root.contains("staticInstanceFlags") && root["staticInstanceFlags"].is_array())
            {
                for (const auto& entry : root["staticInstanceFlags"])
                    StaticInstanceFlags.push_back(static_cast<uint8_t>(entry.get<uint32_t>() != 0 ? 1u : 0u));
            }
        }
        catch (...)
        {
            return false;
        }

        return Version == kCurrentVersion;
    }

    bool SceneManifest::SaveToJson(const std::wstring& path) const
    {
        std::filesystem::path fsPath(path);
        if (fsPath.has_parent_path())
        {
            std::error_code ec;
            std::filesystem::create_directories(fsPath.parent_path(), ec);
        }

        float sunDir[3] = {};
        float sunColor[3] = {};
        StoreVec3(BakedSunDirection, sunDir);
        StoreVec3(BakedSunColor, sunColor);

        nlohmann::json root;
        root["version"] = Version;
        root["miniAssetHash"] = MiniAssetHash;
        root["vlmArchiveHash"] = VlmArchiveHash;
        root["probeArchiveHash"] = ProbeArchiveHash;
        root["bakedSunDirection"] = { sunDir[0], sunDir[1], sunDir[2] };
        root["bakedSunColor"] = { sunColor[0], sunColor[1], sunColor[2] };
        root["bakedSunAngularDiameter"] = BakedSunAngularDiameter;
        root["bakedSunToSkyRatio"] = BakedSunToSkyRatio;

        nlohmann::json flags = nlohmann::json::array();
        for (uint8_t flag : StaticInstanceFlags)
            flags.push_back(static_cast<uint32_t>(flag != 0 ? 1u : 0u));
        root["staticInstanceFlags"] = flags;

        std::ofstream ofs(fsPath, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open())
            return false;
        ofs << root.dump(2) << '\n';
        return ofs.good();
    }

    bool SceneManifest::ValidateAgainstScene(
        const DirectionalSunParams& sunParams,
        const std::string& miniHash,
        std::string& outReason) const
    {
        outReason.clear();

        if (Version != kCurrentVersion)
        {
            outReason = "manifest version mismatch";
            return false;
        }
        if (MiniAssetHash.empty())
        {
            outReason = "manifest missing miniAssetHash";
            return false;
        }
        if (!miniHash.empty() && MiniAssetHash != miniHash)
        {
            outReason = "miniAssetHash mismatch (geometry cache updated)";
            return false;
        }
        if (VlmArchiveHash.empty() && ProbeArchiveHash.empty())
        {
            outReason = "no baked VLM or probe archive present in manifest";
            return false;
        }

        const Math::Vector3 bakedDir = NormalizeSafe(BakedSunDirection);
        const Math::Vector3 currentDir = NormalizeSafe(sunParams.Direction);
        // BakerCLI stores light travel direction while SceneViewer uses to-sun vector; accept collinear vectors.
        if (std::fabs(DotVec3(bakedDir, currentDir)) < 0.9998f)
        {
            outReason = "sun direction diverged from baked manifest";
            return false;
        }
        if (std::fabs(BakedSunAngularDiameter - sunParams.AngularDiameterDeg) > 0.05f)
        {
            outReason = "sun angular diameter diverged from baked manifest";
            return false;
        }

        return true;
    }

    std::wstring SceneManifest::GetDefaultManifestPathForAsset(const std::wstring& assetPath)
    {
        return Utility::RemoveExtension(assetPath) + L".manifest.json";
    }

    std::string SceneManifest::ComputeFileQuickHash(const std::wstring& path)
    {
        std::ifstream ifs(std::filesystem::path(path), std::ios::binary | std::ios::ate);
        if (!ifs.is_open())
            return {};

        const std::streamsize fileSize = ifs.tellg();
        if (fileSize < 0)
            return {};

        constexpr std::streamsize kSampleBytes = 65536;
        std::vector<uint8_t> buffer;
        const uint64_t sizeU64 = static_cast<uint64_t>(fileSize);
        size_t hashValue = Utility::HashState(&sizeU64, 1);

        ifs.seekg(0, std::ios::beg);
        const std::streamsize headSize = (std::min)(fileSize, kSampleBytes);
        if (headSize > 0)
        {
            buffer.resize(static_cast<size_t>(headSize));
            ifs.read(reinterpret_cast<char*>(buffer.data()), headSize);
            hashValue = Utility::HashRange(
                reinterpret_cast<const uint32_t*>(buffer.data()),
                reinterpret_cast<const uint32_t*>(buffer.data() + (headSize & ~std::streamsize(3))),
                hashValue);
        }

        if (fileSize > kSampleBytes)
        {
            const std::streamsize tailSize = (std::min)(fileSize - headSize, kSampleBytes);
            ifs.seekg(fileSize - tailSize, std::ios::beg);
            buffer.resize(static_cast<size_t>(tailSize));
            ifs.read(reinterpret_cast<char*>(buffer.data()), tailSize);
            hashValue = Utility::HashRange(
                reinterpret_cast<const uint32_t*>(buffer.data()),
                reinterpret_cast<const uint32_t*>(buffer.data() + (tailSize & ~std::streamsize(3))),
                hashValue);
        }

        std::ostringstream oss;
        oss << std::hex << std::setw(16) << std::setfill('0') << static_cast<uint64_t>(hashValue)
            << "_" << static_cast<uint64_t>(fileSize);
        return oss.str();
    }
}
