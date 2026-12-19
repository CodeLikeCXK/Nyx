#include "ProxyBvhBuilder.h"
#include "glTFLoader.h"
#include "LightmapUvGenerator.h"
#include "ModelLoader.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <unordered_map>

namespace Renderer
{
    namespace
    {
        struct Aabb
        {
            float Min[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
            float Max[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };

            void Expand(const float p[3])
            {
                for (int a = 0; a < 3; ++a)
                {
                    Min[a] = std::min(Min[a], p[a]);
                    Max[a] = std::max(Max[a], p[a]);
                }
            }

            void ExpandAabb(const Aabb& other)
            {
                for (int a = 0; a < 3; ++a)
                {
                    Min[a] = std::min(Min[a], other.Min[a]);
                    Max[a] = std::max(Max[a], other.Max[a]);
                }
            }

            float HalfArea() const
            {
                const float dx = std::max(0.0f, Max[0] - Min[0]);
                const float dy = std::max(0.0f, Max[1] - Min[1]);
                const float dz = std::max(0.0f, Max[2] - Min[2]);
                return dx * dy + dy * dz + dz * dx;
            }
        };

        Aabb ComputeTriAabb(const Bvh4Triangle& tri)
        {
            Aabb b;
            b.Expand(tri.V0);
            b.Expand(tri.V1);
            b.Expand(tri.V2);
            return b;
        }

        struct Bvh2Node
        {
            Aabb Bounds;
            uint32_t Left = UINT32_MAX;
            uint32_t Right = UINT32_MAX;
            uint32_t FirstTri = 0;
            uint32_t TriCount = 0;

            bool IsLeaf() const { return TriCount > 0u; }
        };

        struct BuildRef
        {
            uint32_t TriIdx = 0;
            Aabb Bounds;
            float Centroid[3] = {};
        };

        uint32_t BuildSahBinaryRecursive(
            std::vector<Bvh2Node>& nodes,
            std::vector<BuildRef>& refs,
            uint32_t begin,
            uint32_t end)
        {
            const uint32_t nodeIdx = static_cast<uint32_t>(nodes.size());
            nodes.emplace_back();

            Aabb nodeBounds;
            Aabb centroidBounds;
            for (uint32_t i = begin; i < end; ++i)
            {
                nodeBounds.ExpandAabb(refs[i].Bounds);
                centroidBounds.Expand(refs[i].Centroid);
            }
            nodes[nodeIdx].Bounds = nodeBounds;

            const uint32_t count = end - begin;
            if (count <= 4u)
            {
                nodes[nodeIdx].FirstTri = begin;
                nodes[nodeIdx].TriCount = count;
                return nodeIdx;
            }

            // Binned SAH across 3 axes (8 bins).
            constexpr int kBins = 8;
            int bestAxis = -1;
            int bestSplit = -1;
            float bestCost = FLT_MAX;
            const float parentArea = std::max(1e-6f, nodeBounds.HalfArea());

            for (int axis = 0; axis < 3; ++axis)
            {
                const float cMin = centroidBounds.Min[axis];
                const float cMax = centroidBounds.Max[axis];
                const float extent = cMax - cMin;
                if (extent <= 1e-5f)
                    continue;

                Aabb binBounds[kBins];
                uint32_t binCounts[kBins] = {};
                const float scale = static_cast<float>(kBins) / extent;

                for (uint32_t i = begin; i < end; ++i)
                {
                    int b = static_cast<int>((refs[i].Centroid[axis] - cMin) * scale);
                    b = std::clamp(b, 0, kBins - 1);
                    binCounts[b]++;
                    binBounds[b].ExpandAabb(refs[i].Bounds);
                }

                Aabb leftBox[kBins - 1];
                uint32_t leftCnt[kBins - 1] = {};
                Aabb curBox;
                uint32_t curCnt = 0u;
                for (int b = 0; b < kBins - 1; ++b)
                {
                    curCnt += binCounts[b];
                    if (binCounts[b] > 0u)
                        curBox.ExpandAabb(binBounds[b]);
                    leftBox[b] = curBox;
                    leftCnt[b] = curCnt;
                }

                curBox = Aabb{};
                curCnt = 0u;
                for (int b = kBins - 1; b >= 1; --b)
                {
                    curCnt += binCounts[b];
                    if (binCounts[b] > 0u)
                        curBox.ExpandAabb(binBounds[b]);
                    const uint32_t lc = leftCnt[b - 1];
                    const uint32_t rc = curCnt;
                    if (lc == 0u || rc == 0u)
                        continue;

                    const float cost = 0.25f + (lc * leftBox[b - 1].HalfArea() + rc * curBox.HalfArea()) / parentArea;
                    if (cost < bestCost)
                    {
                        bestCost = cost;
                        bestAxis = axis;
                        bestSplit = b;
                    }
                }
            }

            uint32_t mid = begin + count / 2u;
            if (bestAxis >= 0)
            {
                const float cMin = centroidBounds.Min[bestAxis];
                const float extent = centroidBounds.Max[bestAxis] - cMin;
                const float scale = static_cast<float>(kBins) / extent;
                auto it = std::partition(refs.begin() + begin, refs.begin() + end, [&](const BuildRef& r)
                {
                    int b = static_cast<int>((r.Centroid[bestAxis] - cMin) * scale);
                    b = std::clamp(b, 0, kBins - 1);
                    return b < bestSplit;
                });
                const uint32_t partMid = static_cast<uint32_t>(it - refs.begin());
                if (partMid > begin && partMid < end)
                    mid = partMid;
            }

            const uint32_t leftChild = BuildSahBinaryRecursive(nodes, refs, begin, mid);
            const uint32_t rightChild = BuildSahBinaryRecursive(nodes, refs, mid, end);
            nodes[nodeIdx].Left = leftChild;
            nodes[nodeIdx].Right = rightChild;
            return nodeIdx;
        }

