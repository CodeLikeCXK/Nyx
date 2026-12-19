#include "PathTracedProbeBaker.h"
#include "ProgressReporter.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>

namespace Renderer
{
    namespace
    {
        constexpr float kPi = 3.14159265359f;

        void ProjectDirToSh9(const float d[3], float sh[9])
        {
            const float x = d[0];
            const float y = d[1];
            const float z = d[2];
            sh[0] = 0.282095f;
            sh[1] = 0.488603f * y;
            sh[2] = 0.488603f * z;
            sh[3] = 0.488603f * x;
            sh[4] = 1.092548f * x * y;
            sh[5] = 1.092548f * y * z;
            sh[6] = 0.315392f * (3.0f * z * z - 1.0f);
            sh[7] = 1.092548f * x * z;
            sh[8] = 0.546274f * (x * x - y * y);
        }

        void NormalizeVec3(float v[3])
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
    }

    void PathTracedProbeBaker::RelocateTrappedProbes(
        const ProxySceneGeometry& scene,
        const Bvh4Blas& blas,
        const ProbeBakeConfig& cfg)
    {
        m_RelocatedCount = 0u;
        m_Probes.clear();

        const uint32_t nx = std::max(1u, cfg.GridDim[0]);
        const uint32_t ny = std::max(1u, cfg.GridDim[1]);
        const uint32_t nz = std::max(1u, cfg.GridDim[2]);

        m_Header = {};
        m_Header.Magic = kProbeArchiveMagic;
        m_Header.Version = kProbeArchiveVersion;
        m_Header.GridDim[0] = nx;
        m_Header.GridDim[1] = ny;
        m_Header.GridDim[2] = nz;
        m_Header.ProbeCount = nx * ny * nz;

        // Estimate walkable vertical band from upward-facing triangles so probes concentrate near streets/interiors.
        std::vector<float> floorYs;
        floorYs.reserve(std::min<size_t>(scene.Triangles.size(), 65536u));
        const size_t triStride = std::max<size_t>(1u, scene.Triangles.size() / 65536u);
        for (size_t i = 0u; i < scene.Triangles.size(); i += triStride)
        {
            const Bvh4Triangle& tri = scene.Triangles[i];
            if (tri.Normal[1] > 0.7f)
            {
                const float cy = (tri.V0[1] + tri.V1[1] + tri.V2[1]) / 3.0f;
                floorYs.push_back(cy);
            }
        }
        float groundY = scene.BoundsMin[1];
        if (!floorYs.empty())
        {
            std::sort(floorYs.begin(), floorYs.end());
            groundY = floorYs[floorYs.size() * 15u / 100u];
        }

        for (int a = 0; a < 3; ++a)
        {
            const float span = std::max(1.0f, scene.BoundsMax[a] - scene.BoundsMin[a]);
            m_Header.GridOrigin[a] = scene.BoundsMin[a] + 0.05f * span;
            m_Header.CellSpacing[a] = (span * 0.90f) / static_cast<float>(std::max(1u, cfg.GridDim[a] - 1u));
        }
        if (scene.BoundsMax[1] - scene.BoundsMin[1] > 14.0f)
        {
            const float yOrigin = std::max(scene.BoundsMin[1] + 0.5f, groundY + 0.75f);
            const float yTop = std::min(scene.BoundsMax[1] - 0.5f, groundY + 12.5f);
            if (yTop > yOrigin + 1.0f)
            {
                m_Header.GridOrigin[1] = yOrigin;
                m_Header.CellSpacing[1] = std::max(1.0f, (yTop - yOrigin) / static_cast<float>(std::max(1u, ny - 1u)));
            }
        }

        m_Probes.resize(m_Header.ProbeCount);

        constexpr float kInvSqrt3 = 0.57735026919f;
        const float probeDirs[14][3] = {
            { 1.0f, 0.0f, 0.0f }, { -1.0f, 0.0f, 0.0f },
            { 0.0f, 1.0f, 0.0f }, { 0.0f, -1.0f, 0.0f },
            { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, -1.0f },
            { kInvSqrt3, kInvSqrt3, kInvSqrt3 }, { -kInvSqrt3, kInvSqrt3, kInvSqrt3 },
            { kInvSqrt3, -kInvSqrt3, kInvSqrt3 }, { -kInvSqrt3, -kInvSqrt3, kInvSqrt3 },
            { kInvSqrt3, kInvSqrt3, -kInvSqrt3 }, { -kInvSqrt3, kInvSqrt3, -kInvSqrt3 },
            { kInvSqrt3, -kInvSqrt3, -kInvSqrt3 }, { -kInvSqrt3, -kInvSqrt3, -kInvSqrt3 }
        };

        auto classifyPosition = [&](const float pos[3], uint32_t& outBackHits, uint32_t& outFrontHits,
            float& outMinEscDist, float outEscapeVec[3], float& outMinFrontDist, float outFrontNormal[3])
        {
            outBackHits = 0u;
            outFrontHits = 0u;
            outMinEscDist = 1e6f;
            outMinFrontDist = 1e6f;
            outEscapeVec[0] = outEscapeVec[1] = outEscapeVec[2] = 0.0f;
            outFrontNormal[0] = 0.0f;
            outFrontNormal[1] = 1.0f;
            outFrontNormal[2] = 0.0f;

            for (int k = 0; k < 14; ++k)
            {
                BvhRayHit hit;
                if (ProxyBvhBuilder::IntersectRay4Wide(blas, pos, probeDirs[k], 0.001f, 4.0f, hit) &&
                    hit.TriangleIndex < scene.Triangles.size())
                {
                    const Bvh4Triangle& tri = scene.Triangles[hit.TriangleIndex];
                    const float dotN =
                        probeDirs[k][0] * tri.Normal[0] +
                        probeDirs[k][1] * tri.Normal[1] +
                        probeDirs[k][2] * tri.Normal[2];
                    if (dotN > 0.0f)
                    {
                        ++outBackHits;
                        if (hit.T < outMinEscDist)
                        {
                            outMinEscDist = hit.T;
                            outEscapeVec[0] = probeDirs[k][0];
                            outEscapeVec[1] = probeDirs[k][1];
                            outEscapeVec[2] = probeDirs[k][2];
                        }
                    }
                    else
                    {
                        ++outFrontHits;
                        if (hit.T < outMinFrontDist)
                        {
                            outMinFrontDist = hit.T;
                            outFrontNormal[0] = tri.Normal[0];
                            outFrontNormal[1] = tri.Normal[1];
                            outFrontNormal[2] = tri.Normal[2];
                        }
                    }
                }
            }
        };

        for (uint32_t z = 0; z < nz; ++z)
        {
            for (uint32_t y = 0; y < ny; ++y)
            {
                for (uint32_t x = 0; x < nx; ++x)
                {
                    const size_t idx = (static_cast<size_t>(z) * ny + y) * nx + x;
                    Sh9ProbeRecord& probe = m_Probes[idx];
                    probe.Position[0] = m_Header.GridOrigin[0] + x * m_Header.CellSpacing[0];
                    probe.Position[1] = m_Header.GridOrigin[1] + y * m_Header.CellSpacing[1];
                    probe.Position[2] = m_Header.GridOrigin[2] + z * m_Header.CellSpacing[2];

                    uint32_t backHits = 0u;
                    uint32_t frontHits = 0u;
                    float escapeVec[3] = {};
                    float frontNormal[3] = {};
                    float minEscDist = 1e6f;
                    float minFrontDist = 1e6f;
                    classifyPosition(probe.Position, backHits, frontHits, minEscDist, escapeVec, minFrontDist, frontNormal);

                    const uint32_t totalHits = backHits + frontHits;
                    if ((backHits >= 5u || (backHits >= 3u && backHits * 2u >= totalHits)) && minEscDist < 3.5f)
                    {
                        const float push = minEscDist + 0.45f;
                        probe.Position[0] += escapeVec[0] * push;
                        probe.Position[1] += escapeVec[1] * push;
                        probe.Position[2] += escapeVec[2] * push;
                        ++m_RelocatedCount;
                        classifyPosition(probe.Position, backHits, frontHits, minEscDist, escapeVec, minFrontDist, frontNormal);
                    }

                    const uint32_t newTotal = backHits + frontHits;
                    if (backHits >= 6u || (backHits >= 4u && backHits * 2u >= newTotal))
                    {
                        probe.Validity = 0.0f;
                    }
                    else
                    {
                        if (minFrontDist < 0.40f)
                        {
                            const float nudge = 0.45f - minFrontDist;
                            probe.Position[0] += frontNormal[0] * nudge;
                            probe.Position[1] += frontNormal[1] * nudge;
                            probe.Position[2] += frontNormal[2] * nudge;
                        }
                        if (y == 0u)
                        {
                            const float rayOrigin[3] = { probe.Position[0], probe.Position[1] + 3.0f, probe.Position[2] };
                            const float downDir[3] = { 0.0f, -1.0f, 0.0f };
                            BvhRayHit groundHit;
                            if (ProxyBvhBuilder::IntersectRay4Wide(blas, rayOrigin, downDir, 0.01f, 6.0f, groundHit) &&
                                groundHit.TriangleIndex < scene.Triangles.size() &&
                                scene.Triangles[groundHit.TriangleIndex].Normal[1] > 0.6f)
                            {
                                probe.Position[1] = (rayOrigin[1] - groundHit.T) + 1.0f;
                            }
                        }
                        probe.Validity = (backHits >= 3u) ? 0.5f : 1.0f;
                    }
                }
            }
        }
    }

