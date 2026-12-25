#include "HlodRuntimeManager.h"
#include "StaticHlodFormat.h"
#include "StaticHlodRenderer.h"
#include "Renderer.h"
#include "GraphicsCore.h"
#include "GpuBuffer.h"
#include "EngineTuning.h"
#include "FileUtility.h"
#include "Utility.h"
#include "json.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace HlodRuntimeManager
{
    namespace
    {
        BoolVar s_EnableHlod("Renderer/HLOD/Enable HLOD", true);
        NumVar s_HlodDistanceScale("Renderer/HLOD/Distance Scale", 1.0f, 0.25f, 3.0f, 0.05f);

        struct RuntimeCluster
        {
            uint32_t Id = 0u;
            float BBoxMin[3] = {};
            float BBoxMax[3] = {};
            float SwitchDistance = 55.0f;
            float Hysteresis = 0.85f;
            uint32_t IndexOffset = 0u;
            uint32_t IndexCount = 0u;
        };

        std::vector<RuntimeCluster> s_Clusters;
        std::vector<uint32_t> s_ClusterStatesCpu;
        StructuredBuffer s_ClusterStatesGpu;
        StructuredBuffer s_DefaultStateGpu;
        std::vector<uint32_t> s_DrawToClusterId;
        std::vector<uint8_t> s_DrawIsProxy;
        ClusterStats s_Stats;
        bool s_StatesDirty = false;
        bool s_HasSidecar = false;
        bool s_IsStaticHlodMode = false;
        bool s_CliDisabled = false;

        float DistanceToAabb(const Math::Vector3& p, const float bMin[3], const float bMax[3])
        {
            const float px = static_cast<float>(p.GetX());
            const float py = static_cast<float>(p.GetY());
            const float pz = static_cast<float>(p.GetZ());
            const float dx = std::max({ bMin[0] - px, 0.0f, px - bMax[0] });
            const float dy = std::max({ bMin[1] - py, 0.0f, py - bMax[1] });
            const float dz = std::max({ bMin[2] - pz, 0.0f, pz - bMax[2] });
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        }
    }

    void SetCliDisabled(bool disabled)
    {
        s_CliDisabled = disabled;
    }

    bool IsCliDisabled()
    {
        return s_CliDisabled;
    }

    void EnsureDefaultDescriptorBound()
    {
        if (Graphics::g_Device == nullptr)
            return;
        if (s_DefaultStateGpu.GetResource() == nullptr)
        {
            const uint32_t zero = 0u;
            s_DefaultStateGpu.Create(L"HLOD Default Cluster State", 1u, sizeof(uint32_t), &zero);
        }
        if (s_ClusterStatesGpu.GetResource() != nullptr && s_HasSidecar)
        {
            Renderer::SetBindlessResourceDescriptor(SRV_HLOD_CLUSTER_STATE_BUFFER, s_ClusterStatesGpu.GetSRV());
        }
        else if (s_DefaultStateGpu.GetResource() != nullptr)
        {
            Renderer::SetBindlessResourceDescriptor(SRV_HLOD_CLUSTER_STATE_BUFFER, s_DefaultStateGpu.GetSRV());
        }
    }

    bool LoadForModel(const Model& model, uint32_t instanceCount)
    {
        UnloadModel();

        const uint32_t totalDraws = model.GetNumTotalDraws();
        s_DrawToClusterId.assign(totalDraws, 0xFFFFFFFFu);
        s_DrawIsProxy.assign(totalDraws, 0u);

        if (s_CliDisabled)
        {
            Utility::Printf("[HlodRuntimeManager] Disabled via -disableHlod; skipping sidecar.\n");
            EnsureDefaultDescriptorBound();
            return false;
        }

        if (model.m_StreamingFilePath.empty())
        {
            EnsureDefaultDescriptorBound();
            return false;
        }

        if (instanceCount > 1u)
        {
            Utility::Printf("[HlodRuntimeManager] Skipping world-space HLOD for multi-instance run (instances=%u).\n", instanceCount);
            EnsureDefaultDescriptorBound();
            return false;
        }

        // Prefer P3.1 non-Meshlet static HLOD archive (<stem>.hlod.bin) when present.
        const std::wstring staticPath = Utility::RemoveExtension(model.m_StreamingFilePath) + L".hlod.bin";
        std::error_code staticEc;
        if (std::filesystem::is_regular_file(staticPath, staticEc) && !staticEc)
        {
            std::ifstream ifs(staticPath, std::ios::binary | std::ios::ate);
            if (ifs.is_open())
            {
                const std::streamoff fileSizeOff = ifs.tellg();
                ifs.seekg(0, std::ios::beg);
                if (fileSizeOff >= static_cast<std::streamoff>(sizeof(Renderer::StaticHlodHeader)))
                {
                    const uint64_t fileSize = static_cast<uint64_t>(fileSizeOff);
                    Renderer::StaticHlodHeader hdr{};
                    ifs.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
                    const uint64_t expectedBytes =
                        sizeof(Renderer::StaticHlodHeader) +
                        static_cast<uint64_t>(hdr.ClusterCount) * sizeof(Renderer::StaticHlodClusterDesc) +
                        static_cast<uint64_t>(hdr.LegacyProxyDrawCount) * sizeof(uint32_t) +
                        static_cast<uint64_t>(hdr.TotalChildDrawCount) * sizeof(uint32_t) +
                        static_cast<uint64_t>(hdr.VertexCount) * sizeof(Renderer::StaticHlodVertex) +
                        static_cast<uint64_t>(hdr.IndexCount) * sizeof(uint32_t);

                    if (ifs.good() &&
                        hdr.Magic == Renderer::kStaticHlodMagic &&
                        hdr.Version == Renderer::kStaticHlodVersion &&
                        hdr.ClusterCount > 0u &&
                        hdr.VertexCount > 0u &&
                        hdr.IndexCount >= 3u &&
                        expectedBytes == fileSize)
                    {
                        std::vector<Renderer::StaticHlodClusterDesc> descs(hdr.ClusterCount);
                        std::vector<uint32_t> legacyProxies(hdr.LegacyProxyDrawCount);
                        std::vector<uint32_t> childDraws(hdr.TotalChildDrawCount);
                        std::vector<Renderer::StaticHlodVertex> vertices(hdr.VertexCount);
                        std::vector<uint32_t> indices(hdr.IndexCount);

                        ifs.read(reinterpret_cast<char*>(descs.data()), static_cast<std::streamsize>(descs.size() * sizeof(Renderer::StaticHlodClusterDesc)));
                        if (!legacyProxies.empty())
                            ifs.read(reinterpret_cast<char*>(legacyProxies.data()), static_cast<std::streamsize>(legacyProxies.size() * sizeof(uint32_t)));
                        if (!childDraws.empty())
                            ifs.read(reinterpret_cast<char*>(childDraws.data()), static_cast<std::streamsize>(childDraws.size() * sizeof(uint32_t)));
                        ifs.read(reinterpret_cast<char*>(vertices.data()), static_cast<std::streamsize>(vertices.size() * sizeof(Renderer::StaticHlodVertex)));
                        ifs.read(reinterpret_cast<char*>(indices.data()), static_cast<std::streamsize>(indices.size() * sizeof(uint32_t)));

                        if (ifs.good() && StaticHlodRenderer::UploadGeometry(vertices, indices))
                        {
                            // Slot [N] is permanently 0 to suppress any legacy v2 Meshlet proxy draws still in .mini.
                            const uint32_t clusterCount = hdr.ClusterCount;
                            const uint32_t suppressedSlot = clusterCount;
                            uint32_t suppressedCount = 0u;
                            for (uint32_t drawIdx : legacyProxies)
                            {
                                if (drawIdx < totalDraws)
                                {
                                    s_DrawToClusterId[drawIdx] = suppressedSlot;
                                    s_DrawIsProxy[drawIdx] = 1u;
                                    ++suppressedCount;
                                }
                            }

                            s_Clusters.reserve(clusterCount);
                            uint32_t coveredChildren = 0u;
                            for (uint32_t ci = 0u; ci < clusterCount; ++ci)
                            {
                                const Renderer::StaticHlodClusterDesc& d = descs[ci];
                                RuntimeCluster rc;
                                rc.Id = d.Id;
                                std::memcpy(rc.BBoxMin, d.BBoxMin, sizeof(rc.BBoxMin));
                                std::memcpy(rc.BBoxMax, d.BBoxMax, sizeof(rc.BBoxMax));
                                rc.SwitchDistance = d.SwitchDistance;
                                rc.Hysteresis = std::clamp(d.Hysteresis, 0.5f, 0.99f);
                                rc.IndexOffset = d.IndexOffset;
                                rc.IndexCount = d.IndexCount;

                                const uint64_t endChild = static_cast<uint64_t>(d.ChildDrawOffset) + d.ChildDrawCount;
                                if (endChild <= childDraws.size())
                                {
                                    for (uint32_t k = 0u; k < d.ChildDrawCount; ++k)
                                    {
                                        const uint32_t drawIdx = childDraws[d.ChildDrawOffset + k];
                                        if (drawIdx < totalDraws && s_DrawIsProxy[drawIdx] == 0u)
                                        {
                                            s_DrawToClusterId[drawIdx] = ci;
                                            s_DrawIsProxy[drawIdx] = 0u;
                                            ++coveredChildren;
                                        }
                                    }
                                }
                                s_Clusters.push_back(rc);
                            }

                            s_ClusterStatesCpu.assign(static_cast<size_t>(clusterCount) + 1u, 0u);
                            s_ClusterStatesGpu.Create(
                                L"HLOD Cluster States GPU",
                                static_cast<uint32_t>(s_ClusterStatesCpu.size()),
                                sizeof(uint32_t),
                                s_ClusterStatesCpu.data());
                            s_HasSidecar = true;
                            s_IsStaticHlodMode = true;
                            s_StatesDirty = true;

                            s_Stats.TotalClusters = clusterCount;
                            s_Stats.ActiveHlodClusters = 0u;
                            s_Stats.CoveredChildDraws = coveredChildren;
                            s_Stats.ProxyDraws = suppressedCount;
                            s_Stats.Loaded = true;
                            s_Stats.IsStaticHlod = true;

                            EnsureDefaultDescriptorBound();
                            Utility::Printf(
                                L"[HlodRuntimeManager] Loaded P3.1 Static HLOD %ls (clusters=%u, children=%u, legacyProxiesSuppressed=%u, verts=%u, tris=%u)\n",
                                staticPath.c_str(), clusterCount, coveredChildren, suppressedCount, hdr.VertexCount, hdr.IndexCount / 3u);
                            return true;
                        }
                    }
                    else
                    {
                        Utility::Printf(L"[HlodRuntimeManager] Invalid or mismatched static HLOD archive: %ls\n", staticPath.c_str());
                    }
                }
            }
        }

        const std::wstring sidecarPath = Utility::RemoveExtension(model.m_StreamingFilePath) + L".nyxhlod";
        std::error_code ec;
        if (!std::filesystem::is_regular_file(sidecarPath, ec) || ec)
        {
            EnsureDefaultDescriptorBound();
            return false;
        }

        try
        {
            std::ifstream ifs(sidecarPath);
            if (!ifs.is_open())
            {
                EnsureDefaultDescriptorBound();
                return false;
            }

            nlohmann::json root;
            ifs >> root;
            if (!root.is_object() || !root.contains("clusters") || !root["clusters"].is_array())
            {
                Utility::Printf(L"[HlodRuntimeManager] Invalid sidecar format: %ls\n", sidecarPath.c_str());
                EnsureDefaultDescriptorBound();
                return false;
            }

            const uint32_t sidecarVersion = root.value("version", 0u);
            if (sidecarVersion < 2u)
            {
                Utility::Printf(
                    L"[HlodRuntimeManager] Skipping legacy HLOD sidecar v%u (%ls); run 'NyxBakerCLI cook-hlod --input <scene.gltf>' to upgrade to v2.\n",
                    sidecarVersion, sidecarPath.c_str());
                EnsureDefaultDescriptorBound();
                return false;
            }

            const auto& arr = root["clusters"];
            s_Clusters.reserve(arr.size());
            uint32_t coveredChildren = 0u;
            uint32_t proxyDraws = 0u;

            for (size_t i = 0; i < arr.size(); ++i)
            {
                const auto& jc = arr[i];
                if (!jc.is_object())
                    continue;

                RuntimeCluster rc;
                if (jc.contains("bboxMin") && jc["bboxMin"].is_array() && jc["bboxMin"].size() == 3)
                {
                    rc.BBoxMin[0] = jc["bboxMin"][0].get<float>();
                    rc.BBoxMin[1] = jc["bboxMin"][1].get<float>();
                    rc.BBoxMin[2] = jc["bboxMin"][2].get<float>();
                }
                if (jc.contains("bboxMax") && jc["bboxMax"].is_array() && jc["bboxMax"].size() == 3)
                {
                    rc.BBoxMax[0] = jc["bboxMax"][0].get<float>();
                    rc.BBoxMax[1] = jc["bboxMax"][1].get<float>();
                    rc.BBoxMax[2] = jc["bboxMax"][2].get<float>();
                }
                rc.SwitchDistance = jc.value("switchDistance", 55.0f);
                rc.Hysteresis = std::clamp(jc.value("hysteresis", 0.85f), 0.5f, 0.99f);

                const uint32_t clusterId = static_cast<uint32_t>(s_Clusters.size());
                bool hasProxy = false;
                if (jc.contains("proxyDrawIndices") && jc["proxyDrawIndices"].is_array())
                {
                    for (const auto& jIdx : jc["proxyDrawIndices"])
                    {
                        const uint32_t drawIdx = jIdx.get<uint32_t>();
                        if (drawIdx < totalDraws)
                        {
                            s_DrawToClusterId[drawIdx] = clusterId;
                            s_DrawIsProxy[drawIdx] = 1u;
                            ++proxyDraws;
                            hasProxy = true;
                        }
                    }
                }
                if (!hasProxy)
                    continue;

                if (jc.contains("childDrawIndices") && jc["childDrawIndices"].is_array())
                {
                    for (const auto& jIdx : jc["childDrawIndices"])
                    {
                        const uint32_t drawIdx = jIdx.get<uint32_t>();
                        if (drawIdx < totalDraws && s_DrawIsProxy[drawIdx] == 0u)
                        {
                            s_DrawToClusterId[drawIdx] = clusterId;
                            s_DrawIsProxy[drawIdx] = 0u;
                            ++coveredChildren;
                        }
                    }
                }

                s_Clusters.push_back(rc);
            }

            if (s_Clusters.empty())
            {
                EnsureDefaultDescriptorBound();
                return false;
            }

            s_ClusterStatesCpu.assign(s_Clusters.size(), 0u);
            s_ClusterStatesGpu.Create(
                L"HLOD Cluster States GPU",
                static_cast<uint32_t>(s_Clusters.size()),
                sizeof(uint32_t),
                s_ClusterStatesCpu.data());
            s_HasSidecar = true;
            s_StatesDirty = true;

            s_Stats.TotalClusters = static_cast<uint32_t>(s_Clusters.size());
            s_Stats.ActiveHlodClusters = 0u;
            s_Stats.CoveredChildDraws = coveredChildren;
            s_Stats.ProxyDraws = proxyDraws;
            s_Stats.Loaded = true;

            EnsureDefaultDescriptorBound();
            Utility::Printf(
                L"[HlodRuntimeManager] Loaded %u HLOD clusters from %ls (children=%u, proxies=%u)\n",
                s_Stats.TotalClusters, sidecarPath.c_str(), coveredChildren, proxyDraws);
            return true;
        }
        catch (const std::exception& e)
        {
            Utility::Printf("[HlodRuntimeManager] Failed parsing sidecar: %s\n", e.what());
            UnloadModel();
            EnsureDefaultDescriptorBound();
            return false;
        }
    }

    void UnloadModel()
    {
        StaticHlodRenderer::Unload();
        s_Clusters.clear();
        s_ClusterStatesCpu.clear();
        s_ClusterStatesGpu.Destroy();
        s_DrawToClusterId.clear();
        s_DrawIsProxy.clear();
        s_Stats = {};
        s_StatesDirty = false;
        s_HasSidecar = false;
        s_IsStaticHlodMode = false;
        if (Graphics::g_Device != nullptr && s_DefaultStateGpu.GetResource() != nullptr)
        {
            Renderer::SetBindlessResourceDescriptor(SRV_HLOD_CLUSTER_STATE_BUFFER, s_DefaultStateGpu.GetSRV());
        }
    }

    void Shutdown()
    {
        StaticHlodRenderer::Shutdown();
        s_Clusters.clear();
        s_ClusterStatesCpu.clear();
        s_ClusterStatesGpu.Destroy();
        s_DefaultStateGpu.Destroy();
        s_DrawToClusterId.clear();
        s_DrawIsProxy.clear();
        s_Stats = {};
        s_StatesDirty = false;
        s_HasSidecar = false;
        s_IsStaticHlodMode = false;
    }

    void Update(GraphicsContext& ctx, const Math::Vector3& cameraPos)
    {
        if (!s_HasSidecar || s_Clusters.empty() || s_ClusterStatesGpu.GetResource() == nullptr)
            return;

        const bool enabled = static_cast<bool>(s_EnableHlod);
        const float distScale = std::max(static_cast<float>(s_HlodDistanceScale), 0.1f);
        uint32_t activeCount = 0u;
        bool changed = s_StatesDirty;

        for (size_t i = 0; i < s_Clusters.size(); ++i)
        {
            const RuntimeCluster& c = s_Clusters[i];
            const uint32_t prevState = s_ClusterStatesCpu[i];
            uint32_t nextState = 0u;
            if (enabled)
            {
                const float dist = DistanceToAabb(cameraPos, c.BBoxMin, c.BBoxMax);
                const float enterDist = c.SwitchDistance * distScale;
                const float exitDist = enterDist * c.Hysteresis;
                if (prevState == 0u)
                    nextState = (dist > enterDist) ? 1u : 0u;
                else
                    nextState = (dist < exitDist) ? 0u : 1u;
            }
            if (nextState != prevState)
            {
                s_ClusterStatesCpu[i] = nextState;
                changed = true;
            }
            activeCount += nextState;
        }

        s_Stats.ActiveHlodClusters = activeCount;
        if (changed)
        {
            ctx.WriteBuffer(
                s_ClusterStatesGpu,
                0u,
                s_ClusterStatesCpu.data(),
                s_ClusterStatesCpu.size() * sizeof(uint32_t));
            ctx.TransitionResource(s_ClusterStatesGpu, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            s_StatesDirty = false;
        }
    }

    uint32_t GetClusterCount()
    {
        return s_HasSidecar ? static_cast<uint32_t>(s_Clusters.size()) : 0u;
    }

    uint32_t GetClusterStateBufferCount()
    {
        return s_HasSidecar ? static_cast<uint32_t>(s_ClusterStatesCpu.size()) : 0u;
    }

    uint32_t GetActiveHlodClusterCount()
    {
        return s_Stats.ActiveHlodClusters;
    }

    bool IsStaticHlodActive()
    {
        return s_HasSidecar && s_IsStaticHlodMode && static_cast<bool>(s_EnableHlod);
    }

    void GetActiveStaticHlodClusters(std::vector<ActiveStaticHlodCluster>& outClusters)
    {
        outClusters.clear();
        if (!IsStaticHlodActive())
            return;
        outClusters.reserve(s_Clusters.size());
        for (size_t i = 0; i < s_Clusters.size(); ++i)
        {
            if (i < s_ClusterStatesCpu.size() && s_ClusterStatesCpu[i] != 0u)
            {
                const RuntimeCluster& c = s_Clusters[i];
                ActiveStaticHlodCluster ac;
                ac.Id = c.Id;
                std::memcpy(ac.BBoxMin, c.BBoxMin, sizeof(ac.BBoxMin));
                std::memcpy(ac.BBoxMax, c.BBoxMax, sizeof(ac.BBoxMax));
                ac.IndexOffset = c.IndexOffset;
                ac.IndexCount = c.IndexCount;
                outClusters.push_back(ac);
            }
        }
    }

    ClusterStats GetStats()
    {
        return s_Stats;
    }

    bool LookupDrawMeta(uint32_t flatDrawIdx, uint32_t& outClusterId, bool& outIsProxy)
    {
        if (flatDrawIdx >= s_DrawToClusterId.size() || s_DrawToClusterId[flatDrawIdx] == 0xFFFFFFFFu)
        {
            outClusterId = 0xFFFFFFFFu;
            outIsProxy = false;
            return false;
        }
        outClusterId = s_DrawToClusterId[flatDrawIdx];
        outIsProxy = (s_DrawIsProxy[flatDrawIdx] != 0u);
        return true;
    }
}