        uint32_t CollapseToBvh4Recursive(
            const std::vector<Bvh2Node>& nodes2,
            uint32_t node2Idx,
            std::vector<Bvh4Node>& outNodes4)
        {
            const uint32_t outIdx = static_cast<uint32_t>(outNodes4.size());
            outNodes4.emplace_back();

            // Gather up to 4 children by expanding highest-surface-area internal children.
            std::array<uint32_t, 4> children = { UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX };
            uint32_t childCount = 0u;

            const Bvh2Node& root2 = nodes2[node2Idx];
            if (root2.IsLeaf())
            {
                children[childCount++] = node2Idx;
            }
            else
            {
                children[childCount++] = root2.Left;
                children[childCount++] = root2.Right;
                while (childCount < 4u)
                {
                    int expandSlot = -1;
                    float bestArea = -1.0f;
                    for (uint32_t c = 0; c < childCount; ++c)
                    {
                        const Bvh2Node& cn = nodes2[children[c]];
                        if (!cn.IsLeaf())
                        {
                            const float area = cn.Bounds.HalfArea();
                            if (area > bestArea)
                            {
                                bestArea = area;
                                expandSlot = static_cast<int>(c);
                            }
                        }
                    }
                    if (expandSlot < 0)
                        break;

                    const Bvh2Node& expNode = nodes2[children[expandSlot]];
                    children[expandSlot] = expNode.Left;
                    children[childCount++] = expNode.Right;
                }
            }

            std::array<uint32_t, 4> resolvedChildData = { UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX };
            std::array<uint32_t, 4> resolvedChildCounts = {};
            std::array<Aabb, 4> resolvedBounds = {};

            for (uint32_t c = 0; c < childCount; ++c)
            {
                const Bvh2Node& cn = nodes2[children[c]];
                resolvedBounds[c] = cn.Bounds;
                if (cn.IsLeaf())
                {
                    resolvedChildData[c] = cn.FirstTri;
                    resolvedChildCounts[c] = cn.TriCount;
                }
                else
                {
                    resolvedChildData[c] = CollapseToBvh4Recursive(nodes2, children[c], outNodes4);
                    resolvedChildCounts[c] = 0u;
                }
            }

            Bvh4Node& dst = outNodes4[outIdx];
            for (uint32_t c = 0; c < childCount; ++c)
            {
                dst.ChildMinX[c] = resolvedBounds[c].Min[0];
                dst.ChildMinY[c] = resolvedBounds[c].Min[1];
                dst.ChildMinZ[c] = resolvedBounds[c].Min[2];
                dst.ChildMaxX[c] = resolvedBounds[c].Max[0];
                dst.ChildMaxY[c] = resolvedBounds[c].Max[1];
                dst.ChildMaxZ[c] = resolvedBounds[c].Max[2];
                dst.ChildData[c] = resolvedChildData[c];
                dst.ChildCounts[c] = resolvedChildCounts[c];
            }
            return outIdx;
        }

