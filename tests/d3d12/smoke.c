/* Consumer of public D3D12 interfaces. No wire headers or private DLL exports. */
#define COBJMACROS
#define WIDL_C_INLINE_WRAPPERS
#include <windows.h>
#include <initguid.h>
#include <d3d12.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <wchar.h>
typedef HRESULT(WINAPI *create_fn)(IUnknown *, D3D_FEATURE_LEVEL, REFIID, void **);
static FILE *logfile;
#define TRACE(...)                                                                                             \
    do {                                                                                                       \
        fprintf(logfile, __VA_ARGS__);                                                                         \
        fputc('\n', logfile);                                                                                  \
        fflush(logfile);                                                                                       \
    } while (0)
#define OK(expr)                                                                                               \
    do {                                                                                                       \
        HRESULT result_ = (expr);                                                                              \
        if (FAILED(result_)) {                                                                                 \
            TRACE("FAIL line=%u hr=%08x last=%08lx call=%s", __LINE__, (unsigned)result_, GetLastError(),      \
                  #expr);                                                                                      \
            return 2;                                                                                          \
        }                                                                                                      \
    } while (0)
#ifdef TEST_PIPELINES
#include "interface-test.inc"
#include "format-test.inc"
#include "allocation-test.inc"
#include "query-test.inc"
#include "indirect-test.inc"
static int test_buffers;
#include "pipeline-test.inc"
#include "texture-test.inc"
#include "root-test.inc"
#include "constant-test.inc"
#include "index-test.inc"
#include "region-test.inc"
#include "storage-test.inc"
#include "block-test.inc"
#include "geometry-test.inc"
#include "copy-test.inc"
#include "placed-test.inc"
#include "pair-test.inc"
#include "pitch-test.inc"
#include "depth-test.inc"
#include "blend-test.inc"
#include "mrt-test.inc"
#include "bundle-test.inc"
#include "shadow-test.inc"
#include "vertex-test.inc"
#endif
static int exercise(create_fn create) {
    ID3D12Device *dev = NULL;
    ID3D12CommandQueue *queue = NULL;
    ID3D12CommandAllocator *allocator = NULL;
    ID3D12GraphicsCommandList *list = NULL;
    ID3D12Fence *fence = NULL;
    ID3D12DescriptorHeap *heap = NULL;
    TRACE("D3D12CreateDevice FL11_0 start");
    ULONGLONG t = GetTickCount64();
    OK(create(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&dev));
    TRACE("device nodes=%u create_ms=%llu", ID3D12Device_GetNodeCount(dev),
          (unsigned long long)(GetTickCount64() - t));
    if (create(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, NULL) != S_FALSE) {
        TRACE("FAIL support query");
        return 2;
    }
    D3D12_COMMAND_QUEUE_DESC q = {.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
    OK(ID3D12Device_CreateCommandQueue(dev, &q, &IID_ID3D12CommandQueue, (void **)&queue));
    OK(ID3D12Device_CreateCommandAllocator(dev, q.Type, &IID_ID3D12CommandAllocator, (void **)&allocator));
    OK(ID3D12Device_CreateCommandList(dev, 0, q.Type, allocator, NULL, &IID_ID3D12GraphicsCommandList,
                                      (void **)&list));
    OK(ID3D12Device_CreateFence(dev, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&fence));
#ifdef TEST_PIPELINES
    if (interface_test(create, dev, queue, list) || capability_test(dev) || format_test(dev) || allocation_test(dev))
        return 2;
#endif
    D3D12_DESCRIPTOR_HEAP_DESC hd = {.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1};
    OK(ID3D12Device_CreateDescriptorHeap(dev, &hd, &IID_ID3D12DescriptorHeap, (void **)&heap));
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(heap);
    if (!rtv.ptr) {
        TRACE("FAIL RTV");
        return 2;
    }
    ID3D12GraphicsCommandList *duplicate = NULL;
    HRESULT busy = ID3D12Device_CreateCommandList(dev, 0, q.Type, allocator, NULL,
                                                  &IID_ID3D12GraphicsCommandList, (void **)&duplicate);
    if (busy != E_INVALIDARG || duplicate || ID3D12CommandAllocator_Reset(allocator) != E_FAIL) {
        TRACE("FAIL allocator accepted concurrent recording");
        return 2;
    }
    TRACE("queue allocator list fence RTV ready");
    unsigned total_bad = 0, total_pixels = 0;
    for (unsigned frame = 0; frame < 3; ++frame) {
        unsigned width = frame == 0   ? 37
                         : frame == 1 ? 64
                                      : 65,
                 height = frame == 0   ? 23
                          : frame == 1 ? 32
                                       : 33;
        ULONGLONG begin = GetTickCount64();
        if (frame) {
            OK(ID3D12CommandAllocator_Reset(allocator));
            OK(ID3D12GraphicsCommandList_Reset(list, allocator, NULL));
        }
        ID3D12Resource *image = NULL, *dest = NULL;
        D3D12_HEAP_PROPERTIES hp = {
            .Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
        D3D12_RESOURCE_DESC desc = {.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                    .Width = width,
                                    .Height = height,
                                    .DepthOrArraySize = 1,
                                    .MipLevels = 1,
                                    .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
                                    .SampleDesc = {1, 0},
                                    .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
                                    .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
        OK(ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &desc,
                                                D3D12_RESOURCE_STATE_RENDER_TARGET, NULL, &IID_ID3D12Resource,
                                                (void **)&image));
        ID3D12Device_CreateRenderTargetView(dev, image, NULL, rtv);
        D3D12_TEXTURE_COPY_LOCATION dst = {.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
        UINT64 bytes = 0, row_size = 0;
        UINT rows = 0;
        ID3D12Device_GetCopyableFootprints(dev, &desc, 0, 1, 0, &dst.PlacedFootprint, &rows, &row_size, &bytes);
        const UINT pitch = dst.PlacedFootprint.Footprint.RowPitch;
        if (rows != height || row_size != width * 4 || pitch < row_size || (pitch & 255) ||
            bytes < (uint64_t)(height - 1) * pitch + row_size || bytes > 1u << 20) {
            TRACE("FAIL footprint rows=%u row_size=%llu bytes=%llu", rows, (unsigned long long)row_size,
                  (unsigned long long)bytes);
            return 2;
        }
        D3D12_RESOURCE_DESC buf = {.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                   .Width = bytes,
                                   .Height = 1,
                                   .DepthOrArraySize = 1,
                                   .MipLevels = 1,
                                   .SampleDesc = {1, 0},
                                   .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
        hp.Type = D3D12_HEAP_TYPE_READBACK;
        OK(ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &buf,
                                                D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                                (void **)&dest));
        dst.pResource = dest;
        const float rgba[] = {(float)(frame == 1), (float)(frame != 1), (float)(frame != 0), 1};
        uint32_t expected = frame == 0 ? 0xff00ff00u : frame == 1 ? 0xffff00ffu : 0xffffff00u;
        ID3D12GraphicsCommandList_ClearRenderTargetView(list, rtv, rgba, 0, NULL);
        D3D12_RESOURCE_BARRIER b = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                    .Transition = {.pResource = image,
                                                   .Subresource = 0,
                                                   .StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET,
                                                   .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
        ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &b);
        D3D12_TEXTURE_COPY_LOCATION src = {
            .pResource = image, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
        ID3D12GraphicsCommandList_CopyTextureRegion(list, &dst, 0, 0, 0, &src, NULL);
        OK(ID3D12GraphicsCommandList_Close(list));
        ID3D12CommandList *cmd = (ID3D12CommandList *)list;
        ID3D12CommandQueue_ExecuteCommandLists(queue, 1, &cmd);
        OK(ID3D12CommandQueue_Signal(queue, fence, frame + 1));
        ULONGLONG deadline = GetTickCount64() + 5000;
        UINT64 completed;
        while ((completed = ID3D12Fence_GetCompletedValue(fence)) < frame + 1 && GetTickCount64() < deadline)
            Sleep(1);
        if (completed != frame + 1) {
            TRACE("FAIL fence=%llu", (unsigned long long)completed);
            return 2;
        }
        D3D12_RANGE r = {0, (SIZE_T)bytes};
        unsigned char *data = NULL;
        OK(ID3D12Resource_Map(dest, 0, &r, (void **)&data));
        unsigned errors = 0;
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < width; ++x) {
                uint32_t pixel;
                memcpy(&pixel, data + y * pitch + x * 4, 4);
                errors += pixel != expected;
            }
        TRACE("frame=%u size=%ux%u pitch=%u bytes=%llu first=%08x expected=%08x errors=%u fence=%llu ms=%llu",
              frame, width, height, pitch, (unsigned long long)bytes, *(uint32_t *)data, expected, errors,
              (unsigned long long)completed, (unsigned long long)(GetTickCount64() - begin));
        total_pixels += width * height;
        total_bad += errors;
        r.End = 0;
        ID3D12Resource_Unmap(dest, 0, &r);
        ID3D12Resource_Release(dest);
        ID3D12Resource_Release(image);
    }
#ifdef TEST_PIPELINES
    int pipeline_rc = pipeline_test(dev, queue, allocator, list, fence, rtv);
    if (pipeline_rc)
        return pipeline_rc;
    if ((test_storage && storage_test(dev, 0)) || (test_color_uav && storage_test(dev, 1)))
        return 2;
    if (test_indirect) {
        const struct draw_case indexed = {.label = "indirect indexed16", .index_bits = 16, .indirect = 1};
        if (vertex_test(dev, queue, &indexed))
            return 2;
        TRACE("D3D12_INDIRECT_OK draw dispatch DEFAULT indexed replay counted=%d", test_indirect_count);
    }
    for (unsigned i = 0; i < sizeof(draw_cases) / sizeof(*draw_cases); ++i) {
        int rc = vertex_test(dev, queue, draw_cases + i);
        if (rc)
            return rc;
    }
    if (test_placed && placed_test(dev, queue))
        return 2;
    if (test_typeless) {
        const DXGI_FORMAT types[] = {DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_B8G8R8A8_TYPELESS,
                                     DXGI_FORMAT_R8_TYPELESS, DXGI_FORMAT_R32_TYPELESS,
                                     DXGI_FORMAT_R32G32B32A32_TYPELESS};
        for (unsigned i = 0; i < sizeof(types) / sizeof(*types); ++i) {
            const struct draw_case test = {.label = "typeless", .texture = 2, .sample_format = types[i]};
            D3D12_FEATURE_DATA_FORMAT_SUPPORT support = {.Format = types[i]};
            OK(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)));
            if (!(support.Support1 & D3D12_FORMAT_SUPPORT1_TEXTURE2D) || vertex_test(dev, queue, &test))
                return 2;
        }
        TRACE("D3D12_TYPELESS_OK formats=5 linear-srgb-linear");
    }
    if (test_shadow) {
        const struct draw_case shadow = {.label = "shadow", .texture = 2, .shadow = 1};
        if (vertex_test(dev, queue, &shadow))
            return 2;
    }
    if (pair_test(dev, queue, 0, 0) || pair_test(dev, queue, 1, 0) || pair_test(dev, queue, 0, 1) ||
        pair_test(dev, queue, 1, 1) || pitch_test(dev, queue) || mrt_test(dev, queue, 0, 0) ||
        mrt_test(dev, queue, 1, 0) || mrt_test(dev, queue, 0, 1) || mrt_test(dev, queue, 1, 1) ||
        copy_test(dev, queue, D3D12_RESOURCE_FLAG_NONE) ||
        (test_buffers && (copy_test(dev, queue, D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) ||
                          copy_test(dev, queue, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS))))
        return 2;
    if (region_test(dev, queue, DXGI_FORMAT_R8G8B8A8_UNORM) ||
        region_test(dev, queue, DXGI_FORMAT_B8G8R8A8_UNORM) || region_test(dev, queue, DXGI_FORMAT_R8_UNORM) ||
        block_test(dev, queue))
        return 2;
    OK(ID3D12CommandAllocator_Reset(allocator));
    OK(ID3D12GraphicsCommandList_Reset(list, allocator, NULL));
    OK(ID3D12GraphicsCommandList_Close(list));
    ID3D12CommandList *empty = (ID3D12CommandList *)list;
    /* pipeline_test has already waited for its last signal. The empty
     * submission needs a fresh value even when new test phases are added. */
    const UINT64 empty_done = ID3D12Fence_GetCompletedValue(fence) + 1;
    if (!empty_done)
        return 2;
    ID3D12CommandQueue_ExecuteCommandLists(queue, 1, &empty);
    OK(ID3D12CommandQueue_Signal(queue, fence, empty_done));
    OK(ID3D12GraphicsCommandList_Reset(list, allocator, NULL));
    if (ID3D12CommandAllocator_Reset(allocator) != E_FAIL)
        return 2;
    OK(ID3D12GraphicsCommandList_Close(list));
    OK(ID3D12Fence_SetEventOnCompletion(fence, empty_done, NULL));
    OK(ID3D12CommandAllocator_Reset(allocator));
    TRACE("allocator PASS recording, empty submit and reuse");
#endif
    OK(ID3D12Device_GetDeviceRemovedReason(dev));
    ID3D12DescriptorHeap_Release(heap);
    ID3D12GraphicsCommandList_Release(list);
    ID3D12CommandAllocator_Release(allocator);
    ID3D12Fence_Release(fence);
    ID3D12CommandQueue_Release(queue);
    ULONG refs = ID3D12Device_Release(dev);
    TRACE("%s pixels=%u errors=%u device_refs=%lu total_ms=%llu", total_bad || refs ? "FAIL" : "PASS",
          total_pixels, total_bad, refs, (unsigned long long)(GetTickCount64() - t));
    return !!(total_bad || refs);
}
int main(int argc, char **argv) {
#ifdef TEST_PIPELINES
    for (int i = 1; i < argc; ++i) {
        test_queries |= !strcmp(argv[i], "--queries");
        test_indirect_count |= !strcmp(argv[i], "--indirect-count");
        test_indirect |= test_indirect_count || !strcmp(argv[i], "--indirect");
        test_timestamps |= !strcmp(argv[i], "--timestamps");
        test_shadow |= !strcmp(argv[i], "--shadow");
        test_typeless |= !strcmp(argv[i], "--typeless");
        test_placed |= !strcmp(argv[i], "--placed");
        test_buffers |= !strcmp(argv[i], "--buffers");
        test_sparse |= !strcmp(argv[i], "--sparse");
        test_phi |= !strcmp(argv[i], "--phi");
        test_large_heap |= !strcmp(argv[i], "--large-heap");
        test_storage |= test_large_heap || !strcmp(argv[i], "--storage");
        test_color_uav |= !strcmp(argv[i], "--color-uav");
        test_atlas |= !strcmp(argv[i], "--atlas");
    }
#endif
    WCHAR path[32768];
    DWORD n = GetModuleFileNameW(NULL, path, 32768);
    if (!n || n >= 32755)
        return 3;
    WCHAR *leaf = wcsrchr(path, L'\\');
    if (!leaf)
        return 3;
    wcscpy(leaf + 1, L"pw12.log");
    logfile = _wfopen(path, L"wb");
    if (!logfile)
        return 3;
#if defined(__aarch64__)
    TRACE("ARM64 D3D12 public COM");
#else
    TRACE("x64 D3D12 public COM");
#endif
    wcscpy(leaf + 1, L"d3d12.dll");
    HMODULE dll = LoadLibraryW(path);
    if (!dll) {
        TRACE("FAIL load error=%lu", GetLastError());
        return 3;
    }
    create_fn create = (create_fn)(uintptr_t)GetProcAddress(dll, "D3D12CreateDevice");
    if (!create) {
        TRACE("FAIL export error=%lu", GetLastError());
        return 3;
    }
#ifdef TEST_PIPELINES
    serialize = (serialize_fn)(uintptr_t)GetProcAddress(dll, "D3D12SerializeRootSignature");
    serialize_versioned =
        (serialize_versioned_fn)(uintptr_t)GetProcAddress(dll, "D3D12SerializeVersionedRootSignature");
    if (!serialize || !serialize_versioned) {
        TRACE("FAIL serialize export");
        return 3;
    }
    if (root_codec_test(dll)) {
        TRACE("FAIL root codec");
        return 2;
    }
#endif
    int rc = exercise(create);
    fclose(logfile);
    FreeLibrary(dll);
    return rc;
}
