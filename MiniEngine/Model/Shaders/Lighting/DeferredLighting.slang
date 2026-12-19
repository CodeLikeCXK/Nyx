//
// Copyright (c) Moon. All rights reserved.
// This code is licensed under the MIT License (MIT).
// THIS CODE IS PROVIDED *AS IS* WITHOUT WARRANTY OF
// ANY KIND, EITHER EXPRESS OR IMPLIED, INCLUDING ANY
// IMPLIED WARRANTIES OF MERCHANTABILITY, FITNESS FOR
// A PARTICULAR PURPOSE, OR NON-INFRINGEMENT.
//

#include "../Common/CommonResources.slang"
#include "../Common/GBufferCommon.h.slang"
#include "../Common/ViewCommon.h.slang"
#ifndef NYX_SM62_BINDLESS
#include "../VSM/VsmSampling.h.slang"
#include "../VSM/VsmSmrtDirectional.h.slang"
#endif
#include "../Common/ViewMode.h.slang"

struct DeferredLightingConstants
{
    float4x4 InverseViewProjMatrix;
    float4x4 ViewProjMatrix;
    float3 ViewerPos;
    float3 SunDirection;
    float3 SunIntensity;
    float4 InvTileDim;
    uint ViewportWidth;
    uint ViewportHeight;
    uint TileCountX;
    uint IBLSpecularLDMapMipCount;
    uint VsmClipmapId;
    uint EnableSunVsmSampling;
    uint EnableLocalLights;
    uint ViewMode;
    float ScreenRayLengthMultiplier;
    float IBLIntensity;
    uint LightingMode;
    uint ShowSh9ProbeSpheres;
    uint2 _PadLighting;
};

ConstantBuffer<DeferredLightingConstants> g_DeferredLighting;
#ifndef NYX_SM62_BINDLESS
ByteAddressBuffer g_VsmPageRequestMask;
#endif

struct DynamicLocalLight
{
    float3 Position;
    float RadiusSq;
    float3 Color;
    float InvRadiusSq;
};

#ifdef HYBRID_DYNAMIC_LIGHTS
struct HybridDynamicLightsConstants
{
    uint DynamicLightCount;
    uint3 _Pad;
    DynamicLocalLight Lights[16];
};

ConstantBuffer<HybridDynamicLightsConstants> g_HybridDynamicLights;
#endif

#ifdef NYX_SM62_BINDLESS
struct CsmConstants
{
    float4x4 CascadeViewProj[2];
    float2 AtlasInvSize;
    uint CascadeCount;
    uint Enabled;
    float NormalBias;
    float3 _PadCsm;
};

ConstantBuffer<CsmConstants> g_CsmConstants;

struct VlmConstants
{
    uint VlmLoaded;
    uint VirtualWidth;
    uint VirtualHeight;
    uint FirstTailMip;
    uint PhysPoolTilesX;
    uint PhysPoolTilesY;
    uint TileSizeTexels;
    uint SwVtActive;
    float SunToSkyRatio;
    float3 _PadVlm;
};

ConstantBuffer<VlmConstants> g_VlmConstants;

StructuredBuffer<float> g_Sh9ProbeGrid;

struct ProbeGridConstants
{
    float3 GridOrigin;
    uint ProbeCount;
    float3 CellSpacing;
    uint VisualizeSpheres;
    uint3 GridDim;
    float SphereRadius;
};

ConstantBuffer<ProbeGridConstants> g_ProbeGridConstants;
#endif

#define InverseViewProjMatrix g_DeferredLighting.InverseViewProjMatrix
#define ViewProjMatrix g_DeferredLighting.ViewProjMatrix
#define ViewerPos g_DeferredLighting.ViewerPos
#define SunDirection g_DeferredLighting.SunDirection
#define SunIntensity g_DeferredLighting.SunIntensity
#define InvTileDim g_DeferredLighting.InvTileDim
#define ViewportWidth g_DeferredLighting.ViewportWidth
#define ViewportHeight g_DeferredLighting.ViewportHeight
#define TileCountX g_DeferredLighting.TileCountX
#define IBLSpecularLDMapMipCount g_DeferredLighting.IBLSpecularLDMapMipCount

#include "LightingCommon.h.slang"

