#include "HlodBuilder.h"
#include "StaticHlodFormat.h"
#include "StaticMeshBatcher.h"
#include "MeshletBuilder.h"
#include "Compressed1Codec.h"
#include "AttributeCodec.h"
#include "GeometryPageLayout.h"
#include "SceneManifest.h"
#include "NyxVtContainer.h"
#include "ProxyBvhBuilder.h"
#include "FileUtility.h"
#include "Utility.h"
#include "meshoptimizer.h"
#include "lz4.h"
#include "json.hpp"
#include <DirectXTex.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <unordered_map>
#include <unordered_set>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

using namespace DirectX;
using namespace Math;

namespace Renderer
{
    namespace
    {
        constexpr uint32_t kHlodSidecarVersion = 2u;
        constexpr size_t kMaxDominantMaterials = 12u;

        struct CellKey
        {
            int32_t X = 0;
            int32_t Z = 0;
            bool operator==(const CellKey& o) const { return X == o.X && Z == o.Z; }
        };

        struct CellKeyHash
        {
            size_t operator()(const CellKey& k) const noexcept
            {
                const uint64_t a = static_cast<uint32_t>(k.X);
                const uint64_t b = static_cast<uint32_t>(k.Z);
                uint64_t h = a * 0x9E3779B97F4A7C15ull ^ (b + 0x9E3779B97F4A7C15ull + (a << 6) + (a >> 2));
                h ^= h >> 30;
                h *= 0xBF58476D1CE4E5B9ull;
                h ^= h >> 27;
                h *= 0x94D049BB133111EBull;
                h ^= h >> 31;
                return static_cast<size_t>(h);
            }
        };

        // 40-byte vertex: Pos(12) + Normal(12) + UV0(8) + LmUv(8)
        struct HlodVertex
        {
            float Pos[3] = {};
            float Nrm[3] = { 0.0f, 1.0f, 0.0f };
            float Uv0[2] = {};
            float LmUv[2] = {};
        };
        static_assert(sizeof(HlodVertex) == 40u);

        struct HlodMatBucket
        {
            uint16_t MaterialIdx = 0u;
            uint16_t ExtraFlags = 0u;
            double TotalSurfaceArea = 0.0;
            std::vector<HlodVertex> Vertices;
            std::vector<uint32_t> Indices;
        };

        struct DrawEntry
        {
            uint32_t FlatDrawIdx = 0u;
            uint32_t MatrixIdx = 0u;
            uint32_t RootNodeIdx = 0u;
            float WorldMin[3] = {};
            float WorldMax[3] = {};
        };

        using ReadGroupBlobFn = std::function<bool(uint32_t groupId, std::vector<uint8_t>& outBlob)>;
        using EmitProxyGroupFn = std::function<bool(uint32_t groupId, uint32_t baseGroupIndex, GroupPackage&& pkg)>;

        std::vector<Matrix4> ComputeSceneWorldMatrices(const std::vector<GraphNode>& graph)
        {
            std::vector<Matrix4> worldMats(graph.size(), Matrix4(kIdentity));
            std::vector<Matrix4> stack;
            Matrix4 parent(kIdentity);
            for (size_t i = 0; i < graph.size(); ++i)
            {
                const GraphNode& node = graph[i];
                const Matrix4 xform = node.skeletonRoot ? node.xform : (parent * node.xform);
                if (node.matrixIdx < worldMats.size())
                    worldMats[node.matrixIdx] = xform;
                if (node.hasChildren)
                {
                    if (node.hasSibling)
                        stack.push_back(parent);
                    parent = xform;
                }
                else if (!node.hasSibling)
                {
                    if (!stack.empty())
                    {
                        parent = stack.back();
                        stack.pop_back();
                    }
                    else
                    {
                        parent = Matrix4(kIdentity);
                    }
                }
            }
            return worldMats;
        }

        void CollectCoarseLeafGroups(
            const std::vector<HierarchyNode>& nodes,
            uint32_t rootNodeIdx,
            std::vector<uint32_t>& outGroups)
        {
            if (rootNodeIdx >= nodes.size())
                return;
            std::vector<uint32_t> stack;
            stack.push_back(rootNodeIdx);
            std::vector<uint32_t> allLeafGroups;
            while (!stack.empty())
            {
                const uint32_t idx = stack.back();
                stack.pop_back();
                if (idx >= nodes.size())
                    continue;
                const HierarchyNode& n = nodes[idx];
                if (n.Internal.IsGroup == 0u)
                {
                    const uint32_t start = n.Internal.ChildStartIndex;
                    const uint32_t count = n.Internal.ChildCount;
                    for (uint32_t ci = 0u; ci < count; ++ci)
                    {
                        if (start + ci < nodes.size())
                            stack.push_back(start + ci);
                    }
                }
                else
                {
                    allLeafGroups.push_back(n.Leaf.GroupIndex);
                    if (std::bit_cast<uint32_t>(n.MaxParrentError) == 0x7f800000u)
                        outGroups.push_back(n.Leaf.GroupIndex);
                }
            }
            if (outGroups.empty())
                outGroups = std::move(allLeafGroups);
        }

        bool WriteHlodSidecarJson(const std::wstring& path, const std::vector<HlodClusterRecord>& clusters)
        {
            nlohmann::json root;
            root["version"] = kHlodSidecarVersion;
            nlohmann::json jClusters = nlohmann::json::array();
            for (const HlodClusterRecord& c : clusters)
            {
                nlohmann::json jc;
                jc["id"] = c.Id;
                jc["bboxMin"] = { c.BBoxMin[0], c.BBoxMin[1], c.BBoxMin[2] };
                jc["bboxMax"] = { c.BBoxMax[0], c.BBoxMax[1], c.BBoxMax[2] };
                jc["switchDistance"] = c.SwitchDistance;
                jc["hysteresis"] = c.Hysteresis;
                jc["sourceMaterialCount"] = c.SourceMaterialCount;
                jc["geometryCoverage"] = c.GeometryCoverage;
                jc["proxyDrawIndices"] = c.ProxyDrawIndices;
                jc["childDrawIndices"] = c.ChildDrawIndices;
                jClusters.push_back(std::move(jc));
            }
            root["clusters"] = std::move(jClusters);

            std::ofstream ofs(path, std::ios::out | std::ios::trunc);
            if (!ofs.is_open())
                return false;
            ofs << root.dump(2);
            return ofs.good();
        }

        double ComputeTriangleArea(const float p0[3], const float p1[3], const float p2[3])
        {
            const double e1x = static_cast<double>(p1[0]) - static_cast<double>(p0[0]);
            const double e1y = static_cast<double>(p1[1]) - static_cast<double>(p0[1]);
            const double e1z = static_cast<double>(p1[2]) - static_cast<double>(p0[2]);
            const double e2x = static_cast<double>(p2[0]) - static_cast<double>(p0[0]);
            const double e2y = static_cast<double>(p2[1]) - static_cast<double>(p0[1]);
            const double e2z = static_cast<double>(p2[2]) - static_cast<double>(p0[2]);
            const double cx = e1y * e2z - e1z * e2y;
            const double cy = e1z * e2x - e1x * e2z;
            const double cz = e1x * e2y - e1y * e2x;
            return 0.5 * std::sqrt(cx * cx + cy * cy + cz * cz);
        }

        bool BuildSpatialHlodClustersInternal(
            ModelData& modelData,
            const std::unordered_set<uint32_t>& dynamicNodeIndices,
            const ToasterCookOptions& cookOpts,
            const ReadGroupBlobFn& readGroupBlob,
            const EmitProxyGroupFn& emitProxyGroup,
            HlodBuildStats& outStats)
        {
            outStats = {};
            if (cookOpts.OutputHlodSidecarPath.empty())
                return true;
            if (modelData.m_Meshes.empty() || modelData.m_Nodes.empty())
                return true;

            const float cellSize = std::max(cookOpts.HlodClusterCellSize, 8.0f);
            const uint32_t targetClusterTris = std::max(cookOpts.HlodTargetClusterTris, 512u);
            const float switchDist = std::max(cookOpts.HlodSwitchDistance, 10.0f);
            const float hysteresis = std::clamp(cookOpts.HlodHysteresis, 0.5f, 0.99f);
            const float maxSloppyErrM = std::max(cookOpts.HlodMaxSloppyErrorMeters, 0.01f);

            const std::vector<Matrix4> worldMats = ComputeSceneWorldMatrices(modelData.m_SceneGraph);
            std::unordered_map<CellKey, std::vector<DrawEntry>, CellKeyHash> cells;

            uint32_t flatDrawIdx = 0u;
            for (const Mesh* mesh : modelData.m_Meshes)
            {
                if (!mesh)
                    continue;
                const bool isDyn = (dynamicNodeIndices.count(mesh->matrixIdx) != 0u);
                const Matrix4 worldM = (mesh->matrixIdx < worldMats.size()) ? worldMats[mesh->matrixIdx] : Matrix4(kIdentity);
                for (uint32_t d = 0u; d < mesh->numDraws; ++d, ++flatDrawIdx)
                {
                    if (isDyn)
                        continue;
                    const Mesh::Draw& draw = mesh->draw[d];
                    DrawEntry entry;
                    entry.FlatDrawIdx = flatDrawIdx;
                    entry.MatrixIdx = mesh->matrixIdx;
                    entry.RootNodeIdx = draw.rootNodeIndex;
                    entry.WorldMin[0] = entry.WorldMin[1] = entry.WorldMin[2] = std::numeric_limits<float>::max();
                    entry.WorldMax[0] = entry.WorldMax[1] = entry.WorldMax[2] = std::numeric_limits<float>::lowest();
                    for (int c = 0; c < 8; ++c)
                    {
                        const Vector3 corner(
                            (c & 1) ? draw.boundingBoxMax[0] : draw.boundingBoxMin[0],
                            (c & 2) ? draw.boundingBoxMax[1] : draw.boundingBoxMin[1],
                            (c & 4) ? draw.boundingBoxMax[2] : draw.boundingBoxMin[2]);
                        const Vector3 w = Vector3(worldM * corner);
                        entry.WorldMin[0] = std::min(entry.WorldMin[0], static_cast<float>(w.GetX()));
                        entry.WorldMin[1] = std::min(entry.WorldMin[1], static_cast<float>(w.GetY()));
                        entry.WorldMin[2] = std::min(entry.WorldMin[2], static_cast<float>(w.GetZ()));
                        entry.WorldMax[0] = std::max(entry.WorldMax[0], static_cast<float>(w.GetX()));
                        entry.WorldMax[1] = std::max(entry.WorldMax[1], static_cast<float>(w.GetY()));
                        entry.WorldMax[2] = std::max(entry.WorldMax[2], static_cast<float>(w.GetZ()));
                    }
                    const float dx = entry.WorldMax[0] - entry.WorldMin[0];
                    const float dy = entry.WorldMax[1] - entry.WorldMin[1];
                    const float dz = entry.WorldMax[2] - entry.WorldMin[2];
                    const float diag = std::sqrt(dx * dx + dy * dy + dz * dz);
                    if (diag > cellSize * 2.5f)
                        continue; // Huge landmarks stay independent.

                    const float cx = 0.5f * (entry.WorldMin[0] + entry.WorldMax[0]);
                    const float cz = 0.5f * (entry.WorldMin[2] + entry.WorldMax[2]);
                    CellKey ck{ static_cast<int32_t>(std::floor(cx / cellSize)), static_cast<int32_t>(std::floor(cz / cellSize)) };
                    cells[ck].push_back(entry);
                }
            }

            std::vector<std::pair<CellKey, std::vector<DrawEntry>>> activeCells;
            for (auto& kv : cells)
            {
                if (kv.second.size() >= 4u)
                    activeCells.emplace_back(kv.first, std::move(kv.second));
            }
            cells.clear();
            std::sort(activeCells.begin(), activeCells.end(), [](const auto& a, const auto& b) {
                return (a.first.X != b.first.X) ? (a.first.X < b.first.X) : (a.first.Z < b.first.Z);
            });

            if (activeCells.empty())
            {
                Utility::Printf("[HlodBuilder] No eligible spatial cells (>=4 draws) for HLOD.\n");
                return true;
            }

            std::vector<HlodClusterRecord> records;
            std::vector<uint8_t> groupBlob;
            uint32_t nextFlatDrawIdx = flatDrawIdx;

            for (size_t cellIdx = 0; cellIdx < activeCells.size(); ++cellIdx)
            {
                const auto& draws = activeCells[cellIdx].second;
                float cMin[3] = { std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max() };
                float cMax[3] = { std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest() };
                for (const DrawEntry& e : draws)
                {
                    for (int k = 0; k < 3; ++k)
                    {
                        cMin[k] = std::min(cMin[k], e.WorldMin[k]);
                        cMax[k] = std::max(cMax[k], e.WorldMax[k]);
                    }
                }
                const Vector3 clusterCenter(
                    0.5f * (cMin[0] + cMax[0]),
                    0.5f * (cMin[1] + cMax[1]),
                    0.5f * (cMin[2] + cMax[2]));

                std::unordered_map<uint16_t, HlodMatBucket> rawBuckets;
                std::vector<uint32_t> childDrawIds;
                childDrawIds.reserve(draws.size());
                uint64_t totalClusterTris = 0u;

                for (const DrawEntry& e : draws)
                {
                    std::vector<uint32_t> leafGroups;
                    CollectCoarseLeafGroups(modelData.m_Nodes, e.RootNodeIdx, leafGroups);
                    if (leafGroups.empty())
                        continue;

                    const Matrix4 worldM = (e.MatrixIdx < worldMats.size()) ? worldMats[e.MatrixIdx] : Matrix4(kIdentity);
                    const Matrix3 m3 = worldM.Get3x3();
                    const float det = static_cast<float>(Dot(m3.GetX(), Cross(m3.GetY(), m3.GetZ())));
                    const bool flipWinding = (det < 0.0f);
                    const Matrix3 nrmM = InverseTranspose(m3);
                    const Vector3 relT = Vector3(worldM.GetW()) - clusterCenter;

                    bool drawContributed = false;
                    for (uint32_t gid : leafGroups)
                    {
                        if (!readGroupBlob(gid, groupBlob) || groupBlob.size() < sizeof(GroupHeader))
                            continue;

                        GroupHeader gHdr = {};
                        std::memcpy(&gHdr, groupBlob.data(), sizeof(GroupHeader));
                        const uint32_t groupBytes = static_cast<uint32_t>(groupBlob.size());
                        if (sizeof(GroupHeader) + static_cast<uint64_t>(gHdr.MeshletCount) * sizeof(MeshletHeader) > groupBytes)
                            continue;

                        for (uint32_t mi = 0u; mi < gHdr.MeshletCount; ++mi)
                        {
                            MeshletHeader mh = {};
                            std::memcpy(&mh, groupBlob.data() + sizeof(GroupHeader) + mi * sizeof(MeshletHeader), sizeof(MeshletHeader));
                            if ((mh.PSOFlags & (PSOFlags::kAlphaBlend | PSOFlags::kHasSkin)) != 0u)
                                continue;

                            const uint32_t vCount = static_cast<uint32_t>(mh.VertexCountMinusOne) + 1u;
                            const uint32_t tCount = static_cast<uint32_t>(mh.TriangleCountMinusOne) + 1u;
                            if (vCount == 0u || vCount > MESHLET_MAX_VERTICES || tCount == 0u || tCount > MESHLET_MAX_TRIANGLES)
                                continue;
                            if (mh.PositionOffset + kCompressed1HeaderBytes > groupBytes ||
                                mh.AttributeOffset > groupBytes ||
                                mh.TriangleOffset + tCount * 3u > groupBytes)
                                continue;

                            const Compressed1HeaderCPU posHdr = ParseCompressed1Header(groupBlob.data() + mh.PositionOffset);
                            float localPos[MESHLET_MAX_VERTICES][3] = {};
                            for (uint32_t vi = 0u; vi < vCount; ++vi)
                                DecodeCompressed1Position(groupBlob.data() + mh.PositionOffset, groupBytes - mh.PositionOffset, posHdr, vi, localPos[vi]);

                            uint32_t cursor = mh.AttributeOffset;
                            float localUv0[MESHLET_MAX_VERTICES][2] = {};
                            if ((mh.PSOFlags & PSOFlags::kHasUV0) != 0u && cursor + kCompressedUvHeaderBytes <= groupBytes)
                            {
                                const CompressedUvHeaderCPU uvHdr = ParseCompressedUvHeader(groupBlob.data() + cursor);
                                for (uint32_t vi = 0u; vi < vCount; ++vi)
                                    DecodeCompressedUv(groupBlob.data() + cursor, groupBytes - cursor, uvHdr, vi, localUv0[vi]);
                                cursor += GetCompressedUvBlockAlignedBytes(vCount, uvHdr.strideBits);
                            }
                            if ((mh.PSOFlags & PSOFlags::kHasUV1) != 0u && cursor + kCompressedUvHeaderBytes <= groupBytes)
                            {
                                const CompressedUvHeaderCPU uv1Hdr = ParseCompressedUvHeader(groupBlob.data() + cursor);
                                cursor += GetCompressedUvBlockAlignedBytes(vCount, uv1Hdr.strideBits);
                            }
                            float localLmUv[MESHLET_MAX_VERTICES][2] = {};
                            if ((mh.PSOFlags & PSOFlags::kHasLmUv) != 0u && cursor + kCompressedUvHeaderBytes <= groupBytes)
                            {
                                const CompressedUvHeaderCPU lmHdr = ParseCompressedUvHeader(groupBlob.data() + cursor);
                                for (uint32_t vi = 0u; vi < vCount; ++vi)
                                    DecodeCompressedUv(groupBlob.data() + cursor, groupBytes - cursor, lmHdr, vi, localLmUv[vi]);
                                cursor += GetCompressedUvBlockAlignedBytes(vCount, lmHdr.strideBits);
                            }

                            float localNrm[MESHLET_MAX_VERTICES][3] = {};
                            if ((mh.PSOFlags & PSOFlags::kHasNormal) != 0u && cursor < groupBytes)
                            {
                                if ((mh.PSOFlags & PSOFlags::kHasTangent) != 0u && cursor + vCount * 4u <= groupBytes)
                                {
                                    float unusedTan[4];
                                    for (uint32_t vi = 0u; vi < vCount; ++vi)
                                    {
                                        uint32_t packed = 0u;
                                        std::memcpy(&packed, groupBlob.data() + cursor + vi * 4u, 4u);
                                        DecodeNormalTangent32(packed, localNrm[vi], unusedTan);
                                    }
                                }
                                else
                                {
                                    for (uint32_t vi = 0u; vi < vCount; ++vi)
                                        DecodeOct21NormalFromStream(groupBlob.data() + cursor, groupBytes - cursor, vi, localNrm[vi]);
                                }
                            }
                            else
                            {
                                for (uint32_t vi = 0u; vi < vCount; ++vi)
                                {
                                    localNrm[vi][0] = 0.0f; localNrm[vi][1] = 1.0f; localNrm[vi][2] = 0.0f;
                                }
                            }

                            HlodMatBucket& bucket = rawBuckets[mh.MaterialBufferIndex];
                            bucket.MaterialIdx = mh.MaterialBufferIndex;
                            bucket.ExtraFlags |= static_cast<uint16_t>(mh.PSOFlags & (PSOFlags::kTwoSided | PSOFlags::kAlphaTest));

                            const uint32_t baseV = static_cast<uint32_t>(bucket.Vertices.size());
                            bucket.Vertices.resize(baseV + vCount);
                            for (uint32_t vi = 0u; vi < vCount; ++vi)
                            {
                                HlodVertex& dstV = bucket.Vertices[baseV + vi];
                                const Vector3 wp = m3 * Vector3(localPos[vi][0], localPos[vi][1], localPos[vi][2]) + relT;
                                dstV.Pos[0] = static_cast<float>(wp.GetX());
                                dstV.Pos[1] = static_cast<float>(wp.GetY());
                                dstV.Pos[2] = static_cast<float>(wp.GetZ());

                                const Vector3 wn = Normalize(nrmM * Vector3(localNrm[vi][0], localNrm[vi][1], localNrm[vi][2]));
                                dstV.Nrm[0] = static_cast<float>(wn.GetX());
                                dstV.Nrm[1] = static_cast<float>(wn.GetY());
                                dstV.Nrm[2] = static_cast<float>(wn.GetZ());

                                dstV.Uv0[0] = localUv0[vi][0];
                                dstV.Uv0[1] = localUv0[vi][1];
                                dstV.LmUv[0] = localLmUv[vi][0];
                                dstV.LmUv[1] = localLmUv[vi][1];
                            }

                            const uint8_t* triPtr = groupBlob.data() + mh.TriangleOffset;
                            const size_t oldI = bucket.Indices.size();
                            bucket.Indices.resize(oldI + tCount * 3u);
                            for (uint32_t ti = 0u; ti < tCount; ++ti)
                            {
                                const uint32_t i0 = baseV + triPtr[ti * 3u + 0u];
                                const uint32_t i1 = baseV + triPtr[ti * 3u + 1u];
                                const uint32_t i2 = baseV + triPtr[ti * 3u + 2u];
                                bucket.Indices[oldI + ti * 3u + 0u] = i0;
                                bucket.Indices[oldI + ti * 3u + 1u] = flipWinding ? i2 : i1;
                                bucket.Indices[oldI + ti * 3u + 2u] = flipWinding ? i1 : i2;
                                bucket.TotalSurfaceArea += ComputeTriangleArea(
                                    bucket.Vertices[i0].Pos,
                                    bucket.Vertices[i1].Pos,
                                    bucket.Vertices[i2].Pos);
                            }
                            totalClusterTris += tCount;
                            drawContributed = true;
                        }
                    }
                    if (drawContributed)
                        childDrawIds.push_back(e.FlatDrawIdx);
                }

                if (childDrawIds.size() < 4u || totalClusterTris < 1500u || rawBuckets.empty())
                    continue;

                // Sort material buckets by world-space surface area descending so walls, roofs,
                // and domes always win over small high-poly trim ornaments.
                std::vector<HlodMatBucket*> orderedBuckets;
                orderedBuckets.reserve(rawBuckets.size());
                for (auto& kv : rawBuckets)
                {
                    if (kv.second.Indices.size() >= 3u)
                        orderedBuckets.push_back(&kv.second);
                }
                if (orderedBuckets.empty())
                    continue;

                const uint32_t sourceMaterialCount = static_cast<uint32_t>(orderedBuckets.size());
                std::sort(orderedBuckets.begin(), orderedBuckets.end(), [](const HlodMatBucket* a, const HlodMatBucket* b) {
                    if (std::fabs(a->TotalSurfaceArea - b->TotalSurfaceArea) > 1e-6)
                        return a->TotalSurfaceArea > b->TotalSurfaceArea;
                    return a->Indices.size() > b->Indices.size();
                });

                // 100% geometry coverage: fold materials beyond Top-12 into the dominant opaque
                // bucket instead of discarding them, preventing missing palace walls/domes.
                if (orderedBuckets.size() > kMaxDominantMaterials)
                {
                    HlodMatBucket* fallbackBucket = orderedBuckets[0];
                    for (size_t bi = 0; bi < kMaxDominantMaterials; ++bi)
                    {
                        if ((orderedBuckets[bi]->ExtraFlags & (PSOFlags::kAlphaTest | PSOFlags::kAlphaBlend)) == 0u)
                        {
                            fallbackBucket = orderedBuckets[bi];
                            break;
                        }
                    }
                    for (size_t bi = kMaxDominantMaterials; bi < orderedBuckets.size(); ++bi)
                    {
                        HlodMatBucket* src = orderedBuckets[bi];
                        const uint32_t baseV = static_cast<uint32_t>(fallbackBucket->Vertices.size());
                        fallbackBucket->Vertices.insert(fallbackBucket->Vertices.end(), src->Vertices.begin(), src->Vertices.end());
                        const size_t oldI = fallbackBucket->Indices.size();
                        fallbackBucket->Indices.resize(oldI + src->Indices.size());
                        for (size_t ii = 0; ii < src->Indices.size(); ++ii)
                            fallbackBucket->Indices[oldI + ii] = baseV + src->Indices[ii];
                        fallbackBucket->TotalSurfaceArea += src->TotalSurfaceArea;
                    }
                    orderedBuckets.resize(kMaxDominantMaterials);
                }

                // Hybrid area-triangle budget allocation keeps both wide flat architecture and silhouettes.
                double totalWeight = 0.0;
                for (const HlodMatBucket* b : orderedBuckets)
                {
                    const double bTris = static_cast<double>(b->Indices.size() / 3u);
                    totalWeight += std::sqrt(std::max(b->TotalSurfaceArea, 1e-4) * bTris);
                }
                if (totalWeight <= 0.0)
                    continue;

                struct ProxyDrawInfo
                {
                    uint32_t RootNodeIndex = 0u;
                    AxisAlignedBox BBox;
                };
                std::vector<ProxyDrawInfo> proxyDraws;
                uint64_t clusterProxyTris = 0u;

                for (HlodMatBucket* b : orderedBuckets)
                {
                    const uint32_t bTris = static_cast<uint32_t>(b->Indices.size() / 3u);
                    const double w = std::sqrt(std::max(b->TotalSurfaceArea, 1e-4) * static_cast<double>(bTris));
                    const uint32_t minBucketTris = std::min<uint32_t>(bTris, 128u);
                    const uint32_t bucketTargetTris = std::max<uint32_t>(
                        minBucketTris,
                        static_cast<uint32_t>((w / totalWeight) * static_cast<double>(targetClusterTris)));
                    const uint32_t targetIdx = std::min<uint32_t>(static_cast<uint32_t>(b->Indices.size()), bucketTargetTris * 3u);

                    std::vector<uint32_t> simpIdx(b->Indices.size());
                    float errOut = 0.0f;
                    size_t finalIdxCount = b->Indices.size();
                    if (bTris > bucketTargetTris)
                    {
                        finalIdxCount = meshopt_simplify(
                            simpIdx.data(),
                            b->Indices.data(),
                            b->Indices.size(),
                            &b->Vertices[0].Pos[0],
                            b->Vertices.size(),
                            sizeof(HlodVertex),
                            targetIdx,
                            0.08f,
                            0u,
                            &errOut);
                        if (finalIdxCount > static_cast<size_t>(targetIdx) * 2u)
                        {
                            float sloppyErr = 0.0f;
                            const size_t sloppyCount = meshopt_simplifySloppy(
                                simpIdx.data(),
                                b->Indices.data(),
                                b->Indices.size(),
                                &b->Vertices[0].Pos[0],
                                b->Vertices.size(),
                                sizeof(HlodVertex),
                                nullptr,
                                targetIdx,
                                std::clamp(maxSloppyErrM / std::max(cellSize * 0.5f, 1.0f), 0.005f, 0.06f),
                                &sloppyErr);
                            if (sloppyCount >= 3u)
                                finalIdxCount = sloppyCount;
                        }
                        if (finalIdxCount >= 3u)
                            simpIdx.resize(finalIdxCount);
                        else
                            simpIdx = b->Indices;
                    }
                    else
                    {
                        simpIdx = b->Indices;
                    }

                    // Compact referenced vertices & compute local AABB.
                    std::vector<uint32_t> remap(b->Vertices.size(), UINT32_MAX);
                    std::vector<HlodVertex> compVerts;
                    compVerts.reserve(b->Vertices.size());
                    AxisAlignedBox bucketBox(kZero);
                    for (uint32_t& idx : simpIdx)
                    {
                        if (idx >= b->Vertices.size())
                        {
                            idx = 0u;
                            continue;
                        }
                        if (remap[idx] == UINT32_MAX)
                        {
                            remap[idx] = static_cast<uint32_t>(compVerts.size());
                            const HlodVertex& v = b->Vertices[idx];
                            compVerts.push_back(v);
                            bucketBox.AddPoint(Vector3(v.Pos[0], v.Pos[1], v.Pos[2]));
                        }
                        idx = remap[idx];
                    }
                    if (compVerts.empty() || simpIdx.size() < 3u)
                        continue;

                    const uint16_t psoFlags = static_cast<uint16_t>(
                        PSOFlags::kHasPosition | PSOFlags::kHasNormal | PSOFlags::kHasUV0 | PSOFlags::kHasLmUv | b->ExtraFlags);

                    MeshletBuildArgs buildArgs = {};
                    buildArgs.meshBufferIndex = 0;
                    buildArgs.materialBufferIndex = b->MaterialIdx;
                    buildArgs.psoFlags = psoFlags;
                    buildArgs.baseGroupIndex = 0;
                    buildArgs.baseNodeIndex = 0;
                    buildArgs.vertexStride = sizeof(HlodVertex);
                    buildArgs.vertexCount = static_cast<uint32_t>(compVerts.size());
                    buildArgs.VBData = reinterpret_cast<unsigned char*>(compVerts.data());
                    buildArgs.IBData = reinterpret_cast<unsigned char*>(simpIdx.data());
                    buildArgs.indexCount = static_cast<uint32_t>(simpIdx.size());
                    // Flat single-level root-pinned meshlets: never collapse further or stall on streaming.
                    buildArgs.settings.MaxLodLevels = 1u;

                    MeshletBuildProducts products = MeshletBuilder::Build(buildArgs);
                    if (products.Groups.empty() || products.Hierarchy.empty())
                        continue;

                    const uint32_t baseGroupIndex = static_cast<uint32_t>(modelData.m_GroupInfos.size());
                    const uint32_t baseNodeIndex = static_cast<uint32_t>(modelData.m_Nodes.size());

                    for (auto& group : products.Groups)
                    {
                        GroupMetadata meta = group.Metadata;
                        meta.PageIndex = UINT32_MAX;
                        meta.OffsetInPage = 0;
                        modelData.m_GroupInfos.push_back(meta);
                        const uint32_t newGroupId = static_cast<uint32_t>(modelData.m_GroupInfos.size() - 1u);
                        if (!emitProxyGroup(newGroupId, baseGroupIndex, std::move(group)))
                            return false;
                    }
                    for (auto& node : products.Hierarchy)
                    {
                        if (node.Internal.IsGroup == 0)
                            node.Internal.ChildStartIndex += baseNodeIndex;
                        else
                            node.Leaf.GroupIndex += baseGroupIndex;
                    }
                    modelData.m_Nodes.insert(modelData.m_Nodes.end(), products.Hierarchy.begin(), products.Hierarchy.end());

                    proxyDraws.push_back({ baseNodeIndex, bucketBox });
                    clusterProxyTris += simpIdx.size() / 3u;
                }

                if (proxyDraws.empty())
                    continue;
                if (modelData.m_SceneGraph.size() > UINT16_MAX)
                {
                    Utility::Printf("[HlodBuilder] Warning: scene graph reached 16-bit matrixIdx limit.\n");
                    break;
                }

                const uint32_t proxyNodeIdx = AppendRootLeafGraphNode(modelData.m_SceneGraph, clusterCenter);
                const size_t meshSize = sizeof(Mesh) + sizeof(Mesh::Draw) * (proxyDraws.size() - 1u);
                Mesh* proxyMesh = static_cast<Mesh*>(std::malloc(meshSize));
                proxyMesh->numDraws = static_cast<uint32_t>(proxyDraws.size());
                proxyMesh->matrixIdx = static_cast<uint16_t>(proxyNodeIdx);
                proxyMesh->padding = 0u;
                for (size_t d = 0; d < proxyDraws.size(); ++d)
                {
                    proxyMesh->draw[d].rootNodeIndex = proxyDraws[d].RootNodeIndex;
                    proxyMesh->draw[d].boundingBoxMin[0] = static_cast<float>(proxyDraws[d].BBox.GetMin().GetX());
                    proxyMesh->draw[d].boundingBoxMin[1] = static_cast<float>(proxyDraws[d].BBox.GetMin().GetY());
                    proxyMesh->draw[d].boundingBoxMin[2] = static_cast<float>(proxyDraws[d].BBox.GetMin().GetZ());
                    proxyMesh->draw[d].boundingBoxMax[0] = static_cast<float>(proxyDraws[d].BBox.GetMax().GetX());
                    proxyMesh->draw[d].boundingBoxMax[1] = static_cast<float>(proxyDraws[d].BBox.GetMax().GetY());
                    proxyMesh->draw[d].boundingBoxMax[2] = static_cast<float>(proxyDraws[d].BBox.GetMax().GetZ());
                }
                modelData.m_Meshes.push_back(proxyMesh);

                HlodClusterRecord rec;
                rec.Id = static_cast<uint32_t>(records.size());
                std::memcpy(rec.BBoxMin, cMin, sizeof(cMin));
                std::memcpy(rec.BBoxMax, cMax, sizeof(cMax));
                rec.SwitchDistance = switchDist;
                rec.Hysteresis = hysteresis;
                rec.SourceMaterialCount = sourceMaterialCount;
                rec.GeometryCoverage = 1.0f;
                rec.ChildDrawIndices = std::move(childDrawIds);
                rec.ProxyDrawIndices.reserve(proxyDraws.size());
                for (size_t d = 0; d < proxyDraws.size(); ++d)
                    rec.ProxyDrawIndices.push_back(nextFlatDrawIdx++);

                outStats.ClustersBuilt++;
                outStats.CoveredChildDraws += static_cast<uint32_t>(rec.ChildDrawIndices.size());
                outStats.ProxyDrawsAppended += static_cast<uint32_t>(rec.ProxyDrawIndices.size());
                outStats.SimplifiedProxyTris += clusterProxyTris;
                records.push_back(std::move(rec));

                if ((cellIdx + 1u) % std::max<size_t>(1, activeCells.size() / 8) == 0 || cellIdx + 1u == activeCells.size())
                {
                    Utility::Printf(
                        "[HlodBuilder v2] Progress: %zu/%zu cells (clusters=%u, proxyDraws=%u, proxyTris=%llu)\n",
                        cellIdx + 1u, activeCells.size(), outStats.ClustersBuilt, outStats.ProxyDrawsAppended,
                        static_cast<unsigned long long>(outStats.SimplifiedProxyTris));
                }
            }

            if (!records.empty())
            {
                if (!WriteHlodSidecarJson(cookOpts.OutputHlodSidecarPath, records))
                {
                    Utility::Printf(L"[HlodBuilder v2] Failed to write HLOD sidecar: %ls\n", cookOpts.OutputHlodSidecarPath.c_str());
                    return false;
                }
                Utility::Printf(
                    L"[HlodBuilder v2] Built %u clusters (100%% coverage, flat root-pinned) covering %u child draws -> %u proxy draws (%llu tris) -> %ls\n",
                    outStats.ClustersBuilt, outStats.CoveredChildDraws, outStats.ProxyDrawsAppended,
                    static_cast<unsigned long long>(outStats.SimplifiedProxyTris),
                    cookOpts.OutputHlodSidecarPath.c_str());
            }
            else
            {
                Utility::Printf("[HlodBuilder v2] No HLOD clusters emitted (insufficient coarse geometry per cell).\n");
            }
            return true;
        }

