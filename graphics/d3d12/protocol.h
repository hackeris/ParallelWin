/* Internal, little-endian, pointer-free wire format. The transport carries
 * exactly one header, followed by a bounded command or readback array. */
#pragma once
#include <stdint.h>
#define PW12_QUERY 0x50573132u
#define PW12_VERSION 1u
/* DEVICE reply a[5] announces batched EXECUTE support. The optional
 * recording metadata is allocator ID a[4], initial pipeline ID a[5],
 * allocator epoch x and recording serial y. Zero serial uses the original
 * separate RESET_LIST operation. */
#define PW12_BATCHED_EXECUTE 1u
#define PW12_BATCHED_ROWS 2u
/* CLEAR, RTV and RTV_PAIR consume optional first and second RTV format
 * overrides in a[4] and a[5]. Zero keeps the image format. */
#define PW12_TYPED_RTV 4u
/* SET_HEAP selects a resource heap in id and a sampler heap in other.
 * The two heap types are independent and either field may be zero. */
#define PW12_SAMPLER_HEAPS 8u
/* IMAGE.x carries a resolved mip count for depth. DEVICE.a[6] reports
 * supported BC formats individually, independently of textureCompressionBC. */
#define PW12_DEPTH_MIPS 16u
#define PW12_FENCE_GROUPS 32u
#define PW12_LONG_LISTS 64u
/* EXECUTE.a[7] reports the optional packed byte count. It is mutually
 * exclusive with fragments and excludes the inline upload ranges. */
#define PW12_PACKED_LISTS 128u
/* DEVICE.y caches per-format Vulkan capabilities. The layout and the
 * bridge's actual subset of formats are shared in formats.h. */
#define PW12_FORMAT_CAPS 256u
#define PW12_ALLOCATION_QUERY 512u
/* A daemon advertising this feature supplies one writable guest staging
 * view via MapMemoryFd. Only byte ranges travel out of band. All metadata
 * and replies remain on the bounded, synchronous control channel. */
#define PW12_SHARED_UPLOAD 1024u
#define PW12_OCCLUSION_QUERIES 2048u
#define PW12_PRECISE_OCCLUSION 4096u
#define PW12_DRAW_PREDICATION 8192u
/* QUEUE replies include ticks/second in x. QUERY_HEAP uses a[2] for
 * the D3D12 heap type. Zero still denotes an occlusion heap. */
#define PW12_TIMESTAMPS 16384u
/* A graphics pipeline with no color format and no pixel bytecode has
 * a depth attachment only. Sampling a typeless D32 image also requires
 * the driver to accept the combined attachment + sampled image usage. */
#define PW12_DEPTH_ONLY 32768u
#define PW12_SAMPLED_DEPTH 65536u
#define PW12_STENCIL_REFERENCE 131072u
#define PW12_LIST_GROUPS 262144u
/* Before this feature, creation ignored the queue and allocator types.
 * The list itself inherits its allocator's type. */
#define PW12_COPY_QUEUES 524288u
#define PW12_PLACED_TEXTURES 1048576u
#define PW12_ASYNC_QUEUES 2097152u
/* Optional long edges for uncompressed, shader-only 2D images. The
 * transfer budget and maximum surface area do not grow with them. */
#define PW12_ATLAS_8K 4194304u
#define PW12_ATLAS_16K 8388608u
/* A limited point-sampled atlas layout, independent of native 16K support. */
#define PW12_FOLDED_ATLAS 16777216u
/* Allows a single PW12_DEVICE_INFO request at device creation. Cache the
 * resulting caps locally, including when the application queries in a loop. */
#define PW12_DEVICE_CAPS 33554432u
/* Single draw, indexed draw or dispatch signatures with no root edits.
 * Draw counts require native support in the renderer as well. */
#define PW12_INDIRECT 67108864u
#define PW12_INDIRECT_COUNT 134217728u
/* Additional capabilities returned by PW12_DEVICE_INFO in a[7]. When
 * negotiated, UPLOAD, READBACK and GEOMETRY can set DENY_SHADER_RESOURCE
 * in a[2]. Older renderers do not enforce this restriction. */
