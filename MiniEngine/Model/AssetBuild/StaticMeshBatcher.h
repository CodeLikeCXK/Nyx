#pragma once

#include "ModelLoader.h"
#include "glTFLoader.h"
#include "Math/Matrix4.h"

#include <cstdint>
#include <unordered_set>
#include <vector>

namespace Renderer
{
    struct MeshInstanceRequest
    {
        const cgltf_mesh* mesh = nullptr;
        uint32_t nodeIndex = 0u;
        Math::Matrix4 worldXform;
    };

    struct StaticBatchStats
    {
        uint32_t InputRequests = 0u;
        uint32_t BatchedRequests = 0u;
        uint32_t RemainingRequests = 0u;
        uint32_t OutputBatches = 0u;
        uint32_t OutputPrimitives = 0u;
        uint64_t BatchedTriangles = 0u;
    };

    // Streams static small/medium mesh instances through spatial XZ cells, merges compatible
    // (materialIdx, psoFlags) primitives, optionally pre-simplifies dense geometry, builds
    // meshlet DAGs directly into temp files, and returns unbatched requests for normal compilation.
    bool RunStaticSpatialBatching(
        ModelData& modelData,
        const glTF::GltfAsset& asset,
        const std::vector<MeshInstanceRequest>& allRequests,
        const std::unordered_set<uint32_t>& dynamicNodeIndices,
        uint16_t defaultMaterialIdx,
        GlobalStreamingContext& streamCtx,
        const ToasterCookOptions& cookOpts,
        std::vector<MeshInstanceRequest>& outRemainingRequests,
        StaticBatchStats& outStats);

    // Optional boundary-preserving pre-simplification helper for standalone dense static primitives.
    bool PreSimplifyPrimitive(
        std::vector<unsigned char>& vbBytes,
        std::vector<unsigned char>& ibBytes,
        uint32_t& inOutIndexCount,
        uint16_t vertexStride,
        float targetRatio,
        float targetError = 0.01f);

    // Appends a top-level leaf GraphNode linked cleanly into m_SceneGraph's DFS sibling chain.
    uint32_t AppendRootLeafGraphNode(
        std::vector<GraphNode>& sceneGraph,
        const Math::Vector3& translation);
}
