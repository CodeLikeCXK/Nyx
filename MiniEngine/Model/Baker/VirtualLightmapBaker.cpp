#include "VirtualLightmapBaker.h"
#include "ComputeBvhRayTracer.h"
#include "ProgressReporter.h"
#include "SceneManifest.h"
#include "TextureConvert.h"
#include "NyxVtContainer.h"
#include "Utility.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace Renderer
{
    namespace
    {
        constexpr float kPi = 3.14159265359f;

        uint32_t HashWang(uint32_t s)
        {
            s = (s ^ 61u) ^ (s >> 16u);
            s *= 9u;
            s = s ^ (s >> 4u);
            s *= 0x27d4eb2du;
            s = s ^ (s >> 15u);
            return s;
        }

        float Rand01(uint32_t& state)
        {
            state = HashWang(state + 0x9e3779b9u);
            return static_cast<float>(state & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
        }

        void Normalize3(float v[3])
        {
            const float lenSq = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
            if (lenSq <= 1e-12f)
            {
                v[0] = 0.0f;
                v[1] = 1.0f;
                v[2] = 0.0f;
                return;
            }
            const float inv = 1.0f / std::sqrt(lenSq);
            v[0] *= inv;
            v[1] *= inv;
            v[2] *= inv;
        }

        void BuildOrthonormalBasis(const float n[3], float t[3], float b[3])
        {
            const float up[3] = {
                std::fabs(n[1]) < 0.99f ? 0.0f : 1.0f,
                std::fabs(n[1]) < 0.99f ? 1.0f : 0.0f,
                0.0f
            };
            t[0] = up[1] * n[2] - up[2] * n[1];
            t[1] = up[2] * n[0] - up[0] * n[2];
            t[2] = up[0] * n[1] - up[1] * n[0];
            Normalize3(t);
            b[0] = n[1] * t[2] - n[2] * t[1];
            b[1] = n[2] * t[0] - n[0] * t[2];
            b[2] = n[0] * t[1] - n[1] * t[0];
        }

        void SampleCosineHemisphere(const float n[3], float u1, float u2, float outDir[3])
        {
            const float r = std::sqrt(std::max(0.0f, u1));
            const float phi = 2.0f * kPi * u2;
            const float lx = r * std::cos(phi);
            const float ly = r * std::sin(phi);
            const float lz = std::sqrt(std::max(0.0f, 1.0f - u1));
            float t[3], b[3];
            BuildOrthonormalBasis(n, t, b);
            outDir[0] = lx * t[0] + ly * b[0] + lz * n[0];
            outDir[1] = lx * t[1] + ly * b[1] + lz * n[1];
            outDir[2] = lx * t[2] + ly * b[2] + lz * n[2];
            Normalize3(outDir);
        }

        uint64_t QuantizeFeedKey(const float p[3], float cellSize)
        {
            const int64_t ix = static_cast<int64_t>(std::floor(p[0] / cellSize)) & 0xFFFFF;
            const int64_t iy = static_cast<int64_t>(std::floor(p[1] / cellSize)) & 0xFFFFF;
            const int64_t iz = static_cast<int64_t>(std::floor(p[2] / cellSize)) & 0xFFFFF;
            return static_cast<uint64_t>(ix | (iy << 20) | (iz << 40));
        }

        struct TexelSampleSite
        {
            uint32_t PixelIdx = 0;
            float PosWS[3] = {};
            float NormalWS[3] = {};
        };
    }

    bool VirtualLightmapBaker::LookupFeedCache(const float posWS[3], float outRadiance[3]) const
    {
        const auto it = m_FeedCache.find(QuantizeFeedKey(posWS, m_FeedCellSize));
        if (it == m_FeedCache.end() || it->second.SampleCount == 0u)
        {
            outRadiance[0] = outRadiance[1] = outRadiance[2] = 0.0f;
            return false;
        }
        const float inv = 1.0f / static_cast<float>(it->second.SampleCount);
        outRadiance[0] = it->second.AccumRadiance[0] * inv;
        outRadiance[1] = it->second.AccumRadiance[1] * inv;
        outRadiance[2] = it->second.AccumRadiance[2] * inv;
        return true;
    }

    bool VirtualLightmapBaker::BakeFeedCacheBounces(
        ComputeContext* ctx,
        const ProxySceneGeometry& scene,
        const Bvh4Blas& blas,
        const VlmBakeConfig& cfg)
    {
        (void)blas;
        m_FeedCache.clear();
        if (scene.Triangles.empty() || m_RayTracer == nullptr)
            return false;

        const float dx = scene.BoundsMax[0] - scene.BoundsMin[0];
        const float dy = scene.BoundsMax[1] - scene.BoundsMin[1];
        const float dz = scene.BoundsMax[2] - scene.BoundsMin[2];
        const float diag = std::sqrt(dx * dx + dy * dy + dz * dz);
        m_FeedCellSize = std::max(0.5f, diag / 48.0f);

        // Uniformly sample triangles into a coarse direct-sun + sky feed cache for fast multi-bounce GI.
        const size_t maxSeedTris = 4096u;
        const size_t stride = std::max<size_t>(1u, scene.Triangles.size() / maxSeedTris);

        float toSun[3] = { -cfg.SunDirection[0], -cfg.SunDirection[1], -cfg.SunDirection[2] };
        Normalize3(toSun);

        std::vector<BakerRay> shadowRays;
        std::vector<uint32_t> seedTriIndices;
        shadowRays.reserve(maxSeedTris);
        seedTriIndices.reserve(maxSeedTris);

        for (size_t i = 0; i < scene.Triangles.size(); i += stride)
        {
            const Bvh4Triangle& tri = scene.Triangles[i];
            const float cx = (tri.V0[0] + tri.V1[0] + tri.V2[0]) / 3.0f;
            const float cy = (tri.V0[1] + tri.V1[1] + tri.V2[1]) / 3.0f;
            const float cz = (tri.V0[2] + tri.V1[2] + tri.V2[2]) / 3.0f;

            BakerRay ray;
            ray.Origin[0] = cx + tri.Normal[0] * 0.02f;
            ray.Origin[1] = cy + tri.Normal[1] * 0.02f;
            ray.Origin[2] = cz + tri.Normal[2] * 0.02f;
            ray.TMin = 0.01f;
            std::copy_n(toSun, 3, ray.Direction);
            ray.TMax = diag * 2.0f + 50.0f;
            shadowRays.push_back(ray);
            seedTriIndices.push_back(static_cast<uint32_t>(i));
        }

        std::vector<BakerHit> hits;
        m_RayTracer->DispatchRayBatch(ctx, shadowRays, hits);

        for (size_t s = 0; s < seedTriIndices.size(); ++s)
        {
            const Bvh4Triangle& tri = scene.Triangles[seedTriIndices[s]];
            const float nDotL = std::max(0.0f, tri.Normal[0] * toSun[0] + tri.Normal[1] * toSun[1] + tri.Normal[2] * toSun[2]);
            const float sunVis = (hits[s].TriangleIndex == UINT32_MAX) ? 1.0f : 0.0f;
            const float skyFactor = (0.5f + 0.5f * tri.Normal[1]) * cfg.SkyIntensity * 0.25f;

            float rad[3] = {
                tri.Emissive[0] + tri.Albedo[0] * (cfg.SunColor[0] * cfg.SunIntensity * nDotL * sunVis * 0.2f + skyFactor),
                tri.Emissive[1] + tri.Albedo[1] * (cfg.SunColor[1] * cfg.SunIntensity * nDotL * sunVis * 0.2f + skyFactor),
                tri.Emissive[2] + tri.Albedo[2] * (cfg.SunColor[2] * cfg.SunIntensity * nDotL * sunVis * 0.2f + skyFactor)
            };

            const float cx = (tri.V0[0] + tri.V1[0] + tri.V2[0]) / 3.0f;
            const float cy = (tri.V0[1] + tri.V1[1] + tri.V2[1]) / 3.0f;
            const float cz = (tri.V0[2] + tri.V1[2] + tri.V2[2]) / 3.0f;
            const float cPos[3] = { cx, cy, cz };
            FeedCacheCell& cell = m_FeedCache[QuantizeFeedKey(cPos, m_FeedCellSize)];
            cell.AccumRadiance[0] += rad[0];
            cell.AccumRadiance[1] += rad[1];
            cell.AccumRadiance[2] += rad[2];
            cell.SampleCount++;
        }

        return !m_FeedCache.empty();
    }

    bool VirtualLightmapBaker::BakeMegaTextureTiles(
        ComputeContext* ctx,
        const ProxySceneGeometry& scene,
        const Bvh4Blas& blas,
        const VlmBakeConfig& cfg,
        VlmBakeStats& outStats)
    {
        (void)blas;
        outStats = {};
        if (scene.Triangles.empty() || m_RayTracer == nullptr)
            return false;

        const auto startTime = std::chrono::steady_clock::now();

        m_AtlasRes = std::max(64u, cfg.AtlasResolution);
        m_TileSize = std::max(64u, cfg.TileSize);
        m_TileBorderPx = cfg.TileBorderPx;
        m_ConvergenceVarianceEps = cfg.ConvergenceVarianceEps;
        m_NodeLmTransforms = scene.NodeLmTransforms;

        const size_t pixelCount = static_cast<size_t>(m_AtlasRes) * m_AtlasRes;
        m_Layer0IrradianceRGBA32F.assign(pixelCount * 4u, 0.0f);
        m_Layer1DirSunVisRGBA8.resize(pixelCount * 4u);
        for (size_t p = 0; p < pixelCount; ++p)
        {
            m_Layer1DirSunVisRGBA8[p * 4u + 0u] = 128u;
            m_Layer1DirSunVisRGBA8[p * 4u + 1u] = 255u;
            m_Layer1DirSunVisRGBA8[p * 4u + 2u] = 128u;
            m_Layer1DirSunVisRGBA8[p * 4u + 3u] = 255u; // Safe StaticSunVis = 1.0 default
        }
        m_OccupiedMask.assign(pixelCount, 0u);

        // Rasterize ALL scene triangles (hole-free) into texel sample sites in LM UV space.
        std::vector<float> texelPos(pixelCount * 3u, 0.0f);
        std::vector<float> texelNormal(pixelCount * 3u, 0.0f);
        std::vector<uint32_t> texelTriIdx(pixelCount, UINT32_MAX);
        m_TexelNormalSNorm8.assign(pixelCount * 3u, 0);

        const size_t rasterCount = scene.RasterTriangles.empty() ? scene.Triangles.size() : scene.RasterTriangles.size();
        for (size_t ti = 0; ti < rasterCount; ++ti)
        {
            const float* v0 = scene.RasterTriangles.empty() ? scene.Triangles[ti].V0 : scene.RasterTriangles[ti].V0;
            const float* v1 = scene.RasterTriangles.empty() ? scene.Triangles[ti].V1 : scene.RasterTriangles[ti].V1;
            const float* v2 = scene.RasterTriangles.empty() ? scene.Triangles[ti].V2 : scene.RasterTriangles[ti].V2;
            const float* nrm = scene.RasterTriangles.empty() ? scene.Triangles[ti].Normal : scene.RasterTriangles[ti].Normal;
            const float* uv0 = scene.RasterTriangles.empty() ? scene.Triangles[ti].LmUv0 : scene.RasterTriangles[ti].LmUv0;
            const float* uv1 = scene.RasterTriangles.empty() ? scene.Triangles[ti].LmUv1 : scene.RasterTriangles[ti].LmUv1;
            const float* uv2 = scene.RasterTriangles.empty() ? scene.Triangles[ti].LmUv2 : scene.RasterTriangles[ti].LmUv2;

            const float x0 = uv0[0] * m_AtlasRes;
            const float y0 = uv0[1] * m_AtlasRes;
            const float x1 = uv1[0] * m_AtlasRes;
            const float y1 = uv1[1] * m_AtlasRes;
            const float x2 = uv2[0] * m_AtlasRes;
            const float y2 = uv2[1] * m_AtlasRes;

            const float area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
            if (std::fabs(area) < 1e-6f)
                continue;
            const float invArea = 1.0f / area;

            const int minX = std::max(0, static_cast<int>(std::floor(std::min({ x0, x1, x2 }))));
            const int maxX = std::min(static_cast<int>(m_AtlasRes) - 1, static_cast<int>(std::ceil(std::max({ x0, x1, x2 }))));
            const int minY = std::max(0, static_cast<int>(std::floor(std::min({ y0, y1, y2 }))));
            const int maxY = std::min(static_cast<int>(m_AtlasRes) - 1, static_cast<int>(std::ceil(std::max({ y0, y1, y2 }))));

            for (int py = minY; py <= maxY; ++py)
            {
                const float cy = static_cast<float>(py) + 0.5f;
                for (int px = minX; px <= maxX; ++px)
                {
                    const float cx = static_cast<float>(px) + 0.5f;
                    const float w0 = ((x1 - cx) * (y2 - cy) - (x2 - cx) * (y1 - cy)) * invArea;
                    const float w1 = ((x2 - cx) * (y0 - cy) - (x0 - cx) * (y2 - cy)) * invArea;
                    const float w2 = 1.0f - w0 - w1;
                    if (w0 < -0.05f || w1 < -0.05f || w2 < -0.05f)
                        continue;

                    const size_t pIdx = static_cast<size_t>(py) * m_AtlasRes + static_cast<size_t>(px);
                    if (m_OccupiedMask[pIdx] != 0u)
                        continue;

                    m_OccupiedMask[pIdx] = 1u;
                    texelTriIdx[pIdx] = static_cast<uint32_t>(ti);
                    for (int a = 0; a < 3; ++a)
                    {
                        texelPos[pIdx * 3u + a] = w0 * v0[a] + w1 * v1[a] + w2 * v2[a];
                        texelNormal[pIdx * 3u + a] = nrm[a];
                        m_TexelNormalSNorm8[pIdx * 3u + a] = static_cast<int8_t>(std::clamp(std::lround(nrm[a] * 127.0f), -127l, 127l));
                    }
                }
            }
        }

        std::vector<uint32_t> activePixels;
        activePixels.reserve(pixelCount / 2u);
        for (size_t i = 0; i < pixelCount; ++i)
        {
            if (m_OccupiedMask[i] != 0u)
                activePixels.push_back(static_cast<uint32_t>(i));
        }

        outStats.OccupiedTexels = static_cast<uint32_t>(activePixels.size());
        if (activePixels.empty())
            return true;

        float toSun[3] = { -cfg.SunDirection[0], -cfg.SunDirection[1], -cfg.SunDirection[2] };
        Normalize3(toSun);
        const float dx = scene.BoundsMax[0] - scene.BoundsMin[0];
        const float dy = scene.BoundsMax[1] - scene.BoundsMin[1];
        const float dz = scene.BoundsMax[2] - scene.BoundsMin[2];
        const float maxRayLen = std::max(50.0f, std::sqrt(dx * dx + dy * dy + dz * dz) * 1.5f);

        const uint32_t spp = std::max(1u, cfg.SamplesPerTexel);
        const uint32_t sunGridN = (spp >= 16u) ? 4u : ((spp >= 9u) ? 3u : ((spp >= 4u) ? 2u : 1u));
        const uint32_t sunSamples = sunGridN * sunGridN;
        const uint32_t giSamples = std::max(1u, spp);
        const float sunConeSin = std::sin(std::max(0.05f, cfg.SunAngularDiameterDeg) * (kPi / 180.0f) * 0.5f);

        const uint64_t totalPlannedRays =
            static_cast<uint64_t>(activePixels.size()) * static_cast<uint64_t>(sunSamples + giSamples);
        const size_t texelsPerChunk = std::max<size_t>(
            256u,
            65536u / std::max<size_t>(1u, std::max(sunSamples, giSamples)));
        const ComputeBvhRayTracer* computeTracer = dynamic_cast<const ComputeBvhRayTracer*>(m_RayTracer);

        Utility::ProgressReporter progress(
            "[bake-lighting] Stage 2/4",
            static_cast<double>(std::max<uint64_t>(1ull, totalPlannedRays)),
            2.0,
            0.08);

        // Stream sun visibility + indirect hemisphere rays in bounded texel chunks (caps RAM/VRAM & prevents TDR).
        std::vector<BakerRay> rayBatch;
        std::vector<BakerHit> hitBatch;
        std::vector<float> chunkSunVis(texelsPerChunk, 0.0f);
        double sumVis = 0.0;
        double sumLuma = 0.0;

        for (size_t base = 0; base < activePixels.size(); base += texelsPerChunk)
        {
            const size_t chunkCount = std::min(texelsPerChunk, activePixels.size() - base);

            // Pass A: Stratified sub-texel supersampled soft sun visibility (eliminates hard shadow staircasing)
            rayBatch.resize(chunkCount * sunSamples);
            const bool useRasterTris = !scene.RasterTriangles.empty();
            for (size_t localIdx = 0; localIdx < chunkCount; ++localIdx)
            {
                const uint32_t pIdx = activePixels[base + localIdx];
                const float* p = &texelPos[static_cast<size_t>(pIdx) * 3u];
                const float* n = &texelNormal[static_cast<size_t>(pIdx) * 3u];
                const uint32_t px = pIdx % m_AtlasRes;
                const uint32_t py = pIdx / m_AtlasRes;
                const uint32_t ti = texelTriIdx[pIdx];

                const float* v0 = nullptr;
                const float* v1 = nullptr;
                const float* v2 = nullptr;
                float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f, x2 = 0.0f, y2 = 0.0f, invTriArea = 0.0f;
                bool hasTri = (ti != UINT32_MAX && ti < rasterCount);
                if (hasTri)
                {
                    v0 = useRasterTris ? scene.RasterTriangles[ti].V0 : scene.Triangles[ti].V0;
                    v1 = useRasterTris ? scene.RasterTriangles[ti].V1 : scene.Triangles[ti].V1;
                    v2 = useRasterTris ? scene.RasterTriangles[ti].V2 : scene.Triangles[ti].V2;
                    const float* uv0 = useRasterTris ? scene.RasterTriangles[ti].LmUv0 : scene.Triangles[ti].LmUv0;
                    const float* uv1 = useRasterTris ? scene.RasterTriangles[ti].LmUv1 : scene.Triangles[ti].LmUv1;
                    const float* uv2 = useRasterTris ? scene.RasterTriangles[ti].LmUv2 : scene.Triangles[ti].LmUv2;
                    x0 = uv0[0] * m_AtlasRes; y0 = uv0[1] * m_AtlasRes;
                    x1 = uv1[0] * m_AtlasRes; y1 = uv1[1] * m_AtlasRes;
                    x2 = uv2[0] * m_AtlasRes; y2 = uv2[1] * m_AtlasRes;
                    const float triArea = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
                    if (std::fabs(triArea) >= 1e-6f)
                        invTriArea = 1.0f / triArea;
                    else
                        hasTri = false;
                }

                float st[3], sb[3];
                BuildOrthonormalBasis(toSun, st, sb);
                for (uint32_t s = 0; s < sunSamples; ++s)
                {
                    uint32_t rng = pIdx * 1973u + s * 9277u + 17u;
                    float samplePos[3] = { p[0], p[1], p[2] };
                    if (hasTri)
                    {
                        const uint32_t gx = s % sunGridN;
                        const uint32_t gy = s / sunGridN;
                        const float sx = static_cast<float>(px) + (static_cast<float>(gx) + 0.15f + 0.70f * Rand01(rng)) / static_cast<float>(sunGridN);
                        const float sy = static_cast<float>(py) + (static_cast<float>(gy) + 0.15f + 0.70f * Rand01(rng)) / static_cast<float>(sunGridN);
                        float w0 = ((x1 - sx) * (y2 - sy) - (x2 - sx) * (y1 - sy)) * invTriArea;
                        float w1 = ((x2 - sx) * (y0 - sy) - (x0 - sx) * (y2 - sy)) * invTriArea;
                        float w2 = 1.0f - w0 - w1;
                        w0 = std::max(0.0f, w0);
                        w1 = std::max(0.0f, w1);
                        w2 = std::max(0.0f, w2);
                        const float wSum = w0 + w1 + w2;
                        if (wSum > 1e-5f)
                        {
                            const float invSum = 1.0f / wSum;
                            w0 *= invSum;
                            w1 *= invSum;
                            w2 *= invSum;
                            samplePos[0] = w0 * v0[0] + w1 * v1[0] + w2 * v2[0];
                            samplePos[1] = w0 * v0[1] + w1 * v1[1] + w2 * v2[1];
                            samplePos[2] = w0 * v0[2] + w1 * v1[2] + w2 * v2[2];
                        }
                    }

                    const float r = std::sqrt(Rand01(rng)) * sunConeSin;
                    const float phi = 2.0f * kPi * Rand01(rng);
                    float dir[3] = {
                        toSun[0] + r * (std::cos(phi) * st[0] + std::sin(phi) * sb[0]),
                        toSun[1] + r * (std::cos(phi) * st[1] + std::sin(phi) * sb[1]),
                        toSun[2] + r * (std::cos(phi) * st[2] + std::sin(phi) * sb[2])
                    };
                    Normalize3(dir);

                    BakerRay& ray = rayBatch[localIdx * sunSamples + s];
                    ray.Origin[0] = samplePos[0] + n[0] * 0.02f;
                    ray.Origin[1] = samplePos[1] + n[1] * 0.02f;
                    ray.Origin[2] = samplePos[2] + n[2] * 0.02f;
                    ray.TMin = 0.01f;
                    std::copy_n(dir, 3, ray.Direction);
                    ray.TMax = maxRayLen;
                }
            }
            m_RayTracer->DispatchRayBatch(ctx, rayBatch, hitBatch);
            outStats.TotalRaysTraced += rayBatch.size();

            for (size_t localIdx = 0; localIdx < chunkCount; ++localIdx)
            {
                uint32_t unoccluded = 0u;
                for (uint32_t s = 0; s < sunSamples; ++s)
                {
                    if (hitBatch[localIdx * sunSamples + s].TriangleIndex == UINT32_MAX)
                        ++unoccluded;
                }
                const float vis = static_cast<float>(unoccluded) / static_cast<float>(sunSamples);
                chunkSunVis[localIdx] = vis;
                sumVis += vis;
            }

            // Pass B: Cosine-weighted multi-bounce indirect irradiance via BVH + Feed Cache
            rayBatch.resize(chunkCount * giSamples);
            for (size_t localIdx = 0; localIdx < chunkCount; ++localIdx)
            {
                const uint32_t pIdx = activePixels[base + localIdx];
                const float* p = &texelPos[static_cast<size_t>(pIdx) * 3u];
                const float* n = &texelNormal[static_cast<size_t>(pIdx) * 3u];
                for (uint32_t s = 0; s < giSamples; ++s)
                {
                    uint32_t rng = pIdx * 48611u + s * 31337u + 97u;
                    BakerRay& ray = rayBatch[localIdx * giSamples + s];
                    ray.Origin[0] = p[0] + n[0] * 0.02f;
                    ray.Origin[1] = p[1] + n[1] * 0.02f;
                    ray.Origin[2] = p[2] + n[2] * 0.02f;
                    ray.TMin = 0.01f;
                    SampleCosineHemisphere(n, Rand01(rng), Rand01(rng), ray.Direction);
                    ray.TMax = maxRayLen * 0.5f;
                }
            }
            m_RayTracer->DispatchRayBatch(ctx, rayBatch, hitBatch);
            outStats.TotalRaysTraced += rayBatch.size();

            for (size_t localIdx = 0; localIdx < chunkCount; ++localIdx)
            {
                const uint32_t pIdx = activePixels[base + localIdx];
                const float* n = &texelNormal[static_cast<size_t>(pIdx) * 3u];

                float accumIrr[3] = {};
                float domDir[3] = {};

                for (uint32_t s = 0; s < giSamples; ++s)
                {
                    const BakerRay& r = rayBatch[localIdx * giSamples + s];
                    const BakerHit& h = hitBatch[localIdx * giSamples + s];
                    float sampleRad[3] = {};
                    if (h.TriangleIndex == UINT32_MAX)
                    {
                        const float skyGradient = 0.4f + 0.6f * std::max(0.0f, r.Direction[1]);
                        sampleRad[0] = 0.45f * cfg.SkyIntensity * skyGradient;
                        sampleRad[1] = 0.55f * cfg.SkyIntensity * skyGradient;
                        sampleRad[2] = 0.72f * cfg.SkyIntensity * skyGradient;
                    }
                    else if (cfg.BounceCount > 1u && h.TriangleIndex < scene.Triangles.size())
                    {
                        const float hitPos[3] = {
                            r.Origin[0] + r.Direction[0] * h.T,
                            r.Origin[1] + r.Direction[1] * h.T,
                            r.Origin[2] + r.Direction[2] * h.T
                        };
                        float cached[3] = {};
                        if (LookupFeedCache(hitPos, cached))
                        {
                            std::copy_n(cached, 3, sampleRad);
                        }
                        else
                        {
                            const Bvh4Triangle& hitTri = scene.Triangles[h.TriangleIndex];
                            std::copy_n(hitTri.Emissive, 3, sampleRad);
                        }
                    }

                    const float luma = 0.2126f * sampleRad[0] + 0.7152f * sampleRad[1] + 0.0722f * sampleRad[2];
                    accumIrr[0] += sampleRad[0];
                    accumIrr[1] += sampleRad[1];
                    accumIrr[2] += sampleRad[2];
                    domDir[0] += r.Direction[0] * (luma + 0.05f);
                    domDir[1] += r.Direction[1] * (luma + 0.05f);
                    domDir[2] += r.Direction[2] * (luma + 0.05f);
                }

                const float invSpp = 1.0f / static_cast<float>(giSamples);
                const size_t dst = static_cast<size_t>(pIdx) * 4u;
                m_Layer0IrradianceRGBA32F[dst + 0u] = accumIrr[0] * invSpp;
                m_Layer0IrradianceRGBA32F[dst + 1u] = accumIrr[1] * invSpp;
                m_Layer0IrradianceRGBA32F[dst + 2u] = accumIrr[2] * invSpp;
                m_Layer0IrradianceRGBA32F[dst + 3u] = 1.0f;

                // Directional gradient encoded in [0,1] RGB + StaticSunVis in A.
                if (domDir[0] * domDir[0] + domDir[1] * domDir[1] + domDir[2] * domDir[2] < 1e-8f)
                    std::copy_n(n, 3, domDir);
                Normalize3(domDir);
                m_Layer1DirSunVisRGBA8[dst + 0u] = static_cast<uint8_t>(std::clamp((domDir[0] * 0.5f + 0.5f) * 255.0f, 0.0f, 255.0f));
                m_Layer1DirSunVisRGBA8[dst + 1u] = static_cast<uint8_t>(std::clamp((domDir[1] * 0.5f + 0.5f) * 255.0f, 0.0f, 255.0f));
                m_Layer1DirSunVisRGBA8[dst + 2u] = static_cast<uint8_t>(std::clamp((domDir[2] * 0.5f + 0.5f) * 255.0f, 0.0f, 255.0f));
                m_Layer1DirSunVisRGBA8[dst + 3u] = static_cast<uint8_t>(std::clamp(chunkSunVis[localIdx] * 255.0f, 0.0f, 255.0f));

                sumLuma += 0.2126 * m_Layer0IrradianceRGBA32F[dst + 0u] +
                           0.7152 * m_Layer0IrradianceRGBA32F[dst + 1u] +
                           0.0722 * m_Layer0IrradianceRGBA32F[dst + 2u];
            }

            const double elapsedNow = std::max(1e-4,
                std::chrono::duration<double>(std::chrono::steady_clock::now() - startTime).count());
            const double mRaysPerSec = (static_cast<double>(outStats.TotalRaysTraced) / 1e6) / elapsedNow;
            const bool usingGpu = (computeTracer != nullptr) && computeTracer->IsUsingGpuCompute();
            char detail[256];
            if (computeTracer != nullptr && usingGpu)
            {
                std::snprintf(
                    detail,
                    sizeof(detail),
                    "GPU chunk=%u (%.1fms) | rays %.2fM/%.2fM (%.2f Mrays/s)",
                    computeTracer->GetCurrentChunkRays(),
                    computeTracer->GetLastChunkMs(),
                    static_cast<double>(outStats.TotalRaysTraced) / 1e6,
                    static_cast<double>(totalPlannedRays) / 1e6,
                    mRaysPerSec);
            }
            else
            {
                std::snprintf(
                    detail,
                    sizeof(detail),
                    "CPU | rays %.2fM/%.2fM (%.2f Mrays/s)",
                    static_cast<double>(outStats.TotalRaysTraced) / 1e6,
                    static_cast<double>(totalPlannedRays) / 1e6,
                    mRaysPerSec);
            }
            progress.Update(
                static_cast<double>(outStats.TotalRaysTraced),
                detail,
                base + chunkCount >= activePixels.size());
        }

        const auto endTime = std::chrono::steady_clock::now();
        outStats.MeanSunVisibility = static_cast<float>(sumVis / activePixels.size());
        outStats.MeanIrradianceLuma = static_cast<float>(sumLuma / activePixels.size());
        outStats.BakeSeconds = std::max(1e-4, std::chrono::duration<double>(endTime - startTime).count());

        char summary[160];
        std::snprintf(
            summary,
            sizeof(summary),
            "texels=%u, rays=%llu (%.2f Mrays/s)",
            outStats.OccupiedTexels,
            static_cast<unsigned long long>(outStats.TotalRaysTraced),
            (static_cast<double>(outStats.TotalRaysTraced) / 1e6) / outStats.BakeSeconds);
        progress.Finish(summary);
        return true;
    }

    void VirtualLightmapBaker::DenoiseAndDilateCharts(uint32_t dilationPasses)
    {
        if (m_AtlasRes == 0u || m_OccupiedMask.empty())
            return;

        Utility::ProgressReporter progress(
            "[bake-lighting] Stage 3/4",
            static_cast<double>(1u + dilationPasses),
            2.0,
            0.08);
        progress.Update(0.0, "Bilateral smoothing", true);

        // 1-pass normal-aware bilateral smoothing (Layer0) + coplanar AA tent filter (Layer1.a StaticSunVis).
        std::vector<float> smoothed0 = m_Layer0IrradianceRGBA32F;
        std::vector<uint8_t> smoothed1Alpha(static_cast<size_t>(m_AtlasRes) * m_AtlasRes, 255u);
        const bool hasNormals = (m_TexelNormalSNorm8.size() == static_cast<size_t>(m_AtlasRes) * m_AtlasRes * 3u);
        const int atlasDim = static_cast<int>(m_AtlasRes);
        #pragma omp parallel for schedule(static)
        for (int y = 0; y < atlasDim; ++y)
        {
            for (int x = 0; x < atlasDim; ++x)
            {
                const size_t cIdx = static_cast<size_t>(y) * m_AtlasRes + static_cast<size_t>(x);
                if (m_OccupiedMask[cIdx] == 0u)
                    continue;

                float accum[3] = {};
                float wSum = 0.0f;
                float visAccum = 0.0f;
                float visWSum = 0.0f;
                const float* cVal = &m_Layer0IrradianceRGBA32F[cIdx * 4u];
                const float cnx = hasNormals ? (static_cast<float>(m_TexelNormalSNorm8[cIdx * 3u + 0u]) / 127.0f) : 0.0f;
                const float cny = hasNormals ? (static_cast<float>(m_TexelNormalSNorm8[cIdx * 3u + 1u]) / 127.0f) : 1.0f;
                const float cnz = hasNormals ? (static_cast<float>(m_TexelNormalSNorm8[cIdx * 3u + 2u]) / 127.0f) : 0.0f;

                for (int dy = -1; dy <= 1; ++dy)
                {
                    for (int dx = -1; dx <= 1; ++dx)
                    {
                        const int nx = x + dx;
                        const int ny = y + dy;
                        if (nx < 0 || ny < 0 || nx >= atlasDim || ny >= atlasDim)
                            continue;
                        const size_t nIdx = static_cast<size_t>(ny) * m_AtlasRes + static_cast<size_t>(nx);
                        if (m_OccupiedMask[nIdx] == 0u)
                            continue;

                        float nDot = 1.0f;
                        if (hasNormals)
                        {
                            const float nnx = static_cast<float>(m_TexelNormalSNorm8[nIdx * 3u + 0u]) / 127.0f;
                            const float nny = static_cast<float>(m_TexelNormalSNorm8[nIdx * 3u + 1u]) / 127.0f;
                            const float nnz = static_cast<float>(m_TexelNormalSNorm8[nIdx * 3u + 2u]) / 127.0f;
                            nDot = cnx * nnx + cny * nny + cnz * nnz;
                        }

                        if (nDot > 0.80f)
                        {
                            const float* nVal = &m_Layer0IrradianceRGBA32F[nIdx * 4u];
                            const float diff =
                                std::fabs(nVal[0] - cVal[0]) +
                                std::fabs(nVal[1] - cVal[1]) +
                                std::fabs(nVal[2] - cVal[2]);
                            const float w = std::exp(-diff * 2.0f);
                            accum[0] += nVal[0] * w;
                            accum[1] += nVal[1] * w;
                            accum[2] += nVal[2] * w;
                            wSum += w;
                        }

                        if (nDot > 0.92f)
                        {
                            const float k = (dx == 0 && dy == 0) ? 4.0f : ((dx == 0 || dy == 0) ? 2.0f : 1.0f);
                            visAccum += static_cast<float>(m_Layer1DirSunVisRGBA8[nIdx * 4u + 3u]) * k;
                            visWSum += k;
                        }
                    }
                }
                if (wSum > 0.0f)
                {
                    smoothed0[cIdx * 4u + 0u] = accum[0] / wSum;
                    smoothed0[cIdx * 4u + 1u] = accum[1] / wSum;
                    smoothed0[cIdx * 4u + 2u] = accum[2] / wSum;
                }
                if (visWSum > 0.0f)
                    smoothed1Alpha[cIdx] = static_cast<uint8_t>(std::clamp(std::lround(visAccum / visWSum), 0l, 255l));
                else
                    smoothed1Alpha[cIdx] = m_Layer1DirSunVisRGBA8[cIdx * 4u + 3u];
            }
        }
        m_Layer0IrradianceRGBA32F.swap(smoothed0);
        for (size_t i = 0; i < smoothed1Alpha.size(); ++i)
        {
            if (m_OccupiedMask[i] != 0u)
                m_Layer1DirSunVisRGBA8[i * 4u + 3u] = smoothed1Alpha[i];
        }
        std::vector<uint8_t>().swap(smoothed1Alpha);
        std::vector<int8_t>().swap(m_TexelNormalSNorm8);

        // Gutter dilation across tile borders using pre-allocated ping-pong buffers.
        std::vector<uint8_t> occ = m_OccupiedMask;
        std::vector<uint8_t> nextOcc = occ;
        std::vector<float> next0 = m_Layer0IrradianceRGBA32F;
        std::vector<uint8_t> next1 = m_Layer1DirSunVisRGBA8;

        for (uint32_t pass = 0; pass < dilationPasses; ++pass)
        {
            std::copy(occ.begin(), occ.end(), nextOcc.begin());
            std::copy(m_Layer0IrradianceRGBA32F.begin(), m_Layer0IrradianceRGBA32F.end(), next0.begin());
            std::copy(m_Layer1DirSunVisRGBA8.begin(), m_Layer1DirSunVisRGBA8.end(), next1.begin());

            #pragma omp parallel for schedule(static)
            for (int y = 0; y < atlasDim; ++y)
            {
                for (int x = 0; x < atlasDim; ++x)
                {
                    const size_t cIdx = static_cast<size_t>(y) * m_AtlasRes + static_cast<size_t>(x);
                    if (occ[cIdx] != 0u)
                        continue;

                    float acc0[3] = {};
                    uint32_t acc1[4] = {};
                    uint32_t cnt = 0u;
                    const int offsets[4][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
                    for (int k = 0; k < 4; ++k)
                    {
                        const int nx = x + offsets[k][0];
                        const int ny = y + offsets[k][1];
                        if (nx < 0 || ny < 0 || nx >= atlasDim || ny >= atlasDim)
                            continue;
                        const size_t nIdx = static_cast<size_t>(ny) * m_AtlasRes + static_cast<size_t>(nx);
                        if (occ[nIdx] == 0u)
                            continue;
                        acc0[0] += m_Layer0IrradianceRGBA32F[nIdx * 4u + 0u];
                        acc0[1] += m_Layer0IrradianceRGBA32F[nIdx * 4u + 1u];
                        acc0[2] += m_Layer0IrradianceRGBA32F[nIdx * 4u + 2u];
                        acc1[0] += m_Layer1DirSunVisRGBA8[nIdx * 4u + 0u];
                        acc1[1] += m_Layer1DirSunVisRGBA8[nIdx * 4u + 1u];
                        acc1[2] += m_Layer1DirSunVisRGBA8[nIdx * 4u + 2u];
                        acc1[3] += m_Layer1DirSunVisRGBA8[nIdx * 4u + 3u];
                        ++cnt;
                    }
                    if (cnt > 0u)
                    {
                        nextOcc[cIdx] = 1u;
                        next0[cIdx * 4u + 0u] = acc0[0] / cnt;
                        next0[cIdx * 4u + 1u] = acc0[1] / cnt;
                        next0[cIdx * 4u + 2u] = acc0[2] / cnt;
                        next0[cIdx * 4u + 3u] = 1.0f;
                        next1[cIdx * 4u + 0u] = static_cast<uint8_t>(acc1[0] / cnt);
                        next1[cIdx * 4u + 1u] = static_cast<uint8_t>(acc1[1] / cnt);
                        next1[cIdx * 4u + 2u] = static_cast<uint8_t>(acc1[2] / cnt);
                        next1[cIdx * 4u + 3u] = static_cast<uint8_t>(acc1[3] / cnt);
                    }
                }
            }
            occ.swap(nextOcc);
            m_Layer0IrradianceRGBA32F.swap(next0);
            m_Layer1DirSunVisRGBA8.swap(next1);

            char msg[96];
            std::snprintf(msg, sizeof(msg), "Gutter dilation pass %u/%u", pass + 1u, dilationPasses);
            progress.Update(static_cast<double>(2u + pass), msg, pass + 1u == dilationPasses);
        }

        // Fill any remaining unoccupied background/crack texels with mean occupied irradiance & StaticSunVis=1.0
        // so bilinear interpolation never darkens surface borders into pitch-black spots.
        double avgIrr[3] = { 0.0, 0.0, 0.0 };
        size_t occCount = 0u;
        const size_t totalPx = static_cast<size_t>(m_AtlasRes) * m_AtlasRes;
        for (size_t i = 0; i < totalPx; ++i)
        {
            if (occ[i] != 0u)
            {
                avgIrr[0] += m_Layer0IrradianceRGBA32F[i * 4u + 0u];
                avgIrr[1] += m_Layer0IrradianceRGBA32F[i * 4u + 1u];
                avgIrr[2] += m_Layer0IrradianceRGBA32F[i * 4u + 2u];
                ++occCount;
            }
        }
        const float fillR = (occCount > 0u) ? static_cast<float>(avgIrr[0] / occCount) : 0.25f;
        const float fillG = (occCount > 0u) ? static_cast<float>(avgIrr[1] / occCount) : 0.25f;
        const float fillB = (occCount > 0u) ? static_cast<float>(avgIrr[2] / occCount) : 0.25f;
        for (size_t i = 0; i < totalPx; ++i)
        {
            if (occ[i] == 0u)
            {
                m_Layer0IrradianceRGBA32F[i * 4u + 0u] = fillR;
                m_Layer0IrradianceRGBA32F[i * 4u + 1u] = fillG;
                m_Layer0IrradianceRGBA32F[i * 4u + 2u] = fillB;
                m_Layer0IrradianceRGBA32F[i * 4u + 3u] = 1.0f;
                m_Layer1DirSunVisRGBA8[i * 4u + 0u] = 128u;
                m_Layer1DirSunVisRGBA8[i * 4u + 1u] = 255u;
                m_Layer1DirSunVisRGBA8[i * 4u + 2u] = 128u;
                m_Layer1DirSunVisRGBA8[i * 4u + 3u] = 255u;
            }
        }

        progress.Finish("Denoise & gutter dilation complete");
    }

    uint32_t VirtualLightmapBaker::PruneFlatTilesToStaticMinMip()
    {
        if (m_AtlasRes == 0u || m_TileSize == 0u)
            return 0u;

        m_MinMipWidth = std::max(1u, (m_AtlasRes + m_TileSize - 1u) / m_TileSize);
        m_MinMipHeight = m_MinMipWidth;
        m_StaticMinMipMap.assign(static_cast<size_t>(m_MinMipWidth) * m_MinMipHeight, 0u);

        uint32_t flatCount = 0u;
        for (uint32_t ty = 0; ty < m_MinMipHeight; ++ty)
        {
            for (uint32_t tx = 0; tx < m_MinMipWidth; ++tx)
            {
                const uint32_t x0 = tx * m_TileSize;
                const uint32_t y0 = ty * m_TileSize;
                const uint32_t x1 = std::min(m_AtlasRes, x0 + m_TileSize);
                const uint32_t y1 = std::min(m_AtlasRes, y0 + m_TileSize);

                float minL = 1e9f;
                float maxL = -1e9f;
                float minVis = 1.0f;
                float maxVis = 0.0f;
                for (uint32_t y = y0; y < y1; ++y)
                {
                    for (uint32_t x = x0; x < x1; ++x)
                    {
                        const size_t pIdx = static_cast<size_t>(y) * m_AtlasRes + x;
                        const float luma =
                            0.2126f * m_Layer0IrradianceRGBA32F[pIdx * 4u + 0u] +
                            0.7152f * m_Layer0IrradianceRGBA32F[pIdx * 4u + 1u] +
                            0.0722f * m_Layer0IrradianceRGBA32F[pIdx * 4u + 2u];
                        const float vis = static_cast<float>(m_Layer1DirSunVisRGBA8[pIdx * 4u + 3u]) / 255.0f;
                        minL = std::min(minL, luma);
                        maxL = std::max(maxL, luma);
                        minVis = std::min(minVis, vis);
                        maxVis = std::max(maxVis, vis);
                    }
                }

                const float span = maxL - minL;
                const bool isFlat = (span <= m_ConvergenceVarianceEps) && ((maxVis - minVis) <= 0.02f);
                m_StaticMinMipMap[static_cast<size_t>(ty) * m_MinMipWidth + tx] = isFlat ? 4u : 0u;
                if (isFlat)
                    ++flatCount;
            }
        }
        return flatCount;
    }

    bool VirtualLightmapBaker::ExportNyxVtAndManifest(
        const std::wstring& vlmNyxVtPath,
        const std::wstring& manifestPath,
        const std::wstring& miniPath,
        const VlmBakeConfig& cfg,
        const std::vector<uint8_t>& staticInstanceFlags,
        std::string* outError) const
    {
        VlmTileEncodeInput encInput;
        encInput.Width = m_AtlasRes;
        encInput.Height = m_AtlasRes;
        encInput.Layer0Ptr = m_Layer0IrradianceRGBA32F.data();
        encInput.Layer1Ptr = m_Layer1DirSunVisRGBA8.data();
        encInput.ParallelCpuFallback = cfg.ParallelCpuBcEncode;
        encInput.Quality = cfg.BcQuality;

        VlmEncodedMipChain encoded;
        if (!EncodeVlmTilesBc6hBc7(encInput, encoded, outError))
            return false;

        Graphics::NyxVtStreamWriter writer;
        if (!writer.Begin(vlmNyxVtPath, 2u, 0ull, Graphics::kNyxVtFlagHasVlmMetadata, outError))
            return false;

        auto makeTexInput = [&](DXGI_FORMAT fmt,
            const std::vector<std::vector<uint8_t>>& mips,
            const std::vector<uint32_t>& pitches,
            uint32_t pairId)
        {
            Graphics::NyxVtTextureInput tex = {};
            tex.Width = encoded.Width;
            tex.Height = encoded.Height;
            tex.Format = fmt;
            tex.EnableLZ4 = true;
            tex.TileBorderTexels = static_cast<uint16_t>(cfg.TileBorderPx);
            tex.LockstepPairTexId = pairId;
            tex.Mips.resize(mips.size());
            for (size_t m = 0; m < mips.size(); ++m)
            {
                tex.Mips[m].Data = mips[m].data();
                tex.Mips[m].RowPitch = pitches[m];
                tex.Mips[m].SlicePitch = static_cast<uint32_t>(mips[m].size());
            }
            return tex;
        };

        const Graphics::NyxVtTextureInput tex0 = makeTexInput(
            DXGI_FORMAT_BC6H_UF16, encoded.Layer0Bc6hMips, encoded.RowPitches0, 1u);
        const Graphics::NyxVtTextureInput tex1 = makeTexInput(
            DXGI_FORMAT_BC7_UNORM, encoded.Layer1Bc7Mips, encoded.RowPitches1, 0u);

        if (!writer.SetTexture(0u, tex0, outError) || !writer.SetTexture(1u, tex1, outError))
        {
            writer.Abort();
            return false;
        }

        Graphics::NyxVtLightingHeader lightHdr = {};
        lightHdr.TileBorderTexels = static_cast<uint16_t>(cfg.TileBorderPx);
        lightHdr.LockstepPairTexId = 1u;
        lightHdr.StaticMinMipWidth = m_MinMipWidth;
        lightHdr.StaticMinMipHeight = m_MinMipHeight;
        std::copy_n(cfg.SunDirection, 3, lightHdr.SunDirection);
        std::copy_n(cfg.SunColor, 3, lightHdr.SunColor);
        lightHdr.SunAngularDiameterDeg = cfg.SunAngularDiameterDeg;
        lightHdr.SunToSkyRatio = (cfg.SkyIntensity > 1e-5f) ? (cfg.SunIntensity / cfg.SkyIntensity) : cfg.SunIntensity;
        writer.SetLightingMetadata(lightHdr, m_StaticMinMipMap);

        if (!writer.Finalize(outError))
            return false;

        if (!m_NodeLmTransforms.empty())
        {
            const std::wstring lutPath = Utility::RemoveExtension(vlmNyxVtPath) + L".lut.bin";
            std::filesystem::path lutFsPath(lutPath);
            std::ofstream lutOfs(lutFsPath, std::ios::binary | std::ios::trunc);
            if (!lutOfs.is_open())
            {
                if (outError != nullptr)
                    *outError = "Failed to open VLM Instance LUT sidecar for writing";
                return false;
            }

            struct VlmInstanceLutFileHeader
            {
                uint32_t Magic = kVlmChartLutMagic;
                uint32_t Version = kVlmChartLutVersion;
                uint32_t EntryCount = 0u;
                uint32_t Reserved = 0u;
            } lutHdr;
            lutHdr.EntryCount = static_cast<uint32_t>(m_NodeLmTransforms.size());

            lutOfs.write(reinterpret_cast<const char*>(&lutHdr), sizeof(lutHdr));
            lutOfs.write(
                reinterpret_cast<const char*>(m_NodeLmTransforms.data()),
                m_NodeLmTransforms.size() * sizeof(VlmInstanceTransform));
            if (!lutOfs.good())
            {
                if (outError != nullptr)
                    *outError = "Failed writing VLM Instance LUT sidecar";
                return false;
            }
        }

        SceneManifest manifest;
        manifest.LoadFromJson(manifestPath);
        manifest.Version = SceneManifest::kCurrentVersion;
        if (!miniPath.empty())
            manifest.MiniAssetHash = SceneManifest::ComputeFileQuickHash(miniPath);
        if (manifest.MiniAssetHash.empty())
            manifest.MiniAssetHash = "proxy_gltf_bake";
        manifest.VlmArchiveHash = SceneManifest::ComputeFileQuickHash(vlmNyxVtPath);
        manifest.BakedSunDirection = Math::Vector3(cfg.SunDirection[0], cfg.SunDirection[1], cfg.SunDirection[2]);
        manifest.BakedSunColor = Math::Vector3(cfg.SunColor[0], cfg.SunColor[1], cfg.SunColor[2]);
        manifest.BakedSunAngularDiameter = cfg.SunAngularDiameterDeg;
        manifest.BakedSunToSkyRatio = lightHdr.SunToSkyRatio;
        if (!staticInstanceFlags.empty())
            manifest.StaticInstanceFlags = staticInstanceFlags;

        if (!manifest.SaveToJson(manifestPath))
        {
            if (outError != nullptr)
                *outError = "Failed to save SceneManifest JSON";
            return false;
        }

        return true;
    }
}

