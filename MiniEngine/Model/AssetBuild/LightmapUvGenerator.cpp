#include "LightmapUvGenerator.h"
#include "json.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <tuple>
#include <unordered_map>

namespace
{
    uint64_t ExpandBits3D(uint32_t v)
    {
        uint64_t x = v & 0x3FFull;
        x = (x | (x << 16)) & 0x30000FFull;
        x = (x | (x << 8)) & 0x300F00Full;
        x = (x | (x << 4)) & 0x30C30C3ull;
        x = (x | (x << 2)) & 0x9249249ull;
        return x;
    }

    uint64_t ComputeMorton3D(float nx, float ny, float nz)
    {
        const uint32_t ix = static_cast<uint32_t>(std::clamp(nx, 0.0f, 1.0f) * 1023.0f);
        const uint32_t iy = static_cast<uint32_t>(std::clamp(ny, 0.0f, 1.0f) * 1023.0f);
        const uint32_t iz = static_cast<uint32_t>(std::clamp(nz, 0.0f, 1.0f) * 1023.0f);
        return ExpandBits3D(ix) | (ExpandBits3D(iy) << 1) | (ExpandBits3D(iz) << 2);
    }

    uint32_t AlignUp4(uint32_t v)
    {
        return (v + 3u) & ~3u;
    }

    void ProjectTriangleToAxis(
        const float p[3],
        uint8_t axis,
        float& outU,
        float& outV)
    {
        if (axis == 0u)
        {
            outU = p[1];
            outV = p[2];
        }
        else if (axis == 1u)
        {
            outU = p[0];
            outV = p[2];
        }
        else
        {
            outU = p[0];
            outV = p[1];
        }
    }
}

