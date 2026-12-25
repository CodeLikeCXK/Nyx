#include "../Common/CommonResources.slang"
#include "../Common/CullCommon.slang"

struct BfsDagCullConstants
{
    float4x4 ViewProjMatrix;
    float4x4 PrevViewProjMatrix;
    float3 ViewerPos;
    float LodScale;
    float PixelErrorThreshold;
    float LodErrorNear;
    float LodErrorFar;
    float LodDistNear;
    float LodDistFar;
    uint ViewportWidth;
    uint ViewportHeight;
    uint PassIndex;
    uint BvhLevel;
    uint MaxNodesCapacity;
    uint MaxCandidateMeshlets;
    uint MaxVisibleMeshlets;
    uint HasHistory;
    uint EnableHzbCull;
    float MinScreenExtentPixels;
    float MinNodeExtentPixels;
    float Tier2LodScale;
    float Tier3LodScale;
    float Tier2MinExtentPixels;
    float Tier3MinExtentPixels;
    float4 HZBSizeAndInv;
#ifdef NYX_SM62_BINDLESS
    uint2 PreviousHZB;
    uint2 CurrentHZB;
#else
    DescriptorHandle<Texture2D<float>> PreviousHZB;
    DescriptorHandle<Texture2D<float>> CurrentHZB;
#endif
};

ConstantBuffer<BfsDagCullConstants> g_BfsDagCull;
SamplerState g_HZBSampler;

CullCommonContext MakeBfsCullContext()
{
    CullCommonContext ctx;
    ctx.ViewportWidth = g_BfsDagCull.ViewportWidth;
    ctx.ViewportHeight = g_BfsDagCull.ViewportHeight;
    ctx.HZBSourceWidth = g_BfsDagCull.ViewportWidth;
    ctx.HZBSourceHeight = g_BfsDagCull.ViewportHeight;
    ctx.HZBSizeAndInv = g_BfsDagCull.HZBSizeAndInv;
    ctx.HZBUvScaleBias = float4(1.0f, 1.0f, 0.0f, 0.0f);
    return ctx;
}

Texture2D<float> GetBfsPrevHZB()
{
#ifdef NYX_SM62_BINDLESS
    return GetSm62Tex2DFloat(g_BfsDagCull.PreviousHZB.x);
#else
    return g_BfsDagCull.PreviousHZB;
#endif
}

Texture2D<float> GetBfsCurHZB()
{
#ifdef NYX_SM62_BINDLESS
    return GetSm62Tex2DFloat(g_BfsDagCull.CurrentHZB.x);
#else
    return g_BfsDagCull.CurrentHZB;
#endif
}

bool EvaluateBfsBounds(
    float3 bboxMin,
    float3 bboxMax,
    float4x4 worldMatrix,
    float4x4 vpMatrix,
    bool testHzb,
    Texture2D<float> hzbTex,
    CullCommonContext ctx,
    float minPixels)
{
    float4 clipMin;
    float4 clipMax;
    bool clipValid;
    if (!BBoxIntersectFrustum(bboxMin, bboxMax, worldMatrix, vpMatrix, clipMin, clipMax, clipValid))
        return false;
    if (!clipValid)
        return true;
    if (!LargeEnough(clipMin, clipMax, minPixels, ctx))
        return false;
    if (testHzb)
        return HZBVisible(hzbTex, g_HZBSampler, clipMin, clipMax, ctx);
    return true;
}

RWStructuredBuffer<QueueState> g_TaskQueueStateUAV;
RWByteAddressBuffer g_TaskQueueUAV;
RWByteAddressBuffer g_CandidateMeshletUAV;
RWStructuredBuffer<VisibleMeshletPayload> g_VisibleMeshletUAV;

StructuredBuffer<QueueState> g_TaskQueueStateSRV;
RWByteAddressBuffer g_DrawInstancedArgsUAV;
RWByteAddressBuffer g_LevelDispatchArgsUAV;