#define PW12_BUFFER_DENY_SRV 1u
#define PW12_CS_CONSTANTS 2u
/* DEFAULT UAV buffers can span multiple transfer packets. */
#define PW12_LARGE_UAV_BUFFERS 4u
/* For sampled typeless images, a size-zero SRV binding carries the
 * concrete DXGI view format in offset. */
#define PW12_TYPELESS_SRV 8u
/* A single RGBA8 image can be a sampled, storage and color attachment.
 * Color targets may include a typed pw12_color_clear after the request. */
#define PW12_COLOR_UAV 16u
/* PW12_ROOT a[1] opts into a uint16_t CBV mask per parameter in reply.a.
 * Guests without this bit can only upload a CBV in the first slot. */
#define PW12_TABLE_CBVS 32u
#define PW12_MAX_INDIRECT 1024u
#define PW12_MAX_LISTS 64u
#define PW12_MAX_QUERIES 1024u
#define PW12_UPLOAD_BYTES (2u << 20)
#define PW12_MAX_BYTES 65536u
#define PW12_MAX_READ (PW12_MAX_BYTES - 64u)
/* A small list and its inline upload ranges travel in the original
 * packet. A longer list keeps its recording, binding and state semantics
 * across fragments. Only EXECUTE submits to the GPU. */
#define PW12_INLINE_COMMANDS 256u
#define PW12_MAX_COMMANDS 8192u
#define PW12_PACKET_COMMANDS (PW12_MAX_READ / sizeof(struct pw12_cmd))
/* DEVICE.a[1] requests the existing namespace. New clients may also
 * request an extended table in a[2]. DEVICE.x selects the supported
 * size before the first child is allocated. Upper entries in each
 * namespace are for guest-only descriptor heaps. */
#define PW12_LEGACY_OBJECTS 192u
#define PW12_LEGACY_SLOTS 256u
#define PW12_BASE_OBJECTS 768u
#define PW12_BASE_SLOTS 1024u
#define PW12_MAX_OBJECTS 1536u
#define PW12_OBJECT_SLOTS 2048u
#define PW12_MAX_DIMENSION 4096u
#define PW12_MAX_ATLAS_EDGE 16384u
#define PW12_QUEUE_LIMIT 8u
#define PW12_MAX_EVENT_SLOTS 64u
/* A descriptor table can start at any slot of a large heap. Packet size
 * still limits each copy batch to PW12_MAX_VIEWS entries. */
#define PW12_BASE_HEAP 16384u
#define PW12_MAX_HEAP 65536u
#define PW12_MAX_RTV PW12_BASE_HEAP
#define PW12_MAX_INPUT 16u
/* Direct3D permits 64 DWORDs total. A descriptor table consumes one
 * word and a direct CBV consumes two. The renderer also enforces its
 * physical Vulkan push-constant limit before creating the root. */
#define PW12_MAX_ROOT_WORDS 64u
/* An upload or readback staging buffer can hold a full 4096 x 4096 RGBA
 * surface. Each message is still bounded by PW12_MAX_READ payload bytes. */
