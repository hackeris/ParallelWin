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
#include "formats.h"
#include "atlas-spirv.h"
#include "queue.h"
#include "texture-index.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdbool.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <linux/memfd.h>

extern PFN_vkGetInstanceProcAddr pw_begin(FILE *, PFN_vkGetInstanceProcAddr);
extern int pw_finish(void);
extern int pw_supported(void);
extern _Bool pw12_sampler_heaps_supported(ID3D12Device *iface);
extern int pw_independent_blend(void);
extern int pw12_first_instance(void);
extern unsigned pw12_multi_draw(void);
extern int pw12_draw_count(void);
extern uint32_t pw12_query_features(void);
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

typedef struct pw12_req request;
typedef struct pw12_reply response;
typedef struct pw12_cmd command;
struct atlas_pipelines {
    ID3D12PipelineState *variants[2];
    request desc;
    unsigned size;
    uint8_t payload[];
};
/* A unique submission serial for each of the few reusable in-flight
 * positions lets the daemon verify transitive dependencies without
 * installing another GPU fence or waiting on the CPU. */
struct queue_order {
    uint64_t after[PW12_QUEUE_LIMIT];
    uint64_t previous, value;
    bool needs_drain, draining;
};
static uint64_t next_submission;
static unsigned draining;
struct slot {
    union {
        IUnknown *com;
        ID3D12CommandQueue *queue;
        ID3D12CommandAllocator *allocator;
        ID3D12GraphicsCommandList *list;
        ID3D12Fence *fence;
        ID3D12QueryHeap *queries;
        ID3D12Resource *resource;
        ID3D12DescriptorHeap *heap;
        ID3D12Heap *memory_heap;
        ID3D12RootSignature *root;
        ID3D12PipelineState *pso;
        ID3D12CommandSignature *signature;
    } as;
    uint32_t generation, kind;
    D3D12_COMMAND_LIST_TYPE command_type, last_type;
    unsigned inflight;
    /* Slots can move on growth. Store the backing ID, never a slot pointer. */
    uint32_t backing_id, placed_start, placed_end, memory_flags;
    uint32_t w, h, allocator, recorded, state, format, last_queue;
    uint64_t allocator_epoch;
    uint64_t bytes, serial;
    uint32_t root, param_count, param_type[PW12_MAX_PARAMETERS], initial_pso, element_end;
    unsigned indirect_op, indirect_stride;
    uint32_t saved_count, saved_capacity;
    unsigned image_kind, topology;
    enum pw12_axis axis;
    unsigned atlas_sampler;
    struct atlas_pipelines *atlases;
    bool recorded_atlas, deny_srv;
    unsigned table_mask, pixel_tables, sampler_tables;
    struct pw12_table_layout layout;
    uint16_t table_uavs[PW12_MAX_PARAMETERS], table_count[PW12_MAX_PARAMETERS];
    struct pw12_registers registers;
    union {
        struct pw12_samples samples;
        struct queue_order order;
    };
    unsigned constant_words, constant_params, cbv_mask, graphics_only;
    uint8_t constant_start[PW12_MAX_PARAMETERS], constant_size[PW12_MAX_PARAMETERS];
    VkShaderStageFlags cbv_stages[PW12_MAX_PARAMETERS];
    D3D12_DESCRIPTOR_HEAP_TYPE heap_type;
    unsigned second_format, depth_format, depth_writes;
    struct pw12_range *views;
    struct pw12_sampler *samplers;
    struct index_bounds *index_cache;
    unsigned index_capacity;
    struct ranges *ranges;
    uint8_t *initialized, *query_types;
    D3D12_QUERY_HEAP_TYPE query_heap_type;
    struct upload_source *origin;
    command *saved;
    ID3D12Fence *retire;
    int released;
};
struct batch {
    uint64_t serial;
    /* Slots can move between requests when the table grows. In-flight
     * batches pin the queue, its fence, all lists and every bound heap.
     * Store slot indices, never pointers into the growable table. */
    ID3D12Fence *retire;
    unsigned list_count;
    uint16_t lists[PW12_MAX_LISTS];
    uint8_t pinned[PW12_MAX_OBJECTS];
    unsigned view_count;
    struct {
        unsigned heap, index, count;
    } views[PW12_MAX_COMMANDS];
};
static struct slot *slots;
static unsigned slot_count, slot_capacity;
static uint16_t free_slots[PW12_MAX_OBJECTS];
static unsigned free_count;
static unsigned object_limit = PW12_LEGACY_OBJECTS;
static struct batch batches[PW12_QUEUE_LIMIT];
static ID3D12Device *device;
static unsigned sampled_blocks, resource_views, root_word_limit;
static int timestamp_queries;
static unsigned max_draw_count;
static unsigned image_features;
static unsigned target_features;
static uint64_t typed_caps;
static uint32_t storage_formats, filterable_storage;
static D3D_SHADER_MODEL shader_model = D3D_SHADER_MODEL_5_1;
static D3D12_FEATURE_DATA_D3D12_OPTIONS1 shader_ops;
extern uint32_t pw12_max_resource_views(ID3D12Device *);
static uint64_t allocated, peak_live;
#include "host-budget.inc"
static int failed, started;
static unsigned nr_dispatch, nr_submit, nr_commands;
/* This optional export is negotiated entirely inside the daemon. Older
 * loaders never request it and their guests retain the packet transport.
 * Give the kernel exactly one FD, never a guest-specified path or handle.
 * Only opaque upload bytes live here, never request fields or GPU state. */
static int has_upload_transport;
static const uint8_t *upload_view;
static uint64_t shared_bytes;
static unsigned shared_calls;
typedef int (*open_upload_fn)(uint64_t);
static int open_upload(uint64_t size) {
    if (!device || failed || upload_view || size != PW12_UPLOAD_BYTES || !can_charge(size))
        return -1;
    int fd = (int)syscall(SYS_memfd_create, "pw12-upload", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0)
        return -1;
    if (ftruncate(fd, size) || fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) < 0) {
        close(fd);
        return -1;
    }
    void *mapping = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);
    if (mapping == MAP_FAILED) {
        close(fd);
        return -1;
    }
    upload_view = mapping;
    allocated += size;
    return fd;
}
ABI open_upload_fn ParallelWinD3D12GetUploadV1(void) {
    has_upload_transport = 1;
    return open_upload;
}
static HRESULT signal_event(HANDLE event) {
    if (!event)
        return E_INVALIDARG;
    __atomic_store_n((int *)event, 1, __ATOMIC_RELEASE);
    return S_OK;
}
/* IDs are local to the daemon and never carry a Windows event handle.
 * Each slot remains valid until vkd3d has delivered the completion. */
static struct slot *get(uint32_t, uint32_t);
/* Every point uses its own callback. A transient signal must stay latched
 * even when a CPU signal rewinds the fence before Windows polls again. */
extern void pw12_cancel_fence_event(ID3D12Fence *, HANDLE);
struct pw12_member {
    int ready;
    ID3D12Fence *fence;
};
struct pw12_completion {
    struct pw12_member single, *members;
    unsigned count, any;
};
static struct pw12_completion completions[PW12_MAX_EVENT_SLOTS];
static int member_ready(const struct pw12_member *m) {
    return __atomic_load_n(&m->ready, __ATOMIC_ACQUIRE);
}
static int completion_ready(const struct pw12_completion *item) {
    for (unsigned i = 0; i < item->count; ++i)
        if (!!member_ready(item->members + i) == !!item->any)
            return item->any;
    return item->count && !item->any;
}
static void release_completion(struct pw12_completion *item) {
    for (unsigned i = 0; i < item->count; ++i) {
        struct pw12_member *m = item->members + i;
        /* A completed ANY wait must not leave a callback pointing at a
         * recycled slot on a fence which might never be signalled. */
        if (!member_ready(m))
            pw12_cancel_fence_event(m->fence, (HANDLE)&m->ready);
        ID3D12Fence_Release(m->fence);
    }
    if (item->members != &item->single)
        free(item->members);
    *item = (struct pw12_completion){0};
}
static HRESULT arm_event(const request *r, response *out, const uint8_t *payload, unsigned bytes) {
    unsigned index = r->a[0];
    int grouped = r->op == PW12_FENCE_GROUP;
    unsigned count = grouped ? r->a[1] : 1;
    if (index >= PW12_MAX_EVENT_SLOTS || completions[index].count || !count || count > PW12_MAX_OBJECTS ||
        (grouped && (r->id != 1 || r->a[2] > 1 || bytes != count * sizeof(struct pw12_fence_point))))
        return E_INVALIDARG;
    struct pw12_completion *item = completions + index;
    item->members = count == 1 ? &item->single : calloc(count, sizeof(*item->members));
    if (!item->members)
        return E_OUTOFMEMORY;
    item->any = grouped && r->a[2];
    for (unsigned i = 0; i < count; ++i) {
        struct pw12_fence_point point = {.id = r->id, .value = r->x};
        if (grouped)
            memcpy(&point, payload + i * sizeof(point), sizeof(point));
        struct slot *f = get(point.id, PW12_FENCE);
        if (!f || point.reserved) {
            release_completion(item);
            return E_INVALIDARG;
        }
        struct pw12_member *m = item->members + i;
        m->fence = f->as.fence;
        ID3D12Fence_AddRef(m->fence);
        ++item->count;
        HRESULT hr = ID3D12Fence_SetEventOnCompletion(m->fence, point.value, (HANDLE)&m->ready);
        if (FAILED(hr)) {
            release_completion(item);
            return hr;
        }
    }
    if (completion_ready(item)) {
        out->a[0] = 1;
        release_completion(item);
    }
    return S_OK;
}
static uint64_t ready_events(void) {
    uint64_t mask = 0;
    for (unsigned i = 0; i < PW12_MAX_EVENT_SLOTS; ++i) {
        struct pw12_completion *item = completions + i;
        if (completion_ready(item)) {
            mask |= 1ull << i;
            release_completion(item);
        }
    }
    return mask;
}
static bool image_usage(PFN_vkGetPhysicalDeviceImageFormatProperties images, VkPhysicalDevice physical,
                        VkFormat vk, VkImageUsageFlags usage, unsigned *common_edge) {
    VkImageFormatProperties image;
    usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (images(physical, vk, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, usage, 0, &image) != VK_SUCCESS ||
        image.maxExtent.width < PW12_MAX_DIMENSION || image.maxExtent.height < PW12_MAX_DIMENSION ||
        !(image.sampleCounts & VK_SAMPLE_COUNT_1_BIT))
        return false;
    if (common_edge) {
        if (image.maxResourceSize < PW12_MAX_UPLOAD)
            *common_edge = 0;
        if (*common_edge > image.maxExtent.width)
            *common_edge = image.maxExtent.width;
        if (*common_edge > image.maxExtent.height)
            *common_edge = image.maxExtent.height;
    }
    return true;
}
/* A format must work both as a typed D3D12 image and with the actual
 * VkImage usage selected by vkd3d. Report the additional load set as a
 * unit, never infer it from a single storage format. */
