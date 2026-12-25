#include "../Common/CommonResources.slang"
#include "../Common/GeometryCommon.slang"

struct VBufferVsConstants
{
    float4x4 ViewProjMatrix;
    uint CommandStartOffset;
    uint MaxVisibleMeshlets;
    uint2 _Pad;
};

ConstantBuffer<VBufferVsConstants> g_VBufferVS;

struct VBufferVsOutput
{
    float4 Position : SV_POSITION;
#ifndef DEPTH_ONLY
    nointerpolation uint PackedVisId : TEXCOORD0;
#endif
#if defined(ALPHA_TEST) || defined(DEPTH_ONLY)
    float2 UV0 : TEXCOORD1;
    nointerpolation uint PackedMaterialInfo : TEXCOORD2;
#endif
};

VBufferVsOutput MakeInvalidVsOutput()
{
    VBufferVsOutput output;
    output.Position = float4(2.0f, 2.0f, 2.0f, 1.0f);
#ifndef DEPTH_ONLY
    output.PackedVisId = 0xFFFFFFFFu;
#endif
#if defined(ALPHA_TEST) || defined(DEPTH_ONLY)
    output.UV0 = float2(0.0f, 0.0f);
    output.PackedMaterialInfo = 0xFFFFFFFFu;
#endif
    return output;
}

bool ShouldDiscardPixel(float2 uv0, uint packedMaterialInfo, bool isFrontFace)
{
    if (packedMaterialInfo == 0xFFFFFFFFu)
        return true;

    const bool isAlphaTest = (packedMaterialInfo & (1u << 16u)) != 0u;
    const bool isTwoSided = (packedMaterialInfo & (1u << 17u)) != 0u;
    const bool isWorldFlipped = (packedMaterialInfo & (1u << 18u)) != 0u;

    // Logical front face accounts for negative-determinant mirrored instance transforms.
    if (!isTwoSided && (isFrontFace == isWorldFlipped))
        return true;

    if (isAlphaTest)
    {
        const uint materialIndex = packedMaterialInfo & 0xFFFFu;
        const MaterialConstant mat = LoadMaterialConstant(materialIndex);
        float sampledAlpha = 1.0f;
        MaterialTextureBinding baseColorBinding;
        if (TryFindMaterialTextureBinding(mat, MATERIAL_TEXTURE_USAGE_BASE_COLOR, baseColorBinding))
        {
            sampledAlpha = SampleMaterialBinding(baseColorBinding, uv0, float4(1.0f, 1.0f, 1.0f, 1.0f), 1.0f).a;
        }
        const float alpha = mat.baseColorFactor.a * sampledAlpha;
        const float alphaRef = f16tof32((mat.flags & MAT_FLAG_ALPHA_REF_MASK) >> MAT_FLAG_ALPHA_REF_SHIFT);
        if (alpha < alphaRef)
            return true;
    }

    return false;
}

