ByteAddressBuffer data_in : register(t0);
RWByteAddressBuffer data_out : register(u0);

[numthreads(8, 1, 1)]
void wave_main(uint3 id : SV_DispatchThreadID)
{
    data_out.Store(id.x * 4, WaveActiveSum(data_in.Load(id.x * 4)));
}

[numthreads(8, 1, 1)]
void int64_main(uint3 id : SV_DispatchThreadID)
{
    uint64_t x = data_in.Load(id.x * 4);
    data_out.Store(id.x * 4, (uint)((x * x) >> 32));
}
