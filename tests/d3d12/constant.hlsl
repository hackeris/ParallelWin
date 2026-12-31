cbuffer Frame : register(b0) {
    float4 offset;
    float4 tint;
};
struct VertexOutput {
    float4 position : SV_Position;
    float4 color : COLOR0;
};
VertexOutput vs_main(float3 position : POSITION0, float4 color : COLOR0)
{
    VertexOutput output;
    output.position = float4(position, 1) + offset;
    output.color = color * tint;
    return output;
}
float4 ps_main(VertexOutput input) : SV_Target0
{
    return input.color;
}