void LightmapUvGenerator::PackMortonAlignedCharts(
    std::vector<LightmapChart>& charts,
    uint32_t atlasSize,
    bool blockAlign4x4) const
{
    if (charts.empty() || atlasSize == 0u)
        return;

    float minB[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
    float maxB[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
    for (const LightmapChart& c : charts)
    {
        for (int a = 0; a < 3; ++a)
        {
            minB[a] = std::min(minB[a], c.CentroidWS[a]);
            maxB[a] = std::max(maxB[a], c.CentroidWS[a]);
        }
    }

    float invExt[3] = {};
    for (int a = 0; a < 3; ++a)
    {
        const float ext = maxB[a] - minB[a];
        invExt[a] = (ext > 1e-5f) ? (1.0f / ext) : 0.0f;
    }

    for (LightmapChart& c : charts)
    {
        c.MortonCode = ComputeMorton3D(
            (c.CentroidWS[0] - minB[0]) * invExt[0],
            (c.CentroidWS[1] - minB[1]) * invExt[1],
            (c.CentroidWS[2] - minB[2]) * invExt[2]);
    }

    std::sort(charts.begin(), charts.end(), [](const LightmapChart& a, const LightmapChart& b)
    {
        return std::tie(a.MortonCode, a.ChartId) < std::tie(b.MortonCode, b.ChartId);
    });

    const uint32_t gutter = std::max<uint32_t>(m_TileBorderPx, blockAlign4x4 ? 4u : 1u);
    const uint32_t usableAtlas = (atlasSize > gutter * 2u) ? (atlasSize - gutter * 2u) : atlasSize;

    // Shelf-pack in spatial Morton order, scaling texels-per-meter iteratively if needed.
    float scaleFactor = 1.0f;
    for (int attempt = 0; attempt < 10; ++attempt)
    {
        uint32_t cursorX = gutter;
        uint32_t cursorY = gutter;
        uint32_t shelfHeight = 0u;
        bool fits = true;

        for (LightmapChart& c : charts)
        {
            const float spanU = std::max(1e-4f, c.LocalMax[0] - c.LocalMin[0]);
            const float spanV = std::max(1e-4f, c.LocalMax[1] - c.LocalMin[1]);
            uint32_t texW = std::max(4u, static_cast<uint32_t>(std::ceil(spanU * m_TexelsPerMeter * scaleFactor)));
            uint32_t texH = std::max(4u, static_cast<uint32_t>(std::ceil(spanV * m_TexelsPerMeter * scaleFactor)));
            if (blockAlign4x4)
            {
                texW = AlignUp4(texW);
                texH = AlignUp4(texH);
            }
            texW = std::min(texW, usableAtlas);
            texH = std::min(texH, usableAtlas);

            if (cursorX + texW + gutter > atlasSize)
            {
                cursorX = gutter;
                cursorY += shelfHeight + gutter;
                if (blockAlign4x4)
                    cursorY = AlignUp4(cursorY);
                shelfHeight = 0u;
            }
            if (cursorY + texH + gutter > atlasSize)
            {
                fits = false;
                break;
            }

            c.AtlasX = cursorX;
            c.AtlasY = cursorY;
            c.AtlasW = texW;
            c.AtlasH = texH;
            cursorX += texW + gutter;
            if (blockAlign4x4)
                cursorX = AlignUp4(cursorX);
            shelfHeight = std::max(shelfHeight, texH);
        }

        if (fits || attempt == 9)
            break;

        scaleFactor *= 0.65f;
    }
}

bool LightmapUvGenerator::GenerateNonOverlappingLmUv(
    const LightmapUvMeshInput& meshData,
    LightmapUvResult& outResult) const
{
    outResult = {};
    const size_t vertexCount = meshData.PositionsXYZ.size() / 3u;
    const size_t triCount = meshData.Indices.size() / 3u;
    if (vertexCount == 0u || triCount == 0u)
        return false;

    const uint32_t atlasSize = (meshData.AtlasResolution > 0u) ? meshData.AtlasResolution : m_AtlasResolution;
    outResult.AtlasResolution = atlasSize;
    outResult.TileBorderPx = m_TileBorderPx;
    outResult.LmUv01.assign(meshData.Indices.size() * 2u, 0.0f);
    outResult.LmUvSeamVertexFlags.assign(vertexCount, 0u);

    // Group triangles into coarse spatial + dominant-axis planar charts so distinct clusters stay compact.
    float sceneMin[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
    float sceneMax[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
    for (size_t v = 0; v < vertexCount; ++v)
    {
        for (int a = 0; a < 3; ++a)
        {
            const float coord = meshData.PositionsXYZ[v * 3u + a];
            sceneMin[a] = std::min(sceneMin[a], coord);
            sceneMax[a] = std::max(sceneMax[a], coord);
        }
    }

    const float cellInv[3] = {
        (sceneMax[0] - sceneMin[0] > 1e-4f) ? (8.0f / (sceneMax[0] - sceneMin[0])) : 0.0f,
        (sceneMax[1] - sceneMin[1] > 1e-4f) ? (8.0f / (sceneMax[1] - sceneMin[1])) : 0.0f,
        (sceneMax[2] - sceneMin[2] > 1e-4f) ? (8.0f / (sceneMax[2] - sceneMin[2])) : 0.0f,
    };
    std::copy_n(sceneMin, 3, outResult.SceneMin);
    std::copy_n(sceneMax, 3, outResult.SceneMax);

    std::unordered_map<uint64_t, uint32_t> bucketToChart;
    for (size_t t = 0; t < triCount; ++t)
    {
        const uint32_t i0 = meshData.Indices[t * 3u + 0u];
        const uint32_t i1 = meshData.Indices[t * 3u + 1u];
        const uint32_t i2 = meshData.Indices[t * 3u + 2u];
        if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount)
            continue;

        const float* p0 = &meshData.PositionsXYZ[i0 * 3u];
        const float* p1 = &meshData.PositionsXYZ[i1 * 3u];
        const float* p2 = &meshData.PositionsXYZ[i2 * 3u];

        const float e1[3] = { p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2] };
        const float e2[3] = { p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2] };
        const float nx = e1[1] * e2[2] - e1[2] * e2[1];
        const float ny = e1[2] * e2[0] - e1[0] * e2[2];
        const float nz = e1[0] * e2[1] - e1[1] * e2[0];

        const float ax = std::fabs(nx);
        const float ay = std::fabs(ny);
        const float az = std::fabs(nz);
        uint8_t axis = 2u;
        uint8_t sign = (nz >= 0.0f) ? 1u : 0u;
        if (ax >= ay && ax >= az)
        {
            axis = 0u;
            sign = (nx >= 0.0f) ? 1u : 0u;
        }
        else if (ay >= ax && ay >= az)
        {
            axis = 1u;
            sign = (ny >= 0.0f) ? 1u : 0u;
        }

        const float cx = (p0[0] + p1[0] + p2[0]) / 3.0f;
        const float cy = (p0[1] + p1[1] + p2[1]) / 3.0f;
        const float cz = (p0[2] + p1[2] + p2[2]) / 3.0f;
        const uint64_t bx = std::min<uint64_t>(7ull, static_cast<uint64_t>(std::max(0.0f, (cx - sceneMin[0]) * cellInv[0])));
        const uint64_t by = std::min<uint64_t>(7ull, static_cast<uint64_t>(std::max(0.0f, (cy - sceneMin[1]) * cellInv[1])));
        const uint64_t bz = std::min<uint64_t>(7ull, static_cast<uint64_t>(std::max(0.0f, (cz - sceneMin[2]) * cellInv[2])));

        const uint32_t bucketFlatIdx = static_cast<uint32_t>(
            ((static_cast<uint64_t>(axis) * 2ull + sign) * 512ull) + (bx * 64ull) + (by * 8ull) + bz);
        const uint64_t key = (static_cast<uint64_t>(axis) << 12) | (static_cast<uint64_t>(sign) << 11) |
                             (bx << 6) | (by << 3) | bz;

        auto [it, inserted] = bucketToChart.emplace(key, static_cast<uint32_t>(outResult.Charts.size()));
        if (inserted)
        {
            LightmapChart chart = {};
            chart.ChartId = it->second;
            chart.BucketFlatIndex = bucketFlatIdx;
            chart.AxisProjection = axis;
            chart.LocalMin[0] = FLT_MAX;
            chart.LocalMin[1] = FLT_MAX;
            chart.LocalMax[0] = -FLT_MAX;
            chart.LocalMax[1] = -FLT_MAX;
            outResult.Charts.push_back(chart);
        }
        outResult.Charts[it->second].TriangleIndices.push_back(static_cast<uint32_t>(t));
    }

    // Track first chart per vertex to flag LM chart seams cleanly.
    std::vector<int32_t> vertexChartOwner(vertexCount, -1);

    for (LightmapChart& chart : outResult.Charts)
    {
        double sumC[3] = {};
        double countC = 0.0;
        for (uint32_t triIdx : chart.TriangleIndices)
        {
            for (uint32_t c = 0; c < 3u; ++c)
            {
                const uint32_t vi = meshData.Indices[static_cast<size_t>(triIdx) * 3u + c];
                const float* p = &meshData.PositionsXYZ[static_cast<size_t>(vi) * 3u];
                sumC[0] += p[0];
                sumC[1] += p[1];
                sumC[2] += p[2];
                countC += 1.0;

                float u = 0.0f;
                float v = 0.0f;
                ProjectTriangleToAxis(p, chart.AxisProjection, u, v);
                chart.LocalMin[0] = std::min(chart.LocalMin[0], u);
                chart.LocalMin[1] = std::min(chart.LocalMin[1], v);
                chart.LocalMax[0] = std::max(chart.LocalMax[0], u);
                chart.LocalMax[1] = std::max(chart.LocalMax[1], v);

                if (vertexChartOwner[vi] == -1)
                    vertexChartOwner[vi] = static_cast<int32_t>(chart.ChartId);
                else if (vertexChartOwner[vi] != static_cast<int32_t>(chart.ChartId))
                    outResult.LmUvSeamVertexFlags[vi] = 1u;
            }
        }
        if (countC > 0.0)
        {
            chart.CentroidWS[0] = static_cast<float>(sumC[0] / countC);
            chart.CentroidWS[1] = static_cast<float>(sumC[1] / countC);
            chart.CentroidWS[2] = static_cast<float>(sumC[2] / countC);
        }
    }

    PackMortonAlignedCharts(outResult.Charts, atlasSize, true);
    outResult.ChartCount = static_cast<uint32_t>(outResult.Charts.size());
    outResult.ChartLut.assign(kVlmChartLutBucketCount, {});

    uint64_t coveredTexels = 0u;
    const float invAtlas = 1.0f / static_cast<float>(atlasSize);
    for (const LightmapChart& chart : outResult.Charts)
    {
        coveredTexels += static_cast<uint64_t>(chart.AtlasW) * chart.AtlasH;
        const float spanU = std::max(1e-5f, chart.LocalMax[0] - chart.LocalMin[0]);
        const float spanV = std::max(1e-5f, chart.LocalMax[1] - chart.LocalMin[1]);
        const float u0 = (static_cast<float>(chart.AtlasX) + 0.5f) * invAtlas;
        const float v0 = (static_cast<float>(chart.AtlasY) + 0.5f) * invAtlas;
        const float uSpan = std::max(0.0f, static_cast<float>(chart.AtlasW) - 1.0f) * invAtlas;
        const float vSpan = std::max(0.0f, static_cast<float>(chart.AtlasH) - 1.0f) * invAtlas;

        if (chart.BucketFlatIndex < kVlmChartLutBucketCount)
        {
            VlmChartLutEntry& lutEntry = outResult.ChartLut[chart.BucketFlatIndex];
            lutEntry.LocalMin[0] = chart.LocalMin[0];
            lutEntry.LocalMin[1] = chart.LocalMin[1];
            lutEntry.LocalMax[0] = chart.LocalMax[0];
            lutEntry.LocalMax[1] = chart.LocalMax[1];
            lutEntry.AtlasOffset[0] = u0;
            lutEntry.AtlasOffset[1] = v0;
            lutEntry.AtlasScale[0] = uSpan;
            lutEntry.AtlasScale[1] = vSpan;
        }

        for (uint32_t triIdx : chart.TriangleIndices)
        {
            for (uint32_t c = 0; c < 3u; ++c)
            {
                const size_t cornerOffset = static_cast<size_t>(triIdx) * 3u + c;
                const uint32_t vi = meshData.Indices[cornerOffset];
                const float* p = &meshData.PositionsXYZ[static_cast<size_t>(vi) * 3u];
                float pu = 0.0f;
                float pv = 0.0f;
                ProjectTriangleToAxis(p, chart.AxisProjection, pu, pv);
                const float nu = (pu - chart.LocalMin[0]) / spanU;
                const float nv = (pv - chart.LocalMin[1]) / spanV;
                outResult.LmUv01[cornerOffset * 2u + 0u] = std::clamp(u0 + nu * uSpan, 0.0f, 1.0f);
                outResult.LmUv01[cornerOffset * 2u + 1u] = std::clamp(v0 + nv * vSpan, 0.0f, 1.0f);
            }
        }
    }

    outResult.CoverageRatio = static_cast<float>(
        static_cast<double>(coveredTexels) / (static_cast<double>(atlasSize) * atlasSize));
    return !outResult.Charts.empty();
}

namespace
{
    uint64_t HashQuantizedPos(const float p[3])
    {
        const int64_t qx = static_cast<int64_t>(std::llround(static_cast<double>(p[0]) * 1000.0));
        const int64_t qy = static_cast<int64_t>(std::llround(static_cast<double>(p[1]) * 1000.0));
        const int64_t qz = static_cast<int64_t>(std::llround(static_cast<double>(p[2]) * 1000.0));
        uint64_t h = 14695981039346656037ull;
        auto mix = [&](uint64_t v)
        {
            h ^= v;
            h *= 1099511628211ull;
        };
        mix(static_cast<uint64_t>(qx));
        mix(static_cast<uint64_t>(qy));
        mix(static_cast<uint64_t>(qz));
        return h;
    }

    struct MeshChartWork
    {
        uint32_t PrimIdx = 0u;
        uint8_t Axis = 0u;
        float LocalMin[2] = {};
        float LocalMax[2] = {};
        float Area = 0.0f;
        uint32_t AtlasX = 0u;
        uint32_t AtlasY = 0u;
        uint32_t AtlasW = 0u;
        uint32_t AtlasH = 0u;
        std::vector<uint32_t> TriIndices;
    };
}

bool LightmapUvGenerator::GenerateMeshPrimitivesLmUv(
    const std::vector<MeshPrimitiveLmInput>& primitives,
    std::vector<MeshPrimitiveLmOutput>& outOutputs,
    uint32_t virtualChartGrid) const
{
    outOutputs.clear();
    outOutputs.resize(primitives.size());
    if (primitives.empty())
        return false;

    const uint32_t grid = std::max(64u, virtualChartGrid);
    std::vector<MeshChartWork> allCharts;

    for (uint32_t p = 0u; p < static_cast<uint32_t>(primitives.size()); ++p)
    {
        const MeshPrimitiveLmInput& inPrim = primitives[p];
        MeshPrimitiveLmOutput& outPrim = outOutputs[p];
        const size_t vertCount = inPrim.PositionsXYZ.size() / 3u;
        const size_t triCount = inPrim.Indices.size() / 3u;
        outPrim.CornerLmUv01.assign(inPrim.Indices.size() * 2u, 0.5f);
        if (vertCount == 0u || triCount == 0u)
            continue;

        struct TriInfo
        {
            uint8_t Axis = 2u;
            uint8_t DirIdx = 4u;
            float Area = 0.0f;
            float CentroidAxis = 0.0f;
            uint64_t HashV[3] = {};
            bool Valid = false;
        };
        std::vector<TriInfo> tris(triCount);
        std::unordered_map<uint64_t, std::vector<uint32_t>> posHashToTris;
        posHashToTris.reserve(vertCount);

        for (size_t t = 0; t < triCount; ++t)
        {
            const uint32_t i0 = inPrim.Indices[t * 3u + 0u];
            const uint32_t i1 = inPrim.Indices[t * 3u + 1u];
            const uint32_t i2 = inPrim.Indices[t * 3u + 2u];
            if (i0 >= vertCount || i1 >= vertCount || i2 >= vertCount)
                continue;

            const float* v0 = &inPrim.PositionsXYZ[i0 * 3u];
            const float* v1 = &inPrim.PositionsXYZ[i1 * 3u];
            const float* v2 = &inPrim.PositionsXYZ[i2 * 3u];

            const float e1[3] = { v1[0] - v0[0], v1[1] - v0[1], v1[2] - v0[2] };
            const float e2[3] = { v2[0] - v0[0], v2[1] - v0[1], v2[2] - v0[2] };
            const float nx = e1[1] * e2[2] - e1[2] * e2[1];
            const float ny = e1[2] * e2[0] - e1[0] * e2[2];
            const float nz = e1[0] * e2[1] - e1[1] * e2[0];
            const float normLen = std::sqrt(nx * nx + ny * ny + nz * nz);
            if (!std::isfinite(normLen) || normLen <= 1e-10f)
                continue;

            const float ax = std::fabs(nx);
            const float ay = std::fabs(ny);
            const float az = std::fabs(nz);
            uint8_t axis = 2u;
            uint8_t sign = (nz >= 0.0f) ? 1u : 0u;
            if (ax >= ay && ax >= az)
            {
                axis = 0u;
                sign = (nx >= 0.0f) ? 1u : 0u;
            }
            else if (ay >= ax && ay >= az)
            {
                axis = 1u;
                sign = (ny >= 0.0f) ? 1u : 0u;
            }

            TriInfo& ti = tris[t];
            ti.Valid = true;
            ti.Axis = axis;
            ti.DirIdx = static_cast<uint8_t>(axis * 2u + sign);
            ti.Area = 0.5f * normLen;
            ti.CentroidAxis = (v0[axis] + v1[axis] + v2[axis]) / 3.0f;
            ti.HashV[0] = HashQuantizedPos(v0);
            ti.HashV[1] = HashQuantizedPos(v1);
            ti.HashV[2] = HashQuantizedPos(v2);

            posHashToTris[ti.HashV[0]].push_back(static_cast<uint32_t>(t));
            posHashToTris[ti.HashV[1]].push_back(static_cast<uint32_t>(t));
            posHashToTris[ti.HashV[2]].push_back(static_cast<uint32_t>(t));

            outPrim.TotalLocalSurfaceArea += ti.Area;
        }

        std::vector<uint8_t> visited(triCount, 0u);
        std::vector<uint32_t> bfsQueue;
        std::vector<uint32_t> component;

        for (size_t startTri = 0; startTri < triCount; ++startTri)
        {
            if (visited[startTri] != 0u || !tris[startTri].Valid)
                continue;

            const uint8_t targetDir = tris[startTri].DirIdx;
            const uint8_t axis = tris[startTri].Axis;

            bfsQueue.clear();
            component.clear();
            bfsQueue.push_back(static_cast<uint32_t>(startTri));
            visited[startTri] = 1u;

            for (size_t q = 0; q < bfsQueue.size(); ++q)
            {
                const uint32_t cur = bfsQueue[q];
                component.push_back(cur);
                for (int c = 0; c < 3; ++c)
                {
                    auto it = posHashToTris.find(tris[cur].HashV[c]);
                    if (it == posHashToTris.end())
                        continue;
                    for (uint32_t nbr : it->second)
                    {
                        if (visited[nbr] == 0u && tris[nbr].Valid && tris[nbr].DirIdx == targetDir)
                        {
                            visited[nbr] = 1u;
                            bfsQueue.push_back(nbr);
                        }
                    }
                }
            }

            // Compute projected 2D extent and depth thickness along the normal axis.
            float minU = FLT_MAX, maxU = -FLT_MAX;
            float minV = FLT_MAX, maxV = -FLT_MAX;
            float minD = FLT_MAX, maxD = -FLT_MAX;
            for (uint32_t tIdx : component)
            {
                for (uint32_t c = 0; c < 3u; ++c)
                {
                    const uint32_t vi = inPrim.Indices[static_cast<size_t>(tIdx) * 3u + c];
                    const float* v = &inPrim.PositionsXYZ[static_cast<size_t>(vi) * 3u];
                    float pu = 0.0f, pv = 0.0f;
                    ProjectTriangleToAxis(v, axis, pu, pv);
                    minU = std::min(minU, pu); maxU = std::max(maxU, pu);
                    minV = std::min(minV, pv); maxV = std::max(maxV, pv);
                    minD = std::min(minD, v[axis]); maxD = std::max(maxD, v[axis]);
                }
            }

            const float spanUV = std::max({ maxU - minU, maxV - minV, 0.05f });
            const float depthSpan = maxD - minD;
            const uint32_t numSlices = (component.size() > 8u && depthSpan > 0.35f * spanUV)
                ? std::min<uint32_t>(4u, static_cast<uint32_t>(std::ceil(depthSpan / (0.35f * spanUV))))
                : 1u;

            std::vector<std::vector<uint32_t>> sliced(numSlices);
            if (numSlices == 1u)
            {
                sliced[0] = std::move(component);
            }
            else
            {
                const float invD = (depthSpan > 1e-5f) ? (static_cast<float>(numSlices) / depthSpan) : 0.0f;
                for (uint32_t tIdx : component)
                {
                    uint32_t s = static_cast<uint32_t>(std::max(0.0f, (tris[tIdx].CentroidAxis - minD) * invD));
                    s = std::min(s, numSlices - 1u);
                    sliced[s].push_back(tIdx);
                }
            }

            for (auto& triVec : sliced)
            {
                if (triVec.empty())
                    continue;
                MeshChartWork chart;
                chart.PrimIdx = p;
                chart.Axis = axis;
                chart.LocalMin[0] = chart.LocalMin[1] = FLT_MAX;
                chart.LocalMax[0] = chart.LocalMax[1] = -FLT_MAX;
                for (uint32_t tIdx : triVec)
                {
                    chart.Area += tris[tIdx].Area;
                    for (uint32_t c = 0; c < 3u; ++c)
                    {
                        const uint32_t vi = inPrim.Indices[static_cast<size_t>(tIdx) * 3u + c];
                        const float* v = &inPrim.PositionsXYZ[static_cast<size_t>(vi) * 3u];
                        float pu = 0.0f, pv = 0.0f;
                        ProjectTriangleToAxis(v, axis, pu, pv);
                        chart.LocalMin[0] = std::min(chart.LocalMin[0], pu);
                        chart.LocalMin[1] = std::min(chart.LocalMin[1], pv);
                        chart.LocalMax[0] = std::max(chart.LocalMax[0], pu);
                        chart.LocalMax[1] = std::max(chart.LocalMax[1], pv);
                    }
                }
                chart.TriIndices = std::move(triVec);
                allCharts.push_back(std::move(chart));
                outPrim.ChartCount++;
            }
        }
    }

    if (allCharts.empty())
        return false;

    // Sort charts deterministically by decreasing area so identical meshes pack identically across tools.
    std::stable_sort(allCharts.begin(), allCharts.end(), [](const MeshChartWork& a, const MeshChartWork& b)
    {
        if (std::fabs(a.Area - b.Area) > 1e-5f)
            return a.Area > b.Area;
        if (a.PrimIdx != b.PrimIdx)
            return a.PrimIdx < b.PrimIdx;
        if (a.Axis != b.Axis)
            return a.Axis < b.Axis;
        return a.TriIndices.size() > b.TriIndices.size();
    });

    double totalSpanSq = 0.0;
    for (const MeshChartWork& c : allCharts)
    {
        const double su = std::max(1e-4, static_cast<double>(c.LocalMax[0] - c.LocalMin[0]));
        const double sv = std::max(1e-4, static_cast<double>(c.LocalMax[1] - c.LocalMin[1]));
        totalSpanSq += su * sv;
    }

    const uint32_t gutter = 2u;
    const uint32_t usableGrid = (grid > gutter * 2u) ? (grid - gutter * 2u) : grid;
    const double targetOccupancy = 0.62 * static_cast<double>(usableGrid) * static_cast<double>(usableGrid);
    double texelsPerUnit = (totalSpanSq > 1e-8) ? std::sqrt(targetOccupancy / totalSpanSq) : 16.0;

    for (int attempt = 0; attempt < 24; ++attempt)
    {
        uint32_t cursorX = gutter;
        uint32_t cursorY = gutter;
        uint32_t shelfH = 0u;
        bool fits = true;

        for (MeshChartWork& c : allCharts)
        {
            const double su = std::max(1e-4, static_cast<double>(c.LocalMax[0] - c.LocalMin[0]));
            const double sv = std::max(1e-4, static_cast<double>(c.LocalMax[1] - c.LocalMin[1]));
            uint32_t w = std::max(3u, static_cast<uint32_t>(std::ceil(su * texelsPerUnit)));
            uint32_t h = std::max(3u, static_cast<uint32_t>(std::ceil(sv * texelsPerUnit)));
            w = std::min(w, usableGrid);
            h = std::min(h, usableGrid);

            if (cursorX + w + gutter > grid)
            {
                cursorX = gutter;
                cursorY += shelfH + gutter;
                shelfH = 0u;
            }
            if (cursorY + h + gutter > grid)
            {
                fits = false;
                break;
            }

            c.AtlasX = cursorX;
            c.AtlasY = cursorY;
            c.AtlasW = w;
            c.AtlasH = h;
            cursorX += w + gutter;
            shelfH = std::max(shelfH, h);
        }

        if (fits)
            break;
        texelsPerUnit *= 0.80;
    }

    const float invGrid = 1.0f / static_cast<float>(grid);
    for (const MeshChartWork& c : allCharts)
    {
        const MeshPrimitiveLmInput& inPrim = primitives[c.PrimIdx];
        MeshPrimitiveLmOutput& outPrim = outOutputs[c.PrimIdx];
        const float spanU = std::max(1e-5f, c.LocalMax[0] - c.LocalMin[0]);
        const float spanV = std::max(1e-5f, c.LocalMax[1] - c.LocalMin[1]);
        const float u0 = (static_cast<float>(c.AtlasX) + 0.75f) * invGrid;
        const float v0 = (static_cast<float>(c.AtlasY) + 0.75f) * invGrid;
        const float uSpan = std::max(0.0f, static_cast<float>(c.AtlasW) - 1.5f) * invGrid;
        const float vSpan = std::max(0.0f, static_cast<float>(c.AtlasH) - 1.5f) * invGrid;

        for (uint32_t tIdx : c.TriIndices)
        {
            for (uint32_t corner = 0; corner < 3u; ++corner)
            {
                const size_t cornerOff = static_cast<size_t>(tIdx) * 3u + corner;
                const uint32_t vi = inPrim.Indices[cornerOff];
                const float* v = &inPrim.PositionsXYZ[static_cast<size_t>(vi) * 3u];
                float pu = 0.0f, pv = 0.0f;
                ProjectTriangleToAxis(v, c.Axis, pu, pv);
                const float nu = std::clamp((pu - c.LocalMin[0]) / spanU, 0.0f, 1.0f);
                const float nv = std::clamp((pv - c.LocalMin[1]) / spanV, 0.0f, 1.0f);
                outPrim.CornerLmUv01[cornerOff * 2u + 0u] = std::clamp(u0 + nu * uSpan, 0.0f, 1.0f);
                outPrim.CornerLmUv01[cornerOff * 2u + 1u] = std::clamp(v0 + nv * vSpan, 0.0f, 1.0f);
            }
        }
    }

    return true;
}

bool LightmapUvGenerator::PackInstanceRectsToAtlas(
    const std::vector<float>& nodeWorldAreas,
    uint32_t atlasRes,
    uint32_t gutterPx,
    std::vector<VlmInstanceTransform>& outTransforms,
    float minAreaSqMeters)
{
    outTransforms.assign(nodeWorldAreas.size(), {});
    if (nodeWorldAreas.empty() || atlasRes < 64u)
        return false;

    std::vector<uint32_t> activeNodes;
    std::vector<uint32_t> filteredNodes;
    activeNodes.reserve(nodeWorldAreas.size());
    filteredNodes.reserve(nodeWorldAreas.size());
    double sumSqrtArea = 0.0;
    double sumArea = 0.0;
    for (uint32_t i = 0u; i < static_cast<uint32_t>(nodeWorldAreas.size()); ++i)
    {
        if (nodeWorldAreas[i] > 1e-6f)
        {
            activeNodes.push_back(i);
            if (minAreaSqMeters <= 0.0f || nodeWorldAreas[i] >= minAreaSqMeters)
                filteredNodes.push_back(i);
        }
    }
    if (activeNodes.empty())
        return false;

    const bool appliedStrip = (minAreaSqMeters > 0.0f && filteredNodes.size() >= 16u);
    const size_t totalActiveCount = activeNodes.size();
    if (appliedStrip)
        activeNodes.swap(filteredNodes);

    for (uint32_t i : activeNodes)
    {
        sumSqrtArea += std::sqrt(static_cast<double>(nodeWorldAreas[i]));
        sumArea += static_cast<double>(nodeWorldAreas[i]);
    }
    if (minAreaSqMeters > 0.0f)
    {
        std::printf(
            "[LightmapUvGenerator] VLM area strip (minArea=%.3f m^2): packed=%zu / %zu active nodes (stripped=%zu -> SH9 probe fallback)\n",
            minAreaSqMeters,
            activeNodes.size(),
            totalActiveCount,
            totalActiveCount - activeNodes.size());
    }

    std::stable_sort(activeNodes.begin(), activeNodes.end(), [&](uint32_t a, uint32_t b)
    {
        if (std::fabs(nodeWorldAreas[a] - nodeWorldAreas[b]) > 1e-5f)
            return nodeWorldAreas[a] > nodeWorldAreas[b];
        return a < b;
    });

    const uint32_t gutter = std::max(4u, AlignUp4(gutterPx));
    const uint32_t usable = (atlasRes > gutter * 2u) ? (atlasRes - gutter * 2u) : atlasRes;
    (void)sumSqrtArea;

    struct PlacedRect { uint32_t NodeIdx; uint32_t X; uint32_t Y; uint32_t Size; };

    auto tryPack = [&](double tpm, std::vector<PlacedRect>& outPlaced) -> bool
    {
        outPlaced.resize(activeNodes.size());
        uint32_t cursorX = gutter;
        uint32_t cursorY = gutter;
        uint32_t shelfH = 0u;

        for (size_t i = 0; i < activeNodes.size(); ++i)
        {
            const uint32_t nodeIdx = activeNodes[i];
            const double sideMeters = std::sqrt(static_cast<double>(nodeWorldAreas[nodeIdx]));
            const uint32_t rawPx = (tpm > 0.0) ? static_cast<uint32_t>(std::ceil(sideMeters * tpm)) : 4u;
            uint32_t px = AlignUp4(std::max(4u, rawPx));
            px = std::min(px, usable);

            if (cursorX + px + gutter > atlasRes)
            {
                cursorX = gutter;
                cursorY = AlignUp4(cursorY + shelfH + gutter);
                shelfH = 0u;
            }
            if (cursorY + px + gutter > atlasRes)
                return false;

            outPlaced[i] = { nodeIdx, cursorX, cursorY, px };
            cursorX = AlignUp4(cursorX + px + gutter);
            shelfH = std::max(shelfH, px);
        }
        return true;
    };

    std::vector<PlacedRect> bestPlaced;
    std::vector<PlacedRect> curPlaced;
    const double maxUsableD = static_cast<double>(usable);
    double high = std::max(8.0, std::sqrt((maxUsableD * maxUsableD) / std::max(sumArea, 1e-6)) * 1.35);
    double low = 0.0;

    if (tryPack(high, bestPlaced))
    {
        low = high;
        for (int i = 0; i < 4 && high < maxUsableD; ++i)
        {
            const double nextHigh = std::min(maxUsableD, high * 2.0);
            if (tryPack(nextHigh, curPlaced))
            {
                bestPlaced.swap(curPlaced);
                low = nextHigh;
                high = nextHigh;
            }
            else
            {
                high = nextHigh;
                break;
            }
        }
    }
    else
    {
        double probe = high * 0.5;
        bool found = false;
        for (int i = 0; i < 32; ++i)
        {
            if (tryPack(probe, curPlaced))
            {
                bestPlaced.swap(curPlaced);
                low = probe;
                found = true;
                break;
            }
            high = probe;
            probe *= 0.5;
        }
        if (!found)
        {
            if (!tryPack(0.0, bestPlaced))
                return false;
            low = 0.0;
        }
    }

    if (high > low)
    {
        for (int iter = 0; iter < 16; ++iter)
        {
            const double mid = 0.5 * (low + high);
            if (tryPack(mid, curPlaced))
            {
                bestPlaced.swap(curPlaced);
                low = mid;
            }
            else
            {
                high = mid;
            }
        }
    }

    const float invAtlas = 1.0f / static_cast<float>(atlasRes);
    for (const PlacedRect& r : bestPlaced)
    {
        VlmInstanceTransform& xf = outTransforms[r.NodeIdx];
        const float inset = 0.5f;
        const float span = std::max(1.0f, static_cast<float>(r.Size) - 2.0f * inset);
        xf.ScaleU = span * invAtlas;
        xf.ScaleV = span * invAtlas;
        xf.OffsetU = (static_cast<float>(r.X) + inset) * invAtlas;
        xf.OffsetV = (static_cast<float>(r.Y) + inset) * invAtlas;
    }
    return true;
}

bool LightmapUvGenerator::WriteLmMetaAndManifest(
    const std::wstring& metaPath,
    const LightmapUvResult& result) const
{
    std::filesystem::path fsPath(metaPath);
    if (fsPath.has_parent_path())
    {
        std::error_code ec;
        std::filesystem::create_directories(fsPath.parent_path(), ec);
    }

    nlohmann::json root;
    root["atlasResolution"] = result.AtlasResolution;
    root["tileBorderPx"] = result.TileBorderPx;
    root["chartCount"] = result.ChartCount;
    root["coverageRatio"] = result.CoverageRatio;

    std::ofstream ofs(fsPath, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open())
        return false;
    ofs << root.dump(2) << '\n';
    return ofs.good();
}
