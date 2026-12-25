#pragma once

#include "Model.h"
#include "CommandContext.h"
#include "Math/Vector.h"
#include <cstdint>
#include <string>
#include <vector>

namespace HlodRuntimeManager
{
    struct ClusterStats
    {
        uint32_t TotalClusters = 0u;
        uint32_t ActiveHlodClusters = 0u;
        uint32_t CoveredChildDraws = 0u;
        uint32_t ProxyDraws = 0u;
        bool Loaded = false;
        bool IsStaticHlod = false;
    };

    struct ActiveStaticHlodCluster
    {
        uint32_t Id = 0u;
        float BBoxMin[3] = {};
        float BBoxMax[3] = {};
        uint32_t IndexOffset = 0u;
        uint32_t IndexCount = 0u;
    };

    bool LoadForModel(const Model& model, uint32_t instanceCount = 1u);
    void UnloadModel();
    void Shutdown();
    void SetCliDisabled(bool disabled);
    bool IsCliDisabled();

    void Update(GraphicsContext& ctx, const Math::Vector3& cameraPos);

    uint32_t GetClusterCount();
    uint32_t GetClusterStateBufferCount();
    uint32_t GetActiveHlodClusterCount();
    bool IsStaticHlodActive();
    void GetActiveStaticHlodClusters(std::vector<ActiveStaticHlodCluster>& outClusters);
    ClusterStats GetStats();
    bool LookupDrawMeta(uint32_t flatDrawIdx, uint32_t& outClusterId, bool& outIsProxy);
    void EnsureDefaultDescriptorBound();
}
