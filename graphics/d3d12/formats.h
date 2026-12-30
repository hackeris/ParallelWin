/* The swap chain remains UNORM. Color conversion belongs to the view,
 * so clears, blending and shader writes agree on the sRGB transfer function.
 * Guest and host both check the resource family before binding any view. */
#pragma once
#include "atlas.h"
static inline int opaque_color(unsigned format) {
    return format == DXGI_FORMAT_B8G8R8X8_UNORM || format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB;
}
static inline int depth_format(unsigned format) {
    return format == DXGI_FORMAT_D32_FLOAT || format == DXGI_FORMAT_R32_TYPELESS;
}
static inline int valid_color(unsigned format) {
    return format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_UNORM ||
           format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
           opaque_color(format) || format == DXGI_FORMAT_R8_UNORM;
}
/* An explicit null Texture2D has no resource and carries its typed
 * format. An unwritten slot is all zero and remains distinguishable. */
static inline int null_texture_view(struct pw12_range binding) {
    return !binding.resource && !binding.size &&
           (valid_color(binding.offset) || binding.offset == DXGI_FORMAT_R32_FLOAT);
}
static inline unsigned color_view(unsigned resource, unsigned view) {
    if (resource == DXGI_FORMAT_R8G8B8A8_TYPELESS)
        return view == DXGI_FORMAT_R8G8B8A8_UNORM || view == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB
                   ? view : DXGI_FORMAT_UNKNOWN;
    if (!valid_color(resource))
        return DXGI_FORMAT_UNKNOWN;
    if (!view || resource == view)
        return resource;
    switch (resource) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
        return view == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ? view : DXGI_FORMAT_UNKNOWN;
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return view == DXGI_FORMAT_R8G8B8A8_UNORM ? view : DXGI_FORMAT_UNKNOWN;
    case DXGI_FORMAT_B8G8R8A8_UNORM:
        return view == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ? view : DXGI_FORMAT_UNKNOWN;
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return view == DXGI_FORMAT_B8G8R8A8_UNORM ? view : DXGI_FORMAT_UNKNOWN;
    case DXGI_FORMAT_B8G8R8X8_UNORM:
        return view == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB ? view : DXGI_FORMAT_UNKNOWN;
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        return view == DXGI_FORMAT_B8G8R8X8_UNORM ? view : DXGI_FORMAT_UNKNOWN;
    default:
        return DXGI_FORMAT_UNKNOWN;
    }
}

/* Each BC1 block covers 4x4 texels in 8 bytes. BC2/3 use 16 bytes.
 * Only sampled textures with a single, block-aligned level are supported. */
static inline unsigned compressed_block(unsigned format) {
    switch (format) {
    case DXGI_FORMAT_BC1_UNORM:
    case DXGI_FORMAT_BC1_UNORM_SRGB:
        return 8;
    case DXGI_FORMAT_BC2_UNORM:
    case DXGI_FORMAT_BC2_UNORM_SRGB:
    case DXGI_FORMAT_BC3_UNORM:
    case DXGI_FORMAT_BC3_UNORM_SRGB:
        return 16;
    default:
        return 0;
    }
}
/* Stable order in DEVICE_INFO. R32 is the core typed load set. The other
 * fifteen formats must all work before reporting additional typed loads. */
static const struct {
    unsigned format, bytes;
} pw12_storage_formats[] = {
    {DXGI_FORMAT_R32_FLOAT, 4},             {DXGI_FORMAT_R32_UINT, 4},             {DXGI_FORMAT_R32_SINT, 4},
    {DXGI_FORMAT_R32G32B32A32_FLOAT, 16},   {DXGI_FORMAT_R32G32B32A32_UINT, 16},   {DXGI_FORMAT_R32G32B32A32_SINT, 16},
    {DXGI_FORMAT_R16G16B16A16_FLOAT, 8},    {DXGI_FORMAT_R16G16B16A16_UINT, 8},    {DXGI_FORMAT_R16G16B16A16_SINT, 8},
    {DXGI_FORMAT_R8G8B8A8_UNORM, 4},        {DXGI_FORMAT_R8G8B8A8_UINT, 4},        {DXGI_FORMAT_R8G8B8A8_SINT, 4},
    {DXGI_FORMAT_R16_FLOAT, 2},             {DXGI_FORMAT_R16_UINT, 2},             {DXGI_FORMAT_R16_SINT, 2},
    {DXGI_FORMAT_R8_UNORM, 1},              {DXGI_FORMAT_R8_UINT, 1},              {DXGI_FORMAT_R8_SINT, 1}};
