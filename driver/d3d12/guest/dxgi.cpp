// Optional application-local DXGI frontend. Windowed D3D12 swap chains
// share the guest Vulkan display transport, but not Vulkan device handles.
// Other devices use the system DXGI factory without touching this transport.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <initguid.h>
#include <dxgi1_6.h>
#include <d3d12.h>
#include <new>
#include <cstring>
#include "protocol.hpp"
#include "vk_dxgi.hpp"

namespace {
using namespace pntvk;
constexpr UINT kQueue = 2, kImage = 6;
constexpr UINT kFlags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT |
                        DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
constexpr UINT kLimit = DXGI_MAX_SWAP_CHAIN_BUFFERS;
using Identify = HRESULT(WINAPI*)(IUnknown*, UINT, UINT*);
using MakeFactory = HRESULT(WINAPI*)(UINT, REFIID, void**);

struct KmtEscape {
    UINT adapter, device, type, flags;
    void* data;
    UINT bytes, context;
};
extern "C" __declspec(dllimport) LONG WINAPI D3DKMTEscape(const KmtEscape*);
struct Lock {
    SRWLOCK* lock;
    Lock(SRWLOCK& src) : lock(&src) { AcquireSRWLockExclusive(lock); }
    ~Lock() { ReleaseSRWLockExclusive(lock); }
};

template <class T> HRESULT value(T* dst, const T& data) {
    if (!dst)
        return E_POINTER;
    *dst = data;
    return S_OK;
}

Identify identify_device(IUnknown* device, UINT& id) {
    HMODULE lib = GetModuleHandleW(L"d3d12.dll");
    if (!lib)
        return nullptr;
    auto identify = reinterpret_cast<Identify>(GetProcAddress(lib, "ParallelWinD3D12ObjectV1"));
    if (!identify || FAILED(identify(device, kQueue, &id)))
        return nullptr;
    return identify;
}

bool escape(pntvk::Escape& req) {
    KmtEscape k{gpu::kGpuAdapter, 0, 0, 0, &req, sizeof(req), 0};
    return D3DKMTEscape(&k) >= 0;
}
HRESULT window_size(HWND hwnd, UINT& width, UINT& height) {
    pntvk::Escape extent{};
    extent.op = pntvk::Escape::SurfaceExtent;
    extent.p = reinterpret_cast<uintptr_t>(hwnd);
    if (!escape(extent))
        return DXGI_ERROR_INVALID_CALL;
    width = extent.a;
    height = extent.b;
    return width && height ? S_OK : DXGI_STATUS_OCCLUDED;
}
HRESULT display(HWND hwnd, UINT queue, UINT image, const DXGI_SWAP_CHAIN_DESC1& desc, UINT interval,
                DXGI_RGBA background) {
    const UINT format = desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM ? 37 : 44;
    DXGIUnscaledPresent frame{};
    frame.frame = {reinterpret_cast<uintptr_t>(hwnd), queue, image, desc.Width, desc.Height, format, interval};
    UINT bytes = sizeof(frame.frame);
    if (desc.Scaling == DXGI_SCALING_NONE) {
        auto channel = [](float v) -> UINT {
            return !(v > 0.f) ? 0u : v >= 1.f ? 255u : UINT(v * 255.f + 0.5f);
        };
        frame.background_rgb = channel(background.r) << 16 | channel(background.g) << 8 | channel(background.b);
        bytes = sizeof(frame);
    }
    HRESULT result = DXGI_ERROR_DEVICE_REMOVED;
    QueryBuffer qb{reinterpret_cast<uintptr_t>(&frame),
                   reinterpret_cast<uintptr_t>(&result),
                   bytes,
                   sizeof(result),
                   0,
                   kDXGIPresent};
    pntvk::Escape request{};
    request.op = pntvk::Escape::Query;
    request.p = reinterpret_cast<uintptr_t>(&qb);
    if (!escape(request) || qb.bytes_written != sizeof(result))
        return DXGI_ERROR_DEVICE_REMOVED;
    return result;
}

class PrivateData {
    struct Entry {
        Entry* next;
        GUID key;
        IUnknown* object;
        UINT size;
    };
    Entry* first = nullptr;
    SRWLOCK lock = SRWLOCK_INIT;
    static void drop(Entry* e) {
        if (!e)
            return;
        if (e->object)
            e->object->Release();
        HeapFree(GetProcessHeap(), 0, e);
    }

