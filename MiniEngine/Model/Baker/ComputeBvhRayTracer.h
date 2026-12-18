#pragma once

#include "pch.h"
#include "IGpuRayTracer.h"
#include "GpuBuffer.h"
#include "PipelineState.h"
#include "ReadbackBuffer.h"
#include <cstdint>
#include <memory>
#include <vector>

class Program;

namespace Renderer
{
    class ComputeBvhRayTracer final : public IGpuRayTracer
    {
    public:
        static constexpr uint32_t kMaxGpuChunkRays = 65536u;

        ComputeBvhRayTracer() = default;
        ~ComputeBvhRayTracer() override { ReleaseAccelStructure(); }

        RayTracerCaps QueryCaps() const override;

        bool BuildAccelStructure(
            const std::vector<Bvh4Node>& tlas,
            const std::vector<Bvh4Blas>& blasList,
            const std::vector<uint8_t>& mipTails) override;

        void ReleaseAccelStructure() override;

        void DispatchRayBatch(
            ComputeContext* ctx,
            const std::vector<BakerRay>& rayQueue,
            std::vector<BakerHit>& hitQueue) override;

        void SetForceCpuTraversal(bool forceCpu) { m_ForceCpuTraversal = forceCpu; }
        bool IsUsingGpuCompute() const { return m_GpuReady && !m_GpuCircuitBroken && !m_ForceCpuTraversal; }
        uint32_t GetCurrentChunkRays() const { return m_CurrentChunkRays; }
        double GetLastChunkMs() const { return m_LastChunkMs; }

    private:
        struct GpuTrianglePacked
        {
            float V0[3];
            uint32_t PrimitiveId;
            float E1[3];
            float AlbedoR;
            float E2[3];
            float AlbedoG;
            float Normal[3];
            float AlbedoB;
        };

        std::vector<Bvh4Node> m_TlasNodes;
        std::vector<Bvh4Blas> m_BlasList;
        StructuredBuffer m_Bvh4NodesGpu;
        StructuredBuffer m_Bvh4TrianglesGpu;
        StructuredBuffer m_RayQueueGpu;
        StructuredBuffer m_HitQueueGpu;
        ReadbackBuffer m_HitReadbackGpu;
        std::shared_ptr<Program> m_TraceProgram;
        ComputePSO m_Trace4WideBvhPSO{ L"ComputeBvhRayTracer: Trace4WideBvh" };
        uint32_t m_MaxMicroBatchMs = 150u;
        uint32_t m_MaxRayCapacity = 0u;
        uint32_t m_CurrentChunkRays = 32768u;
        double m_LastChunkMs = 0.0;
        bool m_GpuReady = false;
        bool m_GpuCircuitBroken = false;
        bool m_ForceCpuTraversal = false;
    };
}
