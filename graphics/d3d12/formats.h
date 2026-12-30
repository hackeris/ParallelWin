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
static inline unsigned copy_layout(unsigned format) {
    return format == DXGI_FORMAT_R8_UNORM ? 1u : compressed_block(format);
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

/* Both sides reject unsupported allocation requests before asking the
 * driver about an image. A zero format denotes an untyped buffer. */
/* The uncompressed, single-sample 2D formats accepted for small
 * placement occupy 32x32 (32 bpp) or 64x64 (8 bpp) texels per 4 KiB
 * tile. The top mip must fit in at most 16 such tiles. The physical
 * allocation query is still authoritative for size and alignment. */
static inline int pw12_small_texture(unsigned format, unsigned w, unsigned h) {
    if (!valid_color(format) || !w || !h || w > PW12_MAX_DIMENSION || h > PW12_MAX_DIMENSION)
        return 0;
    unsigned tile = format == DXGI_FORMAT_R8_UNORM ? 64 : 32;
    return ((w + tile - 1) / tile) * ((h + tile - 1) / tile) <= 16;
}
static inline int pw12_valid_allocation(const struct pw12_allocation *a, uint64_t caps, unsigned blocks,
                                        unsigned features) {
    if (!a->width || !a->height || !a->mips)
        return 0;
    if (!a->format)
        return a->height == 1 && a->mips == 1 &&
               ((!a->flags && a->width <= PW12_MAX_UPLOAD) ||
                (a->flags == D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS && a->width <= PW12_MAX_READ));
    if (!pw12_image_extent(a->width, a->height, a->format, !a->flags, features))
        return 0;
    if (a->format == DXGI_FORMAT_R32_TYPELESS)
        return (features & PW12_SAMPLED_DEPTH) && a->mips == 1 &&
               a->flags == D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    if (a->format == DXGI_FORMAT_D32_FLOAT)
        return (format_caps(caps, a->format) & PW12_CAP_DEPTH) &&
               (a->flags & ~D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) ==
                   D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL &&
               a->mips <= full_mip_count(a->width, a->height);
    if (a->mips != 1)
        return 0;
    if (a->flags == D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)
        return format_caps(caps, a->format) & PW12_CAP_RTV;
    if (a->flags)
        return 0;
    if (compressed_bit(a->format))
        return (compressed_bit(a->format) & blocks) && !((a->width | a->height) & 3u);
    return format_caps(caps, a->format) & PW12_CAP_SAMPLE;
}