#ifndef NYX_SM62_BINDLESS
float3 GetVsmPhysicalPageStateColor(VsmPhysicalPageMetadata metadata)
{
    bool isRendered = (metadata.Flags & VSM_PHYSICAL_PAGE_METADATA_RENDERED) != 0u;
    bool isDirty = (metadata.Flags & VSM_PHYSICAL_PAGE_METADATA_DIRTY) != 0u;

    if (!isRendered)
        return float3(0.1f, 0.35f, 1.0f); // Blue: waiting for the first render.

    if (isDirty)
        return float3(1.0f, 0.35f, 0.0f); // Orange: stale, but history is available.

    return float3(0.1f, 0.9f, 0.15f); // Green: valid cached depth.
}

bool TryReconstructVsmReceiverWorldPosition(uint2 pixelPosition, out float3 worldPosition)
{
    worldPosition = float3(0.0f);
    float depth = GetSceneDepthSRV()[pixelPosition];
    if (depth == 0.0f)
        return false;

    worldPosition = ReconstructWorldPosition(
        pixelPosition,
        depth,
        uint2(ViewportWidth, ViewportHeight),
        InverseViewProjMatrix);
    return true;
}

float3 VisualizeDirectionalVsmPageState(uint2 pixelPosition, bool showDynamicInvalidation)
{
    if (g_DeferredLighting.VsmClipmapId == VSM_INVALID_VIEW_ID)
        return float3(1.0f, 0.0f, 1.0f);

    float3 worldPosition;
    if (!TryReconstructVsmReceiverWorldPosition(pixelPosition, worldPosition))
        return float3(0.15f);

    DirectionalVsmClipmapGpu clipmap = g_DirectionalVsmClipmaps[g_DeferredLighting.VsmClipmapId];
    uint level = SelectResidentDirectionalVsmClipmapLevel(worldPosition, clipmap);
    VsmShadowView shadowView = g_VsmShadowViews[clipmap.FirstViewId + level];
    DirectionalVsmAddressGpu addressData = g_DirectionalVsmAddresses[shadowView.AddressDataIndex];
    VsmVirtualAddress address = GetDirectionalVsmVirtualAddress(worldPosition, addressData);
    float3 addressColor = float3(0.0f);
    bool pageBorder = any(address.TexelInPage < uint2(2u)) ||
        any(address.TexelInPage >= uint2(VSM_PAGE_SIZE - 2u));

    if (address.Valid != 0u)
    {
        // Yellow means a visible receiver mapped to a page that the request pass missed.
        if (!IsVsmPageRequested(g_VsmPageRequestMask, shadowView, address.PageTableCoord))
        {
            addressColor = float3(1.0f, 1.0f, 0.0f);
        }
        // Magenta means the request could not obtain a physical page.
        else
        {
            uint physicalPageIndex = GetVsmPhysicalPageIndex(g_VsmPageTable, shadowView, address.PageTableCoord);
            if (physicalPageIndex >= VSM_PHYSICAL_PAGE_CAPACITY)
            {
                addressColor = float3(1.0f, 0.0f, 1.0f);
            }
            else
            {
                VsmPhysicalPageMetadata metadata = g_VsmPhysicalPageMetadata[physicalPageIndex];
                bool metadataMatches = IsVsmPhysicalPageMetadataMatch(metadata, shadowView, address.VirtualPage);
                float3 pageColor = GetVsmPhysicalPageStateColor(metadata);
                if (showDynamicInvalidation)
                {
                    pageColor = (metadata.Flags & VSM_PHYSICAL_PAGE_METADATA_DYNAMIC_INVALIDATED_THIS_FRAME) != 0u
                        ? float3(1.0f, 0.25f, 0.0f) : float3(0.08f);
                }

                // White indicates that the page table and reverse mapping disagree.
                addressColor = !metadataMatches
                    ? float3(1.0f)
                    : pageBorder ? float3(0.0f) : pageColor;
            }
        }
    }
    else
    {
        addressColor = float3(1.0f, 0.0f, 0.0f);
    }

    return addressColor;
}

