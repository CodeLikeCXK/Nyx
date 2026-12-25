#pragma once

#include "LightmapUvGenerator.h"
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace glTF
{
    class GltfAsset;
}

namespace Renderer
{
    struct Bvh4Triangle
    {
        float V0[3] = {};
        float V1[3] = {};
        float V2[3] = {};
        float Normal[3] = { 0.0f, 1.0f, 0.0f };
        float Albedo[3] = { 0.7f, 0.7f, 0.7f };
        float Emissive[3] = {};
        float LmUv0[2] = {};
        float LmUv1[2] = {};
        float LmUv2[2] = {};
        uint32_t PrimitiveId = 0;
    };

    struct Bvh4Node
    {
        float ChildMinX[4] = {};
        float ChildMinY[4] = {};
        float ChildMinZ[4] = {};
        float ChildMaxX[4] = {};
        float ChildMaxY[4] = {};
        float ChildMaxZ[4] = {};
        uint32_t ChildData[4] = { UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX };
        uint32_t ChildCounts[4] = {}; // 0 = internal node child index in ChildData; >0 = leaf tri count & start
    };

    struct Bvh4Blas
    {
        std::vector<Bvh4Node> Nodes;
        std::vector<Bvh4Triangle> OrderedTriangles;
        float BoundsMin[3] = {};
        float BoundsMax[3] = {};
    };

    struct Bvh4TlasInstance
    {
        float Transform4x4[16] = {};
        float BoundsMin[3] = {};
        float BoundsMax[3] = {};
        uint32_t BlasIndex = 0;
    };

    struct VlmRasterTriangle
    {
        float V0[3] = {};
        float V1[3] = {};
        float V2[3] = {};
        float Normal[3] = { 0.0f, 1.0f, 0.0f };
        float LmUv0[2] = {};
        float LmUv1[2] = {};
        float LmUv2[2] = {};
    };

    struct ProxySceneGeometry
    {
        std::vector<Bvh4Triangle> Triangles;
        std::vector<VlmRasterTriangle> RasterTriangles;
        std::vector<VlmInstanceTransform> NodeLmTransforms;
        float BoundsMin[3] = {};
        float BoundsMax[3] = {};
        uint32_t SourceTriangleCount = 0;
        uint32_t LmAtlasResolution = 512u;
        uint32_t LmChartCount = 0;
        float LmCoverageRatio = 0.0f;
    };

    struct BvhRayHit
    {
        float T = -1.0f;
        float BaryU = 0.0f;
        float BaryV = 0.0f;
        uint32_t TriangleIndex = UINT32_MAX;
    };

    class ProxyBvhBuilder
    {
    public:
        bool ExtractProxyLodFromGltf(
            const glTF::GltfAsset& asset,
            ProxySceneGeometry& outScene,
            uint32_t maxProxyTriangles = 250000u,
            uint32_t lmAtlasResolution = 512u,
            bool buildRasterTriangles = true,
            float vlmMinAreaSqMeters = 0.0f) const;

        bool ExtractProxyLodFromMini(
            const std::wstring& miniPath,
            float targetErr,
            ProxySceneGeometry& outScene) const;

        bool ExtractProxyLodFromMini(
            const std::wstring& miniPath,
            ProxySceneGeometry& outScene,
            uint32_t maxProxyTriangles = 400000u,
            uint32_t lmAtlasResolution = 2048u,
            bool buildRasterTriangles = true,
            float vlmMinAreaSqMeters = 0.0f) const;

        bool Build4WideSahBlas(
            const std::vector<Bvh4Triangle>& triangles,
            Bvh4Blas& outBlas,
            float splitBudget = 0.30f) const;

        bool BuildInstancedTlas(
            const std::vector<Bvh4TlasInstance>& instances,
            std::vector<Bvh4Node>& outTlasNodes) const;

        static bool IntersectRay4Wide(
            const Bvh4Blas& blas,
            const float origin[3],
            const float dir[3],
            float tMin,
            float tMax,
            BvhRayHit& outHit);
    };
}