  public:
    ~PrivateData() {
        while (first) {
            Entry* e = first;
            first = e->next;
            drop(e);
        }
    }
    HRESULT set(REFGUID key, UINT size, const void* bytes, IUnknown* object) {
        if (!bytes && size)
            return E_INVALIDARG;
        Entry* item = nullptr;
        if (bytes || object) {
            item = static_cast<Entry*>(HeapAlloc(GetProcessHeap(), 0, sizeof(Entry) + SIZE_T(size)));
            if (!item)
                return E_OUTOFMEMORY;
            *item = {nullptr, key, object, object ? UINT(sizeof(object)) : size};
            if (object)
                object->AddRef();
            else
                std::memcpy(item + 1, bytes, size);
        }
        Entry* old;
        {
            Lock guard(lock);
            Entry** cursor = &first;
            while (*cursor && (*cursor)->key != key)
                cursor = &(*cursor)->next;
            old = *cursor;
            if (old)
                *cursor = old->next;
            if (item) {
                item->next = first;
                first = item;
            }
        }
        drop(old);
        return !item && !old ? S_FALSE : S_OK;
    }
    HRESULT get(REFGUID key, UINT* size, void* data) {
        if (!size)
            return E_POINTER;
        Lock guard(lock);
        for (auto* e = first; e; e = e->next) {
            if (e->key != key)
                continue;
            const auto available = *size;
            *size = e->size;
            if (!data)
                return S_OK;
            if (available < e->size)
                return DXGI_ERROR_MORE_DATA;
            if (!e->object)
                std::memcpy(data, e + 1, e->size);
            else {
                e->object->AddRef();
                std::memcpy(data, &e->object, sizeof(e->object));
            }
            return S_OK;
        }
        *size = 0;
        return DXGI_ERROR_NOT_FOUND;
    }
};

struct Surface {
    ID3D12Resource* resource = nullptr;
    UINT id = 0;
    void clear() {
        if (resource)
            resource->Release();
        resource = nullptr;
        id = 0;
    }
    ~Surface() { clear(); }
};
class Chain final : public IDXGISwapChain4 {
    LONG refs = 1;
    IDXGIFactory2* factory;
    ID3D12CommandQueue* queue;
    ID3D12Device* device = nullptr;
    Identify identify;
    UINT queueId;
    HWND hwnd;
    DXGI_SWAP_CHAIN_DESC1 spec;
    Surface buffers[kLimit];
    UINT index = 0, displayed = 0, latency = 1;
    HANDLE ready = nullptr;
    SRWLOCK lock = SRWLOCK_INIT;
    PrivateData metadata;
    DXGI_RGBA background{0, 0, 0, 1};

    HRESULT replace(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) {
        if (count < 2 || count > kLimit || flags != spec.Flags)
            return DXGI_ERROR_INVALID_CALL;
        if (format != DXGI_FORMAT_R8G8B8A8_UNORM && format != DXGI_FORMAT_B8G8R8A8_UNORM)
            return DXGI_ERROR_UNSUPPORTED;
        UINT w = 0, h = 0;
        HRESULT hr = window_size(hwnd, w, h);
        if (FAILED(hr))
            return hr;
        if (!width)
            width = w ? w : 1;
        if (!height)
            height = h ? h : 1;
        if (width > 4096 || height > 4096)
            return DXGI_ERROR_UNSUPPORTED;
        // Only objects from this specific D3D12 implementation reach us.
        // Its Release reports the exact count, including GetBuffer owners.
        for (auto& b : buffers)
            if (b.resource) {
                b.resource->AddRef();
                if (b.resource->Release() != 1)
                    return DXGI_ERROR_INVALID_CALL;
            }
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        heap.CreationNodeMask = heap.VisibleNodeMask = 1;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = width;
        desc.Height = height;
        desc.Format = format;
        desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        Surface pending[kLimit];
        for (UINT i = 0; i < count; i++) {
            auto& b = pending[i];
            hr = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_PRESENT,
                                                 nullptr, IID_PPV_ARGS(&b.resource));
            if (FAILED(hr))
                return hr;
            hr = identify(b.resource, kImage, &b.id);
            if (FAILED(hr))
                return hr;
        }
        // Commit only after every image is created. A failed resize
        // must keep the original images and flip index usable.
        for (UINT i = 0; i < kLimit; i++) {
            buffers[i].clear();
            buffers[i].resource = pending[i].resource;
            buffers[i].id = pending[i].id;
            pending[i].resource = nullptr;
        }
        spec.Width = width;
        spec.Height = height;
        spec.BufferCount = count;
        spec.Format = format;
        index = 0;
        return S_OK;
    }
    ~Chain() {
        for (auto& b : buffers)
            b.clear();
        if (ready)
            CloseHandle(ready);
        if (device)
            device->Release();
        queue->Release();
        factory->Release();
    }

