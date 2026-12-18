#pragma once

#include "ProxyBvhBuilder.h"
#include <cstdint>
#include <vector>

class ComputeContext;

namespace Renderer
{
    struct RayTracerCaps
    {
        bool UsesHardwareDxr = false;
        bool SupportsComputeBvh = true;
        uint32_t PreferredBatchSize = 65536u;
        uint32_t MaxMicroBatchMs = 150u;
    };

    struct BakerRay
    {
        float Origin[3] = {};
        float TMin = 1e-3f;
        float Direction[3] = { 0.0f, 1.0f, 0.0f };
        float TMax = 1e4f;
    };

    struct BakerHit
    {
        float T = -1.0f;
        float BaryU = 0.0f;
        float BaryV = 0.0f;
        uint32_t TriangleIndex = UINT32_MAX;
    };

    class IGpuRayTracer
    {
    public:
        virtual ~IGpuRayTracer() = default;

        virtual RayTracerCaps QueryCaps() const = 0;
        virtual bool BuildAccelStructure(
            const std::vector<Bvh4Node>& tlas,
            const std::vector<Bvh4Blas>& blasList,
            const std::vector<uint8_t>& mipTails) = 0;
        virtual void ReleaseAccelStructure() = 0;
        virtual void DispatchRayBatch(
            ComputeContext* ctx,
            const std::vector<BakerRay>& rayQueue,
            std::vector<BakerHit>& hitQueue) = 0;
    };
}

