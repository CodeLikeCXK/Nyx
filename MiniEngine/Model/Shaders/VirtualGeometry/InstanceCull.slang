//
// Copyright (c) Moon. All rights reserved.
// This code is licensed under the MIT License (MIT).
// THIS CODE IS PROVIDED *AS IS* WITHOUT WARRANTY OF
// ANY KIND, EITHER EXPRESS OR IMPLIED, INCLUDING ANY
// IMPLIED WARRANTIES OF MERCHANTABILITY, FITNESS FOR
// A PARTICULAR PURPOSE, OR NON-INFRINGEMENT.
//

//#ifndef INSTANCE_CULL_PASS_INDEX
//#error INSTANCE_CULL_PASS_INDEX must be supplied through ProgramDesc::AddDefine().
//#endif

#include "../Common/CullCommon.slang"
#include "../Common/CommonResources.slang"

struct InstanceCullConstants
{
    float4x4 ViewProjMatrix;
    uint ViewportWidth;
    uint ViewportHeight;
    uint MaxCommands;
    float3 ViewerPos;
    float DistanceCullScale;
    uint HlodClusterCount;
    uint3 _InstanceCullPad;

#ifndef DISABLE_HZB_CULL
    float4x4 PrevViewProjMatrix;
    uint HasHistory;
    float4 HZBSizeAndInv;
#ifdef NYX_SM62_BINDLESS
    uint2 PreviousHZB;
    uint2 CurrentHZB;
#else
    DescriptorHandle<Texture2D<float>> PreviousHZB;
    DescriptorHandle<Texture2D<float>> CurrentHZB;
#endif
#endif
};

ConstantBuffer<InstanceCullConstants> g_InstanceCull;

#ifndef DISABLE_HZB_CULL
SamplerState g_HZBSampler;
#endif

