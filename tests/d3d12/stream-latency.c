/* Repeat the same streaming uploads on each application-local DLL. The
 * first two sizes match a full 629 x 424 BGRA8 frame with D3D12 pitch
 * and a streaming vertex buffer. The third crosses the staging boundary.
 * All sampled transfers are checked by a GPU copy to an independent heap. */
#define COBJMACROS
#define WIDL_C_INLINE_WRAPPERS
#include <windows.h>
#include <initguid.h>
#include <d3d12.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#define CHECK(call)                                                                                            \
    do {                                                                                                       \
        HRESULT hr = (call);                                                                                   \
        if (FAILED(hr)) {                                                                                      \
            printf("FAIL line=%d hr=%08lx call=%s\n", __LINE__, (unsigned long)hr, #call);                     \
            return 2;                                                                                          \
        }                                                                                                      \
    } while (0)
typedef HRESULT(WINAPI *create_fn)(IUnknown *, D3D_FEATURE_LEVEL, REFIID, void **);
enum { WARM = 4, SAMPLES = 32 };
static LONGLONG ticks(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
static int cmp(const void *a, const void *b) {
    const LONGLONG x = *(const LONGLONG *)a, y = *(const LONGLONG *)b;
    return (x > y) - (x < y);
}
static int run(ID3D12Device *dev, ID3D12CommandQueue *queue, unsigned size, LONGLONG frequency) {
    ID3D12Resource *source = NULL, *destination = NULL;
    ID3D12Fence *fence = NULL;
    ID3D12CommandAllocator *allocator = NULL;
    ID3D12GraphicsCommandList *list = NULL;
    D3D12_RESOURCE_DESC desc = {.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                .Width = size,
                                .Height = 1,
                                .DepthOrArraySize = 1,
                                .MipLevels = 1,
                                .SampleDesc = {1, 0},
                                .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    D3D12_HEAP_PROPERTIES heap = {.Type = D3D12_HEAP_TYPE_UPLOAD, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    CHECK(ID3D12Device_CreateCommittedResource(dev, &heap, 0, &desc, D3D12_RESOURCE_STATE_GENERIC_READ, NULL,
                                               &IID_ID3D12Resource, (void **)&source));
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    CHECK(ID3D12Device_CreateCommittedResource(dev, &heap, 0, &desc, D3D12_RESOURCE_STATE_COPY_DEST, NULL,
                                               &IID_ID3D12Resource, (void **)&destination));
    CHECK(ID3D12Device_CreateCommandAllocator(dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator,
                                              (void **)&allocator));
    CHECK(ID3D12Device_CreateCommandList(dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, NULL,
                                         &IID_ID3D12GraphicsCommandList, (void **)&list));
    ID3D12GraphicsCommandList_CopyBufferRegion(list, destination, 0, source, 0, size);
    CHECK(ID3D12GraphicsCommandList_Close(list));
    CHECK(ID3D12Device_CreateFence(dev, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&fence));
    uint8_t *pattern = malloc(size);
    if (!pattern)
        return 2;
    for (unsigned i = 0; i < size; ++i)
        pattern[i] = (uint8_t)(i * 113u ^ (i >> 9));
    LONGLONG submit[SAMPLES], total[SAMPLES], completed[SAMPLES];
    D3D12_RANGE none = {0, 0};
    for (unsigned frame = 0; frame < WARM + SAMPLES; ++frame) {
        /* Guard against replay of stale payloads, including the tail. */
        for (unsigned i = 0; i < size; i += 4096)
            pattern[i] = (uint8_t)(frame ^ (i >> 12));
        pattern[size - 1] = (uint8_t)frame;
        void *p = NULL;
        CHECK(ID3D12Resource_Map(source, 0, &none, &p));
        LONGLONG before = ticks();
        memcpy(p, pattern, size);
        LONGLONG written = ticks();
        ID3D12Resource_Unmap(source, 0, NULL);
        /* A driver may defer the upload until the queue consumes it.
         * Compare the same interval regardless of the publication point. */
        ID3D12CommandList *command = (ID3D12CommandList *)list;
        ID3D12CommandQueue_ExecuteCommandLists(queue, 1, &command);
        LONGLONG after = ticks();
        CHECK(ID3D12Device_GetDeviceRemovedReason(dev));
        CHECK(ID3D12CommandQueue_Signal(queue, fence, frame + 1));
        CHECK(ID3D12Fence_SetEventOnCompletion(fence, frame + 1, NULL));
        if (frame >= WARM) {
            completed[frame - WARM] = (ticks() - before) * 1000000 / frequency;
            total[frame - WARM] = (after - before) * 1000000 / frequency;
            submit[frame - WARM] = (after - written) * 1000000 / frequency;
        }
        D3D12_RANGE range = {frame + 1 == WARM + SAMPLES ? 0 : size - 1, size};
        CHECK(ID3D12Resource_Map(destination, 0, &range, &p));
        if (memcmp((const uint8_t *)p + range.Begin, pattern + range.Begin, size - range.Begin)) {
            printf("FAIL data frame=%u bytes=%u\n", frame, size);
            return 2;
        }
        ID3D12Resource_Unmap(destination, 0, &none);
    }
    free(pattern);
    qsort(total, SAMPLES, sizeof(*total), cmp);
    qsort(submit, SAMPLES, sizeof(*submit), cmp);
    qsort(completed, SAMPLES, sizeof(*completed), cmp);
    printf("stream bytes=%u n=%u write_submit_median_us=%lld submit_median_us=%lld submit_p95_us=%lld "
           "write_fence_median_us=%lld write_fence_p95_us=%lld errors=0\n",
           size, SAMPLES, total[SAMPLES / 2], submit[SAMPLES / 2], submit[(SAMPLES * 95 - 1) / 100],
           completed[SAMPLES / 2], completed[(SAMPLES * 95 - 1) / 100]);
    ID3D12Fence_Release(fence);
    ID3D12GraphicsCommandList_Release(list);
    ID3D12CommandAllocator_Release(allocator);
    ID3D12Resource_Release(source);
    ID3D12Resource_Release(destination);
    return 0;
}
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    LARGE_INTEGER frequency;
    HMODULE lib = LoadLibraryW(L".\\d3d12.dll");
    if (!lib || !QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0)
        return 2;
    create_fn create = (create_fn)(void *)GetProcAddress(lib, "D3D12CreateDevice");
    if (!create || !GetProcAddress(lib, "ParallelWinD3D12ObjectV1"))
        return 2;
    ID3D12Device *dev = NULL;
    ID3D12CommandQueue *queue = NULL;
    D3D12_COMMAND_QUEUE_DESC desc = {.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
    CHECK(create(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&dev));
    CHECK(ID3D12Device_CreateCommandQueue(dev, &desc, &IID_ID3D12CommandQueue, (void **)&queue));
    if (run(dev, queue, 65536, frequency.QuadPart) ||
        run(dev, queue, 423 * 2560 + 629 * 4, frequency.QuadPart) ||
        run(dev, queue, (2u << 20) + 937, frequency.QuadPart))
        return 2;
    ID3D12CommandQueue_Release(queue);
    ULONG refs = ID3D12Device_Release(dev);
    printf("D3D12_STREAM_%s device_refs=%lu\n", refs ? "FAIL" : "OK", refs);
    return refs ? 2 : 0;
}