[shader("compute")]
[numthreads(1, 1, 1)]
void bfsBeginPassMain()
{
    const uint passIdx = min(g_BfsDagCull.PassIndex, 1u);
    const uint writeEnd = min(g_TaskQueueStateUAV[0].PassState[passIdx].NodeWriteOffset, g_BfsDagCull.MaxNodesCapacity);
    g_TaskQueueStateUAV[0].PassState[passIdx].TotalMeshlets = 0u;
    g_TaskQueueStateUAV[0].PassState[passIdx].MeshletBatchReadOffset = writeEnd;
    // InstanceCull increments NodeCount with visible instances; BFS reuses NodeCount for AlphaTest/TwoSided/Mirrored meshlets.
    g_TaskQueueStateUAV[0].PassState[passIdx].NodeCount = 0u;

    const uint levelGroupsX = (writeEnd > 0u) ? min((writeEnd + DAG_CULL_GROUP_SIZE - 1u) / DAG_CULL_GROUP_SIZE, 65535u) : 0u;
    g_LevelDispatchArgsUAV.Store3(0u, uint3(levelGroupsX, 1u, 1u));
    const uint candCount = min(g_TaskQueueStateUAV[0].PassState[passIdx].CandidateMeshletWriteOffset, g_BfsDagCull.MaxCandidateMeshlets);
    const uint meshletThreads = candCount * 32u;
    const uint meshletGroupsX = (meshletThreads > 0u) ? min((meshletThreads + DAG_CULL_GROUP_SIZE - 1u) / DAG_CULL_GROUP_SIZE, 65535u) : 0u;
    g_LevelDispatchArgsUAV.Store3(12u, uint3(meshletGroupsX, 1u, 1u));
}

[shader("compute")]
[numthreads(1, 1, 1)]
void bfsAdvanceLevelMain()
{
    const uint passIdx = min(g_BfsDagCull.PassIndex, 1u);
    const uint prevEnd = g_TaskQueueStateUAV[0].PassState[passIdx].MeshletBatchReadOffset;
    const uint writeEnd = min(g_TaskQueueStateUAV[0].PassState[passIdx].NodeWriteOffset, g_BfsDagCull.MaxNodesCapacity);
    g_TaskQueueStateUAV[0].PassState[passIdx].TotalMeshlets = prevEnd;
    g_TaskQueueStateUAV[0].PassState[passIdx].MeshletBatchReadOffset = writeEnd;

    const uint nextCount = (writeEnd > prevEnd) ? (writeEnd - prevEnd) : 0u;
    const uint levelGroupsX = (nextCount > 0u) ? min((nextCount + DAG_CULL_GROUP_SIZE - 1u) / DAG_CULL_GROUP_SIZE, 65535u) : 0u;
    g_LevelDispatchArgsUAV.Store3(0u, uint3(levelGroupsX, 1u, 1u));

    const uint candCount = min(g_TaskQueueStateUAV[0].PassState[passIdx].CandidateMeshletWriteOffset, g_BfsDagCull.MaxCandidateMeshlets);
    const uint meshletThreads = candCount * 32u;
    const uint meshletGroupsX = (meshletThreads > 0u) ? min((meshletThreads + DAG_CULL_GROUP_SIZE - 1u) / DAG_CULL_GROUP_SIZE, 65535u) : 0u;
    g_LevelDispatchArgsUAV.Store3(12u, uint3(meshletGroupsX, 1u, 1u));
}