#define PW12_MAX_UPLOAD (PW12_MAX_DIMENSION * PW12_MAX_DIMENSION * 4u)
#define PW12_MAX_VIEWS 1024u
#define PW12_MAX_GEOMETRY_RANGES 1024u
enum pw12_op {
    PW12_DEVICE = 1,
    PW12_QUEUE,
    PW12_ALLOC,
    PW12_LIST,
    PW12_FENCE,
    PW12_IMAGE,
    PW12_READBACK,
    PW12_HEAP,
    PW12_FOOTPRINT,
    PW12_EXECUTE,
    PW12_SIGNAL,
    PW12_COMPLETED,
    PW12_MAP,
    PW12_FREE,
    PW12_RESET_ALLOC,
    PW12_RESET_LIST,
    PW12_GET_REMOVAL,
    PW12_SIGNAL_CPU,
    PW12_ROOT,
    PW12_GRAPHICS,
    PW12_COMPUTE,
    PW12_UPLOAD,
    PW12_BUFFER,
    PW12_SERIALIZE,
    PW12_PUBLISH,
    PW12_FENCE_ARM,
    PW12_FENCE_EVENTS,
    PW12_WRITE_SRV,
    PW12_WRITE_CBV,
    /* DEFAULT buffer without UAV flags. x is its size and a[0] the initial state. */
    PW12_GEOMETRY,
    /* x = byte offset, a[0..1] = pitch and packed bytes per row. */
    PW12_PUBLISH_ROWS,
    /* CPU-staged descriptors. a[0] entries target shader-visible slots. */
    PW12_WRITE_VIEWS,
    PW12_WRITE_SAMPLERS,
    /* a[0] = event slot, a[1] = point count, a[2] = any (1) or all (0). */
    PW12_FENCE_GROUP,
    /* Same recording metadata as EXECUTE. a[1] is the original list
     * length and a[6] the command offset, both in commands. Only the
     * final EXECUTE packet can attach upload ranges. */
    PW12_RECORD_CHUNK,
    /* a[0] allocation descriptions in order. Reply x = size, y = alignment. */
    PW12_ALLOCATIONS,
    /* x = destination byte offset, y = payload size, a[0..1] = optional
     * pitch and row width. The data always starts at staging offset 0. */
    PW12_PUBLISH_SHARED,
    /* a[0] = number of entries in an occlusion query heap, a[1] = node mask. */
    PW12_QUERY_HEAP,
    /* DEFAULT heap for non-RT/DS textures. x is the requested byte count.
     * PW12_SAMPLED images pass this heap ID in a[5] and heap offset in y,
     * or both zero when committed. a[6] requests 4 KiB placement. */
    PW12_MEMORY_HEAP,
    /* Queue id waits for fence a[0] to reach x, without a CPU wait.
     * PW12_BUFFER can supply an explicit initial state in a[0] when a[1]=1. */
    PW12_WAIT,
    /* id = device. Reply a[0] shader model, a[1..3] wave min/max/total,
     * a[4] typed UAV format bits, a[5] their linear-filterable subset
     * a[6] the extended resource descriptor count, a[7] additional capabilities.
     * Empty format bits keep the original sampled-image-only protocol. */
    PW12_DEVICE_INFO,
    PW12_WRITE_UAV,
    /* a[0] direct opcode, a[1] byte stride, a[2] node mask. */
    PW12_SIGNATURE
};
/* The supported resource subset uses 2D textures or untyped buffers
 * (format=0). Single sample, no arrays. The wire-only high bit in
 * flags requests small placement and is stripped before native calls. */
#define PW12_SMALL_ALIGNMENT (1u << 31)
struct pw12_allocation {
    uint32_t width, height;
    uint16_t format, mips;
    uint32_t flags;
};
enum pw12_heap_kind { PW12_HEAP_RTV, PW12_HEAP_VIEWS, PW12_HEAP_DSV, PW12_HEAP_SAMPLERS };
enum pw12_image_kind { PW12_COLOR, PW12_SAMPLED, PW12_DEPTH, PW12_STORAGE, PW12_COLOR_STORAGE };
static inline int pw12_is_target(unsigned kind) {
    return kind == PW12_COLOR || kind == PW12_COLOR_STORAGE;
}
static inline int pw12_is_storage(unsigned kind) {
    return kind == PW12_STORAGE || kind == PW12_COLOR_STORAGE;
}
struct pw12_color_clear {
    uint32_t format;
    float color[4];
};
/* Optional pipeline state follows the input layout. Graphics request
 * a[5] already uses bits 0 and 1 for rasterizer settings. */
#define PW12_PSO_DEPTH (1u << 2)
#define PW12_PSO_BLEND (1u << 3)
#define PW12_PSO_INDEPENDENT_BLEND (1u << 4)
#define PW12_PSO_MRT (1u << 5)
#define PW12_PSO_POINT (1u << 6)
#define PW12_PSO_LINE (1u << 7)
struct pw12_depth {
    uint32_t format, enabled, write_mask, comparison;
};
/* Blend state follows depth state when both are present. */
struct pw12_blend {
    uint32_t source, destination, operation;
    uint32_t source_alpha, destination_alpha, operation_alpha;
};
/* State for the second color attachment follows the optional first blend
 * state. Only the format is consumed when blending is shared. */