static void query_storage_formats(VkPhysicalDevice physical, PFN_vkGetPhysicalDeviceFormatProperties formats,
                                  PFN_vkGetPhysicalDeviceImageFormatProperties images) {
    D3D12_FEATURE_DATA_D3D12_OPTIONS options = {0};
    if (FAILED(ID3D12Device_CheckFeatureSupport(device, D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options))))
        return;
    const VkFormatFeatureFlags required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                          VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
    const unsigned rw = D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD | D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE;
    for (unsigned i = 0; i < PW12_STORAGE_COUNT; ++i) {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT f = {.Format = (DXGI_FORMAT)pw12_storage_formats[i].format};
        VkFormat vk = vkd3d_get_vk_format(f.Format);
        if (vk == VK_FORMAT_UNDEFINED ||
            FAILED(ID3D12Device_CheckFeatureSupport(device, D3D12_FEATURE_FORMAT_SUPPORT, &f, sizeof(f))) ||
            !(f.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW) || (f.Support2 & rw) != rw)
            continue;
        VkFormatProperties props;
        formats(physical, vk, &props);
        if ((props.optimalTilingFeatures & required) != required ||
            !image_usage(images, physical, vk, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, NULL))
            continue;
        storage_formats |= 1u << i;
        if (props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)
            filterable_storage |= 1u << i;
    }
    if (!options.TypedUAVLoadAdditionalFormats || storage_formats != PW12_STORAGE_ALL)
        storage_formats &= PW12_STORAGE_BASE;
    filterable_storage &= storage_formats;
}
/* Probe the actual image combinations and tiling used by committed
 * resources. Do not inherit broader device flags for 1D, 3D, MSAA or
 * mips that the bridge cannot create and bind. */
static void query_formats(PFN_vkGetInstanceProcAddr gpa) {
    VkInstance instance = vkd3d_instance_get_vk_instance(vkd3d_instance_from_device(device));
    VkPhysicalDevice physical = vkd3d_get_vk_physical_device(device);
    image_features = 0;
    target_features = 0;
    unsigned common_edge = PW12_MAX_ATLAS_EDGE;
    PFN_vkGetPhysicalDeviceFormatProperties formats =
        (PFN_vkGetPhysicalDeviceFormatProperties)gpa(instance, "vkGetPhysicalDeviceFormatProperties");
    PFN_vkGetPhysicalDeviceImageFormatProperties images =
        (PFN_vkGetPhysicalDeviceImageFormatProperties)gpa(instance, "vkGetPhysicalDeviceImageFormatProperties");
    if (!formats || !images)
        return;
    query_storage_formats(physical, formats, images);
    const VkFormatFeatureFlags required =
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    for (unsigned i = 0; i < PW12_FORMAT_COUNT; ++i) {
        unsigned f = pw12_formats[i], caps = 0;
        VkFormat vk = f == DXGI_FORMAT_D32_FLOAT ? VK_FORMAT_D32_SFLOAT : vkd3d_get_vk_format((DXGI_FORMAT)f);
        if (vk == VK_FORMAT_UNDEFINED)
            continue;
        VkFormatProperties props;
        formats(physical, vk, &props);
        VkFormatFeatureFlags flags = props.optimalTilingFeatures;
        if (f == DXGI_FORMAT_D32_FLOAT) {
            if ((flags & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) &&
                image_usage(images, physical, vk, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, NULL))
                caps |= PW12_CAP_DEPTH;
            if (caps & PW12_CAP_DEPTH) {
                image_features |= PW12_DEPTH_ONLY;
                if ((flags & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) &&
                    image_usage(images, physical, vk,
                                VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, NULL))
                    image_features |= PW12_SAMPLED_DEPTH;
            }
        } else if (valid_color(f) && (flags & required) == required &&
                   image_usage(images, physical, vk, VK_IMAGE_USAGE_SAMPLED_BIT, &common_edge)) {
            caps |= PW12_CAP_SAMPLE;
            if ((flags & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) &&
                image_usage(images, physical, vk,
                            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, NULL)) {
                caps |= PW12_CAP_RTV;
                if (flags & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT)
                    caps |= PW12_CAP_BLEND;
            }
        }
        if ((!valid_color(f) || f == DXGI_FORMAT_R8G8B8A8_UNORM) && f != DXGI_FORMAT_D32_FLOAT &&
            (props.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT))
            caps |= PW12_CAP_VERTEX;
        typed_caps |= (uint64_t)caps << (5 * i);
        if (f == DXGI_FORMAT_R8G8B8A8_UNORM && (caps & PW12_CAP_RTV) && (storage_formats & storage_bit(f))) {
            VkImageFormatProperties image;
            VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                      VK_IMAGE_USAGE_STORAGE_BIT;
            if (images(physical, vk, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, usage,
                       VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, &image) == VK_SUCCESS &&
                image.maxExtent.width >= PW12_MAX_DIMENSION && image.maxExtent.height >= PW12_MAX_DIMENSION &&
                (image.sampleCounts & VK_SAMPLE_COUNT_1_BIT))
                target_features |= PW12_COLOR_UAV;
        }
    }
    if (common_edge >= 8192)
        image_features |= PW12_ATLAS_8K;
    if (common_edge >= PW12_MAX_ATLAS_EDGE)
        image_features |= PW12_ATLAS_16K;
    else if (common_edge >= 8192)
        image_features |= PW12_FOLDED_ATLAS;
    /* Some devices expose BC1 through BC3 while textureCompressionBC is
     * false. Test each typed format instead of the whole BC family. */
    for (unsigned f = DXGI_FORMAT_BC1_UNORM; f <= DXGI_FORMAT_BC3_UNORM_SRGB; ++f) {
        if (!compressed_bit(f))
            continue;
        VkFormat vk = vkd3d_get_vk_format((DXGI_FORMAT)f);
        if (vk == VK_FORMAT_UNDEFINED)
            continue;
        VkFormatProperties props;
        formats(physical, vk, &props);
        if ((props.optimalTilingFeatures & required) == required &&
            image_usage(images, physical, vk, VK_IMAGE_USAGE_SAMPLED_BIT, NULL))
            sampled_blocks |= compressed_bit(f);
    }
}
static void query_shader_caps(void) {
    /* Only expose the DXIL dialect exercised by both our graphics and
     * compute paths. Neither WaveOps nor Int64ShaderOps is mandatory in
     * SM 6.0. The Vulkan dispatch does not yet support general Int64. */
    D3D12_FEATURE_DATA_SHADER_MODEL sm = {.HighestShaderModel = D3D_SHADER_MODEL_6_0};
    if (FAILED(ID3D12Device_CheckFeatureSupport(device, D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm))) ||
        sm.HighestShaderModel < D3D_SHADER_MODEL_6_0)
        return;
    shader_model = D3D_SHADER_MODEL_6_0;
    D3D12_FEATURE_DATA_D3D12_OPTIONS1 ops = {0};
    if (SUCCEEDED(ID3D12Device_CheckFeatureSupport(device, D3D12_FEATURE_D3D12_OPTIONS1, &ops, sizeof(ops))) &&
        ops.WaveOps && ops.WaveLaneCountMin && ops.WaveLaneCountMin <= ops.WaveLaneCountMax) {
        shader_ops.WaveOps = TRUE;
        shader_ops.WaveLaneCountMin = ops.WaveLaneCountMin;
        shader_ops.WaveLaneCountMax = ops.WaveLaneCountMax;
        shader_ops.TotalLaneCount = ops.TotalLaneCount;
    }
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
#ifdef __OHOS__
        /* vkd3d accepts optional extensions only when the driver provides them. */
        static const char *const external[] = {"VK_OHOS_external_memory"};
        dc.optional_device_extensions = external;
        dc.optional_device_extension_count = 1;