        // Win32 64-bit file I/O helpers for >4 GB .mini caches.
        bool ReadExactAt(HANDLE hFile, uint64_t offset, void* dst, uint64_t byteCount)
        {
            LARGE_INTEGER li;
            li.QuadPart = static_cast<LONGLONG>(offset);
            if (!SetFilePointerEx(hFile, li, nullptr, FILE_BEGIN))
                return false;
            uint8_t* cursor = static_cast<uint8_t*>(dst);
            uint64_t remaining = byteCount;
            while (remaining > 0)
            {
                const DWORD chunk = static_cast<DWORD>(std::min<uint64_t>(remaining, 64ull * 1024ull * 1024ull));
                DWORD readBytes = 0;
                if (!ReadFile(hFile, cursor, chunk, &readBytes, nullptr) || readBytes == 0)
                    return false;
                cursor += readBytes;
                remaining -= readBytes;
            }
            return true;
        }

        bool WriteExact(HANDLE hFile, const void* src, uint64_t byteCount)
        {
            const uint8_t* cursor = static_cast<const uint8_t*>(src);
            uint64_t remaining = byteCount;
            while (remaining > 0)
            {
                const DWORD chunk = static_cast<DWORD>(std::min<uint64_t>(remaining, 64ull * 1024ull * 1024ull));
                DWORD writtenBytes = 0;
                if (!WriteFile(hFile, cursor, chunk, &writtenBytes, nullptr) || writtenBytes == 0)
                    return false;
                cursor += writtenBytes;
                remaining -= writtenBytes;
            }
            return true;
        }

        bool CopyFileRangeStream(
            HANDLE srcFile,
            uint64_t srcOffset,
            HANDLE dstFile,
            uint64_t byteCount,
            std::vector<uint8_t>& scratch,
            const char* label)
        {
            if (byteCount == 0)
                return true;
            LARGE_INTEGER li;
            li.QuadPart = static_cast<LONGLONG>(srcOffset);
            if (!SetFilePointerEx(srcFile, li, nullptr, FILE_BEGIN))
                return false;

            uint64_t copied = 0;
            int lastPercent = -1;
            while (copied < byteCount)
            {
                const DWORD toRead = static_cast<DWORD>(std::min<uint64_t>(byteCount - copied, scratch.size()));
                DWORD readBytes = 0;
                if (!ReadFile(srcFile, scratch.data(), toRead, &readBytes, nullptr) || readBytes == 0)
                    return false;
                if (!WriteExact(dstFile, scratch.data(), readBytes))
                    return false;
                copied += readBytes;
                if (label != nullptr && byteCount >= (128ull << 20))
                {
                    const int pct = static_cast<int>((copied * 100ull) / byteCount);
                    if (pct >= lastPercent + 10 || copied == byteCount)
                    {
                        lastPercent = pct;
                        Utility::Printf("[cook-hlod] %s: %d%% (%llu/%llu MiB)\n",
                            label, pct,
                            static_cast<unsigned long long>(copied >> 20),
                            static_cast<unsigned long long>(byteCount >> 20));
                    }
                }
            }
            return true;
        }

        bool ReadSequentialChunk(HANDLE hFile, uint64_t& cursor, void* dst, uint64_t bytes)
        {
            if (bytes == 0)
                return true;
            if (!ReadExactAt(hFile, cursor, dst, bytes))
                return false;
            cursor += bytes;
            return true;
        }

        std::unordered_set<uint32_t> LoadPreviousProxyDrawIndices(const std::wstring& sidecarPath)
        {
            std::unordered_set<uint32_t> result;
            std::error_code ec;
            if (!std::filesystem::is_regular_file(sidecarPath, ec) || ec)
                return result;
            try
            {
                std::ifstream ifs(sidecarPath);
                if (!ifs.is_open())
                    return result;
                nlohmann::json root;
                ifs >> root;
                if (!root.is_object() || !root.contains("clusters") || !root["clusters"].is_array())
                    return result;
                for (const auto& jc : root["clusters"])
                {
                    if (jc.is_object() && jc.contains("proxyDrawIndices") && jc["proxyDrawIndices"].is_array())
                    {
                        for (const auto& idx : jc["proxyDrawIndices"])
                            result.insert(idx.get<uint32_t>());
                    }
                }
            }
            catch (...)
            {
                result.clear();
            }
            return result;
        }

        void StripTrailingOldProxyMeshes(ModelData& modelData, const std::unordered_set<uint32_t>& oldProxyDraws)
        {
            if (oldProxyDraws.empty() || modelData.m_Meshes.empty())
                return;

            std::vector<uint32_t> drawStart(modelData.m_Meshes.size(), 0u);
            uint32_t cur = 0u;
            for (size_t i = 0; i < modelData.m_Meshes.size(); ++i)
            {
                drawStart[i] = cur;
                cur += modelData.m_Meshes[i] ? modelData.m_Meshes[i]->numDraws : 0u;
            }

            size_t firstProxyMesh = modelData.m_Meshes.size();
            for (size_t i = modelData.m_Meshes.size(); i-- > 0u; )
            {
                const Mesh* m = modelData.m_Meshes[i];
                if (!m || m->numDraws == 0u)
                    break;
                bool allProxy = true;
                for (uint32_t d = 0u; d < m->numDraws; ++d)
                {
                    if (oldProxyDraws.count(drawStart[i] + d) == 0u)
                    {
                        allProxy = false;
                        break;
                    }
                }
                if (!allProxy)
                    break;
                firstProxyMesh = i;
            }

            if (firstProxyMesh < modelData.m_Meshes.size())
            {
                const size_t removed = modelData.m_Meshes.size() - firstProxyMesh;
                for (size_t i = firstProxyMesh; i < modelData.m_Meshes.size(); ++i)
                    std::free(modelData.m_Meshes[i]);
                modelData.m_Meshes.erase(modelData.m_Meshes.begin() + static_cast<ptrdiff_t>(firstProxyMesh), modelData.m_Meshes.end());
                Utility::Printf("[cook-hlod] Stripped %zu previous HLOD proxy meshes (%zu old proxy draws).\n",
                    removed, oldProxyDraws.size());
            }
        }
    }

    bool BuildAndAppendSpatialHlod(
        ModelData& modelData,
        const std::unordered_set<uint32_t>& dynamicNodeIndices,
        GlobalStreamingContext& streamCtx,
        const ToasterCookOptions& cookOpts,
        HlodBuildStats& outStats)
    {
        outStats = {};
        if (!cookOpts.BuildHlod || cookOpts.OutputHlodSidecarPath.empty())
            return true;
        if (modelData.m_Meshes.empty() || modelData.m_Nodes.empty() || streamCtx.TempDirectory.empty())
            return true;

        std::vector<uint32_t> groupToJob(modelData.m_GroupInfos.size(), UINT32_MAX);
        for (size_t j = 0; j < streamCtx.PendingWrites.size(); ++j)
        {
            const uint32_t gid = streamCtx.PendingWrites[j].GroupId;
            if (gid < groupToJob.size())
                groupToJob[gid] = static_cast<uint32_t>(j);
        }

        const std::filesystem::path hlodTempPath = std::filesystem::path(streamCtx.TempDirectory) / L"NYX_HLOD.tmp";
        std::ofstream hlodFile(hlodTempPath, std::ios::out | std::ios::binary | std::ios::trunc);
        if (!hlodFile)
        {
            Utility::Printf("[HlodBuilder v2] Failed to create HLOD temp file.\n");
            return false;
        }
        uint64_t hlodFileCursor = 0u;
        bool wroteAnyBlob = false;

        std::ifstream cachedReader;
        std::wstring cachedPath;

        ReadGroupBlobFn readFn = [&](uint32_t gid, std::vector<uint8_t>& outBlob) -> bool {
            if (gid >= groupToJob.size() || groupToJob[gid] == UINT32_MAX)
                return false;
            const PendingGroupWrite& job = streamCtx.PendingWrites[groupToJob[gid]];
            if (job.SizeBytes < sizeof(GroupHeader))
                return false;
            if (cachedPath != job.TempSourcePath || !cachedReader.is_open())
            {
                cachedReader.close();
                cachedReader.open(job.TempSourcePath, std::ios::in | std::ios::binary);
                cachedPath = job.TempSourcePath;
            }
            if (!cachedReader.is_open())
                return false;
            outBlob.resize(static_cast<size_t>(job.SizeBytes));
            cachedReader.seekg(static_cast<std::streamoff>(job.SourceOffset), std::ios::beg);
            cachedReader.read(reinterpret_cast<char*>(outBlob.data()), static_cast<std::streamsize>(job.SizeBytes));
            return cachedReader.good();
        };

        EmitProxyGroupFn emitFn = [&](uint32_t newGroupId, uint32_t baseGroupIndex, GroupPackage&& pkg) -> bool {
            uint64_t tempOff = 0u;
            if (!pkg.Blob.empty())
            {
                tempOff = hlodFileCursor;
                hlodFile.write(reinterpret_cast<const char*>(pkg.Blob.data()), static_cast<std::streamsize>(pkg.Blob.size()));
                if (!hlodFile.good())
                    return false;
                hlodFileCursor += pkg.Blob.size();
                wroteAnyBlob = true;
            }
            PendingGroupWrite job{};
            job.GroupId = newGroupId;
            job.TempSourcePath = hlodTempPath.wstring();
            job.SourceOffset = tempOff;
            job.SizeBytes = pkg.Metadata.SizeBytes;
            job.BaseGroupIndexPatchValue = baseGroupIndex;
            streamCtx.PendingWrites.push_back(job);
            return true;
        };

        const bool ok = BuildSpatialHlodClustersInternal(
            modelData, dynamicNodeIndices, cookOpts, readFn, emitFn, outStats);

        cachedReader.close();
        hlodFile.close();
        if (wroteAnyBlob)
            streamCtx.TempFilesToClean.push_back(hlodTempPath.wstring());
        else
        {
            std::error_code ec;
            std::filesystem::remove(hlodTempPath, ec);
        }
        return ok;
    }