[shader("compute")]
[numthreads(DAG_CULL_GROUP_SIZE, 1, 1)]
void bfsExpandNodesMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint passIdx = min(g_BfsDagCull.PassIndex, 1u);
    const bool hasValidHzb = ((g_BfsDagCull.EnableHzbCull & 8u) != 0u) && (g_BfsDagCull.HasHistory != 0u);
    const bool enableNodeHzb = ((g_BfsDagCull.EnableHzbCull & 1u) != 0u) && hasValidHzb;
    if (passIdx == 1u && !hasValidHzb)
        return;

    const uint maxNodes = g_BfsDagCull.MaxNodesCapacity;
    const uint queueBase = passIdx * maxNodes;
    const uint candBase = passIdx * g_BfsDagCull.MaxCandidateMeshlets;
    const uint levelBegin = g_TaskQueueStateUAV[0].PassState[passIdx].TotalMeshlets;
    const uint levelEnd = min(g_TaskQueueStateUAV[0].PassState[passIdx].MeshletBatchReadOffset, maxNodes);
    if (levelBegin >= levelEnd)
        return;

    const CullCommonContext cullCtx = MakeBfsCullContext();
    const bool enableTieredCull = (g_BfsDagCull.EnableHzbCull & 64u) != 0u;
    const float nodeMinExtent = max(g_BfsDagCull.MinNodeExtentPixels, 0.0f);
    const StructuredBuffer<GroupDataLocation> groupDataLocationSRV = GetGroupDataLocationBufferSRV();
    const uint totalThreads = 65535u * DAG_CULL_GROUP_SIZE;
    for (uint nodeSlot = levelBegin + dispatchThreadId.x; nodeSlot < levelEnd; nodeSlot += totalThreads)
    {
        const uint2 packedItem = g_TaskQueueUAV.Load2((queueBase + nodeSlot) * NODE_BYTE_STRIDE);
        if (packedItem.x == INVALID_ID || packedItem.y == INVALID_ID)
            continue;

        const InstanceConstant inst = LoadInstanceConstant(packedItem.x);
        const MeshConstant mesh = LoadMeshConstant(inst.MeshBufferIdx);
        const HierarchyNode node = GetHierarchyNodesBufferSRV()[packedItem.y];
        const float tierLodMult = (!enableTieredCull || inst.StreamTier <= 1u)
            ? 1.0f
            : ((inst.StreamTier == 2u) ? g_BfsDagCull.Tier2LodScale : g_BfsDagCull.Tier3LodScale);
        const float tierMinPx = (!enableTieredCull || inst.StreamTier <= 1u)
            ? nodeMinExtent
            : max(nodeMinExtent, ((inst.StreamTier == 2u) ? g_BfsDagCull.Tier2MinExtentPixels : g_BfsDagCull.Tier3MinExtentPixels) * 0.5f);

        bool nodeVisible = false;
        if (passIdx == 0u)
        {
            if (!EvaluateBfsBounds(
                    node.BBoxMin, node.BBoxMax, mesh.WorldMatrix,
                    g_BfsDagCull.ViewProjMatrix, false, GetBfsPrevHZB(), cullCtx, tierMinPx))
                continue;

            if (enableNodeHzb)
            {
                const bool prevVis = EvaluateBfsBounds(
                    node.BBoxMin, node.BBoxMax, mesh.WorldMatrix,
                    g_BfsDagCull.PrevViewProjMatrix, true, GetBfsPrevHZB(), cullCtx, tierMinPx);
                if (!prevVis)
                {
                    const uint wCnt = WaveActiveCountBits(true);
                    uint wBase = 0u;
                    uint wValid = 0u;
                    if (WaveIsFirstLane())
                    {
                        InterlockedAdd(g_TaskQueueStateUAV[0].PassState[1].NodeWriteOffset, wCnt, wBase);
                        wValid = (wBase < maxNodes) ? min(wCnt, maxNodes - wBase) : 0u;
                        if (wCnt > wValid)
                            InterlockedAdd(g_TaskQueueStateUAV[0].OverflowCounts[3], wCnt - wValid);
                    }
                    wBase = WaveReadLaneFirst(wBase);
                    wValid = WaveReadLaneFirst(wValid);
                    const uint laneOff = WavePrefixCountBits(true);
                    if (laneOff < wValid)
                        g_TaskQueueUAV.Store2((maxNodes + wBase + laneOff) * NODE_BYTE_STRIDE, packedItem);
                    continue;
                }
            }
            nodeVisible = true;
        }
        else
        {
            nodeVisible = EvaluateBfsBounds(
                node.BBoxMin, node.BBoxMax, mesh.WorldMatrix,
                g_BfsDagCull.ViewProjMatrix, enableNodeHzb, GetBfsCurHZB(), cullCtx, tierMinPx);
        }
        if (!nodeVisible)
            continue;

        if (TestForLodDual(
                mesh.WorldMatrix,
                g_BfsDagCull.ViewerPos,
                node.MaxParrentError,
                node.BoundSphere,
                g_BfsDagCull.LodScale,
                g_BfsDagCull.LodErrorNear * tierLodMult,
                g_BfsDagCull.LodErrorFar * tierLodMult,
                g_BfsDagCull.LodDistNear,
                g_BfsDagCull.LodDistFar,
                true))
        {
            continue;
        }

        if (node.IsGroup())
        {
            const uint groupIndex = node.GetGroupIndex();
            RequestGeometryGroup(groupIndex, GEOMETRY_REQUEST_MAIN);

            const GroupDataLocation loc = groupDataLocationSRV[groupIndex];
            if (loc.ChunkIndex != INVALID_CHUNK_INDEX)
            {
                const uint wCnt = WaveActiveCountBits(true);
                uint wBase = 0u;
                uint wValid = 0u;
                if (WaveIsFirstLane())
                {
                    InterlockedAdd(g_TaskQueueStateUAV[0].PassState[passIdx].CandidateMeshletWriteOffset, wCnt, wBase);
                    wValid = (wBase < g_BfsDagCull.MaxCandidateMeshlets) ? min(wCnt, g_BfsDagCull.MaxCandidateMeshlets - wBase) : 0u;
                    if (wCnt > wValid)
                        InterlockedAdd(g_TaskQueueStateUAV[0].OverflowCounts[2], wCnt - wValid);
                }
                wBase = WaveReadLaneFirst(wBase);
                wValid = WaveReadLaneFirst(wValid);
                const uint laneOff = WavePrefixCountBits(true);
                if (laneOff < wValid)
                {
                    const uint dstSlot = wBase + laneOff;
                    g_CandidateMeshletUAV.Store2((candBase + dstSlot) * MESHLET_BYTE_STRIDE, uint2(packedItem.x, groupIndex));
                    if (passIdx == 1u)
                    {
                        const uint maskRegionByteBase = (2u * g_BfsDagCull.MaxCandidateMeshlets) * MESHLET_BYTE_STRIDE;
                        g_CandidateMeshletUAV.Store4(maskRegionByteBase + dstSlot * 16u, uint4(0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu));
                    }
                }
            }
            continue;
        }

        const uint numChildren = node.GetChildNodeCount();
        const uint firstChild = node.GetChildNodeStartIndex();
        const uint wChildTotal = WaveActiveSum(numChildren);
        uint wChildBase = 0u;
        if (WaveIsFirstLane() && wChildTotal > 0u)
            InterlockedAdd(g_TaskQueueStateUAV[0].PassState[passIdx].NodeWriteOffset, wChildTotal, wChildBase);
        wChildBase = WaveReadLaneFirst(wChildBase);
        const uint childBase = wChildBase + WavePrefixSum(numChildren);
        uint ovf = 0u;
        for (uint i = 0u; i < numChildren; ++i)
        {
            const uint dstNodeSlot = childBase + i;
            if (dstNodeSlot < maxNodes)
                g_TaskQueueUAV.Store2((queueBase + dstNodeSlot) * NODE_BYTE_STRIDE, uint2(packedItem.x, firstChild + i));
            else
                ++ovf;
        }
        const uint wOvf = WaveActiveSum(ovf);
        if (wOvf > 0u && WaveIsFirstLane())
            InterlockedAdd(g_TaskQueueStateUAV[0].OverflowCounts[3], wOvf);
    }
}