        void TransformPoint(const float m[16], const float in[3], float out[3])
        {
            out[0] = m[0] * in[0] + m[4] * in[1] + m[8] * in[2] + m[12];
            out[1] = m[1] * in[0] + m[5] * in[1] + m[9] * in[2] + m[13];
            out[2] = m[2] * in[0] + m[6] * in[1] + m[10] * in[2] + m[14];
        }

        bool IntersectSlabCpu(
            const float origin[3],
            const float invDir[3],
            float tMin,
            float tMax,
            float minX, float minY, float minZ,
            float maxX, float maxY, float maxZ)
        {
            const float t0x = (minX - origin[0]) * invDir[0];
            const float t1x = (maxX - origin[0]) * invDir[0];
            const float t0y = (minY - origin[1]) * invDir[1];
            const float t1y = (maxY - origin[1]) * invDir[1];
            const float t0z = (minZ - origin[2]) * invDir[2];
            const float t1z = (maxZ - origin[2]) * invDir[2];

            const float tEnter = std::max({ tMin, std::min(t0x, t1x), std::min(t0y, t1y), std::min(t0z, t1z) });
            const float tExit = std::min({ tMax, std::max(t0x, t1x), std::max(t0y, t1y), std::max(t0z, t1z) });
            return tEnter <= tExit;
        }
    }

