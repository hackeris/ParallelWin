// Each entry uses just one resource. The two dispatches use the same
// UAV so the second read depends on completion of the first write.
#define TEST_TYPE(T) \
    RWTexture2D<T> image_##T : register(u0); \
    [numthreads(1, 1, 1)] \
    void main_##T(uint3 id : SV_DispatchThreadID) { \
        T value = image_##T[id.xy]; \
        image_##T[id.xy] = value + value; \
    }
TEST_TYPE(float)
TEST_TYPE(float4)
TEST_TYPE(uint)
TEST_TYPE(uint4)
TEST_TYPE(int)
TEST_TYPE(int4)
