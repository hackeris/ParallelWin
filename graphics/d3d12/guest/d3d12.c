/* Private diagnostic PE COM proxy. Only the enumerated graphics subset is
 * implemented. Unsupported methods report an error, invalidate the recorded
 * list or fail creation. Never register this DLL as a global runtime. */
#define COBJMACROS
#define WIDL_C_INLINE_WRAPPERS
#include <windows.h>
#include <initguid.h>
#include <d3d12.h>
#include <stdint.h>
#include <stddef.h>
#include "protocol.h"
#include "com-methods.h"

typedef struct pw12_req req;
typedef struct pw12_reply reply;
typedef struct pw12_cmd cmd;
typedef struct obj obj;
#define O ((obj *)This)
#define LOST ((HRESULT)0x887a0005u)
#define UNSUPPORTED ((HRESULT)0x887a0004u)
#define TRY(expr)                                                                                              \
    do {                                                                                                       \
        HRESULT _hr = (expr);                                                                                  \
        if (FAILED(_hr))                                                                                       \
            return _hr;                                                                                        \
    } while (0)
#define MAKE(what, key)                                                                                        \
    (req) {                                                                                                    \
        .op = (what), .id = (key)                                                                              \
    }
#define TAG 0x62723132u
#define RTV_BASE 0x5057000000000000ull
static SRWLOCK transport_lock = SRWLOCK_INIT, device_lock = SRWLOCK_INIT;
static obj *active_device;
static obj *rtv_heaps[PW12_MAX_OBJECTS], *mapped_buffers[PW12_MAX_OBJECTS];
static _Atomic int pw_fault;
struct obj {
    void *table;
    uint32_t tag, kind, id;
    volatile LONG refs;
    obj *owner;
    const IID *iid;
    _Atomic HRESULT fault;
    WCHAR *name;
    union {
        struct {
            UINT nodes, strides[4];
        } dev;
        D3D12_COMMAND_QUEUE_DESC queue;
        volatile LONG recording;
        struct {
            D3D12_DESCRIPTOR_HEAP_DESC desc;
            uint32_t target[PW12_MAX_RTV];
        } heap;
        struct {
            D3D12_RESOURCE_DESC desc;
            D3D12_HEAP_PROPERTIES heap;
            uint8_t *data;
            unsigned maps;
        } resource;
        struct {
            cmd *commands;
            uint32_t count;
            BOOL closed;
            obj *recording_allocator;
        } list;
    };
};
static void *alloc_bytes(size_t n) {
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n);
}
static void free_bytes(void *p) {
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}
extern int pw12_transport(const void *, uint32_t, void *, uint32_t *);
static HRESULT send_bytes(req r, const void *items, uint32_t n, reply *result, void *data) {
    r.magic = PW12_QUERY;
    r.version = PW12_VERSION;
    if (r.op == PW12_EXECUTE && (!items || r.a[1] > PW12_MAX_COMMANDS))
        return E_INVALIDARG;
    if (n > PW12_MAX_READ || (!items && n))
        return E_INVALIDARG;
    uint32_t bytes = sizeof(r) + n;
    uint32_t count = sizeof(reply) + (r.op == PW12_MAP ? (uint32_t)r.y : 0);
    if (r.op == PW12_SERIALIZE)
        count = PW12_MAX_BYTES;
    if (count > PW12_MAX_BYTES)
        return E_INVALIDARG;
    void *msg = &r;
    reply scratch, *resp = &scratch;
    if (items) {
        msg = alloc_bytes(bytes);
        if (!msg)
            return E_OUTOFMEMORY;
        memcpy(msg, &r, sizeof(r));
        memcpy((char *)msg + sizeof(r), items, bytes - sizeof(r));
    }
    if (count > sizeof(reply)) {
        resp = alloc_bytes(count);
        if (!resp) {
            if (items)
                free_bytes(msg);
            return E_OUTOFMEMORY;
        }
    }
    uint32_t got = count;
    AcquireSRWLockExclusive(&transport_lock);
    int ok = pw12_transport(msg, bytes, resp, &got);
    ReleaseSRWLockExclusive(&transport_lock);
    HRESULT hr = LOST;
    if (ok && got >= sizeof(*resp) && resp->magic == PW12_QUERY && resp->version == PW12_VERSION) {
        hr = (HRESULT)resp->hr;
        if (SUCCEEDED(hr)) {
            if (r.op == PW12_SERIALIZE && got <= count && got > sizeof(reply)) {
                count = got;
                resp->a[0] = got - sizeof(reply);
            }
            if (got != count)
                hr = LOST;
            else {
                if (result)
                    *result = *resp;
                if (data)
                    memcpy(data, resp + 1, count - sizeof(*resp));
            }
        }
    }
    if (hr == LOST)
        pw_fault = 1;
    if (resp != &scratch)
        free_bytes(resp);
    if (items)
        free_bytes(msg);
    return hr;
}
static HRESULT rpc(req r, reply *out) {
    return send_bytes(r, NULL, 0, out, NULL);
}
static HRESULT publish(obj *resource, uint64_t start, uint64_t end) {
    if (start > end || end > resource->resource.desc.Width)
        return E_INVALIDARG;
    if (start == end)
        return S_OK;
    req r = MAKE(PW12_PUBLISH, resource->id);
    r.x = start;
    return send_bytes(r, resource->resource.data + start, (uint32_t)(end - start), NULL, NULL);
}
static BOOL kind_of(const void *p, unsigned kind) {
    const obj *v = p;
    return v && v->tag == TAG && v->kind == kind;
}
static HRESULT set_name(obj *v, const WCHAR *name) {
    WCHAR *label = NULL;
    if (name) {
        size_t bytes = (lstrlenW(name) + 1ull) * sizeof(WCHAR);
        if (bytes > 131072)
            return E_INVALIDARG;
        label = alloc_bytes(bytes);
        if (!label)
            return E_OUTOFMEMORY;
        memcpy(label, name, bytes);
    }
    free_bytes(v->name);
    v->name = label;
    return S_OK;
}
static void unsupported(obj *v, const char *entry, BOOL record) {
    OutputDebugStringA(entry);
    if (record)
        v->fault = E_NOTIMPL;
}
static ULONG retain(obj *v) {
    return InterlockedIncrement(&v->refs);
}
static ULONG release(obj *v);
/* Recording stays local until submission. Reserve an allocator for exactly
 * one open command list. Close releases that reservation even on failure. */