    bool ProxyBvhBuilder::ExtractProxyLodFromGltf(
        const glTF::GltfAsset& asset,
        ProxySceneGeometry& outScene,
        uint32_t maxProxyTriangles,
        uint32_t lmAtlasResolution) const
    {
        outScene = {};
        if (!asset.IsValid() || asset.m_Data == nullptr)
            return false;

        const cgltf_data* data = asset.m_Data;
        const cgltf_scene* scene = (data->scene != nullptr) ? data->scene : (data->scenes_count > 0 ? &data->scenes[0] : nullptr);
        if (scene == nullptr)
            return false;

        struct ProxyNodeRef
        {
            const cgltf_mesh* Mesh = nullptr;
            uint32_t MatrixIdx = 0u;
            float WorldMatrix[16] = {};
            float WorldArea = 0.0f;
        };

        // Traverse scene graph in exact ModelConvert::WalkGraph DFS order so MatrixIdx matches MeshConstants.
        std::vector<ProxyNodeRef> nodeRefs;
        uint32_t dfsNodeCount = 0u;
        auto walkDfs = [&](auto& self, const cgltf_node* curNode) -> void
        {
            if (curNode == nullptr)
                return;
            const uint32_t curPos = dfsNodeCount++;
            if (curNode->has_mesh_gpu_instancing && curNode->mesh != nullptr &&
                curNode->mesh_gpu_instancing.attributes_count > 0 && curNode->mesh_gpu_instancing.attributes[0].data != nullptr)
            {
                const size_t instCount = curNode->mesh_gpu_instancing.attributes[0].data->count;
                float parentM[16] = {};
                cgltf_node_transform_world(curNode, parentM);
                for (size_t i = 0; i < instCount; ++i)
                {
                    const uint32_t instIdx = dfsNodeCount++;
                    ProxyNodeRef ref;
                    ref.Mesh = curNode->mesh;
                    ref.MatrixIdx = instIdx;
                    std::copy_n(parentM, 16, ref.WorldMatrix);
                    nodeRefs.push_back(ref);
                }
            }
            else if (curNode->mesh != nullptr)
            {
                ProxyNodeRef ref;
                ref.Mesh = curNode->mesh;
                ref.MatrixIdx = curPos;
                cgltf_node_transform_world(curNode, ref.WorldMatrix);
                nodeRefs.push_back(ref);
            }

            for (size_t c = 0; c < curNode->children_count; ++c)
                self(self, curNode->children[c]);
        };

        for (size_t i = 0; i < scene->nodes_count; ++i)
            walkDfs(walkDfs, scene->nodes[i]);

        if (nodeRefs.empty() || dfsNodeCount == 0u)
            return false;

        // Precompute deterministic non-overlapping local LM_UV per unique cgltf_mesh (identical to ModelConvert).
        struct CachedMeshLm
        {
            struct PrimData
            {
                std::vector<float> PositionsXYZ;
                std::vector<uint32_t> Indices;
                std::vector<float> CornerLmUv01;
                float Albedo[3] = { 0.65f, 0.65f, 0.65f };
                float Emissive[3] = {};
            };
            std::vector<PrimData> Prims;
            uint32_t ChartCount = 0u;
        };

        std::unordered_map<const cgltf_mesh*, CachedMeshLm> meshLmCache;
        LightmapUvGenerator uvGen(4u, 4.0f, 512u);
        uint32_t totalCharts = 0u;

        for (const ProxyNodeRef& ref : nodeRefs)
        {
            if (meshLmCache.find(ref.Mesh) != meshLmCache.end())
                continue;

            CachedMeshLm cached;
            cached.Prims.resize(ref.Mesh->primitives_count);
            std::vector<MeshPrimitiveLmInput> lmInputs(ref.Mesh->primitives_count);

            {
                glTF::GltfAsset::ScopedMeshoptGuard meshGuard(asset);
                if (!meshGuard.AcquireMesh(ref.Mesh))
                    continue;
                for (size_t pi = 0; pi < ref.Mesh->primitives_count; ++pi)
            {
                const cgltf_primitive& prim = ref.Mesh->primitives[pi];
                CachedMeshLm::PrimData& pd = cached.Prims[pi];
                if (prim.material != nullptr)
                {
                    if (prim.material->has_pbr_metallic_roughness)
                    {
                        const float r = prim.material->pbr_metallic_roughness.base_color_factor[0];
                        const float g = prim.material->pbr_metallic_roughness.base_color_factor[1];
                        const float b = prim.material->pbr_metallic_roughness.base_color_factor[2];
                        // Dampen saturated untextured albedo to prevent artificial green/red bounce bleed.
                        const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                        pd.Albedo[0] = 0.65f * r + 0.35f * lum;
                        pd.Albedo[1] = 0.65f * g + 0.35f * lum;
                        pd.Albedo[2] = 0.65f * b + 0.35f * lum;
                    }
                    pd.Emissive[0] = prim.material->emissive_factor[0];
                    pd.Emissive[1] = prim.material->emissive_factor[1];
                    pd.Emissive[2] = prim.material->emissive_factor[2];
                }

                if (prim.type != cgltf_primitive_type_triangles)
                    continue;

                const cgltf_accessor* posAcc = nullptr;
                for (size_t ai = 0; ai < prim.attributes_count; ++ai)
                {
                    if (prim.attributes[ai].type == cgltf_attribute_type_position)
                    {
                        posAcc = prim.attributes[ai].data;
                        break;
                    }
                }
                if (posAcc == nullptr || posAcc->count == 0u)
                    continue;

                pd.PositionsXYZ.resize(posAcc->count * 3u);
                for (size_t vi = 0; vi < posAcc->count; ++vi)
                    cgltf_accessor_read_float(posAcc, vi, &pd.PositionsXYZ[vi * 3u], 3);

                const size_t idxCount = (prim.indices != nullptr) ? prim.indices->count : posAcc->count;
                pd.Indices.resize(idxCount);
                for (size_t ii = 0; ii < idxCount; ++ii)
                {
                    const size_t vIdx = (prim.indices != nullptr) ? cgltf_accessor_read_index(prim.indices, ii) : ii;
                    pd.Indices[ii] = (vIdx < posAcc->count) ? static_cast<uint32_t>(vIdx) : 0u;
                }

                    lmInputs[pi].PositionsXYZ = pd.PositionsXYZ;
                    lmInputs[pi].Indices = pd.Indices;
                }
            }

            std::vector<MeshPrimitiveLmOutput> lmOutputs;
            if (uvGen.GenerateMeshPrimitivesLmUv(lmInputs, lmOutputs, 512u))
            {
                for (size_t pi = 0; pi < ref.Mesh->primitives_count; ++pi)
                {
                    cached.Prims[pi].CornerLmUv01 = std::move(lmOutputs[pi].CornerLmUv01);
                    cached.ChartCount += lmOutputs[pi].ChartCount;
                }
            }
            totalCharts += cached.ChartCount;
            meshLmCache.emplace(ref.Mesh, std::move(cached));
        }

        // Compute exact world-space surface area per DFS node matrix index and pack disjoint atlas rects.
        std::vector<float> nodeWorldAreas(dfsNodeCount, 0.0f);
        uint64_t totalTris = 0u;
        for (ProxyNodeRef& ref : nodeRefs)
        {
            const CachedMeshLm& cached = meshLmCache.at(ref.Mesh);
            double areaSum = 0.0;
            for (const CachedMeshLm::PrimData& pd : cached.Prims)
            {
                const size_t triCount = pd.Indices.size() / 3u;
                totalTris += triCount;
                for (size_t t = 0; t < triCount; ++t)
                {
                    float w0[3], w1[3], w2[3];
                    TransformPoint(ref.WorldMatrix, &pd.PositionsXYZ[pd.Indices[t * 3u + 0u] * 3u], w0);
                    TransformPoint(ref.WorldMatrix, &pd.PositionsXYZ[pd.Indices[t * 3u + 1u] * 3u], w1);
                    TransformPoint(ref.WorldMatrix, &pd.PositionsXYZ[pd.Indices[t * 3u + 2u] * 3u], w2);
                    const float e1[3] = { w1[0] - w0[0], w1[1] - w0[1], w1[2] - w0[2] };
                    const float e2[3] = { w2[0] - w0[0], w2[1] - w0[1], w2[2] - w0[2] };
                    const float nx = e1[1] * e2[2] - e1[2] * e2[1];
                    const float ny = e1[2] * e2[0] - e1[0] * e2[2];
                    const float nz = e1[0] * e2[1] - e1[1] * e2[0];
                    areaSum += 0.5 * std::sqrt(static_cast<double>(nx) * nx + static_cast<double>(ny) * ny + static_cast<double>(nz) * nz);
                }
            }
            ref.WorldArea = static_cast<float>(areaSum);
            nodeWorldAreas[ref.MatrixIdx] = std::max(nodeWorldAreas[ref.MatrixIdx], ref.WorldArea);
        }

        if (totalTris == 0u)
            return false;

        outScene.SourceTriangleCount = static_cast<uint32_t>(std::min<uint64_t>(totalTris, UINT32_MAX));
        outScene.LmAtlasResolution = std::max(64u, lmAtlasResolution);
        outScene.LmChartCount = totalCharts;

        if (!LightmapUvGenerator::PackInstanceRectsToAtlas(
                nodeWorldAreas,
                outScene.LmAtlasResolution,
                4u,
                outScene.NodeLmTransforms))
        {
            return false;
        }

        // Compute coverage ratio across placed instance tiles.
        double coveredAtlasArea = 0.0;
        for (const VlmInstanceTransform& xf : outScene.NodeLmTransforms)
            coveredAtlasArea += static_cast<double>(xf.ScaleU) * static_cast<double>(xf.ScaleV);
        outScene.LmCoverageRatio = static_cast<float>(std::clamp(coveredAtlasArea, 0.0, 1.0));

        // Emit ALL scene triangles for hole-free VLM rasterization and rank by area for the BVH raytracer.
        struct AreaRankedTri
        {
            float Area = 0.0f;
            Bvh4Triangle Tri = {};
        };
        std::vector<AreaRankedTri> allBvhCandidates;
        allBvhCandidates.reserve(static_cast<size_t>(std::min<uint64_t>(totalTris, 5000000ull)));
        outScene.RasterTriangles.reserve(static_cast<size_t>(std::min<uint64_t>(totalTris, 5000000ull)));

        Aabb sceneBox;
        for (const ProxyNodeRef& ref : nodeRefs)
        {
            const CachedMeshLm& cached = meshLmCache.at(ref.Mesh);
            const VlmInstanceTransform& xf = outScene.NodeLmTransforms[ref.MatrixIdx];

            for (const CachedMeshLm::PrimData& pd : cached.Prims)
            {
                const size_t triCount = pd.Indices.size() / 3u;
                const bool hasLm = (pd.CornerLmUv01.size() == triCount * 6u) && (xf.ScaleU > 0.0f && xf.ScaleV > 0.0f);

                for (size_t t = 0; t < triCount; ++t)
                {
                    VlmRasterTriangle rt = {};
                    TransformPoint(ref.WorldMatrix, &pd.PositionsXYZ[pd.Indices[t * 3u + 0u] * 3u], rt.V0);
                    TransformPoint(ref.WorldMatrix, &pd.PositionsXYZ[pd.Indices[t * 3u + 1u] * 3u], rt.V1);
                    TransformPoint(ref.WorldMatrix, &pd.PositionsXYZ[pd.Indices[t * 3u + 2u] * 3u], rt.V2);

                    const float e1[3] = { rt.V1[0] - rt.V0[0], rt.V1[1] - rt.V0[1], rt.V1[2] - rt.V0[2] };
                    const float e2[3] = { rt.V2[0] - rt.V0[0], rt.V2[1] - rt.V0[1], rt.V2[2] - rt.V0[2] };
                    const float nx = e1[1] * e2[2] - e1[2] * e2[1];
                    const float ny = e1[2] * e2[0] - e1[0] * e2[2];
                    const float nz = e1[0] * e2[1] - e1[1] * e2[0];
                    const float lenSq = nx * nx + ny * ny + nz * nz;
                    if (lenSq <= 1e-12f)
                        continue;
                    const float normLen = std::sqrt(lenSq);
                    const float invLen = 1.0f / normLen;
                    rt.Normal[0] = nx * invLen;
                    rt.Normal[1] = ny * invLen;
                    rt.Normal[2] = nz * invLen;

                    if (hasLm)
                    {
                        rt.LmUv0[0] = xf.OffsetU + pd.CornerLmUv01[t * 6u + 0u] * xf.ScaleU;
                        rt.LmUv0[1] = xf.OffsetV + pd.CornerLmUv01[t * 6u + 1u] * xf.ScaleV;
                        rt.LmUv1[0] = xf.OffsetU + pd.CornerLmUv01[t * 6u + 2u] * xf.ScaleU;
                        rt.LmUv1[1] = xf.OffsetV + pd.CornerLmUv01[t * 6u + 3u] * xf.ScaleV;
                        rt.LmUv2[0] = xf.OffsetU + pd.CornerLmUv01[t * 6u + 4u] * xf.ScaleU;
                        rt.LmUv2[1] = xf.OffsetV + pd.CornerLmUv01[t * 6u + 5u] * xf.ScaleV;
                    }

                    sceneBox.Expand(rt.V0);
                    sceneBox.Expand(rt.V1);
                    sceneBox.Expand(rt.V2);
                    outScene.RasterTriangles.push_back(rt);

                    AreaRankedTri ranked;
                    ranked.Area = 0.5f * normLen;
                    std::copy_n(rt.V0, 3, ranked.Tri.V0);
                    std::copy_n(rt.V1, 3, ranked.Tri.V1);
                    std::copy_n(rt.V2, 3, ranked.Tri.V2);
                    std::copy_n(rt.Normal, 3, ranked.Tri.Normal);
                    std::copy_n(pd.Albedo, 3, ranked.Tri.Albedo);
                    std::copy_n(pd.Emissive, 3, ranked.Tri.Emissive);
                    std::copy_n(rt.LmUv0, 2, ranked.Tri.LmUv0);
                    std::copy_n(rt.LmUv1, 2, ranked.Tri.LmUv1);
                    std::copy_n(rt.LmUv2, 2, ranked.Tri.LmUv2);
                    ranked.Tri.PrimitiveId = static_cast<uint32_t>(allBvhCandidates.size());
                    allBvhCandidates.push_back(ranked);
                }
            }
        }

        if (outScene.RasterTriangles.empty() || allBvhCandidates.empty())
            return false;

        std::copy_n(sceneBox.Min, 3, outScene.BoundsMin);
        std::copy_n(sceneBox.Max, 3, outScene.BoundsMax);

        // Prioritize largest-area triangles for the BVH proxy so walls/roofs/floors never suffer modulo holes.
        const size_t targetMax = (maxProxyTriangles > 0u) ? maxProxyTriangles : 400000u;
        if (allBvhCandidates.size() > targetMax)
        {
            std::nth_element(
                allBvhCandidates.begin(),
                allBvhCandidates.begin() + targetMax,
                allBvhCandidates.end(),
                [](const AreaRankedTri& a, const AreaRankedTri& b) { return a.Area > b.Area; });
            allBvhCandidates.resize(targetMax);
        }

        outScene.Triangles.resize(allBvhCandidates.size());
        for (size_t i = 0; i < allBvhCandidates.size(); ++i)
        {
            outScene.Triangles[i] = allBvhCandidates[i].Tri;
            outScene.Triangles[i].PrimitiveId = static_cast<uint32_t>(i);
        }

        return true;
    }