#endif
        HRESULT hr = vkd3d_create_device(&dc, &IID_ID3D12Device, (void **)&device);
        if (FAILED(hr) || !device)
            return FAILED(hr) ? hr : E_FAIL;
        if (!pw_supported())
            return OUT_OF_SCOPE;
        if (r->a[1] == PW12_BASE_SLOTS)
            object_limit = r->a[2] == PW12_OBJECT_SLOTS ? PW12_MAX_OBJECTS : PW12_BASE_OBJECTS;
        query_formats(gpa);
        query_shader_caps();
        VkInstance instance = vkd3d_instance_get_vk_instance(vkd3d_instance_from_device(device));
        budget_init(gpa, instance, vkd3d_get_vk_physical_device(device));
        PFN_vkGetPhysicalDeviceProperties properties =
            (PFN_vkGetPhysicalDeviceProperties)gpa(instance, "vkGetPhysicalDeviceProperties");
        if (!properties)
            return OUT_OF_SCOPE;
        VkPhysicalDeviceProperties limits;
        properties(vkd3d_get_vk_physical_device(device), &limits);
        max_draw_count = pw12_multi_draw() && limits.limits.maxDrawIndirectCount
                             ? limits.limits.maxDrawIndirectCount
                             : 1u;
        /* vkd3d maps DIRECT to a graphics queue. Only expose timestamp
         * heaps when every graphics queue supports vkCmdWriteTimestamp. */
        timestamp_queries = limits.limits.timestampComputeAndGraphics && limits.limits.timestampPeriod > 0;
        root_word_limit = limits.limits.maxPushConstantsSize / sizeof(uint32_t);
        if (root_word_limit > PW12_MAX_ROOT_WORDS)
            root_word_limit = PW12_MAX_ROOT_WORDS;
        resource_views = pw12_max_resource_views(device);
        if (resource_views > PW12_MAX_HEAP)
            resource_views = PW12_MAX_HEAP;
    }
    out->id = 1;
    out->x = object_limit == PW12_MAX_OBJECTS    ? PW12_OBJECT_SLOTS
             : object_limit == PW12_BASE_OBJECTS ? PW12_BASE_SLOTS
                                                 : PW12_LEGACY_SLOTS;
    if (out->x != PW12_LEGACY_SLOTS && r->a[1] != out->x && r->a[2] != out->x)
        return OUT_OF_SCOPE;
    out->a[0] = ID3D12Device_GetNodeCount(device);
    out->a[5] = PW12_BATCHED_EXECUTE | PW12_BATCHED_ROWS | PW12_TYPED_RTV | PW12_DEPTH_MIPS |
                PW12_FENCE_GROUPS | PW12_LONG_LISTS | PW12_PACKED_LISTS | PW12_FORMAT_CAPS |
                PW12_ALLOCATION_QUERY | pw12_query_features() | image_features | PW12_STENCIL_REFERENCE |
                PW12_LIST_GROUPS | PW12_COPY_QUEUES | PW12_PLACED_TEXTURES | PW12_ASYNC_QUEUES |
                PW12_DEVICE_CAPS | PW12_INDIRECT;
    if (pw12_draw_count())
        out->a[5] |= PW12_INDIRECT_COUNT;
    if (timestamp_queries)
        out->a[5] |= PW12_TIMESTAMPS;
    if (has_upload_transport)
        out->a[5] |= PW12_SHARED_UPLOAD;
    out->y = typed_caps;
    out->a[6] = sampled_blocks;
    /* Older clients fall back to 1024 on an out-of-range value. Send
     * the larger layout only through the optional device info query. */
    out->a[7] = resource_views < PW12_BASE_HEAP ? resource_views : PW12_BASE_HEAP;
    if (pw12_sampler_heaps_supported(device))
        out->a[5] |= PW12_SAMPLER_HEAPS;
    for (unsigned i = 0; i < 4; ++i)
        out->a[i + 1] = ID3D12Device_GetDescriptorHandleIncrementSize(device, (D3D12_DESCRIPTOR_HEAP_TYPE)i);
    return S_OK;
}
static HRESULT device_info(const request *r, response *out) {
    if (r->id != 1)
        return E_INVALIDARG;
    out->a[0] = shader_model;
    out->a[1] = shader_ops.WaveLaneCountMin;
    out->a[2] = shader_ops.WaveLaneCountMax;
    out->a[3] = shader_ops.TotalLaneCount;
    out->a[4] = storage_formats;
    out->a[5] = filterable_storage;
    out->a[6] = resource_views;
    out->a[7] = PW12_BUFFER_DENY_SRV | PW12_CS_CONSTANTS | PW12_LARGE_UAV_BUFFERS | PW12_TYPELESS_SRV |
                PW12_TABLE_CBVS | target_features;
    return S_OK;
}
static struct slot *get(uint32_t id, uint32_t kind) {
    if (id % PW12_OBJECT_SLOTS >= slot_count)
        return NULL;
    struct slot *s = slots + (id % PW12_OBJECT_SLOTS);
    return s->as.com && !s->released && s->generation == id / PW12_OBJECT_SLOTS && (!kind || s->kind == kind)
               ? s
               : NULL;
}
/* Only child creation can relocate slots. It begins a new serialized
 * request before resolving any input IDs. Reuse a released slot in O(1)
 * and leave its generation exhausted permanently instead of wrapping. */