static void end_recording(obj *v) {
    obj *allocator = v->list.recording_allocator;
    if (!allocator)
        return;
    v->list.recording_allocator = NULL;
    InterlockedExchange(&allocator->recording, 0);
    release(allocator);
}
static ULONG release(obj *v) {
    if (v->kind == PW12_DEVICE)
        AcquireSRWLockExclusive(&device_lock);
    LONG refs = InterlockedDecrement(&v->refs);
    if (v->kind == PW12_DEVICE) {
        if (!refs)
            active_device = NULL;
        ReleaseSRWLockExclusive(&device_lock);
    }
    if (refs)
        return refs;
    if (v->kind == PW12_HEAP)
        rtv_heaps[v->id % 256] = NULL;
    if (v->kind == PW12_LIST) {
        end_recording(v);
        free_bytes(v->list.commands);
    }
    if (v->kind == PW12_READBACK || v->kind == PW12_UPLOAD) {
        mapped_buffers[v->id % 256] = NULL;
        free_bytes(v->resource.data);
    }
    if (v->kind != PW12_DEVICE)
        rpc(MAKE(PW12_FREE, v->id), NULL);
    obj *parent = v->owner;
    v->tag = 0;
    free_bytes(v->name);
    free_bytes(v);
    if (parent)
        release(parent);
    return 0;
}
static int supports(unsigned kind, const IID *exact, REFIID wanted) {
    if (!wanted)
        return 0;
    if (IsEqualIID(wanted, exact) || IsEqualIID(wanted, &IID_IUnknown) || IsEqualIID(wanted, &IID_ID3D12Object))
        return 1;
    if (kind == PW12_DEVICE)
        return 0;
    if (IsEqualIID(wanted, &IID_ID3D12DeviceChild))
        return 1;
    if (kind == PW12_ROOT)
        return 0;
    if (kind == PW12_LIST)
        return IsEqualIID(wanted, &IID_ID3D12CommandList);
    return IsEqualIID(wanted, &IID_ID3D12Pageable);
}
static HRESULT query(obj *v, REFIID iid, void **result) {
    if (!result)
        return E_POINTER;
    *result = NULL;
    if (!supports(v->kind, v->iid, iid))
        return E_NOINTERFACE;
    retain(v);
    *result = v;
    return S_OK;
}
static HRESULT object_bytes(obj *dev, req r, void *table, const IID *exact, REFIID wanted, void **out,
                            const void *bytes, uint32_t n) {
    if (out)
        *out = NULL;
    if (!supports(r.op, exact, wanted))
        return E_NOINTERFACE;
    r.id = dev->id;
    reply res;
    TRY(send_bytes(r, bytes, n, &res, NULL));
    if (!res.id || res.id % 256 >= PW12_MAX_OBJECTS)
        return LOST;
    obj *v = out ? alloc_bytes(sizeof(*v)) : NULL;
    if (!v) {
        rpc(MAKE(PW12_FREE, res.id), NULL);
        return out ? E_OUTOFMEMORY : S_FALSE;
    }
    v->table = table;
    v->tag = TAG;
    v->kind = r.op;
    v->id = res.id;
    v->owner = dev;
    v->refs = 1;
    v->iid = exact;
    retain(dev);
    *out = v;
    return S_OK;
}
#define CHILD(k, a, b, c) object_bytes(O, a, &table_##k, &IID_ID3D12##k, b, c, NULL, 0)
HRESULT WINAPI D3D12CreateDevice(IUnknown *adapter, D3D_FEATURE_LEVEL minimum_level, REFIID iid, void **out) {
    if (out)
        *out = NULL;
    if (minimum_level != D3D_FEATURE_LEVEL_11_0)
        return UNSUPPORTED;
    if (adapter) {
        /* Only the adjacent test DXGI module may attest that this LUID is
         * the default physical adapter. Never select WARP by accident. */
        HMODULE mod = NULL;
        WCHAR path[32768];
        UINT index = ~0u;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                (LPCWSTR)(uintptr_t)D3D12CreateDevice, &mod))
            return UNSUPPORTED;
        DWORD n = GetModuleFileNameW(mod, path, 32768);
        if (!n || n >= 32756)
            return UNSUPPORTED;
        WCHAR *leaf = wcsrchr(path, 0x5c);
        if (!leaf)
            return UNSUPPORTED;
        wcscpy(leaf + 1, L"dxgi.dll");
        HMODULE dxgi = GetModuleHandleW(path);
        if (!dxgi)
            return UNSUPPORTED;
        typedef HRESULT(WINAPI * identify_fn)(IUnknown *, UINT *);
        identify_fn identify = (identify_fn)(uintptr_t)GetProcAddress(dxgi, "ParallelWinDXGIAdapterV1");
        if (!identify || identify(adapter, &index) != S_OK || index)
            return UNSUPPORTED;
    }
    if (!supports(PW12_DEVICE, &IID_ID3D12Device, iid))
        return E_NOINTERFACE;
    AcquireSRWLockExclusive(&device_lock);
    HRESULT hr = S_OK;
    if (active_device) {
        if (out)
            hr = query(active_device, iid, out);
        else
            hr = S_FALSE;
    } else {
        reply ret;
        req r = MAKE(PW12_DEVICE, 0);
        r.a[0] = minimum_level;
        hr = rpc(r, &ret);
        if (SUCCEEDED(hr)) {
            if (!out)
                hr = S_FALSE;
            else {
                obj *v = alloc_bytes(sizeof(*v));
                if (!v)
                    hr = E_OUTOFMEMORY;
                else {
                    v->table = &table_Device;
                    v->iid = &IID_ID3D12Device;
                    v->tag = TAG;
                    v->kind = PW12_DEVICE;
                    v->id = ret.id;
                    v->refs = 1;
                    v->dev.nodes = ret.a[0];
                    memcpy(v->dev.strides, ret.a + 1, sizeof(v->dev.strides));
                    *out = active_device = v;
                }
            }
        }
    }
    ReleaseSRWLockExclusive(&device_lock);
    return hr;
}
static UINT STDMETHODCALLTYPE Device_GetNodeCount(ID3D12Device *This) {
    return O->dev.nodes;
}
static UINT STDMETHODCALLTYPE
Device_GetDescriptorHandleIncrementSize(ID3D12Device *This, D3D12_DESCRIPTOR_HEAP_TYPE descriptor_heap_type) {
    return (unsigned)descriptor_heap_type < 4 ? O->dev.strides[descriptor_heap_type] : 0;
}
static HRESULT STDMETHODCALLTYPE Device_GetDeviceRemovedReason(ID3D12Device *This) {
    if (pw_fault)
        return LOST;
    if (FAILED(O->fault))
        return O->fault;
    return rpc(MAKE(PW12_GET_REMOVAL, O->id), NULL);
}
static HRESULT STDMETHODCALLTYPE Device_CreateCommandQueue(ID3D12Device *This,
                                                           const D3D12_COMMAND_QUEUE_DESC *desc, REFIID riid,
                                                           void **command_queue) {
    if (!desc || desc->Type != D3D12_COMMAND_LIST_TYPE_DIRECT || desc->Priority || desc->Flags ||
        desc->NodeMask > 1)
        return UNSUPPORTED;
    req r = MAKE(PW12_QUEUE, 0);
    r.a[0] = desc->NodeMask;
    HRESULT hr = CHILD(CommandQueue, r, riid, command_queue);
    if (hr == S_OK)
        ((obj *)*command_queue)->queue = *desc;
    return hr;
}
static HRESULT STDMETHODCALLTYPE Device_CreateCommandAllocator(ID3D12Device *This, D3D12_COMMAND_LIST_TYPE type,
                                                               REFIID riid, void **command_allocator) {
    if (type != D3D12_COMMAND_LIST_TYPE_DIRECT)
        return UNSUPPORTED;
    return CHILD(CommandAllocator, MAKE(PW12_ALLOC, 0), riid, command_allocator);
}
static HRESULT STDMETHODCALLTYPE Device_CreateCommandList(ID3D12Device *This, UINT node_mask,
                                                          D3D12_COMMAND_LIST_TYPE type,
                                                          ID3D12CommandAllocator *command_allocator,
                                                          ID3D12PipelineState *initial_pipeline_state,
                                                          REFIID riid, void **command_list) {
    if (command_list)
        *command_list = NULL;
    if (type != D3D12_COMMAND_LIST_TYPE_DIRECT || node_mask > 1)
        return UNSUPPORTED;
    if (initial_pipeline_state && !kind_of(initial_pipeline_state, PW12_GRAPHICS) &&
        !kind_of(initial_pipeline_state, PW12_COMPUTE))
        return E_INVALIDARG;
    if (!kind_of(command_allocator, PW12_ALLOC))
        return E_INVALIDARG;
    obj *owner = (obj *)command_allocator;
    if (InterlockedCompareExchange(&owner->recording, 1, 0))
        return E_INVALIDARG;
    req r = MAKE(PW12_LIST, 0);
    r.a[0] = ((obj *)command_allocator)->id;
    r.a[1] = node_mask;
    r.a[2] = initial_pipeline_state ? ((obj *)initial_pipeline_state)->id : 0;
    HRESULT hr = CHILD(GraphicsCommandList, r, riid, command_list);
    if (hr == S_OK) {
        obj *v = *command_list;
        retain(owner);
        v->list.recording_allocator = owner;
        v->list.commands = alloc_bytes(PW12_MAX_COMMANDS * sizeof(cmd));
        if (!v->list.commands) {
            release(v);
            *command_list = NULL;
            return E_OUTOFMEMORY;
        }
    } else {
        InterlockedExchange(&owner->recording, 0);
    }
    return hr;
}
static HRESULT STDMETHODCALLTYPE Device_CreateFence(ID3D12Device *This, UINT64 initial_value,
                                                    D3D12_FENCE_FLAGS flags, REFIID riid, void **fence) {
    if (flags != D3D12_FENCE_FLAG_NONE)
        return UNSUPPORTED;
    req r = MAKE(PW12_FENCE, 0);
    r.x = initial_value;
    return CHILD(Fence, r, riid, fence);
}
static HRESULT STDMETHODCALLTYPE Device_CreateDescriptorHeap(ID3D12Device *This,
                                                             const D3D12_DESCRIPTOR_HEAP_DESC *desc,
                                                             REFIID riid, void **descriptor_heap) {
    if (!desc || desc->Type != D3D12_DESCRIPTOR_HEAP_TYPE_RTV || !desc->NumDescriptors ||
        desc->NumDescriptors > PW12_MAX_RTV || desc->Flags || desc->NodeMask > 1)
        return UNSUPPORTED;
    req r = MAKE(PW12_HEAP, 0);
    r.a[0] = desc->NodeMask;
    r.a[1] = desc->NumDescriptors;
    HRESULT hr = CHILD(DescriptorHeap, r, riid, descriptor_heap);
    if (hr == S_OK) {
        obj *v = *descriptor_heap;
        v->heap.desc = *desc;
        rtv_heaps[v->id % 256] = v;
    }
    return hr;
}
static obj *lookup_rtv(D3D12_CPU_DESCRIPTOR_HANDLE cpu, uint32_t *index) {
    uint32_t id = (uint32_t)(cpu.ptr >> 16), offset = (uint32_t)(cpu.ptr & 65535);
    if ((cpu.ptr >> 48) != (RTV_BASE >> 48) || id % 256 >= PW12_MAX_OBJECTS)
        return NULL;
    obj *heap = rtv_heaps[id % 256];
    if (!heap || heap->id != id)
        return NULL;
    UINT stride = heap->owner->dev.strides[D3D12_DESCRIPTOR_HEAP_TYPE_RTV];
    if (!stride || offset % stride || offset / stride >= heap->heap.desc.NumDescriptors)
        return NULL;
    *index = offset / stride;
    return heap;
}
static void STDMETHODCALLTYPE Device_CreateRenderTargetView(ID3D12Device *This, ID3D12Resource *resource,
                                                            const D3D12_RENDER_TARGET_VIEW_DESC *desc,
                                                            D3D12_CPU_DESCRIPTOR_HANDLE descriptor) {
    uint32_t index = 0;
    obj *heap = lookup_rtv(descriptor, &index);
    if (!heap || !kind_of(resource, PW12_IMAGE) ||
        (desc && (desc->Format != ((obj *)resource)->resource.desc.Format ||
                  desc->ViewDimension != D3D12_RTV_DIMENSION_TEXTURE2D || desc->Texture2D.MipSlice ||
                  desc->Texture2D.PlaneSlice))) {
        O->fault = E_INVALIDARG;
        return;
    }
    heap->heap.target[index] = ((obj *)resource)->id;
}
static BOOL simple_resource(const D3D12_RESOURCE_DESC *d) {
    return d && d->Width && d->Height && !d->Alignment && d->DepthOrArraySize == 1 && d->MipLevels == 1 &&
           d->SampleDesc.Count == 1 && !d->SampleDesc.Quality;
}
static BOOL valid_image(const D3D12_RESOURCE_DESC *d) {
    return simple_resource(d) && d->Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
           d->Width <= PW12_MAX_DIMENSION && d->Height <= PW12_MAX_DIMENSION &&
           d->Layout == D3D12_TEXTURE_LAYOUT_UNKNOWN &&
           (d->Format == DXGI_FORMAT_R8G8B8A8_UNORM || d->Format == DXGI_FORMAT_B8G8R8A8_UNORM) &&
           d->Flags == D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
}
static HRESULT STDMETHODCALLTYPE Device_CreateCommittedResource(
    ID3D12Device *This, const D3D12_HEAP_PROPERTIES *heap_properties, D3D12_HEAP_FLAGS heap_flags,
    const D3D12_RESOURCE_DESC *desc, D3D12_RESOURCE_STATES initial_state,
    const D3D12_CLEAR_VALUE *optimized_clear_value, REFIID riid, void **resource) {
    if (!heap_properties || !simple_resource(desc) || heap_flags || optimized_clear_value ||
        heap_properties->CreationNodeMask > 1 || heap_properties->VisibleNodeMask > 1 ||
        heap_properties->CPUPageProperty || heap_properties->MemoryPoolPreference)
        return UNSUPPORTED;
    req r = {0};
    if (heap_properties->Type == D3D12_HEAP_TYPE_DEFAULT &&
        (initial_state == D3D12_RESOURCE_STATE_RENDER_TARGET ||
         initial_state == D3D12_RESOURCE_STATE_PRESENT) &&
        valid_image(desc)) {
        r.op = PW12_IMAGE;
        r.a[0] = (uint32_t)desc->Width;
        r.a[1] = desc->Height;
        r.a[2] = desc->Format;
        r.a[3] = initial_state;
    } else if (heap_properties->Type == D3D12_HEAP_TYPE_READBACK &&
               initial_state == D3D12_RESOURCE_STATE_COPY_DEST &&
               desc->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER && desc->Width <= PW12_MAX_READ &&
               desc->Height == 1 && desc->Format == DXGI_FORMAT_UNKNOWN &&
               desc->Layout == D3D12_TEXTURE_LAYOUT_ROW_MAJOR && !desc->Flags) {
        r.op = PW12_READBACK;
        r.x = desc->Width;
    } else if (desc->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER && desc->Width <= PW12_MAX_READ &&
               desc->Height == 1 && desc->Layout == D3D12_TEXTURE_LAYOUT_ROW_MAJOR &&
               desc->Format == DXGI_FORMAT_UNKNOWN) {
        if (heap_properties->Type == D3D12_HEAP_TYPE_UPLOAD &&
            initial_state == D3D12_RESOURCE_STATE_GENERIC_READ && !desc->Flags)
            r.op = PW12_UPLOAD;
        else if (heap_properties->Type == D3D12_HEAP_TYPE_DEFAULT &&
                 initial_state == D3D12_RESOURCE_STATE_UNORDERED_ACCESS &&
                 desc->Flags == D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)
            r.op = PW12_BUFFER;
        else
            return UNSUPPORTED;
        r.x = desc->Width;
    } else
        return UNSUPPORTED;
    HRESULT hr = CHILD(Resource, r, riid, resource);
    if (hr == S_OK) {
        obj *v = *resource;
        v->resource.desc = *desc;
        v->resource.heap = *heap_properties;
    }
    return hr;
}
static void STDMETHODCALLTYPE Device_GetCopyableFootprints(ID3D12Device *This, const D3D12_RESOURCE_DESC *desc,
                                                           UINT first_sub_resource, UINT sub_resource_count,
                                                           UINT64 base_offset,
                                                           D3D12_PLACED_SUBRESOURCE_FOOTPRINT *layouts,
                                                           UINT *row_count, UINT64 *row_size,
                                                           UINT64 *total_bytes) {
    if (total_bytes)
        *total_bytes = UINT64_MAX;
    if (!valid_image(desc) || first_sub_resource || sub_resource_count != 1)
        return;
    req r = MAKE(PW12_FOOTPRINT, O->id);
    r.a[0] = (uint32_t)desc->Width;
    r.a[1] = desc->Height;
    r.a[2] = desc->Format;
    r.x = base_offset;
    reply out;
    if (FAILED(rpc(r, &out)))
        return;
    if (layouts)
        *layouts = (D3D12_PLACED_SUBRESOURCE_FOOTPRINT){.Offset = base_offset,
                                                        .Footprint = {.Format = desc->Format,
                                                                      .Width = (UINT)desc->Width,
                                                                      .Height = desc->Height,
                                                                      .Depth = 1,
                                                                      .RowPitch = out.a[1]}};
    if (row_count)
        *row_count = out.a[0];
    if (row_size)
        *row_size = out.x;
    if (total_bytes)
        *total_bytes = out.y;
}
static HRESULT STDMETHODCALLTYPE CommandAllocator_Reset(ID3D12CommandAllocator *This) {
    if (InterlockedCompareExchange(&O->recording, -1, 0))
        return E_FAIL;
    HRESULT hr = rpc(MAKE(PW12_RESET_ALLOC, O->id), NULL);
    InterlockedExchange(&O->recording, 0);
    return hr;
}
static D3D12_COMMAND_LIST_TYPE STDMETHODCALLTYPE GraphicsCommandList_GetType(ID3D12GraphicsCommandList *This) {
    return D3D12_COMMAND_LIST_TYPE_DIRECT;
}
static HRESULT STDMETHODCALLTYPE GraphicsCommandList_Close(ID3D12GraphicsCommandList *This) {
    if (O->list.closed)
        return E_FAIL;
    O->list.closed = TRUE;
    end_recording(O);
    return O->fault;
}
static HRESULT STDMETHODCALLTYPE GraphicsCommandList_Reset(ID3D12GraphicsCommandList *This,
                                                           ID3D12CommandAllocator *allocator,
                                                           ID3D12PipelineState *initial_state) {
    if (!O->list.closed)
        return E_FAIL;
    if (FAILED(O->fault))
        return O->fault;
    if (!kind_of(allocator, PW12_ALLOC))
        return E_INVALIDARG;
    if (initial_state && !kind_of(initial_state, PW12_GRAPHICS) && !kind_of(initial_state, PW12_COMPUTE))
        return E_INVALIDARG;
    req r = MAKE(PW12_RESET_LIST, O->id);
    r.a[0] = ((obj *)allocator)->id;
    r.a[1] = initial_state ? ((obj *)initial_state)->id : 0;
    obj *owner = (obj *)allocator;
    if (InterlockedCompareExchange(&owner->recording, 1, 0))
        return E_INVALIDARG;
    HRESULT hr = rpc(r, NULL);
    if (FAILED(hr)) {
        InterlockedExchange(&owner->recording, 0);
        return hr;
    }
    retain(owner);
    O->list.recording_allocator = owner;
    O->list.count = 0;
    O->list.closed = FALSE;
    return O->fault = S_OK;
}
static cmd *record(obj *list, unsigned op) {
    if (list->list.closed || list->list.count >= PW12_MAX_COMMANDS || FAILED(list->fault)) {
        list->fault = E_INVALIDARG;
        return NULL;
    }
    cmd *c = &list->list.commands[list->list.count++];
    *c = (cmd){.op = op};
    return c;
}
static void STDMETHODCALLTYPE GraphicsCommandList_ClearRenderTargetView(ID3D12GraphicsCommandList *This,
                                                                        D3D12_CPU_DESCRIPTOR_HANDLE rtv,
                                                                        const FLOAT color[4], UINT rect_count,
                                                                        const D3D12_RECT *rects) {
    uint32_t index = 0;
    obj *heap = lookup_rtv(rtv, &index);
    if (!heap || !heap->heap.target[index] || !color || rect_count) {
        O->fault = E_INVALIDARG;
        return;
    }
    cmd *c = record(O, PW12_CLEAR);
    if (!c)
        return;
    c->id = heap->heap.target[index];
    c->other = heap->id;
    c->aux = index;
    memcpy(c->rgba, color, sizeof(c->rgba));
}
static void STDMETHODCALLTYPE GraphicsCommandList_ResourceBarrier(ID3D12GraphicsCommandList *This,
                                                                  UINT barrier_count,
                                                                  const D3D12_RESOURCE_BARRIER *barriers) {
    if (!barriers || barrier_count > PW12_MAX_COMMANDS) {
        O->fault = E_INVALIDARG;
        return;
    }
    for (UINT i = 0; i < barrier_count; ++i) {
        const D3D12_RESOURCE_BARRIER *b = barriers + i;
        if (b->Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION || b->Flags ||
            (b->Transition.Subresource &&
             b->Transition.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) ||
            (!kind_of(b->Transition.pResource, PW12_IMAGE) && !kind_of(b->Transition.pResource, PW12_BUFFER))) {
            O->fault = E_INVALIDARG;
            return;
        }
        cmd *c = record(O, PW12_TRANSITION);
        if (!c)
            return;
        c->id = ((obj *)b->Transition.pResource)->id;
        c->a[0] = b->Transition.StateBefore;
        c->a[1] = b->Transition.StateAfter;
    }
}
static void STDMETHODCALLTYPE GraphicsCommandList_CopyTextureRegion(ID3D12GraphicsCommandList *This,
                                                                    const D3D12_TEXTURE_COPY_LOCATION *dst,
                                                                    UINT dst_x, UINT dst_y, UINT dst_z,
                                                                    const D3D12_TEXTURE_COPY_LOCATION *src,
                                                                    const D3D12_BOX *src_box) {
    if (!src || !dst || src_box || dst_x || dst_y || dst_z ||
        src->Type != D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX ||
        dst->Type != D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT || src->SubresourceIndex ||
        !kind_of(src->pResource, PW12_IMAGE) || !kind_of(dst->pResource, PW12_READBACK)) {
        O->fault = E_INVALIDARG;
        return;
    }
    const D3D12_SUBRESOURCE_FOOTPRINT *f = &dst->PlacedFootprint.Footprint;
    obj *img = (obj *)src->pResource;
    if (f->Format != img->resource.desc.Format || f->Width != img->resource.desc.Width ||
        f->Height != img->resource.desc.Height || f->Depth != 1) {
        O->fault = E_INVALIDARG;
        return;
    }
    cmd *c = record(O, PW12_COPY_TEXTURE);
    if (!c)
        return;
    c->id = img->id;
    c->other = ((obj *)dst->pResource)->id;
    c->offset = dst->PlacedFootprint.Offset;
    c->a[0] = f->RowPitch;
}
static D3D12_COMMAND_QUEUE_DESC *STDMETHODCALLTYPE CommandQueue_GetDesc(ID3D12CommandQueue *This,
                                                                        D3D12_COMMAND_QUEUE_DESC *__ret) {
    *__ret = O->queue;
    return __ret;
}
static void STDMETHODCALLTYPE CommandQueue_ExecuteCommandLists(ID3D12CommandQueue *This,
                                                               UINT command_list_count,
                                                               ID3D12CommandList *const *command_lists) {
    if (!command_lists || command_list_count != 1 || !kind_of(command_lists[0], PW12_LIST)) {
        O->fault = E_INVALIDARG;
        return;
    }
    obj *l = (obj *)command_lists[0];
    if (FAILED(l->fault) || !l->list.closed) {
        O->fault = E_INVALIDARG;
        return;
    }
    req r = MAKE(PW12_EXECUTE, O->id);
    r.a[0] = l->id;
    r.a[1] = l->list.count;
    uint8_t sent[PW12_MAX_OBJECTS] = {0};
    for (unsigned i = 0; i < l->list.count; ++i) {
        cmd *c = &l->list.commands[i];
        if ((c->op != PW12_ADDRESS && c->op != PW12_COPY_BUFFER && c->op != PW12_VERTEX_BUFFER) ||
            c->id % 256 >= PW12_MAX_OBJECTS)
            continue;
        obj *v = mapped_buffers[c->id % 256];
        if (v && v->kind == PW12_UPLOAD && v->id == c->id && !sent[c->id % 256]) {
            O->fault = publish(v, 0, v->resource.desc.Width);
            if (FAILED(O->fault))
                return;
            sent[c->id % 256] = 1;
        }
    }
    O->fault = send_bytes(r, l->list.commands, l->list.count * sizeof(cmd), NULL, NULL);
}
static HRESULT STDMETHODCALLTYPE CommandQueue_Signal(ID3D12CommandQueue *This, ID3D12Fence *fence,
                                                     UINT64 value) {
    if (FAILED(O->fault))
        return O->fault;
    if (!kind_of(fence, PW12_FENCE))
        return E_INVALIDARG;
    req r = MAKE(PW12_SIGNAL, O->id);
    r.a[0] = ((obj *)fence)->id;
    r.x = value;
    return rpc(r, NULL);
}
static UINT64 STDMETHODCALLTYPE Fence_GetCompletedValue(ID3D12Fence *This) {
    reply out;
    return SUCCEEDED(rpc(MAKE(PW12_COMPLETED, O->id), &out)) ? out.x : UINT64_MAX;
}
static HRESULT STDMETHODCALLTYPE Fence_Signal(ID3D12Fence *This, UINT64 value) {
    req r = MAKE(PW12_SIGNAL_CPU, O->id);
    r.x = value;
    return rpc(r, NULL);
}
static D3D12_RESOURCE_DESC *STDMETHODCALLTYPE Resource_GetDesc(ID3D12Resource *This,
                                                               D3D12_RESOURCE_DESC *__ret) {
    *__ret = O->resource.desc;
    return __ret;
}
static HRESULT STDMETHODCALLTYPE Resource_GetHeapProperties(ID3D12Resource *This,
                                                            D3D12_HEAP_PROPERTIES *heap_properties,
                                                            D3D12_HEAP_FLAGS *flags) {
    if (heap_properties)
        *heap_properties = O->resource.heap;
    if (flags)
        *flags = D3D12_HEAP_FLAG_NONE;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE Resource_Map(ID3D12Resource *This, UINT sub_resource,
                                              const D3D12_RANGE *read_range, void **data) {
    if (data)
        *data = NULL;
    if (sub_resource || (O->kind != PW12_READBACK && O->kind != PW12_UPLOAD) || !data)
        return E_INVALIDARG;
    uint64_t begin = read_range ? read_range->Begin : 0,
             end = read_range ? read_range->End : O->resource.desc.Width;
    if (end > O->resource.desc.Width || begin > end)
        return E_INVALIDARG;
    if (!O->resource.data)
        O->resource.data = alloc_bytes((size_t)O->resource.desc.Width);
    if (!O->resource.data)
        return E_OUTOFMEMORY;
    if (end > begin && O->kind == PW12_READBACK) {
        req r = MAKE(PW12_MAP, O->id);
        r.x = begin;
        r.y = end - begin;
        TRY(send_bytes(r, NULL, 0, NULL, O->resource.data + begin));
    }
    *data = O->resource.data;
    O->resource.maps++;
    mapped_buffers[O->id % 256] = O;
    return S_OK;
}
static void STDMETHODCALLTYPE Resource_Unmap(ID3D12Resource *This, UINT sub_resource,
                                             const D3D12_RANGE *written_range) {
    if (sub_resource || (O->kind != PW12_READBACK && O->kind != PW12_UPLOAD) || !O->resource.maps) {
        O->fault = E_INVALIDARG;
        return;
    }
    if (O->kind == PW12_UPLOAD) {
        O->fault = publish(O, written_range ? written_range->Begin : 0,
                           written_range ? written_range->End : O->resource.desc.Width);
        if (FAILED(O->fault))
            O->owner->fault = O->fault;
    } else if (!written_range || written_range->End > written_range->Begin)
        O->fault = E_NOTIMPL;
    if (!--O->resource.maps) {
        mapped_buffers[O->id % 256] = NULL;
        if (O->kind == PW12_READBACK) {
            free_bytes(O->resource.data);
            O->resource.data = NULL;
        }
    }
}
static D3D12_DESCRIPTOR_HEAP_DESC *STDMETHODCALLTYPE DescriptorHeap_GetDesc(ID3D12DescriptorHeap *This,
                                                                            D3D12_DESCRIPTOR_HEAP_DESC *__ret) {
    *__ret = O->heap.desc;
    return __ret;
}
static D3D12_CPU_DESCRIPTOR_HANDLE *STDMETHODCALLTYPE DescriptorHeap_GetCPUDescriptorHandleForHeapStart(
    ID3D12DescriptorHeap *This, D3D12_CPU_DESCRIPTOR_HANDLE *__ret) {
    __ret->ptr = RTV_BASE | ((uint64_t)O->id << 16);
    return __ret;
}
static D3D12_GPU_DESCRIPTOR_HANDLE *STDMETHODCALLTYPE DescriptorHeap_GetGPUDescriptorHandleForHeapStart(
    ID3D12DescriptorHeap *This, D3D12_GPU_DESCRIPTOR_HANDLE *__ret) {
    __ret->ptr = 0;
    return __ret;
}
/* DXGI uses opaque IDs only. A foreign COM object is recognized by its
 * vtable pointer before reading any of the private object fields. */
HRESULT WINAPI ParallelWinD3D12ObjectV1(IUnknown *object, UINT kind, UINT *id) {
    if (!id)
        return E_POINTER;
    *id = 0;
    if (!object)
        return E_INVALIDARG;
    void *table = kind == PW12_QUEUE   ? (void *)&table_CommandQueue
                  : kind == PW12_IMAGE ? (void *)&table_Resource
                                       : NULL;
    if (!table || (const void *)object->lpVtbl != table || !kind_of(object, kind))
        return E_NOINTERFACE;
    *id = ((obj *)object)->id;
    return S_OK;
}
#include "guest-pipeline.inc"
#include "guest-events.inc"
#include "com-tables.h"
