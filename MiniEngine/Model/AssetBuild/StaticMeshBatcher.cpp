#include "StaticMeshBatcher.h"
#include "MeshConvert.h"
#include "MeshletBuilder.h"
#include "LightmapUvGenerator.h"
#include "Utility.h"
#include "meshoptimizer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <unordered_map>

using namespace DirectX;
using namespace Math;

namespace Renderer
{
    namespace
    {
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

        struct MeshMetaEstimate
        {
            uint64_t TriCount = 0u;
            bool HasSkin = false;
            bool ValidBounds = false;
            float MinPos[3] = {};
            float MaxPos[3] = {};
        };

        MeshMetaEstimate EstimateMeshMetadata(const cgltf_mesh* mesh)
        {
            MeshMetaEstimate est;
            if (!mesh || mesh->primitives_count == 0u)
                return est;

            est.MinPos[0] = est.MinPos[1] = est.MinPos[2] = std::numeric_limits<float>::max();
            est.MaxPos[0] = est.MaxPos[1] = est.MaxPos[2] = std::numeric_limits<float>::lowest();

            for (size_t p = 0; p < mesh->primitives_count; ++p)
            {
                const cgltf_primitive& prim = mesh->primitives[p];
                if (prim.type != cgltf_primitive_type_triangles)
                    continue;
                size_t idxCount = 0;
                bool hasPos = false;
                for (size_t a = 0; a < prim.attributes_count; ++a)
                {
                    const cgltf_attribute& attr = prim.attributes[a];
                    if (attr.type == cgltf_attribute_type_joints || attr.type == cgltf_attribute_type_weights)
                        est.HasSkin = true;
                    if (attr.type == cgltf_attribute_type_position && attr.data)
                    {
                        hasPos = true;
                        if (!prim.indices)
                            idxCount = attr.data->count;
                        if (attr.data->has_min && attr.data->has_max)
                        {
                            for (int c = 0; c < 3; ++c)
                            {
                                est.MinPos[c] = std::min(est.MinPos[c], static_cast<float>(attr.data->min[c]));
                                est.MaxPos[c] = std::max(est.MaxPos[c], static_cast<float>(attr.data->max[c]));
                            }
                            est.ValidBounds = true;
                        }
                    }
                }
                if (prim.indices)
                    idxCount = prim.indices->count;
                if (hasPos)
                    est.TriCount += idxCount / 3u;
            }
            return est;
        }

        void TransformAabb(const float minIn[3], const float maxIn[3], const Matrix4& m, float outMin[3], float outMax[3])
        {
            outMin[0] = outMin[1] = outMin[2] = std::numeric_limits<float>::max();
            outMax[0] = outMax[1] = outMax[2] = std::numeric_limits<float>::lowest();
            for (int c = 0; c < 8; ++c)
            {
                const Vector3 corner(
                    (c & 1) ? maxIn[0] : minIn[0],
                    (c & 2) ? maxIn[1] : minIn[1],
                    (c & 4) ? maxIn[2] : minIn[2]);
                const Vector3 w = Vector3(m * corner);
                outMin[0] = std::min(outMin[0], static_cast<float>(w.GetX()));
                outMin[1] = std::min(outMin[1], static_cast<float>(w.GetY()));
                outMin[2] = std::min(outMin[2], static_cast<float>(w.GetZ()));
                outMax[0] = std::max(outMax[0], static_cast<float>(w.GetX()));
                outMax[1] = std::max(outMax[1], static_cast<float>(w.GetY()));
                outMax[2] = std::max(outMax[2], static_cast<float>(w.GetZ()));
            }
        }

        uint32_t ComputeStrideFromFlags(uint16_t psoFlags)
        {
            uint32_t stride = 0u;
            if (psoFlags & PSOFlags::kHasPosition) stride += 12u;
            if (psoFlags & PSOFlags::kHasNormal)   stride += 12u;
            if (psoFlags & PSOFlags::kHasTangent)  stride += 16u;
            if (psoFlags & PSOFlags::kHasUV0)      stride += 8u;
            if (psoFlags & PSOFlags::kHasUV1)      stride += 8u;
            if (psoFlags & PSOFlags::kHasSkin)     stride += 16u;
            return stride;
        }

        struct BucketKey
        {
            uint16_t MaterialIdx = 0u;
            uint16_t PsoFlags = 0u;
            uint16_t VertexStride = 0u;
            bool operator==(const BucketKey& o) const
            {
                return MaterialIdx == o.MaterialIdx && PsoFlags == o.PsoFlags && VertexStride == o.VertexStride;
            }
        };