float3 VisualizeDirectionalVsmClipmapLevel(uint2 pixelPosition)
{
    if (g_DeferredLighting.VsmClipmapId == VSM_INVALID_VIEW_ID)
        return float3(1.0f, 0.0f, 1.0f);

    float3 worldPosition;
    if (!TryReconstructVsmReceiverWorldPosition(pixelPosition, worldPosition))
        return float3(0.15f);

    DirectionalVsmClipmapGpu clipmap = g_DirectionalVsmClipmaps[g_DeferredLighting.VsmClipmapId];
    uint level = SelectResidentDirectionalVsmClipmapLevel(worldPosition, clipmap);
    VsmShadowView shadowView = g_VsmShadowViews[clipmap.FirstViewId + level];
    DirectionalVsmAddressGpu addressData = g_DirectionalVsmAddresses[shadowView.AddressDataIndex];
    VsmVirtualAddress address = GetDirectionalVsmVirtualAddress(worldPosition, addressData);
    if (address.Valid == 0u)
        return float3(1.0f);

    bool pageBorder = any(address.TexelInPage < uint2(2u)) ||
        any(address.TexelInPage >= uint2(VSM_PAGE_SIZE - 2u));
    if (pageBorder)
        return float3(0.0f);

    const float goldenRatioConjugate = 0.61803398875f;
    float hue = frac(float(level) * goldenRatioConjugate);
    return HsvToRgb(float3(hue, 0.75f, 0.95f));
}
#endif

#ifdef NYX_SM62_BINDLESS
float SampleCsmShadow(float3 posW, float3 geomN, out uint outCascade)
{
    outCascade = 0u;
    if (g_CsmConstants.Enabled == 0u || g_CsmConstants.CascadeCount == 0u)
    {
        outCascade = 0xFFFFFFFFu;
        return 1.0f;
    }

    Texture2D<float> csmAtlas = GetCsmAtlasSRV();
    const float3 samplePos = posW + geomN * g_CsmConstants.NormalBias;
    const uint cascadeCount = min(g_CsmConstants.CascadeCount, 2u);

    for (uint c = 0u; c < cascadeCount; ++c)
    {
        const float4 clipPos = mul(g_CsmConstants.CascadeViewProj[c], float4(samplePos, 1.0f));
        const float3 ndc = clipPos.xyz / max(clipPos.w, 1e-5f);
        if (all(abs(ndc.xy) < 0.96f) && ndc.z > 0.001f && ndc.z < 0.999f)
        {
            outCascade = c;
            const float2 uv = float2(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f);
            const float2 atlasUv = float2((uv.x + float(c)) / float(cascadeCount), uv.y);
            const float2 texel = g_CsmConstants.AtlasInvSize;

            float vis = 0.0f;
            vis += csmAtlas.SampleCmpLevelZero(shadowSampler, atlasUv + float2(-0.5f, -0.5f) * texel, ndc.z);
            vis += csmAtlas.SampleCmpLevelZero(shadowSampler, atlasUv + float2( 0.5f, -0.5f) * texel, ndc.z);
            vis += csmAtlas.SampleCmpLevelZero(shadowSampler, atlasUv + float2(-0.5f,  0.5f) * texel, ndc.z);
            vis += csmAtlas.SampleCmpLevelZero(shadowSampler, atlasUv + float2( 0.5f,  0.5f) * texel, ndc.z);
            return vis * 0.25f;
        }
    }

    outCascade = 0xFFFFFFFFu;
    return 1.0f;
}

