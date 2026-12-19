#pragma once

#include "IGpuRayTracer.h"
#include "ProxyBvhBuilder.h"
#include "TextureConvert.h"
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

class ComputeContext;

namespace Renderer
{
    struct VlmBakeConfig
    {
        uint32_t AtlasResolution = 512u;
        uint32_t SamplesPerTexel = 8u;
        uint32_t BounceCount = 2u;
        uint32_t TileSize = 256u;
        uint32_t TileBorderPx = 4u;
        float SunDirection[3] = { 0.408248f, -0.816497f, 0.408248f }; // light travels toward -Y,+X,+Z
        float SunColor[3] = { 1.0f, 0.96f, 0.90f };
        float SunIntensity = 10.0f;
        float SunAngularDiameterDeg = 0.533f;
        float SkyIntensity = 1.0f;
        float ConvergenceVarianceEps = 0.01f;
        bool ParallelCpuBcEncode = true;
        TextureBcQuality BcQuality = TextureBcQuality::Fast;
    };

    struct VlmBakeStats
    {
        uint32_t OccupiedTexels = 0;
        uint32_t PrunedFlatTiles = 0;
        uint32_t TotalTiles = 0;
        uint64_t TotalRaysTraced = 0;
        float MeanSunVisibility = 0.0f;
        float MeanIrradianceLuma = 0.0f;
        double BakeSeconds = 0.0;
    };

    class VirtualLightmapBaker
    {
    public:
        explicit VirtualLightmapBaker(IGpuRayTracer* rayTracer = nullptr)
            : m_RayTracer(rayTracer)
        {
        }

        void SetRayTracer(IGpuRayTracer* rayTracer) { m_RayTracer = rayTracer; }

        bool BakeFeedCacheBounces(
            ComputeContext* ctx,
            const ProxySceneGeometry& scene,
            const Bvh4Blas& blas,
            const VlmBakeConfig& cfg);

        bool BakeMegaTextureTiles(
            ComputeContext* ctx,
            const ProxySceneGeometry& scene,
            const Bvh4Blas& blas,
            const VlmBakeConfig& cfg,
            VlmBakeStats& outStats);

        void DenoiseAndDilateCharts(uint32_t dilationPasses = 12u);
        uint32_t PruneFlatTilesToStaticMinMip();

        bool ExportNyxVtAndManifest(
            const std::wstring& vlmNyxVtPath,
            const std::wstring& manifestPath,
            const std::wstring& miniPath,
            const VlmBakeConfig& cfg,
            const std::vector<uint8_t>& staticInstanceFlags,
            std::string* outError = nullptr) const;

        bool LookupFeedCache(const float posWS[3], float outRadiance[3]) const;
        const std::vector<float>& GetLayer0Irradiance() const { return m_Layer0IrradianceRGBA32F; }
        const std::vector<uint8_t>& GetLayer1DirSunVis() const { return m_Layer1DirSunVisRGBA8; }
        const std::vector<uint8_t>& GetStaticMinMipMap() const { return m_StaticMinMipMap; }
        uint32_t GetMinMipWidth() const { return m_MinMipWidth; }
        uint32_t GetMinMipHeight() const { return m_MinMipHeight; }

    private:
        struct FeedCacheCell
        {
            float AccumRadiance[3] = {};
            uint32_t SampleCount = 0;
        };

        IGpuRayTracer* m_RayTracer = nullptr;
        uint32_t m_AtlasRes = 512u;
        uint32_t m_TileSize = 256u;
        uint32_t m_TileBorderPx = 4u;
        float m_FeedCellSize = 2.0f;
        std::unordered_map<uint64_t, FeedCacheCell> m_FeedCache;
        std::vector<float> m_Layer0IrradianceRGBA32F;
        std::vector<uint8_t> m_Layer1DirSunVisRGBA8;
        std::vector<int8_t> m_TexelNormalSNorm8;
        std::vector<uint8_t> m_OccupiedMask;
        std::vector<uint8_t> m_StaticMinMipMap;
        std::vector<VlmInstanceTransform> m_NodeLmTransforms;
        uint32_t m_MinMipWidth = 0;
        uint32_t m_MinMipHeight = 0;
        float m_ConvergenceVarianceEps = 0.01f;
    };
}