        struct BucketKeyHash
        {
            size_t operator()(const BucketKey& k) const noexcept
            {
                return (static_cast<size_t>(k.MaterialIdx) << 32) ^
                       (static_cast<size_t>(k.PsoFlags) << 16) ^
                       static_cast<size_t>(k.VertexStride);
            }
        };

        struct MergedBatchPrimitive
        {
            BucketKey Key;
            std::vector<unsigned char> VB;
            std::vector<uint32_t> IB;
            AxisAlignedBox BBox;
        };

        void AttachBatchLmUv(Primitive& prim)
        {
            if ((prim.psoFlags & PSOFlags::kHasNormal) == 0u || !prim.VB || !prim.IB ||
                prim.primCount < 3u || prim.vertexStride == 0u)
                return;

            const uint32_t vCount = static_cast<uint32_t>(prim.VB->size() / prim.vertexStride);
            if (vCount == 0u)
                return;

            std::vector<MeshPrimitiveLmInput> inputs(1);
            inputs[0].PositionsXYZ.resize(static_cast<size_t>(vCount) * 3u);
            for (uint32_t v = 0u; v < vCount; ++v)
            {
                const float* pos = reinterpret_cast<const float*>(prim.VB->data() + static_cast<size_t>(v) * prim.vertexStride);
                inputs[0].PositionsXYZ[static_cast<size_t>(v) * 3u + 0u] = pos[0];
                inputs[0].PositionsXYZ[static_cast<size_t>(v) * 3u + 1u] = pos[1];
                inputs[0].PositionsXYZ[static_cast<size_t>(v) * 3u + 2u] = pos[2];
            }
            inputs[0].Indices.resize(prim.primCount);
            std::memcpy(inputs[0].Indices.data(), prim.IB->data(), static_cast<size_t>(prim.primCount) * sizeof(uint32_t));

            LightmapUvGenerator uvGen(4u, 4.0f, 512u);
            std::vector<MeshPrimitiveLmOutput> outputs;
            if (!uvGen.GenerateMeshPrimitivesLmUv(inputs, outputs, 512u) || outputs.empty())
                return;

            const MeshPrimitiveLmOutput& lmOut = outputs[0];
            if (lmOut.CornerLmUv01.size() != static_cast<size_t>(prim.primCount) * 2u)
                return;

            const uint32_t oldStride = prim.vertexStride;
            const uint32_t newStride = oldStride + static_cast<uint32_t>(sizeof(float) * 2u);

            auto newVB = std::make_shared<std::vector<unsigned char>>();
            newVB->reserve(static_cast<size_t>(vCount) * newStride + (prim.primCount / 4u) * newStride);
            newVB->resize(static_cast<size_t>(vCount) * newStride);
            for (uint32_t v = 0u; v < vCount; ++v)
            {
                std::memcpy(
                    newVB->data() + static_cast<size_t>(v) * newStride,
                    prim.VB->data() + static_cast<size_t>(v) * oldStride,
                    oldStride);
            }

            auto newIB = std::make_shared<std::vector<unsigned char>>(static_cast<size_t>(prim.primCount) * sizeof(uint32_t));
            const uint32_t* srcIdx = reinterpret_cast<const uint32_t*>(prim.IB->data());
            uint32_t* dstIdx = reinterpret_cast<uint32_t*>(newIB->data());

            std::vector<uint8_t> hasAssignedUv(vCount, 0u);
            std::vector<float> assignedUv(static_cast<size_t>(vCount) * 2u, 0.0f);
            std::unordered_map<uint64_t, uint32_t> seamDupMap;
            uint32_t curVertCount = vCount;

            for (uint32_t ci = 0u; ci < prim.primCount; ++ci)
            {
                const uint32_t oldV = srcIdx[ci];
                const float u = lmOut.CornerLmUv01[static_cast<size_t>(ci) * 2u + 0u];
                const float v = lmOut.CornerLmUv01[static_cast<size_t>(ci) * 2u + 1u];
                if (oldV >= vCount)
                {
                    dstIdx[ci] = 0u;
                    continue;
                }
                if (hasAssignedUv[oldV] == 0u)
                {
                    hasAssignedUv[oldV] = 1u;
                    assignedUv[static_cast<size_t>(oldV) * 2u + 0u] = u;
                    assignedUv[static_cast<size_t>(oldV) * 2u + 1u] = v;
                    float* dstUv = reinterpret_cast<float*>(newVB->data() + static_cast<size_t>(oldV) * newStride + oldStride);
                    dstUv[0] = u;
                    dstUv[1] = v;
                    dstIdx[ci] = oldV;
                }
                else if (std::fabs(assignedUv[static_cast<size_t>(oldV) * 2u + 0u] - u) <= 2e-4f &&
                         std::fabs(assignedUv[static_cast<size_t>(oldV) * 2u + 1u] - v) <= 2e-4f)
                {
                    dstIdx[ci] = oldV;
                }
                else
                {
                    const uint32_t qU = static_cast<uint32_t>(std::clamp(std::lround(u * 4095.0f), 0l, 4095l));
                    const uint32_t qV = static_cast<uint32_t>(std::clamp(std::lround(v * 4095.0f), 0l, 4095l));
                    const uint64_t seamKey = (static_cast<uint64_t>(oldV) << 32) | (static_cast<uint64_t>(qU) << 16) | qV;
                    auto [it, inserted] = seamDupMap.emplace(seamKey, curVertCount);
                    if (inserted)
                    {
                        const size_t dstOff = static_cast<size_t>(curVertCount) * newStride;
                        newVB->resize(dstOff + newStride);
                        std::memcpy(newVB->data() + dstOff, prim.VB->data() + static_cast<size_t>(oldV) * oldStride, oldStride);
                        float* dstUv = reinterpret_cast<float*>(newVB->data() + dstOff + oldStride);
                        dstUv[0] = u;
                        dstUv[1] = v;
                        ++curVertCount;
                    }
                    dstIdx[ci] = it->second;
                }
            }

            prim.VB = std::move(newVB);
            prim.IB = std::move(newIB);
            prim.vertexStride = static_cast<uint16_t>(newStride);
            prim.psoFlags |= PSOFlags::kHasLmUv;
        }
    }