struct pw12_second_color {
    uint32_t format, write_mask, enabled;
    struct pw12_blend blend;
};
enum pw12_command {
    PW12_CLEAR = 1,
    PW12_TRANSITION,
    PW12_COPY_TEXTURE,
    PW12_PSO,
    PW12_ROOT_GFX,
    PW12_ROOT_CS,
    PW12_VIEWPORT,
    PW12_SCISSOR,
    PW12_RTV,
    PW12_TOPOLOGY,
    PW12_DRAW,
    PW12_DISPATCH,
    PW12_ADDRESS,
    PW12_COPY_BUFFER,
    PW12_VERTEX_BUFFER,
    PW12_SET_HEAP,
    PW12_SET_TABLE,
    PW12_INDEX_BUFFER,
    PW12_DRAW_INDEXED,
    PW12_CLEAR_DEPTH,
    PW12_BLEND_FACTOR,
    PW12_ROOT_CONSTANTS,
    PW12_RTV_PAIR,
    /* id and offset are an upload allocation and byte offset. a[0] is
     * the root index and a[1] selects the graphics (0) or compute (1) root. */
    PW12_ROOT_CBV,
    /* id = query heap, aux = type, a[0] = first query. Resolve writes
     * a[1] consecutive 64-bit results to other at the byte offset. */
    PW12_BEGIN_QUERY,
    PW12_END_QUERY,
    PW12_RESOLVE_QUERY,
    /* id = source buffer, aux = operation. A zero ID clears predication. */
    PW12_SET_PREDICATION,
    PW12_STENCIL_REF,
    /* List boundaries in one EXECUTE. The first list uses the request
     * header as usual. Later ones carry id, allocator in other, initial
     * PSO in aux, allocator epoch in a[0:1] and list serial in offset. */
    PW12_NEXT_LIST,
    /* Optional placed texture to deactivate in other, activated ID in id. */
    PW12_ALIAS_BARRIER,
    /* Optional resource ID, zero covers all UAVs. */
    PW12_UAV_BARRIER,
    /* Same payload as SET_TABLE, with independent compute root bindings. */
    PW12_SET_COMPUTE_TABLE,
    /* id and offset select the argument buffer. other is a signature.
     * aux and a[1] repeat its opcode and stride for upload tracking.
     * a[0] bounds the count. a[2..3] select an optional count buffer. */
    PW12_EXECUTE_INDIRECT,
    /* Same payload as ROOT_CONSTANTS, independent compute root state. */
    PW12_COMPUTE_CONSTANTS
};
static inline unsigned pw12_argument_size(unsigned op) {
    return op == PW12_DRAW ? 16 : op == PW12_DRAW_INDEXED ? 20 : op == PW12_DISPATCH ? 12 : 0;
}
static inline int pw12_valid_signature(unsigned op, unsigned stride) {
    unsigned size = pw12_argument_size(op);
    return size && stride >= size && stride <= PW12_MAX_UPLOAD && !(stride & 3);
}
static inline int pw12_argument_range(uint64_t size, uint64_t offset, unsigned stride, unsigned count) {
    return !(offset & 3) && offset <= size && count <= PW12_MAX_INDIRECT &&
           (uint64_t)stride * count <= size - offset;
}
/* PW12_SERIALIZE uses one (type, register) pair per parameter beginning
 * at a[2]. Each 32-bit lane of x holds flags or a root constant count.
 * The corresponding lane of y holds a descriptor range offset, or the
 * shader visibility for a direct constant buffer. An optional
 * immutable sampler follows the header. Register space is zero. */
/* The optional serializer suffix records the exact type and size of each
 * range when a mixed table layout or adjacent texture pair is requested.
 * A legacy single-view packet omits this suffix. */