    bool RebuildSpatialHlodInExistingMini(
        const std::wstring& miniPath,
        const ToasterCookOptions& cookOpts,
        HlodBuildStats& outStats)
    {
        outStats = {};
        if (miniPath.empty())
            return false;

        const std::wstring sidecarPath = cookOpts.OutputHlodSidecarPath.empty()
            ? (Utility::RemoveExtension(miniPath) + L".nyxhlod")
            : cookOpts.OutputHlodSidecarPath;

        HANDLE hSrc = CreateFileW(
            miniPath.c_str(),
            GENERIC_READ,
            FILE_SHARE_READ,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
            nullptr);
        if (hSrc == INVALID_HANDLE_VALUE)
        {
            Utility::Printf(L"[cook-hlod] Failed to open .mini cache: %ls (Win32 error %lu)\n",
                miniPath.c_str(), GetLastError());
            return false;
        }

        auto closeSrc = [&]() {
            if (hSrc != INVALID_HANDLE_VALUE)
            {
                CloseHandle(hSrc);
                hSrc = INVALID_HANDLE_VALUE;
            }
        };

        FileHeader header{};
        uint64_t readCursor = 0u;
        if (!ReadSequentialChunk(hSrc, readCursor, &header, sizeof(FileHeader)))
        {
            Utility::Printf("[cook-hlod] Failed to read .mini FileHeader.\n");
            closeSrc();
            return false;
        }
        if (std::memcmp(header.id, "MINI", 4) != 0 ||
            header.version != CURRENT_MINI_FILE_VERSION ||
            header.pageSizeInBytes != kPageSizeInBytes ||
            header.geometryCompressionType != kGeometryCompressionLZ4)
        {
            Utility::Printf("[cook-hlod] Unsupported .mini header (version=%u, pageSize=%u, compression=%u).\n",
                header.version, header.pageSizeInBytes, header.geometryCompressionType);
            closeSrc();
            return false;
        }

        ModelData modelData;
        modelData.m_SceneGraph.resize(header.numNodes);
        if (!ReadSequentialChunk(hSrc, readCursor, modelData.m_SceneGraph.data(),
                static_cast<uint64_t>(header.numNodes) * sizeof(GraphNode)))
        {
            closeSrc();
            return false;
        }

        modelData.m_Meshes.reserve(header.numMeshes);
        for (uint32_t i = 0; i < header.numMeshes; ++i)
        {
            Mesh tempHead{};
            if (!ReadSequentialChunk(hSrc, readCursor, &tempHead, sizeof(Mesh)) || tempHead.numDraws == 0u)
            {
                closeSrc();
                return false;
            }
            const size_t meshSize = sizeof(Mesh) + static_cast<size_t>(tempHead.numDraws - 1u) * sizeof(Mesh::Draw);
            Mesh* mesh = static_cast<Mesh*>(std::malloc(meshSize));
            if (!mesh)
            {
                closeSrc();
                return false;
            }
            std::memcpy(mesh, &tempHead, sizeof(Mesh));
            const size_t rem = meshSize - sizeof(Mesh);
            if (rem > 0 && !ReadSequentialChunk(hSrc, readCursor, reinterpret_cast<uint8_t*>(mesh) + sizeof(Mesh), rem))
            {
                std::free(mesh);
                closeSrc();
                return false;
            }
            modelData.m_Meshes.push_back(mesh);
        }

        modelData.m_MaterialConstants.resize(header.numMaterials);
        if (!ReadSequentialChunk(hSrc, readCursor, modelData.m_MaterialConstants.data(),
                static_cast<uint64_t>(header.numMaterials) * sizeof(MaterialConstants)))
        {
            closeSrc();
            return false;
        }

        modelData.m_MaterialTextureBindings.resize(header.numMaterialBindings);
        if (!ReadSequentialChunk(hSrc, readCursor, modelData.m_MaterialTextureBindings.data(),
                static_cast<uint64_t>(header.numMaterialBindings) * sizeof(MaterialTextureBindingData)))
        {
            closeSrc();
            return false;
        }

        std::vector<char> stringTable(header.stringTableSize);
        if (!ReadSequentialChunk(hSrc, readCursor, stringTable.data(), header.stringTableSize))
        {
            closeSrc();
            return false;
        }

        modelData.m_TextureOptions.resize(header.numTextures);
        if (!ReadSequentialChunk(hSrc, readCursor, modelData.m_TextureOptions.data(), header.numTextures))
        {
            closeSrc();
            return false;
        }

        if (header.numAnimations > 0u)
        {
            modelData.m_AnimationKeyFrameData.resize(header.keyFrameDataSize);
            modelData.m_AnimationCurves.resize(header.numAnimationCurves);
            modelData.m_Animations.resize(header.numAnimations);
            if (!ReadSequentialChunk(hSrc, readCursor, modelData.m_AnimationKeyFrameData.data(), header.keyFrameDataSize) ||
                !ReadSequentialChunk(hSrc, readCursor, modelData.m_AnimationCurves.data(),
                    static_cast<uint64_t>(header.numAnimationCurves) * sizeof(AnimationCurve)) ||
                !ReadSequentialChunk(hSrc, readCursor, modelData.m_Animations.data(),
                    static_cast<uint64_t>(header.numAnimations) * sizeof(AnimationSet)))
            {
                closeSrc();
                return false;
            }
        }

        if (header.numJoints > 0u)
        {
            modelData.m_JointIndices.resize(header.numJoints);
            modelData.m_JointIBMs.resize(header.numJoints);
            if (!ReadSequentialChunk(hSrc, readCursor, modelData.m_JointIndices.data(),
                    static_cast<uint64_t>(header.numJoints) * sizeof(uint16_t)) ||
                !ReadSequentialChunk(hSrc, readCursor, modelData.m_JointIBMs.data(),
                    static_cast<uint64_t>(header.numJoints) * sizeof(Matrix4)))
            {
                closeSrc();
                return false;
            }
        }

        if (header.numCameras > 0u)
        {
            modelData.m_Cameras.resize(header.numCameras);
            if (!ReadSequentialChunk(hSrc, readCursor, modelData.m_Cameras.data(),
                    static_cast<uint64_t>(header.numCameras) * sizeof(CameraData)))
            {
                closeSrc();
                return false;
            }
        }

        modelData.m_GroupInfos.resize(header.groupCount);
        modelData.m_Nodes.resize(header.hierarchyNodeCount);
        modelData.m_Pages.resize(header.pageCount);
        modelData.m_PageGroupIndices.resize(header.groupCount);
        std::vector<PageCompressionInfo> oldCompInfos(header.pageCount);

        if (!ReadSequentialChunk(hSrc, readCursor, modelData.m_GroupInfos.data(),
                static_cast<uint64_t>(header.groupCount) * sizeof(GroupMetadata)) ||
            !ReadSequentialChunk(hSrc, readCursor, modelData.m_Nodes.data(),
                static_cast<uint64_t>(header.hierarchyNodeCount) * sizeof(HierarchyNode)) ||
            !ReadSequentialChunk(hSrc, readCursor, modelData.m_Pages.data(),
                static_cast<uint64_t>(header.pageCount) * sizeof(PageMetadata)) ||
            !ReadSequentialChunk(hSrc, readCursor, modelData.m_PageGroupIndices.data(),
                static_cast<uint64_t>(header.groupCount) * sizeof(uint32_t)) ||
            !ReadSequentialChunk(hSrc, readCursor, oldCompInfos.data(),
                static_cast<uint64_t>(header.pageCount) * sizeof(PageCompressionInfo)))
        {
            Utility::Printf("[cook-hlod] Failed reading .mini directory metadata.\n");
            closeSrc();
            return false;
        }

        if (readCursor != header.geometryBlobOffset)
        {
            Utility::Printf("[cook-hlod] Metadata end offset mismatch (%llu != %llu).\n",
                static_cast<unsigned long long>(readCursor),
                static_cast<unsigned long long>(header.geometryBlobOffset));
            closeSrc();
            return false;
        }

        const uint32_t oldRootPageCount = header.rootPageCount;
        const uint32_t oldPageCount = header.pageCount;
        Utility::Printf(
            L"[cook-hlod] Loaded metadata from %ls (meshes=%u, groups=%u, pages=%u, rootPages=%u)\n",
            miniPath.c_str(), header.numMeshes, header.groupCount, oldPageCount, oldRootPageCount);

        // Decompress ONLY existing root pages into RAM.
        std::vector<std::vector<uint8_t>> oldRootPageBuffers(oldRootPageCount);
        std::vector<char> compScratch;
        for (uint32_t p = 0u; p < oldRootPageCount; ++p)
        {
            const PageCompressionInfo& ci = oldCompInfos[p];
            compScratch.resize(ci.CompressedSize);
            if (!ReadExactAt(hSrc, header.geometryBlobOffset + ci.CompressedOffset, compScratch.data(), ci.CompressedSize))
            {
                Utility::Printf("[cook-hlod] Failed reading root page %u.\n", p);
                closeSrc();
                return false;
            }
            oldRootPageBuffers[p].resize(kPageSizeInBytes);
            const int decoded = LZ4_decompress_safe(
                compScratch.data(),
                reinterpret_cast<char*>(oldRootPageBuffers[p].data()),
                static_cast<int>(ci.CompressedSize),
                static_cast<int>(kPageSizeInBytes));
            if (decoded != static_cast<int>(kPageSizeInBytes))
            {
                Utility::Printf("[cook-hlod] Failed decompressing root page %u (decoded=%d).\n", p, decoded);
                closeSrc();
                return false;
            }
        }

        // Idempotently strip previous HLOD proxy meshes so re-running cook-hlod never stacks duplicates.
        const std::unordered_set<uint32_t> oldProxyDraws = LoadPreviousProxyDrawIndices(sidecarPath);
        StripTrailingOldProxyMeshes(modelData, oldProxyDraws);

        // Mark animated/skinned nodes as dynamic so HLOD never merges them.
        std::unordered_set<uint32_t> dynamicNodeIndices;
        for (uint16_t j : modelData.m_JointIndices)
            dynamicNodeIndices.insert(j);
        for (const AnimationCurve& c : modelData.m_AnimationCurves)
            dynamicNodeIndices.insert(c.targetNode);

        // Build HLOD v2 clusters entirely from existing root pages.
        struct NewHlodGroup
        {
            uint32_t GroupId = 0u;
            std::vector<uint8_t> Blob;
        };
        std::vector<NewHlodGroup> newHlodGroups;

        ReadGroupBlobFn readFn = [&](uint32_t gid, std::vector<uint8_t>& outBlob) -> bool {
            if (gid >= modelData.m_GroupInfos.size())
                return false;
            const GroupMetadata& gm = modelData.m_GroupInfos[gid];
            if (gm.PageIndex >= oldRootPageCount || gm.OffsetInPage + gm.SizeBytes > kPageSizeInBytes)
                return false;
            outBlob.assign(
                oldRootPageBuffers[gm.PageIndex].begin() + gm.OffsetInPage,
                oldRootPageBuffers[gm.PageIndex].begin() + gm.OffsetInPage + gm.SizeBytes);
            return true;
        };

        EmitProxyGroupFn emitFn = [&](uint32_t newGroupId, uint32_t baseGroupIndex, GroupPackage&& pkg) -> bool {
            if (pkg.Blob.size() > kPageSizeInBytes || (pkg.Blob.size() & 3u) != 0u)
            {
                Utility::Printf("[cook-hlod] Invalid HLOD group blob size %zu\n", pkg.Blob.size());
                return false;
            }
            if (pkg.Blob.size() >= sizeof(GroupHeader))
            {
                GroupHeader gHdr{};
                std::memcpy(&gHdr, pkg.Blob.data(), sizeof(GroupHeader));
                MeshletHeader* mHeaders = reinterpret_cast<MeshletHeader*>(pkg.Blob.data() + sizeof(GroupHeader));
                for (uint32_t m = 0u; m < gHdr.MeshletCount; ++m)
                {
                    if (mHeaders[m].RefineGroupIndex != 0xFFFFFFFFu)
                        mHeaders[m].RefineGroupIndex += baseGroupIndex;
                }
            }
            newHlodGroups.push_back({ newGroupId, std::move(pkg.Blob) });
            return true;
        };

        ToasterCookOptions effectiveOpts = cookOpts;
        effectiveOpts.BuildHlod = true;
        effectiveOpts.OutputHlodSidecarPath = sidecarPath;

        if (!BuildSpatialHlodClustersInternal(modelData, dynamicNodeIndices, effectiveOpts, readFn, emitFn, outStats))
        {
            closeSrc();
            return false;
        }

        if (newHlodGroups.empty())
        {
            Utility::Printf("[cook-hlod] No new HLOD proxy groups generated; leaving .mini unchanged.\n");
            closeSrc();
            return true;
        }

        // Pack new HLOD v2 groups into new 256 KiB root pages and LZ4-compress them.
        std::vector<PageMetadata> newHlodPages;
        std::vector<uint32_t> newHlodPageGroupRefs;
        std::vector<std::vector<char>> newHlodCompressedPages;
        std::vector<uint8_t> pageBuf(kPageSizeInBytes, 0u);
        const int maxLz4 = LZ4_compressBound(static_cast<int>(kPageSizeInBytes));
        std::vector<char> lz4Buf(static_cast<size_t>(maxLz4));

        uint32_t curOffset = kPageSizeInBytes;
        uint32_t curHlodPageIdx = 0u;
        auto flushHlodPage = [&]() {
            if (curOffset == kPageSizeInBytes)
                return;
            if (curOffset < kPageSizeInBytes)
                std::memset(pageBuf.data() + curOffset, 0, kPageSizeInBytes - curOffset);
            const int compSize = LZ4_compress_default(
                reinterpret_cast<const char*>(pageBuf.data()),
                lz4Buf.data(),
                static_cast<int>(kPageSizeInBytes),
                maxLz4);
            newHlodCompressedPages.emplace_back(lz4Buf.data(), lz4Buf.data() + compSize);
        };

        for (const NewHlodGroup& ng : newHlodGroups)
        {
            const uint32_t gSize = static_cast<uint32_t>(ng.Blob.size());
            if (gSize > kPageSizeInBytes - curOffset)
            {
                if (!newHlodPages.empty())
                {
                    flushHlodPage();
                    ++curHlodPageIdx;
                }
                newHlodPages.push_back({ static_cast<uint32_t>(newHlodPageGroupRefs.size()), 0u });
                curOffset = 0u;
            }
            std::memcpy(pageBuf.data() + curOffset, ng.Blob.data(), gSize);
            auto& gm = modelData.m_GroupInfos[ng.GroupId];
            gm.PageIndex = oldRootPageCount + curHlodPageIdx;
            gm.OffsetInPage = curOffset;
            gm.UncompressedSize = gSize;
            curOffset += gSize;
            ++newHlodPages.back().GroupCount;
            newHlodPageGroupRefs.push_back(ng.GroupId);
        }
        if (!newHlodPages.empty())
            flushHlodPage();

        const uint32_t addedRootPages = static_cast<uint32_t>(newHlodPages.size());
        const uint32_t newRootPageCount = oldRootPageCount + addedRootPages;
        const uint32_t newTotalPages = oldPageCount + addedRootPages;
        outStats.AddedRootPages = addedRootPages;

        // Build unified PageMetadata + PageGroupIndices:
        // [old root pages] [new HLOD v2 root pages] [old ordinary pages (shifted by addedRootPages)]
        std::vector<PageMetadata> newPages;
        newPages.reserve(newTotalPages);
        std::vector<uint32_t> newPageGroupIndices;
        newPageGroupIndices.reserve(modelData.m_GroupInfos.size());

        for (uint32_t p = 0u; p < oldRootPageCount; ++p)
        {
            const PageMetadata& op = modelData.m_Pages[p];
            newPages.push_back({ static_cast<uint32_t>(newPageGroupIndices.size()), op.GroupCount });
            for (uint32_t r = 0u; r < op.GroupCount; ++r)
                newPageGroupIndices.push_back(modelData.m_PageGroupIndices[op.FirstGroupRef + r]);
        }
        for (uint32_t hp = 0u; hp < addedRootPages; ++hp)
        {
            const PageMetadata& np = newHlodPages[hp];
            newPages.push_back({ static_cast<uint32_t>(newPageGroupIndices.size()), np.GroupCount });
            for (uint32_t r = 0u; r < np.GroupCount; ++r)
                newPageGroupIndices.push_back(newHlodPageGroupRefs[np.FirstGroupRef + r]);
        }
        for (uint32_t p = oldRootPageCount; p < oldPageCount; ++p)
        {
            const PageMetadata& op = modelData.m_Pages[p];
            newPages.push_back({ static_cast<uint32_t>(newPageGroupIndices.size()), op.GroupCount });
            for (uint32_t r = 0u; r < op.GroupCount; ++r)
            {
                const uint32_t gid = modelData.m_PageGroupIndices[op.FirstGroupRef + r];
                modelData.m_GroupInfos[gid].PageIndex += addedRootPages;
                newPageGroupIndices.push_back(gid);
            }
        }

        // Validate final directory invariants BEFORE touching disk.
        std::vector<uint8_t> rootMask;
        std::string layoutErr;
        const uint64_t newUncompressedSize = static_cast<uint64_t>(newTotalPages) * kPageSizeInBytes;
        if (!BuildRootGroupMask(modelData.m_Nodes, static_cast<uint32_t>(modelData.m_GroupInfos.size()), rootMask, layoutErr) ||
            !ValidateGeometryPageLayout(
                modelData.m_GroupInfos, newPages, newPageGroupIndices,
                rootMask, newRootPageCount, kPageSizeInBytes, newUncompressedSize, layoutErr))
        {
            Utility::Printf("[cook-hlod] Directory layout validation failed: %s\n", layoutErr.c_str());
            closeSrc();
            return false;
        }

        // Compute new PageCompressionInfo table.
        std::vector<PageCompressionInfo> newCompInfos(newTotalPages);
        uint64_t blobCursor = 0u;
        bool oldRootContiguous = true;
        uint64_t oldRootStartOff = (oldRootPageCount > 0u) ? oldCompInfos[0].CompressedOffset : 0u;
        uint64_t oldRootTotalBytes = 0u;
        for (uint32_t p = 0u; p < oldRootPageCount; ++p)
        {
            if (oldCompInfos[p].CompressedOffset != oldRootStartOff + oldRootTotalBytes)
                oldRootContiguous = false;
            newCompInfos[p].CompressedOffset = blobCursor;
            newCompInfos[p].CompressedSize = oldCompInfos[p].CompressedSize;
            blobCursor += oldCompInfos[p].CompressedSize;
            oldRootTotalBytes += oldCompInfos[p].CompressedSize;
        }
        for (uint32_t hp = 0u; hp < addedRootPages; ++hp)
        {
            const uint32_t cSize = static_cast<uint32_t>(newHlodCompressedPages[hp].size());
            newCompInfos[oldRootPageCount + hp].CompressedOffset = blobCursor;
            newCompInfos[oldRootPageCount + hp].CompressedSize = cSize;
            blobCursor += cSize;
        }
        const uint32_t oldOrdinaryCount = oldPageCount - oldRootPageCount;
        bool oldOrdContiguous = true;
        uint64_t oldOrdStartOff = (oldOrdinaryCount > 0u) ? oldCompInfos[oldRootPageCount].CompressedOffset : 0u;
        uint64_t oldOrdTotalBytes = 0u;
        for (uint32_t i = 0u; i < oldOrdinaryCount; ++i)
        {
            const PageCompressionInfo& oci = oldCompInfos[oldRootPageCount + i];
            if (oci.CompressedOffset != oldOrdStartOff + oldOrdTotalBytes)
                oldOrdContiguous = false;
            newCompInfos[newRootPageCount + i].CompressedOffset = blobCursor;
            newCompInfos[newRootPageCount + i].CompressedSize = oci.CompressedSize;
            blobCursor += oci.CompressedSize;
            oldOrdTotalBytes += oci.CompressedSize;
        }

        // Prepare updated header.
        FileHeader newHeader = header;
        newHeader.numNodes = static_cast<uint32_t>(modelData.m_SceneGraph.size());
        newHeader.numMeshes = static_cast<uint32_t>(modelData.m_Meshes.size());
        newHeader.groupCount = static_cast<uint32_t>(modelData.m_GroupInfos.size());
        newHeader.hierarchyNodeCount = static_cast<uint32_t>(modelData.m_Nodes.size());
        newHeader.pageCount = newTotalPages;
        newHeader.rootPageCount = newRootPageCount;
        newHeader.geometryUncompressedSize = newUncompressedSize;
        newHeader.geometryBlobSize = blobCursor;

        uint64_t newMetaSize = sizeof(FileHeader);
        newMetaSize += static_cast<uint64_t>(newHeader.numNodes) * sizeof(GraphNode);
        for (const Mesh* m : modelData.m_Meshes)
            newMetaSize += sizeof(Mesh) + static_cast<uint64_t>(m->numDraws - 1u) * sizeof(Mesh::Draw);
        newMetaSize += static_cast<uint64_t>(newHeader.numMaterials) * sizeof(MaterialConstants);
        newMetaSize += static_cast<uint64_t>(newHeader.numMaterialBindings) * sizeof(MaterialTextureBindingData);
        newMetaSize += newHeader.stringTableSize;
        newMetaSize += static_cast<uint64_t>(newHeader.numTextures) * sizeof(uint8_t);
        if (newHeader.numAnimations > 0u)
        {
            newMetaSize += newHeader.keyFrameDataSize;
            newMetaSize += static_cast<uint64_t>(newHeader.numAnimationCurves) * sizeof(AnimationCurve);
            newMetaSize += static_cast<uint64_t>(newHeader.numAnimations) * sizeof(AnimationSet);
        }
        if (newHeader.numJoints > 0u)
        {
            newMetaSize += static_cast<uint64_t>(newHeader.numJoints) * sizeof(uint16_t);
            newMetaSize += static_cast<uint64_t>(newHeader.numJoints) * sizeof(Matrix4);
        }
        if (newHeader.numCameras > 0u)
            newMetaSize += static_cast<uint64_t>(newHeader.numCameras) * sizeof(CameraData);
        newMetaSize += static_cast<uint64_t>(newHeader.groupCount) * sizeof(GroupMetadata);
        newMetaSize += static_cast<uint64_t>(newHeader.hierarchyNodeCount) * sizeof(HierarchyNode);
        newMetaSize += static_cast<uint64_t>(newHeader.pageCount) * sizeof(PageMetadata);
        newMetaSize += static_cast<uint64_t>(newHeader.groupCount) * sizeof(uint32_t);
        newMetaSize += static_cast<uint64_t>(newHeader.pageCount) * sizeof(PageCompressionInfo);
        newHeader.geometryBlobOffset = newMetaSize;

        // Check disk free space on staging path.
        const std::wstring stagingPath = miniPath + L".hlod_building";
        HANDLE hDst = CreateFileW(
            stagingPath.c_str(),
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
            nullptr);
        if (hDst == INVALID_HANDLE_VALUE)
        {
            Utility::Printf(L"[cook-hlod] Failed to create staging file %ls (Win32 error %lu)\n",
                stagingPath.c_str(), GetLastError());
            closeSrc();
            return false;
        }

        auto failWrite = [&]() {
            CloseHandle(hDst);
            DeleteFileW(stagingPath.c_str());
            closeSrc();
            return false;
        };

        FileHeader placeholder = newHeader;
        std::memset(placeholder.id, 0, sizeof(placeholder.id));
        if (!WriteExact(hDst, &placeholder, sizeof(FileHeader)) ||
            !WriteExact(hDst, modelData.m_SceneGraph.data(), static_cast<uint64_t>(newHeader.numNodes) * sizeof(GraphNode)))
            return failWrite();

        for (const Mesh* m : modelData.m_Meshes)
        {
            const uint64_t mBytes = sizeof(Mesh) + static_cast<uint64_t>(m->numDraws - 1u) * sizeof(Mesh::Draw);
            if (!WriteExact(hDst, m, mBytes))
                return failWrite();
        }

        if (!WriteExact(hDst, modelData.m_MaterialConstants.data(),
                static_cast<uint64_t>(newHeader.numMaterials) * sizeof(MaterialConstants)) ||
            !WriteExact(hDst, modelData.m_MaterialTextureBindings.data(),
                static_cast<uint64_t>(newHeader.numMaterialBindings) * sizeof(MaterialTextureBindingData)) ||
            !WriteExact(hDst, stringTable.data(), newHeader.stringTableSize) ||
            !WriteExact(hDst, modelData.m_TextureOptions.data(), newHeader.numTextures))
            return failWrite();

        if (newHeader.numAnimations > 0u)
        {
            if (!WriteExact(hDst, modelData.m_AnimationKeyFrameData.data(), newHeader.keyFrameDataSize) ||
                !WriteExact(hDst, modelData.m_AnimationCurves.data(),
                    static_cast<uint64_t>(newHeader.numAnimationCurves) * sizeof(AnimationCurve)) ||
                !WriteExact(hDst, modelData.m_Animations.data(),
                    static_cast<uint64_t>(newHeader.numAnimations) * sizeof(AnimationSet)))
                return failWrite();
        }
        if (newHeader.numJoints > 0u)
        {
            if (!WriteExact(hDst, modelData.m_JointIndices.data(),
                    static_cast<uint64_t>(newHeader.numJoints) * sizeof(uint16_t)) ||
                !WriteExact(hDst, modelData.m_JointIBMs.data(),
                    static_cast<uint64_t>(newHeader.numJoints) * sizeof(Matrix4)))
                return failWrite();
        }
        if (newHeader.numCameras > 0u)
        {
            if (!WriteExact(hDst, modelData.m_Cameras.data(),
                    static_cast<uint64_t>(newHeader.numCameras) * sizeof(CameraData)))
                return failWrite();
        }

        if (!WriteExact(hDst, modelData.m_GroupInfos.data(),
                static_cast<uint64_t>(newHeader.groupCount) * sizeof(GroupMetadata)) ||
            !WriteExact(hDst, modelData.m_Nodes.data(),
                static_cast<uint64_t>(newHeader.hierarchyNodeCount) * sizeof(HierarchyNode)) ||
            !WriteExact(hDst, newPages.data(),
                static_cast<uint64_t>(newHeader.pageCount) * sizeof(PageMetadata)) ||
            !WriteExact(hDst, newPageGroupIndices.data(),
                static_cast<uint64_t>(newHeader.groupCount) * sizeof(uint32_t)) ||
            !WriteExact(hDst, newCompInfos.data(),
                static_cast<uint64_t>(newHeader.pageCount) * sizeof(PageCompressionInfo)))
            return failWrite();

        // Stream-copy old root pages, append new HLOD v2 root pages, then bulk raw-copy ordinary pages verbatim.
        std::vector<uint8_t> copyScratch(16u * 1024u * 1024u);
        if (oldRootContiguous)
        {
            if (!CopyFileRangeStream(hSrc, header.geometryBlobOffset + oldRootStartOff, hDst, oldRootTotalBytes, copyScratch, nullptr))
                return failWrite();
        }
        else
        {
            for (uint32_t p = 0u; p < oldRootPageCount; ++p)
            {
                if (!CopyFileRangeStream(hSrc, header.geometryBlobOffset + oldCompInfos[p].CompressedOffset, hDst, oldCompInfos[p].CompressedSize, copyScratch, nullptr))
                    return failWrite();
            }
        }

        for (uint32_t hp = 0u; hp < addedRootPages; ++hp)
        {
            if (!WriteExact(hDst, newHlodCompressedPages[hp].data(), newHlodCompressedPages[hp].size()))
                return failWrite();
        }

        if (oldOrdContiguous)
        {
            if (!CopyFileRangeStream(hSrc, header.geometryBlobOffset + oldOrdStartOff, hDst, oldOrdTotalBytes, copyScratch, "Raw-copying ordinary pages"))
                return failWrite();
        }
        else
        {
            for (uint32_t i = 0u; i < oldOrdinaryCount; ++i)
            {
                const PageCompressionInfo& oci = oldCompInfos[oldRootPageCount + i];
                if (!CopyFileRangeStream(hSrc, header.geometryBlobOffset + oci.CompressedOffset, hDst, oci.CompressedSize, copyScratch, nullptr))
                    return failWrite();
            }
        }

        // Write finalized header with "MINI" magic at byte 0.
        LARGE_INTEGER zeroPos{};
        if (!SetFilePointerEx(hDst, zeroPos, nullptr, FILE_BEGIN) ||
            !WriteExact(hDst, &newHeader, sizeof(FileHeader)))
            return failWrite();

        FlushFileBuffers(hDst);
        CloseHandle(hDst);
        closeSrc();

        if (!MoveFileExW(stagingPath.c_str(), miniPath.c_str(), MOVEFILE_REPLACE_EXISTING))
        {
            Utility::Printf(L"[cook-hlod] Failed to replace .mini atomically (Win32 error %lu). Staging kept at: %ls\n",
                GetLastError(), stagingPath.c_str());
            return false;
        }

        // Refresh sibling manifest.json miniAssetHash so Baked/Hybrid VLM & SH9 stay valid without re-baking.
        const std::wstring manifestPath = SceneManifest::GetDefaultManifestPathForAsset(miniPath);
        std::error_code ec;
        if (std::filesystem::is_regular_file(manifestPath, ec) && !ec)
        {
            SceneManifest manifest;
            if (manifest.LoadFromJson(manifestPath))
            {
                manifest.MiniAssetHash = SceneManifest::ComputeFileQuickHash(miniPath);
                if (manifest.SaveToJson(manifestPath))
                    Utility::Printf(L"[cook-hlod] Updated manifest miniAssetHash -> %hs\n", manifest.MiniAssetHash.c_str());
            }
        }

        Utility::Printf(
            L"[cook-hlod] Upgraded %ls with HLOD v2 (addedRootPages=%u, totalRootPages=%u, clusters=%u, proxyDraws=%u)\n",
            miniPath.c_str(), addedRootPages, newRootPageCount, outStats.ClustersBuilt, outStats.ProxyDrawsAppended);
        return true;
    }