    bool PathTracedProbeBaker::BakeIrradianceSh9Grid(
        ComputeContext* ctx,
        const ProxySceneGeometry& scene,
        const Bvh4Blas& blas,
        const ProbeBakeConfig& cfg)
    {
        if (m_RayTracer == nullptr || scene.Triangles.empty())
            return false;

        if (m_Probes.empty())
            RelocateTrappedProbes(scene, blas, cfg);

        const uint32_t spp = std::max(8u, cfg.SamplesPerProbe);
        const float goldenAngle = kPi * (3.0f - std::sqrt(5.0f));
        const float maxRayLen = 200.0f;

        float toSun[3] = { -cfg.SunDirection[0], -cfg.SunDirection[1], -cfg.SunDirection[2] };
        NormalizeVec3(toSun);

        const size_t probesPerChunk = std::max<size_t>(16u, 65536u / spp);
        Utility::ProgressReporter progress(
            "[bake-probes]",
            static_cast<double>(std::max<size_t>(1u, m_Probes.size())),
            2.0,
            0.08);

        std::vector<BakerRay> rayBatch;
        std::vector<BakerHit> hits;

        for (size_t base = 0; base < m_Probes.size(); base += probesPerChunk)
        {
            const size_t chunkProbes = std::min(probesPerChunk, m_Probes.size() - base);
            rayBatch.resize(chunkProbes * spp);

            for (size_t localIdx = 0; localIdx < chunkProbes; ++localIdx)
            {
                const Sh9ProbeRecord& probe = m_Probes[base + localIdx];
                for (uint32_t s = 0; s < spp; ++s)
                {
                    const float t = (static_cast<float>(s) + 0.5f) / static_cast<float>(spp);
                    const float y = 1.0f - 2.0f * t;
                    const float r = std::sqrt(std::max(0.0f, 1.0f - y * y));
                    const float phi = goldenAngle * static_cast<float>(s);

                    BakerRay& ray = rayBatch[localIdx * spp + s];
                    std::copy_n(probe.Position, 3, ray.Origin);
                    ray.TMin = 0.02f;
                    ray.Direction[0] = r * std::cos(phi);
                    ray.Direction[1] = y;
                    ray.Direction[2] = r * std::sin(phi);
                    ray.TMax = maxRayLen;
                }
            }

            m_RayTracer->DispatchRayBatch(ctx, rayBatch, hits);

            // Trace sun visibility shadow rays for all valid primary hits so interior/alley probes match VLM occlusion.
            std::vector<BakerRay> shadowRays;
            std::vector<uint32_t> shadowMap(rayBatch.size(), UINT32_MAX);
            shadowRays.reserve(rayBatch.size());
            for (size_t i = 0u; i < rayBatch.size(); ++i)
            {
                const BakerHit& hit = hits[i];
                if (hit.TriangleIndex == UINT32_MAX || hit.TriangleIndex >= scene.Triangles.size())
                    continue;
                const Bvh4Triangle& tri = scene.Triangles[hit.TriangleIndex];
                const BakerRay& ray = rayBatch[i];
                BakerRay sr;
                sr.Origin[0] = ray.Origin[0] + ray.Direction[0] * hit.T + tri.Normal[0] * 0.04f;
                sr.Origin[1] = ray.Origin[1] + ray.Direction[1] * hit.T + tri.Normal[1] * 0.04f;
                sr.Origin[2] = ray.Origin[2] + ray.Direction[2] * hit.T + tri.Normal[2] * 0.04f;
                sr.TMin = 0.02f;
                sr.Direction[0] = toSun[0];
                sr.Direction[1] = toSun[1];
                sr.Direction[2] = toSun[2];
                sr.TMax = maxRayLen;
                shadowMap[i] = static_cast<uint32_t>(shadowRays.size());
                shadowRays.push_back(sr);
            }

            std::vector<BakerHit> shadowHits;
            if (!shadowRays.empty())
                m_RayTracer->DispatchRayBatch(ctx, shadowRays, shadowHits);

            const float weight = (4.0f * kPi) / static_cast<float>(spp);
            for (size_t localIdx = 0; localIdx < chunkProbes; ++localIdx)
            {
                Sh9ProbeRecord& probe = m_Probes[base + localIdx];
                std::fill_n(probe.ShR, 9, 0.0f);
                std::fill_n(probe.ShG, 9, 0.0f);
                std::fill_n(probe.ShB, 9, 0.0f);
                if (probe.Validity <= 0.01f)
                    continue;

                for (uint32_t s = 0; s < spp; ++s)
                {
                    const size_t rayIdx = localIdx * spp + s;
                    const BakerRay& ray = rayBatch[rayIdx];
                    const BakerHit& hit = hits[rayIdx];
                    float rad[3] = {};
                    if (hit.TriangleIndex == UINT32_MAX)
                    {
                        const float sky = (0.4f + 0.6f * std::max(0.0f, ray.Direction[1])) * cfg.SkyIntensity;
                        rad[0] = 0.45f * sky;
                        rad[1] = 0.55f * sky;
                        rad[2] = 0.72f * sky;
                    }
                    else if (hit.TriangleIndex < scene.Triangles.size())
                    {
                        const Bvh4Triangle& tri = scene.Triangles[hit.TriangleIndex];
                        const float nDotL = std::max(0.0f,
                            tri.Normal[0] * toSun[0] + tri.Normal[1] * toSun[1] + tri.Normal[2] * toSun[2]);
                        const uint32_t sIdx = shadowMap[rayIdx];
                        const float sunVis = (sIdx != UINT32_MAX && sIdx < shadowHits.size() &&
                            shadowHits[sIdx].TriangleIndex == UINT32_MAX) ? 1.0f : 0.0f;
                        const float skyFactor = (0.5f + 0.5f * tri.Normal[1]) * cfg.SkyIntensity * 0.25f;
                        rad[0] = std::min(tri.Emissive[0], 4.0f) + tri.Albedo[0] * (cfg.SunColor[0] * cfg.SunIntensity * nDotL * sunVis * 0.20f + skyFactor);
                        rad[1] = std::min(tri.Emissive[1], 4.0f) + tri.Albedo[1] * (cfg.SunColor[1] * cfg.SunIntensity * nDotL * sunVis * 0.20f + skyFactor);
                        rad[2] = std::min(tri.Emissive[2], 4.0f) + tri.Albedo[2] * (cfg.SunColor[2] * cfg.SunIntensity * nDotL * sunVis * 0.20f + skyFactor);
                    }

                    float basis[9];
                    ProjectDirToSh9(ray.Direction, basis);
                    for (int b = 0; b < 9; ++b)
                    {
                        probe.ShR[b] += rad[0] * basis[b] * weight;
                        probe.ShG[b] += rad[1] * basis[b] * weight;
                        probe.ShB[b] += rad[2] * basis[b] * weight;
                    }
                }
            }

            char detail[128];
            std::snprintf(
                detail,
                sizeof(detail),
                "probes %zu/%zu (%u spp)",
                base + chunkProbes,
                m_Probes.size(),
                spp);
            progress.Update(
                static_cast<double>(base + chunkProbes),
                detail,
                base + chunkProbes >= m_Probes.size());
        }

        char summary[96];
        std::snprintf(summary, sizeof(summary), "%zu SH9 probes (%u spp)", m_Probes.size(), spp);
        progress.Finish(summary);
        return true;
    }

    void PathTracedProbeBaker::BakeChebyshevAndReflectionProbes_P3()
    {
        // Reserved for Phase P3 Chebyshev visibility & local reflection probe cube export.
    }

    bool PathTracedProbeBaker::ExportProbeArchive(const std::wstring& outPath, std::string* outError) const
    {
        if (m_Probes.empty())
        {
            if (outError != nullptr)
                *outError = "No baked probes to export";
            return false;
        }

        std::filesystem::path fsPath(outPath);
        if (fsPath.has_parent_path())
        {
            std::error_code ec;
            std::filesystem::create_directories(fsPath.parent_path(), ec);
        }

        std::ofstream ofs(fsPath, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open())
        {
            if (outError != nullptr)
                *outError = "Failed to open probe archive for writing";
            return false;
        }

        ofs.write(reinterpret_cast<const char*>(&m_Header), sizeof(m_Header));
        ofs.write(reinterpret_cast<const char*>(m_Probes.data()), m_Probes.size() * sizeof(Sh9ProbeRecord));
        return ofs.good();
    }
}