/* The first two root parameters are in the header. The remaining
 * records are explicitly counted. Keep space for layouts combining
 * constants, separate image planes and different sampler tables. */
#define PW12_MAX_PARAMETERS 12u
#define PW12_MAX_TABLE_RANGES 16u
/* CBV and UAV positions have a bit each. A contiguous SRV tail can
 * extend beyond the mask. Sampler tables use a separate descriptor heap. */
#define PW12_MASK_SLOTS 16u
#define PW12_TABLE_SAMPLERS 16u
/* Maximum number of SRV t registers per graphics stage. */
#define PW12_MAX_TEXTURES 128u
#define PW12_MAX_SAMPLERS 2u
#define PW12_MAX_UAVS 8u
/* The first two parameters use the original fixed header. Longer roots
 * append each extra parameter after the view and visibility records. */
struct pw12_parameter {
    uint32_t parameter, reg, value, offset, type, count;
};
struct pw12_tables {
    uint32_t type[2], count[2];
};
/* Optional little-endian visibility suffix. SRVs and samplers default to
 * pixel, CBVs to vertex. The upper half of the original table mask was
 * reserved and zero, so an older host rejects pixel-only CBV overrides. */
struct pw12_visibility {
    uint16_t all_tables, pixel_cbv_tables;
    uint32_t all_samplers;
};
struct pw12_sampler {
    uint32_t filter, address_u, address_v, address_w;
    float mip_bias;
    uint32_t anisotropy, comparison, border;
    float min_lod, max_lod;
    uint32_t shader_register;
};
struct pw12_sampler_write {
    uint32_t heap, index;
    struct pw12_sampler sampler;
};
/* Bits above the version byte in SERIALIZE a[6] name the tables
 * followed by an SRV range. Their suffixes are in root-parameter order.
 * A host that only understands a single range rejects the new version. */
#define PW12_SECOND_RANGE_SHIFT 8u
struct pw12_texture_range {
    uint32_t count, reg, flags, offset;
};
#define PW12_MAX_ROOT_PAYLOAD                                                                                  \
    (PW12_MAX_SAMPLERS * sizeof(struct pw12_sampler) + sizeof(struct pw12_tables) +                            \
     sizeof(struct pw12_visibility) + (PW12_MAX_PARAMETERS - 2) * sizeof(struct pw12_parameter) +              \
     PW12_MAX_PARAMETERS * sizeof(struct pw12_texture_range))
/* An execute packet carries commands followed by a range array and the
 * ranges' concatenated bytes. Header a[2] and a[3] store the number of ranges
 * and total data size. This is also the local binding for a CBV. A sampled
 * texture has both offset and size zero and never contributes a range. */
/* For a strided EXECUTE update, size includes the row header and all
 * tightly packed row texels. Offset is always a destination byte offset.
 * Host and guest opt in through the PW12_BATCHED_ROWS device bit. */
#define PW12_PACKED_ROWS 0x80000000u
struct pw12_rows {
    uint32_t pitch, width;
};
struct pw12_range {
    uint32_t resource, offset, size;
};
/* Non-null single-level texture descriptors have size zero. Offset zero
 * selects an SRV, this reserved value selects a UAV. No buffer uses it. */
#define PW12_UAV_OFFSET UINT32_MAX
static inline int pw12_is_uav(struct pw12_range view) {
    return view.resource && !view.size && view.offset == PW12_UAV_OFFSET;
}
struct pw12_view_write {
    uint32_t heap, index;
    struct pw12_range binding;
};
/* Descriptor tables, inline constants and direct CBVs may share a root.
 * Constant parameters encode ShaderVisibility + 1 in the offset field.
 * Zero is the original wire encoding for a vertex-only constant block. */
#define PW12_ROOT_FLAGS                                                                                        \
    (D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT |                                            \
     D3D12_ROOT_SIGNATURE_FLAG_DENY_VERTEX_SHADER_ROOT_ACCESS |                                                \
     D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS |                                                  \
     D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS |                                                \
     D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS |                                              \
     D3D12_ROOT_SIGNATURE_FLAG_DENY_PIXEL_SHADER_ROOT_ACCESS)