  public:
    Chain(IDXGIFactory2* parent, ID3D12CommandQueue* target, Identify fun, UINT qid, HWND window,
          const DXGI_SWAP_CHAIN_DESC1& desc)
        : factory(parent), queue(target), identify(fun), queueId(qid), hwnd(window), spec(desc) {
        factory->AddRef();
        queue->AddRef();
    }
    HRESULT init() {
        if (!hwnd || spec.BufferCount < 2 || spec.BufferCount > kLimit)
            return DXGI_ERROR_INVALID_CALL;
        if (spec.Stereo || spec.SampleDesc.Count != 1 || spec.SampleDesc.Quality ||
            (spec.Scaling != DXGI_SCALING_STRETCH && spec.Scaling != DXGI_SCALING_NONE) ||
            !(spec.BufferUsage & DXGI_USAGE_RENDER_TARGET_OUTPUT) ||
            (spec.BufferUsage & ~(DXGI_USAGE_RENDER_TARGET_OUTPUT | DXGI_USAGE_BACK_BUFFER)) ||
            (spec.SwapEffect != DXGI_SWAP_EFFECT_FLIP_DISCARD &&
             spec.SwapEffect != DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL) ||
            (spec.AlphaMode != DXGI_ALPHA_MODE_IGNORE && spec.AlphaMode != DXGI_ALPHA_MODE_UNSPECIFIED) ||
            (spec.Flags & ~kFlags))
            return DXGI_ERROR_UNSUPPORTED;
        HRESULT hr = queue->GetDevice(IID_PPV_ARGS(&device));
        if (FAILED(hr))
            return hr;
        if (spec.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) {
            ready = CreateEventW(nullptr, FALSE, TRUE, nullptr);
            if (!ready)
                return HRESULT_FROM_WIN32(GetLastError());
        }
        return replace(spec.BufferCount, spec.Width, spec.Height, spec.Format, spec.Flags);
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** ptr) override {
        if (!ptr)
            return E_POINTER;
        *ptr = nullptr;
        if (id != IID_IUnknown && id != IID_IDXGIObject && id != IID_IDXGIDeviceSubObject &&
            id != IID_IDXGISwapChain && id != IID_IDXGISwapChain1 && id != IID_IDXGISwapChain2 &&
            id != IID_IDXGISwapChain3 && id != IID_IDXGISwapChain4)
            return E_NOINTERFACE;
        AddRef();
        *ptr = static_cast<IDXGISwapChain4*>(this);
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG n = InterlockedDecrement(&refs);
        if (!n)
            delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID key, UINT size, const void* data) override {
        return metadata.set(key, size, data, nullptr);
    }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID key, const IUnknown* obj) override {
        return metadata.set(key, 0, nullptr, const_cast<IUnknown*>(obj));
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID key, UINT* size, void* data) override {
        return metadata.get(key, size, data);
    }
    HRESULT STDMETHODCALLTYPE GetParent(REFIID id, void** parent) override {
        return factory->QueryInterface(id, parent);
    }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID id, void** output) override {
        return device->QueryInterface(id, output);
    }
    HRESULT STDMETHODCALLTYPE GetBuffer(UINT i, REFIID id, void** output) override {
        if (!output)
            return E_POINTER;
        *output = nullptr;
        Lock guard(lock);
        if (i >= spec.BufferCount)
            return DXGI_ERROR_INVALID_CALL;
        return buffers[i].resource->QueryInterface(id, output);
    }
    HRESULT STDMETHODCALLTYPE Present(UINT interval, UINT flags) override {
        Lock guard(lock);
        constexpr UINT supported = DXGI_PRESENT_TEST | DXGI_PRESENT_ALLOW_TEARING;
        if (interval > 4 || (flags & ~supported) ||
            ((flags & DXGI_PRESENT_ALLOW_TEARING) &&
             (interval || !(spec.Flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING))))
            return DXGI_ERROR_INVALID_CALL;
        if (flags & DXGI_PRESENT_TEST) {
            UINT w, h;
            return window_size(hwnd, w, h);
        }
        HRESULT hr = display(hwnd, queueId, buffers[index].id, spec, interval, background);
        if (hr == S_OK) {
            index = (index + 1) % spec.BufferCount;
            displayed++;
        }
        if (ready)
            SetEvent(ready);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE Present1(UINT interval, UINT flags, const DXGI_PRESENT_PARAMETERS* params) override {
        // A full copy also covers the dirty rectangles. Scroll cannot be
        // represented without preserving the previous presentation.
        if (!params || (params->DirtyRectsCount && !params->pDirtyRects))
            return DXGI_ERROR_INVALID_CALL;
        if (params->pScrollRect || params->pScrollOffset)
            return DXGI_ERROR_UNSUPPORTED;
        return Present(interval, flags);
    }
    HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT n, UINT w, UINT h, DXGI_FORMAT fmt, UINT flags) override {
        Lock guard(lock);
        return replace(n ? n : spec.BufferCount, w, h, fmt == DXGI_FORMAT_UNKNOWN ? spec.Format : fmt, flags);
    }
    HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT n, UINT w, UINT h, DXGI_FORMAT fmt, UINT flags,
                                             const UINT* nodes, IUnknown* const* queues) override {
        Lock guard(lock);
        if (n > kLimit)
            return DXGI_ERROR_INVALID_CALL;
        if (!n)
            n = spec.BufferCount;
        for (UINT i = 0; i < n; i++) {
            UINT id = 0;
            if ((nodes && nodes[i] > 1) || (queues && (FAILED(identify(queues[i], kQueue, &id)) || id != queueId)))
                return DXGI_ERROR_UNSUPPORTED;
        }
        return replace(n, w, h, fmt == DXGI_FORMAT_UNKNOWN ? spec.Format : fmt, flags);
    }
    UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override {
        Lock guard(lock);
        return index;
    }
    HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* count) override {
        Lock guard(lock);
        return value(count, displayed);
    }
    HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1* out) override {
        Lock guard(lock);
        return value(out, spec);
    }
    HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* out) override {
        Lock guard(lock);
        DXGI_SWAP_CHAIN_DESC desc{};
        desc.BufferDesc.Width = spec.Width;
        desc.BufferDesc.Height = spec.Height;
        desc.BufferDesc.Format = spec.Format;
        desc.SampleDesc = spec.SampleDesc;
        desc.BufferUsage = spec.BufferUsage;
        desc.BufferCount = spec.BufferCount;
        desc.OutputWindow = hwnd;
        desc.Windowed = TRUE;
        desc.SwapEffect = spec.SwapEffect;
        desc.Flags = spec.Flags;
        return value(out, desc);
    }
    HRESULT STDMETHODCALLTYPE GetHwnd(HWND* out) override { return value(out, hwnd); }
    HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* out) override {
        DXGI_SWAP_CHAIN_FULLSCREEN_DESC desc{};
        desc.Windowed = TRUE;
        return value(out, desc);
    }
    HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL fullscreen, IDXGIOutput* target) override {
        if (fullscreen)
            return DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
        return target ? DXGI_ERROR_INVALID_CALL : S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* full, IDXGIOutput** target) override {
        if (target)
            *target = nullptr;
        if (full)
            *full = FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** output) override {
        if (!output)
            return E_POINTER;
        *output = nullptr;
        const HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        IDXGIAdapter* adapter = nullptr;
        for (UINT a = 0; factory->EnumAdapters(a, &adapter) == S_OK; a++) {
            IDXGIOutput* current = nullptr;
            for (UINT i = 0; adapter->EnumOutputs(i, &current) == S_OK; i++) {
                DXGI_OUTPUT_DESC desc{};
                if (SUCCEEDED(current->GetDesc(&desc)) && desc.Monitor == monitor) {
                    *output = current;
                    adapter->Release();
                    return S_OK;
                }
                current->Release();
            }
            adapter->Release();
        }
        return DXGI_ERROR_NOT_FOUND;
    }
    HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput** out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetSourceSize(UINT* w, UINT* h) override {
        if (!w || !h)
            return E_POINTER;
        Lock guard(lock);
        *w = spec.Width;
        *h = spec.Height;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetSourceSize(UINT w, UINT h) override {
        Lock guard(lock);
        if (!w || !h || w > spec.Width || h > spec.Height)
            return DXGI_ERROR_INVALID_CALL;
        return w == spec.Width && h == spec.Height ? S_OK : DXGI_ERROR_UNSUPPORTED;
    }
    HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT n) override {
        if (!ready || !n || n > 16)
            return DXGI_ERROR_INVALID_CALL;
        Lock guard(lock);
        latency = n;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* n) override {
        if (!ready)
            return DXGI_ERROR_INVALID_CALL;
        Lock guard(lock);
        return value(n, latency);
    }
    HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override {
        if (!ready)
            return nullptr;
        HANDLE copy = nullptr;
        DuplicateHandle(GetCurrentProcess(), ready, GetCurrentProcess(), &copy, 0, FALSE, DUPLICATE_SAME_ACCESS);
        return copy;
    }
    HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA* color) override {
        if (!color)
            return E_POINTER;
        Lock guard(lock);
        background = *color;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA* out) override {
        Lock guard(lock);
        return value(out, background);
    }
    HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE space, UINT* support) override {
        return value(support, space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709
                                  ? UINT(DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT)
                                  : 0u);
    }
    HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE space) override {
        return space == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 ? S_OK : DXGI_ERROR_UNSUPPORTED;
    }
    HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC* mode) override {
        if (!mode || !mode->Width || !mode->Height || !IsWindow(hwnd))
            return DXGI_ERROR_INVALID_CALL;
        if (mode->Width > 32767 || mode->Height > 32767 ||
            (mode->Format != DXGI_FORMAT_UNKNOWN && mode->Format != DXGI_FORMAT_R8G8B8A8_UNORM &&
             mode->Format != DXGI_FORMAT_B8G8R8A8_UNORM))
            return DXGI_ERROR_UNSUPPORTED;
        // This chain stays windowed. Resize the client area and leave both
        // the display mode and the back buffers alone. WM_SIZE may call
        // ResizeBuffers synchronously, so never hold the chain lock here.
        RECT rect{0, 0, static_cast<LONG>(mode->Width), static_cast<LONG>(mode->Height)};
        DWORD style = GetWindowLongW(hwnd, GWL_STYLE), ex = GetWindowLongW(hwnd, GWL_EXSTYLE);
        BOOL menu = !(style & WS_CHILD) && GetMenu(hwnd);
        UINT dpi = GetDpiForWindow(hwnd);
        if (!dpi || !AdjustWindowRectExForDpi(&rect, style, menu, ex, dpi))
            return DXGI_ERROR_INVALID_CALL;
        if (!SetWindowPos(hwnd, nullptr, 0, 0, rect.right - rect.left, rect.bottom - rect.top,
                          SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER))
            return DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS*) override {
        return DXGI_ERROR_UNSUPPORTED;
    }
    HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID, void** out) override {
        if (out)
            *out = nullptr;
        return DXGI_ERROR_INVALID_CALL;
    }
    BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return FALSE; }
    HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION rotation) override {
        if (rotation < DXGI_MODE_ROTATION_IDENTITY || rotation > DXGI_MODE_ROTATION_ROTATE270)
            return DXGI_ERROR_INVALID_CALL;
        return rotation == DXGI_MODE_ROTATION_IDENTITY ? S_OK : DXGI_ERROR_UNSUPPORTED;
    }
    HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION* rotation) override {
        return value(rotation, DXGI_MODE_ROTATION_IDENTITY);
    }
    HRESULT STDMETHODCALLTYPE SetHDRMetaData(DXGI_HDR_METADATA_TYPE type, UINT size, void* data) override {
        // Only SDR is advertised by this chain. Clearing metadata is valid.
        if (type != DXGI_HDR_METADATA_TYPE_NONE)
            return DXGI_ERROR_UNSUPPORTED;
        return !size && !data ? S_OK : DXGI_ERROR_INVALID_CALL;
    }
    HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F*) override {
        return DXGI_ERROR_INVALID_CALL;
    }
    HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F*) override { return DXGI_ERROR_INVALID_CALL; }
};