    namespace
    {
        uint8_t LinearToSrgb8(float x)
        {
            const float c = std::clamp(x, 0.0f, 1.0f);
            const float s = (c <= 0.0031308f)
                ? (12.92f * c)
                : (1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
            return static_cast<uint8_t>(std::clamp(std::lround(s * 255.0f), 0L, 255L));
        }

        uint32_t PackOctahedralNormal16x2(const float n[3])
        {
            const float absSum = std::fabs(n[0]) + std::fabs(n[1]) + std::fabs(n[2]);
            float u = 0.5f;
            float v = 0.5f;
            if (absSum > 1e-8f)
            {
                float px = n[0] / absSum;
                float py = n[1] / absSum;
                if (n[2] < 0.0f)
                {
                    const float sx = (px >= 0.0f) ? 1.0f : -1.0f;
                    const float sy = (py >= 0.0f) ? 1.0f : -1.0f;
                    const float ox = (1.0f - std::fabs(py)) * sx;
                    const float oy = (1.0f - std::fabs(px)) * sy;
                    px = ox;
                    py = oy;
                }
                u = std::clamp(px * 0.5f + 0.5f, 0.0f, 1.0f);
                v = std::clamp(py * 0.5f + 0.5f, 0.0f, 1.0f);
            }
            const uint32_t ox = static_cast<uint32_t>(std::clamp(std::lround(u * 65535.0f), 0L, 65535L));
            const uint32_t oy = static_cast<uint32_t>(std::clamp(std::lround(v * 65535.0f), 0L, 65535L));
            return ox | (oy << 16u);
        }

        void DecodeOctahedralNormal16x2(uint32_t packed, float outN[3])
        {
            const float u = static_cast<float>(packed & 0xFFFFu) * (1.0f / 65535.0f);
            const float v = static_cast<float>((packed >> 16u) & 0xFFFFu) * (1.0f / 65535.0f);
            float x = u * 2.0f - 1.0f;
            float y = v * 2.0f - 1.0f;
            float z = 1.0f - std::fabs(x) - std::fabs(y);
            if (z < 0.0f)
            {
                const float ox = (1.0f - std::fabs(y)) * (x >= 0.0f ? 1.0f : -1.0f);
                const float oy = (1.0f - std::fabs(x)) * (y >= 0.0f ? 1.0f : -1.0f);
                x = ox;
                y = oy;
            }
            const float lenSq = x * x + y * y + z * z;
            const float inv = (lenSq > 1e-12f) ? (1.0f / std::sqrt(lenSq)) : 1.0f;
            outN[0] = x * inv;
            outN[1] = y * inv;
            outN[2] = z * inv;
        }

        float SrgbByteToLinear(uint8_t b)
        {
            const float s = static_cast<float>(b) * (1.0f / 255.0f);
            return (s <= 0.04045f) ? (s / 12.92f) : std::pow((s + 0.055f) / 1.055f, 2.4f);
        }

        bool SampleNyxVtTextureAverageLinearRgb(
            const Graphics::NyxVtContainer& vt,
            uint32_t texId,
            float outRgb[3],
            std::vector<uint8_t>& tailScratch)
        {
            Graphics::NyxVtTextureDesc desc{};
            if (!vt.GetTextureDesc(texId, desc) || !desc.IsValid() || !desc.HasTail())
                return false;

            const uint32_t lastMip = desc.MipCount - 1u;
            const uint32_t mipW = Graphics::ComputeNyxVtMipExtent(desc.Width, lastMip);
            const uint32_t mipH = Graphics::ComputeNyxVtMipExtent(desc.Height, lastMip);
            uint64_t offInTail = 0u;
            uint32_t rowPitch = 0u;
            uint32_t rowCount = 0u;
            uint32_t byteSize = 0u;
            if (!Graphics::ComputeNyxVtTailMipLayout(desc, lastMip, offInTail, rowPitch, rowCount, byteSize))
                return false;
            if (!vt.ReadTail(texId, tailScratch) || offInTail + byteSize > tailScratch.size())
                return false;

            const uint8_t* mipPtr = tailScratch.data() + offInTail;
            const bool isSrgb = Graphics::IsNyxVtSrgbFormat(desc.Format);

            DirectX::Image srcImg{};
            srcImg.width = mipW;
            srcImg.height = mipH;
            srcImg.format = desc.Format;
            srcImg.rowPitch = rowPitch;
            srcImg.slicePitch = byteSize;
            srcImg.pixels = const_cast<uint8_t*>(mipPtr);

            DirectX::ScratchImage decomp;
            const DirectX::Image* readImg = &srcImg;
            if (Graphics::IsNyxVtBlockCompressedFormat(desc.Format))
            {
                if (FAILED(DirectX::Decompress(srcImg, DXGI_FORMAT_R8G8B8A8_UNORM, decomp)))
                {
                    if (FAILED(DirectX::Decompress(srcImg, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, decomp)))
                        return false;
                }
                readImg = decomp.GetImage(0, 0, 0);
                if (!readImg || !readImg->pixels)
                    return false;
            }
            else if (readImg->format != DXGI_FORMAT_R8G8B8A8_UNORM &&
                     readImg->format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB &&
                     readImg->format != DXGI_FORMAT_B8G8R8A8_UNORM &&
                     readImg->format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)
            {
                return false;
            }

            const bool isBgra = (readImg->format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                                 readImg->format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
            const bool treatSrgb = isSrgb || Graphics::IsNyxVtSrgbFormat(readImg->format) || true; // BaseColor textures are authored in sRGB

            double sumR = 0.0, sumG = 0.0, sumB = 0.0;
            double sumW = 0.0;
            for (size_t y = 0; y < readImg->height; ++y)
            {
                const uint8_t* row = readImg->pixels + y * readImg->rowPitch;
                for (size_t x = 0; x < readImg->width; ++x)
                {
                    const uint8_t r8 = isBgra ? row[x * 4u + 2u] : row[x * 4u + 0u];
                    const uint8_t g8 = row[x * 4u + 1u];
                    const uint8_t b8 = isBgra ? row[x * 4u + 0u] : row[x * 4u + 2u];
                    const double w = static_cast<double>(std::max<uint8_t>(row[x * 4u + 3u], 16u)) / 255.0;
                    const float lr = treatSrgb ? SrgbByteToLinear(r8) : (r8 / 255.0f);
                    const float lg = treatSrgb ? SrgbByteToLinear(g8) : (g8 / 255.0f);
                    const float lb = treatSrgb ? SrgbByteToLinear(b8) : (b8 / 255.0f);
                    sumR += lr * w;
                    sumG += lg * w;
                    sumB += lb * w;
                    sumW += w;
                }
            }
            if (sumW <= 1e-6)
                return false;
            outRgb[0] = static_cast<float>(std::clamp(sumR / sumW, 0.02, 1.0));
            outRgb[1] = static_cast<float>(std::clamp(sumG / sumW, 0.02, 1.0));
            outRgb[2] = static_cast<float>(std::clamp(sumB / sumW, 0.02, 1.0));
            return true;
        }

        uint32_t PackBaseColorSrgb8Ao8(const float linearRgb[3], float ao)
        {
            const uint32_t sr = LinearToSrgb8(linearRgb[0]);
            const uint32_t sg = LinearToSrgb8(linearRgb[1]);
            const uint32_t sb = LinearToSrgb8(linearRgb[2]);
            const uint32_t ao8 = static_cast<uint32_t>(std::clamp(std::lround(ao * 255.0f), 0L, 255L));
            return sr | (sg << 8u) | (sb << 16u) | (ao8 << 24u);
        }

        uint32_t HashWangHlod(uint32_t s)
        {
            s = (s ^ 61u) ^ (s >> 16u);
            s *= 9u;
            s = s ^ (s >> 4u);
            s *= 0x27d4eb2du;
            s = s ^ (s >> 15u);
            return s;
        }

        float Rand01Hlod(uint32_t& state)
        {
            state = HashWangHlod(state + 0x9e3779b9u);
            return static_cast<float>(state & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
        }

        void BuildBasisHlod(const float n[3], float t[3], float b[3])
        {
            const float up[3] = {
                std::fabs(n[1]) < 0.99f ? 0.0f : 1.0f,
                std::fabs(n[1]) < 0.99f ? 1.0f : 0.0f,
                0.0f
            };
            t[0] = up[1] * n[2] - up[2] * n[1];
            t[1] = up[2] * n[0] - up[0] * n[2];
            t[2] = up[0] * n[1] - up[1] * n[0];
            const float tl = std::sqrt(std::max(1e-12f, t[0] * t[0] + t[1] * t[1] + t[2] * t[2]));
            t[0] /= tl; t[1] /= tl; t[2] /= tl;
            b[0] = n[1] * t[2] - n[2] * t[1];
            b[1] = n[2] * t[0] - n[0] * t[2];
            b[2] = n[0] * t[1] - n[1] * t[0];
        }

        uint32_t PackRoughMetalFlags(const MaterialConstants& mat)
        {
            // Never trust metallicFactor=1.0 on textured glTF materials (ORM texture encodes true metalness).
            const float roughness = (mat.TextureBindingCount > 0u)
                ? 0.80f
                : std::clamp(mat.roughnessFactor, 0.08f, 1.0f);
            const float metallic = (mat.TextureBindingCount > 0u)
                ? 0.04f
                : std::clamp(mat.metallicFactor, 0.0f, 1.0f);
            const uint32_t r8 = static_cast<uint32_t>(std::clamp(std::lround(roughness * 255.0f), 0L, 255L));
            const uint32_t m8 = static_cast<uint32_t>(std::clamp(std::lround(metallic * 255.0f), 0L, 255L));
            return r8 | (m8 << 8u) | (0xFFu << 16u);
        }

        uint32_t CountOpenBoundaryEdges(const std::vector<uint32_t>& indices)
        {
            std::unordered_map<uint64_t, uint32_t> edgeCounts;
            edgeCounts.reserve(indices.size());
            for (size_t ti = 0; ti + 2u < indices.size(); ti += 3u)
            {
                const uint32_t tri[3] = { indices[ti + 0u], indices[ti + 1u], indices[ti + 2u] };
                if (tri[0] == tri[1] || tri[1] == tri[2] || tri[2] == tri[0])
                    continue;
                for (uint32_t e = 0u; e < 3u; ++e)
                {
                    const uint32_t a = tri[e];
                    const uint32_t b = tri[(e + 1u) % 3u];
                    const uint64_t lo = std::min(a, b);
                    const uint64_t hi = std::max(a, b);
                    edgeCounts[(lo << 32u) | hi] += 1u;
                }
            }
            uint32_t openEdges = 0u;
            for (const auto& kv : edgeCounts)
            {
                if (kv.second == 1u)
                    ++openEdges;
            }
            return openEdges;
        }

        float ComputeMaxWorldScale(const Matrix4& worldM)
        {
            const Matrix3 m3 = worldM.Get3x3();
            const float sx = static_cast<float>(Length(m3.GetX()));
            const float sy = static_cast<float>(Length(m3.GetY()));
            const float sz = static_cast<float>(Length(m3.GetZ()));
            return std::max({ sx, sy, sz, 1e-5f });
        }

        struct DagCutThresholdRow
        {
            const char* Label = "";
            float WorldErrorThreshold = std::numeric_limits<float>::infinity();
            bool RootOnlyInf = false;
        };

        void RunDagCutDryRun(
            const std::vector<HierarchyNode>& nodes,
            const std::vector<GroupMetadata>& groupInfos,
            const std::vector<PageCompressionInfo>& compInfos,
            uint32_t rootPageCount,
            const std::vector<Matrix4>& worldMats,
            const std::vector<DrawEntry>& activeDraws,
            const std::vector<DrawEntry>& hugeDraws,
            const char* label)
        {
            constexpr DagCutThresholdRow kThresholds[] = {
                { "RootOnly(+inf)", std::numeric_limits<float>::infinity(), true },
                { "0.25m", 0.25f, false },
                { "0.16m", 0.16f, false },
                { "0.12m", 0.12f, false },
                { "0.08m", 0.08f, false },
                { "0.06m", 0.06f, false },
                { "0.04m", 0.04f, false },
                { "0.02m", 0.02f, false },
            };

            auto runPass = [&](const std::vector<DrawEntry>& draws, const char* subsetLabel)
            {
                Utility::Printf(
                    "[cook-hlod] DAG-Cut Zero-IO Dry-Run (%s / %s, draws=%zu, rootPages=%u, totalPages=%zu):\n",
                    label, subsetLabel, draws.size(), rootPageCount, compInfos.size());
                Utility::Printf(
                    "  %-15s | %8s | %7s | %8s | %9s | %10s | %10s | %10s\n",
                    "Threshold", "DrawsHit", "Groups", "RootPgs", "OrdPgs", "CompMiB", "UncompMiB", "MaxMshlts");

                std::vector<uint32_t> stack;
                std::vector<uint32_t> fallbackLeaves;
                std::unordered_set<uint32_t> uniquePages;
                uniquePages.reserve(4096);

                for (const DagCutThresholdRow& row : kThresholds)
                {
                    uniquePages.clear();
                    uint64_t candidateGroups = 0u;
                    uint64_t upperBoundMeshlets = 0u;
                    uint64_t drawsWithCandidate = 0u;

                    for (const DrawEntry& e : draws)
                    {
                        if (e.RootNodeIdx >= nodes.size())
                            continue;
                        const Matrix4 worldM = (e.MatrixIdx < worldMats.size()) ? worldMats[e.MatrixIdx] : Matrix4(kIdentity);
                        const float scaleMax = ComputeMaxWorldScale(worldM);

                        stack.clear();
                        fallbackLeaves.clear();
                        stack.push_back(e.RootNodeIdx);
                        uint64_t drawGroups = 0u;

                        while (!stack.empty())
                        {
                            const uint32_t idx = stack.back();
                            stack.pop_back();
                            if (idx >= nodes.size())
                                continue;
                            const HierarchyNode& n = nodes[idx];
                            if (n.Internal.IsGroup == 0u)
                            {
                                if (!row.RootOnlyInf && std::isfinite(n.MaxParrentError) && (n.MaxParrentError * scaleMax <= row.WorldErrorThreshold))
                                    continue;
                                const uint32_t start = n.Internal.ChildStartIndex;
                                const uint32_t count = n.Internal.ChildCount;
                                for (uint32_t ci = 0u; ci < count; ++ci)
                                {
                                    if (start + ci < nodes.size())
                                        stack.push_back(start + ci);
                                }
                            }
                            else
                            {
                                if (row.RootOnlyInf)
                                {
                                    fallbackLeaves.push_back(idx);
                                    if (std::bit_cast<uint32_t>(n.MaxParrentError) != 0x7f800000u)
                                        continue;
                                }
                                else if (std::isfinite(n.MaxParrentError) && (n.MaxParrentError * scaleMax <= row.WorldErrorThreshold))
                                {
                                    continue;
                                }
                                const uint32_t gid = n.Leaf.GroupIndex;
                                if (gid < groupInfos.size())
                                {
                                    const uint32_t pageIdx = groupInfos[gid].PageIndex;
                                    if (pageIdx < compInfos.size())
                                        uniquePages.insert(pageIdx);
                                    ++candidateGroups;
                                    ++drawGroups;
                                    upperBoundMeshlets += static_cast<uint64_t>(n.Leaf.MeshletCountMinusOne) + 1u;
                                }
                            }
                        }

                        if (row.RootOnlyInf && drawGroups == 0u && !fallbackLeaves.empty())
                        {
                            for (uint32_t leafIdx : fallbackLeaves)
                            {
                                const HierarchyNode& n = nodes[leafIdx];
                                const uint32_t gid = n.Leaf.GroupIndex;
                                if (gid < groupInfos.size())
                                {
                                    const uint32_t pageIdx = groupInfos[gid].PageIndex;
                                    if (pageIdx < compInfos.size())
                                        uniquePages.insert(pageIdx);
                                    ++candidateGroups;
                                    ++drawGroups;
                                    upperBoundMeshlets += static_cast<uint64_t>(n.Leaf.MeshletCountMinusOne) + 1u;
                                }
                            }
                        }

                        if (drawGroups > 0u)
                            ++drawsWithCandidate;
                    }

                    uint32_t uniqueRootPages = 0u;
                    uint32_t uniqueOrdPages = 0u;
                    uint64_t compBytes = 0u;
                    for (uint32_t p : uniquePages)
                    {
                        if (p < rootPageCount)
                            ++uniqueRootPages;
                        else
                            ++uniqueOrdPages;
                        compBytes += compInfos[p].CompressedSize;
                    }
                    const double uncompMiB = static_cast<double>(uniquePages.size()) * static_cast<double>(kPageSizeInBytes) / (1024.0 * 1024.0);
                    const double compMiB = static_cast<double>(compBytes) / (1024.0 * 1024.0);

                    Utility::Printf(
                        "  %-15s | %8llu | %7llu | %8u | %9u | %10.2f | %10.2f | %10llu\n",
                        row.Label,
                        static_cast<unsigned long long>(drawsWithCandidate),
                        static_cast<unsigned long long>(candidateGroups),
                        uniqueRootPages,
                        uniqueOrdPages,
                        compMiB,
                        uncompMiB,
                        static_cast<unsigned long long>(upperBoundMeshlets));
                }
            };

            runPass(activeDraws, "ActiveCells");
            if (!hugeDraws.empty())
            {
                std::vector<DrawEntry> combined;
                combined.reserve(activeDraws.size() + hugeDraws.size());
                combined.insert(combined.end(), activeDraws.begin(), activeDraws.end());
                combined.insert(combined.end(), hugeDraws.begin(), hugeDraws.end());
                runPass(combined, "ActiveCells+HugeLandmarks");
            }
        }

        void FreeModelDataMeshes(ModelData& modelData)
        {
            for (Mesh* m : modelData.m_Meshes)
                std::free(m);
            modelData.m_Meshes.clear();
        }
    }

    bool BuildStaticHlodBinaryFromMini(
        const std::wstring& miniPath,
        const ToasterCookOptions& cookOpts,
        StaticHlodBuildStats& outStats)
    {
        outStats = {};
        if (miniPath.empty())
            return false;

        const auto tStart = std::chrono::steady_clock::now();
        const std::wstring stem = Utility::RemoveExtension(miniPath);
        const std::wstring legacySidecarPath = stem + L".nyxhlod";
        const std::wstring outHlodPath = cookOpts.HlodOutputPath.empty() ? (stem + L".hlod.bin") : cookOpts.HlodOutputPath;
        const std::wstring tmpHlodPath = outHlodPath + L".tmp";

        HANDLE hSrc = CreateFileW(
            miniPath.c_str(),
            GENERIC_READ,
            FILE_SHARE_READ,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
            nullptr);
        if (hSrc == INVALID_HANDLE_VALUE)
        {
            Utility::Printf(L"[cook-hlod] Failed to open .mini read-only: %ls (Win32 error %lu)\n",
                miniPath.c_str(), GetLastError());
            return false;
        }

        ModelData modelData;
        auto cleanup = [&]() {
            FreeModelDataMeshes(modelData);
            if (hSrc != INVALID_HANDLE_VALUE)
            {
                CloseHandle(hSrc);
                hSrc = INVALID_HANDLE_VALUE;
            }
        };

        FileHeader header{};
        uint64_t readCursor = 0u;
        if (!ReadSequentialChunk(hSrc, readCursor, &header, sizeof(FileHeader)))
        {
            Utility::Printf("[cook-hlod] Failed to read .mini FileHeader.\n");
            cleanup();
            return false;
        }
        if (std::memcmp(header.id, "MINI", 4) != 0 ||
            header.version != CURRENT_MINI_FILE_VERSION ||
            header.pageSizeInBytes != kPageSizeInBytes ||
            header.geometryCompressionType != kGeometryCompressionLZ4)
        {
            Utility::Printf("[cook-hlod] Unsupported .mini header (version=%u, pageSize=%u, compression=%u).\n",
                header.version, header.pageSizeInBytes, header.geometryCompressionType);
            cleanup();
            return false;
        }

        modelData.m_SceneGraph.resize(header.numNodes);
        if (!ReadSequentialChunk(hSrc, readCursor, modelData.m_SceneGraph.data(),
                static_cast<uint64_t>(header.numNodes) * sizeof(GraphNode)))
        {
            cleanup();
            return false;
        }

        modelData.m_Meshes.reserve(header.numMeshes);
        for (uint32_t i = 0u; i < header.numMeshes; ++i)
        {
            Mesh tempHead{};
            if (!ReadSequentialChunk(hSrc, readCursor, &tempHead, sizeof(Mesh)) || tempHead.numDraws == 0u)
            {
                cleanup();
                return false;
            }
            const size_t meshSize = sizeof(Mesh) + static_cast<size_t>(tempHead.numDraws - 1u) * sizeof(Mesh::Draw);
            Mesh* mesh = static_cast<Mesh*>(std::malloc(meshSize));
            if (!mesh)
            {
                cleanup();
                return false;
            }
            std::memcpy(mesh, &tempHead, sizeof(Mesh));
            const size_t rem = meshSize - sizeof(Mesh);
            if (rem > 0u && !ReadSequentialChunk(hSrc, readCursor, reinterpret_cast<uint8_t*>(mesh) + sizeof(Mesh), rem))
            {
                std::free(mesh);
                cleanup();
                return false;
            }
            modelData.m_Meshes.push_back(mesh);
        }

        modelData.m_MaterialConstants.resize(header.numMaterials);
        if (!ReadSequentialChunk(hSrc, readCursor, modelData.m_MaterialConstants.data(),
                static_cast<uint64_t>(header.numMaterials) * sizeof(MaterialConstants)))
        {
            cleanup();
            return false;
        }

        std::vector<MaterialTextureBindingData> matBindings(header.numMaterialBindings);
        if (header.numMaterialBindings > 0u &&
            !ReadSequentialChunk(hSrc, readCursor, matBindings.data(),
                static_cast<uint64_t>(header.numMaterialBindings) * sizeof(MaterialTextureBindingData)))
        {
            cleanup();
            return false;
        }
        // Skip string table and texture options.
        readCursor += static_cast<uint64_t>(header.stringTableSize);
        readCursor += static_cast<uint64_t>(header.numTextures) * sizeof(uint8_t);

        if (header.numAnimations > 0u)
        {
            readCursor += static_cast<uint64_t>(header.keyFrameDataSize);
            modelData.m_AnimationCurves.resize(header.numAnimationCurves);
            if (!ReadSequentialChunk(hSrc, readCursor, modelData.m_AnimationCurves.data(),
                    static_cast<uint64_t>(header.numAnimationCurves) * sizeof(AnimationCurve)))
            {
                cleanup();
                return false;
            }
            readCursor += static_cast<uint64_t>(header.numAnimations) * sizeof(AnimationSet);
        }

        if (header.numJoints > 0u)
        {
            modelData.m_JointIndices.resize(header.numJoints);
            if (!ReadSequentialChunk(hSrc, readCursor, modelData.m_JointIndices.data(),
                    static_cast<uint64_t>(header.numJoints) * sizeof(uint16_t)))
            {
                cleanup();
                return false;
            }
            readCursor += static_cast<uint64_t>(header.numJoints) * sizeof(Matrix4);
        }

        if (header.numCameras > 0u)
            readCursor += static_cast<uint64_t>(header.numCameras) * sizeof(CameraData);

        modelData.m_GroupInfos.resize(header.groupCount);
        modelData.m_Nodes.resize(header.hierarchyNodeCount);
        std::vector<PageCompressionInfo> compInfos(header.pageCount);
        if (!ReadSequentialChunk(hSrc, readCursor, modelData.m_GroupInfos.data(),
                static_cast<uint64_t>(header.groupCount) * sizeof(GroupMetadata)) ||
            !ReadSequentialChunk(hSrc, readCursor, modelData.m_Nodes.data(),
                static_cast<uint64_t>(header.hierarchyNodeCount) * sizeof(HierarchyNode)))
        {
            Utility::Printf("[cook-hlod] Failed reading .mini group/hierarchy metadata.\n");
            cleanup();
            return false;
        }
        // Skip PageMetadata and PageGroupIndices tables.
        readCursor += static_cast<uint64_t>(header.pageCount) * sizeof(PageMetadata);
        readCursor += static_cast<uint64_t>(header.groupCount) * sizeof(uint32_t);
        if (!ReadSequentialChunk(hSrc, readCursor, compInfos.data(),
                static_cast<uint64_t>(header.pageCount) * sizeof(PageCompressionInfo)))
        {
            Utility::Printf("[cook-hlod] Failed reading .mini PageCompressionInfo table.\n");
            cleanup();
            return false;
        }

        if (readCursor != header.geometryBlobOffset)
        {
            Utility::Printf("[cook-hlod] Metadata end offset mismatch (%llu != %llu).\n",
                static_cast<unsigned long long>(readCursor),
                static_cast<unsigned long long>(header.geometryBlobOffset));
            cleanup();
            return false;
        }

        const uint32_t rootPageCount = header.rootPageCount;
        Utility::Printf(
            L"[cook-hlod] Read-only scan of %ls (meshes=%u, mats=%u, groups=%u, rootPages=%u, totalPages=%u)\n",
            miniPath.c_str(), header.numMeshes, header.numMaterials, header.groupCount, rootPageCount, header.pageCount);

        // Collect legacy v2 Meshlet HLOD proxy draw indices so runtime permanently hides them.
        const std::unordered_set<uint32_t> oldProxyDraws = LoadPreviousProxyDrawIndices(legacySidecarPath);
        StripTrailingOldProxyMeshes(modelData, oldProxyDraws);
        std::vector<uint32_t> legacyProxyDrawIndices(oldProxyDraws.begin(), oldProxyDraws.end());
        std::sort(legacyProxyDrawIndices.begin(), legacyProxyDrawIndices.end());

        std::unordered_set<uint32_t> dynamicNodeIndices;
        for (uint16_t j : modelData.m_JointIndices)
            dynamicNodeIndices.insert(j);
        for (const AnimationCurve& c : modelData.m_AnimationCurves)
            dynamicNodeIndices.insert(c.targetNode);

        const float cellSize = std::max(cookOpts.HlodClusterCellSize, 8.0f);
        const uint32_t targetClusterTris = std::clamp(cookOpts.HlodTargetClusterTris, 500u, 32000u);
        const float switchDist = std::max(cookOpts.HlodSwitchDistance, 10.0f);
        const float hysteresis = std::clamp(cookOpts.HlodHysteresis, 0.5f, 0.99f);

        struct CoverageAudit
        {
            uint32_t TotalDraws = 0u;
            uint32_t DynamicDrawsSkipped = 0u;
            uint32_t HugeLandmarkDrawsSkipped = 0u;
            float MaxHugeLandmarkDiag = 0.0f;
            uint32_t SparseCellDrawsSkipped = 0u;
            uint32_t SmallClusterDrawsSkipped = 0u;
            uint32_t EmptyLeafDrawsSkipped = 0u;
            uint32_t MicroDebrisSkippedNotHidden = 0u;
            uint32_t MicroDebrisHiddenWithoutProxy = 0u;
            uint32_t PureAlphaBlendDrawsSkipped = 0u;
            uint32_t MixedAlphaBlendDraws = 0u;
            uint32_t CoveredDrawsWithProxy = 0u;
        } audit;

        const std::vector<Matrix4> worldMats = ComputeSceneWorldMatrices(modelData.m_SceneGraph);
        std::unordered_map<CellKey, std::vector<DrawEntry>, CellKeyHash> cells;
        std::vector<DrawEntry> hugeLandmarkDraws;

        uint32_t flatDrawIdx = 0u;
        for (const Mesh* mesh : modelData.m_Meshes)
        {
            if (!mesh)
                continue;
            const bool isDyn = (dynamicNodeIndices.count(mesh->matrixIdx) != 0u);
            const Matrix4 worldM = (mesh->matrixIdx < worldMats.size()) ? worldMats[mesh->matrixIdx] : Matrix4(kIdentity);
            for (uint32_t d = 0u; d < mesh->numDraws; ++d, ++flatDrawIdx)
            {
                ++audit.TotalDraws;
                if (isDyn)
                {
                    ++audit.DynamicDrawsSkipped;
                    continue;
                }
                const Mesh::Draw& draw = mesh->draw[d];
                DrawEntry entry;
                entry.FlatDrawIdx = flatDrawIdx;
                entry.MatrixIdx = mesh->matrixIdx;
                entry.RootNodeIdx = draw.rootNodeIndex;
                entry.WorldMin[0] = entry.WorldMin[1] = entry.WorldMin[2] = std::numeric_limits<float>::max();
                entry.WorldMax[0] = entry.WorldMax[1] = entry.WorldMax[2] = std::numeric_limits<float>::lowest();
                for (int c = 0; c < 8; ++c)
                {
                    const Vector3 corner(
                        (c & 1) ? draw.boundingBoxMax[0] : draw.boundingBoxMin[0],
                        (c & 2) ? draw.boundingBoxMax[1] : draw.boundingBoxMin[1],
                        (c & 4) ? draw.boundingBoxMax[2] : draw.boundingBoxMin[2]);
                    const Vector3 w = Vector3(worldM * corner);
                    entry.WorldMin[0] = std::min(entry.WorldMin[0], static_cast<float>(w.GetX()));
                    entry.WorldMin[1] = std::min(entry.WorldMin[1], static_cast<float>(w.GetY()));
                    entry.WorldMin[2] = std::min(entry.WorldMin[2], static_cast<float>(w.GetZ()));
                    entry.WorldMax[0] = std::max(entry.WorldMax[0], static_cast<float>(w.GetX()));
                    entry.WorldMax[1] = std::max(entry.WorldMax[1], static_cast<float>(w.GetY()));
                    entry.WorldMax[2] = std::max(entry.WorldMax[2], static_cast<float>(w.GetZ()));
                }
                const float dx = entry.WorldMax[0] - entry.WorldMin[0];
                const float dy = entry.WorldMax[1] - entry.WorldMin[1];
                const float dz = entry.WorldMax[2] - entry.WorldMin[2];
                const float diag = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (diag > cellSize * 3.0f)
                {
                    ++audit.HugeLandmarkDrawsSkipped;
                    audit.MaxHugeLandmarkDiag = std::max(audit.MaxHugeLandmarkDiag, diag);
                    hugeLandmarkDraws.push_back(entry);
                    continue; // Huge landmarks remain independent.
                }

                const float cx = 0.5f * (entry.WorldMin[0] + entry.WorldMax[0]);
                const float cz = 0.5f * (entry.WorldMin[2] + entry.WorldMax[2]);
                CellKey ck{ static_cast<int32_t>(std::floor(cx / cellSize)), static_cast<int32_t>(std::floor(cz / cellSize)) };
                cells[ck].push_back(entry);
            }
        }

        std::vector<std::pair<CellKey, std::vector<DrawEntry>>> activeCells;
        std::vector<DrawEntry> activeCellDraws;
        for (auto& kv : cells)
        {
            if (kv.second.size() >= 4u)
            {
                activeCellDraws.insert(activeCellDraws.end(), kv.second.begin(), kv.second.end());
                activeCells.emplace_back(kv.first, std::move(kv.second));
            }
            else
            {
                audit.SparseCellDrawsSkipped += static_cast<uint32_t>(kv.second.size());
            }
        }
        cells.clear();
        std::sort(activeCells.begin(), activeCells.end(), [](const auto& a, const auto& b) {
            return (a.first.X != b.first.X) ? (a.first.X < b.first.X) : (a.first.Z < b.first.Z);
        });

        RunDagCutDryRun(
            modelData.m_Nodes,
            modelData.m_GroupInfos,
            compInfos,
            rootPageCount,
            worldMats,
            activeCellDraws,
            hugeLandmarkDraws,
            "StaticHLOD");
        activeCellDraws.clear();
        hugeLandmarkDraws.clear();

        if (cookOpts.HlodDryRunDagCut)
        {
            Utility::Printf(
                "[cook-hlod] Dry-Run Draw Bucketing: total=%u dyn=%u huge=%u (maxDiag=%.1fm) sparseCell=%u eligibleCells=%zu\n",
                audit.TotalDraws,
                audit.DynamicDrawsSkipped,
                audit.HugeLandmarkDrawsSkipped,
                audit.MaxHugeLandmarkDiag,
                audit.SparseCellDrawsSkipped,
                activeCells.size());
            cleanup();
            return true;
        }

        if (activeCells.empty())
        {
            Utility::Printf("[cook-hlod] No eligible spatial cells (>=4 draws) for static HLOD.\n");
            cleanup();
            return false;
        }

        std::vector<std::vector<uint8_t>> rootPageBuffers(rootPageCount);
        std::vector<char> compScratch;
        for (uint32_t p = 0u; p < rootPageCount; ++p)
        {
            const PageCompressionInfo& ci = compInfos[p];
            compScratch.resize(ci.CompressedSize);
            if (!ReadExactAt(hSrc, header.geometryBlobOffset + ci.CompressedOffset, compScratch.data(), ci.CompressedSize))
            {
                Utility::Printf("[cook-hlod] Failed reading root page %u.\n", p);
                cleanup();
                return false;
            }
            rootPageBuffers[p].resize(kPageSizeInBytes);
            const int decoded = LZ4_decompress_safe(
                compScratch.data(),
                reinterpret_cast<char*>(rootPageBuffers[p].data()),
                static_cast<int>(ci.CompressedSize),
                static_cast<int>(kPageSizeInBytes));
            if (decoded != static_cast<int>(kPageSizeInBytes))
            {
                Utility::Printf("[cook-hlod] Failed decompressing root page %u (decoded=%d).\n", p, decoded);
                cleanup();
                return false;
            }
        }

        // Keep hSrc open for optional on-demand 1-hop/2-hop ordinary page reads on tall-cluster upper domes.
        std::unordered_map<uint32_t, std::vector<uint8_t>> ordPageCache;
        uint64_t ordPagesReadCount = 0u;
        uint64_t ordCompBytesRead = 0u;
        auto getGroupBlob = [&](uint32_t gid, const uint8_t*& outPtr, uint32_t& outSize) -> bool
        {
            outPtr = nullptr;
            outSize = 0u;
            if (gid >= modelData.m_GroupInfos.size())
                return false;
            const GroupMetadata& gm = modelData.m_GroupInfos[gid];
            if (gm.OffsetInPage + gm.SizeBytes > kPageSizeInBytes)
                return false;
            if (gm.PageIndex < rootPageCount)
            {
                outPtr = rootPageBuffers[gm.PageIndex].data() + gm.OffsetInPage;
                outSize = gm.SizeBytes;
                return true;
            }
            if (gm.PageIndex >= compInfos.size() || hSrc == INVALID_HANDLE_VALUE)
                return false;
            auto it = ordPageCache.find(gm.PageIndex);
            if (it == ordPageCache.end())
            {
                const PageCompressionInfo& ci = compInfos[gm.PageIndex];
                compScratch.resize(ci.CompressedSize);
                if (!ReadExactAt(hSrc, header.geometryBlobOffset + ci.CompressedOffset, compScratch.data(), ci.CompressedSize))
                    return false;
                std::vector<uint8_t> pageBuf(kPageSizeInBytes);
                const int decoded = LZ4_decompress_safe(
                    compScratch.data(),
                    reinterpret_cast<char*>(pageBuf.data()),
                    static_cast<int>(ci.CompressedSize),
                    static_cast<int>(kPageSizeInBytes));
                if (decoded != static_cast<int>(kPageSizeInBytes))
                    return false;
                ++ordPagesReadCount;
                ordCompBytesRead += ci.CompressedSize;
                it = ordPageCache.emplace(gm.PageIndex, std::move(pageBuf)).first;
            }
            outPtr = it->second.data() + gm.OffsetInPage;
            outSize = gm.SizeBytes;
            return true;
        };

        const float upperDomeY = cookOpts.HlodUpperDomeYMeters;
        uint32_t effectiveUpperHops = std::min<uint32_t>(cookOpts.HlodUpperRefineHops, 2u);
        const float coarseMinDiag = cookOpts.HlodCoarseMinDiagMeters;
        const float coarseTriSizeThresh = cookOpts.HlodCoarseTriSizeMeters;
        const uint32_t maxCoarseHops = std::min<uint32_t>(cookOpts.HlodCoarseRefineMaxHops, 3u);
        constexpr uint64_t kMaxOrdCompBytes = 512ull * 1024ull * 1024ull;

        // Zero-ordinary-page 1-hop exact dry-run for tall-cluster Upper-Dome draws & universal coarse-triSize thresholds.
        {
            uint32_t uDraws = 0u, uRootMeshlets = 0u, uWithRefine = 0u, uAlreadyLod0 = 0u;
            std::unordered_set<uint32_t> uRefGroups, uOrdPages;
            uint64_t uCompBytes = 0u;
            std::vector<uint32_t> tmpLeaves;
            struct CoarseDrawDryRun
            {
                uint32_t ClusterId = 0u;
                uint32_t FlatDrawIdx = 0u;
                float Diag = 0.0f;
                float MaxY = 0.0f;
                uint32_t RootTris = 0u;
                float RootTriSize = 0.0f;
                uint32_t RootMeshlets = 0u;
                uint32_t WithRefine = 0u;
                uint32_t OrdPages = 0u;
                uint64_t CompBytes = 0u;
            };
            std::vector<CoarseDrawDryRun> coarseDraws;

            constexpr float kCoarseThresholds[5] = { 4.00f, 2.50f, 1.50f, 1.00f, 0.75f };
            struct ThresholdAgg
            {
                uint32_t Draws = 0u;
                uint32_t WithRefine = 0u;
                std::unordered_set<uint32_t> RefGroups;
                std::unordered_set<uint32_t> OrdPages;
                uint64_t CompBytes = 0u;
            };
            ThresholdAgg thAgg[5];

            for (size_t cellIdx = 0u; cellIdx < activeCells.size(); ++cellIdx)
            {
                const auto& draws = activeCells[cellIdx].second;
                float cMinY = std::numeric_limits<float>::max();
                float cMaxY = std::numeric_limits<float>::lowest();
                for (const DrawEntry& e : draws)
                {
                    cMinY = std::min(cMinY, e.WorldMin[1]);
                    cMaxY = std::max(cMaxY, e.WorldMax[1]);
                }
                const bool isTall = ((cMaxY - cMinY) >= 35.0f);
                for (const DrawEntry& e : draws)
                {
                    const float dx = e.WorldMax[0] - e.WorldMin[0];
                    const float dy = e.WorldMax[1] - e.WorldMin[1];
                    const float dz = e.WorldMax[2] - e.WorldMin[2];
                    const float diag = std::sqrt(dx * dx + dy * dy + dz * dz);
                    const bool isUpperDraw = isTall && (e.WorldMax[1] > upperDomeY);

                    tmpLeaves.clear();
                    CollectCoarseLeafGroups(modelData.m_Nodes, e.RootNodeIdx, tmpLeaves);
                    uint32_t dRootM = 0u;
                    uint32_t dRootTris = 0u;
                    uint32_t dWithRefine = 0u;
                    std::unordered_set<uint32_t> dRefGroups, dOrdPages;
                    uint64_t dCompBytes = 0u;

                    for (uint32_t gid : tmpLeaves)
                    {
                        if (gid >= modelData.m_GroupInfos.size())
                            continue;
                        const GroupMetadata& gm = modelData.m_GroupInfos[gid];
                        if (gm.PageIndex >= rootPageCount || gm.OffsetInPage + gm.SizeBytes > kPageSizeInBytes)
                            continue;
                        const uint8_t* bp = rootPageBuffers[gm.PageIndex].data() + gm.OffsetInPage;
                        if (gm.SizeBytes < sizeof(GroupHeader))
                            continue;
                        GroupHeader gHdr{};
                        std::memcpy(&gHdr, bp, sizeof(GroupHeader));
                        if (sizeof(GroupHeader) + static_cast<uint64_t>(gHdr.MeshletCount) * sizeof(MeshletHeader) > gm.SizeBytes)
                            continue;
                        for (uint32_t mi = 0u; mi < gHdr.MeshletCount; ++mi)
                        {
                            MeshletHeader mh{};
                            std::memcpy(&mh, bp + sizeof(GroupHeader) + mi * sizeof(MeshletHeader), sizeof(MeshletHeader));
                            if ((mh.PSOFlags & (PSOFlags::kAlphaBlend | PSOFlags::kHasSkin)) != 0u)
                                continue;
                            ++dRootM;
                            dRootTris += static_cast<uint32_t>(mh.TriangleCountMinusOne) + 1u;
                            if (isUpperDraw)
                                ++uRootMeshlets;
                            if (mh.RefineGroupIndex == UINT32_MAX || mh.RefineGroupIndex >= modelData.m_GroupInfos.size())
                            {
                                if (isUpperDraw)
                                    ++uAlreadyLod0;
                                continue;
                            }
                            ++dWithRefine;
                            dRefGroups.insert(mh.RefineGroupIndex);
                            if (isUpperDraw)
                            {
                                ++uWithRefine;
                                uRefGroups.insert(mh.RefineGroupIndex);
                            }
                            const uint32_t rp = modelData.m_GroupInfos[mh.RefineGroupIndex].PageIndex;
                            if (rp >= rootPageCount && rp < compInfos.size())
                            {
                                if (dOrdPages.insert(rp).second)
                                    dCompBytes += compInfos[rp].CompressedSize;
                                if (isUpperDraw && uOrdPages.insert(rp).second)
                                    uCompBytes += compInfos[rp].CompressedSize;
                            }
                        }
                    }
                    if (isUpperDraw)
                        ++uDraws;

                    const float rootTriSize = (dRootTris > 0u) ? (diag / std::sqrt(static_cast<float>(dRootTris))) : 0.0f;
                    if (diag >= coarseMinDiag)
                    {
                        for (int ti = 0; ti < 5; ++ti)
                        {
                            if (rootTriSize > kCoarseThresholds[ti])
                            {
                                ThresholdAgg& a = thAgg[ti];
                                ++a.Draws;
                                a.WithRefine += dWithRefine;
                                for (uint32_t rg : dRefGroups)
                                    a.RefGroups.insert(rg);
                                for (uint32_t pg : dOrdPages)
                                {
                                    if (a.OrdPages.insert(pg).second)
                                        a.CompBytes += compInfos[pg].CompressedSize;
                                }
                            }
                        }
                        if (dWithRefine > 0u && rootTriSize > 0.75f)
                            coarseDraws.push_back({ static_cast<uint32_t>(cellIdx), e.FlatDrawIdx, diag, e.WorldMax[1], dRootTris, rootTriSize, dRootM, dWithRefine, static_cast<uint32_t>(dOrdPages.size()), dCompBytes });
                    }
                }
            }

            const double uCompMiB = static_cast<double>(uCompBytes) / (1024.0 * 1024.0);
            Utility::Printf(
                "[cook-hlod] 1-Hop Exact Dry-Run (Tall Upper Y>%.1fm): draws=%u rootMeshlets=%u withRefine=%u lod0=%u uniqRefGroups=%zu ordPages=%zu compRead=%.2f MiB uncomp=%.2f MiB\n",
                upperDomeY, uDraws, uRootMeshlets, uWithRefine, uAlreadyLod0, uRefGroups.size(), uOrdPages.size(),
                uCompMiB, static_cast<double>(uOrdPages.size()) * 0.25);
            if (effectiveUpperHops > 0u && uCompMiB > 512.0)
            {
                Utility::Printf("[cook-hlod] WARNING: Upper-dome 1-hop compRead %.2f MiB > 512 MiB cap; disabling upper refinement.\n", uCompMiB);
                effectiveUpperHops = 0u;
            }

            Utility::Printf(
                "[cook-hlod] Coarse-TriSize 1-Hop Exact Dry-Run (diag>=%.1fm, triSize>T, zero ord-page IO):\n"
                "  Threshold | Draws | WithRefine | UniqRefGrps | OrdPages | CompMiB | UncompMiB\n",
                coarseMinDiag);
            for (int ti = 0; ti < 5; ++ti)
            {
                const ThresholdAgg& a = thAgg[ti];
                Utility::Printf(
                    "  %6.2fm   | %5u | %10u | %11zu | %8zu | %7.2f | %9.2f\n",
                    kCoarseThresholds[ti], a.Draws, a.WithRefine, a.RefGroups.size(), a.OrdPages.size(),
                    static_cast<double>(a.CompBytes) / (1024.0 * 1024.0),
                    static_cast<double>(a.OrdPages.size()) * 0.25);
            }

            if (!coarseDraws.empty())
            {
                std::sort(coarseDraws.begin(), coarseDraws.end(), [](const auto& a, const auto& b) { return a.RootTriSize > b.RootTriSize; });
                const size_t topC = std::min<size_t>(12u, coarseDraws.size());
                Utility::Printf("[cook-hlod] Top %zu coarsest draws (by diag/sqrt(rootTris)):\n", topC);
                for (size_t i = 0u; i < topC; ++i)
                {
                    const auto& cd = coarseDraws[i];
                    Utility::Printf(
                        "  #%2zu cell=%2u draw=%5u diag=%5.2fm rootTris=%4u triSize=%.2fm maxY=%5.1fm 1hopPgs=%u comp=%.1fKiB\n",
                        i + 1u, cd.ClusterId, cd.FlatDrawIdx, cd.Diag, cd.RootTris, cd.RootTriSize, cd.MaxY, cd.OrdPages,
                        static_cast<double>(cd.CompBytes) / 1024.0);
                }
            }
        }

        // Precompute average linear BaseColor per material from sibling <stem>.nyxvt coarsest tail mip.
        std::vector<std::array<float, 3>> matAvgLinearRgb(modelData.m_MaterialConstants.size(), { 0.42f, 0.40f, 0.38f });
        uint32_t matsSampledFromVt = 0u;
        {
            const std::wstring vtPath = stem + L".nyxvt";
            Graphics::NyxVtContainer vtContainer;
            const bool vtOpen = (vtContainer.Open(vtPath, nullptr) == Graphics::NyxVtOpenStatus::Ok);
            std::vector<uint8_t> tailScratch;
            std::unordered_map<uint32_t, std::array<float, 3>> texColorCache;
            std::unordered_set<uint32_t> texColorFailed;

            for (size_t mi = 0; mi < modelData.m_MaterialConstants.size(); ++mi)
            {
                const MaterialConstants& mc = modelData.m_MaterialConstants[mi];
                float baseR = std::clamp(mc.baseColorFactor[0], 0.0f, 1.0f);
                float baseG = std::clamp(mc.baseColorFactor[1], 0.0f, 1.0f);
                float baseB = std::clamp(mc.baseColorFactor[2], 0.0f, 1.0f);

                bool gotTexColor = false;
                if (vtOpen)
                {
                    const uint32_t bindStart = mc.TextureBindingStartIndex;
                    const uint32_t bindEnd = std::min<uint32_t>(
                        bindStart + mc.TextureBindingCount,
                        static_cast<uint32_t>(matBindings.size()));
                    for (uint32_t bi = bindStart; bi < bindEnd; ++bi)
                    {
                        if (matBindings[bi].Usage != MATERIAL_TEXTURE_USAGE_BASE_COLOR)
                            continue;
                        const uint32_t texId = matBindings[bi].TextureId;
                        if (texId == MATERIAL_INVALID_TEXTURE_ID || texColorFailed.count(texId) != 0u)
                            break;
                        auto cacheIt = texColorCache.find(texId);
                        if (cacheIt != texColorCache.end())
                        {
                            baseR *= cacheIt->second[0];
                            baseG *= cacheIt->second[1];
                            baseB *= cacheIt->second[2];
                            gotTexColor = true;
                            ++matsSampledFromVt;
                            break;
                        }
                        float avgRgb[3] = {};
                        if (SampleNyxVtTextureAverageLinearRgb(vtContainer, texId, avgRgb, tailScratch))
                        {
                            texColorCache[texId] = { avgRgb[0], avgRgb[1], avgRgb[2] };
                            baseR *= avgRgb[0];
                            baseG *= avgRgb[1];
                            baseB *= avgRgb[2];
                            gotTexColor = true;
                            ++matsSampledFromVt;
                        }
                        else
                        {
                            texColorFailed.insert(texId);
                        }
                        break;
                    }
                }
                if (!gotTexColor && mc.TextureBindingCount > 0u && baseR > 0.98f && baseG > 0.98f && baseB > 0.98f)
                {
                    baseR = 0.42f;
                    baseG = 0.40f;
                    baseB = 0.38f;
                }
                matAvgLinearRgb[mi] = { baseR, baseG, baseB };
            }
            Utility::Printf(
                "[cook-hlod] Sampled real BaseColor from .nyxvt for %u/%zu materials (vtOpen=%d)\n",
                matsSampledFromVt, modelData.m_MaterialConstants.size(), vtOpen ? 1 : 0);
        }

        std::vector<StaticHlodClusterDesc> outClusters;
        std::vector<uint32_t> outChildDraws;
        std::vector<StaticHlodVertex> outVertices;
        std::vector<uint32_t> outIndices;

        std::vector<StaticHlodVertex> rawVerts;
        std::vector<uint32_t> rawIndices;
        std::vector<uint32_t> protectedRawIndices;
        std::vector<uint32_t> childDrawIds;
        std::vector<uint32_t> groupLeafList;

        MaterialConstants fallbackMat{};
        fallbackMat.baseColorFactor[0] = 0.42f;
        fallbackMat.baseColorFactor[1] = 0.40f;
        fallbackMat.baseColorFactor[2] = 0.38f;
        fallbackMat.baseColorFactor[3] = 1.0f;
        fallbackMat.roughnessFactor = 0.80f;
        fallbackMat.metallicFactor = 0.04f;

        uint32_t simpStrictCount = 0u;
        uint32_t simpRelaxedCount = 0u;
        uint32_t simpSloppyCount = 0u;
        uint64_t totalRawTris = 0u;
        uint64_t totalWeldedTris = 0u;
        uint64_t totalFinalTris = 0u;
        uint64_t totalOpenEdgesPre = 0u;
        uint64_t totalOpenEdgesPost = 0u;
        uint64_t totalPosOpenEdges = 0u;
        uint64_t totalCrossMatTris = 0u;

        struct DomeMatStat
        {
            uint32_t Tris = 0u;
            bool HasBaseTex = false;
            uint32_t BaseUvSet = 0u;
            bool AlphaTest = false;
            bool TwoSided = false;
        };
        struct DomeRegionStat
        {
            uint32_t Tris = 0u;
            uint32_t AlphaTestTris = 0u;
            uint32_t TwoSidedTris = 0u;
            uint32_t FlipWindingTris = 0u;
            uint32_t HasUv0Tris = 0u;
            uint32_t BaseUsesUv1Tris = 0u;
        };
        struct TallClusterDomeDiag
        {
            uint32_t ClusterId = 0u;
            DomeRegionStat Upper;
            DomeRegionStat Lower;
            std::unordered_map<uint32_t, DomeMatStat> UpperMats;
        };
        std::vector<TallClusterDomeDiag> domeDiags;

        uint64_t totalProtectedTris = 0u;
        uint32_t coarseRefined1Hop = 0u;
        uint32_t coarseRefined2Hop = 0u;
        uint32_t coarseRefined3Hop = 0u;
        uint32_t coarseBudgetCapped = 0u;

        struct ClusterDiag
        {
            uint32_t Id = 0u;
            uint32_t ChildCount = 0u;
            size_t WeldedVerts = 0u;
            size_t PosWeldedVerts = 0u;
            size_t WeldedTris = 0u;
            size_t ProtectedTris = 0u;
            size_t FinalVerts = 0u;
            size_t FinalTris = 0u;
            uint32_t FullOpenEdges = 0u;
            uint32_t PostOpenEdges = 0u;
            uint32_t PosOpenEdges = 0u;
            uint32_t VertOffset = 0u;
            uint32_t VertCount = 0u;
            float SizeX = 0.0f;
            float SizeY = 0.0f;
            float SizeZ = 0.0f;
            const char* Mode = "keep";
        };
        std::vector<ClusterDiag> clusterDiags;
        clusterDiags.reserve(activeCells.size());
        struct Pos3 { float p[3]; };
        std::vector<Pos3> tmpPositions;

        for (size_t cellIdx = 0u; cellIdx < activeCells.size(); ++cellIdx)
        {
            const auto& draws = activeCells[cellIdx].second;
            float cMin[3] = { std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max() };
            float cMax[3] = { std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest() };
            for (const DrawEntry& e : draws)
            {
                for (int k = 0; k < 3; ++k)
                {
                    cMin[k] = std::min(cMin[k], e.WorldMin[k]);
                    cMax[k] = std::max(cMax[k], e.WorldMax[k]);
                }
            }

            rawVerts.clear();
            rawIndices.clear();
            protectedRawIndices.clear();
            childDrawIds.clear();
            childDrawIds.reserve(draws.size());

            const bool trackDomeDiag = ((cMax[1] - cMin[1]) >= 35.0f);
            TallClusterDomeDiag curDomeDiag{};

            for (const DrawEntry& e : draws)
            {
                groupLeafList.clear();
                CollectCoarseLeafGroups(modelData.m_Nodes, e.RootNodeIdx, groupLeafList);
                if (groupLeafList.empty())
                {
                    ++audit.EmptyLeafDrawsSkipped;
                    continue;
                }

                // Child-hide coverage contract: never silently hide draws that did not contribute
                // proxy geometry unless explicitly opted in via HlodCullDebrisDiagMeters (> 0).
                const float edX = e.WorldMax[0] - e.WorldMin[0];
                const float edY = e.WorldMax[1] - e.WorldMin[1];
                const float edZ = e.WorldMax[2] - e.WorldMin[2];
                const float eDiag = std::sqrt(edX * edX + edY * edY + edZ * edZ);
                if (cookOpts.HlodCullDebrisDiagMeters > 0.0f && eDiag < cookOpts.HlodCullDebrisDiagMeters)
                {
                    childDrawIds.push_back(e.FlatDrawIdx);
                    ++audit.MicroDebrisHiddenWithoutProxy;
                    continue;
                }

                const Matrix4 worldM = (e.MatrixIdx < worldMats.size()) ? worldMats[e.MatrixIdx] : Matrix4(kIdentity);
                const Matrix3 m3 = worldM.Get3x3();
                const float det = static_cast<float>(Dot(m3.GetX(), Cross(m3.GetY(), m3.GetZ())));
                const bool flipWinding = (det < 0.0f);
                const Matrix3 nrmM = InverseTranspose(m3);
                const Vector3 worldT = Vector3(worldM.GetW());

                bool drawContributed = false;
                bool drawSawOpaque = false;
                bool drawSawAlphaBlend = false;
                const bool isUpperDomeDraw = trackDomeDiag && (e.WorldMax[1] > upperDomeY);

                // Compute RootOnly triangle count for universal coarse-landmark criterion (diag/sqrt(tris)).
                uint32_t drawRootTris = 0u;
                if (coarseTriSizeThresh > 0.0f && maxCoarseHops > 0u)
                {
                    for (uint32_t gid : groupLeafList)
                    {
                        if (gid >= modelData.m_GroupInfos.size())
                            continue;
                        const GroupMetadata& gm = modelData.m_GroupInfos[gid];
                        if (gm.PageIndex >= rootPageCount || gm.OffsetInPage + gm.SizeBytes > kPageSizeInBytes)
                            continue;
                        const uint8_t* bp = rootPageBuffers[gm.PageIndex].data() + gm.OffsetInPage;
                        if (gm.SizeBytes < sizeof(GroupHeader))
                            continue;
                        GroupHeader gHdr{};
                        std::memcpy(&gHdr, bp, sizeof(GroupHeader));
                        if (sizeof(GroupHeader) + static_cast<uint64_t>(gHdr.MeshletCount) * sizeof(MeshletHeader) > gm.SizeBytes)
                            continue;
                        for (uint32_t mi = 0u; mi < gHdr.MeshletCount; ++mi)
                        {
                            MeshletHeader mh{};
                            std::memcpy(&mh, bp + sizeof(GroupHeader) + mi * sizeof(MeshletHeader), sizeof(MeshletHeader));
                            if ((mh.PSOFlags & (PSOFlags::kAlphaBlend | PSOFlags::kHasSkin)) != 0u)
                                continue;
                            drawRootTris += static_cast<uint32_t>(mh.TriangleCountMinusOne) + 1u;
                        }
                    }
                }
                const float drawRootTriSize = (drawRootTris > 0u) ? (eDiag / std::sqrt(static_cast<float>(drawRootTris))) : 0.0f;
                const bool needCoarseRefine = (coarseTriSizeThresh > 0.0f && maxCoarseHops > 0u && eDiag >= coarseMinDiag && drawRootTriSize > coarseTriSizeThresh);
                const bool needUpperRefine = isUpperDomeDraw && (effectiveUpperHops > 0u);
                const bool protectThisDraw = (isUpperDomeDraw && cookOpts.HlodProtectUpperDome) || (needCoarseRefine && cookOpts.HlodProtectCoarseRefined);

                struct ExpandedMeshlet
                {
                    const uint8_t* BlobPtr = nullptr;
                    uint32_t GroupBytes = 0u;
                    MeshletHeader Header{};
                };
                std::vector<ExpandedMeshlet> expandedMeshlets;
                if (needCoarseRefine || needUpperRefine)
                {
                    const uint32_t drawMaxHops = std::max(needCoarseRefine ? maxCoarseHops : 0u, needUpperRefine ? effectiveUpperHops : 0u);
                    std::vector<uint32_t> frontier = groupLeafList;
                    std::vector<uint32_t> nextFrontier;
                    std::unordered_set<uint32_t> visitedGroups(groupLeafList.begin(), groupLeafList.end());
                    uint32_t hopsExpanded = 0u;
                    uint32_t keptTris = 0u;
                    bool hitBudgetCap = false;

                    for (uint32_t hop = 0u; hop <= drawMaxHops && !frontier.empty(); ++hop)
                    {
                        bool forceStopHere = (hop == drawMaxHops);
                        if (!forceStopHere && hop >= 1u && (!needUpperRefine || hop >= effectiveUpperHops))
                        {
                            uint32_t frontierTris = 0u;
                            for (uint32_t gid : frontier)
                            {
                                const uint8_t* bp = nullptr;
                                uint32_t gBytes = 0u;
                                if (!getGroupBlob(gid, bp, gBytes) || gBytes < sizeof(GroupHeader))
                                    continue;
                                GroupHeader gHdr{};
                                std::memcpy(&gHdr, bp, sizeof(GroupHeader));
                                if (sizeof(GroupHeader) + static_cast<uint64_t>(gHdr.MeshletCount) * sizeof(MeshletHeader) > gBytes)
                                    continue;
                                for (uint32_t mi = 0u; mi < gHdr.MeshletCount; ++mi)
                                {
                                    MeshletHeader mh{};
                                    std::memcpy(&mh, bp + sizeof(GroupHeader) + mi * sizeof(MeshletHeader), sizeof(MeshletHeader));
                                    if ((mh.PSOFlags & (PSOFlags::kAlphaBlend | PSOFlags::kHasSkin)) != 0u)
                                        continue;
                                    frontierTris += static_cast<uint32_t>(mh.TriangleCountMinusOne) + 1u;
                                }
                            }
                            const uint32_t totalCurTris = keptTris + frontierTris;
                            const float curTriSize = (totalCurTris > 0u) ? (eDiag / std::sqrt(static_cast<float>(totalCurTris))) : 0.0f;
                            if (curTriSize <= coarseTriSizeThresh)
                                forceStopHere = true;
                        }
                        if (!forceStopHere && ordCompBytesRead >= kMaxOrdCompBytes)
                        {
                            forceStopHere = true;
                            hitBudgetCap = true;
                        }

                        nextFrontier.clear();
                        bool expandedAnyThisHop = false;
                        for (uint32_t gid : frontier)
                        {
                            const uint8_t* bp = nullptr;
                            uint32_t gBytes = 0u;
                            if (!getGroupBlob(gid, bp, gBytes) || gBytes < sizeof(GroupHeader))
                                continue;
                            GroupHeader gHdr{};
                            std::memcpy(&gHdr, bp, sizeof(GroupHeader));
                            if (sizeof(GroupHeader) + static_cast<uint64_t>(gHdr.MeshletCount) * sizeof(MeshletHeader) > gBytes)
                                continue;
                            for (uint32_t mi = 0u; mi < gHdr.MeshletCount; ++mi)
                            {
                                MeshletHeader mh{};
                                std::memcpy(&mh, bp + sizeof(GroupHeader) + mi * sizeof(MeshletHeader), sizeof(MeshletHeader));
                                if (!forceStopHere && mh.RefineGroupIndex != UINT32_MAX && mh.RefineGroupIndex < modelData.m_GroupInfos.size())
                                {
                                    const uint8_t* childBp = nullptr;
                                    uint32_t childBytes = 0u;
                                    if (getGroupBlob(mh.RefineGroupIndex, childBp, childBytes))
                                    {
                                        if (visitedGroups.insert(mh.RefineGroupIndex).second)
                                        {
                                            nextFrontier.push_back(mh.RefineGroupIndex);
                                            expandedAnyThisHop = true;
                                        }
                                        continue;
                                    }
                                }
                                expandedMeshlets.push_back({ bp, gBytes, mh });
                                if ((mh.PSOFlags & (PSOFlags::kAlphaBlend | PSOFlags::kHasSkin)) == 0u)
                                    keptTris += static_cast<uint32_t>(mh.TriangleCountMinusOne) + 1u;
                            }
                        }
                        if (expandedAnyThisHop)
                            ++hopsExpanded;
                        frontier.swap(nextFrontier);
                    }
                    if (needCoarseRefine)
                    {
                        if (hopsExpanded == 1u) ++coarseRefined1Hop;
                        else if (hopsExpanded == 2u) ++coarseRefined2Hop;
                        else if (hopsExpanded >= 3u) ++coarseRefined3Hop;
                        if (hitBudgetCap) ++coarseBudgetCapped;
                    }
                }
                else
                {
                    for (uint32_t gid : groupLeafList)
                    {
                        const uint8_t* bp = nullptr;
                        uint32_t gBytes = 0u;
                        if (!getGroupBlob(gid, bp, gBytes) || gBytes < sizeof(GroupHeader))
                            continue;
                        GroupHeader gHdr{};
                        std::memcpy(&gHdr, bp, sizeof(GroupHeader));
                        if (sizeof(GroupHeader) + static_cast<uint64_t>(gHdr.MeshletCount) * sizeof(MeshletHeader) > gBytes)
                            continue;
                        for (uint32_t mi = 0u; mi < gHdr.MeshletCount; ++mi)
                        {
                            MeshletHeader mh{};
                            std::memcpy(&mh, bp + sizeof(GroupHeader) + mi * sizeof(MeshletHeader), sizeof(MeshletHeader));
                            expandedMeshlets.push_back({ bp, gBytes, mh });
                        }
                    }
                }

                for (const ExpandedMeshlet& em : expandedMeshlets)
                {
                    const uint8_t* blobPtr = em.BlobPtr;
                    const uint32_t groupBytes = em.GroupBytes;
                    const MeshletHeader& mh = em.Header;
                    {
                        if ((mh.PSOFlags & PSOFlags::kAlphaBlend) != 0u)
                        {
                            drawSawAlphaBlend = true;
                            continue;
                        }
                        if ((mh.PSOFlags & PSOFlags::kHasSkin) != 0u)
                            continue;

                        const uint32_t vCount = static_cast<uint32_t>(mh.VertexCountMinusOne) + 1u;
                        const uint32_t tCount = static_cast<uint32_t>(mh.TriangleCountMinusOne) + 1u;
                        if (vCount == 0u || vCount > MESHLET_MAX_VERTICES || tCount == 0u || tCount > MESHLET_MAX_TRIANGLES)
                            continue;
                        if (mh.PositionOffset + kCompressed1HeaderBytes > groupBytes ||
                            mh.AttributeOffset > groupBytes ||
                            mh.TriangleOffset + tCount * 3u > groupBytes)
                            continue;

                        const Compressed1HeaderCPU posHdr = ParseCompressed1Header(blobPtr + mh.PositionOffset);
                        float localPos[MESHLET_MAX_VERTICES][3] = {};
                        for (uint32_t vi = 0u; vi < vCount; ++vi)
                            DecodeCompressed1Position(blobPtr + mh.PositionOffset, groupBytes - mh.PositionOffset, posHdr, vi, localPos[vi]);

                        uint32_t cursor = mh.AttributeOffset;
                        float localUv0[MESHLET_MAX_VERTICES][2] = {};
                        bool hasUv0 = false;
                        if ((mh.PSOFlags & PSOFlags::kHasUV0) != 0u && cursor + kCompressedUvHeaderBytes <= groupBytes)
                        {
                            const CompressedUvHeaderCPU uvHdr = ParseCompressedUvHeader(blobPtr + cursor);
                            for (uint32_t vi = 0u; vi < vCount; ++vi)
                                DecodeCompressedUv(blobPtr + cursor, groupBytes - cursor, uvHdr, vi, localUv0[vi]);
                            hasUv0 = true;
                            cursor += GetCompressedUvBlockAlignedBytes(vCount, uvHdr.strideBits);
                        }
                        if ((mh.PSOFlags & PSOFlags::kHasUV1) != 0u && cursor + kCompressedUvHeaderBytes <= groupBytes)
                        {
                            const CompressedUvHeaderCPU uv1Hdr = ParseCompressedUvHeader(blobPtr + cursor);
                            cursor += GetCompressedUvBlockAlignedBytes(vCount, uv1Hdr.strideBits);
                        }
                        if ((mh.PSOFlags & PSOFlags::kHasLmUv) != 0u && cursor + kCompressedUvHeaderBytes <= groupBytes)
                        {
                            const CompressedUvHeaderCPU lmHdr = ParseCompressedUvHeader(blobPtr + cursor);
                            cursor += GetCompressedUvBlockAlignedBytes(vCount, lmHdr.strideBits);
                        }

                        float localNrm[MESHLET_MAX_VERTICES][3] = {};
                        if ((mh.PSOFlags & PSOFlags::kHasNormal) != 0u && cursor < groupBytes)
                        {
                            if ((mh.PSOFlags & PSOFlags::kHasTangent) != 0u && cursor + vCount * 4u <= groupBytes)
                            {
                                float unusedTan[4];
                                for (uint32_t vi = 0u; vi < vCount; ++vi)
                                {
                                    uint32_t packed = 0u;
                                    std::memcpy(&packed, blobPtr + cursor + vi * 4u, 4u);
                                    DecodeNormalTangent32(packed, localNrm[vi], unusedTan);
                                }
                            }
                            else
                            {
                                for (uint32_t vi = 0u; vi < vCount; ++vi)
                                    DecodeOct21NormalFromStream(blobPtr + cursor, groupBytes - cursor, vi, localNrm[vi]);
                            }
                        }
                        else
                        {
                            for (uint32_t vi = 0u; vi < vCount; ++vi)
                            {
                                localNrm[vi][0] = 0.0f;
                                localNrm[vi][1] = 1.0f;
                                localNrm[vi][2] = 0.0f;
                            }
                        }

                        const bool hasMat = (mh.MaterialBufferIndex < modelData.m_MaterialConstants.size());
                        const MaterialConstants& mat = hasMat
                            ? modelData.m_MaterialConstants[mh.MaterialBufferIndex]
                            : fallbackMat;
                        const float fallbackRgb[3] = { 0.42f, 0.40f, 0.38f };
                        const float* matRgb = hasMat ? matAvgLinearRgb[mh.MaterialBufferIndex].data() : fallbackRgb;
                        const uint32_t colorAo = PackBaseColorSrgb8Ao8(matRgb, 1.0f);
                        const uint32_t matIdx16 = (hasMat && mh.MaterialBufferIndex < kStaticHlodInvalidMaterial)
                            ? static_cast<uint32_t>(mh.MaterialBufferIndex)
                            : static_cast<uint32_t>(kStaticHlodInvalidMaterial);
                        uint32_t vFlags = 0u;
                        if (hasUv0)
                            vFlags |= kStaticHlodVertFlagHasUv0;
                        if ((mh.PSOFlags & PSOFlags::kAlphaTest) != 0u)
                            vFlags |= kStaticHlodVertFlagAlphaTest;
                        if ((mh.PSOFlags & PSOFlags::kTwoSided) != 0u)
                            vFlags |= kStaticHlodVertFlagTwoSided;
                        const uint32_t packedMatSunFlags = matIdx16 | (0xFFu << 16u) | (vFlags << 24u);

                        bool matHasBaseTex = false;
                        uint32_t matBaseUvSet = 0u;
                        if (trackDomeDiag && hasMat)
                        {
                            const uint32_t bStart = mat.TextureBindingStartIndex;
                            const uint32_t bEnd = std::min<uint32_t>(bStart + mat.TextureBindingCount, static_cast<uint32_t>(matBindings.size()));
                            for (uint32_t bi = bStart; bi < bEnd; ++bi)
                            {
                                if (matBindings[bi].Usage == MATERIAL_TEXTURE_USAGE_BASE_COLOR)
                                {
                                    matHasBaseTex = (matBindings[bi].TextureId != MATERIAL_INVALID_TEXTURE_ID);
                                    matBaseUvSet = matBindings[bi].UvSet;
                                    break;
                                }
                            }
                        }

                        const uint32_t baseV = static_cast<uint32_t>(rawVerts.size());
                        rawVerts.resize(baseV + vCount);
                        for (uint32_t vi = 0u; vi < vCount; ++vi)
                        {
                            StaticHlodVertex& dst = rawVerts[baseV + vi];
                            const Vector3 wp = m3 * Vector3(localPos[vi][0], localPos[vi][1], localPos[vi][2]) + worldT;
                            dst.Pos[0] = static_cast<float>(wp.GetX());
                            dst.Pos[1] = static_cast<float>(wp.GetY());
                            dst.Pos[2] = static_cast<float>(wp.GetZ());

                            const Vector3 wn = Normalize(nrmM * Vector3(localNrm[vi][0], localNrm[vi][1], localNrm[vi][2]));
                            const float nArr[3] = {
                                static_cast<float>(wn.GetX()),
                                static_cast<float>(wn.GetY()),
                                static_cast<float>(wn.GetZ())
                            };
                            dst.PackedOctNormal = PackOctahedralNormal16x2(nArr);
                            dst.BaseColorSrgb8Ao8 = colorAo;
                            dst.RoughMetalFlags = packedMatSunFlags;
                            dst.AtlasUv[0] = hasUv0 ? localUv0[vi][0] : 0.0f;
                            dst.AtlasUv[1] = hasUv0 ? localUv0[vi][1] : 0.0f;
                        }

                        if (trackDomeDiag)
                        {
                            const uint8_t* triPtrDiag = blobPtr + mh.TriangleOffset;
                            for (uint32_t ti = 0u; ti < tCount; ++ti)
                            {
                                const uint32_t i0 = baseV + triPtrDiag[ti * 3u + 0u];
                                const uint32_t i1 = baseV + triPtrDiag[ti * 3u + 1u];
                                const uint32_t i2 = baseV + triPtrDiag[ti * 3u + 2u];
                                const float cy = (rawVerts[i0].Pos[1] + rawVerts[i1].Pos[1] + rawVerts[i2].Pos[1]) * (1.0f / 3.0f);
                                const bool isUpper = (cy > 25.0f);
                                DomeRegionStat& rs = isUpper ? curDomeDiag.Upper : curDomeDiag.Lower;
                                ++rs.Tris;
                                if ((mh.PSOFlags & PSOFlags::kAlphaTest) != 0u) ++rs.AlphaTestTris;
                                if ((mh.PSOFlags & PSOFlags::kTwoSided) != 0u) ++rs.TwoSidedTris;
                                if (flipWinding) ++rs.FlipWindingTris;
                                if (hasUv0) ++rs.HasUv0Tris;
                                if (matHasBaseTex && matBaseUvSet != 0u) ++rs.BaseUsesUv1Tris;
                                if (isUpper)
                                {
                                    DomeMatStat& ms = curDomeDiag.UpperMats[matIdx16];
                                    ++ms.Tris;
                                    ms.HasBaseTex = matHasBaseTex;
                                    ms.BaseUvSet = matBaseUvSet;
                                    ms.AlphaTest = ((mh.PSOFlags & PSOFlags::kAlphaTest) != 0u);
                                    ms.TwoSided = ((mh.PSOFlags & PSOFlags::kTwoSided) != 0u);
                                }
                            }
                        }

                        const uint8_t* triPtr = blobPtr + mh.TriangleOffset;
                        std::vector<uint32_t>& targetIdxVec = protectThisDraw ? protectedRawIndices : rawIndices;
                        const size_t oldI = targetIdxVec.size();
                        targetIdxVec.resize(oldI + tCount * 3u);
                        for (uint32_t ti = 0u; ti < tCount; ++ti)
                        {
                            const uint32_t i0 = baseV + triPtr[ti * 3u + 0u];
                            const uint32_t i1 = baseV + triPtr[ti * 3u + 1u];
                            const uint32_t i2 = baseV + triPtr[ti * 3u + 2u];
                            targetIdxVec[oldI + ti * 3u + 0u] = i0;
                            targetIdxVec[oldI + ti * 3u + 1u] = flipWinding ? i2 : i1;
                            targetIdxVec[oldI + ti * 3u + 2u] = flipWinding ? i1 : i2;
                        }
                        drawSawOpaque = true;
                        drawContributed = true;
                    }
                }
                if (drawContributed)
                {
                    childDrawIds.push_back(e.FlatDrawIdx);
                    if (drawSawAlphaBlend && drawSawOpaque)
                        ++audit.MixedAlphaBlendDraws;
                }
                else if (drawSawAlphaBlend)
                {
                    ++audit.PureAlphaBlendDrawsSkipped;
                }
                else
                {
                    ++audit.EmptyLeafDrawsSkipped;
                }
            }

            if (childDrawIds.size() < 4u || (rawIndices.size() + protectedRawIndices.size()) < 1500u * 3u || rawVerts.empty())
            {
                audit.SmallClusterDrawsSkipped += static_cast<uint32_t>(draws.size());
                continue;
            }

            std::vector<uint32_t> allRawIndices;
            allRawIndices.reserve(rawIndices.size() + protectedRawIndices.size());
            allRawIndices.insert(allRawIndices.end(), rawIndices.begin(), rawIndices.end());
            allRawIndices.insert(allRawIndices.end(), protectedRawIndices.begin(), protectedRawIndices.end());

            totalRawTris += static_cast<uint64_t>(allRawIndices.size()) / 3u;

            // Weld identical vertices across BOTH normal and protected upper-dome triangles.
            std::vector<uint32_t> remap(rawVerts.size());
            const size_t uniqueVertCount = meshopt_generateVertexRemap(
                remap.data(), allRawIndices.data(), allRawIndices.size(),
                rawVerts.data(), rawVerts.size(), sizeof(StaticHlodVertex));
            std::vector<StaticHlodVertex> weldedVerts(uniqueVertCount);
            std::vector<uint32_t> weldedIdx(rawIndices.size());
            std::vector<uint32_t> protectedWeldedIdx(protectedRawIndices.size());
            meshopt_remapVertexBuffer(weldedVerts.data(), rawVerts.data(), rawVerts.size(), sizeof(StaticHlodVertex), remap.data());
            if (!rawIndices.empty())
                meshopt_remapIndexBuffer(weldedIdx.data(), rawIndices.data(), rawIndices.size(), remap.data());
            if (!protectedRawIndices.empty())
                meshopt_remapIndexBuffer(protectedWeldedIdx.data(), protectedRawIndices.data(), protectedRawIndices.size(), remap.data());

            totalWeldedTris += static_cast<uint64_t>(allRawIndices.size()) / 3u;

            // Open-border diagnostic: compare full-struct weld vs position-only weld.
            std::vector<uint32_t> allWeldedIdx;
            allWeldedIdx.reserve(weldedIdx.size() + protectedWeldedIdx.size());
            allWeldedIdx.insert(allWeldedIdx.end(), weldedIdx.begin(), weldedIdx.end());
            allWeldedIdx.insert(allWeldedIdx.end(), protectedWeldedIdx.begin(), protectedWeldedIdx.end());
            const uint32_t fullOpenEdges = CountOpenBoundaryEdges(allWeldedIdx);
            tmpPositions.resize(rawVerts.size());
            for (size_t vi = 0; vi < rawVerts.size(); ++vi)
            {
                tmpPositions[vi].p[0] = rawVerts[vi].Pos[0];
                tmpPositions[vi].p[1] = rawVerts[vi].Pos[1];
                tmpPositions[vi].p[2] = rawVerts[vi].Pos[2];
            }
            std::vector<uint32_t> posRemap(rawVerts.size());
            const size_t posUniqueVertCount = meshopt_generateVertexRemap(
                posRemap.data(), allRawIndices.data(), allRawIndices.size(),
                tmpPositions.data(), tmpPositions.size(), sizeof(Pos3));
            std::vector<uint32_t> posIdx(allRawIndices.size());
            meshopt_remapIndexBuffer(posIdx.data(), allRawIndices.data(), allRawIndices.size(), posRemap.data());
            const uint32_t posOpenEdges = CountOpenBoundaryEdges(posIdx);

            const size_t targetIdx = static_cast<size_t>(targetClusterTris) * 3u;
            std::vector<uint32_t> simpIdx = weldedIdx;
            bool usedSloppy = false;
            const char* simpMode = cookOpts.HlodNoSimplify ? "nosimp" : "keep";
            if (!cookOpts.HlodNoSimplify && weldedIdx.size() > targetIdx)
            {
                const float meshScale = std::max(
                    meshopt_simplifyScale(&weldedVerts[0].Pos[0], weldedVerts.size(), sizeof(StaticHlodVertex)),
                    1e-3f);
                const float maxErrMeters = std::clamp(cookOpts.HlodMaxErrorMeters, 0.005f, 0.50f);
                const float normErrStrict = std::clamp(maxErrMeters / meshScale, 0.001f, 0.025f);
                const float normErrRelaxed = std::clamp((maxErrMeters * 2.0f) / meshScale, 0.002f, 0.045f);
                const float normErrSloppy = std::clamp(0.18f / meshScale, 0.002f, 0.015f);
                const unsigned int simpOptions = cookOpts.HlodLockBorder ? meshopt_SimplifyLockBorder : 0u;

                std::vector<uint32_t> scratchIdx(weldedIdx.size());
                float errOut = 0.0f;
                size_t finalCount = meshopt_simplify(
                    scratchIdx.data(), weldedIdx.data(), weldedIdx.size(),
                    &weldedVerts[0].Pos[0], weldedVerts.size(), sizeof(StaticHlodVertex),
                    targetIdx, normErrStrict, simpOptions, &errOut);
                if (finalCount > targetIdx * 2u)
                {
                    const size_t relaxedCount = meshopt_simplify(
                        scratchIdx.data(), weldedIdx.data(), weldedIdx.size(),
                        &weldedVerts[0].Pos[0], weldedVerts.size(), sizeof(StaticHlodVertex),
                        targetIdx, normErrRelaxed, simpOptions, &errOut);
                    if (relaxedCount >= 3u)
                    {
                        finalCount = relaxedCount;
                        simpMode = cookOpts.HlodLockBorder ? "rel-lk" : "relaxed";
                        ++simpRelaxedCount;
                    }
                    else
                    {
                        simpMode = cookOpts.HlodLockBorder ? "str-lk" : "strict";
                        ++simpStrictCount;
                    }
                }
                else
                {
                    simpMode = cookOpts.HlodLockBorder ? "str-lk" : "strict";
                    ++simpStrictCount;
                }
                if (cookOpts.HlodAllowSloppy && finalCount > targetIdx * 3u)
                {
                    float sloppyErr = 0.0f;
                    const size_t sloppyCount = meshopt_simplifySloppy(
                        scratchIdx.data(), weldedIdx.data(), weldedIdx.size(),
                        &weldedVerts[0].Pos[0], weldedVerts.size(), sizeof(StaticHlodVertex),
                        nullptr, targetIdx, normErrSloppy, &sloppyErr);
                    if (sloppyCount >= 3u)
                    {
                        finalCount = sloppyCount;
                        usedSloppy = true;
                        simpMode = "sloppy";
                        ++simpSloppyCount;
                    }
                }
                if (finalCount >= 3u)
                {
                    scratchIdx.resize(finalCount);
                    simpIdx = std::move(scratchIdx);
                }
            }
            if (!protectedWeldedIdx.empty())
                simpIdx.insert(simpIdx.end(), protectedWeldedIdx.begin(), protectedWeldedIdx.end());

            // Compact surviving vertices & optimize vertex cache.
            std::vector<uint32_t> compactMap(weldedVerts.size(), UINT32_MAX);
            std::vector<StaticHlodVertex> finalVerts;
            finalVerts.reserve(weldedVerts.size());
            for (uint32_t& idx : simpIdx)
            {
                if (idx >= weldedVerts.size())
                {
                    idx = 0u;
                    continue;
                }
                if (compactMap[idx] == UINT32_MAX)
                {
                    compactMap[idx] = static_cast<uint32_t>(finalVerts.size());
                    finalVerts.push_back(weldedVerts[idx]);
                }
                idx = compactMap[idx];
            }
            if (finalVerts.empty() || simpIdx.size() < 3u)
                continue;

            // Recompute smooth area-weighted vertex normals whenever sloppy collapse ran.
            if (usedSloppy)
            {
                std::vector<std::array<float, 3>> nrmAccum(finalVerts.size(), { 0.0f, 0.0f, 0.0f });
                for (size_t ti = 0; ti + 2u < simpIdx.size(); ti += 3u)
                {
                    const StaticHlodVertex& v0 = finalVerts[simpIdx[ti + 0u]];
                    const StaticHlodVertex& v1 = finalVerts[simpIdx[ti + 1u]];
                    const StaticHlodVertex& v2 = finalVerts[simpIdx[ti + 2u]];
                    const float e1[3] = { v1.Pos[0] - v0.Pos[0], v1.Pos[1] - v0.Pos[1], v1.Pos[2] - v0.Pos[2] };
                    const float e2[3] = { v2.Pos[0] - v0.Pos[0], v2.Pos[1] - v0.Pos[1], v2.Pos[2] - v0.Pos[2] };
                    const float fn[3] = {
                        e1[1] * e2[2] - e1[2] * e2[1],
                        e1[2] * e2[0] - e1[0] * e2[2],
                        e1[0] * e2[1] - e1[1] * e2[0]
                    };
                    for (uint32_t k = 0; k < 3u; ++k)
                    {
                        const uint32_t vi = simpIdx[ti + k];
                        nrmAccum[vi][0] += fn[0];
                        nrmAccum[vi][1] += fn[1];
                        nrmAccum[vi][2] += fn[2];
                    }
                }
                for (size_t vi = 0; vi < finalVerts.size(); ++vi)
                {
                    float n[3] = { nrmAccum[vi][0], nrmAccum[vi][1], nrmAccum[vi][2] };
                    const float lSq = n[0] * n[0] + n[1] * n[1] + n[2] * n[2];
                    if (lSq > 1e-12f)
                    {
                        const float inv = 1.0f / std::sqrt(lSq);
                        n[0] *= inv; n[1] *= inv; n[2] *= inv;
                        finalVerts[vi].PackedOctNormal = PackOctahedralNormal16x2(n);
                    }
                }
            }

            meshopt_optimizeVertexCache(simpIdx.data(), simpIdx.data(), simpIdx.size(), finalVerts.size());
            const uint32_t postOpenEdges = CountOpenBoundaryEdges(simpIdx);
            totalOpenEdgesPre += fullOpenEdges;
            totalOpenEdgesPost += postOpenEdges;
            totalPosOpenEdges += posOpenEdges;
            for (size_t ti = 0; ti + 2u < simpIdx.size(); ti += 3u)
            {
                const uint32_t m0 = finalVerts[simpIdx[ti + 0u]].RoughMetalFlags & 0xFFFFu;
                const uint32_t m1 = finalVerts[simpIdx[ti + 1u]].RoughMetalFlags & 0xFFFFu;
                const uint32_t m2 = finalVerts[simpIdx[ti + 2u]].RoughMetalFlags & 0xFFFFu;
                if (m0 != m1 || m1 != m2)
                    ++totalCrossMatTris;
            }

            const uint32_t vertOffset = static_cast<uint32_t>(outVertices.size());
            const uint32_t idxOffset = static_cast<uint32_t>(outIndices.size());
            const uint32_t childOffset = static_cast<uint32_t>(outChildDraws.size());

            outVertices.insert(outVertices.end(), finalVerts.begin(), finalVerts.end());
            outIndices.reserve(outIndices.size() + simpIdx.size());
            // Store GLOBAL vertex indices so DrawIndexed(IndexCount, IndexOffset, 0) works cleanly with SV_VertexID.
            for (uint32_t localIdx : simpIdx)
                outIndices.push_back(vertOffset + localIdx);
            outChildDraws.insert(outChildDraws.end(), childDrawIds.begin(), childDrawIds.end());

            StaticHlodClusterDesc cd{};
            cd.Id = static_cast<uint32_t>(outClusters.size());
            std::memcpy(cd.BBoxMin, cMin, sizeof(cMin));
            std::memcpy(cd.BBoxMax, cMax, sizeof(cMax));
            cd.SwitchDistance = switchDist;
            cd.Hysteresis = hysteresis;
            cd.VertexOffset = vertOffset;
            cd.VertexCount = static_cast<uint32_t>(finalVerts.size());
            cd.IndexOffset = idxOffset;
            cd.IndexCount = static_cast<uint32_t>(simpIdx.size());
            cd.ChildDrawOffset = childOffset;
            cd.ChildDrawCount = static_cast<uint32_t>(childDrawIds.size());
            outClusters.push_back(cd);
            audit.CoveredDrawsWithProxy += cd.ChildDrawCount;
            totalFinalTris += static_cast<uint64_t>(simpIdx.size()) / 3u;

            ClusterDiag cDiag{};
            cDiag.Id = cd.Id;
            cDiag.ChildCount = cd.ChildDrawCount;
            cDiag.WeldedVerts = weldedVerts.size();
            cDiag.PosWeldedVerts = posUniqueVertCount;
            cDiag.WeldedTris = allRawIndices.size() / 3u;
            cDiag.ProtectedTris = protectedWeldedIdx.size() / 3u;
            totalProtectedTris += cDiag.ProtectedTris;
            cDiag.FinalVerts = finalVerts.size();
            cDiag.FinalTris = simpIdx.size() / 3u;
            cDiag.FullOpenEdges = fullOpenEdges;
            cDiag.PostOpenEdges = postOpenEdges;
            cDiag.PosOpenEdges = posOpenEdges;
            cDiag.VertOffset = vertOffset;
            cDiag.VertCount = static_cast<uint32_t>(finalVerts.size());
            cDiag.SizeX = cMax[0] - cMin[0];
            cDiag.SizeY = cMax[1] - cMin[1];
            cDiag.SizeZ = cMax[2] - cMin[2];
            cDiag.Mode = simpMode;
            clusterDiags.push_back(cDiag);
            if (trackDomeDiag)
            {
                curDomeDiag.ClusterId = cd.Id;
                domeDiags.push_back(std::move(curDomeDiag));
            }

            if ((cellIdx + 1u) % std::max<size_t>(1, activeCells.size() / 8) == 0 || cellIdx + 1u == activeCells.size())
            {
                Utility::Printf(
                    "[cook-hlod] Static HLOD progress: %zu/%zu cells (clusters=%zu, verts=%zu, tris=%zu)\n",
                    cellIdx + 1u, activeCells.size(), outClusters.size(), outVertices.size(), outIndices.size() / 3u);
            }
        }

        if (outClusters.empty())
        {
            Utility::Printf("[cook-hlod] No static HLOD clusters emitted.\n");
            cleanup();
            return false;
        }

        Utility::Printf(
            "[cook-hlod] Coverage Audit: total=%u dyn=%u huge=%u(maxDiag=%.1fm) sparseCell=%u smallCluster=%u emptyLeaf=%u microKept=%u microHidden=%u pureAlpha=%u mixedAlpha=%u covered=%u\n",
            audit.TotalDraws,
            audit.DynamicDrawsSkipped,
            audit.HugeLandmarkDrawsSkipped,
            audit.MaxHugeLandmarkDiag,
            audit.SparseCellDrawsSkipped,
            audit.SmallClusterDrawsSkipped,
            audit.EmptyLeafDrawsSkipped,
            audit.MicroDebrisSkippedNotHidden,
            audit.MicroDebrisHiddenWithoutProxy,
            audit.PureAlphaBlendDrawsSkipped,
            audit.MixedAlphaBlendDraws,
            audit.CoveredDrawsWithProxy);
        Utility::Printf(
            "[cook-hlod] Geometry Summary: rawTris=%llu weldedTris=%llu finalTris=%llu crossMatTris=%llu openE=%llu->%llu (pos=%llu)\n",
            static_cast<unsigned long long>(totalRawTris),
            static_cast<unsigned long long>(totalWeldedTris),
            static_cast<unsigned long long>(totalFinalTris),
            static_cast<unsigned long long>(totalCrossMatTris),
            static_cast<unsigned long long>(totalOpenEdgesPre),
            static_cast<unsigned long long>(totalOpenEdgesPost),
            static_cast<unsigned long long>(totalPosOpenEdges));
        Utility::Printf(
            "[cook-hlod] Geometry Opts 1: ordPages=%llu ordCompMiB=%.2f protTris=%llu coarseRef(1h/2h/3h)=%u/%u/%u capped=%u strict=%u relaxed=%u sloppy=%u\n",
            static_cast<unsigned long long>(ordPagesReadCount),
            static_cast<double>(ordCompBytesRead) / (1024.0 * 1024.0),
            static_cast<unsigned long long>(totalProtectedTris),
            coarseRefined1Hop, coarseRefined2Hop, coarseRefined3Hop, coarseBudgetCapped,
            simpStrictCount, simpRelaxedCount, simpSloppyCount);
        Utility::Printf(
            "[cook-hlod] Geometry Opts 2: noSimp=%d lockB=%d sloppy=%d maxErr=%.3fm upY=%.1fm upH=%u protUp=%d cMinD=%.1fm cTri=%.2fm cH=%u protC=%d\n",
            cookOpts.HlodNoSimplify ? 1 : 0,
            cookOpts.HlodLockBorder ? 1 : 0,
            cookOpts.HlodAllowSloppy ? 1 : 0,
            cookOpts.HlodMaxErrorMeters,
            upperDomeY,
            effectiveUpperHops,
            cookOpts.HlodProtectUpperDome ? 1 : 0,
            coarseMinDiag,
            coarseTriSizeThresh,
            maxCoarseHops,
            cookOpts.HlodProtectCoarseRefined ? 1 : 0);
        for (const ClusterDiag& cd : clusterDiags)
        {
            Utility::Printf(
                "  [C%02u] children=%4u size=%.1fx%.1fx%.1fm weldV/posV=%zu/%zu openE(full->post/pos)=%u->%u/%u tris=%zu->%zu prot=%zu (%s)\n",
                cd.Id, cd.ChildCount, cd.SizeX, cd.SizeY, cd.SizeZ,
                cd.WeldedVerts, cd.PosWeldedVerts, cd.FullOpenEdges, cd.PostOpenEdges, cd.PosOpenEdges,
                cd.WeldedTris, cd.FinalTris, cd.ProtectedTris, cd.Mode);
        }

        // Done reading .mini (including any on-demand ordinary pages) — close before BVH lighting bake.
        if (hSrc != INVALID_HANDLE_VALUE)
        {
            CloseHandle(hSrc);
            hSrc = INVALID_HANDLE_VALUE;
        }
        ordPageCache.clear();

        // Offline ray-traced per-vertex StaticSunVis (AtlasUv.x) and crevice BakedAO (BaseColorSrgb8Ao8.a).
        {
            const auto tBakeStart = std::chrono::steady_clock::now();
            float toSun[3] = { 0.4967f, 0.8192f, 0.2868f };
            SceneManifest manifest;
            if (manifest.LoadFromJson(stem + L".manifest.json"))
            {
                const float dx = -static_cast<float>(manifest.BakedSunDirection.GetX());
                const float dy = -static_cast<float>(manifest.BakedSunDirection.GetY());
                const float dz = -static_cast<float>(manifest.BakedSunDirection.GetZ());
                const float lenSq = dx * dx + dy * dy + dz * dz;
                if (lenSq > 1e-8f)
                {
                    const float inv = 1.0f / std::sqrt(lenSq);
                    toSun[0] = dx * inv;
                    toSun[1] = dy * inv;
                    toSun[2] = dz * inv;
                }
            }
            float sunT[3], sunB[3];
            BuildBasisHlod(toSun, sunT, sunB);

            const size_t triCount = outIndices.size() / 3u;
            std::vector<Bvh4Triangle> hlodTris;
            hlodTris.reserve(triCount);
            for (size_t ti = 0; ti < triCount; ++ti)
            {
                const StaticHlodVertex& v0 = outVertices[outIndices[ti * 3u + 0u]];
                const StaticHlodVertex& v1 = outVertices[outIndices[ti * 3u + 1u]];
                const StaticHlodVertex& v2 = outVertices[outIndices[ti * 3u + 2u]];
                Bvh4Triangle tri{};
                std::memcpy(tri.V0, v0.Pos, sizeof(tri.V0));
                std::memcpy(tri.V1, v1.Pos, sizeof(tri.V1));
                std::memcpy(tri.V2, v2.Pos, sizeof(tri.V2));
                tri.PrimitiveId = static_cast<uint32_t>(ti);
                hlodTris.push_back(tri);
            }

            ProxyBvhBuilder bvhBuilder;
            Bvh4Blas blas;
            if (bvhBuilder.Build4WideSahBlas(hlodTris, blas, 0.0f))
            {
                constexpr uint32_t kSunRays = 4u;
                constexpr uint32_t kAoRays = 8u;
                constexpr float kPi = 3.14159265359f;
                constexpr float kSunConeTan = 0.00873f; // ~0.5 deg half-angle
                const float rayBias = std::clamp(cookOpts.HlodRayBiasMeters, 0.001f, 0.50f);
                const float rayTMin = std::clamp(cookOpts.HlodRayTMinMeters, 0.001f, 0.25f);
                const bool twoSidedBake = cookOpts.HlodTwoSidedBake;

                double sumSunVis = 0.0;
                double sumAo = 0.0;
                const int64_t vertCount = static_cast<int64_t>(outVertices.size());

                #pragma omp parallel for schedule(dynamic, 256) reduction(+:sumSunVis,sumAo)
                for (int64_t vi = 0; vi < vertCount; ++vi)
                {
                    StaticHlodVertex& v = outVertices[static_cast<size_t>(vi)];
                    float wn[3];
                    DecodeOctahedralNormal16x2(v.PackedOctNormal, wn);

                    float sunSign = 1.0f;
                    if (twoSidedBake)
                    {
                        const float sunDot = wn[0] * toSun[0] + wn[1] * toSun[1] + wn[2] * toSun[2];
                        sunSign = (sunDot >= 0.0f) ? 1.0f : -1.0f;
                    }
                    const float sunOrigin[3] = {
                        v.Pos[0] + wn[0] * sunSign * rayBias,
                        v.Pos[1] + wn[1] * sunSign * rayBias,
                        v.Pos[2] + wn[2] * sunSign * rayBias
                    };

                    uint32_t sunUnocc = 0u;
                    for (uint32_t s = 0u; s < kSunRays; ++s)
                    {
                        uint32_t rng = static_cast<uint32_t>(vi) * 1973u + s * 9277u + 17u;
                        const float r = std::sqrt(Rand01Hlod(rng)) * kSunConeTan;
                        const float phi = 2.0f * kPi * Rand01Hlod(rng);
                        float dir[3] = {
                            toSun[0] + r * (std::cos(phi) * sunT[0] + std::sin(phi) * sunB[0]),
                            toSun[1] + r * (std::cos(phi) * sunT[1] + std::sin(phi) * sunB[1]),
                            toSun[2] + r * (std::cos(phi) * sunT[2] + std::sin(phi) * sunB[2])
                        };
                        const float dl = std::sqrt(std::max(1e-12f, dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]));
                        dir[0] /= dl; dir[1] /= dl; dir[2] /= dl;
                        BvhRayHit hit;
                        if (!ProxyBvhBuilder::IntersectRay4Wide(blas, sunOrigin, dir, rayTMin, 250.0f, hit))
                            ++sunUnocc;
                    }
                    const float sunVis = static_cast<float>(sunUnocc) / static_cast<float>(kSunRays);

                    auto traceHemisphereAo = [&](const float nDir[3], uint32_t seedOffset) -> float
                    {
                        const float aoOrigin[3] = {
                            v.Pos[0] + nDir[0] * rayBias,
                            v.Pos[1] + nDir[1] * rayBias,
                            v.Pos[2] + nDir[2] * rayBias
                        };
                        float ht[3], hb[3];
                        BuildBasisHlod(nDir, ht, hb);
                        uint32_t aoUnocc = 0u;
                        for (uint32_t a = 0u; a < kAoRays; ++a)
                        {
                            uint32_t rng = static_cast<uint32_t>(vi) * 48611u + (a + seedOffset) * 31337u + 97u;
                            const float u1 = Rand01Hlod(rng);
                            const float u2 = Rand01Hlod(rng);
                            const float rad = std::sqrt(std::max(0.0f, u1));
                            const float phi = 2.0f * kPi * u2;
                            const float lx = rad * std::cos(phi);
                            const float ly = rad * std::sin(phi);
                            const float lz = std::sqrt(std::max(0.0f, 1.0f - u1));
                            const float dir[3] = {
                                lx * ht[0] + ly * hb[0] + lz * nDir[0],
                                lx * ht[1] + ly * hb[1] + lz * nDir[1],
                                lx * ht[2] + ly * hb[2] + lz * nDir[2]
                            };
                            BvhRayHit hit;
                            if (!ProxyBvhBuilder::IntersectRay4Wide(blas, aoOrigin, dir, rayTMin, 12.0f, hit))
                                ++aoUnocc;
                        }
                        return static_cast<float>(aoUnocc) / static_cast<float>(kAoRays);
                    };

                    float aoRatio = traceHemisphereAo(wn, 0u);
                    if (twoSidedBake)
                    {
                        const float negWn[3] = { -wn[0], -wn[1], -wn[2] };
                        aoRatio = std::max(aoRatio, traceHemisphereAo(negWn, 13u));
                    }
                    const float ao = 0.25f + 0.75f * aoRatio;
                    const uint32_t ao8 = static_cast<uint32_t>(std::clamp(std::lround(ao * 255.0f), 0L, 255L));

                    const uint32_t sunVis8 = static_cast<uint32_t>(std::clamp(std::lround(sunVis * 255.0f), 0L, 255L));
                    v.RoughMetalFlags = (v.RoughMetalFlags & 0xFF00FFFFu) | (sunVis8 << 16u);
                    // Preserve v.AtlasUv[0..1] (decoded source UV0 for Route II bindless material sampling)!
                    v.BaseColorSrgb8Ao8 = (v.BaseColorSrgb8Ao8 & 0x00FFFFFFu) | (ao8 << 24u);

                    sumSunVis += sunVis;
                    sumAo += ao;
                }

                const double bakeSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - tBakeStart).count();
                Utility::Printf(
                    "[cook-hlod] Baked static HLOD lighting in %.2fs (bias=%.3fm tMin=%.3fm twoSided=%d): bvhNodes=%zu, meanSunVis=%.3f, meanAO=%.3f\n",
                    bakeSec, rayBias, rayTMin, twoSidedBake ? 1 : 0, blas.Nodes.size(),
                    outVertices.empty() ? 0.0 : (sumSunVis / outVertices.size()),
                    outVertices.empty() ? 0.0 : (sumAo / outVertices.size()));
            }
        }

        Utility::Printf(
            "[cook-hlod] Per-cluster lighting audit (%zu clusters):\n"
            "  ID | Verts  | sv0%%  | ao<=25%% | Height\n",
            clusterDiags.size());
        for (const ClusterDiag& d : clusterDiags)
        {
            uint32_t sv0 = 0u;
            uint32_t aoLow = 0u;
            const uint32_t endV = std::min<uint32_t>(d.VertOffset + d.VertCount, static_cast<uint32_t>(outVertices.size()));
            for (uint32_t vi = d.VertOffset; vi < endV; ++vi)
            {
                const uint32_t sunVis8 = (outVertices[vi].RoughMetalFlags >> 16u) & 0xFFu;
                const uint32_t ao8 = (outVertices[vi].BaseColorSrgb8Ao8 >> 24u) & 0xFFu;
                if (sunVis8 == 0u)
                    ++sv0;
                if (ao8 <= 65u)
                    ++aoLow;
            }
            const float invV = (d.VertCount > 0u) ? (100.0f / static_cast<float>(d.VertCount)) : 0.0f;
            Utility::Printf(
                "  %2u | %6u | %4.1f%% | %6.1f%% | %5.1fm\n",
                d.Id, d.VertCount, sv0 * invV, aoLow * invV, d.SizeY);
        }

        for (const TallClusterDomeDiag& dd : domeDiags)
        {
            Utility::Printf(
                "[cook-hlod] DomeDiag C%02u (raw tris): Upper(Y>25m)=%u (alphaTest=%u, twoSided=%u, flip=%u, hasUv0=%u, baseUv1=%u) | Lower=%u (alphaTest=%u, twoSided=%u, flip=%u, hasUv0=%u, baseUv1=%u)\n",
                dd.ClusterId,
                dd.Upper.Tris, dd.Upper.AlphaTestTris, dd.Upper.TwoSidedTris, dd.Upper.FlipWindingTris, dd.Upper.HasUv0Tris, dd.Upper.BaseUsesUv1Tris,
                dd.Lower.Tris, dd.Lower.AlphaTestTris, dd.Lower.TwoSidedTris, dd.Lower.FlipWindingTris, dd.Lower.HasUv0Tris, dd.Lower.BaseUsesUv1Tris);

            std::vector<std::pair<uint32_t, DomeMatStat>> mats(dd.UpperMats.begin(), dd.UpperMats.end());
            std::sort(mats.begin(), mats.end(), [](const auto& a, const auto& b) { return a.second.Tris > b.second.Tris; });
            const size_t topM = std::min<size_t>(8u, mats.size());
            for (size_t i = 0u; i < topM; ++i)
            {
                const uint32_t mid = mats[i].first;
                const DomeMatStat& ms = mats[i].second;
                float ar = 0.0f, ag = 0.0f, ab = 0.0f;
                float fr = 0.0f, fg = 0.0f, fb = 0.0f;
                if (mid < matAvgLinearRgb.size())
                {
                    ar = matAvgLinearRgb[mid][0]; ag = matAvgLinearRgb[mid][1]; ab = matAvgLinearRgb[mid][2];
                }
                if (mid < modelData.m_MaterialConstants.size())
                {
                    fr = modelData.m_MaterialConstants[mid].baseColorFactor[0];
                    fg = modelData.m_MaterialConstants[mid].baseColorFactor[1];
                    fb = modelData.m_MaterialConstants[mid].baseColorFactor[2];
                }
                Utility::Printf(
                    "    topMat #%zu id=%u tris=%u avgLin=(%.2f,%.2f,%.2f) factor=(%.2f,%.2f,%.2f) baseTex=%d uvSet=%u aTest=%d 2S=%d\n",
                    i + 1u, mid, ms.Tris, ar, ag, ab, fr, fg, fb,
                    ms.HasBaseTex ? 1 : 0, ms.BaseUvSet, ms.AlphaTest ? 1 : 0, ms.TwoSided ? 1 : 0);
            }

            if (dd.ClusterId < outClusters.size())
            {
                const StaticHlodClusterDesc& cd = outClusters[dd.ClusterId];
                uint32_t finalUpperTris = 0u, finalLowerTris = 0u;
                for (uint32_t ti = 0u; ti + 2u < cd.IndexCount; ti += 3u)
                {
                    const uint32_t i0 = outIndices[cd.IndexOffset + ti + 0u];
                    const uint32_t i1 = outIndices[cd.IndexOffset + ti + 1u];
                    const uint32_t i2 = outIndices[cd.IndexOffset + ti + 2u];
                    const float cy = (outVertices[i0].Pos[1] + outVertices[i1].Pos[1] + outVertices[i2].Pos[1]) * (1.0f / 3.0f);
                    if (cy > upperDomeY) ++finalUpperTris;
                    else ++finalLowerTris;
                }
                Utility::Printf(
                    "    postSimplify Tris: Upper(Y>%.1fm)=%u->%u | Lower=%u->%u\n",
                    upperDomeY, dd.Upper.Tris, finalUpperTris, dd.Lower.Tris, finalLowerTris);
                uint32_t uVerts = 0u, uSv0 = 0u, uAoLow = 0u, uDark = 0u;
                uint32_t lVerts = 0u, lSv0 = 0u, lAoLow = 0u, lDark = 0u;
                double uSvSum = 0.0, uAoSum = 0.0, lSvSum = 0.0, lAoSum = 0.0;
                const uint32_t endV = std::min<uint32_t>(cd.VertexOffset + cd.VertexCount, static_cast<uint32_t>(outVertices.size()));
                for (uint32_t vi = cd.VertexOffset; vi < endV; ++vi)
                {
                    const StaticHlodVertex& v = outVertices[vi];
                    const uint32_t sv8 = (v.RoughMetalFlags >> 16u) & 0xFFu;
                    const uint32_t ao8 = (v.BaseColorSrgb8Ao8 >> 24u) & 0xFFu;
                    const float sr = float(v.BaseColorSrgb8Ao8 & 0xFFu) * (1.0f / 255.0f);
                    const float sg = float((v.BaseColorSrgb8Ao8 >> 8u) & 0xFFu) * (1.0f / 255.0f);
                    const float sb = float((v.BaseColorSrgb8Ao8 >> 16u) & 0xFFu) * (1.0f / 255.0f);
                    const float luma = 0.2126f * sr + 0.7152f * sg + 0.0722f * sb;
                    if (v.Pos[1] > 25.0f)
                    {
                        ++uVerts; uSvSum += sv8 / 255.0; uAoSum += ao8 / 255.0;
                        if (sv8 == 0u) ++uSv0;
                        if (ao8 <= 65u) ++uAoLow;
                        if (luma < 0.12f) ++uDark;
                    }
                    else
                    {
                        ++lVerts; lSvSum += sv8 / 255.0; lAoSum += ao8 / 255.0;
                        if (sv8 == 0u) ++lSv0;
                        if (ao8 <= 65u) ++lAoLow;
                        if (luma < 0.12f) ++lDark;
                    }
                }
                const float uInv = (uVerts > 0u) ? (100.0f / uVerts) : 0.0f;
                const float lInv = (lVerts > 0u) ? (100.0f / lVerts) : 0.0f;
                Utility::Printf(
                    "    postBake Upper(Y>25m): verts=%u sv0=%.1f%% ao<=25%%=%.1f%% meanSV=%.3f meanAO=%.3f darkLuma=%.1f%%\n"
                    "    postBake Lower(<=25m): verts=%u sv0=%.1f%% ao<=25%%=%.1f%% meanSV=%.3f meanAO=%.3f darkLuma=%.1f%%\n",
                    uVerts, uSv0 * uInv, uAoLow * uInv, uVerts ? (uSvSum / uVerts) : 0.0, uVerts ? (uAoSum / uVerts) : 0.0, uDark * uInv,
                    lVerts, lSv0 * lInv, lAoLow * lInv, lVerts ? (lSvSum / lVerts) : 0.0, lVerts ? (lAoSum / lVerts) : 0.0, lDark * lInv);
            }
        }

        StaticHlodHeader outHdr{};
        outHdr.Magic = kStaticHlodMagic;
        outHdr.Version = kStaticHlodVersion;
        outHdr.ClusterCount = static_cast<uint32_t>(outClusters.size());
        outHdr.VertexCount = static_cast<uint32_t>(outVertices.size());
        outHdr.IndexCount = static_cast<uint32_t>(outIndices.size());
        outHdr.TotalChildDrawCount = static_cast<uint32_t>(outChildDraws.size());
        outHdr.LegacyProxyDrawCount = static_cast<uint32_t>(legacyProxyDrawIndices.size());
        outHdr.Flags = 0u;
        outHdr.SwitchDistanceDefault = switchDist;
        outHdr.HysteresisDefault = hysteresis;

        HANDLE hDst = CreateFileW(
            tmpHlodPath.c_str(),
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (hDst == INVALID_HANDLE_VALUE)
        {
            Utility::Printf(L"[cook-hlod] Failed to create %ls (Win32 error %lu)\n",
                tmpHlodPath.c_str(), GetLastError());
            cleanup();
            return false;
        }

        const bool writeOk =
            WriteExact(hDst, &outHdr, sizeof(StaticHlodHeader)) &&
            WriteExact(hDst, outClusters.data(), static_cast<uint64_t>(outClusters.size()) * sizeof(StaticHlodClusterDesc)) &&
            (legacyProxyDrawIndices.empty() || WriteExact(hDst, legacyProxyDrawIndices.data(), static_cast<uint64_t>(legacyProxyDrawIndices.size()) * sizeof(uint32_t))) &&
            (outChildDraws.empty() || WriteExact(hDst, outChildDraws.data(), static_cast<uint64_t>(outChildDraws.size()) * sizeof(uint32_t))) &&
            WriteExact(hDst, outVertices.data(), static_cast<uint64_t>(outVertices.size()) * sizeof(StaticHlodVertex)) &&
            WriteExact(hDst, outIndices.data(), static_cast<uint64_t>(outIndices.size()) * sizeof(uint32_t));

        FlushFileBuffers(hDst);
        CloseHandle(hDst);

        if (!writeOk || !MoveFileExW(tmpHlodPath.c_str(), outHlodPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        {
            DeleteFileW(tmpHlodPath.c_str());
            Utility::Printf(L"[cook-hlod] Failed writing static HLOD archive: %ls\n", outHlodPath.c_str());
            cleanup();
            return false;
        }

        const uint64_t fileBytes =
            sizeof(StaticHlodHeader) +
            static_cast<uint64_t>(outClusters.size()) * sizeof(StaticHlodClusterDesc) +
            static_cast<uint64_t>(legacyProxyDrawIndices.size()) * sizeof(uint32_t) +
            static_cast<uint64_t>(outChildDraws.size()) * sizeof(uint32_t) +
            static_cast<uint64_t>(outVertices.size()) * sizeof(StaticHlodVertex) +
            static_cast<uint64_t>(outIndices.size()) * sizeof(uint32_t);

        outStats.ClustersBuilt = outHdr.ClusterCount;
        outStats.CoveredChildDraws = outHdr.TotalChildDrawCount;
        outStats.LegacyProxyDrawsSuppressed = outHdr.LegacyProxyDrawCount;
        outStats.TotalVertices = outHdr.VertexCount;
        outStats.TotalTriangles = static_cast<uint64_t>(outHdr.IndexCount) / 3u;
        outStats.OutputFileBytes = fileBytes;

        const double elapsedSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - tStart).count();
        Utility::Printf(
            L"[cook-hlod] Wrote %ls (%.2f MiB in %.1fs): clusters=%u, coveredChildren=%u, legacyProxiesSuppressed=%u, verts=%u, tris=%llu\n",
            outHlodPath.c_str(),
            static_cast<double>(fileBytes) / (1024.0 * 1024.0),
            elapsedSec,
            outStats.ClustersBuilt,
            outStats.CoveredChildDraws,
            outStats.LegacyProxyDrawsSuppressed,
            outStats.TotalVertices,
            static_cast<unsigned long long>(outStats.TotalTriangles));

        cleanup();
        return true;
    }
}
