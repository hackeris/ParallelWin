// These bindings share a number but refer to distinct registers per stage.
// The vertex shader needs a second row. A one-word PS root constant must
// never be treated as its matrix or as the opposite stage's CBV.
cbuffer Parameters : register(b0) {
    uint material;
    float4 coordinates;
};
Texture2D<float4> images[128] : register(t0);
SamplerState diffuse_sampler : register(s0);
SamplerState material_sampler : register(s1);

struct Vertex {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};
Vertex vs_main(uint index : SV_VertexID)
{
    Vertex output;
    float2 screen = float2((index << 1) & 2, index & 2);
    output.position = float4(screen * 2.0 - 1.0, 0.0, 1.0);
    output.uv = coordinates.xy;
    return output;
}
float4 ps_main(Vertex input) : SV_Target0
{
    float4 first = images[0].Sample(diffuse_sampler, input.uv);
    float4 last = images[material].Sample(material_sampler, input.uv);
    return float4(first.r, first.g, last.r, 1);
}
