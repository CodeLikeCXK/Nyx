StructuredBuffer<float> g_Sh9ProbeGrid;

struct ProbeSphereDebugConstants
{
    float4x4 ViewProjMatrix;
    uint ProbeCount;
    float SphereRadius;
    uint2 _Pad;
};

ConstantBuffer<ProbeSphereDebugConstants> g_ProbeSphereDebug;

struct ProbeSphereVsOutput
{
    float4 Position : SV_POSITION;
    float3 WorldNormal : TEXCOORD0;
    nointerpolation uint ProbeIndex : TEXCOORD1;
};

float3 ComputeSpherePoint(uint slice, uint stack)
{
    const float kPi = 3.14159265359f;
    const float kSlices = 12.0f;
    const float kStacks = 6.0f;
    const float theta = (float(slice) / kSlices) * (2.0f * kPi);
    const float phi = (float(stack) / kStacks) * kPi;
    const float sinPhi = sin(phi);
    return float3(sinPhi * cos(theta), cos(phi), sinPhi * sin(theta));
}

[shader("vertex")]
ProbeSphereVsOutput vertexMain(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    ProbeSphereVsOutput output;
    output.Position = float4(0.0f, 0.0f, 0.0f, 0.0f);
    output.WorldNormal = float3(0.0f, 1.0f, 0.0f);
    output.ProbeIndex = instanceId;

    if (instanceId >= g_ProbeSphereDebug.ProbeCount)
        return output;

    const uint quadIdx = vertexId / 6u;
    const uint corner = vertexId % 6u;
    const uint slice = quadIdx % 12u;
    const uint stack = quadIdx / 12u;
    if (stack >= 6u)
        return output;

    uint sOff = 0u;
    uint tOff = 0u;
    if (corner == 1u) { sOff = 1u; tOff = 0u; }
    else if (corner == 2u) { sOff = 1u; tOff = 1u; }
    else if (corner == 3u) { sOff = 0u; tOff = 0u; }
    else if (corner == 4u) { sOff = 1u; tOff = 1u; }
    else if (corner == 5u) { sOff = 0u; tOff = 1u; }

    const float3 sphereN = ComputeSpherePoint(slice + sOff, stack + tOff);
    const uint base = instanceId * 32u;
    const float validity = g_Sh9ProbeGrid[base + 3u];
    if (validity <= 0.01f)
    {
        output.Position = float4(2.0f, 2.0f, 2.0f, 1.0f);
        return output;
    }
    const float3 center = float3(
        g_Sh9ProbeGrid[base + 0u],
        g_Sh9ProbeGrid[base + 1u],
        g_Sh9ProbeGrid[base + 2u]);
    const float radius = max(g_ProbeSphereDebug.SphereRadius, 0.12f);
    const float3 worldPos = center + sphereN * radius;

    output.Position = mul(g_ProbeSphereDebug.ViewProjMatrix, float4(worldPos, 1.0f));
    output.WorldNormal = sphereN;
    output.ProbeIndex = instanceId;
    return output;
}

float3 EvaluateSh9IrradianceOverPi(uint probeIdx, float3 n)
{
    const uint base = probeIdx * 32u;
    const float x = n.x;
    const float y = n.y;
    const float z = n.z;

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

[shader("pixel")]
float4 pixelMain(ProbeSphereVsOutput input) : SV_TARGET0
{
    const uint base = input.ProbeIndex * 32u;
    const float validity = g_Sh9ProbeGrid[base + 3u];
    if (validity <= 0.01f)
        return float4(1.0f, 0.0f, 1.0f, 1.0f);
    const float3 n = normalize(input.WorldNormal);
    return float4(EvaluateSh9IrradianceOverPi(input.ProbeIndex, n) * 0.45f, 1.0f);
}
