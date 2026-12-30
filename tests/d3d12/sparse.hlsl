// Sparse identifiers are independent of the physical descriptor heap.
ByteAddressBuffer data_in : register(t100100000, space3);
RWByteAddressBuffer data_out : register(u300000000, space7);
cbuffer Arguments : register(b1700000000) {
    // HLSL arrays are not legal in a root constant declaration.
    uint4 a, b, c, d, e, f;
};
[numthreads(8, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint x = id.x;
    uint k = x % 24;
    uint4 words = k < 4 ? a : k < 8 ? b : k < 12 ? c : k < 16 ? d : k < 20 ? e : f;
    uint v = k % 4 == 0 ? words.x : k % 4 == 1 ? words.y : k % 4 == 2 ? words.z : words.w;
    data_out.Store(4 * x, data_in.Load(4 * x) * 19u + x + v);
}
