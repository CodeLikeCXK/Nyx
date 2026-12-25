#include "../Common/CommonResources.slang"
#include "../Common/GBufferCommon.h.slang"

struct StaticHlodVertex
{
    float3 Pos;
    uint PackedOctNormal;
    uint BaseColorSrgb8Ao8;
    uint RoughMetalFlags; // [15:0]=MaterialIndex (0xFFFF=invalid), [23:16]=BakedSunVis8, [31:24]=VertFlags
    float2 AtlasUv;       // Decoded source UV0 (Route II bindless material sampling)
};

StructuredBuffer<StaticHlodVertex> g_HlodVertices;

struct StaticHlodConstants
{
    float4x4 ViewProjMatrix;
    uint ViewMode;
    uint TintEnabled;
    uint ClusterId;
    uint UseBindlessMaterials;
    uint UseBindlessOrm;
    float MaterialGradientScale;
    uint _Pad0;
    uint _Pad1;
};

ConstantBuffer<StaticHlodConstants> g_StaticHlod;

struct StaticHlodVsOutput
{
    float4 Position : SV_POSITION;
    float3 WorldNormal : TEXCOORD0;
    float3 BaseColorSrgb : TEXCOORD1;
    float BakedAO : TEXCOORD2;
    nointerpolation uint MaterialIndex : TEXCOORD3;
    nointerpolation uint VertFlags : TEXCOORD4;
    float BakedSunVis : TEXCOORD5;
    float2 Uv0 : TEXCOORD6;
};

struct StaticHlodPsOutput
{
    float4 SceneColor : SV_TARGET0;
    float2 GBufferA   : SV_TARGET1;
    float4 GBufferB   : SV_TARGET2;
    float4 GBufferC   : SV_TARGET3;
    float2 GBufferLM  : SV_TARGET4;
};

float3 DecodeSrgbToLinear(float3 c)
{
    c = saturate(c);
    return select(c <= 0.04045f, c / 12.92f, pow(max((c + 0.055f) / 1.055f, 0.0f), 2.4f));
}

float3 HashClusterTint(uint clusterId)
{
    uint h = clusterId * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    h = (h >> 22u) ^ h;
    float r = float((h >> 0u) & 0xFFu) * (1.0f / 255.0f);
    float g = float((h >> 8u) & 0xFFu) * (1.0f / 255.0f);
    float b = float((h >> 16u) & 0xFFu) * (1.0f / 255.0f);
    return lerp(float3(0.25f, 0.25f, 0.25f), float3(0.95f, 0.95f, 0.95f), float3(r, g, b));
}

float4 SampleHlodBinding(
    MaterialTextureBinding binding,
    float2 uv,
    float2 rawDx,
    float2 rawDy,
    float gradScale,
    float4 fallbackVal)
{
    if (binding.TextureDescriptorIndex == MATERIAL_INVALID_DESCRIPTOR_INDEX ||
        binding.SamplerDescriptorIndex == MATERIAL_INVALID_DESCRIPTOR_INDEX)
    {
        return fallbackVal;
    }

    float2 tUv = uv;
    float2 tDx = rawDx;
    float2 tDy = rawDy;
    ApplyMaterialUvTransformWithDerivs(binding, tUv, tDx, tDy);
    const float2 scaledDx = tDx * gradScale;
    const float2 scaledDy = tDy * gradScale;

#ifdef NYX_SM62_BINDLESS
    Texture2D<float4> tex = GetSm62MaterialTexture2D(binding.TextureDescriptorIndex);
#else
    Texture2D<float4> tex = GetNonUniformResourceDescriptorHandle<Texture2D<float4>>(binding.TextureDescriptorIndex);
#endif
    SamplerState samp = GetNonUniformSamplerDescriptor(binding.SamplerDescriptorIndex);

    if ((binding.Flags & MATERIAL_BINDING_FLAG_VIRTUAL_TEXTURE) != 0u)
    {
        float unusedMinLodClamp = 0.0f;
        bool unusedMissed = false;
        return SampleVirtualTextureGrad(
            binding, tex, samp, tUv, scaledDx, scaledDy, unusedMinLodClamp, unusedMissed);
    }
    return tex.SampleGrad(samp, tUv, scaledDx, scaledDy);
}

