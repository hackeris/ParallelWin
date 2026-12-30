struct VertexOutput {
    float4 position : SV_Position;
    float4 color : COLOR0;
};
VertexOutput vs_main(float3 position : POSITION0, float4 color : COLOR0)
{
    VertexOutput output;
    output.position = float4(position, 1);
    output.color = color;
    return output;
}
float4 ps_main(VertexOutput input) : SV_Target0
{
    return input.color;
}