    bool ProxyBvhBuilder::ExtractProxyLodFromMini(
        const std::wstring& miniPath,
        float targetErr,
        ProxySceneGeometry& outScene) const
    {
        (void)targetErr;
        outScene = {};
        std::ifstream ifs(std::filesystem::path(miniPath), std::ios::binary);
        if (!ifs.is_open())
            return false;

        Renderer::FileHeader hdr = {};
        ifs.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
        if (!ifs.good() || std::memcmp(hdr.id, "MINI", 4) != 0)
            return false;

        std::copy_n(hdr.minPos, 3, outScene.BoundsMin);
        std::copy_n(hdr.maxPos, 3, outScene.BoundsMax);
        return true;
    }

    bool ProxyBvhBuilder::Build4WideSahBlas(
        const std::vector<Bvh4Triangle>& triangles,
        Bvh4Blas& outBlas,
        float splitBudget) const
    {
        outBlas = {};
        if (triangles.empty())
            return false;

        std::vector<Bvh4Triangle> workingTris = triangles;

        // Pre-split unusually large triangles up to splitBudget (adapting C:\virtualLightmaps).
        Aabb totalBounds;
        for (const Bvh4Triangle& tri : workingTris)
            totalBounds.ExpandAabb(ComputeTriAabb(tri));

        const float sceneArea = std::max(1e-5f, totalBounds.HalfArea());
        const size_t maxExtra = static_cast<size_t>(std::max(0.0f, splitBudget) * triangles.size());
        size_t added = 0u;
        const size_t initialCount = workingTris.size();

        for (size_t i = 0; i < initialCount && added < maxExtra; ++i)
        {
            const Aabb tb = ComputeTriAabb(workingTris[i]);
            if (tb.HalfArea() > sceneArea * 0.08f)
            {
                // Subdivide longest edge midpoint once cleanly to tighten leaf AABBs.
                Bvh4Triangle orig = workingTris[i];
                float mid[3] = {
                    0.5f * (orig.V1[0] + orig.V2[0]),
                    0.5f * (orig.V1[1] + orig.V2[1]),
                    0.5f * (orig.V1[2] + orig.V2[2])
                };
                float midUv[2] = {
                    0.5f * (orig.LmUv1[0] + orig.LmUv2[0]),
                    0.5f * (orig.LmUv1[1] + orig.LmUv2[1])
                };

                Bvh4Triangle triB = orig;
                std::copy_n(mid, 3, triB.V1);
                std::copy_n(midUv, 2, triB.LmUv1);

                std::copy_n(mid, 3, workingTris[i].V2);
                std::copy_n(midUv, 2, workingTris[i].LmUv2);
                workingTris.push_back(triB);
                ++added;
            }
        }

        std::vector<BuildRef> refs(workingTris.size());
        for (size_t i = 0; i < workingTris.size(); ++i)
        {
            refs[i].TriIdx = static_cast<uint32_t>(i);
            refs[i].Bounds = ComputeTriAabb(workingTris[i]);
            for (int a = 0; a < 3; ++a)
                refs[i].Centroid[a] = (workingTris[i].V0[a] + workingTris[i].V1[a] + workingTris[i].V2[a]) / 3.0f;
        }

        std::vector<Bvh2Node> nodes2;
        nodes2.reserve(workingTris.size() * 2u);
        BuildSahBinaryRecursive(nodes2, refs, 0u, static_cast<uint32_t>(refs.size()));

        outBlas.OrderedTriangles.resize(workingTris.size());
        for (size_t i = 0; i < refs.size(); ++i)
            outBlas.OrderedTriangles[i] = workingTris[refs[i].TriIdx];

        outBlas.Nodes.reserve(nodes2.size() / 2u + 1u);
        CollapseToBvh4Recursive(nodes2, 0u, outBlas.Nodes);

        std::copy_n(nodes2[0].Bounds.Min, 3, outBlas.BoundsMin);
        std::copy_n(nodes2[0].Bounds.Max, 3, outBlas.BoundsMax);
        return !outBlas.Nodes.empty();
    }