#define PW12_STORAGE_COUNT (sizeof(pw12_storage_formats) / sizeof(*pw12_storage_formats))
#define PW12_STORAGE_ALL ((1u << PW12_STORAGE_COUNT) - 1u)
#define PW12_STORAGE_BASE 7u
PW12_STATIC_ASSERT(PW12_STORAGE_COUNT == 18, "core and additional typed loads");
static inline unsigned storage_bit(unsigned format) {
    for (unsigned i = 0; i < PW12_STORAGE_COUNT; ++i)
        if (pw12_storage_formats[i].format == format)
            return 1u << i;
    return 0;
}
/* The native image retains its typeless format. This representative is
 * used only to check sampling support and linear transfer geometry. */
static inline unsigned sampled_type(unsigned format) {
    switch (format) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R8_TYPELESS:
        return DXGI_FORMAT_R8_UNORM;
    case DXGI_FORMAT_R32_TYPELESS:
        return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        return DXGI_FORMAT_R32G32B32A32_FLOAT;
    default:
        return format;
    }
}
static inline int sampled_view(unsigned format, unsigned view) {
    unsigned base = sampled_type(format);
    if (format == base)
        return view == format;
    return view == base || (base == DXGI_FORMAT_R8G8B8A8_UNORM && view == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) ||
           (base == DXGI_FORMAT_B8G8R8A8_UNORM && view == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
}
static inline int copy_compatible(unsigned a, unsigned b) {
    return a == b || sampled_view(a, b) || sampled_view(b, a);
}
static inline unsigned copy_layout(unsigned format) {
    format = sampled_type(format);
    if (valid_color(format))
        return format == DXGI_FORMAT_R8_UNORM ? 1u : 0;
    unsigned bit = storage_bit(format);
    if (!bit)
        return compressed_block(format);
    unsigned bytes = pw12_storage_formats[__builtin_ctz(bit)].bytes;
    return bytes == 4 ? 0 : bytes == 1 ? 1 : PW12_COPY_TEXEL | bytes;
}
static inline int copyable_format(unsigned format) {
    format = sampled_type(format);
    return valid_color(format) || compressed_block(format) || storage_bit(format);
}
static inline unsigned compressed_bit(unsigned format) {
    return compressed_block(format) ? 1u << (format - DXGI_FORMAT_BC1_UNORM) : 0;
}
static inline unsigned full_mip_count(unsigned width, unsigned height) {
    unsigned levels = 0;
    for (unsigned size = width > height ? width : height; size; size >>= 1)
        ++levels;
    return levels;
}

/* Five capability bits per typed format in this fixed wire order. BC
 * support is reported separately so old clients can still use it. */
#define PW12_CAP_SAMPLE 1u
#define PW12_CAP_RTV 2u
#define PW12_CAP_BLEND 4u
#define PW12_CAP_DEPTH 8u
#define PW12_CAP_VERTEX 16u
static const unsigned pw12_formats[] = {
    DXGI_FORMAT_R8G8B8A8_UNORM,      DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8A8_UNORM,
    DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, DXGI_FORMAT_D32_FLOAT,           DXGI_FORMAT_R32_FLOAT,
    DXGI_FORMAT_R32G32_FLOAT,        DXGI_FORMAT_R32G32B32_FLOAT,     DXGI_FORMAT_R32G32B32A32_FLOAT,
    DXGI_FORMAT_B8G8R8X8_UNORM,      DXGI_FORMAT_B8G8R8X8_UNORM_SRGB, DXGI_FORMAT_R8_UNORM};
#define PW12_FORMAT_COUNT (sizeof(pw12_formats) / sizeof(*pw12_formats))
PW12_STATIC_ASSERT(PW12_FORMAT_COUNT * 5 <= 64, "format capabilities");
static inline unsigned format_caps(uint64_t caps, unsigned format) {
    for (unsigned i = 0; i < PW12_FORMAT_COUNT; ++i)
        if (pw12_formats[i] == format)
            return (unsigned)(caps >> (5 * i)) & 31u;
    return 0;
}
static inline int sampled_capable(unsigned format, uint64_t caps, unsigned storage) {
    return (format_caps(caps, format) & PW12_CAP_SAMPLE) || (storage & storage_bit(format));
}
/* The combined image is allocated once. UAVs always use its linear UNORM
 * view, while the render target and SRV may explicitly select sRGB. */
#define PW12_COLOR_UAV_FLAGS (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)
static inline int pw12_target_heap(unsigned flags) {
    return (flags & ~D3D12_HEAP_FLAG_ALLOW_SHADER_ATOMICS) == D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES;
}
static inline int pw12_color_resource(unsigned format, unsigned flags, uint64_t caps, unsigned storage,
                                      unsigned extra) {
    if (flags != D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET && flags != PW12_COLOR_UAV_FLAGS)
        return 0;
    if (format == DXGI_FORMAT_R8G8B8A8_TYPELESS) {
        if (!(extra & PW12_COLOR_UAV))
            return 0;
        format = DXGI_FORMAT_R8G8B8A8_UNORM;
    }
    if (flags == PW12_COLOR_UAV_FLAGS &&
        (!(extra & PW12_COLOR_UAV) || format != DXGI_FORMAT_R8G8B8A8_UNORM || !(storage & storage_bit(format))))
        return 0;
    return valid_color(format) && (format_caps(caps, format) & PW12_CAP_RTV);
}

/* An elongated sprite atlas can cost less than a 4096x4096 surface.
 * Larger attachment sizes would affect scissor, presentation and depth
 * handling. Only allow sampled colors within the original pixel budget. */
static inline int pw12_image_extent(uint64_t width, unsigned height, unsigned format, int sampled,
                                    unsigned features) {
    if (!width || !height)
        return 0;
    if (width <= PW12_MAX_DIMENSION && height <= PW12_MAX_DIMENSION)
        return 1;
    unsigned edge = (features & PW12_ATLAS_16K) ? PW12_MAX_ATLAS_EDGE : (features & PW12_ATLAS_8K) ? 8192u : 0u;
    return sampled && valid_color(format) &&
           ((width <= edge && height <= edge && width * height <= PW12_MAX_DIMENSION * PW12_MAX_DIMENSION) ||
            pw12_atlas_axis(width, height, features) != PW12_LINEAR);
}

/* The uncompressed, single-sample 2D formats accepted for small
 * placement occupy 16x16, 32x32 or 64x64 texels per 4 KiB
 * tile. The top mip must fit in at most 16 such tiles. The physical
 * allocation query is still authoritative for size and alignment. */
static inline int pw12_small_texture(unsigned format, unsigned w, unsigned h) {
    format = sampled_type(format);
    if ((!valid_color(format) && format != DXGI_FORMAT_R32_FLOAT && format != DXGI_FORMAT_R32G32B32A32_FLOAT) ||
        !w || !h || w > PW12_MAX_DIMENSION || h > PW12_MAX_DIMENSION)
        return 0;
    unsigned tile = format == DXGI_FORMAT_R8_UNORM ? 64 : format == DXGI_FORMAT_R32G32B32A32_FLOAT ? 16 : 32;
    return ((w + tile - 1) / tile) * ((h + tile - 1) / tile) <= 16;
}
/* Both sides reject unsupported allocation requests before asking the
 * driver about an image. A zero format denotes an untyped buffer. */
static inline int pw12_valid_allocation(const struct pw12_allocation *a, uint64_t caps, unsigned blocks,
                                        unsigned features, unsigned storage, unsigned extra) {
    if (!a->width || !a->height || !a->mips)
        return 0;
    if (!a->format)
        return a->height == 1 && a->mips == 1 && a->width <= PW12_MAX_UPLOAD &&
               (!a->flags || a->flags == D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE ||
                a->flags == D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    if (!pw12_image_extent(a->width, a->height, a->format, !a->flags, features))
        return 0;
    if (a->format == DXGI_FORMAT_R32_TYPELESS && a->flags)
        return (features & PW12_SAMPLED_DEPTH) && a->mips == 1 &&
               a->flags == D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    if (a->format == DXGI_FORMAT_D32_FLOAT)
        return (format_caps(caps, a->format) & PW12_CAP_DEPTH) &&
               (a->flags & ~D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) ==
                   D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL &&
               a->mips <= full_mip_count(a->width, a->height);
    if (a->mips != 1)
        return 0;
    if (a->flags == D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)
        return storage & storage_bit(a->format);
    if (a->flags)
        return pw12_color_resource(a->format, a->flags, caps, storage, extra);
    if (compressed_bit(a->format))
        return (compressed_bit(a->format) & blocks) && !((a->width | a->height) & 3u);
    return sampled_capable(sampled_type(a->format), caps, storage);
}
