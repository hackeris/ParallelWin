#pragma once
#include <array>
#include <cassert>
#include <cerrno>
#include <cstdint>

// X11 window IDs stand in for XComponent surface IDs. Only the CPU fallback
// handles synthetic NativeBuffers. The accelerated path uses Mesa EGL/GLES.
struct NativeWindow {};
using OHNativeWindow = NativeWindow;
struct Region {};
enum { SET_BUFFER_GEOMETRY = 2, SET_FORMAT, SET_USAGE, SET_TIMEOUT };
enum {
    NATIVEBUFFER_PIXEL_FMT_BGRA_8888 = 4,
    NATIVEBUFFER_PIXEL_FMT_RGBA_8888 = 3,
    OH_SCALING_MODE_SCALE_TO_WINDOW_V2 = 1
};
enum {
    NATIVEBUFFER_USAGE_CPU_WRITE = 2,
    NATIVEBUFFER_USAGE_MEM_DMA = 8,
    NATIVEBUFFER_USAGE_MEM_MMZ_CACHE = 32,
    NATIVEBUFFER_USAGE_HW_RENDER = 256,
    NATIVEBUFFER_USAGE_HW_TEXTURE = 512,
    NATIVEBUFFER_USAGE_CPU_READ_OFTEN = 65536
};
namespace test {
constexpr int w = 391, h = 281, stride = 400;
int windows = 0, requests = 0, aborts = 0, flushes = 0, maps = 0, unmaps = 0, references = 0, unreferences = 0;
bool fail_config = false, fail_size = false;
std::array<uint32_t, w * h> expected{};
} // namespace test
struct BufferHandle {
    int fd = 7, width = test::w, height = test::h, stride = test::stride * 4, size = test::h * test::stride * 4;
    int format = NATIVEBUFFER_PIXEL_FMT_BGRA_8888;
    uint64_t usage = NATIVEBUFFER_USAGE_CPU_WRITE | NATIVEBUFFER_USAGE_MEM_DMA;
    void *virAddr = nullptr;
};
struct OH_NativeBuffer {
    BufferHandle handle;
    uint32_t id = 0;
    bool requested = false, retained = false;
    std::array<uint32_t, test::stride * test::h> pixels{};
};
using OHNativeWindowBuffer = OH_NativeBuffer;
namespace test {
std::array<OH_NativeBuffer, 3> buffers{};
}
int OH_NativeWindow_CreateNativeWindowFromSurfaceId(uint64_t id, OHNativeWindow **out) {
    assert(id && !test::windows);
    ++test::windows;
    *out = reinterpret_cast<NativeWindow *>(id);
    return 0;
}
void OH_NativeWindow_DestroyNativeWindow(OHNativeWindow *) {
    assert(test::windows == 1);
    for (const auto &buffer : test::buffers)
        assert(!buffer.requested && !buffer.retained);
    --test::windows;
}
int OH_NativeWindow_NativeWindowHandleOpt(OHNativeWindow *, int op, ...) {
    if (test::fail_size && op == SET_BUFFER_GEOMETRY) {
        test::fail_size = false;
        return -EINVAL;
    }
    if (test::fail_config && op == SET_FORMAT) {
        test::fail_config = false;
        return -EINVAL;
    }
    return 0;
}
int OH_NativeWindow_NativeWindowSetScalingModeV2(OHNativeWindow *, int) { return 0; }
int OH_NativeWindow_NativeWindowRequestBuffer(OHNativeWindow *, OHNativeWindowBuffer **out, int *fence) {
    auto &slot = test::buffers[test::requests++ % 3];
    assert(!slot.requested);
    slot.requested = true;
    *out = &slot;
    *fence = -1;
    return 0;
}
int OH_NativeWindow_NativeWindowAbortBuffer(OHNativeWindow *, OHNativeWindowBuffer *b) {
    assert(b->requested);
    b->requested = false;
    ++test::aborts;
    return 0;
}
int OH_NativeWindow_NativeWindowFlushBuffer(OHNativeWindow *, OHNativeWindowBuffer *b, int fd, Region) {
    using namespace test;
    assert(fd == -1 && b->requested);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++)
            assert(b->pixels[y * stride + x] == expected[y * w + x]);
        for (int x = w; x < stride; x++)
            assert(!b->pixels[y * stride + x]);
    }
    b->requested = false;
    ++flushes;
    return 0;
}
int OH_NativeBuffer_FromNativeWindowBuffer(OHNativeWindowBuffer *b, OH_NativeBuffer **out) {
    assert(b->requested);
    *out = b;
    return 0;
}
BufferHandle *OH_NativeWindow_GetBufferHandleFromNative(OHNativeWindowBuffer *b) {
    assert(b->requested);
    return &b->handle;
}
int OH_NativeBuffer_Reference(OH_NativeBuffer *b) {
    assert(b->requested && !b->retained);
    b->retained = true;
    ++test::references;
    return 0;
}
int OH_NativeBuffer_Unreference(OH_NativeBuffer *b) {
    assert(b->retained && !b->handle.virAddr);
    b->retained = false;
    ++test::unreferences;
    return 0;
}
int OH_NativeBuffer_Map(OH_NativeBuffer *b, void **out) {
    assert(b->requested && !b->handle.virAddr);
    *out = b->handle.virAddr = b->pixels.data();
    ++test::maps;
    return 0;
}
int OH_NativeBuffer_Unmap(OH_NativeBuffer *b) {
    assert((b->requested || b->retained) && b->handle.virAddr);
    b->handle.virAddr = nullptr;
    ++test::unmaps;
    return 0;
}
uint32_t OH_NativeBuffer_GetSeqNum(OH_NativeBuffer *b) { return b->id; }
