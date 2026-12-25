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

        uint32_t HashWangProbe(uint32_t s)
        {
            s = (s ^ 61u) ^ (s >> 16u);
            s *= 9u;
            s = s ^ (s >> 4u);
            s *= 0x27d4eb2du;
            s = s ^ (s >> 15u);
            return s;
        }

        float Rand01Probe(uint32_t& state)
        {
            state = HashWangProbe(state + 0x9e3779b9u);
            return static_cast<float>(state & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
        }

        void BuildBasisProbe(const float n[3], float t[3], float b[3])
        {
            const float up[3] = {
                std::fabs(n[1]) < 0.99f ? 0.0f : 1.0f,
                std::fabs(n[1]) < 0.99f ? 1.0f : 0.0f,
                0.0f
            };
            t[0] = up[1] * n[2] - up[2] * n[1];
            t[1] = up[2] * n[0] - up[0] * n[2];
            t[2] = up[0] * n[1] - up[1] * n[0];
            NormalizeVec3(t);
            b[0] = n[1] * t[2] - n[2] * t[1];
            b[1] = n[2] * t[0] - n[0] * t[2];
            b[2] = n[0] * t[1] - n[1] * t[0];
        }

        void SampleCosineHemisphereProbe(const float n[3], float u1, float u2, float outDir[3])
        {
            const float r = std::sqrt(std::max(0.0f, u1));
            const float phi = 2.0f * kPi * u2;
            const float lx = r * std::cos(phi);
            const float ly = r * std::sin(phi);
            const float lz = std::sqrt(std::max(0.0f, 1.0f - u1));
            float t[3], b[3];
            BuildBasisProbe(n, t, b);
            outDir[0] = lx * t[0] + ly * b[0] + lz * n[0];
            outDir[1] = lx * t[1] + ly * b[1] + lz * n[1];
            outDir[2] = lx * t[2] + ly * b[2] + lz * n[2];
            NormalizeVec3(outDir);
        }
    }

    void PathTracedProbeBaker::RelocateTrappedProbes(
        const ProxySceneGeometry& scene,
        const Bvh4Blas& blas,
        const ProbeBakeConfig& cfg)
    {
        m_RelocatedCount = 0u;
        m_Probes.clear();
        m_Volumes.clear();

        // Build primary Volume 0 (tight 5%-95% percentile X/Z bounds for large scenes).
        const uint32_t nx0 = std::max(1u, cfg.GridDim[0]);
        const uint32_t ny0 = std::max(1u, cfg.GridDim[1]);
        const uint32_t nz0 = std::max(1u, cfg.GridDim[2]);

        std::vector<float> floorYs;
        std::vector<float> centXs;
        std::vector<float> centZs;
        const size_t sampleCap = 65536u;
        floorYs.reserve(std::min<size_t>(scene.Triangles.size(), sampleCap));
        const bool useTight = cfg.TightPercentilePrimaryBounds && scene.Triangles.size() > 10000u;
        if (useTight)
        {
            centXs.reserve(std::min<size_t>(scene.Triangles.size(), sampleCap));
            centZs.reserve(std::min<size_t>(scene.Triangles.size(), sampleCap));
        }

        const size_t triStride = std::max<size_t>(1u, scene.Triangles.size() / sampleCap);
        for (size_t i = 0u; i < scene.Triangles.size(); i += triStride)
        {
            const Bvh4Triangle& tri = scene.Triangles[i];
            const float cy = (tri.V0[1] + tri.V1[1] + tri.V2[1]) / 3.0f;
            if (tri.Normal[1] > 0.7f)
                floorYs.push_back(cy);
            if (useTight)
            {
                centXs.push_back((tri.V0[0] + tri.V1[0] + tri.V2[0]) / 3.0f);
                centZs.push_back((tri.V0[2] + tri.V1[2] + tri.V2[2]) / 3.0f);
            }
        }

        float groundY = scene.BoundsMin[1];
        if (!floorYs.empty())
        {
            std::sort(floorYs.begin(), floorYs.end());
            groundY = floorYs[floorYs.size() * 15u / 100u];
        }

        ProbeVolumeSpec primarySpec = {};
        primarySpec.GridDim[0] = nx0;
        primarySpec.GridDim[1] = ny0;
        primarySpec.GridDim[2] = nz0;
        primarySpec.Priority = 0.0f;
        for (int a = 0; a < 3; ++a)
        {
            const float span = std::max(1.0f, scene.BoundsMax[a] - scene.BoundsMin[a]);
            primarySpec.BoundsMin[a] = scene.BoundsMin[a] + 0.05f * span;
            primarySpec.BoundsMax[a] = scene.BoundsMax[a] - 0.05f * span;
        }
        if (useTight && centXs.size() >= 100u)
        {
            std::sort(centXs.begin(), centXs.end());
            std::sort(centZs.begin(), centZs.end());
            const size_t lo = centXs.size() * 5u / 100u;
            const size_t hi = centXs.size() * 95u / 100u;
            primarySpec.BoundsMin[0] = std::max(scene.BoundsMin[0], centXs[lo] - 2.0f);
            primarySpec.BoundsMax[0] = std::min(scene.BoundsMax[0], centXs[hi] + 2.0f);
            primarySpec.BoundsMin[2] = std::max(scene.BoundsMin[2], centZs[lo] - 2.0f);
            primarySpec.BoundsMax[2] = std::min(scene.BoundsMax[2], centZs[hi] + 2.0f);
        }
        if (scene.BoundsMax[1] - scene.BoundsMin[1] > 14.0f)
        {
            const float yOrigin = std::max(scene.BoundsMin[1] + 0.5f, groundY + 0.75f);
            const float yTop = std::min(scene.BoundsMax[1] - 0.5f, groundY + 20.0f);
            if (yTop > yOrigin + 1.0f)
            {
                primarySpec.BoundsMin[1] = yOrigin;
                primarySpec.BoundsMax[1] = yTop;
            }
        }

        std::vector<ProbeVolumeSpec> allSpecs;
        allSpecs.reserve(std::min<size_t>(1u + cfg.ExtraVolumes.size(), kMaxProbeVolumes));
        allSpecs.push_back(primarySpec);
        for (size_t i = 0; i < cfg.ExtraVolumes.size() && allSpecs.size() < kMaxProbeVolumes; ++i)
        {
            ProbeVolumeSpec extra = cfg.ExtraVolumes[i];
            if (extra.Priority <= 0.0f)
                extra.Priority = 1.0f + static_cast<float>(i);
            allSpecs.push_back(extra);
        }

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

        for (size_t volIdx = 0; volIdx < allSpecs.size(); ++volIdx)
        {
            const ProbeVolumeSpec& spec = allSpecs[volIdx];
            const uint32_t nx = std::max(1u, spec.GridDim[0]);
            const uint32_t ny = std::max(1u, spec.GridDim[1]);
            const uint32_t nz = std::max(1u, spec.GridDim[2]);

            ProbeVolumeDesc desc = {};
            desc.ProbeOffset = static_cast<uint32_t>(m_Probes.size());
            desc.ProbeCount = nx * ny * nz;
            desc.GridDim[0] = nx;
            desc.GridDim[1] = ny;
            desc.GridDim[2] = nz;
            desc.Priority = spec.Priority;
            for (int a = 0; a < 3; ++a)
            {
                const float span = std::max(0.5f, spec.BoundsMax[a] - spec.BoundsMin[a]);
                desc.GridOrigin[a] = spec.BoundsMin[a];
                desc.CellSpacing[a] = span / static_cast<float>(std::max(1u, desc.GridDim[a] - 1u));
            }
            const float minSpacing = std::min({ desc.CellSpacing[0], desc.CellSpacing[1], desc.CellSpacing[2] });
            const bool isExtraVol = (volIdx > 0u);
            const float maxEscPush = isExtraVol ? std::min(1.5f, 0.35f * minSpacing) : 4.0f;

            const size_t baseIdx = m_Probes.size();
            m_Probes.resize(baseIdx + desc.ProbeCount);

            for (uint32_t z = 0; z < nz; ++z)
            {
                for (uint32_t y = 0; y < ny; ++y)
                {
                    for (uint32_t x = 0; x < nx; ++x)
                    {
                        const size_t idx = baseIdx + (static_cast<size_t>(z) * ny + y) * nx + x;
                        Sh9ProbeRecord& probe = m_Probes[idx];
                        probe.Position[0] = desc.GridOrigin[0] + x * desc.CellSpacing[0];
                        probe.Position[1] = desc.GridOrigin[1] + y * desc.CellSpacing[1];
                        probe.Position[2] = desc.GridOrigin[2] + z * desc.CellSpacing[2];
                        probe.SunVisibility = 1.0f;

                        uint32_t backHits = 0u;
                        uint32_t frontHits = 0u;
                        float escapeVec[3] = {};
                        float frontNormal[3] = {};
                        float minEscDist = 1e6f;
                        float minFrontDist = 1e6f;
                        classifyPosition(probe.Position, backHits, frontHits, minEscDist, escapeVec, minFrontDist, frontNormal);

                        const uint32_t totalHits = backHits + frontHits;
                        if ((backHits >= 5u || (backHits >= 3u && backHits * 2u >= totalHits)) && minEscDist < maxEscPush)
                        {
                            const float push = std::min(minEscDist + 0.45f, maxEscPush);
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
                                const float nudge = std::min(0.45f - minFrontDist, isExtraVol ? 0.35f : 0.45f);
                                probe.Position[0] += frontNormal[0] * nudge;
                                probe.Position[1] += frontNormal[1] * nudge;
                                probe.Position[2] += frontNormal[2] * nudge;
                            }
                            if (!isExtraVol && y == 0u)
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

            m_Volumes.push_back(desc);
        }

        m_Header = {};
        m_Header.Magic = kProbeArchiveMagic;
        m_Header.Version = kProbeArchiveVersion;
        m_Header.ProbeCount = static_cast<uint32_t>(m_Probes.size());
        if (!m_Volumes.empty())
        {
            std::copy_n(m_Volumes[0].GridDim, 3, m_Header.GridDim);
            std::copy_n(m_Volumes[0].GridOrigin, 3, m_Header.GridOrigin);
            std::copy_n(m_Volumes[0].CellSpacing, 3, m_Header.CellSpacing);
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
        constexpr uint32_t kProbeSunSamples = 8u;

        float toSun[3] = { -cfg.SunDirection[0], -cfg.SunDirection[1], -cfg.SunDirection[2] };
        NormalizeVec3(toSun);
        float sunT[3], sunB[3];
        BuildBasisProbe(toSun, sunT, sunB);

        const size_t probesPerChunk = std::max<size_t>(16u, 32768u / spp);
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

            // For every primary hit: trace (a) sun shadow ray AND (b) true secondary bounce sky-visibility ray.
            std::vector<BakerRay> secondaryRays;
            std::vector<uint32_t> shadowMap(rayBatch.size(), UINT32_MAX);
            secondaryRays.reserve(rayBatch.size() * 2u);
            for (size_t i = 0u; i < rayBatch.size(); ++i)
            {
                const BakerHit& hit = hits[i];
                if (hit.TriangleIndex == UINT32_MAX || hit.TriangleIndex >= scene.Triangles.size())
                    continue;
                const Bvh4Triangle& tri = scene.Triangles[hit.TriangleIndex];
                const BakerRay& ray = rayBatch[i];
                const float hx = ray.Origin[0] + ray.Direction[0] * hit.T + tri.Normal[0] * 0.04f;
                const float hy = ray.Origin[1] + ray.Direction[1] * hit.T + tri.Normal[1] * 0.04f;
                const float hz = ray.Origin[2] + ray.Direction[2] * hit.T + tri.Normal[2] * 0.04f;

                shadowMap[i] = static_cast<uint32_t>(secondaryRays.size());

                BakerRay sr;
                sr.Origin[0] = hx; sr.Origin[1] = hy; sr.Origin[2] = hz;
                sr.TMin = 0.02f;
                sr.Direction[0] = toSun[0]; sr.Direction[1] = toSun[1]; sr.Direction[2] = toSun[2];
                sr.TMax = maxRayLen;
                secondaryRays.push_back(sr);

                uint32_t rng = static_cast<uint32_t>(base + i) * 747796405u + 2891336453u;
                BakerRay br;
                br.Origin[0] = hx; br.Origin[1] = hy; br.Origin[2] = hz;
                br.TMin = 0.02f;
                SampleCosineHemisphereProbe(tri.Normal, Rand01Probe(rng), Rand01Probe(rng), br.Direction);
                br.TMax = maxRayLen * 0.5f;
                secondaryRays.push_back(br);
            }

            std::vector<BakerHit> secondaryHits;
            if (!secondaryRays.empty())
                m_RayTracer->DispatchRayBatch(ctx, secondaryRays, secondaryHits);

            // Trace 8 jittered sun-cone rays directly from each valid probe position for probe.SunVisibility.
            std::vector<BakerRay> probeSunRays(chunkProbes * kProbeSunSamples);
            for (size_t localIdx = 0; localIdx < chunkProbes; ++localIdx)
            {
                const Sh9ProbeRecord& probe = m_Probes[base + localIdx];
                for (uint32_t k = 0; k < kProbeSunSamples; ++k)
                {
                    uint32_t rng = static_cast<uint32_t>(base + localIdx) * 1973u + k * 9277u + 31u;
                    const float jx = (Rand01Probe(rng) - 0.5f) * 0.10f;
                    const float jy = (Rand01Probe(rng) - 0.5f) * 0.10f;
                    const float jz = (Rand01Probe(rng) - 0.5f) * 0.10f;
                    const float cr = std::sqrt(Rand01Probe(rng)) * 0.01f;
                    const float cphi = 2.0f * kPi * Rand01Probe(rng);
                    float dir[3] = {
                        toSun[0] + cr * (std::cos(cphi) * sunT[0] + std::sin(cphi) * sunB[0]),
                        toSun[1] + cr * (std::cos(cphi) * sunT[1] + std::sin(cphi) * sunB[1]),
                        toSun[2] + cr * (std::cos(cphi) * sunT[2] + std::sin(cphi) * sunB[2])
                    };
                    NormalizeVec3(dir);

                    BakerRay& pr = probeSunRays[localIdx * kProbeSunSamples + k];
                    pr.Origin[0] = probe.Position[0] + jx;
                    pr.Origin[1] = probe.Position[1] + jy;
                    pr.Origin[2] = probe.Position[2] + jz;
                    pr.TMin = 0.02f;
                    std::copy_n(dir, 3, pr.Direction);
                    pr.TMax = maxRayLen;
                }
            }
            std::vector<BakerHit> probeSunHits;
            m_RayTracer->DispatchRayBatch(ctx, probeSunRays, probeSunHits);

            const float weight = (4.0f * kPi) / static_cast<float>(spp);
            for (size_t localIdx = 0; localIdx < chunkProbes; ++localIdx)
            {
                Sh9ProbeRecord& probe = m_Probes[base + localIdx];
                std::fill_n(probe.ShR, 9, 0.0f);
                std::fill_n(probe.ShG, 9, 0.0f);
                std::fill_n(probe.ShB, 9, 0.0f);
                if (probe.Validity <= 0.01f)
                {
                    probe.SunVisibility = 0.0f;
                    continue;
                }

                uint32_t probeUnocc = 0u;
                for (uint32_t k = 0; k < kProbeSunSamples; ++k)
                {
                    if (probeSunHits[localIdx * kProbeSunSamples + k].TriangleIndex == UINT32_MAX)
                        ++probeUnocc;
                }
                probe.SunVisibility = static_cast<float>(probeUnocc) / static_cast<float>(kProbeSunSamples);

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
                        const bool hasPair = (sIdx != UINT32_MAX && sIdx + 1u < secondaryHits.size());
                        const float sunVis = (hasPair && secondaryHits[sIdx].TriangleIndex == UINT32_MAX) ? 1.0f : 0.0f;

                        float bounce[3] = {};
                        if (hasPair)
                        {
                            const BakerHit& bh = secondaryHits[sIdx + 1u];
                            if (bh.TriangleIndex == UINT32_MAX)
                            {
                                const float bDirY = secondaryRays[sIdx + 1u].Direction[1];
                                const float sky = (0.4f + 0.6f * std::max(0.0f, bDirY)) * cfg.SkyIntensity;
                                bounce[0] = 0.45f * sky * 0.55f;
                                bounce[1] = 0.55f * sky * 0.55f;
                                bounce[2] = 0.72f * sky * 0.55f;
                            }
                            else if (bh.TriangleIndex < scene.Triangles.size())
                            {
                                const Bvh4Triangle& hit2 = scene.Triangles[bh.TriangleIndex];
                                bounce[0] = std::min(hit2.Emissive[0], 4.0f) + hit2.Albedo[0] * 0.05f;
                                bounce[1] = std::min(hit2.Emissive[1], 4.0f) + hit2.Albedo[1] * 0.05f;
                                bounce[2] = std::min(hit2.Emissive[2], 4.0f) + hit2.Albedo[2] * 0.05f;
                            }
                        }

                        rad[0] = std::min(tri.Emissive[0], 6.0f) + tri.Albedo[0] * (cfg.SunColor[0] * cfg.SunIntensity * nDotL * sunVis * 0.28f + bounce[0]);
                        rad[1] = std::min(tri.Emissive[1], 6.0f) + tri.Albedo[1] * (cfg.SunColor[1] * cfg.SunIntensity * nDotL * sunVis * 0.28f + bounce[1]);
                        rad[2] = std::min(tri.Emissive[2], 6.0f) + tri.Albedo[2] * (cfg.SunColor[2] * cfg.SunIntensity * nDotL * sunVis * 0.28f + bounce[2]);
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
                "probes %zu/%zu (%u spp, %zu vols)",
                base + chunkProbes,
                m_Probes.size(),
                spp,
                m_Volumes.size());
            progress.Update(
                static_cast<double>(base + chunkProbes),
                detail,
                base + chunkProbes >= m_Probes.size());
        }

        char summary[128];
        std::snprintf(summary, sizeof(summary), "%zu SH9 probes across %zu volume(s) (%u spp)", m_Probes.size(), m_Volumes.size(), spp);
        progress.Finish(summary);
        return true;
    }

    void PathTracedProbeBaker::BakeChebyshevAndReflectionProbes_P3()
    {
        // Reserved for Phase P3 Chebyshev visibility & local reflection probe cube export.
    }

    bool PathTracedProbeBaker::ExportProbeArchive(const std::wstring& outPath, std::string* outError) const
    {
        if (m_Probes.empty() || m_Volumes.empty())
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

        const uint32_t volCount = static_cast<uint32_t>(m_Volumes.size());
        ofs.write(reinterpret_cast<const char*>(&m_Header), sizeof(m_Header));
        ofs.write(reinterpret_cast<const char*>(&volCount), sizeof(volCount));
        ofs.write(reinterpret_cast<const char*>(m_Volumes.data()), m_Volumes.size() * sizeof(ProbeVolumeDesc));
        ofs.write(reinterpret_cast<const char*>(m_Probes.data()), m_Probes.size() * sizeof(Sh9ProbeRecord));
        return ofs.good();
    }
}