class Factory final : public IDXGIFactory6 {
    LONG refs = 1;
    HMODULE system;
    IDXGIFactory6* inner;
    ~Factory() {
        inner->Release();
        FreeLibrary(system);
    }

  public:
    Factory(HMODULE dll, IDXGIFactory6* real) : system(dll), inner(real) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** ptr) override {
        if (!ptr)
            return E_POINTER;
        *ptr = nullptr;
        if (id != IID_IUnknown && id != IID_IDXGIObject && id != IID_IDXGIFactory && id != IID_IDXGIFactory1 &&
            id != IID_IDXGIFactory2 && id != IID_IDXGIFactory3 && id != IID_IDXGIFactory4 &&
            id != IID_IDXGIFactory5 && id != IID_IDXGIFactory6)
            return E_NOINTERFACE;
        AddRef();
        *ptr = static_cast<IDXGIFactory6*>(this);
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG n = InterlockedDecrement(&refs);
        if (!n)
            delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE CreateSwapChain(IUnknown* dev, DXGI_SWAP_CHAIN_DESC* desc,
                                              IDXGISwapChain** out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        UINT id = 0;
        if (!identify_device(dev, id))
            return inner->CreateSwapChain(dev, desc, out);
        if (!desc)
            return DXGI_ERROR_INVALID_CALL;
        if (!desc->Windowed)
            return DXGI_ERROR_UNSUPPORTED;
        DXGI_SWAP_CHAIN_DESC1 spec{};
        spec.Width = desc->BufferDesc.Width;
        spec.Height = desc->BufferDesc.Height;
        spec.Format = desc->BufferDesc.Format;
        spec.SampleDesc = desc->SampleDesc;
        spec.BufferUsage = desc->BufferUsage;
        spec.BufferCount = desc->BufferCount;
        spec.SwapEffect = desc->SwapEffect;
        spec.Flags = desc->Flags;
        IDXGISwapChain1* chain = nullptr;
        HRESULT hr = CreateSwapChainForHwnd(dev, desc->OutputWindow, &spec, nullptr, nullptr, &chain);
        if (SUCCEEDED(hr))
            *out = chain;
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateSwapChainForHwnd(IUnknown* dev, HWND window, const DXGI_SWAP_CHAIN_DESC1* desc,
                                                     const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* full,
                                                     IDXGIOutput* monitor, IDXGISwapChain1** out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        UINT id = 0;
        auto identify = identify_device(dev, id);
        if (!identify)
            return inner->CreateSwapChainForHwnd(dev, window, desc, full, monitor, out);
        if (!window || !desc ||
            static_cast<ID3D12CommandQueue*>(dev)->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT)
            return DXGI_ERROR_INVALID_CALL;
        if ((full && !full->Windowed) || monitor)
            return DXGI_ERROR_UNSUPPORTED;
        auto* chain =
            new (std::nothrow) Chain(this, static_cast<ID3D12CommandQueue*>(dev), identify, id, window, *desc);
        if (!chain)
            return E_OUTOFMEMORY;
        HRESULT hr = chain->init();
        if (FAILED(hr))
            chain->Release();
        else
            *out = chain;
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateSwapChainForCoreWindow(IUnknown* dev, IUnknown* win,
                                                           const DXGI_SWAP_CHAIN_DESC1* desc, IDXGIOutput* monitor,
                                                           IDXGISwapChain1** out) override {
        UINT id = 0;
        if (!identify_device(dev, id))
            return inner->CreateSwapChainForCoreWindow(dev, win, desc, monitor, out);
        if (out)
            *out = nullptr;
        return DXGI_ERROR_UNSUPPORTED;
    }
    HRESULT STDMETHODCALLTYPE CreateSwapChainForComposition(IUnknown* dev, const DXGI_SWAP_CHAIN_DESC1* desc,
                                                            IDXGIOutput* monitor, IDXGISwapChain1** out) override {
        UINT id = 0;
        if (!identify_device(dev, id))
            return inner->CreateSwapChainForComposition(dev, desc, monitor, out);
        if (out)
            *out = nullptr;
        return DXGI_ERROR_UNSUPPORTED;
    }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guid, UINT data_size, const void* data) override {
        return inner->SetPrivateData(guid, data_size, data);
    }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID guid, const IUnknown* object) override {
        return inner->SetPrivateDataInterface(guid, object);
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid, UINT* data_size, void* data) override {
        return inner->GetPrivateData(guid, data_size, data);
    }
    HRESULT STDMETHODCALLTYPE GetParent(REFIID riid, void** parent) override {
        return inner->GetParent(riid, parent);
    }
    HRESULT STDMETHODCALLTYPE EnumAdapters(UINT adapter_idx, IDXGIAdapter** adapter) override {
        return inner->EnumAdapters(adapter_idx, adapter);
    }
    HRESULT STDMETHODCALLTYPE MakeWindowAssociation(HWND window, UINT flags) override {
        return inner->MakeWindowAssociation(window, flags);
    }
    HRESULT STDMETHODCALLTYPE GetWindowAssociation(HWND* window) override {
        return inner->GetWindowAssociation(window);
    }
    HRESULT STDMETHODCALLTYPE CreateSoftwareAdapter(HMODULE swrast, IDXGIAdapter** adapter) override {
        return inner->CreateSoftwareAdapter(swrast, adapter);
    }
    HRESULT STDMETHODCALLTYPE EnumAdapters1(UINT Adapter, IDXGIAdapter1** ppAdapter) override {
        return inner->EnumAdapters1(Adapter, ppAdapter);
    }
    WINBOOL STDMETHODCALLTYPE IsCurrent() override { return inner->IsCurrent(); }
    WINBOOL STDMETHODCALLTYPE IsWindowedStereoEnabled() override { return inner->IsWindowedStereoEnabled(); }
    HRESULT STDMETHODCALLTYPE GetSharedResourceAdapterLuid(HANDLE hResource, LUID* pLuid) override {
        return inner->GetSharedResourceAdapterLuid(hResource, pLuid);
    }
    HRESULT STDMETHODCALLTYPE RegisterStereoStatusWindow(HWND WindowHandle, UINT wMsg, DWORD* pdwCookie) override {
        return inner->RegisterStereoStatusWindow(WindowHandle, wMsg, pdwCookie);
    }
    HRESULT STDMETHODCALLTYPE RegisterStereoStatusEvent(HANDLE hEvent, DWORD* pdwCookie) override {
        return inner->RegisterStereoStatusEvent(hEvent, pdwCookie);
    }
    void STDMETHODCALLTYPE UnregisterStereoStatus(DWORD dwCookie) override {
        return inner->UnregisterStereoStatus(dwCookie);
    }
    HRESULT STDMETHODCALLTYPE RegisterOcclusionStatusWindow(HWND WindowHandle, UINT wMsg,
                                                            DWORD* pdwCookie) override {
        return inner->RegisterOcclusionStatusWindow(WindowHandle, wMsg, pdwCookie);
    }
    HRESULT STDMETHODCALLTYPE RegisterOcclusionStatusEvent(HANDLE hEvent, DWORD* pdwCookie) override {
        return inner->RegisterOcclusionStatusEvent(hEvent, pdwCookie);
    }
    void STDMETHODCALLTYPE UnregisterOcclusionStatus(DWORD dwCookie) override {
        return inner->UnregisterOcclusionStatus(dwCookie);
    }
    UINT STDMETHODCALLTYPE GetCreationFlags() override { return inner->GetCreationFlags(); }
    HRESULT STDMETHODCALLTYPE EnumAdapterByLuid(LUID luid, REFIID iid, void** adapter) override {
        return inner->EnumAdapterByLuid(luid, iid, adapter);
    }
    HRESULT STDMETHODCALLTYPE EnumWarpAdapter(REFIID iid, void** adapter) override {
        return inner->EnumWarpAdapter(iid, adapter);
    }
    HRESULT STDMETHODCALLTYPE CheckFeatureSupport(DXGI_FEATURE feature, void* support_data,
                                                  UINT support_data_size) override {
        return inner->CheckFeatureSupport(feature, support_data, support_data_size);
    }
    HRESULT STDMETHODCALLTYPE EnumAdapterByGpuPreference(UINT adapter_idx, DXGI_GPU_PREFERENCE gpu_preference,
                                                         REFIID iid, void** adapter) override {
        return inner->EnumAdapterByGpuPreference(adapter_idx, gpu_preference, iid, adapter);
    }
};

