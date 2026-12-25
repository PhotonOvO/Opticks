[shader("vertex")]
float4 readbackVertex(uint index : SV_VertexID) : SV_Position
{
    // A single triangle covers the entire viewport.
    return float4(index == 1 ? 3.0 : -1.0, index == 2 ? 3.0 : -1.0, 0.0, 1.0);
}

[shader("fragment")]
float4 readbackFragment() : SV_Target0
{
    return float4(0.0, 1.0, 0.0, 1.0);
}
