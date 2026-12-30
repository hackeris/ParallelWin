cbuffer Transform : register(b0)
{
    uint4 values[16];
};
RWByteAddressBuffer data_out : register(u0);
[numthreads(8, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint x = id.x;
    uint source = values[x / 4][x % 4];
    data_out.Store(4 * x, source * 19u + x + 0x40200000u);
}