    uint32_t AppendRootLeafGraphNode(
        std::vector<GraphNode>& sceneGraph,
        const Vector3& translation)
    {
        if (!sceneGraph.empty())
        {
            // Find the last top-level node (depth == 0) using exact DFS stack simulation
            // matching ModelInstance::Update.
            int32_t depth = 0;
            std::vector<int32_t> stack;
            uint32_t lastTopLevel = 0u;
            for (uint32_t i = 0u; i < static_cast<uint32_t>(sceneGraph.size()); ++i)
            {
                const GraphNode& node = sceneGraph[i];
                if (depth == 0)
                    lastTopLevel = i;
                if (node.hasChildren)
                {
                    if (node.hasSibling)
                        stack.push_back(depth);
                    ++depth;
                }
                else if (!node.hasSibling)
                {
                    if (!stack.empty())
                    {
                        depth = stack.back();
                        stack.pop_back();
                    }
                    else
                    {
                        depth = 0;
                    }
                }
            }
            sceneGraph[lastTopLevel].hasSibling = 1u;
        }

        const uint32_t newIdx = static_cast<uint32_t>(sceneGraph.size());
        GraphNode& node = sceneGraph.emplace_back();
        node.xform = Matrix4(Matrix3(kIdentity), translation);
        node.rotation = Quaternion(kIdentity);
        node.scale = XMFLOAT3(1.0f, 1.0f, 1.0f);
        node.matrixIdx = newIdx;
        node.hasSibling = 0u;
        node.hasChildren = 0u;
        node.staleMatrix = 0u;
        node.skeletonRoot = 0u;
        return newIdx;
    }