[shader("vertex")]
VBufferVsOutput vertexMain(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    const uint passIdx = g_VBufferVS.CommandStartOffset / VIS_TOTAL_BUCKETS;
    const uint bucket = g_VBufferVS.CommandStartOffset % VIS_TOTAL_BUCKETS;
    const uint bStart = GetVisBucketOffset(bucket, g_VBufferVS.MaxVisibleMeshlets);
    const uint bCap = GetVisBucketCap(bucket, g_VBufferVS.MaxVisibleMeshlets);
    const uint bPassBase = (passIdx == 1u)
        ? min(GetTaskQueueStateBufferSRV()[0].BucketCounts[bucket], bCap)
        : 0u;
    const uint commandIndex = bStart + bPassBase + instanceId;
    const uint triIndex = vertexId / 3u;
    const uint cornerIndex = vertexId % 3u;

    if (commandIndex >= bStart + bCap)
        return MakeInvalidVsOutput();

    ByteAddressBuffer metaBuf = GetVisibleMeshletRasterMetaBufferSRV();
    const uint4 meta0 = metaBuf.Load4(commandIndex * 32u);
    const uint triCount = meta0.x >> 24u;
    if (triIndex >= triCount)
        return MakeInvalidVsOutput();

    const uint4 meta1 = metaBuf.Load4(commandIndex * 32u + 16u);
    const uint meshBufferIdx = meta0.x & 0x00FFFFFFu;
    const uint chunkIndex = meta0.y & 0xFFFFu;
    const uint positionByteOffset = meta0.z;
    const uint indexByteOffset = meta0.w;

    const MeshConstant meshInstance = LoadMeshConstant(meshBufferIdx);
    ByteAddressBuffer geometryChunksBuffer = GetGeometryChunksBufferSRV(chunkIndex);
    const Compressed1Header positionHeader = UnpackCompressed1Header(meta1.xyz);
    const uint3 triIndices = LoadAndUnpackTriangle(geometryChunksBuffer, indexByteOffset, triIndex);
    const uint localVertexId = (cornerIndex == 0u) ? triIndices.x : ((cornerIndex == 1u) ? triIndices.y : triIndices.z);

    const float3 localPos = DecodeCompressed1Position(
        geometryChunksBuffer,
        positionByteOffset,
        positionHeader,
        localVertexId);
    const float4 worldPos = mul(meshInstance.WorldMatrix, float4(localPos, 1.0f));

    VBufferVsOutput output;
    output.Position = mul(g_VBufferVS.ViewProjMatrix, worldPos);
#ifndef DEPTH_ONLY
    output.PackedVisId = (commandIndex << 7u) | (triIndex & 0x7Fu);
#endif

#if defined(ALPHA_TEST) || defined(DEPTH_ONLY)
    const uint psoFlags = meta0.y >> 16u;
    const uint materialIndex = meta1.w & 0xFFFFu;
    const uint vertexCount = (meta1.w >> 16u) & 0xFFu;
    const bool isAlphaTest = (psoFlags & PSO_ALPHA_TEST) != 0u;
    const bool isTwoSided = (psoFlags & PSO_TWO_SIDED) != 0u;
    const bool isWorldFlipped = (meta1.w & (1u << 24u)) != 0u;

    output.PackedMaterialInfo =
        (materialIndex & 0xFFFFu) |
        (isAlphaTest ? (1u << 16u) : 0u) |
        (isTwoSided ? (1u << 17u) : 0u) |
        (isWorldFlipped ? (1u << 18u) : 0u);

    if (isAlphaTest)
    {
        const VisibleMeshletPayload payload = GetVisibleMeshletPayload(commandIndex);
        const GroupDataLocation groupDataLocation = GetGroupDataLocationBufferSRV()[payload.GetGroupIndex()];
        const uint meshletHdrOffset =
            groupDataLocation.ByteOffset + sizeof(GroupHeader) + payload.GetMeshletIndex() * sizeof(MeshletHeader);
        const uint attributeByteOffset =
            groupDataLocation.ByteOffset + geometryChunksBuffer.Load(meshletHdrOffset + 44u);

        const MaterialConstant mat = LoadMaterialConstant(materialIndex);
        uint baseColorUvSet = 0u;
        MaterialTextureBinding baseColorBinding;
        if (TryFindMaterialTextureBinding(mat, MATERIAL_TEXTURE_USAGE_BASE_COLOR, baseColorBinding))
            baseColorUvSet = baseColorBinding.UvSet;

        const BaseColorUvBlock uvBlock = LoadBaseColorUvBlock(
            geometryChunksBuffer,
            attributeByteOffset,
            vertexCount,
            psoFlags,
            baseColorUvSet);
        output.UV0 = DecodeBaseColorUv(geometryChunksBuffer, uvBlock, localVertexId);
    }
    else
    {
        output.UV0 = float2(0.0f, 0.0f);
    }
#endif

    return output;
}

#ifndef DEPTH_ONLY
#ifdef ALPHA_TEST
[shader("pixel")]
uint pixelMain(VBufferVsOutput input, bool isFrontFace : SV_IsFrontFace) : SV_TARGET0
{
    if (input.PackedVisId == 0xFFFFFFFFu || ShouldDiscardPixel(input.UV0, input.PackedMaterialInfo, isFrontFace))
        discard;

    return input.PackedVisId;
}
#else
[shader("pixel")]
uint pixelMain(VBufferVsOutput input) : SV_TARGET0
{
    return input.PackedVisId;
}
#endif
#else
[shader("pixel")]
void depthPixelMain(VBufferVsOutput input, bool isFrontFace : SV_IsFrontFace)
{
    if (ShouldDiscardPixel(input.UV0, input.PackedMaterialInfo, isFrontFace))
        discard;
}
#endif
