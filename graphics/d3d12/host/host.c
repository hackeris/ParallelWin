/* Diagnostic D3D12 server. Calls arrive sequentially from on_query. All COM
 * objects, GPU state and Vulkan objects live exclusively inside this daemon.
 * No Vulkan handles, file paths or guest pointers are accepted here.
 * Shader inputs require the trusted local test profile and a separate child. */
#define _GNU_SOURCE 1
#define COBJMACROS
#define WIDL_C_INLINE_WRAPPERS
#define VK_NO_PROTOTYPES
#include "vkd3d.h"
#include "protocol.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <unistd.h>

extern PFN_vkGetInstanceProcAddr pw_begin(FILE *, PFN_vkGetInstanceProcAddr);
extern int pw_finish(void);
extern int pw_supported(void);
#define ABI __attribute__((visibility("default")))
#define TRY(call)                                                                                              \
    do {                                                                                                       \
        HRESULT _hr = (call);                                                                                  \
        if (FAILED(_hr))                                                                                       \
            return _hr;                                                                                        \
    } while (0)
#define OUT_OF_SCOPE ((HRESULT)0x887a0004u)
#define LOST ((HRESULT)0x887a0005u)
#define STILL_DRAWING ((HRESULT)0x887a000au)
#define MAX_LIVE_BYTES (192ull << 20)
typedef struct pw12_req request;
typedef struct pw12_reply response;
typedef struct pw12_cmd command;
struct slot {
    union {
        IUnknown *com;
        ID3D12CommandQueue *queue;
        ID3D12CommandAllocator *allocator;
        ID3D12GraphicsCommandList *list;
        ID3D12Fence *fence;
        ID3D12Resource *resource;
        ID3D12DescriptorHeap *heap;
        ID3D12RootSignature *root;
        ID3D12PipelineState *pso;
    } as;
    uint32_t generation, kind;
    unsigned inflight;
    uint32_t w, h, allocator, recorded, state, format, last_queue;
    uint64_t allocator_epoch;
    uint64_t bytes, serial;
    uint32_t root, param_count, param_type[2], initial_pso, element_end;
    uint32_t saved_count;
    command *saved;
    ID3D12Fence *retire;
    int released;
};
struct batch {
    uint64_t serial;
    struct slot *queue;
    uint8_t pinned[PW12_MAX_OBJECTS];
};
static struct slot slots[PW12_MAX_OBJECTS];
static struct batch batches[PW12_QUEUE_LIMIT];
static ID3D12Device *device;
static uint64_t allocated;
static int failed, started;
static unsigned nr_dispatch, nr_submit, nr_commands;
static HRESULT signal_event(HANDLE event) {
    if (!event)
        return E_INVALIDARG;
    __atomic_store_n((int *)event, 1, __ATOMIC_RELEASE);
    return S_OK;
}
/* IDs are local to the daemon and never carry a Windows event handle.
 * Each slot remains valid until vkd3d has delivered the completion. */