bool SampleVlmSoftwareVt(
    uint2 dtId,
    float3 posW,
    float3 geomN,
    out float3 outIrradianceOverPi,
    out float outStaticSunVis,
    out float3 outDirGrad,
    out uint outResidentMip)
{
    outIrradianceOverPi = float3(0.0f);
    outStaticSunVis = 1.0f;
    outDirGrad = geomN;
    outResidentMip = 255u;
    if (g_VlmConstants.VlmLoaded == 0u)
        return false;

    const float2 atlasUv = GetGBufferLMSRV()[dtId];
    if (atlasUv.x <= 0.0f && atlasUv.y <= 0.0f)
        return false;

    const float dist = length(posW - ViewerPos);
    const uint maxStreamMip = (g_VlmConstants.FirstTailMip > 0u) ? (g_VlmConstants.FirstTailMip - 1u) : 0u;
    const float desiredMipF = clamp(log2(max(dist, 1.0f) * 0.04f), 0.0f, float(maxStreamMip));
    const uint desiredMip = min(uint(desiredMipF), maxStreamMip);
    const float mipFrac = saturate(desiredMipF - float(desiredMip));

    if (g_VlmConstants.SwVtActive != 0u && g_VlmConstants.FirstTailMip > 0u)
    {
        const uint tileTexels = max(g_VlmConstants.TileSizeTexels, 1u);
        const uint ptW0 = max(1u, g_VlmConstants.VirtualWidth / tileTexels);
        const uint ptH0 = max(1u, g_VlmConstants.VirtualHeight / tileTexels);

        // Emit 4x4 sparse GPU tile requests via InterlockedOr (INV-006 safe: bounded loop, SM 6.2 compatible).
        if ((dtId.x & 3u) == 0u && (dtId.y & 3u) == 0u)
        {
            const bool reqNext = (mipFrac > 0.1f) && ((desiredMip + 1u) < g_VlmConstants.FirstTailMip) && (((dtId.x ^ dtId.y) & 4u) != 0u);
            const uint reqMip = reqNext ? (desiredMip + 1u) : desiredMip;
            uint baseTile = 0u;
            [unroll]
            for (uint m = 0u; m < 6u; ++m)
            {
                if (m >= reqMip)
                    break;
                baseTile += max(1u, ptW0 >> m) * max(1u, ptH0 >> m);
            }
            const uint reqW = max(1u, ptW0 >> reqMip);
            const uint reqH = max(1u, ptH0 >> reqMip);
            const uint reqTx = min(uint(atlasUv.x * float(reqW)), reqW - 1u);
            const uint reqTy = min(uint(atlasUv.y * float(reqH)), reqH - 1u);
            const uint linearIdx = baseTile + reqTy * reqW + reqTx;
            const uint byteAddr = (linearIdx >> 5u) * 4u;
            const uint bitMask = 1u << (linearIdx & 31u);
            uint unusedPrev = 0u;
            GetSwVtFeedbackUAV().InterlockedOr(byteAddr, bitMask, unusedPrev);
        }

        Texture2D<uint2> pageTable = GetVlmPageTableSRV();
        [unroll]
        for (uint m = 0u; m < 6u; ++m)
        {
            if (m < desiredMip || m >= g_VlmConstants.FirstTailMip)
                continue;

            const uint mw = max(1u, ptW0 >> m);
            const uint mh = max(1u, ptH0 >> m);
            const uint tx = min(uint(atlasUv.x * float(mw)), mw - 1u);
            const uint ty = min(uint(atlasUv.y * float(mh)), mh - 1u);
            const uint2 ptEntry = pageTable.Load(int3(int(tx), int(ty), int(m)));
            if ((ptEntry.x & 0x8000u) != 0u)
            {
                const uint slotX = ptEntry.x & 0xFFu;
                const uint slotY = (ptEntry.x >> 8u) & 0x7Fu;
                float2 localTileUv = saturate(atlasUv * float2(float(mw), float(mh)) - float2(float(tx), float(ty)));
                const float inset = 0.5f / float(tileTexels);
                localTileUv = clamp(localTileUv, float2(inset, inset), float2(1.0f - inset, 1.0f - inset));

                const float2 poolUv = (float2(float(slotX), float(slotY)) + localTileUv) /
                    float2(float(max(g_VlmConstants.PhysPoolTilesX, 1u)), float(max(g_VlmConstants.PhysPoolTilesY, 1u)));
                float3 irr0 = max(GetVlmPhysPool0SRV().SampleLevel(linearSampler, poolUv, 0.0f).rgb, float3(0.0f));
                const float4 l1_0 = GetVlmPhysPool1SRV().SampleLevel(linearSampler, poolUv, 0.0f);
                float vis0 = saturate(l1_0.a);
                float3 dir0 = normalize(l1_0.rgb * 2.0f - 1.0f);

                // Smooth trilinear blend to adjacent coarser mip when available.
                if (m == desiredMip && mipFrac > 0.01f)
                {
                    float3 irr1 = float3(0.0f);
                    float vis1 = vis0;
                    float3 dir1 = dir0;
                    bool gotNext = false;
                    const uint mNext = m + 1u;
                    if (mNext < g_VlmConstants.FirstTailMip)
                    {
                        const uint nw = max(1u, ptW0 >> mNext);
                        const uint nh = max(1u, ptH0 >> mNext);
                        const uint ntx = min(uint(atlasUv.x * float(nw)), nw - 1u);
                        const uint nty = min(uint(atlasUv.y * float(nh)), nh - 1u);
                        const uint2 nextEntry = pageTable.Load(int3(int(ntx), int(nty), int(mNext)));
                        if ((nextEntry.x & 0x8000u) != 0u)
                        {
                            const uint nSlotX = nextEntry.x & 0xFFu;
                            const uint nSlotY = (nextEntry.x >> 8u) & 0x7Fu;
                            float2 nLocalUv = saturate(atlasUv * float2(float(nw), float(nh)) - float2(float(ntx), float(nty)));
                            nLocalUv = clamp(nLocalUv, float2(inset, inset), float2(1.0f - inset, 1.0f - inset));
                            const float2 nPoolUv = (float2(float(nSlotX), float(nSlotY)) + nLocalUv) /
                                float2(float(max(g_VlmConstants.PhysPoolTilesX, 1u)), float(max(g_VlmConstants.PhysPoolTilesY, 1u)));
                            irr1 = max(GetVlmPhysPool0SRV().SampleLevel(linearSampler, nPoolUv, 0.0f).rgb, float3(0.0f));
                            const float4 l1_1 = GetVlmPhysPool1SRV().SampleLevel(linearSampler, nPoolUv, 0.0f);
                            vis1 = saturate(l1_1.a);
                            dir1 = normalize(l1_1.rgb * 2.0f - 1.0f);
                            gotNext = true;
                        }
                    }
                    if (!gotNext)
                    {
                        irr1 = max(GetVlmLayer0SRV().SampleLevel(linearSampler, atlasUv, 0.0f).rgb, float3(0.0f));
                        const float4 tail1 = GetVlmLayer1SRV().SampleLevel(linearSampler, atlasUv, 0.0f);
                        vis1 = saturate(tail1.a);
                        dir1 = normalize(tail1.rgb * 2.0f - 1.0f);
                    }
                    irr0 = lerp(irr0, irr1, mipFrac);
                    vis0 = lerp(vis0, vis1, mipFrac);
                    dir0 = normalize(lerp(dir0, dir1, mipFrac));
                }

                outIrradianceOverPi = irr0;
                outStaticSunVis = vis0;
                outDirGrad = dir0;
                outResidentMip = m;
                return true;
            }
        }
    }

    // Fallback to permanently resident coarse tail (SRV_VLM_LAYER0 / SRV_VLM_LAYER1).
    outIrradianceOverPi = max(GetVlmLayer0SRV().SampleLevel(linearSampler, atlasUv, 0.0f).rgb, float3(0.0f));
    const float4 layer1 = GetVlmLayer1SRV().SampleLevel(linearSampler, atlasUv, 0.0f);
    outDirGrad = normalize(layer1.rgb * 2.0f - 1.0f);
    outStaticSunVis = saturate(layer1.a);
    outResidentMip = g_VlmConstants.FirstTailMip;
    return true;
}