[shader("vertex")]
StaticHlodVsOutput vertexMain(uint vertexId : SV_VertexID)
{
    StaticHlodVertex v = g_HlodVertices[vertexId];

    StaticHlodVsOutput output;
    output.Position = mul(g_StaticHlod.ViewProjMatrix, float4(v.Pos, 1.0f));

    const float2 oct = float2(
        float(v.PackedOctNormal & 0xFFFFu),
        float((v.PackedOctNormal >> 16u) & 0xFFFFu)) * (1.0f / 65535.0f);
    output.WorldNormal = DecodeOctahedralNormal(oct);

    output.BaseColorSrgb = float3(
        float((v.BaseColorSrgb8Ao8 >> 0u) & 0xFFu),
        float((v.BaseColorSrgb8Ao8 >> 8u) & 0xFFu),
        float((v.BaseColorSrgb8Ao8 >> 16u) & 0xFFu)) * (1.0f / 255.0f);
    output.BakedAO = float((v.BaseColorSrgb8Ao8 >> 24u) & 0xFFu) * (1.0f / 255.0f);

    output.MaterialIndex = v.RoughMetalFlags & 0xFFFFu;
    output.BakedSunVis = float((v.RoughMetalFlags >> 16u) & 0xFFu) * (1.0f / 255.0f);
    output.VertFlags = (v.RoughMetalFlags >> 24u) & 0xFFu;
    output.Uv0 = v.AtlasUv;
    return output;
}

[shader("pixel")]
StaticHlodPsOutput pixelMain(StaticHlodVsOutput input, bool isFrontFace : SV_IsFrontFace)
{
    // Compute derivatives unconditionally in uniform control flow before branching.
    const float2 rawUvDx = ddx(input.Uv0);
    const float2 rawUvDy = ddy(input.Uv0);

    const float3 n = normalize(isFrontFace ? input.WorldNormal : -input.WorldNormal);
    const float2 octN = EncodeOctahedralNormal(n);

    // g_GBufferB RTV format is DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, so hardware applies
    // linear -> sRGB conversion automatically on RTV write. Output LINEAR here!
    float3 baseColorLinear = DecodeSrgbToLinear(input.BaseColorSrgb);
    float roughness = 0.80f;
    float metallic = 0.04f;

    if (g_StaticHlod.UseBindlessMaterials != 0u && input.MaterialIndex != 0xFFFFu)
    {
        const MaterialConstant matConst = LoadMaterialConstant(input.MaterialIndex);
        const bool hasUv0 = (input.VertFlags & 1u) != 0u;
        const float gradScale = max(g_StaticHlod.MaterialGradientScale, 0.25f);

        MaterialTextureBinding baseBinding;
        if (hasUv0 && TryFindMaterialTextureBinding(matConst, MATERIAL_TEXTURE_USAGE_BASE_COLOR, baseBinding))
        {
            baseColorLinear = matConst.baseColorFactor.rgb *
                SampleHlodBinding(baseBinding, input.Uv0, rawUvDx, rawUvDy, gradScale, float4(1.0f, 1.0f, 1.0f, 1.0f)).rgb;
        }
        else
        {
            baseColorLinear = matConst.baseColorFactor.rgb;
        }

        if (g_StaticHlod.UseBindlessOrm != 0u)
        {
            MaterialTextureBinding mrBinding;
            if (hasUv0 && TryFindMaterialTextureBinding(matConst, MATERIAL_TEXTURE_USAGE_METALLIC_ROUGHNESS, mrBinding))
            {
                const float2 mr = matConst.metallicRoughnessFactor *
                    SampleHlodBinding(mrBinding, input.Uv0, rawUvDx, rawUvDy, gradScale, float4(1.0f, 1.0f, 1.0f, 1.0f)).bg;
                metallic = saturate(mr.x);
                roughness = clamp(mr.y, 0.08f, 1.0f);
            }
            else if (matConst.TextureBindingCount == 0u)
            {
                metallic = saturate(matConst.metallicRoughnessFactor.x);
                roughness = clamp(matConst.metallicRoughnessFactor.y, 0.08f, 1.0f);
            }
        }
        else if (matConst.TextureBindingCount == 0u)
        {
            metallic = saturate(matConst.metallicRoughnessFactor.x);
            roughness = clamp(matConst.metallicRoughnessFactor.y, 0.08f, 1.0f);
        }
    }

    const float3 clusterTint = HashClusterTint(g_StaticHlod.ClusterId);
    if (g_StaticHlod.TintEnabled != 0u)
    {
        baseColorLinear = lerp(baseColorLinear, DecodeSrgbToLinear(clusterTint), 0.65f);
    }

    StaticHlodPsOutput output;
    const bool isGeomDebugView = (g_StaticHlod.ViewMode >= 1u && g_StaticHlod.ViewMode <= 6u);
    output.SceneColor = isGeomDebugView ? float4(clusterTint, 1.0f) : float4(0.0f, 0.0f, 0.0f, 1.0f);
    output.GBufferA = octN;
    output.GBufferB = float4(baseColorLinear, saturate(input.BakedAO));
    output.GBufferC = float4(saturate(metallic), clamp(roughness, 0.08f, 1.0f), octN);
    // Encode offline-baked Static HLOD sun visibility in GBufferLM.y with x=0 sentinel
    // so DeferredLighting never confuses it with a real VLM atlas UV (which always has x > 0)
    // and never pollutes GBufferB.a material AO.
    output.GBufferLM = float2(0.0f, 0.1f + 0.9f * saturate(input.BakedSunVis));
    return output;
}
