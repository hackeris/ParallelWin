/* The swap chain remains UNORM. Color conversion belongs to the view,
 * so clears, blending and shader writes agree on the sRGB transfer function.
 * Guest and host both check the resource family before binding any view. */
#pragma once
static inline int valid_color(unsigned format) {
    return format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_UNORM ||
           format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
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
static inline unsigned compressed_bit(unsigned format) {
    return compressed_block(format) ? 1u << (format - DXGI_FORMAT_BC1_UNORM) : 0;
}
static inline unsigned full_mip_count(unsigned width, unsigned height) {
    unsigned levels = 0;
    for (unsigned size = width > height ? width : height; size; size >>= 1)
        ++levels;
    return levels;
}