HRESULT system_dxgi(HMODULE& system) {
    WCHAR path[MAX_PATH];
    const auto n = GetSystemDirectoryW(path, MAX_PATH);
    if (!n || n >= MAX_PATH - 10)
        return DXGI_ERROR_UNSUPPORTED;
    lstrcpyW(path + n, L"\\dxgi.dll");
    system = LoadLibraryW(path);
    return system ? S_OK : HRESULT_FROM_WIN32(GetLastError());
}

HRESULT factory(UINT flags, REFIID iid, void** output) {
    if (!output)
        return E_POINTER;
    *output = nullptr;
    HMODULE system;
    HRESULT load = system_dxgi(system);
    if (FAILED(load))
        return load;
    MakeFactory create = reinterpret_cast<MakeFactory>(GetProcAddress(system, "CreateDXGIFactory2"));
    if (!create || create == CreateDXGIFactory2) {
        FreeLibrary(system);
        return DXGI_ERROR_UNSUPPORTED;
    }
    IDXGIFactory6* real = nullptr;
    HRESULT hr = create(flags, IID_PPV_ARGS(&real));
    if (FAILED(hr)) {
        FreeLibrary(system);
        return hr;
    }
    auto* obj = new (std::nothrow) Factory(system, real);
    if (!obj) {
        real->Release();
        FreeLibrary(system);
        return E_OUTOFMEMORY;
    }
    hr = obj->QueryInterface(iid, output);
    obj->Release();
    return hr;
}
} // namespace
// Adapter removal support is process-wide. Forward this declaration to
// the same system DXGI that owns enumeration, including its error codes.
extern "C" HRESULT WINAPI DXGIDeclareAdapterRemovalSupport(void) {
    HMODULE system;
    HRESULT hr = system_dxgi(system);
    if (FAILED(hr))
        return hr;
    using Declare = HRESULT(WINAPI*)();
    auto declare = reinterpret_cast<Declare>(GetProcAddress(system, "DXGIDeclareAdapterRemovalSupport"));
    hr = declare && declare != DXGIDeclareAdapterRemovalSupport ? declare() : DXGI_ERROR_UNSUPPORTED;
    FreeLibrary(system);
    return hr;
}
extern "C" HRESULT WINAPI CreateDXGIFactory2(UINT flags, REFIID iid, void** output) {
    return factory(flags, iid, output);
}
extern "C" HRESULT WINAPI CreateDXGIFactory1(REFIID iid, void** output) { return factory(0, iid, output); }
extern "C" HRESULT WINAPI CreateDXGIFactory(REFIID iid, void** output) { return factory(0, iid, output); }