[shader("compute")]
[numthreads(64, 1, 1)]
void computeMain(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    if (dispatchThreadID.x >= g_InstanceCull.MaxCommands)
        return;

    StructuredBuffer<DrawItem> drawItems = GetPotentialDrawItemBufferSRV();

    DrawItem item = drawItems[dispatchThreadID.x];
    InstanceConstant instanceConstant = LoadInstanceConstant(item.InstanceIndex);
    MeshConstant meshConstant = LoadMeshConstant(instanceConstant.MeshBufferIdx);

    bool visible = true;

    // Gate 1: HLOD cluster proxy/child mutual exclusion (wave-uniform; no early return).
    if (g_InstanceCull.HlodClusterCount > 0u && instanceConstant.HlodClusterId < g_InstanceCull.HlodClusterCount)
    {
        const uint clusterState = GetHlodClusterStateBufferSRV()[instanceConstant.HlodClusterId];
        const bool isProxy = (instanceConstant.InstanceFlags & INSTANCE_FLAG_HLOD_PROXY) != 0u;
        if (isProxy ? (clusterState == 0u) : (clusterState != 0u))
            visible = false;
    }

    // Gate 2: Stream-tier max draw distance cull.
    if (visible && instanceConstant.MaxDrawDistance > 0.0f && g_InstanceCull.DistanceCullScale > 0.0f)
    {
        const float3 localCenter = (instanceConstant.BBoxMin + instanceConstant.BBoxMax) * 0.5f;
        const float3 localExtent = (instanceConstant.BBoxMax - instanceConstant.BBoxMin) * 0.5f;
        const float3 worldCenter = mul(meshConstant.WorldMatrix, float4(localCenter, 1.0f)).xyz;
        const float3 axisX = float3(meshConstant.WorldMatrix._m00, meshConstant.WorldMatrix._m10, meshConstant.WorldMatrix._m20);
        const float3 axisY = float3(meshConstant.WorldMatrix._m01, meshConstant.WorldMatrix._m11, meshConstant.WorldMatrix._m21);
        const float3 axisZ = float3(meshConstant.WorldMatrix._m02, meshConstant.WorldMatrix._m12, meshConstant.WorldMatrix._m22);
        const float maxScale = max(length(axisX), max(length(axisY), length(axisZ)));
        const float worldRadius = length(localExtent) * maxScale;
        const float maxDist = instanceConstant.MaxDrawDistance * g_InstanceCull.DistanceCullScale + worldRadius;
        const float3 delta = worldCenter - g_InstanceCull.ViewerPos;
        if (dot(delta, delta) > maxDist * maxDist)
            visible = false;
    }

#ifndef DISABLE_HZB_CULL
    CullCommonContext cullContext;
    cullContext.ViewportWidth = g_InstanceCull.ViewportWidth;
    cullContext.ViewportHeight = g_InstanceCull.ViewportHeight;
    cullContext.HZBSizeAndInv = g_InstanceCull.HZBSizeAndInv;

    cullContext.HZBSourceWidth = g_InstanceCull.ViewportWidth;
    cullContext.HZBSourceHeight = g_InstanceCull.ViewportHeight;
    cullContext.HZBUvScaleBias = float4(1.0f, 1.0f, 0.0f, 0.0f);

#if INSTANCE_CULL_PASS_INDEX == 1
    if (g_InstanceCull.HasHistory == 0u)
        visible = false;
    const uint passIndex = 1;
    const float4x4 viewProjMatrix = g_InstanceCull.ViewProjMatrix;
#ifdef NYX_SM62_BINDLESS
    Texture2D<float> hzbTexture = GetSm62Tex2DFloat(g_InstanceCull.CurrentHZB.x);
#else
    Texture2D<float> hzbTexture = g_InstanceCull.CurrentHZB;
#endif
#else
    const uint passIndex = 0;
    const float4x4 viewProjMatrix = g_InstanceCull.PrevViewProjMatrix;
#ifdef NYX_SM62_BINDLESS
    Texture2D<float> hzbTexture = GetSm62Tex2DFloat(g_InstanceCull.PreviousHZB.x);
#else
    Texture2D<float> hzbTexture = g_InstanceCull.PreviousHZB;
#endif
#endif

    if (visible)
    {
#if defined(NYX_SM62_BINDLESS) && !defined(DISABLE_HZB_CULL) && (!defined(INSTANCE_CULL_PASS_INDEX) || INSTANCE_CULL_PASS_INDEX == 0)
        // Pass 0 tests current frustum first, then splits frustum-visible instances into
        // Pass 0 (visible in PreviousHZB) and Pass 1 rejected queue (occluded in PreviousHZB).
        bool inFrustum = EvaluateBoundsInFrustum(
            instanceConstant.BBoxMin,
            instanceConstant.BBoxMax,
            meshConstant.WorldMatrix,
            g_InstanceCull.ViewProjMatrix,
            cullContext);
        bool pass0Vis = false;
        bool pass1Rej = false;
        if (inFrustum)
        {
            if (g_InstanceCull.HasHistory != 0u)
            {
                bool prevVis = EvaluateBoundsVisibility(
                    instanceConstant.BBoxMin,
                    instanceConstant.BBoxMax,
                    meshConstant.WorldMatrix,
                    g_InstanceCull.PrevViewProjMatrix,
                    hzbTexture,
                    g_HZBSampler,
                    cullContext);
                pass0Vis = prevVis;
                pass1Rej = !prevVis;
            }
            else
            {
                pass0Vis = true;
            }
        }

        const uint halfNodes = MAX_NODES >> 1u;
        uint waveVisCount = WaveActiveCountBits(pass0Vis);
        uint waveRejCount = WaveActiveCountBits(pass1Rej);
        uint waveVisBase = 0u;
        uint waveVisValid = 0u;
        uint waveRejBase = 0u;
        uint waveRejValid = 0u;
        if (WaveIsFirstLane())
        {
            RWStructuredBuffer<QueueState> taskState = GetTaskQueueStateBufferUAV();
            if (waveVisCount > 0u)
            {
                InterlockedAdd(taskState[0].PassState[0].NodeWriteOffset, waveVisCount, waveVisBase);
                waveVisValid = waveVisBase < halfNodes ? min(waveVisCount, halfNodes - waveVisBase) : 0u;
                if (waveVisValid > 0u)
                    InterlockedAdd(taskState[0].PassState[0].NodeCount, waveVisValid);
            }
            if (waveRejCount > 0u)
            {
                InterlockedAdd(taskState[0].PassState[1].NodeWriteOffset, waveRejCount, waveRejBase);
                waveRejValid = waveRejBase < halfNodes ? min(waveRejCount, halfNodes - waveRejBase) : 0u;
                if (waveRejValid > 0u)
                    InterlockedAdd(taskState[0].PassState[1].NodeCount, waveRejValid);
            }
        }
        waveVisBase = WaveReadLaneFirst(waveVisBase);
        waveVisValid = WaveReadLaneFirst(waveVisValid);
        waveRejBase = WaveReadLaneFirst(waveRejBase);
        waveRejValid = WaveReadLaneFirst(waveRejValid);
        uint visLaneOffset = WavePrefixCountBits(pass0Vis);
        uint rejLaneOffset = WavePrefixCountBits(pass1Rej);

        RWByteAddressBuffer taskQueue = GetTaskQueueBufferUAV();
        if (pass0Vis && visLaneOffset < waveVisValid)
        {
            uint byteOffset = (waveVisBase + visLaneOffset) * sizeof(DrawItem);
            taskQueue.Store(byteOffset, item.InstanceIndex);
            taskQueue.Store(byteOffset + 4u, item.NodeIndex);
        }
        if (pass1Rej && rejLaneOffset < waveRejValid)
        {
            uint byteOffset = (halfNodes + waveRejBase + rejLaneOffset) * sizeof(DrawItem);
            taskQueue.Store(byteOffset, item.InstanceIndex);
            taskQueue.Store(byteOffset + 4u, item.NodeIndex);
        }
        return;
#else
        visible = (g_InstanceCull.HasHistory != 0u) ? EvaluateBoundsVisibility(
            instanceConstant.BBoxMin,
            instanceConstant.BBoxMax,
            meshConstant.WorldMatrix,
            viewProjMatrix,
            hzbTexture,
            g_HZBSampler,
            cullContext) : EvaluateBoundsInFrustum(
                instanceConstant.BBoxMin, instanceConstant.BBoxMax,
                meshConstant.WorldMatrix, g_InstanceCull.ViewProjMatrix, cullContext);
#endif
    }
#else
    CullCommonContext cullContext;
    cullContext.ViewportWidth = g_InstanceCull.ViewportWidth;
    cullContext.ViewportHeight = g_InstanceCull.ViewportHeight;
    float4x4 viewProjMatrix = g_InstanceCull.ViewProjMatrix;
    const uint passIndex = 0;
    if (visible)
    {
        visible = EvaluateBoundsInFrustum(
            instanceConstant.BBoxMin,
            instanceConstant.BBoxMax,
            meshConstant.WorldMatrix,
            viewProjMatrix,
            cullContext);
    }
#endif

    uint waveVisibleCount = WaveActiveCountBits(visible);
    uint waveBaseIndex = 0;
    uint waveValidCount = 0;
    if (WaveIsFirstLane() && waveVisibleCount > 0)
    {
        RWStructuredBuffer<QueueState> taskState = GetTaskQueueStateBufferUAV();
        // Allocate space for the whole wave at once
        InterlockedAdd(taskState[0].PassState[passIndex].NodeWriteOffset, waveVisibleCount, waveBaseIndex);
        waveValidCount = waveBaseIndex < MAX_NODES ? min(waveVisibleCount, MAX_NODES - waveBaseIndex) : 0u;
        if (waveValidCount > 0)
            InterlockedAdd(taskState[0].PassState[passIndex].NodeCount, waveValidCount);
    }

    // Broadcast base index and compute lane offset
    waveBaseIndex = WaveReadLaneFirst(waveBaseIndex);
    waveValidCount = WaveReadLaneFirst(waveValidCount);
    uint laneOffset = WavePrefixCountBits(visible);

    // Only visible lanes perform the store
    if (visible && laneOffset < waveValidCount)
    {
        uint finalIndex = waveBaseIndex + laneOffset;

        RWByteAddressBuffer taskQueue = GetTaskQueueBufferUAV();
        uint byteOffset = finalIndex * sizeof(DrawItem);
        taskQueue.Store(byteOffset, item.InstanceIndex);
        taskQueue.Store(byteOffset + 4, item.NodeIndex);
    }
}