    bool PreSimplifyPrimitive(
        std::vector<unsigned char>& vbBytes,
        std::vector<unsigned char>& ibBytes,
        uint32_t& inOutIndexCount,
        uint16_t vertexStride,
        float targetRatio,
        float targetError)
    {
        if (targetRatio >= 0.99f || targetRatio <= 0.0f || vertexStride < 12u || inOutIndexCount < 12000u)
            return false;
        const size_t vCount = vbBytes.size() / vertexStride;
        if (vCount == 0u || ibBytes.size() < static_cast<size_t>(inOutIndexCount) * sizeof(uint32_t))
            return false;

        const uint32_t* srcIdx = reinterpret_cast<const uint32_t*>(ibBytes.data());
        const size_t targetIdx = std::max<size_t>(
            3000u,
            (static_cast<size_t>(static_cast<double>(inOutIndexCount) * targetRatio) / 3u) * 3u);
        if (targetIdx >= inOutIndexCount)
            return false;

        std::vector<uint32_t> dstIdx(inOutIndexCount);
        float outError = 0.0f;
        const size_t newIdxCount = meshopt_simplify(
            dstIdx.data(),
            srcIdx,
            inOutIndexCount,
            reinterpret_cast<const float*>(vbBytes.data()),
            vCount,
            vertexStride,
            targetIdx,
            targetError,
            meshopt_SimplifyLockBorder,
            &outError);

        if (newIdxCount == 0u || newIdxCount >= (inOutIndexCount * 95u) / 100u)
            return false;

        // Compact unreferenced vertices to immediately save disk and memory footprint.
        std::vector<uint32_t> remap(vCount, UINT32_MAX);
        std::vector<unsigned char> newVB;
        newVB.reserve(vbBytes.size());
        uint32_t nextV = 0u;
        for (size_t i = 0; i < newIdxCount; ++i)
        {
            const uint32_t oldV = dstIdx[i];
            if (oldV >= vCount)
            {
                dstIdx[i] = 0u;
                continue;
            }
            if (remap[oldV] == UINT32_MAX)
            {
                remap[oldV] = nextV++;
                const size_t off = static_cast<size_t>(oldV) * vertexStride;
                newVB.insert(newVB.end(), vbBytes.begin() + off, vbBytes.begin() + off + vertexStride);
            }
            dstIdx[i] = remap[oldV];
        }

        vbBytes = std::move(newVB);
        ibBytes.resize(newIdxCount * sizeof(uint32_t));
        std::memcpy(ibBytes.data(), dstIdx.data(), newIdxCount * sizeof(uint32_t));
        inOutIndexCount = static_cast<uint32_t>(newIdxCount);
        return true;
    }

