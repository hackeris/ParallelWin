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
