ByteAddressBuffer data_in : register(t0);
RWByteAddressBuffer data_out : register(u0);
[numthreads(8, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint x = id.x;
    uint source = data_in.Load(4 * x);
    data_out.Store(4 * x, source * 19u + x + 0x40200000u);
}
