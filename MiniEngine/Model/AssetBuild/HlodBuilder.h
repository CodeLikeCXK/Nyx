#pragma once

#include "ModelLoader.h"

#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

namespace Renderer
{
    struct HlodClusterRecord
    {
        uint32_t Id = 0u;
        float BBoxMin[3] = {};
        float BBoxMax[3] = {};
        float SwitchDistance = 70.0f;
        float Hysteresis = 0.85f;
        uint32_t SourceMaterialCount = 0u;
        float GeometryCoverage = 1.0f;
        std::vector<uint32_t> ProxyDrawIndices;
        std::vector<uint32_t> ChildDrawIndices;
    };

    struct HlodBuildStats
    {
        uint32_t ClustersBuilt = 0u;
        uint32_t CoveredChildDraws = 0u;
        uint32_t ProxyDrawsAppended = 0u;
        uint64_t SimplifiedProxyTris = 0u;
        uint32_t AddedRootPages = 0u;
    };

    // Builds lightweight spatial HLOD v2 proxy clusters from already-compiled root leaf groups
    // in streamCtx.PendingWrites, appends flat root-pinned proxy Meshlets to modelData, and
    // writes the <scene>.nyxhlod (version 2) sidecar JSON.
    bool BuildAndAppendSpatialHlod(
        ModelData& modelData,
        const std::unordered_set<uint32_t>& dynamicNodeIndices,
        GlobalStreamingContext& streamCtx,
        const ToasterCookOptions& cookOpts,
        HlodBuildStats& outStats);

    struct StaticHlodBuildStats
    {
        uint32_t ClustersBuilt = 0u;
        uint32_t CoveredChildDraws = 0u;
        uint32_t LegacyProxyDrawsSuppressed = 0u;
        uint32_t TotalVertices = 0u;
        uint64_t TotalTriangles = 0u;
        uint64_t OutputFileBytes = 0u;
    };

    // Fast incremental HLOD v2 rebuild directly from an existing .mini cache:
    // reads only existing metadata + root pages, strips any previous HLOD proxy meshes,
    // builds 100%-coverage flat root-pinned HLOD v2 proxies, raw-copies unchanged
    // LZ4 ordinary pages verbatim (no recompression), atomically replaces .mini,
    // writes <stem>.nyxhlod (version 2), and refreshes sibling manifest.json miniAssetHash.
    bool RebuildSpatialHlodInExistingMini(
        const std::wstring& miniPath,
        const ToasterCookOptions& cookOpts,
        HlodBuildStats& outStats);

    // P3.1 non-Meshlet static HLOD builder: opens existing .mini read-only, decompresses
    // ONLY root pages, records any legacy v2 proxy draw indices for runtime suppression,
    // merges 100% of opaque non-skinned geometry per spatial cell into a single compact
    // indexed static mesh (32B vertices), and atomically writes <stem>.hlod.bin.
    bool BuildStaticHlodBinaryFromMini(
        const std::wstring& miniPath,
        const ToasterCookOptions& cookOpts,
        StaticHlodBuildStats& outStats);
}
