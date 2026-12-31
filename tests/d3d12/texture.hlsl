struct VertexOutput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};
Texture2D<float4> image : register(t0);
SamplerState sampler0 : register(s0);
VertexOutput vs_main(float3 position : POSITION0, float2 uv : TEXCOORD0)
{
    VertexOutput output;
    output.position = float4(position, 1);
    output.uv = uv;
    return output;
}
float4 ps_main(VertexOutput input) : SV_Target0
{
    return image.Sample(sampler0, input.uv);
}