#define PW12_CBV_ALIGNMENT 256u
#define PW12_CBV_MAX_BYTES 65536u
static inline int pw12_cbv_range(uint32_t offset, uint32_t size) {
    return size && size <= PW12_CBV_MAX_BYTES && !((offset | size) & (PW12_CBV_ALIGNMENT - 1u));
}
struct pw12_element {
    char semantic[32];
    uint32_t index, format, offset, slot, classification, step;
    uint32_t reserved[2];
};
struct pw12_fence_point {
    uint32_t id, reserved;
    uint64_t value;
};
struct pw12_req {
    uint32_t magic, version, op, id;
    uint32_t a[8];
    uint64_t x, y;
};
struct pw12_reply {
    uint32_t magic, version, id;
    int32_t hr;
    uint32_t a[8];
    uint64_t x, y;
};
struct pw12_table_layout {
    uint16_t cbvs[PW12_MAX_PARAMETERS];
};
/* COPY_TEXTURE uses a[0] = pitch, a[1] = flags, a[2..3] = footprint
 * height and width, a[4..5] = destination x and y. For image-to-image
 * copies id is the destination and other is the source. A nonzero REGION
 * flag carries a normalized 2D source box in texels. Older hosts reject
 * extended flags instead of silently executing a whole-image copy. */
enum pw12_copy_flags { PW12_COPY_UPLOAD = 1u, PW12_COPY_REGION = 2u, PW12_COPY_IMAGE = 4u };
struct pw12_box {
    uint32_t left, top, right, bottom;
};
struct pw12_cmd {
    uint32_t op, id, other, aux;
    uint32_t a[6];
    union {
        float rgba[4];
        struct pw12_box box;
        /* PW12_RTV_PAIR preserves the first color and depth descriptor
         * fields of PW12_RTV. Neither descriptor is a guest pointer. */
        struct {
            uint32_t image, heap, index;
        } second;
    };
    uint64_t offset;
};
static inline int pw12_draw_command(const struct pw12_cmd *c) {
    unsigned op = c->op == PW12_EXECUTE_INDIRECT ? c->aux : c->op;
    return op == PW12_DRAW || op == PW12_DRAW_INDEXED;
}
/* Shared guest/daemon validation. The second resource is either a raw
 * upload/readback allocation (other_width bytes) or a source color image.
 * aux is zero for 4-byte colors, one for 8-bit or the bytes per 4x4 block
 * for BC. Other texel sizes carry an explicit per-pixel flag to keep 8
 * and 16 byte pixels distinct from compressed blocks. */