groupshared uint s_SubGroupOccMask[2][4];

[shader("compute")]
[numthreads(DAG_CULL_GROUP_SIZE, 1, 1)]
void bfsCullMeshletsMain(uint3 dispatchThreadId : SV_DispatchThreadID, uint3 groupThreadId : SV_GroupThreadID)
{
    const uint passIdx = min(g_BfsDagCull.PassIndex, 1u);
    const bool hasValidHzb = ((g_BfsDagCull.EnableHzbCull & 8u) != 0u) && (g_BfsDagCull.HasHistory != 0u);
    const bool enableNodeHzb = ((g_BfsDagCull.EnableHzbCull & 1u) != 0u) && hasValidHzb;
    const bool enableMeshletHzb = ((g_BfsDagCull.EnableHzbCull & 2u) != 0u) && hasValidHzb;
    const bool enableDebugStats = (g_BfsDagCull.EnableHzbCull & 4u) != 0u;
    const bool usePass1Mask = (g_BfsDagCull.EnableHzbCull & 16u) != 0u;
    const bool lodBeforeHzb = (g_BfsDagCull.EnableHzbCull & 32u) != 0u;
    const bool enableTieredCull = (g_BfsDagCull.EnableHzbCull & 64u) != 0u;
    if (passIdx == 1u && !hasValidHzb)
        return;

    const uint candidateCount = min(
        g_TaskQueueStateUAV[0].PassState[passIdx].CandidateMeshletWriteOffset,
        g_BfsDagCull.MaxCandidateMeshlets);
    const uint candBase = passIdx * g_BfsDagCull.MaxCandidateMeshlets;
    const uint maskRegionByteBase = (2u * g_BfsDagCull.MaxCandidateMeshlets) * MESHLET_BYTE_STRIDE;
    const uint passBucketBase = passIdx * VIS_TOTAL_BUCKETS;
    RWByteAddressBuffer metaBuf = GetVisibleMeshletRasterMetaBufferUAV();
    const CullCommonContext cullCtx = MakeBfsCullContext();
    const float minExtent = max(g_BfsDagCull.MinScreenExtentPixels, 0.25f);
    const StructuredBuffer<GroupDataLocation> groupDataLocationSRV = GetGroupDataLocationBufferSRV();
    const uint lane = groupThreadId.x & 31u;
    const uint subGrp = groupThreadId.x >> 5u;
    const uint startCandidate = dispatchThreadId.x >> 5u;
    const uint candidateStride = (65535u * DAG_CULL_GROUP_SIZE) >> 5u;
    const uint numIters = (candidateCount > startCandidate)
        ? (((candidateCount - startCandidate) + candidateStride - 1u) / candidateStride)
        : 0u;
    // Uniform iteration bound across all 64 threads for GroupMemoryBarrierWithGroupSync().
    const uint maxGroupStart = (dispatchThreadId.x >> 6u) * 2u;
    const uint maxGroupIters = (candidateCount > maxGroupStart)
        ? (((candidateCount - maxGroupStart) + candidateStride - 1u) / candidateStride)
        : 0u;

    // 32 threads collaborate on each candidate group (1 thread per meshlet for typical <=32 meshlet groups).
    for (uint iter = 0u; iter < maxGroupIters; ++iter)
    {
        if (passIdx == 0u && enableMeshletHzb)
        {
            if (lane < 4u)
                s_SubGroupOccMask[subGrp][lane] = 0u;
            GroupMemoryBarrierWithGroupSync();
        }

        const uint candidateIdx = startCandidate + iter * candidateStride;
        bool validCandidate = (iter < numIters) && (candidateIdx < candidateCount);
        uint2 item = uint2(INVALID_ID, INVALID_ID);
        uint groupIndex = INVALID_ID;
        uint localOccWords = 0u;

        if (validCandidate)
        {
            item = g_CandidateMeshletUAV.Load2((candBase + candidateIdx) * MESHLET_BYTE_STRIDE);
            if (item.x == INVALID_ID || item.y == INVALID_ID)
                validCandidate = false;
        }
        if (validCandidate)
        {
            groupIndex = item.y;
            const GroupDataLocation loc = groupDataLocationSRV[groupIndex];
            if (loc.ChunkIndex == INVALID_CHUNK_INDEX)
                validCandidate = false;
            else
            {
                const InstanceConstant inst = LoadInstanceConstant(item.x);
                const MeshConstant mesh = LoadMeshConstant(inst.MeshBufferIdx);
                const bool isWorldFlipped = determinant((float3x3)mesh.WorldMatrix) < 0.0f;
                const float tierLodMult = (!enableTieredCull || inst.StreamTier <= 1u)
                    ? 1.0f
                    : ((inst.StreamTier == 2u) ? g_BfsDagCull.Tier2LodScale : g_BfsDagCull.Tier3LodScale);
                const float tierMinExtent = (!enableTieredCull || inst.StreamTier <= 1u)
                    ? minExtent
                    : max(minExtent, (inst.StreamTier == 2u) ? g_BfsDagCull.Tier2MinExtentPixels : g_BfsDagCull.Tier3MinExtentPixels);

                ByteAddressBuffer chunkBuf = GetGeometryChunksBufferSRV(loc.ChunkIndex);
                const GroupHeader groupHdr = chunkBuf.Load<GroupHeader>(loc.ByteOffset);
                const uint meshletCount = min(groupHdr.MeshletCount, 128u);
                const uint4 occMask = (passIdx == 1u && usePass1Mask)
                    ? g_CandidateMeshletUAV.Load4(maskRegionByteBase + candidateIdx * 16u)
                    : uint4(0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu);

                for (uint m = lane; m < meshletCount; m += 32u)
                {
                    if (passIdx == 1u && usePass1Mask)
                    {
                        const uint wordIdx = m >> 5u;
                        const uint maskWord = (wordIdx == 0u) ? occMask.x : ((wordIdx == 1u) ? occMask.y : ((wordIdx == 2u) ? occMask.z : occMask.w));
                        if ((maskWord & (1u << lane)) == 0u)
                            continue;
                    }

                    const MeshletHeader meshletHeader = chunkBuf.Load<MeshletHeader>(
                        loc.ByteOffset + sizeof(GroupHeader) + m * sizeof(MeshletHeader));
                    const uint psoFlags = meshletHeader.GetPSOFlags();
                    if ((psoFlags & PSO_ALPHA_BLEND) != 0u)
                        continue;

                    bool lodEvaluated = false;
                    if (passIdx == 0u)
                    {
                        if (!EvaluateBfsBounds(
                                meshletHeader.BBoxMin, meshletHeader.BBoxMax, mesh.WorldMatrix,
                                g_BfsDagCull.ViewProjMatrix, false, GetBfsPrevHZB(), cullCtx, tierMinExtent))
                            continue;

                        if (lodBeforeHzb)
                        {
                            lodEvaluated = true;
                            if (meshletHeader.RefineGroupIndex != INVALID_ID)
                            {
                                const GroupDataLocation refineLoc = groupDataLocationSRV[meshletHeader.RefineGroupIndex];
                                if (refineLoc.ChunkIndex != INVALID_CHUNK_INDEX)
                                {
                                    ByteAddressBuffer refineBuf = GetGeometryChunksBufferSRV(refineLoc.ChunkIndex);
                                    const GroupHeader refineHdr = refineBuf.Load<GroupHeader>(refineLoc.ByteOffset);
                                    if (!TestForLodDual(
                                            mesh.WorldMatrix,
                                            g_BfsDagCull.ViewerPos,
                                            refineHdr.ParrentError,
                                            refineHdr.BoundSphere,
                                            g_BfsDagCull.LodScale,
                                            g_BfsDagCull.LodErrorNear * tierLodMult,
                                            g_BfsDagCull.LodErrorFar * tierLodMult,
                                            g_BfsDagCull.LodDistNear,
                                            g_BfsDagCull.LodDistFar,
                                            true))
                                        continue;
                                }
                            }
                        }

                        if (enableMeshletHzb)
                        {
                            const bool prevVis = EvaluateBfsBounds(
                                meshletHeader.BBoxMin, meshletHeader.BBoxMax, mesh.WorldMatrix,
                                g_BfsDagCull.PrevViewProjMatrix, true, GetBfsPrevHZB(), cullCtx, tierMinExtent);
                            if (!prevVis)
                            {
                                localOccWords |= (1u << (m >> 5u));
                                continue;
                            }
                        }
                    }
                    else
                    {
                        if (enableMeshletHzb)
                        {
                            if (!usePass1Mask)
                            {
                                const bool prevVis = EvaluateBfsBounds(
                                    meshletHeader.BBoxMin, meshletHeader.BBoxMax, mesh.WorldMatrix,
                                    g_BfsDagCull.PrevViewProjMatrix, true, GetBfsPrevHZB(), cullCtx, tierMinExtent);
                                if (prevVis)
                                    continue;
                            }
                            if (!EvaluateBfsBounds(
                                    meshletHeader.BBoxMin, meshletHeader.BBoxMax, mesh.WorldMatrix,
                                    g_BfsDagCull.ViewProjMatrix, true, GetBfsCurHZB(), cullCtx, tierMinExtent))
                                continue;
                        }
                        else
                        {
                            if (!EvaluateBfsBounds(
                                    meshletHeader.BBoxMin, meshletHeader.BBoxMax, mesh.WorldMatrix,
                                    g_BfsDagCull.ViewProjMatrix, enableNodeHzb, GetBfsCurHZB(), cullCtx, tierMinExtent))
                                continue;
                        }
                    }

                    if (!lodEvaluated)
                    {
                        bool bMeshletVisible = true;
                        if (meshletHeader.RefineGroupIndex != INVALID_ID)
                        {
                            const GroupDataLocation refineLoc = groupDataLocationSRV[meshletHeader.RefineGroupIndex];
                            if (refineLoc.ChunkIndex != INVALID_CHUNK_INDEX)
                            {
                                ByteAddressBuffer refineBuf = GetGeometryChunksBufferSRV(refineLoc.ChunkIndex);
                                const GroupHeader refineHdr = refineBuf.Load<GroupHeader>(refineLoc.ByteOffset);
                                bMeshletVisible = TestForLodDual(
                                    mesh.WorldMatrix,
                                    g_BfsDagCull.ViewerPos,
                                    refineHdr.ParrentError,
                                    refineHdr.BoundSphere,
                                    g_BfsDagCull.LodScale,
                                    g_BfsDagCull.LodErrorNear * tierLodMult,
                                    g_BfsDagCull.LodErrorFar * tierLodMult,
                                    g_BfsDagCull.LodDistNear,
                                    g_BfsDagCull.LodDistFar,
                                    true);
                            }
                        }
                        if (!bMeshletVisible)
                            continue;
                    }

                    const uint triCount = meshletHeader.GetTriangleCount();
                    if (enableDebugStats)
                    {
                        // P2 mutually-exclusive 4-way category counters:
                        // 0=OpaqueSingleSided, 1=AlphaTest, 2=OpaqueTwoSided, 3=Mirrored
                        const bool isAlphaTest = (psoFlags & PSO_ALPHA_TEST) != 0u;
                        const bool isTwoSidedOnly = !isAlphaTest && ((psoFlags & PSO_TWO_SIDED) != 0u);
                        const bool isMirroredOnly = !isAlphaTest && !isTwoSidedOnly && isWorldFlipped;
                        const bool isOpqSingle = !isAlphaTest && !isTwoSidedOnly && !isMirroredOnly;
                        const uint cOpq = WaveActiveCountBits(isOpqSingle);
                        const uint cAlp = WaveActiveCountBits(isAlphaTest);
                        const uint c2S = WaveActiveCountBits(isTwoSidedOnly);
                        const uint cMir = WaveActiveCountBits(isMirroredOnly);

                        const uint h0 = WaveActiveCountBits(triCount <= 16u);
                        const uint h1 = WaveActiveCountBits(triCount > 16u && triCount <= 32u);
                        const uint h2 = WaveActiveCountBits(triCount > 32u && triCount <= 64u);
                        const uint h3 = WaveActiveCountBits(triCount > 64u);
                        if (WaveIsFirstLane())
                        {
                            if (cOpq > 0u) InterlockedAdd(g_TaskQueueStateUAV[0].DebugCategoryCounts[0], cOpq);
                            if (cAlp > 0u) InterlockedAdd(g_TaskQueueStateUAV[0].DebugCategoryCounts[1], cAlp);
                            if (c2S  > 0u) InterlockedAdd(g_TaskQueueStateUAV[0].DebugCategoryCounts[2], c2S);
                            if (cMir > 0u) InterlockedAdd(g_TaskQueueStateUAV[0].DebugCategoryCounts[3], cMir);
                            if (h0 > 0u) InterlockedAdd(g_TaskQueueStateUAV[0].DebugTriHistogram[0], h0);
                            if (h1 > 0u) InterlockedAdd(g_TaskQueueStateUAV[0].DebugTriHistogram[1], h1);
                            if (h2 > 0u) InterlockedAdd(g_TaskQueueStateUAV[0].DebugTriHistogram[2], h2);
                            if (h3 > 0u) InterlockedAdd(g_TaskQueueStateUAV[0].DebugTriHistogram[3], h3);
                        }
                    }

                    const bool isSpecial = ((psoFlags & (PSO_ALPHA_TEST | PSO_TWO_SIDED)) != 0u) || isWorldFlipped;
                    const uint triBin = (triCount <= 32u) ? 0u : ((triCount <= 64u) ? 1u : 2u);
                    const uint bucket = (isSpecial ? 3u : 0u) + triBin;

                    uint dstVis = INVALID_ID;
                    [unroll]
                    for (uint b = 0u; b < VIS_TOTAL_BUCKETS; ++b)
                    {
                        const bool inBucket = (bucket == b);
                        const uint wCnt = WaveActiveCountBits(inBucket);
                        if (wCnt == 0u)
                            continue;
                        uint wBase = 0u;
                        uint wValid = 0u;
                        const uint bCap = GetVisBucketCap(b, g_BfsDagCull.MaxVisibleMeshlets);
                        const uint bPassOff = (passIdx == 1u) ? min(g_TaskQueueStateUAV[0].BucketCounts[b], bCap) : 0u;
                        if (WaveIsFirstLane())
                        {
                            InterlockedAdd(g_TaskQueueStateUAV[0].BucketCounts[passBucketBase + b], wCnt, wBase);
                            const uint capRem = bCap - bPassOff;
                            const uint remSlots = (wBase < capRem) ? (capRem - wBase) : 0u;
                            wValid = min(wCnt, remSlots);
                            if (wCnt > wValid)
                                InterlockedAdd(g_TaskQueueStateUAV[0].OverflowCounts[b < 3u ? 0u : 1u], wCnt - wValid);
                        }
                        wBase = WaveReadLaneFirst(wBase);
                        wValid = WaveReadLaneFirst(wValid);
                        const uint laneOff = WavePrefixCountBits(inBucket);
                        if (inBucket && laneOff < wValid)
                            dstVis = GetVisBucketOffset(b, g_BfsDagCull.MaxVisibleMeshlets) + bPassOff + wBase + laneOff;
                    }

                    if (dstVis != INVALID_ID)
                    {
                        VisibleMeshletPayload payload;
                        payload.InstanceIndex = item.x;
                        payload.PackedData = payload.PackData(groupIndex, m);
                        g_VisibleMeshletUAV[dstVis] = payload;

                        const uint posByteOffset = loc.ByteOffset + meshletHeader.PositionOffset;
                        const uint triByteOffset = loc.ByteOffset + meshletHeader.TriangleOffset;
                        const uint3 posHdrWords = chunkBuf.Load3(posByteOffset);
                        const uint4 meta0 = uint4(
                            (inst.MeshBufferIdx & 0x00FFFFFFu) | ((triCount & 0xFFu) << 24u),
                            (loc.ChunkIndex & 0xFFFFu) | ((psoFlags & 0xFFFFu) << 16u),
                            posByteOffset,
                            triByteOffset);
                        const uint4 meta1 = uint4(
                            posHdrWords.x,
                            posHdrWords.y,
                            posHdrWords.z,
                            (meshletHeader.GetMaterialBufferIndex() & 0xFFFFu) |
                                ((meshletHeader.GetVertexCount() & 0xFFu) << 16u) |
                                (isWorldFlipped ? (1u << 24u) : 0u));
                        metaBuf.Store4(dstVis * 32u, meta0);
                        metaBuf.Store4(dstVis * 32u + 16u, meta1);
                    }
                }
            }
        }

        if (passIdx == 0u && enableMeshletHzb)
        {
            if (validCandidate && localOccWords != 0u)
            {
                const uint laneBit = 1u << lane;
                if ((localOccWords & 1u) != 0u) InterlockedOr(s_SubGroupOccMask[subGrp][0], laneBit);
                if ((localOccWords & 2u) != 0u) InterlockedOr(s_SubGroupOccMask[subGrp][1], laneBit);
                if ((localOccWords & 4u) != 0u) InterlockedOr(s_SubGroupOccMask[subGrp][2], laneBit);
                if ((localOccWords & 8u) != 0u) InterlockedOr(s_SubGroupOccMask[subGrp][3], laneBit);
            }
            GroupMemoryBarrierWithGroupSync();

            uint4 occMaskOut = uint4(0u, 0u, 0u, 0u);
            if (validCandidate && lane == 0u)
            {
                occMaskOut = uint4(
                    s_SubGroupOccMask[subGrp][0],
                    s_SubGroupOccMask[subGrp][1],
                    s_SubGroupOccMask[subGrp][2],
                    s_SubGroupOccMask[subGrp][3]);
            }
            const bool pushRejGrp = validCandidate && (lane == 0u) && ((occMaskOut.x | occMaskOut.y | occMaskOut.z | occMaskOut.w) != 0u);
            const uint wRejGrp = WaveActiveCountBits(pushRejGrp);
            uint wRejBase = 0u;
            uint wRejValid = 0u;
            if (WaveIsFirstLane() && wRejGrp > 0u)
            {
                InterlockedAdd(g_TaskQueueStateUAV[0].PassState[1].CandidateMeshletWriteOffset, wRejGrp, wRejBase);
                wRejValid = (wRejBase < g_BfsDagCull.MaxCandidateMeshlets) ? min(wRejGrp, g_BfsDagCull.MaxCandidateMeshlets - wRejBase) : 0u;
                if (wRejGrp > wRejValid)
                    InterlockedAdd(g_TaskQueueStateUAV[0].OverflowCounts[2], wRejGrp - wRejValid);
            }
            wRejBase = WaveReadLaneFirst(wRejBase);
            wRejValid = WaveReadLaneFirst(wRejValid);
            const uint rejOff = WavePrefixCountBits(pushRejGrp);
            if (pushRejGrp && rejOff < wRejValid)
            {
                const uint dstSlot = wRejBase + rejOff;
                g_CandidateMeshletUAV.Store2((g_BfsDagCull.MaxCandidateMeshlets + dstSlot) * MESHLET_BYTE_STRIDE, uint2(item.x, groupIndex));
                g_CandidateMeshletUAV.Store4(maskRegionByteBase + dstSlot * 16u, occMaskOut);
            }
        }
    }
}

[shader("compute")]
[numthreads(1, 1, 1)]
void buildDrawInstancedArgsMain()
{
    [unroll]
    for (uint b = 0u; b < VIS_TOTAL_BUCKETS; ++b)
    {
        const uint bCap = GetVisBucketCap(b, g_BfsDagCull.MaxVisibleMeshlets);
        const uint cnt0 = g_TaskQueueStateSRV[0].BucketCounts[b];
        const uint cnt1 = g_TaskQueueStateSRV[0].BucketCounts[VIS_TOTAL_BUCKETS + b];
        uint req = 0u;
        uint baseOff = 0u;
        if (g_BfsDagCull.PassIndex == 0u)
        {
            req = cnt0;
        }
        else if (g_BfsDagCull.PassIndex == 1u)
        {
            req = cnt1;
            baseOff = min(cnt0, bCap);
        }
        else
        {
            req = cnt0 + cnt1;
        }
        const uint rem = (bCap > baseOff) ? (bCap - baseOff) : 0u;
        const uint drawCount = min(req, rem);
        g_DrawInstancedArgsUAV.Store4(b * 16u, uint4(GetVisBucketMaxVerts(b), drawCount, 0u, 0u));
    }
}
