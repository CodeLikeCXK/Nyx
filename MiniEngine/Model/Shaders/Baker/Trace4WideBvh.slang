// SM 6.2 Compute 4-wide BVH ray traversal shader (micro-batched to stay under WDDM TDR).

struct Bvh4NodeGpu
{
    float ChildMinX[4];
    float ChildMinY[4];
    float ChildMinZ[4];
    float ChildMaxX[4];
    float ChildMaxY[4];
    float ChildMaxZ[4];
    uint ChildData[4];  // If top bit set: leaf -> (triStart << 4) | triCount; else child node index
    uint ChildCounts[4];
};

struct Bvh4TriangleGpu
{
    float V0[3];
    uint PrimitiveId;
    float E1[3];
    float AlbedoR;
    float E2[3];
    float AlbedoG;
    float Normal[3];
    float AlbedoB;
};

struct BakerRayGpu
{
    float Origin[3];
    float TMin;
    float Direction[3];
    float TMax;
};

struct BakerHitGpu
{
    float T;
    float BaryU;
    float BaryV;
    uint TriangleIndex;
};

struct Trace4WideBvhConstants
{
    uint RayOffset;
    uint RayCount;
    uint NodeCount;
    uint TriangleCount;
};

ConstantBuffer<Trace4WideBvhConstants> g_TraceConstants;
StructuredBuffer<Bvh4NodeGpu> g_Bvh4Nodes;
StructuredBuffer<Bvh4TriangleGpu> g_Bvh4Triangles;
StructuredBuffer<BakerRayGpu> g_RayQueue;
RWStructuredBuffer<BakerHitGpu> g_HitQueue;

bool IntersectAabbSlab(
    float3 origin,
    float3 invDir,
    float tMin,
    float tMax,
    float3 bmin,
    float3 bmax,
    out float outTNear)
{
    float3 t0 = (bmin - origin) * invDir;
    float3 t1 = (bmax - origin) * invDir;
    float3 tmin3 = min(t0, t1);
    float3 tmax3 = max(t0, t1);
    float tEnter = max(tMin, max(tmin3.x, max(tmin3.y, tmin3.z)));
    float tExit = min(tMax, min(tmax3.x, min(tmax3.y, tmax3.z)));
    outTNear = tEnter;
    return tEnter <= tExit;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void computeMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint localIdx = dispatchThreadId.x;
    if (localIdx >= g_TraceConstants.RayCount)
        return;

    const uint rayIdx = g_TraceConstants.RayOffset + localIdx;
    const BakerRayGpu ray = g_RayQueue[rayIdx];
    const float3 origin = float3(ray.Origin[0], ray.Origin[1], ray.Origin[2]);
    const float3 dir = float3(ray.Direction[0], ray.Direction[1], ray.Direction[2]);
    const float3 safeDir = float3(
        abs(dir.x) > 1e-8f ? dir.x : (dir.x >= 0.0f ? 1e-8f : -1e-8f),
        abs(dir.y) > 1e-8f ? dir.y : (dir.y >= 0.0f ? 1e-8f : -1e-8f),
        abs(dir.z) > 1e-8f ? dir.z : (dir.z >= 0.0f ? 1e-8f : -1e-8f));
    const float3 invDir = 1.0f / safeDir;

    BakerHitGpu bestHit;
    bestHit.T = -1.0f;
    bestHit.BaryU = 0.0f;
    bestHit.BaryV = 0.0f;
    bestHit.TriangleIndex = 0xFFFFFFFFu;

    if (g_TraceConstants.NodeCount == 0u)
    {
        g_HitQueue[rayIdx] = bestHit;
        return;
    }

    float bestT = ray.TMax;
    uint stack[64];
    uint sp = 0u;
    stack[sp++] = 0u;

    for (uint iter = 0u; iter < 512u && sp > 0u; ++iter)
    {
        const uint nodeIdx = stack[--sp];
        if (nodeIdx >= g_TraceConstants.NodeCount)
            continue;

        const Bvh4NodeGpu node = g_Bvh4Nodes[nodeIdx];
        for (uint c = 0u; c < 4u; ++c)
        {
            const uint childData = node.ChildData[c];
            if (childData == 0xFFFFFFFFu)
                continue;

            const float3 bmin = float3(node.ChildMinX[c], node.ChildMinY[c], node.ChildMinZ[c]);
            const float3 bmax = float3(node.ChildMaxX[c], node.ChildMaxY[c], node.ChildMaxZ[c]);
            float tNear = 0.0f;
            if (!IntersectAabbSlab(origin, invDir, ray.TMin, bestT, bmin, bmax, tNear))
                continue;

            const uint count = node.ChildCounts[c];
            if (count > 0u)
            {
                const uint triEnd = min(childData + count, g_TraceConstants.TriangleCount);
                for (uint ti = childData; ti < triEnd; ++ti)
                {
                    const Bvh4TriangleGpu tri = g_Bvh4Triangles[ti];
                    const float3 v0 = float3(tri.V0[0], tri.V0[1], tri.V0[2]);
                    const float3 e1 = float3(tri.E1[0], tri.E1[1], tri.E1[2]);
                    const float3 e2 = float3(tri.E2[0], tri.E2[1], tri.E2[2]);
                    const float3 pvec = cross(dir, e2);
                    const float det = dot(e1, pvec);
                    if (abs(det) < 1e-7f)
                        continue;

                    const float invDet = 1.0f / det;
                    const float3 tvec = origin - v0;
                    const float u = dot(tvec, pvec) * invDet;
                    if (u < 0.0f || u > 1.0f)
                        continue;

                    const float3 qvec = cross(tvec, e1);
                    const float v = dot(dir, qvec) * invDet;
                    if (v < 0.0f || u + v > 1.0f)
                        continue;

                    const float tHit = dot(e2, qvec) * invDet;
                    if (tHit >= ray.TMin && tHit < bestT)
                    {
                        bestT = tHit;
                        bestHit.T = tHit;
                        bestHit.BaryU = u;
                        bestHit.BaryV = v;
                        bestHit.TriangleIndex = tri.PrimitiveId;
                    }
                }
            }
            else if (sp < 64u)
            {
                stack[sp++] = childData;
            }
        }
    }

    g_HitQueue[rayIdx] = bestHit;
}