    bool RunStaticSpatialBatching(
        ModelData& modelData,
        const glTF::GltfAsset& asset,
        const std::vector<MeshInstanceRequest>& allRequests,
        const std::unordered_set<uint32_t>& dynamicNodeIndices,
        uint16_t defaultMaterialIdx,
        GlobalStreamingContext& streamCtx,
        const ToasterCookOptions& cookOpts,
        std::vector<MeshInstanceRequest>& outRemainingRequests,
        StaticBatchStats& outStats)
    {
        outStats = {};
        outStats.InputRequests = static_cast<uint32_t>(allRequests.size());
        outRemainingRequests.clear();

        if (cookOpts.BatchCellSizeMeters <= 0.0f || allRequests.empty())
        {
            outRemainingRequests = allRequests;
            outStats.RemainingRequests = static_cast<uint32_t>(allRequests.size());
            return true;
        }

        if (streamCtx.TempDirectory.empty())
        {
            Utility::Printf("[StaticMeshBatcher] Temp directory not initialized.\n");
            return false;
        }

        const cgltf_data* data = asset.m_Data;
        const float cellSize = std::max(cookOpts.BatchCellSizeMeters, 4.0f);
        const uint32_t maxBatchTris = std::max(cookOpts.MaxBatchTriangles, 4096u);
        const uint32_t maxSingleTris = std::max(cookOpts.MaxSingleMeshTrianglesToBatch, 256u);
        const uint32_t maxInstToBatch = std::max(cookOpts.MaxInstanceCountToBatch, 1u);

        // Pass 1: metadata-only instance multiplicity & bounds.
        std::unordered_map<const cgltf_mesh*, uint32_t> meshInstCount;
        std::unordered_map<const cgltf_mesh*, MeshMetaEstimate> meshMeta;
        for (const auto& req : allRequests)
        {
            if (!req.mesh)
                continue;
            ++meshInstCount[req.mesh];
            if (meshMeta.find(req.mesh) == meshMeta.end())
                meshMeta.emplace(req.mesh, EstimateMeshMetadata(req.mesh));
        }

        // Pass 2: partition requests into XZ spatial cells or keep standalone.
        std::unordered_map<CellKey, std::vector<MeshInstanceRequest>, CellKeyHash> cells;
        for (const auto& req : allRequests)
        {
            if (!req.mesh || dynamicNodeIndices.count(req.nodeIndex) != 0u)
            {
                outRemainingRequests.push_back(req);
                continue;
            }
            const auto& meta = meshMeta[req.mesh];
            const uint32_t instCount = meshInstCount[req.mesh];
            if (meta.HasSkin || !meta.ValidBounds || meta.TriCount == 0u || instCount > maxInstToBatch)
            {
                outRemainingRequests.push_back(req);
                continue;
            }
            const bool triEligible = (meta.TriCount <= maxSingleTris) ||
                                     (instCount <= 4u && meta.TriCount <= static_cast<uint64_t>(maxSingleTris) * 3u);
            if (!triEligible)
            {
                outRemainingRequests.push_back(req);
                continue;
            }

            float wMin[3], wMax[3];
            TransformAabb(meta.MinPos, meta.MaxPos, req.worldXform, wMin, wMax);
            const float dx = wMax[0] - wMin[0];
            const float dy = wMax[1] - wMin[1];
            const float dz = wMax[2] - wMin[2];
            const float diag = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (diag > cellSize * 2.0f)
            {
                outRemainingRequests.push_back(req);
                continue;
            }

            const float cx = 0.5f * (wMin[0] + wMax[0]);
            const float cz = 0.5f * (wMin[2] + wMax[2]);
            CellKey ck{ static_cast<int32_t>(std::floor(cx / cellSize)), static_cast<int32_t>(std::floor(cz / cellSize)) };
            cells[ck].push_back(req);
        }

        // Single-instance cells gain nothing from batching; return them to normal parallel compilation.
        std::vector<std::pair<CellKey, std::vector<MeshInstanceRequest>>> activeCells;
        activeCells.reserve(cells.size());
        for (auto& kv : cells)
        {
            if (kv.second.size() < 2u)
            {
                for (auto& r : kv.second)
                    outRemainingRequests.push_back(r);
            }
            else
            {
                activeCells.emplace_back(kv.first, std::move(kv.second));
            }
        }
        cells.clear();

        // Deterministic cell order.
        std::sort(activeCells.begin(), activeCells.end(), [](const auto& a, const auto& b) {
            return (a.first.X != b.first.X) ? (a.first.X < b.first.X) : (a.first.Z < b.first.Z);
        });

        outStats.RemainingRequests = static_cast<uint32_t>(outRemainingRequests.size());
        if (activeCells.empty())
            return true;

        const std::filesystem::path batchTempPath = std::filesystem::path(streamCtx.TempDirectory) / L"NYX_STATIC_BATCHES.tmp";
        std::ofstream batchFile(batchTempPath, std::ios::out | std::ios::binary | std::ios::trunc);
        if (!batchFile)
        {
            Utility::Printf("[StaticMeshBatcher] Failed to open temp file.\n");
            return false;
        }
        uint64_t batchFileCursor = 0u;
        bool wroteAnyBlob = false;

        Utility::Printf(
            "[StaticMeshBatcher] Batching %u cells (cell=%.1fm, maxBatchTris=%u, preSimplify=%.2f)...\n",
            static_cast<uint32_t>(activeCells.size()), cellSize, maxBatchTris, cookOpts.PreSimplifyRatio);

        for (size_t ci = 0; ci < activeCells.size(); ++ci)
        {
            const CellKey ck = activeCells[ci].first;
            const auto& cellReqs = activeCells[ci].second;

            const Vector3 cellOrigin(
                (static_cast<float>(ck.X) + 0.5f) * cellSize,
                0.0f,
                (static_cast<float>(ck.Z) + 0.5f) * cellSize);

            std::unordered_map<BucketKey, std::vector<MergedBatchPrimitive>, BucketKeyHash> buckets;
            uint32_t cellMergedReqs = 0u;

            for (const auto& req : cellReqs)
            {
                glTF::GltfAsset::ScopedMeshoptGuard guard(asset);
                if (!guard.AcquireMesh(req.mesh))
                {
                    outRemainingRequests.push_back(req);
                    continue;
                }

                const Matrix3 m3 = req.worldXform.Get3x3();
                const float det = static_cast<float>(Dot(m3.GetX(), Cross(m3.GetY(), m3.GetZ())));
                const bool flipWinding = (det < 0.0f);
                const Matrix3 nrmXform = InverseTranspose(m3);
                const Vector3 tW = Vector3(req.worldXform.GetW()) - cellOrigin;

                bool reqAdded = false;
                for (size_t p = 0; p < req.mesh->primitives_count; ++p)
                {
                    Primitive srcPrim{};
                    OptimizeMesh(srcPrim, data, req.mesh->primitives[p], Matrix4(kIdentity), defaultMaterialIdx);
                    if (!srcPrim.VB || !srcPrim.IB || srcPrim.primCount < 3u || srcPrim.vertexStride == 0u ||
                        (srcPrim.psoFlags & PSOFlags::kHasSkin) != 0u ||
                        (srcPrim.psoFlags & PSOFlags::kHasPosition) == 0u ||
                        (srcPrim.psoFlags & PSOFlags::kHasNormal) == 0u)
                    {
                        continue;
                    }
                    const uint32_t expectedStride = static_cast<uint32_t>(ComputeStrideFromFlags(srcPrim.psoFlags));
                    if (srcPrim.vertexStride != expectedStride)
                        continue;

                    const uint32_t srcVCount = static_cast<uint32_t>(srcPrim.VB->size() / srcPrim.vertexStride);
                    const uint32_t srcTris = srcPrim.primCount / 3u;
                    if (srcVCount == 0u || srcTris == 0u)
                        continue;

                    BucketKey bKey{ static_cast<uint16_t>(srcPrim.materialIdx), static_cast<uint16_t>(srcPrim.psoFlags), srcPrim.vertexStride };
                    auto& chunkList = buckets[bKey];
                    if (chunkList.empty() || (chunkList.back().IB.size() / 3u + srcTris > maxBatchTris))
                    {
                        MergedBatchPrimitive mp;
                        mp.Key = bKey;
                        chunkList.push_back(std::move(mp));
                    }

                    MergedBatchPrimitive& dst = chunkList.back();
                    const uint32_t baseVert = static_cast<uint32_t>(dst.VB.size() / srcPrim.vertexStride);
                    const size_t oldBytes = dst.VB.size();
                    dst.VB.resize(oldBytes + srcPrim.VB->size());

                    const bool hasTangent = (srcPrim.psoFlags & PSOFlags::kHasTangent) != 0u;
                    for (uint32_t v = 0u; v < srcVCount; ++v)
                    {
                        const unsigned char* srcV = srcPrim.VB->data() + static_cast<size_t>(v) * srcPrim.vertexStride;
                        unsigned char* dstV = dst.VB.data() + oldBytes + static_cast<size_t>(v) * srcPrim.vertexStride;
                        std::memcpy(dstV, srcV, srcPrim.vertexStride);

                        const float* sp = reinterpret_cast<const float*>(srcV);
                        float* dp = reinterpret_cast<float*>(dstV);
                        const Vector3 wp = m3 * Vector3(sp[0], sp[1], sp[2]) + tW;
                        dp[0] = static_cast<float>(wp.GetX());
                        dp[1] = static_cast<float>(wp.GetY());
                        dp[2] = static_cast<float>(wp.GetZ());
                        dst.BBox.AddPoint(wp);

                        const float* sn = reinterpret_cast<const float*>(srcV + 12);
                        float* dn = reinterpret_cast<float*>(dstV + 12);
                        const Vector3 wn = Normalize(nrmXform * Vector3(sn[0], sn[1], sn[2]));
                        dn[0] = static_cast<float>(wn.GetX());
                        dn[1] = static_cast<float>(wn.GetY());
                        dn[2] = static_cast<float>(wn.GetZ());

                        if (hasTangent)
                        {
                            const float* st = reinterpret_cast<const float*>(srcV + 24);
                            float* dt = reinterpret_cast<float*>(dstV + 24);
                            const Vector3 wt = Normalize(m3 * Vector3(st[0], st[1], st[2]));
                            dt[0] = static_cast<float>(wt.GetX());
                            dt[1] = static_cast<float>(wt.GetY());
                            dt[2] = static_cast<float>(wt.GetZ());
                            dt[3] = flipWinding ? -st[3] : st[3];
                        }
                    }

                    const uint32_t* srcIdx = reinterpret_cast<const uint32_t*>(srcPrim.IB->data());
                    const size_t oldIdx = dst.IB.size();
                    dst.IB.resize(oldIdx + srcPrim.primCount);
                    for (uint32_t t = 0u; t < srcTris; ++t)
                    {
                        const uint32_t i0 = baseVert + srcIdx[t * 3u + 0u];
                        const uint32_t i1 = baseVert + srcIdx[t * 3u + 1u];
                        const uint32_t i2 = baseVert + srcIdx[t * 3u + 2u];
                        dst.IB[oldIdx + t * 3u + 0u] = i0;
                        dst.IB[oldIdx + t * 3u + 1u] = flipWinding ? i2 : i1;
                        dst.IB[oldIdx + t * 3u + 2u] = flipWinding ? i1 : i2;
                    }
                    reqAdded = true;
                }
                if (reqAdded)
                    ++cellMergedReqs;
            }

            // Build Meshlet DAGs for all merged primitives in this cell.
            struct ReadyDraw
            {
                uint32_t RootNodeIndex = 0u;
                AxisAlignedBox BBox;
            };
            std::vector<ReadyDraw> cellDraws;
            BoundingSphere cellSphere(kZero);
            AxisAlignedBox cellBBox(kZero);

            for (auto& kv : buckets)
            {
                for (auto& mp : kv.second)
                {
                    if (mp.IB.size() < 3u || mp.VB.empty())
                        continue;

                    uint32_t idxCount = static_cast<uint32_t>(mp.IB.size());
                    std::vector<unsigned char> ibBytes(idxCount * sizeof(uint32_t));
                    std::memcpy(ibBytes.data(), mp.IB.data(), ibBytes.size());
                    std::vector<uint32_t>().swap(mp.IB);

                    if (cookOpts.PreSimplifyRatio < 0.99f && (mp.Key.PsoFlags & PSOFlags::kAlphaBlend) == 0u)
                    {
                        PreSimplifyPrimitive(mp.VB, ibBytes, idxCount, mp.Key.VertexStride, cookOpts.PreSimplifyRatio, 0.01f);
                    }

                    Primitive prim{};
                    prim.VB = std::make_shared<std::vector<unsigned char>>(std::move(mp.VB));
                    prim.IB = std::make_shared<std::vector<unsigned char>>(std::move(ibBytes));
                    prim.primCount = idxCount;
                    prim.materialIdx = mp.Key.MaterialIdx;
                    prim.psoFlags = mp.Key.PsoFlags;
                    prim.vertexStride = mp.Key.VertexStride;
                    prim.m_BBoxLS = mp.BBox;

                    AttachBatchLmUv(prim);

                    MeshletBuildArgs buildArgs = {};
                    buildArgs.meshBufferIndex = 0;
                    buildArgs.materialBufferIndex = prim.materialIdx;
                    buildArgs.psoFlags = prim.psoFlags;
                    buildArgs.baseGroupIndex = 0;
                    buildArgs.baseNodeIndex = 0;
                    buildArgs.vertexStride = prim.vertexStride;
                    buildArgs.vertexCount = static_cast<uint32_t>(prim.VB->size() / prim.vertexStride);
                    buildArgs.VBData = prim.VB->data();
                    buildArgs.IBData = prim.IB->data();
                    buildArgs.indexCount = prim.primCount;

                    MeshletBuildProducts products = MeshletBuilder::Build(buildArgs);
                    if (products.Groups.empty() || products.Hierarchy.empty())
                        continue;

                    const uint32_t baseGroupIndex = static_cast<uint32_t>(modelData.m_GroupInfos.size());
                    const uint32_t baseNodeIndex = static_cast<uint32_t>(modelData.m_Nodes.size());

                    for (auto& group : products.Groups)
                    {
                        if (!group.Blob.empty())
                        {
                            group.TempFileOffset = batchFileCursor;
                            batchFile.write(reinterpret_cast<const char*>(group.Blob.data()), group.Blob.size());
                            batchFileCursor += group.Blob.size();
                            wroteAnyBlob = true;
                        }
                        GroupMetadata meta = group.Metadata;
                        meta.PageIndex = UINT32_MAX;
                        meta.OffsetInPage = 0;
                        modelData.m_GroupInfos.push_back(meta);

                        PendingGroupWrite job{};
                        job.GroupId = static_cast<uint32_t>(modelData.m_GroupInfos.size() - 1u);
                        job.TempSourcePath = batchTempPath.wstring();
                        job.SourceOffset = group.TempFileOffset;
                        job.SizeBytes = meta.SizeBytes;
                        job.BaseGroupIndexPatchValue = baseGroupIndex;
                        streamCtx.PendingWrites.push_back(job);
                    }

                    for (auto& node : products.Hierarchy)
                    {
                        if (node.Internal.IsGroup == 0)
                            node.Internal.ChildStartIndex += baseNodeIndex;
                        else
                            node.Leaf.GroupIndex += baseGroupIndex;
                    }
                    modelData.m_Nodes.insert(modelData.m_Nodes.end(), products.Hierarchy.begin(), products.Hierarchy.end());
                    modelData.m_TriangleCount += prim.primCount / 3u;

                    cellDraws.push_back({ baseNodeIndex, mp.BBox });
                    cellBBox.AddBoundingBox(mp.BBox);
                    const Vector3 worldCenter = mp.BBox.GetCenter() + cellOrigin;
                    const float radius = static_cast<float>(Length(mp.BBox.GetDimensions())) * 0.5f;
                    cellSphere = cellSphere.Union(BoundingSphere(worldCenter, radius));

                    ++outStats.OutputPrimitives;
                    outStats.BatchedTriangles += prim.primCount / 3u;
                }
            }

            if (!cellDraws.empty())
            {
                if (modelData.m_SceneGraph.size() > UINT16_MAX)
                {
                    Utility::Printf("[StaticMeshBatcher] Warning: scene graph exceeded 16-bit matrixIdx limit.\n");
                    break;
                }
                const uint32_t nodeIdx = AppendRootLeafGraphNode(modelData.m_SceneGraph, cellOrigin);
                const size_t meshSize = sizeof(Mesh) + sizeof(Mesh::Draw) * (cellDraws.size() - 1u);
                Mesh* mesh = static_cast<Mesh*>(std::malloc(meshSize));
                mesh->numDraws = static_cast<uint32_t>(cellDraws.size());
                mesh->matrixIdx = static_cast<uint16_t>(nodeIdx);
                mesh->padding = 0u;
                for (size_t d = 0; d < cellDraws.size(); ++d)
                {
                    mesh->draw[d].rootNodeIndex = cellDraws[d].RootNodeIndex;
                    mesh->draw[d].boundingBoxMin[0] = static_cast<float>(cellDraws[d].BBox.GetMin().GetX());
                    mesh->draw[d].boundingBoxMin[1] = static_cast<float>(cellDraws[d].BBox.GetMin().GetY());
                    mesh->draw[d].boundingBoxMin[2] = static_cast<float>(cellDraws[d].BBox.GetMin().GetZ());
                    mesh->draw[d].boundingBoxMax[0] = static_cast<float>(cellDraws[d].BBox.GetMax().GetX());
                    mesh->draw[d].boundingBoxMax[1] = static_cast<float>(cellDraws[d].BBox.GetMax().GetY());
                    mesh->draw[d].boundingBoxMax[2] = static_cast<float>(cellDraws[d].BBox.GetMax().GetZ());
                }
                modelData.m_Meshes.push_back(mesh);

                AxisAlignedBox worldCellBox(cellBBox.GetMin() + cellOrigin, cellBBox.GetMax() + cellOrigin);
                modelData.m_BoundingBox.AddBoundingBox(worldCellBox);
                modelData.m_BoundingSphere = modelData.m_BoundingSphere.Union(cellSphere);

                outStats.BatchedRequests += cellMergedReqs;
                ++outStats.OutputBatches;
            }

            if ((ci + 1u) % std::max<size_t>(1, activeCells.size() / 10) == 0 || ci + 1u == activeCells.size())
            {
                Utility::Printf(
                    "[StaticMeshBatcher] Progress: %zu/%zu cells (batches=%u, mergedPrims=%u, tris=%llu)\n",
                    ci + 1u, activeCells.size(), outStats.OutputBatches, outStats.OutputPrimitives,
                    static_cast<unsigned long long>(outStats.BatchedTriangles));
            }
        }

        batchFile.close();
        if (!batchFile)
        {
            Utility::Printf("[StaticMeshBatcher] Error flushing batch temp file.\n");
            return false;
        }
        if (wroteAnyBlob)
            streamCtx.TempFilesToClean.push_back(batchTempPath.wstring());
        else
        {
            std::error_code ec;
            std::filesystem::remove(batchTempPath, ec);
        }

        outStats.RemainingRequests = static_cast<uint32_t>(outRemainingRequests.size());
        Utility::Printf(
            "[StaticMeshBatcher] Done: batched %u/%u requests into %u spatial meshes (%u primitives, %llu tris); %u requests standalone.\n",
            outStats.BatchedRequests, outStats.InputRequests, outStats.OutputBatches,
            outStats.OutputPrimitives, static_cast<unsigned long long>(outStats.BatchedTriangles),
            outStats.RemainingRequests);
        return true;
    }
}
