Texture2D<float4> first_image : register(t0);
Texture2D<float4> second_image : register(t1);
SamplerState first_sampler : register(s0);
SamplerState second_sampler : register(s1);
cbuffer VertexData : register(b0) { float4 coordinates; }

struct Vertex {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};
Vertex vs_main(uint index : SV_VertexID)
{
    Vertex output;
    float2 screen = float2((index << 1) & 2, index & 2);
    output.position = float4(screen * 2.0 - 1.0, 0.0, 1.0);
    output.uv = float2(0.375, 0.5);
    return output;
}
Vertex vs_constant(uint index : SV_VertexID)
{
    Vertex output = vs_main(index);
    output.uv = coordinates.xy;
    return output;
}
float4 ps_main(Vertex input) : SV_Target0
{
    float4 first = first_image.Sample(first_sampler, input.uv);
    float4 second = second_image.Sample(second_sampler, input.uv);
    return float4(first.r, first.g, second.r, 1);
}
