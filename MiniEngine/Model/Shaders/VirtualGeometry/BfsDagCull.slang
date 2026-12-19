#include "../Common/CommonResources.slang"
#include "../Common/CullCommon.slang"

struct BfsDagCullConstants
{
    float4x4 ViewProjMatrix;
    float3 ViewerPos;
    float LodScale;
    float PixelErrorThreshold;
    uint ViewportWidth;
    uint ViewportHeight;
    uint PassIndex;
    uint BvhLevel;
    uint MaxNodesCapacity;
    uint MaxCandidateMeshlets;
    uint MaxVisibleMeshlets;
};

ConstantBuffer<BfsDagCullConstants> g_BfsDagCull;

RWStructuredBuffer<QueueState> g_TaskQueueStateUAV;
RWByteAddressBuffer g_TaskQueueUAV;
RWByteAddressBuffer g_CandidateMeshletUAV;
RWStructuredBuffer<VisibleMeshletPayload> g_VisibleMeshletUAV;

StructuredBuffer<QueueState> g_TaskQueueStateSRV;
RWByteAddressBuffer g_DrawInstancedArgsUAV;
RWStructuredBuffer<uint> g_OpaqueCmdIndicesUAV;
RWStructuredBuffer<uint> g_AlphaCmdIndicesUAV;
RWByteAddressBuffer g_SplitDrawArgsUAV;

[shader("compute")]
[numthreads(1, 1, 1)]
void bfsBeginPassMain()
{
    const uint passIdx = min(g_BfsDagCull.PassIndex, 1u);
    const uint writeEnd = min(g_TaskQueueStateUAV[0].PassState[passIdx].NodeWriteOffset, g_BfsDagCull.MaxNodesCapacity);
    g_TaskQueueStateUAV[0].PassState[passIdx].TotalMeshlets = 0u;
    g_TaskQueueStateUAV[0].PassState[passIdx].MeshletBatchReadOffset = writeEnd;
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
}

[shader("compute")]
[numthreads(DAG_CULL_GROUP_SIZE, 1, 1)]
void bfsExpandNodesMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint passIdx = min(g_BfsDagCull.PassIndex, 1u);
    const uint maxNodes = g_BfsDagCull.MaxNodesCapacity;
    const uint levelBegin = g_TaskQueueStateUAV[0].PassState[passIdx].TotalMeshlets;
    const uint levelEnd = min(g_TaskQueueStateUAV[0].PassState[passIdx].MeshletBatchReadOffset, maxNodes);
    if (levelBegin >= levelEnd)
        return;

    const StructuredBuffer<GroupDataLocation> groupDataLocationSRV = GetGroupDataLocationBufferSRV();
    const uint totalThreads = 64u * DAG_CULL_GROUP_SIZE;
    for (uint nodeSlot = levelBegin + dispatchThreadId.x; nodeSlot < levelEnd; nodeSlot += totalThreads)
    {
        const uint2 packedItem = g_TaskQueueUAV.Load2(nodeSlot * NODE_BYTE_STRIDE);
        if (packedItem.x == INVALID_ID || packedItem.y == INVALID_ID)
            continue;

        const InstanceConstant inst = LoadInstanceConstant(packedItem.x);
        const MeshConstant mesh = LoadMeshConstant(inst.MeshBufferIdx);
        const HierarchyNode node = GetHierarchyNodesBufferSRV()[packedItem.y];

        float4 clipMin;
        float4 clipMax;
        bool clipValid;
        if (!BBoxIntersectFrustum(
                node.BBoxMin,
                node.BBoxMax,
                mesh.WorldMatrix,
                g_BfsDagCull.ViewProjMatrix,
                clipMin,
                clipMax,
                clipValid))
        {
            continue;
        }

        if (TestForLod(
                mesh.WorldMatrix,
                g_BfsDagCull.ViewerPos,
                node.MaxParrentError,
                node.BoundSphere,
                g_BfsDagCull.LodScale,
                g_BfsDagCull.PixelErrorThreshold,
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
                uint dstIdx = 0u;
                InterlockedAdd(g_TaskQueueStateUAV[0].PassState[passIdx].CandidateMeshletWriteOffset, 1u, dstIdx);
                if (dstIdx < g_BfsDagCull.MaxCandidateMeshlets)
                    g_CandidateMeshletUAV.Store2(dstIdx * MESHLET_BYTE_STRIDE, uint2(packedItem.x, groupIndex));
            }
            continue;
        }

        const uint numChildren = node.GetChildNodeCount();
        const uint firstChild = node.GetChildNodeStartIndex();
        uint childBase = 0u;
        InterlockedAdd(g_TaskQueueStateUAV[0].PassState[passIdx].NodeWriteOffset, numChildren, childBase);
        for (uint i = 0u; i < numChildren; ++i)
        {
            const uint dstNodeSlot = childBase + i;
            if (dstNodeSlot < maxNodes)
                g_TaskQueueUAV.Store2(dstNodeSlot * NODE_BYTE_STRIDE, uint2(packedItem.x, firstChild + i));
        }
    }
}

