#include "ComputeBvhRayTracer.h"
#include "CommandContext.h"
#include "GraphicsCore.h"
#include "ProgramBinder.h"
#include "ProgramManager.h"
#include "ProgramUtils.h"
#include "Renderer.h"
#include "Utility.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace Renderer
{
    RayTracerCaps ComputeBvhRayTracer::QueryCaps() const
    {
        RayTracerCaps caps;
        caps.UsesHardwareDxr = false;
        caps.SupportsComputeBvh = true;
        caps.PreferredBatchSize = kMaxGpuChunkRays;
        caps.MaxMicroBatchMs = m_MaxMicroBatchMs;
        return caps;
    }

    bool ComputeBvhRayTracer::BuildAccelStructure(
        const std::vector<Bvh4Node>& tlas,
        const std::vector<Bvh4Blas>& blasList,
        const std::vector<uint8_t>& mipTails)
    {
        (void)mipTails;
        ReleaseAccelStructure();

        m_TlasNodes = tlas;
        m_BlasList = blasList;
        if (m_BlasList.empty() || m_BlasList[0].Nodes.empty())
            return false;

        m_GpuCircuitBroken = false;
        m_CurrentChunkRays = 32768u;
        m_LastChunkMs = 0.0;

        // Upload BLAS[0] to GPU when a D3D12 device is active for SM 6.2 Compute traversal.
        if (Graphics::g_Device != nullptr && !m_ForceCpuTraversal)
        {
            const Bvh4Blas& primaryBlas = m_BlasList[0];
            std::vector<GpuTrianglePacked> packedTris(primaryBlas.OrderedTriangles.size());
            for (size_t i = 0; i < primaryBlas.OrderedTriangles.size(); ++i)
            {
                const Bvh4Triangle& src = primaryBlas.OrderedTriangles[i];
                GpuTrianglePacked& dst = packedTris[i];
                std::copy_n(src.V0, 3, dst.V0);
                dst.PrimitiveId = src.PrimitiveId;
                dst.E1[0] = src.V1[0] - src.V0[0];
                dst.E1[1] = src.V1[1] - src.V0[1];
                dst.E1[2] = src.V1[2] - src.V0[2];
                dst.AlbedoR = src.Albedo[0];
                dst.E2[0] = src.V2[0] - src.V0[0];
                dst.E2[1] = src.V2[1] - src.V0[1];
                dst.E2[2] = src.V2[2] - src.V0[2];
                dst.AlbedoG = src.Albedo[1];
                std::copy_n(src.Normal, 3, dst.Normal);
                dst.AlbedoB = src.Albedo[2];
            }

            m_Bvh4NodesGpu.Create(
                L"Baker: Bvh4Nodes",
                static_cast<uint32_t>(primaryBlas.Nodes.size()),
                sizeof(Bvh4Node),
                primaryBlas.Nodes.data());

            if (!packedTris.empty())
            {
                m_Bvh4TrianglesGpu.Create(
                    L"Baker: Bvh4Triangles",
                    static_cast<uint32_t>(packedTris.size()),
                    sizeof(GpuTrianglePacked),
                    packedTris.data());
            }

            const std::string shaderPath = Renderer::GetModelShaderPath("Baker/Trace4WideBvh.slang");
            ProgramDesc traceDesc = ProgramUtils::MakeComputeDesc(
                shaderPath, "computeMain", ProgramUtils::BindlessMode::None);
            traceDesc.AddRootBufferSRV("g_Bvh4Nodes");
            traceDesc.AddRootBufferSRV("g_Bvh4Triangles");
            traceDesc.AddRootBufferSRV("g_RayQueue");
            traceDesc.AddRootBufferUAV("g_HitQueue");
            std::string buildLog;
            m_TraceProgram = ProgramManager::Get().GetProgram(traceDesc, &buildLog);
            if (m_TraceProgram)
            {
                ProgramUtils::SetProgram(m_Trace4WideBvhPSO, *m_TraceProgram);
                m_Trace4WideBvhPSO.Finalize();
                m_GpuReady = m_Trace4WideBvhPSO.GetPipelineStateObject() != nullptr;
            }

            if (m_GpuReady)
            {
                // Fixed-size GPU staging ring (< 4.5 MiB total) decoupled from atlas resolution or SPP.
                m_MaxRayCapacity = kMaxGpuChunkRays;
                m_RayQueueGpu.Create(L"Baker: RayQueue", m_MaxRayCapacity, sizeof(BakerRay));
                m_HitQueueGpu.Create(L"Baker: HitQueue", m_MaxRayCapacity, sizeof(BakerHit));
                m_HitReadbackGpu.Create(L"Baker: HitReadback", m_MaxRayCapacity, sizeof(BakerHit));
            }
        }

        return true;
    }

    void ComputeBvhRayTracer::ReleaseAccelStructure()
    {
        m_Bvh4NodesGpu.Destroy();
        m_Bvh4TrianglesGpu.Destroy();
        m_RayQueueGpu.Destroy();
        m_HitQueueGpu.Destroy();
        m_HitReadbackGpu.Destroy();
        m_TraceProgram.reset();
        m_TlasNodes.clear();
        m_BlasList.clear();
        m_MaxRayCapacity = 0u;
        m_CurrentChunkRays = 32768u;
        m_LastChunkMs = 0.0;
        m_GpuReady = false;
        m_GpuCircuitBroken = false;
    }

    void ComputeBvhRayTracer::DispatchRayBatch(
        ComputeContext* ctx,
        const std::vector<BakerRay>& rayQueue,
        std::vector<BakerHit>& hitQueue)
    {
        hitQueue.resize(rayQueue.size());
        if (rayQueue.empty() || m_BlasList.empty())
            return;

        const uint32_t totalRays = static_cast<uint32_t>(rayQueue.size());
        auto runCpuRange = [&](uint32_t startOffset)
        {
            const Bvh4Blas& blas = m_BlasList[0];
            const int64_t startIdx = static_cast<int64_t>(startOffset);
            const int64_t endIdx = static_cast<int64_t>(totalRays);
            #pragma omp parallel for schedule(dynamic, 256)
            for (int64_t i = startIdx; i < endIdx; ++i)
            {
                BvhRayHit hit;
                const BakerRay& r = rayQueue[static_cast<size_t>(i)];
                if (ProxyBvhBuilder::IntersectRay4Wide(blas, r.Origin, r.Direction, r.TMin, r.TMax, hit))
                {
                    hitQueue[static_cast<size_t>(i)] = { hit.T, hit.BaryU, hit.BaryV, hit.TriangleIndex };
                }
                else
                {
                    hitQueue[static_cast<size_t>(i)] = {};
                }
            }
        };

        if (m_GpuReady && !m_GpuCircuitBroken && !m_ForceCpuTraversal && ctx != nullptr && Graphics::g_Device != nullptr)
        {
            uint32_t offset = 0u;
            while (offset < totalRays)
            {
                const uint32_t chunkRays = std::min(m_CurrentChunkRays, std::min(m_MaxRayCapacity, totalRays - offset));

                ctx->WriteBuffer(
                    m_RayQueueGpu,
                    0,
                    rayQueue.data() + offset,
                    static_cast<size_t>(chunkRays) * sizeof(BakerRay));
                ctx->TransitionResource(m_RayQueueGpu, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                ctx->TransitionResource(m_Bvh4NodesGpu, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                ctx->TransitionResource(m_Bvh4TrianglesGpu, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                ctx->TransitionResource(m_HitQueueGpu, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                ctx->FlushResourceBarriers();

                ProgramBinder binder(*m_TraceProgram, *ctx);
                binder.SetRootSignature();
                ctx->SetPipelineState(m_Trace4WideBvhPSO);

                ProgramVar cb = binder["g_TraceConstants"];
                cb["RayOffset"].Set(0u);
                cb["RayCount"].Set(chunkRays);
                cb["NodeCount"].Set(static_cast<uint32_t>(m_BlasList[0].Nodes.size()));
                cb["TriangleCount"].Set(static_cast<uint32_t>(m_BlasList[0].OrderedTriangles.size()));
                binder["g_Bvh4Nodes"].SetRootBufferSRV(m_Bvh4NodesGpu);
                binder["g_Bvh4Triangles"].SetRootBufferSRV(m_Bvh4TrianglesGpu);
                binder["g_RayQueue"].SetRootBufferSRV(m_RayQueueGpu);
                binder["g_HitQueue"].SetRootBufferUAV(m_HitQueueGpu);
                binder.Apply();

                ctx->Dispatch1D(chunkRays, 64u);
                ctx->TransitionResource(m_HitQueueGpu, D3D12_RESOURCE_STATE_COPY_SOURCE);
                ctx->FlushResourceBarriers();
                ctx->CopyBufferRegion(
                    m_HitReadbackGpu,
                    0,
                    m_HitQueueGpu,
                    0,
                    static_cast<size_t>(chunkRays) * sizeof(BakerHit));

                const auto chunkStart = std::chrono::steady_clock::now();
                ctx->Flush(true);
                const auto chunkEnd = std::chrono::steady_clock::now();
                m_LastChunkMs = std::chrono::duration<double, std::milli>(chunkEnd - chunkStart).count();

                const HRESULT rem = Graphics::g_Device->GetDeviceRemovedReason();
                if (FAILED(rem))
                {
                    Utility::Printf(
                        "[ComputeBvhRayTracer] Device removed during chunk (offset=%u, rays=%u, hr=0x%08X); falling back to CPU BVH.\n",
                        offset,
                        chunkRays,
                        static_cast<unsigned>(rem));
                    m_GpuCircuitBroken = true;
                    m_GpuReady = false;
                    runCpuRange(offset);
                    return;
                }

                void* mapped = m_HitReadbackGpu.Map();
                if (mapped == nullptr)
                {
                    Utility::Printf("[ComputeBvhRayTracer] Readback Map() failed; falling back to CPU BVH.\n");
                    m_GpuCircuitBroken = true;
                    m_GpuReady = false;
                    runCpuRange(offset);
                    return;
                }

                std::memcpy(
                    hitQueue.data() + offset,
                    mapped,
                    static_cast<size_t>(chunkRays) * sizeof(BakerHit));
                m_HitReadbackGpu.Unmap();

                if (m_LastChunkMs > static_cast<double>(m_MaxMicroBatchMs) && m_CurrentChunkRays > 4096u)
                    m_CurrentChunkRays = std::max(4096u, m_CurrentChunkRays / 2u);
                else if (m_LastChunkMs < static_cast<double>(m_MaxMicroBatchMs) * 0.35 && m_CurrentChunkRays < kMaxGpuChunkRays)
                    m_CurrentChunkRays = std::min(kMaxGpuChunkRays, m_CurrentChunkRays * 2u);

                offset += chunkRays;
            }
            return;
        }

        runCpuRange(0u);
    }
}