static struct slot *get(uint32_t, uint32_t);
struct pw12_completion {
    int ready;
    ID3D12Fence *fence;
};
static struct pw12_completion completions[PW12_MAX_EVENT_SLOTS];
static void release_completion(struct pw12_completion *item) {
    if (item->fence)
        ID3D12Fence_Release(item->fence);
    item->fence = NULL;
}
static HRESULT arm_event(const request *r, response *out) {
    struct slot *f = get(r->id, PW12_FENCE);
    unsigned index = r->a[0];
    if (!f || index >= PW12_MAX_EVENT_SLOTS || completions[index].fence)
        return E_INVALIDARG;
    struct pw12_completion *item = completions + index;
    __atomic_store_n(&item->ready, 0, __ATOMIC_RELEASE);
    item->fence = f->as.fence;
    ID3D12Fence_AddRef(item->fence);
    HRESULT hr = ID3D12Fence_SetEventOnCompletion(item->fence, r->x, (HANDLE)&item->ready);
    if (FAILED(hr) || __atomic_load_n(&item->ready, __ATOMIC_ACQUIRE)) {
        out->a[0] = 1;
        release_completion(item);
    }
    return hr;
}
static uint64_t ready_events(void) {
    uint64_t mask = 0;
    for (unsigned i = 0; i < PW12_MAX_EVENT_SLOTS; ++i) {
        struct pw12_completion *item = completions + i;
        if (item->fence && __atomic_load_n(&item->ready, __ATOMIC_ACQUIRE)) {
            mask |= 1ull << i;
            release_completion(item);
        }
    }
    return mask;
}
static HRESULT init_device(PFN_vkGetInstanceProcAddr gpa, const request *r, response *out) {
    /* This diagnostic bridge exposes only the validated FL11_0 request.
     * Other levels and custom adapters fail before creating any objects. */
    if (r->a[0] != D3D_FEATURE_LEVEL_11_0 || r->id)
        return OUT_OF_SCOPE;
    if (!device) {
        if (started || !gpa)
            return LOST;
        started = 1;
        struct vkd3d_instance_create_info ic = {.pfn_signal_event = signal_event,
                                                .pfn_vkGetInstanceProcAddr = pw_begin(stderr, gpa)};
        struct vkd3d_device_create_info dc = {.minimum_feature_level = D3D_FEATURE_LEVEL_11_0,
                                              .instance_create_info = &ic};
        HRESULT hr = vkd3d_create_device(&dc, &IID_ID3D12Device, (void **)&device);
        if (FAILED(hr) || !device)
            return FAILED(hr) ? hr : E_FAIL;
        if (!pw_supported())
            return OUT_OF_SCOPE;
    }
    out->id = 1;
    out->a[0] = ID3D12Device_GetNodeCount(device);
    for (unsigned i = 0; i < 4; ++i)
        out->a[i + 1] = ID3D12Device_GetDescriptorHandleIncrementSize(device, (D3D12_DESCRIPTOR_HEAP_TYPE)i);
    return S_OK;
}
static struct slot *get(uint32_t id, uint32_t kind) {
    if (id % 256 >= PW12_MAX_OBJECTS)
        return NULL;
    struct slot *s = slots + (id % 256);
    return s->as.com && !s->released && s->generation == id / 256 && (!kind || s->kind == kind) ? s : NULL;
}
static struct slot *reserve(unsigned kind, uint32_t *id) {
    for (unsigned i = 0; i < PW12_MAX_OBJECTS; ++i) {
        struct slot *s = &slots[i];
        if (s->as.com || s->generation >= 0xffffff)
            continue;
        uint32_t generation = s->generation + 1;
        *s = (struct slot){.generation = generation, .kind = kind};
        *id = (generation << 8) | i;
        return s;
    }
    return NULL;
}
static void discard(struct slot *s) {
    if (!s->as.com)
        return;
    if (s->retire)
        ID3D12Fence_Release(s->retire);
    IUnknown_Release(s->as.com);
    free(s->saved);
    allocated -= s->bytes;
    *s = (struct slot){.generation = s->generation};
}
static void collect(void) {
    for (unsigned i = 0; i < PW12_QUEUE_LIMIT; ++i) {
        struct batch *b = batches + i;
        if (!b->queue)
            continue;
        if (ID3D12Fence_GetCompletedValue(b->queue->retire) < b->serial)
            continue;
        for (unsigned j = 0; j < PW12_MAX_OBJECTS; ++j)
            if (b->pinned[j]) {
                struct slot *s = slots + j;
                if (!--s->inflight && s->released)
                    discard(s);
            }
        memset(b, 0, sizeof(*b));
    }
}
static int dimensions(unsigned w, unsigned h) {
    return w && h && w <= PW12_MAX_DIMENSION && h <= PW12_MAX_DIMENSION;
}
static int valid_color(unsigned format) {
    return format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_UNORM;
}
static D3D12_RESOURCE_DESC rgba(unsigned w, unsigned h, unsigned format) {
    return (D3D12_RESOURCE_DESC){.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                 .Width = w,
                                 .Height = h,
                                 .DepthOrArraySize = 1,
                                 .MipLevels = 1,
                                 .Format = (DXGI_FORMAT)format,
                                 .SampleDesc = {1, 0},
                                 .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
                                 .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
}
static HRESULT footprint(const request *r, response *out) {
    if (!dimensions(r->a[0], r->a[1]) || r->x > PW12_MAX_READ || (r->x & 511))
        return E_INVALIDARG;
    unsigned format = r->a[2] ? r->a[2] : DXGI_FORMAT_R8G8B8A8_UNORM;
    if (!valid_color(format))
        return E_INVALIDARG;
    D3D12_RESOURCE_DESC d = rgba(r->a[0], r->a[1], format);
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
    ID3D12Device_GetCopyableFootprints(device, &d, 0, 1, r->x, &fp, &out->a[0], &out->x, &out->y);
    out->a[1] = fp.Footprint.RowPitch;
    return S_OK;
}
static HRESULT new_resource(const request *r, struct slot *s) {
    D3D12_HEAP_PROPERTIES heap = {.CreationNodeMask = 1, .VisibleNodeMask = 1};
    D3D12_RESOURCE_DESC desc;
    uint64_t bytes;
    if (s->kind == PW12_IMAGE) {
        s->w = r->a[0];
        s->h = r->a[1];
        if (!dimensions(s->w, s->h))
            return E_INVALIDARG;
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        s->format = r->a[2] ? r->a[2] : DXGI_FORMAT_R8G8B8A8_UNORM;
        s->state = r->a[2] ? r->a[3] : D3D12_RESOURCE_STATE_RENDER_TARGET;
        if (!valid_color(s->format) ||
            (s->state != D3D12_RESOURCE_STATE_RENDER_TARGET && s->state != D3D12_RESOURCE_STATE_PRESENT))
            return E_INVALIDARG;
        desc = rgba(s->w, s->h, s->format);
        bytes = ((uint64_t)s->w * s->h * 4u + 65535) & ~65535ull;
    } else {
        if (!r->x || r->x > PW12_MAX_READ)
            return E_INVALIDARG;
        heap.Type = s->kind == PW12_UPLOAD   ? D3D12_HEAP_TYPE_UPLOAD
                    : s->kind == PW12_BUFFER ? D3D12_HEAP_TYPE_DEFAULT
                                             : D3D12_HEAP_TYPE_READBACK;
        desc = (D3D12_RESOURCE_DESC){.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                     .Width = r->x,
                                     .Height = 1,
                                     .DepthOrArraySize = 1,
                                     .MipLevels = 1,
                                     .SampleDesc = {1, 0},
                                     .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
        s->state = s->kind == PW12_UPLOAD   ? D3D12_RESOURCE_STATE_GENERIC_READ
                   : s->kind == PW12_BUFFER ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS
                                            : D3D12_RESOURCE_STATE_COPY_DEST;
        if (s->kind == PW12_BUFFER)
            desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        bytes = 65536;
    }
    if (bytes > MAX_LIVE_BYTES - allocated)
        return E_OUTOFMEMORY;
    TRY(ID3D12Device_CreateCommittedResource(device, &heap, D3D12_HEAP_FLAG_NONE, &desc,
                                             (D3D12_RESOURCE_STATES)s->state, NULL, &IID_ID3D12Resource,
                                             (void **)&s->as.resource));
    allocated += bytes;
    s->bytes = bytes;
    if (s->kind != PW12_IMAGE)
        s->w = (uint32_t)r->x;
    return S_OK;
}
#include "host-pipeline.inc"
static struct slot *pipeline(uint32_t id) {
    struct slot *s = get(id, 0);
    return s && (s->kind == PW12_GRAPHICS || s->kind == PW12_COMPUTE) ? s : NULL;
}
static HRESULT create_child(const request *r, struct slot *s, const uint8_t *payload, unsigned bytes) {
    if (r->id != 1)
        return E_INVALIDARG;
    switch (s->kind) {
    case PW12_QUEUE: {
        D3D12_COMMAND_QUEUE_DESC q = {.Type = D3D12_COMMAND_LIST_TYPE_DIRECT, .NodeMask = r->a[0]};
        if (q.NodeMask > 1)
            return E_INVALIDARG;
        TRY(ID3D12Device_CreateCommandQueue(device, &q, &IID_ID3D12CommandQueue, (void **)&s->as.queue));
        return ID3D12Device_CreateFence(device, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence,
                                        (void **)&s->retire);
    }
    case PW12_ALLOC:
        return ID3D12Device_CreateCommandAllocator(device, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                   &IID_ID3D12CommandAllocator, (void **)&s->as.allocator);
    case PW12_LIST: {
        struct slot *a = get(r->a[0], PW12_ALLOC);
        if (!a || r->a[1] > 1)
            return E_INVALIDARG;
        s->allocator = r->a[0];
        s->allocator_epoch = a->allocator_epoch;
        s->initial_pso = r->a[2];
        struct slot *p = pipeline(s->initial_pso);
        if (s->initial_pso && !p)
            return E_INVALIDARG;
        TRY(ID3D12Device_CreateCommandList(device, r->a[1], D3D12_COMMAND_LIST_TYPE_DIRECT, a->as.allocator,
                                           p ? p->as.pso : NULL, &IID_ID3D12GraphicsCommandList,
                                           (void **)&s->as.list));
        /* Recording is local until ExecuteCommandLists. Keeping this list
         * closed also permits a first allocator Reset after Close, even if
         * the application never submitted the initial empty list. */
        return ID3D12GraphicsCommandList_Close(s->as.list);
    }
    case PW12_FENCE:
        return ID3D12Device_CreateFence(device, r->x, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence,
                                        (void **)&s->as.fence);
    case PW12_ROOT:
        return root_create(r, s, payload, bytes);
    case PW12_GRAPHICS:
    case PW12_COMPUTE:
        return pipeline_create(r, s, payload, bytes);
    case PW12_IMAGE:
    case PW12_READBACK:
    case PW12_BUFFER:
    case PW12_UPLOAD:
        return new_resource(r, s);
    case PW12_HEAP: {
        s->w = r->a[1] ? r->a[1] : 1;
        if (s->w > PW12_MAX_RTV)
            return E_INVALIDARG;
        D3D12_DESCRIPTOR_HEAP_DESC d = {
            .Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = s->w, .NodeMask = r->a[0]};
        if (d.NodeMask > 1)
            return E_INVALIDARG;
        return ID3D12Device_CreateDescriptorHeap(device, &d, &IID_ID3D12DescriptorHeap, (void **)&s->as.heap);
    }
    }
    return E_INVALIDARG;
}
static int valid_transition(uint32_t state) {
    return state == D3D12_RESOURCE_STATE_RENDER_TARGET || state == D3D12_RESOURCE_STATE_COPY_SOURCE ||
           state == D3D12_RESOURCE_STATE_PRESENT;
}
static HRESULT execute(const request *r, const command *cmds) {
    struct slot *q = get(r->id, PW12_QUEUE), *l = get(r->a[0], PW12_LIST);
    if (!q || !l || l->inflight)
        return E_INVALIDARG;
    struct slot *initial = pipeline(l->initial_pso);
    if (l->initial_pso && !initial)
        return E_INVALIDARG;
    if (l->recorded && (l->saved_count != r->a[1] || memcmp(l->saved, cmds, l->saved_count * sizeof(*cmds))))
        return E_INVALIDARG;
    struct slot *allocator = get(l->allocator, PW12_ALLOC);
    /* Reset invalidates all lists recorded with the old allocation.
     * Replaying one would submit stale native command buffers. */
    if (!allocator || l->allocator_epoch != allocator->allocator_epoch)
        return E_INVALIDARG;
    struct batch *b = NULL;
    for (unsigned i = 0; i < PW12_QUEUE_LIMIT; ++i)
        if (!batches[i].queue) {
            b = &batches[i];
            break;
        }
    if (!b)
        return STILL_DRAWING;
    uint32_t states[PW12_MAX_OBJECTS];
    for (unsigned i = 0; i < PW12_MAX_OBJECTS; ++i)
        states[i] = slots[i].state;
    memset(b, 0, sizeof(*b));
    b->pinned[q - slots] = b->pinned[l - slots] = b->pinned[allocator - slots] = 1;
    struct command_state st = {.pso = initial};
    if (initial)
        b->pinned[initial - slots] = 1;
    /* Preflight the entire packet before touching any native command list. */
    for (unsigned i = 0; i < r->a[1]; ++i) {
        const command *c = cmds + i;
        if (c->op > PW12_COPY_TEXTURE) {
            TRY(validate_command(c, &st, b, states));
            continue;
        }
        struct slot *img = get(c->id, 0);
        if (!img || (img->kind != PW12_IMAGE && (img->kind != PW12_BUFFER || c->op != PW12_TRANSITION)))
            return E_INVALIDARG;
        b->pinned[img - slots] = 1;
        uint32_t *state = &states[img - slots];
        switch (c->op) {
        case PW12_CLEAR: {
            struct slot *h = get(c->other, PW12_HEAP);
            if (!h || c->aux >= h->w || *state != D3D12_RESOURCE_STATE_RENDER_TARGET)
                return E_INVALIDARG;
            for (unsigned j = 0; j < 4; ++j)
                if (!isfinite(c->rgba[j]))
                    return E_INVALIDARG;
            b->pinned[h - slots] = 1;
            break;
        }
        case PW12_TRANSITION:
            if (c->a[0] != *state || c->a[0] == c->a[1])
                return E_INVALIDARG;
            if (img->kind == PW12_BUFFER) {
                if (c->a[1] != D3D12_RESOURCE_STATE_UNORDERED_ACCESS &&
                    c->a[1] != D3D12_RESOURCE_STATE_COPY_SOURCE)
                    return E_INVALIDARG;
            } else if (!valid_transition(c->a[0]) || !valid_transition(c->a[1]))
                return E_INVALIDARG;
            *state = c->a[1];
            break;
        case PW12_COPY_TEXTURE: {
            struct slot *dst = get(c->other, PW12_READBACK);
            uint32_t pitch = c->a[0];
            if (!dst || *state != D3D12_RESOURCE_STATE_COPY_SOURCE || (c->offset & 511) || c->offset > dst->w ||
                (pitch & 255) || pitch < img->w * 4u || pitch > PW12_MAX_READ ||
                (uint64_t)(img->h - 1) * pitch + (uint64_t)img->w * 4 > dst->w - c->offset)
                return E_INVALIDARG;
            b->pinned[dst - slots] = 1;
            break;
        }
        default:
            return E_INVALIDARG;
        }
    }
    if (!l->recorded) {
        free(l->saved);
        l->saved = malloc(r->a[1] ? r->a[1] * sizeof(*cmds) : 1);
        if (!l->saved)
            return E_OUTOFMEMORY;
        memcpy(l->saved, cmds, r->a[1] * sizeof(*cmds));
        l->saved_count = r->a[1];
        TRY(ID3D12GraphicsCommandList_Reset(l->as.list, allocator->as.allocator,
                                            initial ? initial->as.pso : NULL));
        for (unsigned i = 0; i < r->a[1]; ++i) {
            const command *c = cmds + i;
            if (c->op > PW12_COPY_TEXTURE) {
                emit_command(l->as.list, c);
                continue;
            }
            struct slot *img = get(c->id, 0);
            if (c->op == PW12_CLEAR) {
                ID3D12DescriptorHeap *heap = get(c->other, PW12_HEAP)->as.heap;
                D3D12_CPU_DESCRIPTOR_HANDLE cpu;
                heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(heap, &cpu);
                cpu.ptr += c->aux * ID3D12Device_GetDescriptorHandleIncrementSize(
                                        device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
                ID3D12Device_CreateRenderTargetView(device, img->as.resource, NULL, cpu);
                ID3D12GraphicsCommandList_ClearRenderTargetView(l->as.list, cpu, c->rgba, 0, NULL);
            } else if (c->op == PW12_TRANSITION) {
                D3D12_RESOURCE_BARRIER brr = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                              .Transition = {.pResource = img->as.resource,
                                                             .Subresource = 0,
                                                             .StateBefore = (D3D12_RESOURCE_STATES)c->a[0],
                                                             .StateAfter = (D3D12_RESOURCE_STATES)c->a[1]}};
                ID3D12GraphicsCommandList_ResourceBarrier(l->as.list, 1, &brr);
            } else {
                D3D12_TEXTURE_COPY_LOCATION src = {.pResource = img->as.resource,
                                                   .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
                D3D12_TEXTURE_COPY_LOCATION dst = {
                    .pResource = get(c->other, PW12_READBACK)->as.resource,
                    .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
                    .PlacedFootprint = {.Offset = c->offset,
                                        .Footprint = {.Format = (DXGI_FORMAT)img->format,
                                                      .Width = img->w,
                                                      .Height = img->h,
                                                      .Depth = 1,
                                                      .RowPitch = c->a[0]}}};
                ID3D12GraphicsCommandList_CopyTextureRegion(l->as.list, &dst, 0, 0, 0, &src, NULL);
            }
        }
        TRY(ID3D12GraphicsCommandList_Close(l->as.list));
        l->recorded = 1;
    }
    if (!pw_supported())
        return OUT_OF_SCOPE;
    ID3D12CommandList *cmd = (ID3D12CommandList *)l->as.list;
    ID3D12CommandQueue_ExecuteCommandLists(q->as.queue, 1, &cmd);
    b->queue = q;
    b->serial = ++q->serial;
    for (unsigned i = 0; i < PW12_MAX_OBJECTS; ++i)
        if (b->pinned[i]) {
            slots[i].inflight++;
            slots[i].state = states[i];
            slots[i].last_queue = r->id;
        }
    ++nr_submit;
    nr_commands += r->a[1];
    HRESULT hr = ID3D12CommandQueue_Signal(q->as.queue, q->retire, b->serial);
    if (FAILED(hr))
        failed = 1;
    return hr;
}
static HRESULT handle(PFN_vkGetInstanceProcAddr gpa, const request *r, const command *cmds,
                      const uint8_t *payload, unsigned payload_bytes, response *out, uint32_t *size) {
    if (failed)
        return LOST;
    collect();
    if (r->op == PW12_SERIALIZE)
        return serialize_root(r, out, size);
    if (r->op == PW12_DEVICE)
        return init_device(gpa, r, out);
    if (!device || !pw_supported())
        return OUT_OF_SCOPE;
    if ((r->op >= PW12_QUEUE && r->op <= PW12_HEAP) || (r->op >= PW12_ROOT && r->op <= PW12_BUFFER)) {
        struct slot *s = reserve(r->op, &out->id);
        if (!s)
            return E_OUTOFMEMORY;
        HRESULT hr = create_child(r, s, payload, payload_bytes);
        if (FAILED(hr)) {
            discard(s);
            out->id = 0;
        }
        return hr;
    }
    if (r->op == PW12_FOOTPRINT && r->id == 1)
        return footprint(r, out);
    if (r->op == PW12_GET_REMOVAL && r->id == 1)
        return ID3D12Device_GetDeviceRemovedReason(device);
    if (r->op == PW12_EXECUTE)
        return execute(r, cmds);
    if (r->op == PW12_FENCE_ARM)
        return arm_event(r, out);
    if (r->op == PW12_FENCE_EVENTS) {
        out->x = ready_events();
        return S_OK;
    }
    struct slot *s = get(r->id, 0);
    if (!s)
        return E_INVALIDARG;
    switch (r->op) {
    case PW12_PUBLISH:
        return publish_upload(r, s, payload, payload_bytes);
    case PW12_FREE:
        s->released = 1;
        if (!s->inflight)
            discard(s);
        return S_OK;
    case PW12_SIGNAL: {
        struct slot *f = get(r->a[0], PW12_FENCE);
        if (!f || s->kind != PW12_QUEUE)
            return E_INVALIDARG;
        return ID3D12CommandQueue_Signal(s->as.queue, f->as.fence, r->x);
    }
    case PW12_SIGNAL_CPU:
        if (s->kind != PW12_FENCE)
            return E_INVALIDARG;
        return ID3D12Fence_Signal(s->as.fence, r->x);
    case PW12_COMPLETED:
        if (s->kind != PW12_FENCE)
            return E_INVALIDARG;
        out->x = ID3D12Fence_GetCompletedValue(s->as.fence);
        return S_OK;
    case PW12_MAP: {
        if (s->kind != PW12_READBACK || r->x > s->w || r->y > s->w - r->x || !r->y)
            return E_INVALIDARG;
        D3D12_RANGE range = {(SIZE_T)r->x, (SIZE_T)(r->x + r->y)};
        void *data = NULL;
        TRY(ID3D12Resource_Map(s->as.resource, 0, &range, &data));
        memcpy(out + 1, (const uint8_t *)data + range.Begin, (size_t)r->y);
        *size += (uint32_t)r->y;
        range.Begin = range.End = 0;
        ID3D12Resource_Unmap(s->as.resource, 0, &range);
        return S_OK;
    }
    case PW12_RESET_ALLOC:
        if (s->kind != PW12_ALLOC || s->inflight)
            return E_INVALIDARG;
        TRY(ID3D12CommandAllocator_Reset(s->as.allocator));
        ++s->allocator_epoch;
        return S_OK;
    case PW12_RESET_LIST: {
        /* A guest can start recording the next list while the preceding
         * one executes. Actual native reset occurs only in execute(). */
        struct slot *a = get(r->a[0], PW12_ALLOC);
        if (s->kind != PW12_LIST || !a || (r->a[1] && !pipeline(r->a[1])))
            return E_INVALIDARG;
        s->recorded = 0;
        s->allocator = r->a[0];
        s->allocator_epoch = a->allocator_epoch;
        s->initial_pso = r->a[1];
        return S_OK;
    }
    }
    return E_INVALIDARG;
}
ABI int ParallelWinD3D12ProcessV1(PFN_vkGetInstanceProcAddr gpa, const void *input, uint32_t n, void *output,
                                  uint32_t *length) {
    if (!input || !output || !length || n < sizeof(request) || n > PW12_MAX_BYTES || *length < PW12_MAX_BYTES)
        return -1;
    request r;
    memcpy(&r, input, sizeof(r));
    if (r.magic != PW12_QUERY || r.version != PW12_VERSION)
        return -1;
    if (r.op == PW12_EXECUTE) {
        if (r.a[1] > PW12_MAX_COMMANDS || n != sizeof(r) + r.a[1] * sizeof(command))
            return -1;
    } else if (r.op == PW12_ROOT || r.op == PW12_GRAPHICS || r.op == PW12_COMPUTE || r.op == PW12_PUBLISH) {
        if (n <= sizeof(r))
            return -1;
    } else if (n != sizeof(r))
        return -1;
    response *out = output;
    *out = (response){.magic = PW12_QUERY, .version = PW12_VERSION};
    *length = sizeof(*out);
    ++nr_dispatch;
    command cmd[PW12_MAX_COMMANDS];
    if (r.op == PW12_EXECUTE)
        memcpy(cmd, (const uint8_t *)input + sizeof(r), n - sizeof(r));
    out->hr = handle(gpa, &r, cmd, (const uint8_t *)input + sizeof(r), n - sizeof(r), out, length);
    if (FAILED(out->hr))
        fprintf(stderr, "[pw12] op=%u hr=%08x\n", r.op, (unsigned)out->hr);
    return 0;
}
/* Borrowed only during the daemon's serialized present request, never on
 * the wire. The caller must return the image to D3D12_RESOURCE_STATE_PRESENT. */
HRESULT pw12_present_objects(uint32_t qid, uint32_t imgid, ID3D12Device **dev, ID3D12CommandQueue **queue,
                             ID3D12Resource **image) {
    if (!dev || !queue || !image)
        return E_POINTER;
    *dev = NULL;
    *queue = NULL;
    *image = NULL;
    if (!device || failed || !pw_supported())
        return LOST;
    collect();
    struct slot *q = get(qid, PW12_QUEUE), *img = get(imgid, PW12_IMAGE);
    if (!q || !img || img->state != D3D12_RESOURCE_STATE_PRESENT || (img->last_queue && img->last_queue != qid))
        return E_INVALIDARG;
    *dev = device;
    *queue = q->as.queue;
    *image = img->as.resource;
    return S_OK;
}
extern void pw12_present_shutdown(void) __attribute__((weak));
ABI void ParallelWinD3D12ShutdownV1(void) {
    if (!started)
        return;
    for (unsigned n = 0; n < 200; ++n) {
        collect();
        unsigned busy = 0;
        for (unsigned i = 0; i < PW12_QUEUE_LIMIT; ++i)
            busy += !!batches[i].queue;
        if (!busy)
            break;
        if (n == 199)
            return; /* Daemon process exit frees a lost driver's resources. */
        usleep(1000);
    }
    if (pw12_present_shutdown)
        pw12_present_shutdown();
    for (unsigned i = 0; i < PW12_MAX_EVENT_SLOTS; ++i)
        release_completion(completions + i);
    for (unsigned i = 0; i < PW12_MAX_OBJECTS; ++i)
        discard(slots + i);
    if (device)
        ID3D12Device_Release(device);
    device = NULL;
    fprintf(stderr, "[pw12] dispatch=%u submissions=%u recorded=%u\n", nr_dispatch, nr_submit, nr_commands);
    pw_finish();
}