float3 EvaluateSh9IrradianceOverPi(uint probeIdx, float3 n)
{
    const uint base = probeIdx * 31u;
    const float x = n.x;
    const float y = n.y;
    const float z = n.z;

    // Cosine lobe SH9 convolution divided by PI: band0=1.0, band1=2/3, band2=1/4.
    const float b[9] = {
        0.282095f * 1.0f,
        0.488603f * y * (2.0f / 3.0f),
        0.488603f * z * (2.0f / 3.0f),
        0.488603f * x * (2.0f / 3.0f),
        1.092548f * x * y * 0.25f,
        1.092548f * y * z * 0.25f,
        0.315392f * (3.0f * z * z - 1.0f) * 0.25f,
        1.092548f * x * z * 0.25f,
        0.546274f * (x * x - y * y) * 0.25f
    };

    float3 rad = float3(0.0f);
    [unroll]
    for (uint i = 0u; i < 9u; ++i)
    {
        rad.r += g_Sh9ProbeGrid[base + 4u + i] * b[i];
        rad.g += g_Sh9ProbeGrid[base + 13u + i] * b[i];
        rad.b += g_Sh9ProbeGrid[base + 22u + i] * b[i];
    }
    return max(rad, float3(0.0f));
}

float3 SampleSh9ProbeGrid(float3 posW, float3 n)
{
    const uint3 dim = g_ProbeGridConstants.GridDim;
    if (g_ProbeGridConstants.ProbeCount == 0u || dim.x == 0u || dim.y == 0u || dim.z == 0u)
        return float3(0.0f);

    const float3 spacing = max(g_ProbeGridConstants.CellSpacing, float3(1e-4f));
    const float3 gridCoord = (posW - g_ProbeGridConstants.GridOrigin) / spacing;
    const int3 baseCell = clamp(int3(floor(gridCoord)), int3(0, 0, 0), int3(dim) - int3(1, 1, 1));
    const int3 nextCell = min(baseCell + int3(1, 1, 1), int3(dim) - int3(1, 1, 1));
    const float3 fracCoord = saturate(gridCoord - float3(baseCell));

    float3 sumIrr = float3(0.0f);
    float sumWeight = 0.0f;
    [unroll]
    for (uint corner = 0u; corner < 8u; ++corner)
    {
        const uint3 c = uint3(
            ((corner & 1u) != 0u) ? nextCell.x : baseCell.x,
            ((corner & 2u) != 0u) ? nextCell.y : baseCell.y,
            ((corner & 4u) != 0u) ? nextCell.z : baseCell.z);
        const uint pIdx = (c.z * dim.y + c.y) * dim.x + c.x;
        if (pIdx >= g_ProbeGridConstants.ProbeCount)
            continue;

        const uint pBase = pIdx * 31u;
        const float validity = g_Sh9ProbeGrid[pBase + 3u];
        if (validity <= 0.01f)
            continue;
        const float3 probePos = float3(
            g_Sh9ProbeGrid[pBase + 0u],
            g_Sh9ProbeGrid[pBase + 1u],
            g_Sh9ProbeGrid[pBase + 2u]);
        const float3 toProbe = probePos - posW;
        const float distP = length(toProbe);
        const float hemi = (distP > 1e-4f) ? saturate(dot(toProbe / distP, n) * 0.5f + 0.5f) : 1.0f;
        const float wx = ((corner & 1u) != 0u) ? fracCoord.x : (1.0f - fracCoord.x);
        const float wy = ((corner & 2u) != 0u) ? fracCoord.y : (1.0f - fracCoord.y);
        const float wz = ((corner & 4u) != 0u) ? fracCoord.z : (1.0f - fracCoord.z);
        const float w = (wx * wy * wz) * validity * max(hemi * hemi, 0.05f);

        sumIrr += EvaluateSh9IrradianceOverPi(pIdx, n) * w;
        sumWeight += w;
    }

    return (sumWeight > 1e-6f) ? (sumIrr / sumWeight) : float3(0.0f);
}
#endif

