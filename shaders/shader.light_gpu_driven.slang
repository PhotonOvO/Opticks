#define GPU_DRIVEN_SPLIT_SUM_IBL 1
#include "shader.light.slang"

#ifdef MGIP_PANEL_COLOR
// Invert the physical image rotation at the three vertices. The interpolated
// UV remains in logical scene space for every final-color texture read.
[shader("vertex")]
VSOutput vertexPanelMain(uint index : SV_VertexID, uint turns : SV_StartInstanceLocation)
{
    VSOutput output = vertexMain(index);
    if (turns == 1u)
        output.uv = float2(output.uv.y, 1.0 - output.uv.x);
    else if (turns == 3u)
        output.uv = float2(1.0 - output.uv.y, output.uv.x);
    return output;
}
#endif