[shader("compute")]
[numthreads(DAG_CULL_GROUP_SIZE, 1, 1)]
void bfsCullMeshletsMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint passIdx = min(g_BfsDagCull.PassIndex, 1u);
    const uint candidateCount = min(
        g_TaskQueueStateUAV[0].PassState[passIdx].CandidateMeshletWriteOffset,
        g_BfsDagCull.MaxCandidateMeshlets);
    const uint passVisibleBase = (passIdx == 1u)
        ? g_TaskQueueStateUAV[0].PassState[0].VisibleMeshletCount
        : 0u;
    const StructuredBuffer<GroupDataLocation> groupDataLocationSRV = GetGroupDataLocationBufferSRV();
    const uint totalThreads = 64u * DAG_CULL_GROUP_SIZE;

    for (uint candidateIdx = dispatchThreadId.x; candidateIdx < candidateCount; candidateIdx += totalThreads)
    {
        const uint2 item = g_CandidateMeshletUAV.Load2(candidateIdx * MESHLET_BYTE_STRIDE);
        if (item.x == INVALID_ID || item.y == INVALID_ID)
            continue;

        const uint groupIndex = item.y;
        const GroupDataLocation loc = groupDataLocationSRV[groupIndex];
        if (loc.ChunkIndex == INVALID_CHUNK_INDEX)
            continue;

        const InstanceConstant inst = LoadInstanceConstant(item.x);
        const MeshConstant mesh = LoadMeshConstant(inst.MeshBufferIdx);

        ByteAddressBuffer chunkBuf = GetGeometryChunksBufferSRV(loc.ChunkIndex);
        const GroupHeader groupHdr = chunkBuf.Load<GroupHeader>(loc.ByteOffset);
        const uint meshletCount = min(groupHdr.MeshletCount, 256u);

        for (uint m = 0u; m < meshletCount; ++m)
        {
            const MeshletHeader meshletHeader = chunkBuf.Load<MeshletHeader>(
                loc.ByteOffset + sizeof(GroupHeader) + m * sizeof(MeshletHeader));
            if ((meshletHeader.GetPSOFlags() & PSO_ALPHA_BLEND) != 0u)
                continue;

            float4 clipMin;
            float4 clipMax;
            bool clipValid;
            if (!BBoxIntersectFrustum(
                    meshletHeader.BBoxMin,
                    meshletHeader.BBoxMax,
                    mesh.WorldMatrix,
                    g_BfsDagCull.ViewProjMatrix,
                    clipMin,
                    clipMax,
                    clipValid))
            {
                continue;
            }

            bool bMeshletVisible = true;
            if (meshletHeader.RefineGroupIndex != INVALID_ID)
            {
                const GroupDataLocation refineLoc = groupDataLocationSRV[meshletHeader.RefineGroupIndex];
                if (refineLoc.ChunkIndex != INVALID_CHUNK_INDEX)
                {
                    ByteAddressBuffer refineBuf = GetGeometryChunksBufferSRV(refineLoc.ChunkIndex);
                    const GroupHeader refineHdr = refineBuf.Load<GroupHeader>(refineLoc.ByteOffset);
                    bMeshletVisible = TestForLod(
                        mesh.WorldMatrix,
                        g_BfsDagCull.ViewerPos,
                        refineHdr.ParrentError,
                        refineHdr.BoundSphere,
                        g_BfsDagCull.LodScale,
                        g_BfsDagCull.PixelErrorThreshold,
                        true);
                }
            }
            if (!bMeshletVisible)
                continue;

            uint visIdx = 0u;
            InterlockedAdd(g_TaskQueueStateUAV[0].PassState[passIdx].VisibleMeshletCount, 1u, visIdx);
            const uint dstVis = passVisibleBase + visIdx;
            if (dstVis < g_BfsDagCull.MaxVisibleMeshlets)
            {
                VisibleMeshletPayload payload;
                payload.InstanceIndex = item.x;
                payload.PackedData = payload.PackData(groupIndex, m);
                g_VisibleMeshletUAV[dstVis] = payload;
            }
        }
    }
}