static struct slot *reserve(unsigned kind, uint32_t *id) {
    unsigned i;
    uint32_t generation = 1;
    if (free_count) {
        i = free_slots[--free_count];
        generation = slots[i].generation + 1;
    } else {
        if (slot_count == object_limit)
            return NULL;
        if (slot_count == slot_capacity) {
            unsigned capacity = slot_capacity ? 2 * slot_capacity : 64;
            if (capacity > object_limit)
                capacity = object_limit;
            struct slot *larger = realloc(slots, capacity * sizeof(*slots));
            if (!larger)
                return NULL;
            slot_capacity = capacity;
            slots = larger;
        }
        i = slot_count++;
    }
    slots[i] = (struct slot){.generation = generation, .kind = kind};
    *id = generation * PW12_OBJECT_SLOTS + i;
    return slots + i;
}
#include "host-geometry.inc"
static void release_index_cache(struct slot *s);
static void discard(struct slot *s) {
    if (!s->kind)
        return;
    if (s->retire)
        ID3D12Fence_Release(s->retire);
    if (s->as.com)
        IUnknown_Release(s->as.com);
    if (s->atlases) {
        for (unsigned i = 0; i < 2; ++i)
            if (s->atlases->variants[i])
                ID3D12PipelineState_Release(s->atlases->variants[i]);
        free(s->atlases);
    }
    if (s->backing_id) {
        /* A released heap cannot be looked up through get(). Its slot
         * stays pinned until the last native placed image has retired. */
        struct slot *heap = &slots[s->backing_id % PW12_OBJECT_SLOTS];
        if (!--heap->inflight && heap->released)
            discard(heap);
    }
    free(s->saved);
    free(s->views);
    free(s->samplers);
    release_index_cache(s);
    free(s->query_types);
    release_ranges(s->ranges);
    if (s->initialized) {
        allocated -= (s->w + 7u) / 8u;
        free(s->initialized);
    }
    if (s->origin) {
        /* Transfer the live-byte charge to the retained staging allocation. */
        s->origin->charge = s->bytes;
        s->bytes = 0;
        release_source(s->origin);
    }
    allocated -= s->bytes;
    *s = (struct slot){.generation = s->generation};
    if (s->generation < UINT32_MAX / PW12_OBJECT_SLOTS)
        free_slots[free_count++] = (uint16_t)(s - slots);
}
#include "host-queue.inc"
static void collect(void) {
    if (draining)
        collect_drained_queues();
    for (unsigned i = 0; i < PW12_QUEUE_LIMIT; ++i) {
        struct batch *b = batches + i;
        if (!b->retire)
            continue;
        if (ID3D12Fence_GetCompletedValue(b->retire) < b->serial)
            continue;
        for (unsigned j = 0; j < slot_count; ++j)
            if (b->pinned[j]) {
                struct slot *s = slots + j;
                if (!--s->inflight && s->released)
                    discard(s);
            }
        memset(b, 0, offsetof(struct batch, views));
    }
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
/* Allocation queries and creation must use the same physical dimensions.
 * GetCopyableFootprints continues to describe the logical linear buffer. */
static enum pw12_axis physical_image(D3D12_RESOURCE_DESC *d) {
    enum pw12_axis axis = pw12_atlas_axis(d->Width, d->Height, image_features);
    if (axis == PW12_FOLD_X) {
        d->Width /= 2;
        d->Height *= 2;
    } else if (axis == PW12_FOLD_Y) {
        d->Height /= 2;
        d->Width *= 2;
    }
    return axis;
}
/* Request the driver's actual image requirements in the supplied order.
 * No resources, heaps or descriptor IDs are exposed by this query. */
static HRESULT allocation_info(const request *r, const uint8_t *payload, unsigned bytes, response *out) {
    const unsigned n = r->a[0];
    if (!n || n > PW12_MAX_OBJECTS || bytes != n * sizeof(struct pw12_allocation))
        return E_INVALIDARG;
    D3D12_RESOURCE_DESC local[16];
    D3D12_RESOURCE_DESC *descs = n > 16 ? malloc(n * sizeof(*descs)) : local;
    if (!descs)
        return E_OUTOFMEMORY;
    HRESULT hr = S_OK;
    for (unsigned i = 0; i < n; ++i) {
        struct pw12_allocation a;
        memcpy(&a, payload + i * sizeof(a), sizeof(a));
        bool small = a.flags & PW12_SMALL_ALIGNMENT;
        a.flags &= ~PW12_SMALL_ALIGNMENT;
        if ((small && (a.flags || !pw12_small_texture(a.format, a.width, a.height))) ||
            !pw12_valid_allocation(&a, typed_caps, sampled_blocks, image_features, storage_formats, target_features)) {
            hr = E_INVALIDARG;
            break;
        }
        descs[i] = (D3D12_RESOURCE_DESC){
            .Dimension = a.format ? D3D12_RESOURCE_DIMENSION_TEXTURE2D : D3D12_RESOURCE_DIMENSION_BUFFER,
            .Alignment = small ? D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT : 0,
            .Width = a.width,
            .Height = a.height,
            .DepthOrArraySize = 1,
            .MipLevels = a.mips,
            .Format = (DXGI_FORMAT)a.format,
            .SampleDesc = {1, 0},
            .Layout = a.format ? D3D12_TEXTURE_LAYOUT_UNKNOWN : D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
            .Flags = (D3D12_RESOURCE_FLAGS)a.flags};
        if (a.format)
            physical_image(descs + i);
    }
    if (SUCCEEDED(hr)) {
        D3D12_RESOURCE_ALLOCATION_INFO info = ID3D12Device_GetResourceAllocationInfo(device, 0, n, descs);
        out->x = info.SizeInBytes;
        out->y = info.Alignment;
    }
    if (descs != local)
        free(descs);
    return hr;
}
static HRESULT footprint(const request *r, response *out) {
    unsigned format = r->a[2] ? r->a[2] : DXGI_FORMAT_R8G8B8A8_UNORM;
    if (!pw12_image_extent(r->a[0], r->a[1], format, r->a[4] == PW12_SAMPLED, image_features) ||
        r->x > PW12_MAX_UPLOAD || (r->x & 511))
        return E_INVALIDARG;
    D3D12_RESOURCE_DESC d = rgba(r->a[0], r->a[1], format);
    if (r->a[4] == PW12_STORAGE && (storage_formats & storage_bit(format)))
        d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    else if (r->a[4] == PW12_SAMPLED &&
             (valid_color(sampled_type(format)) || (storage_formats & storage_bit(sampled_type(format))) ||
              (compressed_block(format) && !((r->a[0] | r->a[1]) & 3u))))
        d.Flags = D3D12_RESOURCE_FLAG_NONE;
    else if (pw12_is_target(r->a[4])) {
        if (r->a[4] == PW12_COLOR_STORAGE)
            d.Flags = PW12_COLOR_UAV_FLAGS;
        if (!pw12_color_resource(format, d.Flags, typed_caps, storage_formats, target_features))
            return E_INVALIDARG;
    } else
        return E_INVALIDARG;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
    ID3D12Device_GetCopyableFootprints(device, &d, 0, 1, r->x, &fp, &out->a[0], &out->x, &out->y);
    out->a[1] = fp.Footprint.RowPitch;
    return S_OK;
}
static int depth_state(unsigned format, unsigned state) {
    return state == D3D12_RESOURCE_STATE_COMMON || state == D3D12_RESOURCE_STATE_DEPTH_READ ||
           state == D3D12_RESOURCE_STATE_DEPTH_WRITE ||
           (format == DXGI_FORMAT_R32_TYPELESS && state == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}
#include "host-memory.inc"
static HRESULT new_resource(const request *r, struct slot *s, const uint8_t *payload, unsigned payload_size) {
    D3D12_HEAP_PROPERTIES heap = {.CreationNodeMask = 1, .VisibleNodeMask = 1};
    D3D12_RESOURCE_DESC desc;
    D3D12_CLEAR_VALUE clear = {0};
    const D3D12_CLEAR_VALUE *optimized = NULL;
    D3D12_HEAP_FLAGS heap_flags = D3D12_HEAP_FLAG_NONE;
    if (payload_size && (s->kind != PW12_IMAGE || !pw12_is_target(r->a[4]) ||
                         payload_size != sizeof(struct pw12_color_clear)))
        return E_INVALIDARG;
    uint64_t bytes;
    if (s->kind == PW12_IMAGE) {
        s->w = r->a[0];
        s->h = r->a[1];
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        s->format = r->a[2] ? r->a[2] : DXGI_FORMAT_R8G8B8A8_UNORM;
        s->state = r->a[2] ? r->a[3] : D3D12_RESOURCE_STATE_RENDER_TARGET;
        s->image_kind = r->a[4];
        bool sampled = s->image_kind == PW12_SAMPLED, target = pw12_is_target(s->image_kind);
        if (!pw12_image_extent(s->w, s->h, s->format, sampled, image_features))
            return E_INVALIDARG;
        if (s->image_kind == PW12_STORAGE && (r->a[5] || r->a[6] || r->y || r->x || r->a[7]))
            return E_INVALIDARG;
        unsigned block = compressed_block(s->format);
        if (s->image_kind > PW12_COLOR_STORAGE || (s->image_kind == PW12_DEPTH && !depth_format(s->format)) ||
            (s->format == DXGI_FORMAT_D32_FLOAT && s->image_kind != PW12_DEPTH))
            return E_INVALIDARG;
        unsigned required = s->image_kind == PW12_DEPTH ? PW12_CAP_DEPTH
                            : sampled                   ? PW12_CAP_SAMPLE
                                                        : PW12_CAP_RTV;
        if (s->format == DXGI_FORMAT_R32_TYPELESS && s->image_kind == PW12_DEPTH) {
            if (!(image_features & PW12_SAMPLED_DEPTH) || r->x != 1 ||
                r->a[5] != D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)
                return OUT_OF_SCOPE;
        } else if (sampled && !block) {
            if (!sampled_capable(sampled_type(s->format), typed_caps, storage_formats))
                return OUT_OF_SCOPE;
        } else if (s->image_kind == PW12_STORAGE) {
            if (!(storage_formats & storage_bit(s->format)))
                return OUT_OF_SCOPE;
        } else if (target) {
            unsigned flags = s->image_kind == PW12_COLOR_STORAGE ? PW12_COLOR_UAV_FLAGS
                                                                  : D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
            if (!pw12_color_resource(s->format, flags, typed_caps, storage_formats, target_features))
                return OUT_OF_SCOPE;
            if (r->a[6] || r->x || (!r->a[5] && r->y) ||
                (r->a[7] && (r->a[5] || r->a[7] != D3D12_HEAP_FLAG_ALLOW_SHADER_ATOMICS)))
                return E_INVALIDARG;
            heap_flags = (D3D12_HEAP_FLAGS)r->a[7];
            if (payload_size) {
                struct pw12_color_clear value;
                memcpy(&value, payload, sizeof(value));
                if (!value.format || !color_view(s->format, value.format) ||
                    !(format_caps(typed_caps, value.format) & PW12_CAP_RTV))
                    return E_INVALIDARG;
                clear.Format = (DXGI_FORMAT)value.format;
                for (unsigned i = 0; i < 4; ++i) {
                    if (!isfinite(value.color[i]))
                        return E_INVALIDARG;
                    clear.Color[i] = value.color[i];
                }
                optimized = &clear;
            }
        } else if (block ? (!sampled || ((s->w | s->h) & 3u) || !(sampled_blocks & compressed_bit(s->format)))
                         : !(format_caps(typed_caps, s->format) & required))
            return OUT_OF_SCOPE;
        desc = rgba(s->w, s->h, s->format);
        if (r->a[4] == PW12_DEPTH) {
            if (!depth_state(s->format, s->state) || r->a[6] > 1 ||
                (r->a[5] & ~D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) !=
                    D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)
                return E_INVALIDARG;
            desc.Flags = (D3D12_RESOURCE_FLAGS)r->a[5];
            if (r->x > full_mip_count(s->w, s->h))
                return E_INVALIDARG;
            desc.MipLevels = r->x ? (UINT16)r->x : 1;
            if (r->a[6]) {
                clear.Format = DXGI_FORMAT_D32_FLOAT;
                memcpy(&clear.DepthStencil.Depth, r->a + 7, sizeof(float));
                if (!isfinite(clear.DepthStencil.Depth) || clear.DepthStencil.Depth < 0 ||
                    clear.DepthStencil.Depth > 1)
                    return E_INVALIDARG;
                optimized = &clear;
            }
        } else {
            if (!pw12_texture_state(s->image_kind, s->state))
                return E_INVALIDARG;
            if (s->image_kind == PW12_STORAGE)
                desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            if (s->image_kind == PW12_COLOR_STORAGE)
                desc.Flags = PW12_COLOR_UAV_FLAGS;
            if (target && r->a[5])
                return place_texture(r, s, &desc, optimized);
            if (sampled) {
                desc.Flags = D3D12_RESOURCE_FLAG_NONE;
                s->axis = physical_image(&desc);
                if (r->a[6]) {
                    if (r->a[6] != 1 || !pw12_small_texture(s->format, s->w, s->h))
                        return E_INVALIDARG;
                    desc.Alignment = D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT;
                }
                if (r->a[5])
                    return place_texture(r, s, &desc, NULL);
                if (r->y)
                    return E_INVALIDARG;
            }
        }
        bytes = 0;
        for (unsigned i = 0; i < desc.MipLevels; ++i) {
            unsigned w = s->w >> i, h = s->h >> i;
            bytes += block
                         ? (uint64_t)(w / 4) * (h / 4) * block
                         : (uint64_t)(w ? w : 1) * (h ? h : 1) * pw12_copy_stride(copy_layout(s->format));
        }
        bytes = (bytes + 65535) & ~65535ull;
        /* Large images can have driver tiling and metadata overhead.
         * Charge at least the physical resource footprint for them. */
        if (bytes >= (1u << 20)) {
            D3D12_RESOURCE_ALLOCATION_INFO allocation = ID3D12Device_GetResourceAllocationInfo(device, 0, 1, &desc);
            if (allocation.SizeInBytes > bytes)
                bytes = allocation.SizeInBytes;
        }
    } else {
        int geometry = s->kind == PW12_GEOMETRY;
        if (!r->x || r->x > PW12_MAX_UPLOAD)
            return E_INVALIDARG;
        if (s->kind == PW12_BUFFER && (r->a[1] > 1 || (r->a[1] && !pw12_uav_buffer_state(r->a[0]))))
            return E_INVALIDARG;
        if (r->a[2] && (s->kind == PW12_BUFFER || r->a[2] != D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE))
            return E_INVALIDARG;
        s->deny_srv = r->a[2] != 0;
        if (geometry && !valid_geometry_state(s, r->a[0]))
            return OUT_OF_SCOPE;
        heap.Type = s->kind == PW12_UPLOAD     ? D3D12_HEAP_TYPE_UPLOAD
                    : s->kind == PW12_READBACK ? D3D12_HEAP_TYPE_READBACK
                                               : D3D12_HEAP_TYPE_DEFAULT;
        desc = (D3D12_RESOURCE_DESC){.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                     .Width = r->x,
                                     .Height = 1,
                                     .DepthOrArraySize = 1,
                                     .MipLevels = 1,
                                     .SampleDesc = {1, 0},
                                     .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
        s->state = geometry                 ? r->a[0]
                   : s->kind == PW12_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ
                   : s->kind == PW12_BUFFER ? (r->a[1] ? r->a[0] : D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
                                            : D3D12_RESOURCE_STATE_COPY_DEST;
        if (s->kind == PW12_BUFFER)
            desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        else if (s->deny_srv)
            desc.Flags = D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
        bytes = (r->x + 65535) & ~65535ull;
    }
    if (!can_charge(bytes))
        return E_OUTOFMEMORY;
    TRY(ID3D12Device_CreateCommittedResource(device, &heap, heap_flags, &desc,
                                             (D3D12_RESOURCE_STATES)s->state, optimized, &IID_ID3D12Resource,
                                             (void **)&s->as.resource));
    allocated += bytes;
    s->bytes = bytes;
    if (s->kind != PW12_IMAGE)
        s->w = (uint32_t)r->x;
    return S_OK;
}
#include "host-texture.inc"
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
        D3D12_COMMAND_QUEUE_DESC q = {.Type = r->a[1], .NodeMask = r->a[0]};
        s->command_type = q.Type;
        s->order = (struct queue_order){0};
        if (!pw12_queue_type(q.Type) || q.NodeMask > 1)
            return E_INVALIDARG;
        TRY(ID3D12Device_CreateCommandQueue(device, &q, &IID_ID3D12CommandQueue, (void **)&s->as.queue));
        return ID3D12Device_CreateFence(device, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence,
                                        (void **)&s->retire);
    }
    case PW12_ALLOC:
        s->command_type = r->a[0];
        if (!pw12_queue_type(s->command_type))
            return E_INVALIDARG;
        return ID3D12Device_CreateCommandAllocator(device, s->command_type, &IID_ID3D12CommandAllocator,
                                                   (void **)&s->as.allocator);
    case PW12_LIST: {
        struct slot *a = get(r->a[0], PW12_ALLOC);
        if (!a || r->a[1] > 1)
            return E_INVALIDARG;
        s->allocator = r->a[0];
        s->allocator_epoch = a->allocator_epoch;
        s->initial_pso = r->a[2];
        struct slot *p = pipeline(s->initial_pso);
        s->command_type = a->command_type;
        if (s->initial_pso && (!p || s->command_type == D3D12_COMMAND_LIST_TYPE_COPY ||
                               (s->command_type == D3D12_COMMAND_LIST_TYPE_COMPUTE && p->kind != PW12_COMPUTE)))
            return E_INVALIDARG;
        TRY(ID3D12Device_CreateCommandList(device, r->a[1], s->command_type, a->as.allocator,
                                           p ? p->as.pso : NULL, &IID_ID3D12GraphicsCommandList,
                                           (void **)&s->as.list));
        /* Recording is local until ExecuteCommandLists. Keeping this list
         * closed also permits a first allocator Reset after Close, even if
         * the application never submitted the initial empty list. */
        return ID3D12GraphicsCommandList_Close(s->as.list);
    }
    case PW12_MEMORY_HEAP:
        return create_memory_heap(r, s);
    case PW12_QUERY_HEAP:
        return create_queries(r, s);
    case PW12_FENCE:
        s->order = (struct queue_order){.value = r->x};
        return ID3D12Device_CreateFence(device, r->x, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence,
                                        (void **)&s->as.fence);
    case PW12_ROOT:
        return root_create(r, s, payload, bytes);
    case PW12_SIGNATURE:
        return bytes ? E_INVALIDARG : create_signature(r, s);
    case PW12_GRAPHICS:
    case PW12_COMPUTE:
        return pipeline_create(r, s, payload, bytes, PW12_LINEAR);
    case PW12_IMAGE:
    case PW12_READBACK:
    case PW12_BUFFER:
    case PW12_UPLOAD:
    case PW12_GEOMETRY:
        return new_resource(r, s, payload, bytes);
    case PW12_HEAP: {
        s->w = r->a[1] ? r->a[1] : 1;
        const int sampler = r->a[2] == PW12_HEAP_SAMPLERS;
        const int shader_visible = sampler || r->a[2] == PW12_HEAP_VIEWS;
        if (r->a[2] > PW12_HEAP_SAMPLERS || r->a[0] > 1 ||
            s->w > (sampler          ? PW12_MAX_VIEWS
                    : shader_visible ? resource_views
                                     : PW12_MAX_RTV))
            return E_INVALIDARG;
        if (sampler && !pw12_sampler_heaps_supported(device))
            return OUT_OF_SCOPE;
        s->heap_type = sampler                    ? D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER
                       : shader_visible           ? D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV
                       : r->a[2] == PW12_HEAP_DSV ? D3D12_DESCRIPTOR_HEAP_TYPE_DSV
                                                  : D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        D3D12_DESCRIPTOR_HEAP_DESC d = {.Type = s->heap_type,
                                        .Flags = shader_visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE
                                                                : D3D12_DESCRIPTOR_HEAP_FLAG_NONE,
                                        .NodeMask = r->a[0],
                                        .NumDescriptors = s->w};
        /* Account for descriptor metadata and Vulkan sets independently
         * from the number of frames currently referencing the heap. */
        uint64_t charge = (uint64_t)s->w * (shader_visible ? 256u : 128u);
        if (!can_charge(charge))
            return E_OUTOFMEMORY;
        TRY(ID3D12Device_CreateDescriptorHeap(device, &d, &IID_ID3D12DescriptorHeap, (void **)&s->as.heap));
        s->bytes = charge;
        allocated += charge;
        if (shader_visible) {
            if (sampler)
                s->samplers = calloc(s->w, sizeof(*s->samplers));
            else
                s->views = calloc(s->w, sizeof(*s->views));
            if (!s->views && !s->samplers)
                return E_OUTOFMEMORY;
            if (!pw_supported())
                return OUT_OF_SCOPE;
        }
        return S_OK;
    }
    }
    return E_INVALIDARG;
}
/* The command replay cache excludes mutable upload data. Validate every
 * referenced range before the first write, including on repeated executes. */
static HRESULT publish_ranges(const uint8_t *data, unsigned count, unsigned bytes, const struct batch *batch,
                              struct command_state *st) {
    struct update {
        struct slot *resource;
        struct pw12_rows rows;
        uint32_t offset, size;
        const uint8_t *bytes;
    } updates[PW12_INLINE_COMMANDS];
    const uint8_t *headers = data;
    data += count * sizeof(struct pw12_range);
    for (unsigned i = 0; i < count; ++i) {
        struct pw12_range r;
        memcpy(&r, headers + i * sizeof(r), sizeof(r));
        struct update *u = updates + i;
        *u = (struct update){
            .resource = get(r.resource, PW12_UPLOAD), .offset = r.offset, .size = r.size & ~PW12_PACKED_ROWS};
        if (!u->resource || !batch->pinned[u->resource - slots] || u->size > bytes)
            return E_INVALIDARG;
        bytes -= u->size;
        if (r.size & PW12_PACKED_ROWS) {
            if (u->size <= sizeof(u->rows))
                return E_INVALIDARG;
            memcpy(&u->rows, data, sizeof(u->rows));
            if (!u->rows.pitch)
                return E_INVALIDARG;
            data += sizeof(u->rows);
            u->size -= sizeof(u->rows);
        }
        if (!valid_update(u->resource, u->offset, u->size, u->rows))
            return E_INVALIDARG;
        u->bytes = data;
        data += u->size;
    }
    if (bytes)
        return E_INVALIDARG;
    for (unsigned i = 0; i < count; ++i) {
        const struct update *u = updates + i;
        TRY(publish_upload(u->resource, u->offset, u->bytes, u->size, u->rows));
        locate_indices(st->jobs, st->job_count, u->resource, u->offset, update_span(u->size, u->rows),
                       u->rows.pitch ? NULL : u->bytes);
    }
    return S_OK;
}
/* List reset is metadata until native recording. Validate the allocator
 * generation captured by the client, so deferring the reset cannot revive
 * a closed list invalidated by a later CommandAllocator::Reset. */
static HRESULT reset_list(struct slot *list, uint32_t allocator, uint32_t pso, uint64_t epoch,
                          uint64_t serial) {
    struct slot *a = get(allocator, PW12_ALLOC);
    if (list->kind != PW12_LIST || !a || list->command_type != a->command_type ||
        (pso && (!pipeline(pso) || list->command_type == D3D12_COMMAND_LIST_TYPE_COPY ||
                 (list->command_type == D3D12_COMMAND_LIST_TYPE_COMPUTE && !get(pso, PW12_COMPUTE)))))
        return E_INVALIDARG;
    if (serial) {
        if (epoch != a->allocator_epoch || serial < list->serial)
            return E_INVALIDARG;
        if (serial == list->serial)
            return list->allocator == allocator && list->initial_pso == pso && list->allocator_epoch == epoch
                       ? S_OK
                       : E_INVALIDARG;
    }
    list->recorded = 0;
    list->allocator = allocator;
    list->allocator_epoch = a->allocator_epoch;
    list->initial_pso = pso;
    list->serial = serial;
    return S_OK;
}
struct recording {
    struct slot *list, *allocator, *initial;
    const command *commands;
    unsigned count;
    const uint8_t *axes;
};
static HRESULT begin_recording(struct recording *part, struct batch *b, struct command_state *st,
                               const command *cmds, D3D12_COMMAND_LIST_TYPE type, uint32_t id,
                               uint32_t allocator, uint32_t pso, uint64_t epoch, uint64_t serial) {
    struct slot *l = get(id, PW12_LIST);
    if (!l || l->command_type != type || l->inflight || b->pinned[l - slots])
        return E_INVALIDARG;
    if (serial)
        TRY(reset_list(l, allocator, pso, epoch, serial));
    else if (allocator || pso || epoch || l->serial)
        return E_INVALIDARG;
    struct slot *initial = pipeline(l->initial_pso);
    struct slot *a = get(l->allocator, PW12_ALLOC);
    /* Replaying a list after its allocator has been reset is invalid. */
    if ((l->initial_pso && !initial) || !a || l->allocator_epoch != a->allocator_epoch)
        return E_INVALIDARG;
    b->pinned[l - slots] = b->pinned[a - slots] = 1;
    if (initial)
        b->pinned[initial - slots] = 1;
    st->pso = initial;
    *part = (struct recording){l, a, initial, cmds, 0, NULL};
    return S_OK;
}
static HRESULT end_recording(struct recording *part, const command *end) {
    struct slot *l = part->list;
    part->count = end - part->commands;
    if (l->recorded && (l->saved_count != part->count ||
                        (l->saved_count && memcmp(l->saved, part->commands, l->saved_count * sizeof(command)))))
        return E_INVALIDARG;
    return S_OK;
}
static HRESULT record_commands(const struct recording *part) {
    struct slot *l = part->list, *allocator = part->allocator, *initial = part->initial;
    const command *cmds = part->commands;
    /* Heap contents can change between executions of the same closed
     * list. Keep the derived layout per draw separate from the immutable
     * wire bytes. Re-record only when a pipeline selection changed. */
    if (!l->recorded || l->recorded_atlas != !!part->axes ||
        (part->axes && memcmp(l->saved + part->count, part->axes, part->count))) {
        if (l->saved_capacity < part->count) {
            size_t stride = sizeof(*cmds) + !!(image_features & PW12_FOLDED_ATLAS);
            uint64_t growth = (part->count - l->saved_capacity) * stride;
            if (!can_charge(growth))
                return E_OUTOFMEMORY;
            command *replacement = realloc(l->saved, part->count * stride);
            if (!replacement)
                return E_OUTOFMEMORY;
            l->saved = replacement;
            l->saved_capacity = part->count;
            l->bytes += growth;
            allocated += growth;
        }
        if (part->count)
            memcpy(l->saved, cmds, part->count * sizeof(*cmds));
        l->saved_count = part->count;
        l->recorded = 0;
        l->recorded_atlas = !!part->axes;
        if (part->axes)
            memcpy(l->saved + part->count, part->axes, part->count);
        struct slot *pso = initial;
        enum pw12_axis active = PW12_LINEAR;
        TRY(ID3D12GraphicsCommandList_Reset(l->as.list, allocator->as.allocator,
                                            initial ? initial->as.pso : NULL));
        for (unsigned i = 0; i < part->count; ++i) {
            const command *c = cmds + i;
            if (c->op > PW12_COPY_TEXTURE) {
                if (part->axes) {
                    if (c->op == PW12_PSO) {
                        pso = pipeline(c->id);
                        active = PW12_LINEAR;
                    } else if (pw12_draw_command(c) && active != part->axes[i]) {
                        active = part->axes[i];
                        ID3D12GraphicsCommandList_SetPipelineState(
                            l->as.list, active ? pso->atlases->variants[active - 1] : pso->as.pso);
                    }
                }
                emit_command(l->as.list, c);
                continue;
            }
            struct slot *img = get(c->id, 0);
            if (c->op == PW12_CLEAR) {
                D3D12_CPU_DESCRIPTOR_HANDLE cpu = color_handle(img, c->other, c->aux, c->a[4]);
                ID3D12GraphicsCommandList_ClearRenderTargetView(l->as.list, cpu, c->rgba, 0, NULL);
            } else if (c->op == PW12_TRANSITION) {
                D3D12_RESOURCE_BARRIER brr = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                              .Transition = {.pResource = img->as.resource,
                                                             .Subresource = 0,
                                                             .StateBefore = (D3D12_RESOURCE_STATES)c->a[0],
                                                             .StateAfter = (D3D12_RESOURCE_STATES)c->a[1]}};
                ID3D12GraphicsCommandList_ResourceBarrier(l->as.list, 1, &brr);
            } else {
                emit_texture_copy(l->as.list, c, img);
            }
        }
        TRY(ID3D12GraphicsCommandList_Close(l->as.list));
        l->recorded = 1;
    }
    return S_OK;
}
static HRESULT submit_recording(const request *r, const struct recording *parts, unsigned count, struct slot *q,
                                struct batch *b, const uint32_t *states, const uint8_t *promoted) {
    ID3D12CommandList *lists[PW12_MAX_LISTS];
    for (unsigned i = 0; i < count; ++i) {
        TRY(record_commands(parts + i));
        lists[i] = (ID3D12CommandList *)parts[i].list->as.list;
        b->lists[i] = parts[i].list - slots;
    }
    if (!pw_supported())
        return OUT_OF_SCOPE;
    /* One native submission preserves the ordering and promotion/decay
     * boundary. A single retirement fence covers every list in it. */
    ID3D12CommandQueue_ExecuteCommandLists(q->as.queue, count, lists);
    b->retire = q->retire;
    b->list_count = count;
    b->serial = q->serial = ++next_submission;
    q->order.after[b - batches] = b->serial;
    q->order.needs_drain = false;
    for (unsigned i = 0; i < slot_count; ++i)
        if (b->pinned[i]) {
            slots[i].inflight++;
            /* Promotion applies across every list in this submission. COPY
             * queues decay textures too, including implicit writes. */
            bool decay =
                slots[i].kind == PW12_GEOMETRY || slots[i].kind == PW12_BUFFER ||
                (slots[i].kind == PW12_IMAGE && (q->command_type == D3D12_COMMAND_LIST_TYPE_COPY ||
                                                 (promoted[i] && states[i] != D3D12_RESOURCE_STATE_COPY_DEST)));
            slots[i].state = decay ? D3D12_RESOURCE_STATE_COMMON : states[i];
            slots[i].last_queue = r->id;
            slots[i].last_type = q->command_type;
        }
    ++nr_submit;
    nr_commands += r->a[1] - (count - 1);
    HRESULT hr = ID3D12CommandQueue_Signal(q->as.queue, q->retire, b->serial);
    if (FAILED(hr))
        failed = 1;
    return hr;
}
static HRESULT stage_geometry(struct geometry_transaction *tx, const command *cmds, unsigned n,
                              struct command_state *st) {
    unsigned j = 0;
    for (unsigned i = 0; i < n; ++i) {
        const command *c = cmds + i;
        if (c->op == PW12_COPY_BUFFER || c->op == PW12_RESOLVE_QUERY)
            TRY(stage_copy(tx, c));
        if (j < st->job_count && st->jobs[j].draw == c) {
            TRY(validate_job(st->jobs + j, st));
            ++j;
        }
    }
    return j == st->job_count ? S_OK : E_INVALIDARG;
}
static HRESULT execute(const request *r, const command *cmds, const uint8_t *updates) {
    struct slot *q = get(r->id, PW12_QUEUE);
    if (!q)
        return E_INVALIDARG;
    struct batch *b = NULL;
    for (unsigned i = 0; i < PW12_QUEUE_LIMIT; ++i)
        if (!batches[i].retire) {
            b = &batches[i];
            break;
        }
    if (!b)
        return STILL_DRAWING;
    uint32_t states[PW12_MAX_OBJECTS];
    for (unsigned i = 0; i < slot_count; ++i)
        states[i] = slots[i].state;
    memset(b, 0, offsetof(struct batch, views));
    b->pinned[q - slots] = 1;
    /* Only this daemon thread validates submissions. Jobs never escape
     * execute(), and each entry is fully initialized before use. */
    static struct index_job jobs[PW12_MAX_COMMANDS];
    static uint8_t axes[PW12_MAX_COMMANDS];
    if (image_features & PW12_FOLDED_ATLAS)
        memset(axes, 0, r->a[1]);
    struct command_state st = {.jobs = jobs};
    struct recording parts[PW12_MAX_LISTS];
    unsigned count = 1;
    TRY(begin_recording(parts, b, &st, cmds, q->command_type, r->a[0], r->a[4], r->a[5], r->x, r->y));
    /* Preflight the entire packet before touching any native command list. */
    for (unsigned i = 0; i < r->a[1]; ++i) {
        const command *c = cmds + i;
        if (c->op == PW12_NEXT_LIST) {
            if (count >= PW12_MAX_LISTS || st.active_query)
                return E_INVALIDARG;
            TRY(end_recording(&parts[count - 1], c));
            memset(&st, 0, offsetof(struct command_state, promoted));
            uint64_t epoch = c->a[0] | ((uint64_t)c->a[1] << 32);
            TRY(begin_recording(&parts[count], b, &st, c + 1, q->command_type, c->id, c->other, c->aux, epoch,
                                c->offset));
            ++count;
            continue;
        }
        if (q->command_type == D3D12_COMMAND_LIST_TYPE_COPY &&
            (!pw12_copy_command(c->op) ||
             (c->op == PW12_TRANSITION && (!pw12_copy_state(c->a[0]) || !pw12_copy_state(c->a[1])))))
            return E_INVALIDARG;
        if (q->command_type == D3D12_COMMAND_LIST_TYPE_COMPUTE &&
            (!pw12_compute_command(c->op) || (c->op == PW12_PSO && !get(c->id, PW12_COMPUTE)) ||
             (c->op == PW12_EXECUTE_INDIRECT && c->aux != PW12_DISPATCH) ||
             (c->op == PW12_ROOT_CBV && !c->a[1]) ||
             ((c->op == PW12_END_QUERY || c->op == PW12_RESOLVE_QUERY) &&
              c->aux != D3D12_QUERY_TYPE_TIMESTAMP) ||
             (c->op == PW12_TRANSITION && (!pw12_compute_state(c->a[0]) || !pw12_compute_state(c->a[1])))))
            return E_INVALIDARG;
        /* Conditional rendering covers graphics draws here. Reject other
         * predicable work if it cannot be skipped with the same semantics. */
        if (st.predicated && (c->op == PW12_CLEAR || c->op == PW12_CLEAR_DEPTH || c->op == PW12_COPY_BUFFER ||
                              c->op == PW12_COPY_TEXTURE || c->op == PW12_DISPATCH ||
                              c->op == PW12_EXECUTE_INDIRECT))
            return OUT_OF_SCOPE;
        if (c->op > PW12_COPY_TEXTURE) {
            TRY(validate_command(c, &st, b, states));
            if (pw12_draw_command(c) && st.draw_axis) {
                axes[i] = st.draw_axis;
                parts[count - 1].axes = axes + (parts[count - 1].commands - cmds);
            }
            continue;
        }
        struct slot *img = get(c->id, 0);
        if (!img || (img->kind != PW12_IMAGE &&
                     ((img->kind != PW12_BUFFER && img->kind != PW12_GEOMETRY) || c->op != PW12_TRANSITION)))
            return E_INVALIDARG;
        b->pinned[img - slots] = 1;
        uint32_t *state = &states[img - slots];
        switch (c->op) {
        case PW12_CLEAR: {
            struct slot *h = get(c->other, PW12_HEAP);
            if (!h || h->heap_type != D3D12_DESCRIPTOR_HEAP_TYPE_RTV || !pw12_is_target(img->image_kind) ||
                !color_view(img->format, c->a[4]) || c->aux >= h->w ||
                *state != D3D12_RESOURCE_STATE_RENDER_TARGET)
                return E_INVALIDARG;
            for (unsigned j = 0; j < 4; ++j)
                if (!isfinite(c->rgba[j]))
                    return E_INVALIDARG;
            b->pinned[h - slots] = 1;
            break;
        }
        case PW12_TRANSITION:
            if (img->kind == PW12_GEOMETRY || img->kind == PW12_BUFFER) {
                bool uav = img->kind == PW12_BUFFER;
                if ((*state != D3D12_RESOURCE_STATE_COMMON && c->a[0] != *state) || c->a[0] == c->a[1] ||
                    (uav ? (!pw12_uav_buffer_state(c->a[0]) || !pw12_uav_buffer_state(c->a[1]))
                         : (!valid_geometry_state(img, c->a[0]) || !valid_geometry_state(img, c->a[1]))))
                    return E_INVALIDARG;
                st.promoted[img - slots] = 0;
                *state = c->a[1];
                break;
            }
            /* After decay an explicit barrier can name COMMON or the
             * promotable state used before this Execute boundary. */
            if (c->a[0] == c->a[1] ||
                (c->a[0] != *state &&
                 (*state != D3D12_RESOURCE_STATE_COMMON || img->kind != PW12_IMAGE ||
                  img->image_kind == PW12_DEPTH ||
                  !pw12_texture_state(PW12_SAMPLED, c->a[0]))))
                return E_INVALIDARG;
            if (img->image_kind == PW12_DEPTH) {
                if (!depth_state(img->format, c->a[1]))
                    return E_INVALIDARG;
            } else if (!pw12_texture_state(img->image_kind, c->a[0]) ||
                       !pw12_texture_state(img->image_kind, c->a[1]))
                return E_INVALIDARG;
            *state = c->a[1];
            if (img->kind == PW12_IMAGE) {
                st.promoted[img - slots] = 0;
                ++st.image_serial;
            }
            break;
        case PW12_COPY_TEXTURE:
            TRY(validate_texture_copy(c, img, b, states, st.promoted));
            break;
        default:
            return E_INVALIDARG;
        }
    }
    if (st.active_query)
        return E_INVALIDARG;
    TRY(end_recording(&parts[count - 1], cmds + r->a[1]));
    TRY(validate_handoffs(q, b));
    if (r->a[2])
        TRY(publish_ranges(updates, r->a[2], r->a[3], b, &st));
    if (!st.geometry_copies) {
        for (unsigned i = 0; i < st.job_count; ++i)
            TRY(validate_job(jobs + i, &st));
        TRY(submit_recording(r, parts, count, q, b, states, st.promoted));
        commit_queries(&st);
        return S_OK;
    }
    struct geometry_transaction tx = {0};
    HRESULT hr = stage_geometry(&tx, cmds, r->a[1], &st);
    if (SUCCEEDED(hr))
        hr = submit_recording(r, parts, count, q, b, states, st.promoted);
    finish_copies(&tx, SUCCEEDED(hr));
    if (SUCCEEDED(hr))
        commit_queries(&st);
    return hr;
}
/* Never read past the packed command area into the attached updates.
 * Decoded commands go through the same validation as raw commands. */