// Resolve the application's adapter by LUID. A software adapter or a
// different GPU must never silently become the selected hardware device.
extern "C" HRESULT WINAPI ParallelWinDXGIAdapterV1(IUnknown* adapter, UINT* index) {
    if (!adapter || !index)
        return E_INVALIDARG;
    *index = ~0u;
    IDXGIAdapter1* selected = nullptr;
    HRESULT hr = adapter->QueryInterface(IID_PPV_ARGS(&selected));
    if (FAILED(hr))
        return hr;
    DXGI_ADAPTER_DESC1 actual{};
    hr = selected->GetDesc1(&actual);
    selected->Release();
    if (FAILED(hr))
        return hr;
    if (actual.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
        return DXGI_ERROR_UNSUPPORTED;
    IDXGIFactory1* system = nullptr;
    hr = factory(0, IID_PPV_ARGS(&system));
    if (FAILED(hr))
        return hr;
    IDXGIAdapter1* primary = nullptr;
    hr = system->EnumAdapters1(0, &primary);
    system->Release();
    if (FAILED(hr))
        return hr;
    DXGI_ADAPTER_DESC1 desc{};
    hr = primary->GetDesc1(&desc);
    primary->Release();
    if (FAILED(hr))
        return hr;
    if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) || actual.AdapterLuid.LowPart != desc.AdapterLuid.LowPart ||
        actual.AdapterLuid.HighPart != desc.AdapterLuid.HighPart)
        return DXGI_ERROR_UNSUPPORTED;
    *index = 0;
    return S_OK;
}