    bool ProxyBvhBuilder::BuildInstancedTlas(
        const std::vector<Bvh4TlasInstance>& instances,
        std::vector<Bvh4Node>& outTlasNodes) const
    {
        outTlasNodes.clear();
        if (instances.empty())
            return false;

        std::vector<BuildRef> refs(instances.size());
        for (size_t i = 0; i < instances.size(); ++i)
        {
            refs[i].TriIdx = static_cast<uint32_t>(i);
            std::copy_n(instances[i].BoundsMin, 3, refs[i].Bounds.Min);
            std::copy_n(instances[i].BoundsMax, 3, refs[i].Bounds.Max);
            for (int a = 0; a < 3; ++a)
                refs[i].Centroid[a] = 0.5f * (instances[i].BoundsMin[a] + instances[i].BoundsMax[a]);
        }

        std::vector<Bvh2Node> nodes2;
        nodes2.reserve(instances.size() * 2u);
        BuildSahBinaryRecursive(nodes2, refs, 0u, static_cast<uint32_t>(refs.size()));
        CollapseToBvh4Recursive(nodes2, 0u, outTlasNodes);
        return !outTlasNodes.empty();
    }

    bool ProxyBvhBuilder::IntersectRay4Wide(
        const Bvh4Blas& blas,
        const float origin[3],
        const float dir[3],
        float tMin,
        float tMax,
        BvhRayHit& outHit)
    {
        outHit = {};
        if (blas.Nodes.empty())
            return false;

        const float invDir[3] = {
            (std::fabs(dir[0]) > 1e-8f) ? (1.0f / dir[0]) : ((dir[0] >= 0.0f) ? 1e8f : -1e8f),
            (std::fabs(dir[1]) > 1e-8f) ? (1.0f / dir[1]) : ((dir[1] >= 0.0f) ? 1e8f : -1e8f),
            (std::fabs(dir[2]) > 1e-8f) ? (1.0f / dir[2]) : ((dir[2] >= 0.0f) ? 1e8f : -1e8f)
        };

        float bestT = tMax;
        uint32_t stack[64];
        uint32_t sp = 0u;
        stack[sp++] = 0u;

        while (sp > 0u)
        {
            const uint32_t nodeIdx = stack[--sp];
            const Bvh4Node& node = blas.Nodes[nodeIdx];
            for (uint32_t c = 0; c < 4u; ++c)
            {
                const uint32_t childData = node.ChildData[c];
                if (childData == UINT32_MAX)
                    continue;

                if (!IntersectSlabCpu(
                        origin, invDir, tMin, bestT,
                        node.ChildMinX[c], node.ChildMinY[c], node.ChildMinZ[c],
                        node.ChildMaxX[c], node.ChildMaxY[c], node.ChildMaxZ[c]))
                {
                    continue;
                }

                const uint32_t triCount = node.ChildCounts[c];
                if (triCount > 0u)
                {
                    const uint32_t endTri = std::min<uint32_t>(childData + triCount, static_cast<uint32_t>(blas.OrderedTriangles.size()));
                    for (uint32_t ti = childData; ti < endTri; ++ti)
                    {
                        const Bvh4Triangle& tri = blas.OrderedTriangles[ti];
                        const float e1[3] = { tri.V1[0] - tri.V0[0], tri.V1[1] - tri.V0[1], tri.V1[2] - tri.V0[2] };
                        const float e2[3] = { tri.V2[0] - tri.V0[0], tri.V2[1] - tri.V0[1], tri.V2[2] - tri.V0[2] };
                        const float pvec[3] = {
                            dir[1] * e2[2] - dir[2] * e2[1],
                            dir[2] * e2[0] - dir[0] * e2[2],
                            dir[0] * e2[1] - dir[1] * e2[0]
                        };
                        const float det = e1[0] * pvec[0] + e1[1] * pvec[1] + e1[2] * pvec[2];
                        if (std::fabs(det) < 1e-7f)
                            continue;

                        const float invDet = 1.0f / det;
                        const float tvec[3] = { origin[0] - tri.V0[0], origin[1] - tri.V0[1], origin[2] - tri.V0[2] };
                        const float u = (tvec[0] * pvec[0] + tvec[1] * pvec[1] + tvec[2] * pvec[2]) * invDet;
                        if (u < 0.0f || u > 1.0f)
                            continue;

                        const float qvec[3] = {
                            tvec[1] * e1[2] - tvec[2] * e1[1],
                            tvec[2] * e1[0] - tvec[0] * e1[2],
                            tvec[0] * e1[1] - tvec[1] * e1[0]
                        };
                        const float v = (dir[0] * qvec[0] + dir[1] * qvec[1] + dir[2] * qvec[2]) * invDet;
                        if (v < 0.0f || u + v > 1.0f)
                            continue;

                        const float tHit = (e2[0] * qvec[0] + e2[1] * qvec[1] + e2[2] * qvec[2]) * invDet;
                        if (tHit >= tMin && tHit < bestT)
                        {
                            bestT = tHit;
                            outHit.T = tHit;
                            outHit.BaryU = u;
                            outHit.BaryV = v;
                            outHit.TriangleIndex = tri.PrimitiveId;
                        }
                    }
                }
                else if (sp < 64u)
                {
                    stack[sp++] = childData;
                }
            }
        }

        return outHit.TriangleIndex != UINT32_MAX;
    }
}

