/* Compare the same public D3D12 calls on any two application-local DLLs.
 * Exclude initialization and per-case warmup. QPC reports microseconds for
 * the entire loop and its individual stages. The final verification query
 * and the deliberate 1 ms gap of empty-poll-burst are outside the samples. */
#define COBJMACROS
#define WIDL_C_INLINE_WRAPPERS
#include <windows.h>
#include <initguid.h>
#include <d3d12.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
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
enum { MEASURED = 96, WARMUP = 12 };
static LONGLONG frequency;
static LONGLONG qpc(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
static unsigned usec(LONGLONG n) {
    return (unsigned)((n * 1000000LL + frequency / 2) / frequency);
}
static int comp(const void *a, const void *b) {
    unsigned x = *(const unsigned *)a, y = *(const unsigned *)b;
    return x < y ? -1 : x > y;
}
static int exercise(create_fn create) {
    LARGE_INTEGER freq;
    if (!QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0)
        return 2;
    frequency = freq.QuadPart;
    TRACE("QPC=%llu measured=%u", frequency, MEASURED);
    ID3D12Device *device = NULL;
    ID3D12CommandQueue *queue = NULL;
    ID3D12CommandAllocator *allocator = NULL;
    ID3D12GraphicsCommandList *list = NULL;
    ID3D12Fence *fence = NULL;
    HANDLE done = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!done)
        return 2;
    D3D12_COMMAND_QUEUE_DESC q = {.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
    OK(create(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&device));
    OK(ID3D12Device_CreateCommandQueue(device, &q, &IID_ID3D12CommandQueue, (void **)&queue));
    OK(ID3D12Device_CreateCommandAllocator(device, q.Type, &IID_ID3D12CommandAllocator, (void **)&allocator));
    OK(ID3D12Device_CreateCommandList(device, 0, q.Type, allocator, NULL, &IID_ID3D12GraphicsCommandList,
                                      (void **)&list));
    OK(ID3D12GraphicsCommandList_Close(list));
    OK(ID3D12Device_CreateFence(device, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&fence));
    UINT64 value = 0;
    const char *labels[] = {"already",    "cpu-after-arm",    "queue-after-arm",
                            "queue-poll", "empty-queue-poll", "empty-poll-burst"};
    for (unsigned mode = 0; mode < sizeof(labels) / sizeof(*labels); mode++) {
        unsigned p[MEASURED], hit = 0;
        ULONGLONG totals[6] = {0};
        /* Exercise worker restart after the idle period. */
        if (mode == 2)
            Sleep(85);
        for (unsigned i = 0; i < MEASURED + WARMUP; i++) {
            if (mode != 0)
                value++;
            LONGLONG a = qpc();
            if (mode >= 4) {
                OK(ID3D12CommandAllocator_Reset(allocator));
                OK(ID3D12GraphicsCommandList_Reset(list, allocator, NULL));
                OK(ID3D12GraphicsCommandList_Close(list));
                ID3D12CommandList *l = (ID3D12CommandList *)list;
                ID3D12CommandQueue_ExecuteCommandLists(queue, 1, &l);
            }
            LONGLONG b = qpc();
            if (mode <= 2)
                OK(ID3D12Fence_SetEventOnCompletion(fence, value, done));
            LONGLONG c = qpc();
            if (mode == 1)
                OK(ID3D12Fence_Signal(fence, value));
            if (mode >= 2)
                OK(ID3D12CommandQueue_Signal(queue, fence, value));
            LONGLONG d = qpc();
            int completed = mode >= 3 && ID3D12Fence_GetCompletedValue(fence) >= value;
            LONGLONG e = qpc();
            if (mode >= 3 && !completed)
                OK(ID3D12Fence_SetEventOnCompletion(fence, value, done));
            LONGLONG f = qpc();
            if (!completed && WaitForSingleObject(done, 3000) != WAIT_OBJECT_0) {
                TRACE("FAIL %s frame %u timeout", labels[mode], i);
                return 2;
            }
            LONGLONG g = qpc();
            if (ID3D12Fence_GetCompletedValue(fence) != value) {
                TRACE("FAIL %s frame %u wrong completed", labels[mode], i);
                return 2;
            }
            if (i >= WARMUP) {
                hit += completed;
                p[i - WARMUP] = usec(g - a);
                totals[0] += b - a;
                totals[1] += (c - b) + (f - e);
                totals[2] += d - c;
                totals[3] += e - d;
                totals[4] += g - f;
                totals[5] += g - a;
            }
            if (mode == 5)
                Sleep(1);
        }
        qsort(p, MEASURED, sizeof(*p), comp);
        for (unsigned t = 0; t < 6; ++t)
            totals[t] = usec(totals[t]) / MEASURED;
        TRACE("%s us p50=%u p95=%u max=%u avg=%llu resetexec=%llu arm=%llu signal=%llu poll=%llu wait=%llu "
              "immediate=%u",
              labels[mode], p[MEASURED / 2], p[MEASURED * 95 / 100], p[MEASURED - 1], totals[5], totals[0],
              totals[1], totals[2], totals[3], totals[4], hit);
    }
    CloseHandle(done);
    ID3D12GraphicsCommandList_Release(list);
    ID3D12CommandAllocator_Release(allocator);
    ID3D12Fence_Release(fence);
    ID3D12CommandQueue_Release(queue);
    ULONG refs = ID3D12Device_Release(device);
    TRACE("%s device_refs=%lu", refs ? "FAIL" : "PASS", refs);
    return !!refs;
}
int main(void) {
    WCHAR path[32768];
    DWORD n = GetModuleFileNameW(NULL, path, 32768);
    if (!n || n >= 32755)
        return 3;
    WCHAR *leaf = wcsrchr(path, L'\\');
    if (!leaf)
        return 3;
    wcscpy(leaf + 1, L"wait.log");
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
    int rc = exercise(create);
    fclose(logfile);
    FreeLibrary(dll);
    return rc;
}
