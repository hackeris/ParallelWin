/* Private diagnostic PE COM proxy. Only the enumerated graphics subset is
 * implemented. Unsupported methods report an error, invalidate the recorded
 * list or fail creation. Never register this DLL as a global runtime. */
#define COBJMACROS
#define WIDL_C_INLINE_WRAPPERS
#include <windows.h>
#include <initguid.h>
#include <d3d12.h>
#include <stdint.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include "protocol.h"
#include "formats.h"
#include "queue.h"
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
/* Opaque handles contain a tag, all 32 generation and slot bits, and a
 * byte offset. Offsets in a 16K heap can exceed the old 16-bit field. */
#define CPU_BASE 0x5000000000000000ull
#define GPU_BASE 0x5100000000000000ull
#define DESCRIPTOR_SHIFT 24u
#define DESCRIPTOR_BYTES (1u << DESCRIPTOR_SHIFT)
static SRWLOCK transport_lock = SRWLOCK_INIT, device_lock = SRWLOCK_INIT;
static obj *active_device;
/* All objects share the device's slot layout. Only the guest uses the
 * upper staging range, which cannot collide with IDs from the daemon. */
static unsigned object_slots = PW12_LEGACY_SLOTS, object_limit = PW12_LEGACY_OBJECTS;
static obj *descriptor_heaps[PW12_OBJECT_SLOTS];
static _Atomic(obj *) upload_sources[PW12_MAX_OBJECTS];
static uint32_t staging_generation[PW12_OBJECT_SLOTS - PW12_MAX_OBJECTS];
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
        struct pw12_table_layout layout;
        struct {
            UINT nodes, strides[4], features, sampled_blocks, resource_views;
            uint64_t typed_caps;
            unsigned storage_formats, filterable_storage, extra_features;
            D3D_SHADER_MODEL shader_model;
            D3D12_FEATURE_DATA_D3D12_OPTIONS1 wave;
        } dev;
        struct {
            D3D12_COMMAND_QUEUE_DESC desc;
            UINT64 frequency;
        } queue;
        struct {
            UINT count;
            D3D12_QUERY_HEAP_TYPE type;
        } queries;
        struct {
            UINT op, stride;
        } signature;
        struct {
            volatile LONG recording;
            _Atomic uint64_t epoch;
            D3D12_COMMAND_LIST_TYPE type;
        } allocator;
        struct {
            D3D12_DESCRIPTOR_HEAP_DESC desc;
            struct {
                uint32_t target;
                uint8_t read_only, color_format;
            } *attachments;
            struct pw12_range *bindings;
            struct pw12_sampler *samplers;
        } heap;
        struct {
            D3D12_RESOURCE_DESC desc;
            D3D12_HEAP_PROPERTIES heap;
            D3D12_HEAP_FLAGS heap_flags;
            uint8_t *data;
            SRWLOCK map_lock;
            _Atomic unsigned maps;
            uint64_t map_epoch;
            uint32_t synced_begin, synced_end;
        } resource;
        D3D12_HEAP_DESC memory_heap;
        struct {
            cmd *commands;
            uint32_t count, capacity;
            uint32_t active_query, active_index, active_type;
            BOOL closed;
            obj *recording_allocator, *bundle_allocator;
            struct bundle_use *uses;
            volatile LONG pending;
            D3D12_COMMAND_LIST_TYPE type;
            uint32_t allocator, initial_pso, heap, sampler_heap;
            BOOL heaps_set;
            uint64_t epoch, serial;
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
extern void *pw12_upload_buffer(void);
extern int pw12_transport(const void *, uint32_t, void *, uint32_t *);
struct upload_range {
    obj *resource;
    uint32_t begin, end;
    struct pw12_rows rows;
    uint64_t epoch;
};
static uint32_t range_payload(const struct upload_range *r) {
    if (!r->rows.pitch)
        return r->end - r->begin;
    return sizeof(struct pw12_rows) + ((r->end - r->begin - 1) / r->rows.pitch + 1) * r->rows.width;
}
static void pack_rows(uint8_t *dst, const uint8_t *src, uint32_t pitch, uint32_t width, uint32_t bytes) {
    for (unsigned i = 0; i < bytes / width; ++i)
        memcpy(dst + (size_t)i * width, src + (size_t)i * pitch, width);
}
static HRESULT send_packet(req r, const void *items, uint32_t n, const struct upload_range *ranges,
                           unsigned range_count, reply *result, void *data) {
    r.magic = PW12_QUERY;
    r.version = PW12_VERSION;
    if (r.op == PW12_EXECUTE && (!items || r.a[1] > PW12_MAX_COMMANDS))
        return E_INVALIDARG;
    BOOL shared = r.op == PW12_PUBLISH_SHARED;
    if (shared && (!n || range_count || result || data))
        return E_INVALIDARG;
    if (n > (shared ? PW12_UPLOAD_BYTES : PW12_MAX_READ) || (!items && n))
        return E_INVALIDARG;
    uint32_t bytes = sizeof(r) + n;
    if (range_count) {
        if (r.op != PW12_EXECUTE || range_count > r.a[1])
            return E_INVALIDARG;
        r.a[2] = range_count;
        bytes += range_count * sizeof(struct pw12_range);
        for (unsigned i = 0; i < range_count; ++i) {
            uint32_t size = range_payload(&ranges[i]);
            if (!size || bytes > PW12_MAX_BYTES || size > PW12_MAX_BYTES - bytes)
                return E_INVALIDARG;
            r.a[3] += size;
            bytes += size;
        }
    }
    uint32_t count = sizeof(reply) + (r.op == PW12_MAP ? (uint32_t)r.y : 0);
    if (count > PW12_MAX_BYTES)
        return E_INVALIDARG;
    reply scratch, *resp = &scratch;
    if (count > sizeof(reply)) {
        resp = alloc_bytes(count);
        if (!resp)
            return E_OUTOFMEMORY;
    }
    uint32_t got = count;
    /* The transport serializes all messages. Reuse a single bounded staging
     * area for variable payloads instead of allocating for each frame. */
    static uint8_t packet[PW12_MAX_BYTES];
    void *msg = &r;
    AcquireSRWLockExclusive(&transport_lock);
    if (shared) {
        /* Hold this lock until the reply. The host finishes its private
         * copy before signalling completion, so no second guest thread
         * can reuse the staging area while it is still being read. */
        uint8_t *dst = pw12_upload_buffer();
        if (!dst) {
            ReleaseSRWLockExclusive(&transport_lock);
            return S_FALSE;
        }
        if (r.a[0])
            pack_rows(dst, items, r.a[0], r.a[1], n);
        else
            memcpy(dst, items, n);
        r.y = n;
        bytes = sizeof(r);
    } else if (items) {
        msg = packet;
        memcpy(packet, &r, sizeof(r));
        if (r.op == PW12_PUBLISH_ROWS)
            pack_rows(packet + sizeof(r), items, r.a[0], r.a[1], n);
        else
            memcpy(packet + sizeof(r), items, n);
        uint8_t *headers = packet + sizeof(r) + n;
        uint8_t *dst = headers + range_count * sizeof(struct pw12_range);
        for (unsigned i = 0; i < range_count; i++) {
            const struct upload_range *u = ranges + i;
            uint32_t size = range_payload(u);
            struct pw12_range header = {u->resource->id, u->begin, size};
            const uint8_t *src = u->resource->resource.data + u->begin;
            if (u->rows.pitch) {
                header.size |= PW12_PACKED_ROWS;
                memcpy(dst, &u->rows, sizeof(u->rows));
                pack_rows(dst + sizeof(u->rows), src, u->rows.pitch, u->rows.width, size - sizeof(u->rows));
            } else
                memcpy(dst, src, size);
            memcpy(headers + i * sizeof(header), &header, sizeof(header));
            dst += size;
        }
    }
    int ok = pw12_transport(msg, bytes, resp, &got);
    ReleaseSRWLockExclusive(&transport_lock);
    HRESULT hr = LOST;
    if (ok && got >= sizeof(*resp) && resp->magic == PW12_QUERY && resp->version == PW12_VERSION) {
        hr = (HRESULT)resp->hr;
        if (SUCCEEDED(hr)) {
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
    return hr;
}
static HRESULT send_bytes(req r, const void *items, uint32_t n, reply *result, void *data) {
    return send_packet(r, items, n, NULL, 0, result, data);
}
static HRESULT rpc(req r, reply *out) {
    return send_bytes(r, NULL, 0, out, NULL);
}
/* Fragment on a complete row. An older host or an unavailable mapping
 * uses exactly the inline path, without changing the published interval. */
static HRESULT publish_part(obj *resource, uint64_t start, unsigned bytes, struct pw12_rows rows,
                            unsigned *sent) {
    BOOL shared = bytes > PW12_MAX_READ && (resource->owner->dev.features & PW12_SHARED_UPLOAD);
    unsigned unit = rows.pitch ? rows.width : 1;
    for (;;) {
        unsigned limit = shared ? PW12_UPLOAD_BYTES : PW12_MAX_READ;
        unsigned part = bytes > limit ? limit / unit * unit : bytes;
        req r = MAKE(PW12_PUBLISH, resource->id);
        r.op = shared ? PW12_PUBLISH_SHARED : rows.pitch ? PW12_PUBLISH_ROWS : PW12_PUBLISH;
        r.x = start;
        r.a[0] = rows.pitch;
        r.a[1] = rows.width;
        HRESULT hr = send_bytes(r, resource->resource.data + start, part, NULL, NULL);
        if (!shared || hr != S_FALSE) {
            *sent = part;
            return hr;
        }
        shared = FALSE;
    }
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
static void release_bundle_uses(obj *list, BOOL discard);
/* Recording stays local until submission. Reserve an allocator for exactly
 * one open command list. Close releases that reservation even on failure. */
static void end_recording(obj *v) {
    obj *allocator = v->list.recording_allocator;
    if (!allocator)
        return;
    v->list.recording_allocator = NULL;
    InterlockedExchange(&allocator->allocator.recording, 0);
    if (v->list.type == D3D12_COMMAND_LIST_TYPE_BUNDLE && v->list.closed)
        v->list.bundle_allocator = allocator;
    else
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
    BOOL staging = v->kind == PW12_HEAP && v->id % object_slots >= object_limit;
    if (v->kind == PW12_HEAP) {
        if (staging)
            AcquireSRWLockExclusive(&device_lock);
        descriptor_heaps[v->id % object_slots] = NULL;
        if (staging)
            ReleaseSRWLockExclusive(&device_lock);
        free_bytes(v->heap.bindings);
        free_bytes(v->heap.samplers);
        free_bytes(v->heap.attachments);
    }
    if (v->kind == PW12_LIST) {
        end_recording(v);
        release_bundle_uses(v, TRUE);
        if (v->list.bundle_allocator)
            release(v->list.bundle_allocator);
        free_bytes(v->list.commands);
    }
    if (v->kind == PW12_READBACK || v->kind == PW12_UPLOAD) {
        if (v->kind == PW12_UPLOAD)
            upload_sources[v->id % object_slots] = NULL;
        free_bytes(v->resource.data);
    }
    if (v->id && v->kind != PW12_DEVICE && !staging)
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
        return IsEqualIID(wanted, &IID_ID3D12Device1);
    if (IsEqualIID(wanted, &IID_ID3D12DeviceChild))
        return 1;
    if (kind == PW12_ROOT)
        return 0;
    if (kind == PW12_LIST)
        return IsEqualIID(wanted, &IID_ID3D12CommandList) ||
               IsEqualIID(wanted, &IID_ID3D12GraphicsCommandList1) ||
               IsEqualIID(wanted, &IID_ID3D12GraphicsCommandList2);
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
static void init_child(obj *v, obj *dev, void *table, const IID *exact, uint32_t kind, uint32_t id) {
    v->table = table;
    v->tag = TAG;
    v->kind = kind;
    v->id = id;
    v->owner = dev;
    v->refs = 1;
    v->iid = exact;
    retain(dev);
}
/* Keep small lists cheap. A large parent may grow when a bundle gets
 * spliced in, but no command spans allocations or refers to their address. */
static HRESULT reserve_commands(obj *list, unsigned extra) {
    unsigned limit = (list->owner->dev.features & PW12_LONG_LISTS) ? PW12_MAX_COMMANDS : PW12_INLINE_COMMANDS;
    if (extra > limit - list->list.count)
        return UNSUPPORTED;
    unsigned needed = list->list.count + extra;
    if (needed <= list->list.capacity)
        return S_OK;
    unsigned capacity = list->list.capacity;
    while (capacity < needed)
        capacity *= 2;
    cmd *commands = HeapReAlloc(GetProcessHeap(), 0, list->list.commands, capacity * sizeof(*commands));
    if (!commands)
        return E_OUTOFMEMORY;
    list->list.commands = commands;
    list->list.capacity = capacity;
    return S_OK;
}
#include "guest-bundle.inc"
static HRESULT object_bytes(obj *dev, req r, void *table, const IID *exact, REFIID wanted, void **out,
                            const void *bytes, uint32_t n) {
    if (out)
        *out = NULL;
    if (!supports(r.op, exact, wanted))
        return E_NOINTERFACE;
    r.id = dev->id;
    reply res;
    TRY(send_bytes(r, bytes, n, &res, NULL));
    if (!res.id || res.id % object_slots >= object_limit)
        return LOST;
    obj *v = out ? alloc_bytes(sizeof(*v)) : NULL;
    if (!v) {
        rpc(MAKE(PW12_FREE, res.id), NULL);
        return out ? E_OUTOFMEMORY : S_FALSE;
    }
    init_child(v, dev, table, exact, r.op, res.id);
    if (r.op == PW12_ROOT && (r.a[1] & PW12_TABLE_CBVS))
        memcpy(&v->layout, res.a, sizeof(v->layout));
    if (r.op == PW12_QUEUE && (dev->dev.features & PW12_TIMESTAMPS))
        v->queue.frequency = res.x;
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
        r.a[1] = PW12_BASE_SLOTS;
        r.a[2] = PW12_OBJECT_SLOTS;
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
                    v->dev.features = ret.a[5];
                    object_slots = ret.x == PW12_OBJECT_SLOTS ? PW12_OBJECT_SLOTS
                                   : ret.x == PW12_BASE_SLOTS ? PW12_BASE_SLOTS
                                                              : PW12_LEGACY_SLOTS;
                    object_limit = ret.x == PW12_OBJECT_SLOTS ? PW12_MAX_OBJECTS
                                   : ret.x == PW12_BASE_SLOTS ? PW12_BASE_OBJECTS
                                                              : PW12_LEGACY_OBJECTS;
                    v->dev.sampled_blocks = ret.a[6];
                    v->dev.typed_caps = ret.y;
                    v->dev.resource_views = ret.a[7] && ret.a[7] <= PW12_MAX_HEAP ? ret.a[7] : PW12_MAX_VIEWS;
                    memcpy(v->dev.strides, ret.a + 1, sizeof(v->dev.strides));
                    v->dev.shader_model = D3D_SHADER_MODEL_5_1;
                    if (ret.a[5] & PW12_DEVICE_CAPS) {
                        reply caps;
                        hr = rpc(MAKE(PW12_DEVICE_INFO, v->id), &caps);
                        if (SUCCEEDED(hr)) {
                            v->dev.storage_formats = caps.a[4] & PW12_STORAGE_ALL;
                            v->dev.filterable_storage = caps.a[5] & v->dev.storage_formats;
                            v->dev.extra_features = caps.a[7];
                            if (caps.a[6] > v->dev.resource_views && caps.a[6] <= PW12_MAX_HEAP)
                                v->dev.resource_views = caps.a[6];
                        }
                        if (SUCCEEDED(hr) && caps.a[0] == D3D_SHADER_MODEL_6_0)
                            v->dev.shader_model = D3D_SHADER_MODEL_6_0;
                        if (v->dev.shader_model >= D3D_SHADER_MODEL_6_0 && caps.a[1] &&
                            caps.a[1] <= caps.a[2]) {
                            v->dev.wave.WaveOps = TRUE;
                            v->dev.wave.WaveLaneCountMin = caps.a[1];
                            v->dev.wave.WaveLaneCountMax = caps.a[2];
                            v->dev.wave.TotalLaneCount = caps.a[3];
                        }
                    }
                    if (FAILED(hr))
                        free_bytes(v);
                    else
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
static BOOL queue_type(obj *dev, D3D12_COMMAND_LIST_TYPE type) {
    return type == D3D12_COMMAND_LIST_TYPE_DIRECT ||
           (type == D3D12_COMMAND_LIST_TYPE_COMPUTE && (dev->dev.features & PW12_ASYNC_QUEUES)) ||
           (type == D3D12_COMMAND_LIST_TYPE_COPY && (dev->dev.features & PW12_COPY_QUEUES));
}
static HRESULT STDMETHODCALLTYPE Device_CreateCommandQueue(ID3D12Device *This,
                                                           const D3D12_COMMAND_QUEUE_DESC *desc, REFIID riid,
                                                           void **command_queue) {
    if (!desc || !queue_type(O, desc->Type) || desc->Priority || desc->Flags || desc->NodeMask > 1)
        return UNSUPPORTED;
    req r = MAKE(PW12_QUEUE, 0);
    r.a[0] = desc->NodeMask;
    r.a[1] = desc->Type;
    HRESULT hr = CHILD(CommandQueue, r, riid, command_queue);
    if (hr == S_OK)
        ((obj *)*command_queue)->queue.desc = *desc;
    return hr;
}
static D3D12_COMMAND_QUEUE_DESC *STDMETHODCALLTYPE CommandQueue_GetDesc(ID3D12CommandQueue *This,
                                                                        D3D12_COMMAND_QUEUE_DESC *out) {
    *out = O->queue.desc;
    return out;
}
static HRESULT STDMETHODCALLTYPE CommandQueue_GetTimestampFrequency(ID3D12CommandQueue *This,
                                                                    UINT64 *frequency) {
    if (!frequency)
        return E_INVALIDARG;
    if (!O->queue.frequency)
        return E_FAIL;
    *frequency = O->queue.frequency;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE Device1_CreatePipelineLibrary(ID3D12Device1 *This, const void *blob,
                                                               SIZE_T bytes, REFIID iid, void **out) {
    if (out)
        *out = NULL;
    return UNSUPPORTED;
}
static HRESULT STDMETHODCALLTYPE Device_CreateCommandAllocator(ID3D12Device *This, D3D12_COMMAND_LIST_TYPE type,
                                                               REFIID riid, void **command_allocator) {
    if (type == D3D12_COMMAND_LIST_TYPE_BUNDLE) {
        HRESULT hr = local_child(O, &table_CommandAllocator, &IID_ID3D12CommandAllocator, PW12_ALLOC, riid,
                                 command_allocator);
        if (hr == S_OK)
            ((obj *)*command_allocator)->allocator.type = type;
        return hr;
    }
    if (!queue_type(O, type))
        return UNSUPPORTED;
    req r = MAKE(PW12_ALLOC, 0);
    r.a[0] = type;
    HRESULT hr = CHILD(CommandAllocator, r, riid, command_allocator);
    if (hr == S_OK)
        ((obj *)*command_allocator)->allocator.type = type;
    return hr;
}
static HRESULT STDMETHODCALLTYPE Device_CreateCommandList(ID3D12Device *This, UINT node_mask,
                                                          D3D12_COMMAND_LIST_TYPE type,
                                                          ID3D12CommandAllocator *command_allocator,
                                                          ID3D12PipelineState *initial_pipeline_state,
                                                          REFIID riid, void **command_list) {
    if (command_list)
        *command_list = NULL;
    if ((!queue_type(O, type) && type != D3D12_COMMAND_LIST_TYPE_BUNDLE) || node_mask > 1)
        return UNSUPPORTED;
    if (initial_pipeline_state &&
        (type == D3D12_COMMAND_LIST_TYPE_COPY ||
         (type == D3D12_COMMAND_LIST_TYPE_COMPUTE && !kind_of(initial_pipeline_state, PW12_COMPUTE))))
        return E_INVALIDARG;
    if (initial_pipeline_state && !kind_of(initial_pipeline_state, PW12_GRAPHICS) &&
        !kind_of(initial_pipeline_state, PW12_COMPUTE))
        return E_INVALIDARG;
    if (!kind_of(command_allocator, PW12_ALLOC) || ((obj *)command_allocator)->allocator.type != type)
        return E_INVALIDARG;
    obj *owner = (obj *)command_allocator;
    if (InterlockedCompareExchange(&owner->allocator.recording, 1, 0))
        return E_INVALIDARG;
    req r = MAKE(PW12_LIST, 0);
    r.a[0] = ((obj *)command_allocator)->id;
    r.a[1] = node_mask;
    r.a[2] = initial_pipeline_state ? ((obj *)initial_pipeline_state)->id : 0;
    HRESULT hr = type == D3D12_COMMAND_LIST_TYPE_BUNDLE
                     ? local_child(O, &table_GraphicsCommandList, &IID_ID3D12GraphicsCommandList, PW12_LIST,
                                   riid, command_list)
                     : CHILD(GraphicsCommandList, r, riid, command_list);
    if (hr == S_OK) {
        obj *v = *command_list;
        v->list.type = type;
        if (type == D3D12_COMMAND_LIST_TYPE_BUNDLE) {
            v->list.initial_pso = r.a[2];
            v->list.epoch = owner->allocator.epoch;
        }
        retain(owner);
        v->list.recording_allocator = owner;
        v->list.capacity = PW12_INLINE_COMMANDS;
        v->list.commands = alloc_bytes(v->list.capacity * sizeof(cmd));
        if (!v->list.commands) {
            release(v);
            *command_list = NULL;
            return E_OUTOFMEMORY;
        }
    } else {
        InterlockedExchange(&owner->allocator.recording, 0);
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
static BOOL allocate_descriptors(obj *v, const D3D12_DESCRIPTOR_HEAP_DESC *desc) {
    if (desc->Type == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER) {
        v->heap.samplers = alloc_bytes(desc->NumDescriptors * sizeof(*v->heap.samplers));
        return v->heap.samplers != NULL;
    }
    if (desc->Type == D3D12_DESCRIPTOR_HEAP_TYPE_RTV || desc->Type == D3D12_DESCRIPTOR_HEAP_TYPE_DSV) {
        v->heap.attachments = alloc_bytes(desc->NumDescriptors * sizeof(*v->heap.attachments));
        return v->heap.attachments != NULL;
    }
    v->heap.bindings = alloc_bytes(desc->NumDescriptors * sizeof(*v->heap.bindings));
    return v->heap.bindings != NULL;
}
static HRESULT create_staging_heap(obj *dev, const D3D12_DESCRIPTOR_HEAP_DESC *desc, REFIID riid, void **out) {
    if (out)
        *out = NULL;
    if (!supports(PW12_HEAP, &IID_ID3D12DescriptorHeap, riid))
        return E_NOINTERFACE;
    if (!out)
        return S_FALSE;
    obj *v = alloc_bytes(sizeof(*v));
    if (!v)
        return E_OUTOFMEMORY;
    if (!allocate_descriptors(v, desc)) {
        free_bytes(v);
        return E_OUTOFMEMORY;
    }
    v->heap.desc = *desc;
    AcquireSRWLockExclusive(&device_lock);
    for (unsigned i = object_limit; i < object_slots; ++i) {
        uint32_t *gen = &staging_generation[i - object_limit];
        if (descriptor_heaps[i] || *gen == UINT32_MAX / object_slots)
            continue;
        init_child(v, dev, &table_DescriptorHeap, &IID_ID3D12DescriptorHeap, PW12_HEAP,
                   (++*gen * object_slots) | i);
        descriptor_heaps[i] = v;
        ReleaseSRWLockExclusive(&device_lock);
        *out = v;
        return S_OK;
    }
    ReleaseSRWLockExclusive(&device_lock);
    free_bytes(v->heap.bindings);
    free_bytes(v->heap.samplers);
    free_bytes(v);
    return E_OUTOFMEMORY;
}
static HRESULT STDMETHODCALLTYPE Device_CreateDescriptorHeap(ID3D12Device *This,
                                                             const D3D12_DESCRIPTOR_HEAP_DESC *desc,
                                                             REFIID riid, void **descriptor_heap) {
    if (!desc || !desc->NumDescriptors || desc->NodeMask > 1)
        return E_INVALIDARG;
    BOOL sampler = desc->Type == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
    BOOL views = desc->Type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV || sampler;
    if (sampler && !(O->dev.features & PW12_SAMPLER_HEAPS))
        return UNSUPPORTED;
    if (views) {
        if (desc->Flags && desc->Flags != D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE)
            return UNSUPPORTED;
        if (desc->NumDescriptors > (sampler ? PW12_MAX_VIEWS : O->dev.resource_views))
            return E_INVALIDARG;
    } else if ((desc->Type != D3D12_DESCRIPTOR_HEAP_TYPE_RTV && desc->Type != D3D12_DESCRIPTOR_HEAP_TYPE_DSV) ||
               desc->Flags || desc->NumDescriptors > PW12_MAX_RTV)
        return UNSUPPORTED;
    UINT stride = O->dev.strides[desc->Type];
    if (!stride || desc->NumDescriptors > DESCRIPTOR_BYTES / stride)
        return E_INVALIDARG;
    if (views && !desc->Flags)
        return create_staging_heap(O, desc, riid, descriptor_heap);
    req r = MAKE(PW12_HEAP, 0);
    r.a[0] = desc->NodeMask;
    r.a[1] = desc->NumDescriptors;
    r.a[2] = sampler                                        ? PW12_HEAP_SAMPLERS
             : views                                        ? PW12_HEAP_VIEWS
             : desc->Type == D3D12_DESCRIPTOR_HEAP_TYPE_DSV ? PW12_HEAP_DSV
                                                            : PW12_HEAP_RTV;
    HRESULT hr = CHILD(DescriptorHeap, r, riid, descriptor_heap);
    if (hr == S_OK) {
        obj *v = *descriptor_heap;
        if (!allocate_descriptors(v, desc)) {
            release(v);
            *descriptor_heap = NULL;
            return E_OUTOFMEMORY;
        }
        v->heap.desc = *desc;
        descriptor_heaps[v->id % object_slots] = v;
    }
    return hr;
}
static obj *lookup_descriptor(uint64_t ptr, uint64_t base, D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t *index) {
    uint32_t id = (uint32_t)(ptr >> DESCRIPTOR_SHIFT), offset = (uint32_t)(ptr & (DESCRIPTOR_BYTES - 1));
    if ((ptr >> (32 + DESCRIPTOR_SHIFT)) != (base >> (32 + DESCRIPTOR_SHIFT)))
        return NULL;
    obj *heap = descriptor_heaps[id % object_slots];
    if (!heap || heap->id != id || heap->heap.desc.Type != type ||
        (base == GPU_BASE && !(heap->heap.desc.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE)))
        return NULL;
    UINT stride = heap->owner->dev.strides[type];
    if (!stride || offset % stride || offset / stride >= heap->heap.desc.NumDescriptors)
        return NULL;
    *index = offset / stride;
    return heap;
}
static obj *lookup_rtv(D3D12_CPU_DESCRIPTOR_HANDLE cpu, uint32_t *index) {
    return lookup_descriptor(cpu.ptr, CPU_BASE, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, index);
}
static void STDMETHODCALLTYPE Device_CreateRenderTargetView(ID3D12Device *This, ID3D12Resource *resource,
                                                            const D3D12_RENDER_TARGET_VIEW_DESC *desc,
                                                            D3D12_CPU_DESCRIPTOR_HANDLE descriptor) {
    uint32_t index = 0;
    obj *heap = lookup_rtv(descriptor, &index);
    if (!heap || !kind_of(resource, PW12_IMAGE) ||
        !(((obj *)resource)->resource.desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) ||
        !color_view(((obj *)resource)->resource.desc.Format, desc ? desc->Format : DXGI_FORMAT_UNKNOWN) ||
        (desc && (desc->ViewDimension != D3D12_RTV_DIMENSION_TEXTURE2D || desc->Texture2D.MipSlice ||
                  desc->Texture2D.PlaneSlice))) {
        O->fault = E_INVALIDARG;
        return;
    }
    DXGI_FORMAT format =
        desc && desc->Format != ((obj *)resource)->resource.desc.Format ? desc->Format : DXGI_FORMAT_UNKNOWN;
    if (format && !(O->dev.features & PW12_TYPED_RTV)) {
        O->fault = UNSUPPORTED;
        return;
    }
    heap->heap.attachments[index].target = ((obj *)resource)->id;
    heap->heap.attachments[index].color_format = (uint8_t)format;
}
static void STDMETHODCALLTYPE Device_CreateDepthStencilView(ID3D12Device *This, ID3D12Resource *resource,
                                                            const D3D12_DEPTH_STENCIL_VIEW_DESC *desc,
                                                            D3D12_CPU_DESCRIPTOR_HANDLE descriptor) {
    uint32_t index;
    obj *heap = lookup_descriptor(descriptor.ptr, CPU_BASE, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, &index);
    if (!heap || !kind_of(resource, PW12_IMAGE) || !depth_format(((obj *)resource)->resource.desc.Format) ||
        !(((obj *)resource)->resource.desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) ||
        (((obj *)resource)->resource.desc.Format == DXGI_FORMAT_R32_TYPELESS &&
         (!desc || desc->Format != DXGI_FORMAT_D32_FLOAT)) ||
        (desc && ((desc->Format != DXGI_FORMAT_UNKNOWN && desc->Format != DXGI_FORMAT_D32_FLOAT) ||
                  desc->ViewDimension != D3D12_DSV_DIMENSION_TEXTURE2D || desc->Texture2D.MipSlice ||
                  (desc->Flags & ~D3D12_DSV_FLAG_READ_ONLY_DEPTH)))) {
        O->fault = E_INVALIDARG;
        return;
    }
    heap->heap.attachments[index].target = ((obj *)resource)->id;
    heap->heap.attachments[index].read_only = desc && (desc->Flags & D3D12_DSV_FLAG_READ_ONLY_DEPTH);
}
static BOOL simple_resource(const D3D12_RESOURCE_DESC *d) {
    return d && d->Width && d->Height &&
           (d->Alignment == 0 || d->Alignment == D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT ||
            (d->Alignment == D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT && !d->Flags &&
             d->Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && d->Width <= PW12_MAX_DIMENSION &&
             pw12_small_texture(d->Format, (unsigned)d->Width, d->Height))) &&
           d->DepthOrArraySize == 1 &&
           (d->MipLevels == 1 ||
            (d->Format == DXGI_FORMAT_D32_FLOAT && d->Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D)) &&
           d->SampleDesc.Count == 1 && !d->SampleDesc.Quality;
}
static BOOL valid_image(const D3D12_RESOURCE_DESC *d, const obj *device) {
    if (!simple_resource(d) || d->Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        !pw12_image_extent(d->Width, d->Height, d->Format, !d->Flags, device->dev.features) ||
        d->Layout != D3D12_TEXTURE_LAYOUT_UNKNOWN)
        return FALSE;
    if (d->Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)
        return pw12_color_resource(d->Format, d->Flags, device->dev.typed_caps, device->dev.storage_formats,
                                     device->dev.extra_features);
    if (d->Flags == D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)
        return !!(device->dev.storage_formats & storage_bit(d->Format));
    unsigned typed = sampled_type(d->Format);
    if (typed != d->Format)
        return !d->Flags && (device->dev.extra_features & PW12_TYPELESS_SRV) &&
               sampled_capable(typed, device->dev.typed_caps, device->dev.storage_formats);
    return !d->Flags && (valid_color(d->Format) || (device->dev.storage_formats & storage_bit(d->Format)) ||
                         (compressed_block(d->Format) && !((d->Width | d->Height) & 3u)));
}
static unsigned image_kind(const D3D12_RESOURCE_DESC *d) {
    if (d->Flags == PW12_COLOR_UAV_FLAGS)
        return PW12_COLOR_STORAGE;
    return d->Flags == D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS ? PW12_STORAGE
           : d->Flags == D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET ? PW12_COLOR
                                                                  : PW12_SAMPLED;
}
/* Buffers have fixed placement alignment in this device subset. Images
 * use the physical driver's tiling and padding, so query the whole ordered
 * array once instead of guessing sizes or invoking one RPC per resource. */
static D3D12_RESOURCE_ALLOCATION_INFO *STDMETHODCALLTYPE
Device_GetResourceAllocationInfo(ID3D12Device *This, D3D12_RESOURCE_ALLOCATION_INFO *ret, UINT visible_mask,
                                 UINT n, const D3D12_RESOURCE_DESC *descs) {
    const UINT64 align = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    *ret = (D3D12_RESOURCE_ALLOCATION_INFO){UINT64_MAX, align};
    if (visible_mask > 1 || !descs || !n || n > PW12_MAX_OBJECTS || !(O->dev.features & PW12_ALLOCATION_QUERY))
        return ret;
    struct pw12_allocation local[16];
    struct pw12_allocation *items = n > 16 ? alloc_bytes(n * sizeof(*items)) : local;
    if (!items)
        return ret;
    BOOL buffers = TRUE;
    UINT64 total = 0;
    for (unsigned i = 0; i < n; ++i) {
        const D3D12_RESOURCE_DESC *d = &descs[i];
        if (d->SampleDesc.Count > 1)
            ret->Alignment = D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT;
        if (!simple_resource(d) || d->Width > UINT32_MAX || (UINT)d->Format > UINT16_MAX)
            goto done;
        unsigned levels = d->MipLevels;
        if (d->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
            if (d->Format || d->Layout != D3D12_TEXTURE_LAYOUT_ROW_MAJOR ||
                (d->Flags == D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS && d->Width > PW12_MAX_READ &&
                 !(O->dev.extra_features & PW12_LARGE_UAV_BUFFERS)) ||
                (d->Flags == D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE &&
                 !(O->dev.extra_features & PW12_BUFFER_DENY_SRV)))
                goto done;
            total += (d->Width + align - 1) & ~(align - 1);
        } else {
            if ((!d->Flags && sampled_type(d->Format) != d->Format &&
                 !(O->dev.extra_features & PW12_TYPELESS_SRV)) ||
                d->Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || !d->Format ||
                d->Layout != D3D12_TEXTURE_LAYOUT_UNKNOWN)
                goto done;
            buffers = FALSE;
            if (!levels)
                levels = full_mip_count((unsigned)d->Width, d->Height);
        }
        items[i] = (struct pw12_allocation){(unsigned)d->Width, d->Height, (uint16_t)d->Format,
                                            (uint16_t)levels, d->Flags};
        if (!pw12_valid_allocation(&items[i], O->dev.typed_caps, O->dev.sampled_blocks, O->dev.features,
                                   O->dev.storage_formats, O->dev.extra_features))
            goto done;
        if (d->Alignment == D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT) {
            if (!(O->dev.features & PW12_PLACED_TEXTURES))
                goto done;
            items[i].flags |= PW12_SMALL_ALIGNMENT;
        }
    }
    if (buffers)
        ret->SizeInBytes = total;
    else {
        reply result;
        req r = {.op = PW12_ALLOCATIONS, .id = O->id, .a = {n}};
        if (SUCCEEDED(send_bytes(r, items, n * sizeof(*items), &result, NULL))) {
            ret->SizeInBytes = result.x;
            ret->Alignment = result.y;
        }
    }
done:
    if (items != local)
        free_bytes(items);
    return ret;
}
static HRESULT create_resource(ID3D12Device *This, const D3D12_HEAP_PROPERTIES *heap_properties,
                               D3D12_HEAP_FLAGS heap_flags, const D3D12_RESOURCE_DESC *desc,
                               D3D12_RESOURCE_STATES initial_state,
                               const D3D12_CLEAR_VALUE *optimized_clear_value, REFIID riid, void **resource,
                               obj *memory_heap, UINT64 offset) {
    if (resource)
        *resource = NULL;
    D3D12_RESOURCE_DESC depth;
    if (desc && desc->Format == DXGI_FORMAT_D32_FLOAT &&
        desc->Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc->Width <= PW12_MAX_DIMENSION &&
        desc->Height <= PW12_MAX_DIMENSION && desc->MipLevels != 1) {
        unsigned levels = full_mip_count((unsigned)desc->Width, desc->Height);
        if (desc->MipLevels > levels)
            return E_INVALIDARG;
        if (!(O->dev.features & PW12_DEPTH_MIPS))
            return UNSUPPORTED;
        depth = *desc;
        depth.MipLevels = desc->MipLevels ? desc->MipLevels : (UINT16)levels;
        desc = &depth;
    }
    BOOL depth_image =
        desc && (desc->Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) && depth_format(desc->Format);
    BOOL color_target = desc && desc->Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
                        (desc->Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) &&
                        (O->dev.extra_features & PW12_COLOR_UAV);
    if (!heap_properties || !simple_resource(desc) ||
        (heap_flags && !(color_target && heap_flags == D3D12_HEAP_FLAG_ALLOW_SHADER_ATOMICS)) ||
        (optimized_clear_value && !depth_image && !color_target) || heap_properties->CreationNodeMask > 1 ||
        heap_properties->VisibleNodeMask > 1 || heap_properties->CPUPageProperty ||
        heap_properties->MemoryPoolPreference)
        return UNSUPPORTED;
    req r = {0};
    struct pw12_color_clear clear;
    unsigned clear_bytes = 0;
    if (heap_properties->Type == D3D12_HEAP_TYPE_DEFAULT && depth_image) {
        BOOL sample = desc->Format == DXGI_FORMAT_R32_TYPELESS;
        if (sample &&
            (!(O->dev.features & PW12_SAMPLED_DEPTH) || desc->Flags != D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL))
            return UNSUPPORTED;
        if (desc->Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc->Width > PW12_MAX_DIMENSION ||
            desc->Height > PW12_MAX_DIMENSION || desc->Layout != D3D12_TEXTURE_LAYOUT_UNKNOWN ||
            (desc->Flags & ~D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) !=
                D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL ||
            (initial_state != D3D12_RESOURCE_STATE_DEPTH_WRITE &&
             initial_state != D3D12_RESOURCE_STATE_DEPTH_READ && initial_state != D3D12_RESOURCE_STATE_COMMON &&
             (!sample || initial_state != D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)))
            return UNSUPPORTED;
        r.op = PW12_IMAGE;
        r.a[0] = (uint32_t)desc->Width;
        r.a[1] = desc->Height;
        r.a[2] = desc->Format;
        r.a[3] = initial_state;
        r.a[4] = PW12_DEPTH;
        r.x = desc->MipLevels;
        r.a[5] = desc->Flags;
        if (optimized_clear_value) {
            if (optimized_clear_value->Format != DXGI_FORMAT_D32_FLOAT)
                return E_INVALIDARG;
            r.a[6] = 1;
            memcpy(r.a + 7, &optimized_clear_value->DepthStencil.Depth, sizeof(float));
        }
    } else if (heap_properties->Type == D3D12_HEAP_TYPE_DEFAULT && valid_image(desc, O)) {
        if (compressed_block(desc->Format) && !(O->dev.sampled_blocks & compressed_bit(desc->Format)))
            return UNSUPPORTED;
        if (!pw12_texture_state(image_kind(desc), initial_state))
            return UNSUPPORTED;
        r.op = PW12_IMAGE;
        r.a[0] = (uint32_t)desc->Width;
        r.a[1] = desc->Height;
        r.a[2] = desc->Format;
        r.a[3] = initial_state;
        r.a[4] = image_kind(desc);
        if (color_target) {
            r.a[7] = heap_flags;
            if (optimized_clear_value) {
                clear.format = optimized_clear_value->Format;
                if (!clear.format || !color_view(desc->Format, clear.format) ||
                    !(format_caps(O->dev.typed_caps, clear.format) & PW12_CAP_RTV))
                    return E_INVALIDARG;
                memcpy(clear.color, optimized_clear_value->Color, sizeof(clear.color));
                clear_bytes = sizeof(clear);
            }
        }
        if (memory_heap) {
            r.a[5] = memory_heap->id;
            r.y = offset;
        }
        if (desc->Alignment == D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT) {
            if (!(O->dev.features & PW12_PLACED_TEXTURES))
                return UNSUPPORTED;
            r.a[6] = 1;
        }
    } else if (desc->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER && desc->Width <= PW12_MAX_UPLOAD &&
               desc->Height == 1 && desc->Layout == D3D12_TEXTURE_LAYOUT_ROW_MAJOR &&
               desc->Format == DXGI_FORMAT_UNKNOWN) {
        /* Some runtimes explicitly exclude SRVs on staging buffers. Keep
         * GENERIC_READ for UPLOAD but prohibit actual shader resource views. */
        BOOL plain = !desc->Flags || (desc->Flags == D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE &&
                                      (O->dev.extra_features & PW12_BUFFER_DENY_SRV));
        if (plain && heap_properties->Type == D3D12_HEAP_TYPE_READBACK &&
            initial_state == D3D12_RESOURCE_STATE_COPY_DEST)
            r.op = PW12_READBACK;
        else if (plain && heap_properties->Type == D3D12_HEAP_TYPE_UPLOAD &&
                 initial_state == D3D12_RESOURCE_STATE_GENERIC_READ)
            r.op = PW12_UPLOAD;
        else if (heap_properties->Type == D3D12_HEAP_TYPE_DEFAULT &&
                 (desc->Width <= PW12_MAX_READ || (O->dev.extra_features & PW12_LARGE_UAV_BUFFERS)) &&
                 pw12_uav_buffer_state(initial_state) &&
                 desc->Flags == D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) {
            r.op = PW12_BUFFER;
            if (initial_state != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
                if (!(O->dev.features & PW12_ASYNC_QUEUES))
                    return UNSUPPORTED;
                r.a[0] = initial_state;
                r.a[1] = 1;
            }
        } else if (plain && heap_properties->Type == D3D12_HEAP_TYPE_DEFAULT) {
            r.op = PW12_GEOMETRY;
            r.a[0] = initial_state;
        } else
            return UNSUPPORTED;
        r.x = desc->Width;
        if (plain)
            r.a[2] = desc->Flags;
    } else
        return UNSUPPORTED;
    HRESULT hr = object_bytes(O, r, &table_Resource, &IID_ID3D12Resource, riid, resource,
                              clear_bytes ? &clear : NULL, clear_bytes);
    if (hr == S_OK) {
        obj *v = *resource;
        v->resource.desc = *desc;
        v->resource.heap = *heap_properties;
        v->resource.heap_flags = memory_heap ? memory_heap->memory_heap.Flags : heap_flags;
    }
    return hr;
}
static HRESULT STDMETHODCALLTYPE Device_CreateCommittedResource(
    ID3D12Device *This, const D3D12_HEAP_PROPERTIES *heap_properties, D3D12_HEAP_FLAGS heap_flags,
    const D3D12_RESOURCE_DESC *desc, D3D12_RESOURCE_STATES initial_state,
    const D3D12_CLEAR_VALUE *optimized_clear_value, REFIID riid, void **resource) {
    return create_resource(This, heap_properties, heap_flags, desc, initial_state, optimized_clear_value, riid,
                           resource, NULL, 0);
}
static HRESULT STDMETHODCALLTYPE Device_CreateHeap(ID3D12Device *This, const D3D12_HEAP_DESC *desc, REFIID riid,
                                                   void **heap) {
    if (heap)
        *heap = NULL;
    if (!desc || !desc->SizeInBytes || desc->Properties.CreationNodeMask > 1 ||
        desc->Properties.VisibleNodeMask > 1)
        return E_INVALIDARG;
    BOOL target = pw12_target_heap(desc->Flags) && (O->dev.extra_features & PW12_COLOR_UAV);
    if (!(O->dev.features & PW12_PLACED_TEXTURES) ||
        (!target && desc->Flags != D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES) ||
        desc->Properties.Type != D3D12_HEAP_TYPE_DEFAULT || desc->Properties.CPUPageProperty ||
        desc->Properties.MemoryPoolPreference ||
        (desc->Alignment && desc->Alignment != D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT))
        return UNSUPPORTED;
    req r = MAKE(PW12_MEMORY_HEAP, 0);
    r.a[0] = target ? desc->Flags : 0;
    r.x = desc->SizeInBytes;
    HRESULT hr = CHILD(Heap, r, riid, heap);
    if (hr == S_OK) {
        D3D12_HEAP_DESC *created = &((obj *)*heap)->memory_heap;
        *created = *desc;
        created->Properties.CreationNodeMask = 1;
        created->Properties.VisibleNodeMask = 1;
        created->Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    }
    return hr;
}
static D3D12_HEAP_DESC *STDMETHODCALLTYPE Heap_GetDesc(ID3D12Heap *This, D3D12_HEAP_DESC *ret) {
    *ret = O->memory_heap;
    return ret;
}
static HRESULT STDMETHODCALLTYPE Device_CreatePlacedResource(ID3D12Device *This, ID3D12Heap *heap,
                                                             UINT64 offset, const D3D12_RESOURCE_DESC *desc,
                                                             D3D12_RESOURCE_STATES initial_state,
                                                             const D3D12_CLEAR_VALUE *optimized_clear_value,
                                                             REFIID riid, void **resource) {
    obj *memory = (obj *)heap;
    if (resource)
        *resource = NULL;
    if (!kind_of(heap, PW12_MEMORY_HEAP) || memory->owner != O || !desc ||
        offset >= memory->memory_heap.SizeInBytes)
        return E_INVALIDARG;
    BOOL target = pw12_target_heap(memory->memory_heap.Flags);
    if (!valid_image(desc, O) ||
        (target ? !(desc->Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) : (desc->Flags || optimized_clear_value)))
        return UNSUPPORTED;
    UINT64 alignment = desc->Alignment ? desc->Alignment : D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    if (offset % alignment)
        return E_INVALIDARG;
    return create_resource(This, &memory->memory_heap.Properties, D3D12_HEAP_FLAG_NONE, desc, initial_state,
                           optimized_clear_value, riid, resource, memory, offset);
}
static void STDMETHODCALLTYPE Device_GetCopyableFootprints(ID3D12Device *This, const D3D12_RESOURCE_DESC *desc,
                                                           UINT first_sub_resource, UINT sub_resource_count,
                                                           UINT64 base_offset,
                                                           D3D12_PLACED_SUBRESOURCE_FOOTPRINT *layouts,
                                                           UINT *row_count, UINT64 *row_size,
                                                           UINT64 *total_bytes) {
    if (total_bytes)
        *total_bytes = UINT64_MAX;
    if (first_sub_resource || sub_resource_count != 1)
        return;
    /* A buffer is a single row. TotalBytes excludes pitch padding on the
     * last row and BaseOffset only changes the placed location. */
    if (simple_resource(desc) && desc->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER &&
        desc->Width <= PW12_MAX_UPLOAD && desc->Height == 1 && desc->Format == DXGI_FORMAT_UNKNOWN &&
        desc->Layout == D3D12_TEXTURE_LAYOUT_ROW_MAJOR) {
        if (layouts)
            *layouts =
                (D3D12_PLACED_SUBRESOURCE_FOOTPRINT){.Offset = base_offset,
                                                     .Footprint = {DXGI_FORMAT_UNKNOWN, (UINT)desc->Width, 1, 1,
                                                                   (UINT)((desc->Width + 255) & ~255ull)}};
        if (row_count)
            *row_count = 1;
        if (row_size)
            *row_size = desc->Width;
        if (total_bytes)
            *total_bytes = desc->Width;
        return;
    }
    if (!valid_image(desc, O))
        return;
    req r = MAKE(PW12_FOOTPRINT, O->id);
    r.a[0] = (uint32_t)desc->Width;
    r.a[1] = desc->Height;
    r.a[2] = desc->Format;
    r.a[4] = image_kind(desc);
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
    if (InterlockedCompareExchange(&O->allocator.recording, -1, 0))
        return E_FAIL;
    if (O->allocator.type == D3D12_COMMAND_LIST_TYPE_BUNDLE) {
        ++O->allocator.epoch;
        InterlockedExchange(&O->allocator.recording, 0);
        return S_OK;
    }
    reply out;
    HRESULT hr = rpc(MAKE(PW12_RESET_ALLOC, O->id), &out);
    if (SUCCEEDED(hr))
        O->allocator.epoch = out.x;
    InterlockedExchange(&O->allocator.recording, 0);
    return hr;
}
static D3D12_COMMAND_LIST_TYPE STDMETHODCALLTYPE GraphicsCommandList_GetType(ID3D12GraphicsCommandList *This) {
    return O->list.type;
}
static HRESULT STDMETHODCALLTYPE GraphicsCommandList_Close(ID3D12GraphicsCommandList *This) {
    if (O->list.closed)
        return E_FAIL;
    if (O->list.active_query && SUCCEEDED(O->fault))
        O->fault = E_INVALIDARG;
    if (O->list.type == D3D12_COMMAND_LIST_TYPE_BUNDLE && SUCCEEDED(O->fault))
        O->fault = validate_bundle(O);
    if (FAILED(O->fault))
        release_bundle_uses(O, TRUE);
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
    if (InterlockedCompareExchange(&O->list.pending, 0, 0))
        return E_FAIL;
    if (!kind_of(allocator, PW12_ALLOC) || ((obj *)allocator)->allocator.type != O->list.type)
        return E_INVALIDARG;
    if (initial_state &&
        (O->list.type == D3D12_COMMAND_LIST_TYPE_COPY ||
         (O->list.type == D3D12_COMMAND_LIST_TYPE_COMPUTE && !kind_of(initial_state, PW12_COMPUTE))))
        return E_INVALIDARG;
    if (initial_state && !kind_of(initial_state, PW12_GRAPHICS) && !kind_of(initial_state, PW12_COMPUTE))
        return E_INVALIDARG;
    obj *owner = (obj *)allocator;
    if (InterlockedCompareExchange(&owner->allocator.recording, 1, 0))
        return E_INVALIDARG;
    uint32_t pso = initial_state ? ((obj *)initial_state)->id : 0;
    if (O->list.type == D3D12_COMMAND_LIST_TYPE_BUNDLE || (O->owner->dev.features & PW12_BATCHED_EXECUTE)) {
        /* No native recording occurs before Execute. Keep this list reset
         * local, including the allocator generation at recording time. */
        O->list.allocator = owner->id;
        O->list.epoch = owner->allocator.epoch;
        O->list.initial_pso = pso;
        ++O->list.serial;
    } else {
        req r = MAKE(PW12_RESET_LIST, O->id);
        r.a[0] = owner->id;
        r.a[1] = pso;
        HRESULT hr = rpc(r, NULL);
        if (FAILED(hr)) {
            InterlockedExchange(&owner->allocator.recording, 0);
            return hr;
        }
    }
    retain(owner);
    if (O->list.bundle_allocator) {
        release(O->list.bundle_allocator);
        O->list.bundle_allocator = NULL;
    }
    release_bundle_uses(O, TRUE);
    O->list.heap = O->list.sampler_heap = 0;
    O->list.heaps_set = FALSE;
    O->list.recording_allocator = owner;
    O->list.count = 0;
    O->list.closed = FALSE;
    return O->fault = S_OK;
}
static cmd *record(obj *list, unsigned op) {
    if ((list->list.type == D3D12_COMMAND_LIST_TYPE_COPY && !pw12_copy_command(op)) ||
        (list->list.type == D3D12_COMMAND_LIST_TYPE_COMPUTE && !pw12_compute_command(op))) {
        list->fault = E_INVALIDARG;
        return NULL;
    }
    if (list->list.type == D3D12_COMMAND_LIST_TYPE_BUNDLE && !bundle_permits(op))
        return NULL;
    if (FAILED(list->fault))
        return NULL;
    list->fault = list->list.closed ? E_INVALIDARG : reserve_commands(list, 1);
    if (FAILED(list->fault))
        return NULL;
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
    if (!heap || !heap->heap.attachments[index].target || !color || rect_count) {
        O->fault = E_INVALIDARG;
        return;
    }
    cmd *c = record(O, PW12_CLEAR);
    if (!c)
        return;
    c->id = heap->heap.attachments[index].target;
    c->other = heap->id;
    c->aux = index;
    c->a[4] = heap->heap.attachments[index].color_format;
    memcpy(c->rgba, color, sizeof(c->rgba));
}
static void STDMETHODCALLTYPE GraphicsCommandList_ClearDepthStencilView(ID3D12GraphicsCommandList *This,
                                                                        D3D12_CPU_DESCRIPTOR_HANDLE dsv,
                                                                        D3D12_CLEAR_FLAGS flags, FLOAT depth,
                                                                        UINT8 stencil, UINT rect_count,
                                                                        const D3D12_RECT *rects) {
    uint32_t index;
    obj *heap = lookup_descriptor(dsv.ptr, CPU_BASE, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, &index);
    if (!heap || !heap->heap.attachments[index].target || heap->heap.attachments[index].read_only ||
        flags != D3D12_CLEAR_FLAG_DEPTH || rect_count) {
        O->fault = E_INVALIDARG;
        return;
    }
    cmd *c = record(O, PW12_CLEAR_DEPTH);
    if (!c)
        return;
    c->id = heap->heap.attachments[index].target;
    c->other = heap->id;
    c->aux = index;
    c->rgba[0] = depth < 0 ? 0 : depth > 1 ? 1 : depth;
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
        if (b->Type == D3D12_RESOURCE_BARRIER_TYPE_UAV && !b->Flags) {
            obj *resource = (obj *)b->UAV.pResource;
            if (!(O->owner->dev.features & PW12_ASYNC_QUEUES) ||
                (resource && !kind_of(resource, PW12_BUFFER) &&
                 !(kind_of(resource, PW12_IMAGE) &&
                   (resource->resource.desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)))) {
                O->fault = UNSUPPORTED;
                return;
            }
            cmd *c = record(O, PW12_UAV_BARRIER);
            if (!c)
                return;
            c->id = resource ? resource->id : 0;
            continue;
        }
        if (b->Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING && !b->Flags) {
            obj *before = (obj *)b->Aliasing.pResourceBefore, *after = (obj *)b->Aliasing.pResourceAfter;
            if (!(O->owner->dev.features & PW12_PLACED_TEXTURES) ||
                (before && (!kind_of(before, PW12_IMAGE) || !before->resource.heap_flags)) ||
                (after && (!kind_of(after, PW12_IMAGE) || !after->resource.heap_flags))) {
                O->fault = UNSUPPORTED;
                return;
            }
            cmd *c = record(O, PW12_ALIAS_BARRIER);
            if (!c)
                return;
            c->id = after ? after->id : 0;
            c->other = before ? before->id : 0;
            continue;
        }
        if (b->Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION || b->Flags ||
            (O->list.type == D3D12_COMMAND_LIST_TYPE_COMPUTE &&
             (!pw12_compute_state(b->Transition.StateBefore) ||
              !pw12_compute_state(b->Transition.StateAfter))) ||
            (O->list.type == D3D12_COMMAND_LIST_TYPE_COPY &&
             (!pw12_copy_state(b->Transition.StateBefore) || !pw12_copy_state(b->Transition.StateAfter))) ||
            (b->Transition.Subresource &&
             b->Transition.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) ||
            (!kind_of(b->Transition.pResource, PW12_IMAGE) && !kind_of(b->Transition.pResource, PW12_BUFFER) &&
             !kind_of(b->Transition.pResource, PW12_GEOMETRY))) {
            O->fault = E_INVALIDARG;
            return;
        }
        /* State tracking covers a whole resource. A mip chain can only
         * be transitioned as a unit until subresource states are tracked. */
        if (b->Transition.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES &&
            ((obj *)b->Transition.pResource)->resource.desc.MipLevels > 1) {
            O->fault = UNSUPPORTED;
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
    if (!src || !dst || dst_z || (src_box && (src_box->front || src_box->back != 1))) {
        O->fault = E_INVALIDARG;
        return;
    }
    BOOL upload = src->Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    BOOL direct = src->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX &&
                  dst->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    const D3D12_TEXTURE_COPY_LOCATION *image = (upload || direct) ? dst : src,
                                      *other = (upload || direct) ? src : dst;
    if (image->Type != D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX || image->SubresourceIndex ||
        !kind_of(image->pResource, PW12_IMAGE) ||
        (direct ? (other->SubresourceIndex || !kind_of(other->pResource, PW12_IMAGE))
                : other->Type != D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT ||
                      !kind_of(other->pResource, upload ? PW12_UPLOAD : PW12_READBACK))) {
        O->fault = E_INVALIDARG;
        return;
    }
    const obj *img = (obj *)image->pResource, *second = (obj *)other->pResource;
    const D3D12_RESOURCE_DESC *d = &img->resource.desc, *o = &second->resource.desc;
    cmd copy = {.op = PW12_COPY_TEXTURE, .id = img->id, .other = second->id};
    copy.aux = copy_layout(d->Format);
    if ((d->Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) || !copyable_format(d->Format)) {
        O->fault = UNSUPPORTED;
        return;
    }
    UINT src_width = (UINT)d->Width, src_height = d->Height;
    if (direct) {
        if ((o->Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) || !copy_compatible(o->Format, d->Format)) {
            O->fault = UNSUPPORTED;
            return;
        }
        copy.a[1] = PW12_COPY_REGION | PW12_COPY_IMAGE;
        src_width = (UINT)o->Width;
        src_height = o->Height;
    } else {
        const D3D12_SUBRESOURCE_FOOTPRINT *f = &other->PlacedFootprint.Footprint;
        if (!copy_compatible(f->Format, d->Format) || f->Depth != 1) {
            O->fault = E_INVALIDARG;
            return;
        }
        copy.offset = other->PlacedFootprint.Offset;
        copy.a[0] = f->RowPitch;
        copy.a[1] = upload ? PW12_COPY_UPLOAD : 0;
        copy.a[2] = f->Height;
        copy.a[3] = f->Width;
        if (upload) {
            src_width = f->Width;
            src_height = f->Height;
        }
        if (src_box || dst_x || dst_y || f->Width != d->Width || f->Height != d->Height)
            copy.a[1] |= PW12_COPY_REGION;
    }
    copy.a[4] = dst_x;
    copy.a[5] = dst_y;
    if (copy.a[1] & PW12_COPY_REGION)
        copy.box = src_box ? (struct pw12_box){src_box->left, src_box->top, src_box->right, src_box->bottom}
                           : (struct pw12_box){0, 0, src_width, src_height};
    if (!pw12_valid_copy(&copy, (UINT)d->Width, d->Height, (UINT)o->Width, o->Height)) {
        O->fault = E_INVALIDARG;
        return;
    }
    cmd *c = record(O, PW12_COPY_TEXTURE);
    if (c)
        *c = copy;
}
/* Unmap's written range is a tooling hint, not a synchronization boundary.
 * Publish what each submission actually reads, even after the last Unmap.
 * Coalescing must preserve gaps in a ring buffer used by another frame. */
static void add_upload(struct upload_range *ranges, unsigned *count, obj *resource, uint32_t begin,
                       uint32_t end) {
    for (unsigned i = 0; i < *count;) {
        struct upload_range *r = ranges + i;
        if (r->resource != resource || r->rows.pitch || end < r->begin || begin > r->end) {
            i++;
            continue;
        }
        if (r->begin < begin)
            begin = r->begin;
        if (r->end > end)
            end = r->end;
        *r = ranges[--*count];
    }
    ranges[(*count)++] = (struct upload_range){.resource = resource, .begin = begin, .end = end};
}
static HRESULT add_mapped_buffer(struct upload_range *ranges, unsigned *count, unsigned id, uint64_t offset,
                                 unsigned size) {
    unsigned slot = id % object_slots;
    if (slot >= object_limit)
        return E_INVALIDARG;
    obj *v = upload_sources[slot];
    if (!v || v->id != id || v->kind != PW12_UPLOAD)
        return S_OK;
    if (offset > v->resource.desc.Width || size > v->resource.desc.Width - offset)
        return E_INVALIDARG;
    if (size)
        add_upload(ranges, count, v, offset, offset + size);
    return S_OK;
}
/* An unmapped UPLOAD resource cannot change until the next Map. Remember
 * one contiguous interval to avoid resending static geometry on replay.
 * Never include pitch padding or acknowledge an earlier mapping after a
 * concurrent Map. No resource lock is held across a queue submission. */
static BOOL upload_needed(struct upload_range *r) {
    obj *v = r->resource;
    r->epoch = 0;
    if (r->rows.pitch || v->resource.maps)
        return TRUE;
    AcquireSRWLockShared(&v->resource.map_lock);
    if (!v->resource.maps)
        r->epoch = v->resource.map_epoch;
    BOOL needed = !r->epoch || r->begin < v->resource.synced_begin || r->end > v->resource.synced_end;
    ReleaseSRWLockShared(&v->resource.map_lock);
    return needed;
}
static void acknowledge_upload(const struct upload_range *r, uint32_t end) {
    if (!r->epoch)
        return;
    obj *v = r->resource;
    AcquireSRWLockExclusive(&v->resource.map_lock);
    if (v->resource.map_epoch == r->epoch) {
        uint32_t begin = r->begin;
        if (begin <= v->resource.synced_end && end >= v->resource.synced_begin) {
            if (v->resource.synced_begin < begin)
                begin = v->resource.synced_begin;
            if (v->resource.synced_end > end)
                end = v->resource.synced_end;
        }
        v->resource.synced_begin = begin;
        v->resource.synced_end = end;
    }
    ReleaseSRWLockExclusive(&v->resource.map_lock);
}
/* The command fields are 16 DWORDs. A sprite typically needs only three.
 * Encode the opcode and the presence of words 1..15 in a single DWORD,
 * followed by the nonzero words, preserving float and 64-bit bit patterns.
 * Fall back to full fragments if the recording cannot fit in one packet. */
static unsigned pack_commands(uint32_t *dst, const cmd *commands, unsigned count) {
    unsigned pos = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (pos + 16 > PW12_MAX_READ / 4 || commands[i].op > UINT16_MAX)
            return 0;
        unsigned at = pos++;
        uint32_t header = commands[i].op;
        for (unsigned word = 1; word < 16; ++word) {
            uint32_t value;
            memcpy(&value, (const uint8_t *)&commands[i] + 4 * word, 4);
            if (value) {
                header |= 1u << (16 + word);
                dst[pos++] = value;
            }
        }
        dst[at] = header;
    }
    return pos * 4;
}
static HRESULT send_recording(req request, const cmd *commands, unsigned prefix, uint32_t bytes,
                              const struct upload_range *ranges, unsigned attached) {
    while (request.a[6] < prefix) {
        request.op = PW12_RECORD_CHUNK;
        TRY(send_bytes(request, commands + request.a[6], PW12_PACKET_COMMANDS * sizeof(cmd), NULL, NULL));
        request.a[6] += PW12_PACKET_COMMANDS;
    }
    request.op = PW12_EXECUTE;
    return send_packet(request, commands + prefix, bytes, ranges, attached, NULL, NULL);
}
/* Tables contain heap references, not snapshots. Resolve their descriptors
 * at execution, including after a bundle has been spliced into a direct list.
 * The original single-slot path already publishes a CBV at offset zero. */
struct table_roots {
    const cmd *graphics, *compute;
};
static unsigned extra_cbvs(struct table_roots *roots, const cmd *c) {
    switch (c->op) {
    case PW12_NEXT_LIST:
        *roots = (struct table_roots){0};
        break;
    case PW12_ROOT_GFX:
        roots->graphics = c;
        break;
    case PW12_ROOT_CS:
        roots->compute = c;
        break;
    case PW12_SET_TABLE:
    case PW12_SET_COMPUTE_TABLE: {
        const cmd *root = c->op == PW12_SET_TABLE ? roots->graphics : roots->compute;
        if (root && c->a[0] < PW12_MAX_PARAMETERS) {
            uint16_t bits;
            memcpy(&bits, (const uint8_t *)root->a + c->a[0] * sizeof(bits), sizeof(bits));
            return bits & ~1u;
        }
        break;
    }
    }
    return 0;
}
static HRESULT prepare_submission(req request, const cmd *commands, unsigned features,
                                  struct upload_range *ranges, uint32_t *packed) {
    const cmd *index_view = NULL;
    struct table_roots roots = {0};
    unsigned count = 0, indirect = 0;
    for (unsigned i = 0; i < request.a[1]; i++) {
        const cmd *c = &commands[i];
        unsigned extra = extra_cbvs(&roots, c);
        uint32_t id = c->id;
        uint64_t begin = c->offset, n;
        struct pw12_rows rows = {0};
        if (c->op == PW12_NEXT_LIST) {
            index_view = NULL;
            continue;
        }
        if (c->op == PW12_INDEX_BUFFER) {
            index_view = c->id ? c : NULL;
            continue;
        }
        if (c->op == PW12_EXECUTE_INDIRECT) {
            if (!c->a[0] || c->a[0] > PW12_MAX_INDIRECT - indirect)
                return UNSUPPORTED;
            indirect += c->a[0];
            if (c->a[2])
                TRY(add_mapped_buffer(ranges, &count, c->a[2], c->a[3], 4));
            if (c->aux == PW12_DRAW_INDEXED) {
                if (!index_view)
                    return E_INVALIDARG;
                /* The starting index lives in the argument buffer. */
                TRY(add_mapped_buffer(ranges, &count, index_view->id, index_view->offset, index_view->a[0]));
            }
            n = (uint64_t)c->a[0] * c->a[1];
        } else if (c->op == PW12_DRAW_INDEXED) {
            if (!index_view)
                return E_INVALIDARG;
            const unsigned step = index_view->a[1] == DXGI_FORMAT_R16_UINT ? 2 : 4;
            if ((uint64_t)c->a[2] + c->a[0] > index_view->a[0] / step)
                return E_INVALIDARG;
            id = index_view->id;
            begin = index_view->offset + (uint64_t)c->a[2] * step;
            n = (uint64_t)c->a[0] * step;
        } else if (c->op == PW12_SET_TABLE || c->op == PW12_SET_COMPUTE_TABLE) {
            obj *heap = id % object_slots < object_limit ? descriptor_heaps[id % object_slots] : NULL;
            if (!heap || heap->id != id || c->aux >= heap->heap.desc.NumDescriptors)
                return E_INVALIDARG;
            if (heap->heap.samplers) {
                if (!heap->heap.samplers[c->aux].address_u)
                    return E_INVALIDARG;
                continue;
            }
            if (!heap->heap.bindings)
                return E_INVALIDARG;
            const struct pw12_range *binding = heap->heap.bindings + c->aux;
            for (; extra; extra &= extra - 1) {
                unsigned slot = __builtin_ctz(extra);
                if (slot >= heap->heap.desc.NumDescriptors - c->aux || !binding[slot].size)
                    return E_INVALIDARG;
                TRY(add_mapped_buffer(ranges, &count, binding[slot].resource, binding[slot].offset,
                                      binding[slot].size));
            }
            if (!binding->size)
                continue;
            id = binding->resource;
            begin = binding->offset;
            n = binding->size;
        } else if (c->op == PW12_COPY_TEXTURE && (c->a[1] & PW12_COPY_UPLOAD)) {
            id = c->other;
            struct pw12_box box =
                (c->a[1] & PW12_COPY_REGION) ? c->box : (struct pw12_box){0, 0, c->a[3], c->a[2]};
            unsigned unit = pw12_copy_unit(c->aux), stride = pw12_copy_stride(c->aux);
            begin += (uint64_t)(box.top / unit) * c->a[0] + box.left / unit * stride;
            unsigned width = (box.right - box.left) / unit * stride, height = (box.bottom - box.top) / unit;
            n = (uint64_t)(height - 1) * c->a[0] + width;
            if ((features & PW12_BATCHED_ROWS) && height > 1 && width < c->a[0])
                rows = (struct pw12_rows){c->a[0], width};
        } else if (c->op == PW12_COPY_BUFFER || c->op == PW12_VERTEX_BUFFER)
            n = c->a[0];
        else if (c->op == PW12_SET_PREDICATION && c->id)
            n = sizeof(uint64_t);
        else if (c->op == PW12_ADDRESS || c->op == PW12_ROOT_CBV)
            n = UINT64_MAX;
        else
            continue;
        unsigned slot = id % object_slots;
        if (slot >= object_limit)
            return E_INVALIDARG;
        obj *v = upload_sources[slot];
        if (!v || v->id != id || v->kind != PW12_UPLOAD)
            continue;
        uint64_t size = v->resource.desc.Width;
        if (begin > size)
            return E_INVALIDARG;
        if (n == UINT64_MAX) {
            n = size - begin;
            /* A direct CBV has no explicit size. Publish at most the D3D12
             * constant-buffer window and combine overlapping bindings. */
            if (c->op == PW12_ROOT_CBV && n > PW12_CBV_MAX_BYTES)
                n = PW12_CBV_MAX_BYTES;
        }
        if (n > size - begin)
            return E_INVALIDARG;
        if (rows.pitch)
            ranges[count++] = (struct upload_range){v, (uint32_t)begin, (uint32_t)(begin + n), rows, 0};
        else if (n)
            add_upload(ranges, &count, v, (uint32_t)begin, (uint32_t)(begin + n));
    }
    unsigned prefix = request.a[1] ? ((request.a[1] - 1) / PW12_PACKET_COMMANDS) * PW12_PACKET_COMMANDS : 0;
    if (packed && (features & PW12_PACKED_LISTS))
        request.a[7] = pack_commands(packed, commands, request.a[1]);
    uint32_t command_bytes = request.a[7] ? request.a[7] : (request.a[1] - prefix) * sizeof(cmd);
    uint32_t remaining = (features & PW12_BATCHED_EXECUTE) ? PW12_MAX_READ - command_bytes : 0;
    unsigned attached = 0;
    for (unsigned i = 0; i < count; i++) {
        struct upload_range r = ranges[i];
        if (!upload_needed(&r))
            continue;
        /* Send large updates in full packets and append small updates and
         * the final fragment to ExecuteCommandLists in the same round trip. */
        while (r.begin < r.end && (attached == PW12_INLINE_COMMANDS || attached == request.a[1] ||
                                   sizeof(struct pw12_range) + range_payload(&r) > remaining)) {
            unsigned bytes = range_payload(&r) - (r.rows.pitch ? sizeof(r.rows) : 0), part;
            TRY(publish_part(r.resource, r.begin, bytes, r.rows, &part));
            acknowledge_upload(&r, r.begin + part);
            if (part == bytes)
                r.begin = r.end;
            else
                r.begin += r.rows.pitch ? part / r.rows.width * r.rows.pitch : part;
        }
        if (r.begin < r.end) {
            remaining -= sizeof(struct pw12_range) + range_payload(&r);
            ranges[attached++] = r;
        }
    }
    /* Only the daemon's one incomplete recording needs serialization.
     * Short lists, other queues and fence operations can still make progress. */
    static SRWLOCK recording_lock = SRWLOCK_INIT;
    if (prefix)
        AcquireSRWLockExclusive(&recording_lock);
    HRESULT hr = request.a[7] ? send_packet(request, packed, command_bytes, ranges, attached, NULL, NULL)
                              : send_recording(request, commands, prefix, command_bytes, ranges, attached);
    if (prefix)
        ReleaseSRWLockExclusive(&recording_lock);
    if (SUCCEEDED(hr))
        for (unsigned i = 0; i < attached; ++i)
            acknowledge_upload(ranges + i, ranges[i].end);
    return hr;
}
static HRESULT submit_mapped(req request, const cmd *commands, unsigned features) {
    /* Avoid a counting pass when even a table full of CBVs per command
     * would fit on the stack. For larger lists count only possible reads. */
    struct upload_range local[PW12_INLINE_COMMANDS * 3];
    const unsigned n = request.a[1], limit = sizeof(local) / sizeof(local[0]);
    unsigned capacity = n * PW12_MASK_SLOTS;
    if (capacity > limit) {
        struct table_roots roots = {0};
        capacity = n;
        for (unsigned i = 0; i < n; ++i) {
            capacity += __builtin_popcount(extra_cbvs(&roots, commands + i));
            if (commands[i].op == PW12_EXECUTE_INDIRECT)
                capacity += 2;
        }
    }
    if (n <= PW12_INLINE_COMMANDS && capacity <= limit)
        return prepare_submission(request, commands, features, local, NULL);
    struct upload_range *ranges = HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(*ranges) + PW12_MAX_READ);
    if (!ranges)
        return E_OUTOFMEMORY;
    HRESULT hr = prepare_submission(request, commands, features, ranges, (uint32_t *)(ranges + capacity));
    free_bytes(ranges);
    return hr;
}
/* Coalesce uploads and command packets across lists, while retaining the
 * individual recordings, reset generations and native queue submission. */
static HRESULT execute_lists(obj *q, UINT n, ID3D12CommandList *const *lists) {
    if (!n || !lists)
        return E_INVALIDARG;
    unsigned features = q->owner->dev.features;
    if (n > PW12_MAX_LISTS || (n > 1 && !(features & PW12_LIST_GROUPS)))
        return UNSUPPORTED;
    unsigned total = n - 1;
    for (unsigned i = 0; i < n; ++i) {
        obj *l = (obj *)lists[i];
        if (!kind_of(l, PW12_LIST) || l->owner != q->owner || FAILED(l->fault) || !l->list.closed ||
            l->list.type != q->queue.desc.Type || !bundle_uses_valid(l))
            return E_INVALIDARG;
        if (l->list.count > PW12_MAX_COMMANDS - total)
            return UNSUPPORTED;
        total += l->list.count;
    }
    const obj *first = (obj *)lists[0];
    req r = MAKE(PW12_EXECUTE, q->id);
    r.a[0] = first->id;
    r.a[1] = total;
    r.a[4] = first->list.allocator;
    r.a[5] = first->list.initial_pso;
    r.x = first->list.epoch;
    r.y = first->list.serial;
    cmd *joined = NULL;
    if (n > 1) {
        joined = HeapAlloc(GetProcessHeap(), 0, total * sizeof(*joined));
        if (!joined)
            return E_OUTOFMEMORY;
        unsigned pos = 0;
        for (unsigned i = 0; i < n; ++i) {
            const obj *l = (obj *)lists[i];
            if (i)
                joined[pos++] = (cmd){.op = PW12_NEXT_LIST,
                                      .id = l->id,
                                      .other = l->list.allocator,
                                      .aux = l->list.initial_pso,
                                      .a = {(uint32_t)l->list.epoch, (uint32_t)(l->list.epoch >> 32)},
                                      .offset = l->list.serial};
            memcpy(joined + pos, l->list.commands, l->list.count * sizeof(cmd));
            pos += l->list.count;
        }
    }
    HRESULT hr = submit_mapped(r, joined ? joined : first->list.commands, features);
    free_bytes(joined);
    if (SUCCEEDED(hr))
        for (unsigned i = 0; i < n; ++i)
            release_bundle_uses((obj *)lists[i], FALSE);
    return hr;
}
static void STDMETHODCALLTYPE CommandQueue_ExecuteCommandLists(ID3D12CommandQueue *This,
                                                               UINT command_list_count,
                                                               ID3D12CommandList *const *command_lists) {
    O->fault = execute_lists(O, command_list_count, command_lists);
}
#include "guest-events.inc"
static HRESULT signal_fence(req request) {
    HRESULT hr = rpc(request, NULL);
    if (SUCCEEDED(hr))
        WakeConditionVariable(&event_wake);
    return hr;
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
    return signal_fence(r);
}
static HRESULT STDMETHODCALLTYPE CommandQueue_Wait(ID3D12CommandQueue *This, ID3D12Fence *fence, UINT64 value) {
    if (FAILED(O->fault))
        return O->fault;
    if (!kind_of(fence, PW12_FENCE) || ((obj *)fence)->owner != O->owner)
        return E_INVALIDARG;
    if (!(O->owner->dev.features & PW12_ASYNC_QUEUES))
        return UNSUPPORTED;
    req r = MAKE(PW12_WAIT, O->id);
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
    return signal_fence(r);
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
        *flags = O->resource.heap_flags;
    return S_OK;
}
static HRESULT map_locked(obj *This, UINT sub_resource, const D3D12_RANGE *read_range, void **data) {
    if (data)
        *data = NULL;
    if (sub_resource || (O->kind != PW12_READBACK && O->kind != PW12_UPLOAD))
        return E_INVALIDARG;
    uint64_t begin = read_range ? read_range->Begin : 0,
             end = read_range ? read_range->End : O->resource.desc.Width;
    if (end > begin && end > O->resource.desc.Width)
        return E_INVALIDARG;
    if (!O->resource.data)
        O->resource.data = alloc_bytes((size_t)O->resource.desc.Width);
    if (!O->resource.data)
        return E_OUTOFMEMORY;
    /* The transport's per-reply bound is independent of the resource
     * extent. Refresh the requested interval in the same guest allocation
     * on every Map, including nested calls with different read ranges. */
    if (O->kind == PW12_READBACK) {
        /* Some engines use an empty hint even when inspecting the returned
         * address. The separate guest allocation must still expose GPU data. */
        if (data && end <= begin) {
            begin = 0;
            end = O->resource.desc.Width;
        }
        while (begin < end) {
            req r = MAKE(PW12_MAP, O->id);
            r.x = begin;
            r.y = end - begin > PW12_MAX_READ ? PW12_MAX_READ : end - begin;
            TRY(send_bytes(r, NULL, 0, NULL, O->resource.data + begin));
            begin += r.y;
        }
    } else if (!O->resource.maps) {
        ++O->resource.map_epoch;
        O->resource.synced_begin = O->resource.synced_end = 0;
        upload_sources[O->id % object_slots] = O;
    }
    if (data)
        *data = O->resource.data;
    O->resource.maps++;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE Resource_Map(ID3D12Resource *This, UINT sub_resource,
                                              const D3D12_RANGE *read_range, void **data) {
    AcquireSRWLockExclusive(&O->resource.map_lock);
    HRESULT hr = map_locked(O, sub_resource, read_range, data);
    ReleaseSRWLockExclusive(&O->resource.map_lock);
    return hr;
}
static void STDMETHODCALLTYPE Resource_Unmap(ID3D12Resource *This, UINT sub_resource,
                                             const D3D12_RANGE *written_range) {
    (void)written_range;
    AcquireSRWLockExclusive(&O->resource.map_lock);
    if (sub_resource || (O->kind != PW12_READBACK && O->kind != PW12_UPLOAD) || !O->resource.maps) {
        O->fault = E_INVALIDARG;
    } else if (!--O->resource.maps && O->kind == PW12_READBACK) {
        free_bytes(O->resource.data);
        O->resource.data = NULL;
    }
    ReleaseSRWLockExclusive(&O->resource.map_lock);
}
static D3D12_DESCRIPTOR_HEAP_DESC *STDMETHODCALLTYPE DescriptorHeap_GetDesc(ID3D12DescriptorHeap *This,
                                                                            D3D12_DESCRIPTOR_HEAP_DESC *__ret) {
    *__ret = O->heap.desc;
    return __ret;
}
static D3D12_CPU_DESCRIPTOR_HANDLE *STDMETHODCALLTYPE DescriptorHeap_GetCPUDescriptorHandleForHeapStart(
    ID3D12DescriptorHeap *This, D3D12_CPU_DESCRIPTOR_HANDLE *__ret) {
    __ret->ptr = CPU_BASE | ((uint64_t)O->id << DESCRIPTOR_SHIFT);
    return __ret;
}
static D3D12_GPU_DESCRIPTOR_HANDLE *STDMETHODCALLTYPE DescriptorHeap_GetGPUDescriptorHandleForHeapStart(
    ID3D12DescriptorHeap *This, D3D12_GPU_DESCRIPTOR_HANDLE *__ret) {
    __ret->ptr = O->heap.desc.Flags == D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE
                     ? GPU_BASE | ((uint64_t)O->id << DESCRIPTOR_SHIFT)
                     : 0;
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
#include "guest-query.inc"
#include "guest-indirect.inc"
#include "guest-root.inc"
#include "guest-pipeline.inc"
#include "guest-texture.inc"
#include "guest-descriptors.inc"
#include "com-tables.h"
