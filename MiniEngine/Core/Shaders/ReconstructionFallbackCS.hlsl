Texture2D<float4> InputColor : register(t0);
RWTexture2D<float4> OutputColor : register(u0);
SamplerState LinearClamp : register(s0);

static float LumaRec709(float3 c)
{
    return dot(c, float3(0.299f, 0.587f, 0.114f));
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint outW, outH;
    OutputColor.GetDimensions(outW, outH);
    if (any(id.xy >= uint2(outW, outH)))
        return;

    uint srcW, srcH;
    InputColor.GetDimensions(srcW, srcH);
    const float2 invSrc = 1.0f / max(float2(srcW, srcH), float2(1.0f, 1.0f));
    const float2 uv = (id.xy + 0.5f) / float2(outW, outH);

    const float4 c = InputColor.SampleLevel(LinearClamp, uv, 0);
    const float3 n = InputColor.SampleLevel(LinearClamp, uv + float2( 0.0f, -invSrc.y), 0).rgb;
    const float3 s = InputColor.SampleLevel(LinearClamp, uv + float2( 0.0f,  invSrc.y), 0).rgb;
    const float3 w = InputColor.SampleLevel(LinearClamp, uv + float2(-invSrc.x,  0.0f), 0).rgb;
    const float3 e = InputColor.SampleLevel(LinearClamp, uv + float2( invSrc.x,  0.0f), 0).rgb;

    const float lC = LumaRec709(c.rgb);
    const float lN = LumaRec709(n);
    const float lS = LumaRec709(s);
    const float lW = LumaRec709(w);
    const float lE = LumaRec709(e);

    const float3 min4 = min(min(n, s), min(w, e));
    const float3 max4 = max(max(n, s), max(w, e));
    const float minL = min(lC, min(min(lN, lS), min(lW, lE)));
    const float maxL = max(lC, max(max(lN, lS), max(lW, lE)));

    // Single-pass FSR1-style RCAS weight with anti-ringing clamp.
    const float hitMin = minL / max(4.0f * maxL, 1e-5f);
    const float hitMax = (1.0f - maxL) / max(4.0f * minL - 4.0f, -1e-5f);
    const float lobe = max(-hitMin, min(hitMax, 0.0f));
    const float sharpness = 0.25f;
    const float weight = clamp(lobe * sharpness, -0.18f, 0.0f);

    float3 sharpened = (c.rgb + weight * (n + s + w + e)) / (1.0f + 4.0f * weight);
    sharpened = clamp(sharpened, min(c.rgb, min4), max(c.rgb, max4));
    sharpened = max(sharpened, float3(0.0f, 0.0f, 0.0f));

    OutputColor[id.xy] = float4(sharpened, c.a);
}
