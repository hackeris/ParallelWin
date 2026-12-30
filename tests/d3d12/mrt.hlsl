float4 vs_main(uint id : SV_VertexID) : SV_Position
{
    float2 screen = float2((id << 1) & 2, id & 2);
    return float4(screen * 2 - 1, 0.5, 1);
}

struct Outputs {
    float4 albedo : SV_Target0;
    float4 emissive : SV_Target1;
};

Outputs ps_main()
{
    Outputs result;
    result.albedo = float4(1, 1, 0, 85.0 / 255.0);
    result.emissive = float4(1, 0, 1, 170.0 / 255.0);
    return result;
}
