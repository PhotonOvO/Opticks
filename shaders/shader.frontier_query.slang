// F301 layout v1. Slang sm_6_6, DEMO_D3D12=1, one group per ray.
[[vk::binding(0, 0)]] RaytracingAccelerationStructure scene;
[[vk::binding(1, 0)]] RWStructuredBuffer<float4> hits;

[numthreads(1, 1, 1)]
[shader("compute")]
void frontierQueryMain(uint3 tid : SV_DispatchThreadID)
{
    RayDesc ray;
    ray.Origin = float3(tid.x == 1 ? 2.25 : tid.x == 2 ? 6.25 : 0.25, 0.25, -2);
    ray.Direction = float3(0, 0, 1);
    ray.TMin = 0.001;
    ray.TMax = 100;
    RayQuery<RAY_FLAG_FORCE_OPAQUE> q;
    q.TraceRayInline(scene, RAY_FLAG_NONE, tid.x == 3 ? 2 : 255, ray);
    while(q.Proceed()) {}
    float4 result = float4(-1, -1, -1, -1);
    float4 bary = 0;
    if(q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        result = float4(q.CommittedInstanceID(), q.CommittedPrimitiveIndex(), q.CommittedRayT(), 1);
        bary.xy = q.CommittedTriangleBarycentrics();
    }
    hits[2 * tid.x] = result;
    hits[2 * tid.x + 1] = bary;
}