[shader("compute")]
[numthreads(1, 1, 1)]
void buildDrawInstancedArgsMain()
{
    uint requestedCount = 0u;
    if (g_BfsDagCull.PassIndex == 0u)
    {
        requestedCount = g_TaskQueueStateSRV[0].PassState[0].VisibleMeshletCount;
    }
    else if (g_BfsDagCull.PassIndex == 1u)
    {
        requestedCount = g_TaskQueueStateSRV[0].PassState[1].VisibleMeshletCount;
    }
    else
    {
        requestedCount = g_TaskQueueStateSRV[0].PassState[0].VisibleMeshletCount +
                         g_TaskQueueStateSRV[0].PassState[1].VisibleMeshletCount;
    }

    const uint pass0Count = (g_BfsDagCull.PassIndex == 1u)
        ? g_TaskQueueStateSRV[0].PassState[0].VisibleMeshletCount
        : 0u;
    const uint remainingCap = (g_BfsDagCull.MaxVisibleMeshlets > pass0Count)
        ? (g_BfsDagCull.MaxVisibleMeshlets - pass0Count)
        : 0u;
    const uint visibleCount = min(requestedCount, remainingCap);

    // DrawInstanced args: VertexCountPerInstance (128 * 3 verts/meshlet), InstanceCount (visible meshlets), StartVertex, StartInstance
    g_DrawInstancedArgsUAV.Store4(0u, uint4(MESHLET_MAX_TRIANGLES * 3u, visibleCount, 0u, 0u));
}

[shader("compute")]
[numthreads(DAG_CULL_GROUP_SIZE, 1, 1)]
void splitVisibleQueueMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint passIdx = min(g_BfsDagCull.PassIndex, 1u);
    const uint maxVis = g_BfsDagCull.MaxVisibleMeshlets;
    const uint pass0Count = g_TaskQueueStateSRV[0].PassState[0].VisibleMeshletCount;
    const uint passBase = (passIdx == 1u) ? pass0Count : 0u;
    const uint remainingCap = (maxVis > passBase) ? (maxVis - passBase) : 0u;
    const uint passCount = min(g_TaskQueueStateSRV[0].PassState[passIdx].VisibleMeshletCount, remainingCap);

    if (dispatchThreadId.x == 0u)
    {
        const uint vertsPerInst = MESHLET_MAX_TRIANGLES * 3u;
        g_SplitDrawArgsUAV.Store(0u, vertsPerInst);
        g_SplitDrawArgsUAV.Store(16u, vertsPerInst);
    }

    if (passCount == 0u)
        return;

    const StructuredBuffer<GroupDataLocation> groupDataLocationSRV = GetGroupDataLocationBufferSRV();
    const uint totalThreads = 64u * DAG_CULL_GROUP_SIZE;
    for (uint i = dispatchThreadId.x; i < passCount; i += totalThreads)
    {
        const uint cmdIdx = passBase + i;
        const VisibleMeshletPayload payload = GetVisibleMeshletPayload(cmdIdx);
        const GroupDataLocation loc = groupDataLocationSRV[payload.GetGroupIndex()];
        if (loc.ChunkIndex == INVALID_CHUNK_INDEX)
            continue;

        const InstanceConstant inst = LoadInstanceConstant(payload.InstanceIndex);
        const MeshConstant mesh = LoadMeshConstant(inst.MeshBufferIdx);
        ByteAddressBuffer chunkBuf = GetGeometryChunksBufferSRV(loc.ChunkIndex);
        const MeshletHeader meshletHeader = chunkBuf.Load<MeshletHeader>(
            loc.ByteOffset + sizeof(GroupHeader) + payload.GetMeshletIndex() * sizeof(MeshletHeader));

        const uint psoFlags = meshletHeader.GetPSOFlags();
        const bool isSpecial =
            ((psoFlags & (PSO_ALPHA_TEST | PSO_TWO_SIDED)) != 0u) ||
            (determinant((float3x3)mesh.WorldMatrix) < 0.0f);

        uint dst = 0u;
        if (!isSpecial)
        {
            g_SplitDrawArgsUAV.InterlockedAdd(4u, 1u, dst);
            if (dst < maxVis)
                g_OpaqueCmdIndicesUAV[dst] = cmdIdx;
        }
        else
        {
            g_SplitDrawArgsUAV.InterlockedAdd(20u, 1u, dst);
            if (dst < maxVis)
                g_AlphaCmdIndicesUAV[dst] = cmdIdx;
        }
    }
}