static HRESULT unpack_commands(command *dst, unsigned count, const uint8_t *src, unsigned bytes) {
    memset(dst, 0, count * sizeof(*dst));
    unsigned pos = 0;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t header;
        if (bytes - pos < 4)
            return E_INVALIDARG;
        memcpy(&header, src + pos, 4);
        pos += 4;
        if (header & (1u << 16))
            return E_INVALIDARG;
        dst[i].op = header & UINT16_MAX;
        uint32_t mask = header >> 16;
        while (mask) {
            if (bytes - pos < 4)
                return E_INVALIDARG;
            memcpy((uint8_t *)&dst[i] + 4 * __builtin_ctz(mask), src + pos, 4);
            pos += 4;
            mask &= mask - 1;
        }
    }
    return pos == bytes ? S_OK : E_INVALIDARG;
}
/* Reassemble the CPU recording before touching an allocator, changing
 * image states or submitting any work. Prefix chunks cannot hold references
 * to native objects, and neither a released ID nor another recording can
 * consume them. Short lists have separate scratch storage and can interleave.
 * The private daemon dispatches requests serially. */
static HRESULT record_chunk(const request *r, const uint8_t *payload) {
    static command incoming[PW12_MAX_COMMANDS], single[PW12_PACKET_COMMANDS];
    static request head;
    static unsigned written;
    const int final = r->op == PW12_EXECUTE;
    unsigned offset = r->a[6], n = final ? r->a[1] - offset : PW12_PACKET_COMMANDS;
    command *commands = incoming;
    if (r->a[7]) {
        if (n <= PW12_PACKET_COMMANDS)
            commands = single;
        else
            written = 0;
        TRY(unpack_commands(commands, n, payload, r->a[7]));
        return execute(r, commands, payload + r->a[7]);
    }
    if (final && !offset)
        commands = single;
    else if (!offset) {
        written = 0;
        if (!get(r->id, PW12_QUEUE) || !get(r->a[0], PW12_LIST))
            return E_INVALIDARG;
        head = *r;
    } else if (offset != written || r->id != head.id || r->a[0] != head.a[0] || r->a[1] != head.a[1] ||
               r->a[4] != head.a[4] || r->a[5] != head.a[5] || r->x != head.x || r->y != head.y) {
        written = 0;
        return E_INVALIDARG;
    }
    memcpy(commands + offset, payload, n * sizeof(command));
    if (!final) {
        written = offset + n;
        return S_OK;
    }
    if (offset)
        written = 0;
    return execute(r, commands, payload + n * sizeof(command));
}
static HRESULT handle(PFN_vkGetInstanceProcAddr gpa, const request *r, const uint8_t *payload,
                      unsigned payload_bytes, response *out, uint32_t *size) {
    if (failed)
        return LOST;
    collect();
    if (r->op == PW12_SERIALIZE)
        return serialize_root(r, payload, payload_bytes, out, size);
    if (r->op == PW12_DEVICE)
        return init_device(gpa, r, out);
    if (!device || !pw_supported())
        return OUT_OF_SCOPE;
    if (r->op == PW12_DEVICE_INFO)
        return device_info(r, out);
    if ((r->op >= PW12_QUEUE && r->op <= PW12_HEAP) || (r->op >= PW12_ROOT && r->op <= PW12_BUFFER) ||
        r->op == PW12_GEOMETRY || r->op == PW12_QUERY_HEAP || r->op == PW12_MEMORY_HEAP ||
        r->op == PW12_SIGNATURE) {
        struct slot *s = reserve(r->op, &out->id);
        if (!s)
            return E_OUTOFMEMORY;
        HRESULT hr = create_child(r, s, payload, payload_bytes);
        if (SUCCEEDED(hr) && r->op == PW12_ROOT && (r->a[1] & PW12_TABLE_CBVS))
            memcpy(out->a, &s->layout, sizeof(s->layout));
        if (SUCCEEDED(hr) && r->op == PW12_QUEUE && s->command_type != D3D12_COMMAND_LIST_TYPE_COPY &&
            timestamp_queries) {
            UINT64 frequency;
            if (SUCCEEDED(ID3D12CommandQueue_GetTimestampFrequency(s->as.queue, &frequency)))
                out->x = frequency;
        }
        if (FAILED(hr)) {
            discard(s);
            out->id = 0;
        }
        return hr;
    }
    if (r->op == PW12_ALLOCATIONS && r->id == 1)
        return allocation_info(r, payload, payload_bytes, out);
    if (r->op == PW12_FOOTPRINT && r->id == 1)
        return footprint(r, out);
    if (r->op == PW12_GET_REMOVAL && r->id == 1)
        return ID3D12Device_GetDeviceRemovedReason(device);
    if (r->op == PW12_EXECUTE || r->op == PW12_RECORD_CHUNK)
        return record_chunk(r, payload);
    if (r->op == PW12_WRITE_SAMPLERS)
        return write_samplers(r, payload, payload_bytes);
    if (r->op == PW12_WRITE_VIEWS)
        return write_views(r, payload, payload_bytes);
    if (r->op == PW12_FENCE_ARM || r->op == PW12_FENCE_GROUP)
        return arm_event(r, out, payload, payload_bytes);
    if (r->op == PW12_FENCE_EVENTS) {
        out->x = ready_events();
        return S_OK;
    }
    struct slot *s = get(r->id, 0);
    if (!s)
        return E_INVALIDARG;
    switch (r->op) {
    case PW12_WRITE_SRV:
    case PW12_WRITE_UAV:
    case PW12_WRITE_CBV:
        return write_view(r, s);
    case PW12_PUBLISH_SHARED:
        if (!upload_view || !r->y || r->y > PW12_UPLOAD_BYTES)
            return E_INVALIDARG;
        /* publish_upload validates both the byte span and optional row
         * layout. Only its private resource copy outlives this call. */
        TRY(publish_upload(s, r->x, upload_view, (unsigned)r->y, (struct pw12_rows){r->a[0], r->a[1]}));
        ++shared_calls;
        shared_bytes += r->y;
        return S_OK;
    case PW12_PUBLISH:
        return publish_upload(s, r->x, payload, payload_bytes, (struct pw12_rows){0});
    case PW12_PUBLISH_ROWS:
        if (!r->a[0])
            return E_INVALIDARG;
        return publish_upload(s, r->x, payload, payload_bytes, (struct pw12_rows){r->a[0], r->a[1]});
    case PW12_FREE:
        TRY(drain_queue(s));
        s->released = 1;
        if (!s->inflight)
            discard(s);
        return S_OK;
    case PW12_WAIT:
    case PW12_SIGNAL: {
        struct slot *f = get(r->a[0], PW12_FENCE);
        if (!f || s->kind != PW12_QUEUE)
            return E_INVALIDARG;
        if (r->op == PW12_WAIT)
            return queue_wait(s, f, r->x);
        TRY(ID3D12CommandQueue_Signal(s->as.queue, f->as.fence, r->x));
        signal_order(f, s, r->x);
        return S_OK;
    }
    case PW12_SIGNAL_CPU:
        if (s->kind != PW12_FENCE)
            return E_INVALIDARG;
        TRY(ID3D12Fence_Signal(s->as.fence, r->x));
        signal_order(s, NULL, r->x);
        return S_OK;
    case PW12_COMPLETED:
        if (s->kind != PW12_FENCE)
            return E_INVALIDARG;
        out->x = ID3D12Fence_GetCompletedValue(s->as.fence);
        return S_OK;
    case PW12_MAP: {
        if (s->kind != PW12_READBACK || r->x > s->w || r->y > s->w - r->x || !r->y || r->y > PW12_MAX_READ)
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
        out->x = ++s->allocator_epoch;
        return S_OK;
    case PW12_RESET_LIST:
        return reset_list(s, r->a[0], r->a[1], 0, 0);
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
    if (r.op == PW12_EXECUTE || r.op == PW12_RECORD_CHUNK) {
        if (r.a[1] > PW12_MAX_COMMANDS || r.a[6] > r.a[1] || r.a[6] % PW12_PACKET_COMMANDS)
            return -1;
        unsigned left = r.a[1] - r.a[6];
        unsigned command_bytes = r.a[7] ? r.a[7] : left * sizeof(command);
        if (r.a[7] && (r.a[6] || r.op != PW12_EXECUTE || (r.a[7] & 3u) || r.a[7] < 4 * left ||
                       r.a[7] > left * sizeof(command)))
            return -1;
        if (r.op == PW12_RECORD_CHUNK) {
            if (left <= PW12_PACKET_COMMANDS || r.a[2] || r.a[3] ||
                n != sizeof(r) + PW12_PACKET_COMMANDS * sizeof(command))
                return -1;
        } else if ((!left && r.a[6]) || command_bytes > PW12_MAX_READ || r.a[2] > r.a[1] ||
                   r.a[2] > PW12_INLINE_COMMANDS || r.a[3] > PW12_MAX_READ || (!r.a[2] && r.a[3]) ||
                   n != sizeof(r) + command_bytes + r.a[2] * sizeof(struct pw12_range) + r.a[3])
            return -1;
    } else if (r.op == PW12_ROOT || r.op == PW12_GRAPHICS || r.op == PW12_COMPUTE || r.op == PW12_PUBLISH ||
               r.op == PW12_PUBLISH_ROWS || r.op == PW12_WRITE_VIEWS || r.op == PW12_WRITE_SAMPLERS ||
               r.op == PW12_FENCE_GROUP || r.op == PW12_ALLOCATIONS) {
        if (n <= sizeof(r))
            return -1;
    } else if (r.op == PW12_IMAGE) {
        if (n != sizeof(r) && n != sizeof(r) + sizeof(struct pw12_color_clear))
            return -1;
    } else if (r.op == PW12_SERIALIZE) {
        if (n > sizeof(r) + PW12_MAX_ROOT_PAYLOAD)
            return -1;
    } else if (n != sizeof(r))
        return -1;
    response *out = output;
    *out = (response){.magic = PW12_QUERY, .version = PW12_VERSION};
    *length = sizeof(*out);
    ++nr_dispatch;
    out->hr = handle(gpa, &r, (const uint8_t *)input + sizeof(r), n - sizeof(r), out, length);
    if (allocated > peak_live)
        peak_live = allocated;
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
    if (!q || q->command_type != D3D12_COMMAND_LIST_TYPE_DIRECT || !img || img->image_kind != PW12_COLOR ||
        !valid_color(img->format) || img->state != D3D12_RESOURCE_STATE_PRESENT ||
        (img->last_queue && img->last_queue != qid))
        return E_INVALIDARG;
    *dev = device;
    *queue = q->as.queue;
    *image = img->as.resource;
    return S_OK;
}
/* Private, in-process handoff. Neither handle is ever serialized for the guest. */
ABI HRESULT ParallelWinD3D12GetDeviceV1(VkPhysicalDevice *physical, VkDevice *logical) {
    if (!physical || !logical || !device)
        return E_INVALIDARG;
    *physical = vkd3d_get_vk_physical_device(device);
    *logical = vkd3d_get_vk_device(device);
    return *physical && *logical ? S_OK : E_FAIL;
}

extern void pw12_present_shutdown(void) __attribute__((weak));
ABI void ParallelWinD3D12ShutdownV1(void) {
    if (!started)
        return;
    for (unsigned i = 0; i < slot_count; ++i)
        if (FAILED(drain_queue(slots + i)))
            return;
    for (unsigned n = 0; n < 200; ++n) {
        collect();
        unsigned busy = draining;
        for (unsigned i = 0; i < PW12_QUEUE_LIMIT; ++i)
            busy += !!batches[i].retire;
        if (!busy)
            break;
        if (n == 199)
            return; /* Daemon process exit frees a lost driver's resources. */
        usleep(1000);
    }
    if (upload_view) {
        munmap((void *)upload_view, PW12_UPLOAD_BYTES);
        upload_view = NULL;
        allocated -= PW12_UPLOAD_BYTES;
        fprintf(stderr, "[pw12] shared uploads=%u bytes=%llu\n", shared_calls,
                (unsigned long long)shared_bytes);
    }
    if (pw12_present_shutdown)
        pw12_present_shutdown();
    for (unsigned i = 0; i < PW12_MAX_EVENT_SLOTS; ++i)
        release_completion(completions + i);
    /* Forced shutdown must also destroy images before freeing heap memory. */
    for (unsigned i = 0; i < slot_count; ++i)
        if (slots[i].backing_id)
            discard(slots + i);
    for (unsigned i = 0; i < slot_count; ++i)
        discard(slots + i);
    free(slots);
    slots = NULL;
    slot_count = slot_capacity = free_count = 0;
    if (device)
        ID3D12Device_Release(device);
    device = NULL;
    if (peak_live > PW12_BASE_BYTES)
        fprintf(stderr, "[pw12] peak live charges=%llu bytes\n", (unsigned long long)peak_live);
    fprintf(stderr, "[pw12] dispatch=%u submissions=%u recorded=%u\n", nr_dispatch, nr_submit, nr_commands);
    pw_finish();
}
