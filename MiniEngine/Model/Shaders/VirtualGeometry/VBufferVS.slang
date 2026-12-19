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
    const uint halfCap = g_VBufferVS.MaxVisibleMeshlets >> 1u;
    uint passBaseOffset = 0u;
    uint upperBound = halfCap;
    if (g_VBufferVS.CommandStartOffset == 1u)
    {
        passBaseOffset = GetTaskQueueStateBufferSRV()[0].PassState[0].VisibleMeshletCount;
        upperBound = halfCap;
    }
    else if (g_VBufferVS.CommandStartOffset == 2u)
    {
        passBaseOffset = halfCap;
        upperBound = g_VBufferVS.MaxVisibleMeshlets;
    }
    else if (g_VBufferVS.CommandStartOffset == 3u)
    {
        passBaseOffset = halfCap + GetTaskQueueStateBufferSRV()[0].PassState[0].NodeCount;
        upperBound = g_VBufferVS.MaxVisibleMeshlets;
    }
    const uint commandIndex = passBaseOffset + instanceId;
    const uint triIndex = vertexId / 3u;
    const uint cornerIndex = vertexId % 3u;

    if (commandIndex >= upperBound)
        return MakeInvalidVsOutput();

    const VisibleMeshletPayload payload = GetVisibleMeshletPayload(commandIndex);
    const InstanceConstant inst = LoadInstanceConstant(payload.InstanceIndex);
    const MeshConstant meshInstance = LoadMeshConstant(inst.MeshBufferIdx);

    StructuredBuffer<GroupDataLocation> groupDataLocationSRV = GetGroupDataLocationBufferSRV();
    const GroupDataLocation groupDataLocation = groupDataLocationSRV[payload.GetGroupIndex()];
    if (groupDataLocation.ChunkIndex == INVALID_CHUNK_INDEX)
        return MakeInvalidVsOutput();

    const uint groupByteOffset = groupDataLocation.ByteOffset;
    ByteAddressBuffer geometryChunksBuffer = GetGeometryChunksBufferSRV(groupDataLocation.ChunkIndex);
    MeshletHeader meshletHeader = geometryChunksBuffer.Load<MeshletHeader>(
        groupByteOffset + sizeof(GroupHeader) + payload.GetMeshletIndex() * sizeof(MeshletHeader));

    if (triIndex >= meshletHeader.GetTriangleCount())
        return MakeInvalidVsOutput();

    const uint positionByteOffset = groupByteOffset + meshletHeader.PositionOffset;
    const uint indexByteOffset = groupByteOffset + meshletHeader.TriangleOffset;
    const Compressed1Header positionHeader = LoadCompressed1Header(geometryChunksBuffer, positionByteOffset);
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
    const uint psoFlags = meshletHeader.GetPSOFlags();
    const uint materialIndex = meshletHeader.GetMaterialBufferIndex();
    const bool isAlphaTest = (psoFlags & PSO_ALPHA_TEST) != 0u;
    const bool isTwoSided = (psoFlags & PSO_TWO_SIDED) != 0u;
    const bool isWorldFlipped = determinant((float3x3)meshInstance.WorldMatrix) < 0.0f;

    output.PackedMaterialInfo =
        (materialIndex & 0xFFFFu) |
        (isAlphaTest ? (1u << 16u) : 0u) |
        (isTwoSided ? (1u << 17u) : 0u) |
        (isWorldFlipped ? (1u << 18u) : 0u);

    if (isAlphaTest)
    {
        const MaterialConstant mat = LoadMaterialConstant(materialIndex);
        uint baseColorUvSet = 0u;
        MaterialTextureBinding baseColorBinding;
        if (TryFindMaterialTextureBinding(mat, MATERIAL_TEXTURE_USAGE_BASE_COLOR, baseColorBinding))
            baseColorUvSet = baseColorBinding.UvSet;

        const uint attributeByteOffset = groupByteOffset + meshletHeader.AttributeOffset;
        const BaseColorUvBlock uvBlock = LoadBaseColorUvBlock(
            geometryChunksBuffer,
            attributeByteOffset,
            meshletHeader.GetVertexCount(),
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