#define PW12_COPY_TEXEL 0x100u
static inline unsigned pw12_copy_unit(unsigned layout) {
    return layout == 8 || layout == 16 ? 4 : 1;
}
static inline unsigned pw12_copy_stride(unsigned layout) {
    return layout ? layout & ~PW12_COPY_TEXEL : 4;
}
static inline int pw12_valid_copy(const struct pw12_cmd *c, uint32_t w, uint32_t h, uint32_t other_width,
                                  uint32_t other_height) {
    uint32_t pitch = c->a[0], flags = c->a[1], region = flags & PW12_COPY_REGION;
    uint32_t sw = w, sh = h, dw = w, dh = h;
    unsigned unit = pw12_copy_unit(c->aux);
    if ((flags & ~(PW12_COPY_UPLOAD | PW12_COPY_REGION | PW12_COPY_IMAGE)) ||
        (c->aux > 1 && c->aux != 8 && c->aux != 16 && c->aux != (PW12_COPY_TEXEL | 2u) &&
         c->aux != (PW12_COPY_TEXEL | 8u) && c->aux != (PW12_COPY_TEXEL | 16u)))
        return 0;
    if (flags & PW12_COPY_IMAGE) {
        if (!region || (flags & PW12_COPY_UPLOAD) || c->id == c->other || c->offset || pitch || c->a[2] ||
            c->a[3])
            return 0;
        sw = other_width;
        sh = other_height;
    } else {
        uint32_t fw = region ? c->a[3] : w, fh = region ? c->a[2] : h;
        if (!fw || fw > PW12_MAX_ATLAS_EDGE || !fh || fh > PW12_MAX_ATLAS_EDGE || ((fw | fh) & (unit - 1u)))
            return 0;
        uint32_t row = fw / unit * pw12_copy_stride(c->aux), rows = fh / unit;
        if ((c->offset & 511) || c->offset > other_width || (pitch & 255) || pitch < row ||
            pitch > PW12_MAX_UPLOAD || (uint64_t)(rows - 1) * pitch + row > other_width - c->offset)
            return 0;
        if (flags & PW12_COPY_UPLOAD) {
            sw = fw;
            sh = fh;
        } else {
            dw = fw;
            dh = fh;
        }
    }
    if (!region)
        return !c->a[4] && !c->a[5] && (!c->a[2] || c->a[2] == h) && (!c->a[3] || c->a[3] == w);
    const struct pw12_box *b = &c->box;
    if ((b->left | b->top | b->right | b->bottom | c->a[4] | c->a[5]) & (unit - 1u))
        return 0;
    return b->left < b->right && b->top < b->bottom && b->right <= sw && b->bottom <= sh && c->a[4] <= dw &&
           c->a[5] <= dh && b->right - b->left <= dw - c->a[4] && b->bottom - b->top <= dh - c->a[5];
}
#if defined(__cplusplus)
#define PW12_STATIC_ASSERT static_assert
#else
#define PW12_STATIC_ASSERT _Static_assert
#endif
/* Legacy clients take ID modulo their own namespace. Preserve the low
 * slot index when the daemon adds a generation number. */
PW12_STATIC_ASSERT(!(PW12_OBJECT_SLOTS % PW12_BASE_SLOTS) && !(PW12_BASE_SLOTS % PW12_LEGACY_SLOTS),
                   "nested slot namespaces");
PW12_STATIC_ASSERT(sizeof(struct pw12_fence_point) == 16, "fence point");
PW12_STATIC_ASSERT(sizeof(struct pw12_allocation) == 16, "allocation description");
PW12_STATIC_ASSERT(PW12_MAX_OBJECTS * sizeof(struct pw12_allocation) <= PW12_MAX_READ, "allocation packet");
PW12_STATIC_ASSERT(sizeof(struct pw12_req) == 64, "wire request");
PW12_STATIC_ASSERT(sizeof(struct pw12_color_clear) == 20, "wire color clear");
PW12_STATIC_ASSERT(sizeof(struct pw12_reply) == 64, "wire reply");
PW12_STATIC_ASSERT(sizeof(struct pw12_cmd) == 64, "wire command");
PW12_STATIC_ASSERT(sizeof(struct pw12_table_layout) <= sizeof(((struct pw12_cmd *)0)->a), "root command layout");
PW12_STATIC_ASSERT(sizeof(struct pw12_table_layout) <= sizeof(((struct pw12_reply *)0)->a), "root reply layout");
PW12_STATIC_ASSERT(sizeof(struct pw12_element) == 64, "vertex element");
PW12_STATIC_ASSERT(sizeof(struct pw12_sampler) == 44, "static sampler");
PW12_STATIC_ASSERT(sizeof(struct pw12_tables) == 16, "table layout");
PW12_STATIC_ASSERT(sizeof(struct pw12_range) == 12, "upload range");
PW12_STATIC_ASSERT(sizeof(struct pw12_view_write) == 20, "descriptor write");
PW12_STATIC_ASSERT(PW12_MAX_VIEWS * sizeof(struct pw12_view_write) <= PW12_MAX_READ, "descriptor batch");
PW12_STATIC_ASSERT(sizeof(struct pw12_rows) == 8, "strided upload");
PW12_STATIC_ASSERT(sizeof(struct pw12_depth) == 16, "depth state");
PW12_STATIC_ASSERT(sizeof(struct pw12_blend) == 24, "blend state");
PW12_STATIC_ASSERT(sizeof(struct pw12_second_color) == 36, "second color state");
