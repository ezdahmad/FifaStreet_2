// iryoku/smaa 71c806a, High preset. See smaa/LICENSE.txt.
#include "smaa/AreaTex.h"
#include "smaa/SearchTex.h"

static const char kSmaa[] = R"(
#define SMAA_HLSL_4
#define SMAA_PRESET_HIGH
cbuffer Params : register(b1) { float4 SMAA_RT_METRICS; };
)"
#include "smaa/SMAA.inc"
R"(
Texture2D source : register(t0);
Texture2D secondTex : register(t1);
Texture2D searchMap : register(t2);
struct Vertex { float4 p : SV_Position; float2 uv : TEXCOORD0; };
Vertex vs(uint id : SV_VertexID) {
    Vertex v;
    v.uv = float2((id << 1) & 2, id & 2);
    v.p = float4(v.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return v;
}
float2 edgesPS(Vertex v) : SV_Target {
    float4 offsets[3];
    SMAAEdgeDetectionVS(v.uv, offsets);
    return SMAAColorEdgeDetectionPS(v.uv, offsets, source);
}
float4 weightsPS(Vertex v) : SV_Target {
    float2 pixel;
    float4 offsets[3];
    SMAABlendingWeightCalculationVS(v.uv, pixel, offsets);
    return SMAABlendingWeightCalculationPS(v.uv, pixel, offsets, source, secondTex, searchMap, 0);
}
float4 blendPS(Vertex v) : SV_Target {
    float4 offset;
    SMAANeighborhoodBlendingVS(v.uv, offset);
    return SMAANeighborhoodBlendingPS(v.uv, offset, source, secondTex);
}
)";