[shader("compute")]
[numthreads(8, 8, 1)]
void computeMain(
    uint2 Gid : SV_GroupID,
    uint2 GTid : SV_GroupThreadID,
    uint GI : SV_GroupIndex)
{
    uint2 DTid = Gid * uint2(8, 8) + GTid;
    if (DTid.x < ViewportWidth && DTid.y < ViewportHeight)
    {
        RWTexture2D<float4> sceneColor = GetSceneColorUAV();
        uint viewMode = g_DeferredLighting.ViewMode;
        float depth = GetSceneDepthSRV()[DTid];
        float4 colorAccum = sceneColor[DTid];

#ifndef NYX_SM62_BINDLESS
        if (viewMode == VIEW_MODE_SHOW_VSM_PAGE_STATE || viewMode == VIEW_MODE_SHOW_VSM_DYNAMIC_INVALIDATION)
        {
            sceneColor[DTid] = float4(
                VisualizeDirectionalVsmPageState(DTid, viewMode == VIEW_MODE_SHOW_VSM_DYNAMIC_INVALIDATION), 1.0f);
        }
        else if (viewMode == VIEW_MODE_SHOW_VSM_CLIPMAP_LEVEL)
        {
            sceneColor[DTid] = float4(VisualizeDirectionalVsmClipmapLevel(DTid), 1.0f);
        }
        else
#endif
        if (viewMode == VIEW_MODE_LIT ||
            viewMode == VIEW_MODE_SHOW_CSM_SHADOW ||
            viewMode == VIEW_MODE_SHOW_VLM_IRRADIANCE ||
            viewMode == VIEW_MODE_SHOW_VLM_SUN_VIS ||
            viewMode == VIEW_MODE_SHOW_SH9_PROBES ||
            viewMode == VIEW_MODE_SHOW_VLM_PAGE_TABLE)
        {
            if (depth == 0.0f)
            {
                return;
            }

            Texture2D<float2> gBufferA = GetGBufferASRV();
            Texture2D<float4> gBufferB = GetGBufferBSRV();
            Texture2D<float4> gBufferC = GetGBufferCSRV();

            float3 posW = ReconstructWorldPosition(
                DTid,
                depth,
                uint2(ViewportWidth, ViewportHeight),
                InverseViewProjMatrix);
#ifndef NYX_SM62_BINDLESS
            VsmScreenRayTraceContext screenRayTraceContext;
            screenRayTraceContext.ScreenViewProjMatrix = ViewProjMatrix;
            screenRayTraceContext.RayDirectionWS = SunDirection;
            screenRayTraceContext.ViewportSize = uint2(ViewportWidth, ViewportHeight);
            screenRayTraceContext.StartSceneDepth = depth;
            screenRayTraceContext.ScreenRayLengthMultiplier =
                g_DeferredLighting.ScreenRayLengthMultiplier;
#endif

            float4 gBufferBData = gBufferB[DTid];
            float4 gBufferCData = gBufferC[DTid];
            float3 normal = DecodeOctahedralNormal(gBufferA[DTid]);
            float3 baseColor = gBufferBData.rgb;
            float bakedAO = saturate(gBufferBData.a);
            float metallic = gBufferCData.r;
            const float roughness = clamp(gBufferCData.g, 0.04f, 1.0f);
            float3 geometricNormal = DecodeOctahedralNormal(gBufferCData.ba);
            float ssao = GetSSAOSRV()[DTid];
            float indirectAO = min(ssao, bakedAO);

#ifdef NYX_SM62_BINDLESS
            if (viewMode == VIEW_MODE_SHOW_CSM_SHADOW)
            {
                uint cascadeIdx = 0u;
                float csmVis = SampleCsmShadow(posW, geometricNormal, cascadeIdx);
                float3 tint = (cascadeIdx == 0u) ? float3(0.25f, 1.0f, 0.35f)
                    : ((cascadeIdx == 1u) ? float3(0.2f, 0.75f, 1.0f) : float3(0.85f, 0.25f, 0.25f));
                colorAccum = float4(csmVis * tint, 1.0f);
                sceneColor[DTid] = colorAccum;
                return;
            }
            if (viewMode == VIEW_MODE_SHOW_VLM_IRRADIANCE ||
                viewMode == VIEW_MODE_SHOW_VLM_SUN_VIS ||
                viewMode == VIEW_MODE_SHOW_VLM_PAGE_TABLE)
            {
                float3 vlmIrr;
                float vlmSunVis;
                float3 vlmDir;
                uint residentMip = 255u;
                bool vlmHit = SampleVlmSoftwareVt(DTid, posW, geometricNormal, vlmIrr, vlmSunVis, vlmDir, residentMip);
                if (viewMode == VIEW_MODE_SHOW_VLM_IRRADIANCE)
                    colorAccum = float4(vlmHit ? vlmIrr : float3(0.55f, 0.05f, 0.55f), 1.0f);
                else if (viewMode == VIEW_MODE_SHOW_VLM_SUN_VIS)
                    colorAccum = float4(vlmHit ? float3(vlmSunVis, vlmSunVis, vlmSunVis) : float3(0.55f, 0.05f, 0.55f), 1.0f);
                else
                {
                    float3 mipTint = float3(0.55f, 0.05f, 0.55f);
                    if (vlmHit)
                    {
                        if (residentMip == 0u) mipTint = float3(0.15f, 0.90f, 0.25f);
                        else if (residentMip == 1u) mipTint = float3(0.15f, 0.75f, 0.95f);
                        else if (residentMip == 2u) mipTint = float3(0.95f, 0.75f, 0.15f);
                        else mipTint = float3(0.95f, 0.25f, 0.15f);
                    }
                    colorAccum = float4(mipTint, 1.0f);
                }
                sceneColor[DTid] = colorAccum;
                return;
            }
            if (viewMode == VIEW_MODE_SHOW_SH9_PROBES)
            {
                colorAccum = float4(SampleSh9ProbeGrid(posW, normal), 1.0f);
                sceneColor[DTid] = colorAccum;
                return;
            }
#endif

            SurfaceProperties Surface;
            Surface.N = normal;
            Surface.V = normalize(ViewerPos - posW);
            Surface.NdotV = saturate(dot(Surface.N, Surface.V));
            Surface.c_diff = baseColor * (1.0f - metallic);
            Surface.c_spec = lerp(kDielectricSpecular, baseColor, metallic);
            Surface.roughness = roughness;
            Surface.alpha = roughness * roughness;
            Surface.alphaSqr = Surface.alpha * Surface.alpha;

            float3 vlmIrradiance = float3(0.0f);
            float vlmStaticVis = 1.0f;
            float3 vlmDirGrad = normal;
            bool vlmHit = false;
#ifdef NYX_SM62_BINDLESS
            if (g_DeferredLighting.LightingMode != 2u && g_VlmConstants.VlmLoaded != 0u)
            {
                uint unusedResidentMip = 255u;
                vlmHit = SampleVlmSoftwareVt(DTid, posW, geometricNormal, vlmIrradiance, vlmStaticVis, vlmDirGrad, unusedResidentMip);
            }
#endif

            if (any(SunIntensity > 0.0f))
            {
                float DynamicSunVis = 1.0f;
#ifndef NYX_SM62_BINDLESS
                if (g_DeferredLighting.EnableSunVsmSampling != 0u &&
                    g_DeferredLighting.VsmClipmapId != VSM_INVALID_VIEW_ID)
                {
                    DynamicSunVis = SampleDirectionalVsmShadow(
                        posW,
                        geometricNormal,
                        ViewerPos,
                        DTid,
                        g_DeferredLighting.VsmClipmapId,
                        screenRayTraceContext);
                }
#else
                if (g_DeferredLighting.LightingMode != 0u)
                {
                    uint unusedCascade = 0u;
                    DynamicSunVis = SampleCsmShadow(posW, geometricNormal, unusedCascade);
                }
#endif

#ifdef BAKED_LIGHTING
                float StaticSunVis = vlmHit ? vlmStaticVis : ((g_DeferredLighting.LightingMode == 2u) ? 1.0f : saturate(bakedAO));
#else
                float StaticSunVis = 1.0f;
#endif
                float sunShadow = min(StaticSunVis, DynamicSunVis);

                // TODO: specular aliasing, especially when roughness is near 0
                colorAccum.rgb += ShadeDirectionalLight(Surface, SunDirection, sunShadow * SunIntensity);
            }

            if (g_DeferredLighting.EnableLocalLights != 0u)
            {
#ifdef HYBRID_DYNAMIC_LIGHTS
                const uint dynCount = min(g_HybridDynamicLights.DynamicLightCount, 16u);
                [loop]
                for (uint li = 0u; li < dynCount; ++li)
                {
                    DynamicLocalLight dl = g_HybridDynamicLights.Lights[li];
                    float3 toLight = dl.Position - posW;
                    float distSq = dot(toLight, toLight);
                    if (distSq < dl.RadiusSq && distSq > 1e-6f)
                    {
                        float invDist = rsqrt(distSq);
                        float3 L = toLight * invDist;
                        float normDistSq = saturate(distSq * dl.InvRadiusSq);
                        float smoothFactor = saturate(1.0f - normDistSq * normDistSq);
                        float atten = (smoothFactor * smoothFactor) / (distSq + 1.0f);
                        colorAccum.rgb += ShadeDirectionalLight(Surface, L, dl.Color * atten);
                    }
                }
#else
                ShadeLights(colorAccum.rgb, Surface, DTid, posW);
#endif
            }

#ifdef NYX_SM62_BINDLESS
            const bool hasBakedGi = (g_DeferredLighting.LightingMode != 2u) &&
                (vlmHit || g_ProbeGridConstants.ProbeCount > 0u);
            if (hasBakedGi)
            {
                const float3 indirectIrr = vlmHit ? vlmIrradiance : SampleSh9ProbeGrid(posW, normal);
                const float irrLuma = dot(indirectIrr, float3(0.2126f, 0.7152f, 0.0722f));
                colorAccum.rgb += Surface.c_diff * indirectIrr * indirectAO;
                colorAccum.rgb += EvaluateIBLSpecular(Surface) * indirectAO * g_DeferredLighting.IBLIntensity * saturate(0.25f + 0.75f * irrLuma);
            }
            else
            {
                colorAccum.rgb += EvaluateIBLDiffuse(Surface) * indirectAO * g_DeferredLighting.IBLIntensity;
                colorAccum.rgb += EvaluateIBLSpecular(Surface) * indirectAO * g_DeferredLighting.IBLIntensity;
            }
#else
            // Apply baked AO and runtime SSAO strictly to indirect IBL lighting.
            colorAccum.rgb += EvaluateIBLDiffuse(Surface) * indirectAO * g_DeferredLighting.IBLIntensity;
            colorAccum.rgb += EvaluateIBLSpecular(Surface) * indirectAO * g_DeferredLighting.IBLIntensity;
#endif

            sceneColor[DTid] = colorAccum;
        }
    }
}
