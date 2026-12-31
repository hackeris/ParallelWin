// Device contexts: window DCs, memory DCs, DC_ATTR, BeginPaint.
#include "../explorer_startup.hpp"
#include <cmath>
#include <cstring>

#include "../log.hpp"
#include "../syscall.hpp"
#include "../vm.hpp"
#include "draw.hpp"
#include "window.hpp"

namespace pn::win32k {

namespace {

u64 new_dc_attr() {
    u64 a = attr_alloc();
    *gp<u64>(a + dca::hbrush) = stock_object(0);  // WHITE_BRUSH
    *gp<u64>(a + dca::hpen) = stock_object(7);    // BLACK_PEN
    *gp<u64>(a + dca::hfont) = stock_object(13);  // SYSTEM_FONT
    *gp<u32>(a + dca::crBackground) = 0xFFFFFF;
    *gp<u32>(a + dca::ulBackground) = 0xFFFFFF;
    *gp<u32>(a + dca::crForeground) = 0;
    *gp<u32>(a + dca::ulForeground) = 0;
    *gp<u8>(a + dca::jROP2) = 13;  // R2_COPYPEN
    *gp<u32>(a + dca::lBkMode) = 2;  // OPAQUE
    *gp<u32>(a + dca::iMapMode) = 1;  // MM_TEXT
    *gp<u32>(a + dca::iGraphicsMode) = 1;  // GM_COMPATIBLE; 0 as the previous mode means to DirectWrite that setting it failed
    *gp<u32>(a + dca::dpiScale) = 1;
    for (u64 ext : {dca::szlWindowExt, dca::szlViewportExt}) {
        *gp<i32>(a + ext) = 1;
        *gp<i32>(a + ext + 4) = 1;
    }
    return a;
}

}  // namespace

// Keep the physical display metrics and fixed map modes in agreement.
// This virtual monitor has no EDID. Use its active resolution and Windows
// DPI so portrait and landscape use the same physical scale.
static i32 display_mm(i32 pixels) {
    return std::max<i32>(1, mapped(pixels * 25.4 / std::max<u32>(1, system_dpi())));
}
static i32 display_mm_x() { return display_mm(screen()->width); }
static i32 display_mm_y() { return display_mm(screen()->height); }

static void fit_isotropic(const i32* win, i32* view) {
    if (!win[0] || !win[1] || !view[0] || !view[1]) return;
    // Reduce the larger physical scale. The same number of logical units
    // must occupy the same length on either axis, regardless of aspect ratio.
    const double x = std::abs(double(view[0]) / win[0]) * display_mm_x() / screen()->width;
    const double y = std::abs(double(view[1]) / win[1]) * display_mm_y() / screen()->height;
    if (x == y) return;
    const int i = x > y ? 0 : 1;
    const i32 n = mapped(view[i] * (std::min(x, y) / std::max(x, y)));
    view[i] = n ? n : (view[i] < 0 ? -1 : 1);
}

static void page_mapping(Dc& d) {
    if (!d.user) return;
    const i32 *v = gp<i32>(d.user + dca::ptlViewportOrg), *w = gp<i32>(d.user + dca::ptlWindowOrg);
    const i32* win = gp<i32>(d.user + dca::szlWindowExt);
    i32* view = gp<i32>(d.user + dca::szlViewportExt);
    const u32 mode = *gp<u32>(d.user + dca::iMapMode);
    if (mode == 7) fit_isotropic(win, view);
    d.page_x = mode != 1 && win[0] && view[0] ? double(view[0]) / (d.mirrored() ? -double(win[0]) : win[0]) : 1;
    d.page_y = mode != 1 && win[1] && view[1] ? double(view[1]) / win[1] : 1;
    d.xx = d.world[0] * d.page_x;
    d.xy = d.world[1] * d.page_y;
    d.yx = d.world[2] * d.page_x;
    d.yy = d.world[3] * d.page_y;
    d.offset_x = (d.mirrored() ? -double(v[0]) : v[0]) + (double(d.world[4]) - w[0]) * d.page_x;
    d.offset_y = v[1] + (double(d.world[5]) - w[1]) * d.page_y;
}

void update_matrix(Dc& d) {
    page_mapping(d);
    // DC_ATTR stores its world-to-device coefficients in sixteenths of a pixel.
    float* m = gp<float>(d.user + dca::mxWorldToDevice);
    const int x_scale = d.mirrored() ? -16 : 16;
    m[0] = static_cast<float>(d.xx * x_scale);
    m[1] = static_cast<float>(d.xy * 16);
    m[2] = static_cast<float>(d.yx * x_scale);
    m[3] = static_cast<float>(d.yy * 16);
    m[4] = static_cast<float>((d.mirrored() ? d.wide - 1 - d.offset_x : d.offset_x) * 16);
    m[5] = static_cast<float>(d.offset_y * 16);
    i32* fx = reinterpret_cast<i32*>(m + 6);
    fx[0] = mapped(m[4]);
    fx[1] = mapped(m[5]);
    const bool unity = d.aligned() && !d.scaled() && !d.mirrored();
    const bool translated = fx[0] || fx[1];
    *gp<u32>(d.user + dca::mxWorldToDevice + 0x20) = (unity ? 0xB : d.aligned() ? 0x9 : 0x8) | (translated ? 0 : 0x40);
    // Request an inverse calculation whenever the page mapping is nontrivial.
    const bool same = unity && !translated;
    *gp<u32>(d.user + dca::mxDeviceToWorld + 0x20) = same ? 0x4B : 0;
    u32& flags = *gp<u32>(d.user + dca::flXform);
    flags = (flags & ~0xE010u) | (same ? 0 : 0x10);
}

// SetMapMode. Anisotropic keeps the current extents, isotropic starts out
// like MM_LOMETRIC. Changing units does not change the coordinate origins.
static bool set_map_mode(Dc& d, u32 mode) {
    if (mode < 1 || mode > 8) return false;
    auto& current = *gp<u32>(d.user + dca::iMapMode);
    if (mode == current && mode >= 7) return true;
    i32* win = gp<i32>(d.user + dca::szlWindowExt);
    i32* view = gp<i32>(d.user + dca::szlViewportExt);
    if (mode == 1) {
        win[0] = d.mirrored() ? -1 : 1;
        win[1] = view[0] = view[1] = 1;
    } else if (mode != 8) {
        // Logical units per 25.4 mm, expressed with an integer denominator.
        constexpr i32 kPerInch[] = {0, 0, 254, 2540, 100, 1000, 1440, 254};
        auto units = [=](i32 mm) { return static_cast<i32>((i64(mm) * kPerInch[mode] * 10 + 127) / 254); };
        win[0] = units(display_mm_x()) * (d.mirrored() ? -1 : 1);
        win[1] = units(display_mm_y());
        view[0] = screen()->width;
        view[1] = -screen()->height;
    }
    current = d.mirrored() ? 8 : mode;
    update_matrix(d);
    return true;
}

NTSYS(NtGdiGetAndSetDCDword) {
    if (c.arg32(1) != 8) return 0;
    auto d = dc_get(c.arg(0));
    if (!d || (c.arg(3) && !AddressSpace::get().writable(c.arg(3), 4))) return 0;
    const u32 old = *gp<u32>(d->user + dca::iMapMode);
    if (!set_map_mode(*d, c.arg32(2))) {
        set_last_error(c, 87);
        return 0;
    }
    if (c.arg(3)) *gp<u32>(c.arg(3)) = old;
    return 1;
}

void set_layout(Dc& d, u32 layout) {
    d.dir = layout;
    *gp<u32>(d.user + dca::dwLayout) = layout;
    // gdi32 turns the sign once more for a layout from the right, so that a program sees none.
    i32& wide = *gp<i32>(d.user + dca::szlWindowExt);
    if ((wide < 0) != d.mirrored()) wide = -wide;
    *gp<u32>(d.user + dca::flXform) |= 0xE000u;
}

NTSYS(NtGdiComputeXformCoefficients) {
    auto d = dc_get(c.arg(0));
    if (!d) return 0;
    update_matrix(*d);
    return 1;
}

std::shared_ptr<Dc> new_dc(std::shared_ptr<Bitmap> surface, bool memory) {
    auto d = std::make_shared<Dc>();
    d->surface = std::move(surface);
    d->memory = memory;
    d->user = new_dc_attr();
    update_matrix(*d);
    // A compatible DC starts on the stock bitmap. A DXGI surface DC
    // starts with the caller's actual bitmap already selected.
    if (memory && d->surface) d->bitmap = d->surface->handle;
    d->font = stock_object(13);
    gdi_insert(d);
    if (memory && d->surface && !d->surface->stock) d->surface->selected_into = d->handle;
    return d;
}

static void set_origin(Dc& d) {
    page_mapping(d);
    d.org_x = d.base_x + mapped(d.offset_x);
    d.org_y = d.base_y + mapped(d.offset_y);
    if (d.memory && d.surface && d.wide != d.surface->width) {
        d.wide = d.surface->width;
        if (d.mirrored()) *gp<u32>(d.user + dca::flXform) |= 0xE000u;
    }
}

void Bitmap::attach_window_pixels() {
    UserGuard guard;
    Window* top = window(deferred_window);
    deferred_window = 0;
    if (top && !top->destroying) {
        const Point size = window_surface_size(top);
        if (size.x == width && size.y == height) {
            ensure_surface(top);
            external = top->surf;
            direct = &display().direct.window_pixels;
            return;
        }
    }
    // A DC may outlive its drawable. A detached bitmap that never had
    // backing pixels still contains its original white background.
    pixels.assign(size_t(width) * height, 0x00FFFFFF);
}

std::shared_ptr<Dc> dc_get(u64 hdc) {
    auto d = gdi_get_as<Dc>(hdc, GDI_DC);
    if (!d) return nullptr;
    if (d->surface && d->surface->shadow) d->surface->load();
    u64 gen = d->hwnd ? layout_generation() : 0;
    if (d->layout == gen) {
        set_origin(*d);
        return d;
    }
    Rects base;
    if (d->hwnd) {
        Window* w = window(d->hwnd);
        if (w && w == desktop()) {
            d->surface = screen();
            base.push_back(Rect{0, 0, screen()->width, screen()->height});
            d->wide = screen()->width;
        } else if (w) {
            Window* t = w->top();
            const u64 deferred = !t->surf && !really_visible(t) ? t->hwnd : 0;
            if (!deferred) ensure_surface(t);
            gen = layout_generation();
            const Point size = window_surface_size(t);
            if (!d->surface || d->surface->external != t->surf || d->surface->deferred_window != deferred ||
                d->surface->width != size.x || d->surface->height != size.y) {
                d->surface = std::make_shared<Bitmap>();
                d->surface->width = size.x;
                d->surface->height = size.y;
                d->surface->external = t->surf;
                d->surface->direct = &display().direct.window_pixels;
                d->surface->deferred_window = deferred;
            }
            d->top_x = t->rect().left;
            d->top_y = t->rect().top;
            const Rect& r = d->whole ? w->rect() : w->client();
            d->base_x = r.left - d->top_x;
            d->base_y = r.top - d->top_y;
            d->wide = r.width();
            if (!t->own_picture)
                base = intersect_with(shifted(visible_region(w, d->whole, d->clip_children, d->clip_siblings), -d->top_x, -d->top_y),
                                      Rect{0, 0, size.x, size.y});
        }
    } else if (d->surface) {
        base.push_back(Rect{0, 0, d->surface->width, d->surface->height});
    }
    if (d->has_paint) base = intersect_with(base, offset(d->paint, d->base_x, d->base_y));
    if (d->has_within) base = intersect_all(base, shifted(d->within, d->base_x, d->base_y));
    if (d->has_region) base = intersect_all(base, shifted(d->region, d->base_x, d->base_y));
    d->clips = std::move(base);
    d->layout = gen;
    set_origin(*d);
    return d;
}

u64 window_dc(Window* w, bool whole, const Rect* clip, u32 dcx) {
    StartupSpan create_dc("gdi-create-dc", startup_counting());
    auto d = new_dc(nullptr, false);
    create_dc.finish(2000000);
    d->hwnd = w->hwnd;
    d->whole = whole;
    if (mirrored(w) && !(dcx & 0x40000000 /*DCX_NOMIRROR*/)) set_layout(*d, 1);
    d->clip_children = dcx & 0x8 /*DCX_CLIPCHILDREN*/ ? true : (dcx & 0x100000) ? false : (w->style() & WS_CLIPCHILDREN) != 0;
    if (clip) {
        const Rect& r = whole ? w->rect() : w->client();
        d->paint = offset(*clip, -r.left, -r.top);
        d->has_paint = true;
    }
    StartupSpan clip_dc("gdi-setup-dc", startup_counting());
    dc_get(d->handle);
    clip_dc.finish(2000000);
    return d->handle;
}

void release_dc(u64 hdc) {
    auto d = gdi_get_as<Dc>(hdc, GDI_DC);
    if (!d || d->memory) return;
    gdi_delete(hdc);
    if (d->drew) painted(window(d->hwnd));
}

// NtUserWindowFromDC(hdc)
NTSYS(NtUserWindowFromDC) {
    auto d = gdi_get_as<Dc>(c.arg(0), GDI_DC);
    return d ? d->hwnd : 0;
}

// NtUserGetDC(hwnd)
NTSYS(NtUserGetDC) {
    Window* w = c.arg(0) ? window(c.arg(0)) : desktop();
    if (!w) return 0;
    return window_dc(w, false);
}

// NtUserGetWindowDC(hwnd)
NTSYS(NtUserGetWindowDC) {
    Window* w = c.arg(0) ? window(c.arg(0)) : desktop();
    if (!w) return 0;
    return window_dc(w, true);
}

// NtUserGetDCEx(hwnd, hrgnClip, flags): DCX_WINDOW 1
NTSYS(NtUserGetDCEx) {
    Window* w = c.arg(0) ? window(c.arg(0)) : desktop();
    if (!w) return 0;
    u32 fl = c.arg32(2);
    u64 h = window_dc(w, (fl & 1) != 0, nullptr, fl);
    // DCX_INTERSECTRGN 0x80: draw within the region (screen coordinates for a window DC). It is not the clip region the program
    // selects: uxtheme sets that one back, and then draws an old edge where the region leaves out a control's own.
    if ((fl & 0x80) && c.arg(1) > 1)
        if (auto rg = get_region(c.arg(1))) {
            auto d = gdi_get_as<Dc>(h, GDI_DC);
            const Rect& r = (fl & 1) ? w->rect() : w->client();
            d->within = shifted(rg->rects, -r.left, -r.top);
            d->has_within = true;
            d->layout = ~0ull;
        }
    return h;
}

// NtGdiOpenDCW(device, DEVMODE*, log address, type, display, ...): CreateDC and CreateIC. The one
// device is the screen.
NTSYS(NtGdiOpenDCW) { return desktop() ? window_dc(desktop(), true) : 0; }

// NtUserReleaseDC(hdc)
NTSYS(NtUserReleaseDC) {
    release_dc(c.arg(0));
    return 1;
}

// NtGdiCreateCompatibleDC(hdc)
NTSYS(NtGdiCreateCompatibleDC) {
    auto bm = gdi_get_as<Bitmap>(stock_object(21), GDI_BITMAP);
    auto d = new_dc(bm, true);
    if (auto like = gdi_get_as<Dc>(c.arg(0), GDI_DC)) set_layout(*d, like->dir);
    return d->handle;
}

// NtGdiDeleteObjectApp handles DCs too; NtGdiGetDCObject(hdc, type) -> the selected object
NTSYS(NtGdiGetDCObject) {
    auto d = gdi_get_as<Dc>(c.arg(0), GDI_DC);
    if (!d) return 0;
    switch (c.arg32(1) >> 16 & 0x7F) {
    case GDI_BRUSH: return *gp<u64>(d->user + dca::hbrush);
    case GDI_PEN: return *gp<u64>(d->user + dca::hpen);
    case GDI_FONT: return d->font;
    case GDI_BITMAP: return d->bitmap;
    case GDI_PALETTE: return stock_object(15);
    }
    return 0;
}

// NtGdiSelectBitmap(hdc, hbm) -> previous bitmap
NTSYS(NtGdiSelectBitmap) {
    auto d = gdi_get_as<Dc>(c.arg(0), GDI_DC);
    auto b = gdi_get_as<Bitmap>(c.arg(1), GDI_BITMAP);
    if (!d || !b || !d->memory) return 0;
    u64 old = d->bitmap;
    d->bitmap = b->handle;
    if (auto o = gdi_get_as<Bitmap>(old, GDI_BITMAP); o && o->selected_into == d->handle) o->selected_into = 0;
    if (!b->stock) b->selected_into = d->handle;
    d->surface = b;
    d->layout = ~0ull;
    return old;
}

// NtGdiSelectFont(hdc, hfont) -> previous font
NTSYS(NtGdiSelectFont) {
    auto d = gdi_get_as<Dc>(c.arg(0), GDI_DC);
    if (!d || !gdi_get_as<Font>(c.arg(1), GDI_FONT)) return 0;
    u64 old = d->font;
    d->font = c.arg(1);
    *gp<u64>(d->user + dca::hfont) = d->font;
    return old;
}

// NtGdiSelectBrush / NtGdiSelectPen(hdc, h) -> previous
NTSYS(NtGdiSelectBrush) {
    auto d = gdi_get_as<Dc>(c.arg(0), GDI_DC);
    if (!d) return 0;
    u64 old = *gp<u64>(d->user + dca::hbrush);
    *gp<u64>(d->user + dca::hbrush) = c.arg(1);
    return old;
}

NTSYS(NtGdiSelectPen) {
    auto d = gdi_get_as<Dc>(c.arg(0), GDI_DC);
    if (!d) return 0;
    u64 old = *gp<u64>(d->user + dca::hpen);
    *gp<u64>(d->user + dca::hpen) = c.arg(1);
    return old;
}

// NtGdiSaveDC(hdc) -> level
NTSYS(NtGdiSaveDC) {
    auto d = gdi_get_as<Dc>(c.arg(0), GDI_DC);
    if (!d) return 0;
    Dc::Saved v;
    v.attr.assign(gp<u8>(d->user), gp<u8>(d->user) + dca::Size);
    v.region = d->region;
    v.has_region = d->has_region;
    v.bitmap = d->bitmap;
    v.font = d->font;
    std::memcpy(v.world, d->world, sizeof v.world);
    v.dir = d->dir;
    d->saved.push_back(std::move(v));
    return d->saved.size();
}

// NtGdiRestoreDC(hdc, level): negative counts from the top
NTSYS(NtGdiRestoreDC) {
    auto d = gdi_get_as<Dc>(c.arg(0), GDI_DC);
    if (!d) return 0;
    i32 level = static_cast<i32>(c.arg32(1)), n = static_cast<i32>(d->saved.size());
    if (level < 0) level = n + level + 1;
    if (level < 1 || level > n) return 0;
    Dc::Saved v = std::move(d->saved[static_cast<size_t>(level - 1)]);
    d->saved.resize(static_cast<size_t>(level - 1));
    std::memcpy(gp<void>(d->user), v.attr.data(), v.attr.size());
    d->region = std::move(v.region);
    d->has_region = v.has_region;
    d->font = v.font;
    std::memcpy(d->world, v.world, sizeof v.world);
    d->dir = v.dir;
    if (d->memory && v.bitmap != d->bitmap)
        if (auto b = gdi_get_as<Bitmap>(v.bitmap, GDI_BITMAP)) {
            d->bitmap = v.bitmap;
            d->surface = b;
        }
    d->layout = ~0ull;
    return 1;
}

// XFORM {eM11, eM12, eM21, eM22, eDx, eDy}: a point (x, y, 1) times it. a then b.
static void combine(const float* a, const float* b, float* out) {
    float r[6] = {a[0] * b[0] + a[1] * b[2],        a[0] * b[1] + a[1] * b[3],
                  a[2] * b[0] + a[3] * b[2],        a[2] * b[1] + a[3] * b[3],
                  a[4] * b[0] + a[5] * b[2] + b[4], a[4] * b[1] + a[5] * b[3] + b[5]};
    std::memcpy(out, r, sizeof r);
}

// NtGdiModifyWorldTransform(hdc, XFORM*, mode): 1 identity, 2 multiply on the left, 3 on the right, 4 set
NTSYS(NtGdiModifyWorldTransform) {
    auto d = gdi_get_as<Dc>(c.arg(0), GDI_DC);
    u32 mode = c.arg32(2);
    if (!d || (mode != 1 && !c.arg(1))) return 0;
    const float* x = gp<float>(c.arg(1));
    float next[6] = {1, 0, 0, 1, 0, 0};
    switch (mode) {
        case 1: break;
        case 2: combine(x, d->world, next); break;
        case 3: combine(d->world, x, next); break;
        case 4: std::memcpy(next, x, sizeof next); break;
        default: return 0;
    }
    for (float item : next) if (!std::isfinite(item)) return 0;
    if (double(next[0]) * next[3] == double(next[1]) * next[2]) return 0;
    std::memcpy(d->world, next, sizeof next);
    update_matrix(*d);
    return 1;
}

// NtGdiGetTransform(hdc, which, XFORM*): 0x203 world to page, 0x304 page to device,
// 0x204 world to device, 0x402 device to world
NTSYS(NtGdiGetTransform) {
    auto d = gdi_get_as<Dc>(c.arg(0), GDI_DC);
    if (!d || !c.arg(2)) return 0;
    page_mapping(*d);
    const i32* view = gp<i32>(d->user + dca::ptlViewportOrg);
    const i32* win = gp<i32>(d->user + dca::ptlWindowOrg);
    float page[6] = {float(d->page_x), 0, 0, float(d->page_y),
                     float((d->mirrored() ? -double(view[0]) : view[0]) - win[0] * d->page_x),
                     float(view[1] - win[1] * d->page_y)}, out[6];
    if (d->mirrored()) page[0] = -page[0], page[4] = float(d->wide - 1) - page[4];
    switch (c.arg32(1)) {
    case 0x203: std::memcpy(out, d->world, sizeof out); break;
    case 0x304: std::memcpy(out, page, sizeof out); break;
    case 0x204: combine(d->world, page, out); break;
    case 0x402: {
        float m[6];
        combine(d->world, page, m);
        float det = m[0] * m[3] - m[1] * m[2];
        if (det == 0) return 0;
        out[0] = m[3] / det; out[1] = -m[1] / det; out[2] = -m[2] / det; out[3] = m[0] / det;
        out[4] = -(m[4] * out[0] + m[5] * out[2]);
        out[5] = -(m[4] * out[1] + m[5] * out[3]);
        break;
    }
    default: return 0;
    }
    std::memcpy(gp<void>(c.arg(2)), out, sizeof out);
    return 1;
}

// NtGdiTransformPoints(hdc, POINT* in, POINT* out, count, mode): 0 device to logical, 1 logical to device
NTSYS(NtGdiTransformPoints) {
    auto d = dc_get(c.arg(0));
    if (!d) return 0;
    const bool reverse = c.arg32(4) == 0;
    const double determinant = d->xx * d->yy - d->xy * d->yx;
    if (reverse && !determinant) return 0;
    const i32* in = gp<i32>(c.arg(1));
    i32* out = gp<i32>(c.arg(2));
    for (u32 i = 0; i < c.arg32(3); ++i) {
        const double x = in[2 * i], y = in[2 * i + 1];
        if (reverse) {
            const double px = (d->mirrored() ? d->wide - 1 - x : x) - d->offset_x;
            const double py = y - d->offset_y;
            out[2 * i] = mapped((px * d->yy - py * d->yx) / determinant);
            out[2 * i + 1] = mapped((py * d->xx - px * d->xy) / determinant);
        } else {
            const double px = x * d->xx + y * d->yx + d->offset_x;
            out[2 * i] = mapped(d->mirrored() ? d->wide - 1 - px : px);
            out[2 * i + 1] = mapped(x * d->xy + y * d->yy + d->offset_y);
        }
    }
    return 1;
}

// NtGdiSetBrushOrg(hdc, x, y, POINT* old)
NTSYS(NtGdiSetBrushOrg) {
    auto d = gdi_get_as<Dc>(c.arg(0), GDI_DC);
    if (!d) return 0;
    i32* p = gp<i32>(d->user + dca::ptlBrushOrg);
    if (u64 old = c.arg(3)) std::memcpy(gp<void>(old), p, 8);
    p[0] = static_cast<i32>(c.arg32(1));
    p[1] = static_cast<i32>(c.arg32(2));
    return 1;
}

// NtGdiGetDeviceCaps(hdc, index)
NTSYS(NtGdiGetDeviceCaps) {
    switch (c.arg32(1)) {
    case 0: return 0x4000;  // DRIVERVERSION
    case 2: return 1;     // TECHNOLOGY: DT_RASDISPLAY
    case 4: return display_mm_x();   // HORZSIZE mm
    case 6: return display_mm_y();   // VERTSIZE
    case 8: return static_cast<u64>(screen()->width);   // HORZRES
    case 10: return static_cast<u64>(screen()->height); // VERTRES
    case 12: return 32;   // BITSPIXEL
    case 14: return 1;    // PLANES
    case 16: case 18: return static_cast<u64>(-1);  // NUMBRUSHES, NUMPENS
    case 24: return static_cast<u64>(-1);  // NUMCOLORS
    case 28: return 0x1FF;   // CURVECAPS
    case 30: return 0xFE;    // LINECAPS
    case 32: return 0xFF;    // POLYGONALCAPS
    case 34: return 0x7807;  // TEXTCAPS
    case 36: return 1;       // CLIPCAPS
    case 40: case 42: return 36;  // ASPECTX, ASPECTY
    case 44: return 51;      // ASPECTXY
    case 121: return 2;      // COLORMGMTCAPS
    case 88: return system_dpi();   // LOGPIXELSX
    case 90: return system_dpi();   // LOGPIXELSY
    case 104: return 0;   // SIZEPALETTE
    case 108: return 24;  // COLORRES
    case 116: return 60;  // VREFRESH
    case 117: return static_cast<u64>(screen()->height);  // DESKTOPVERTRES
    case 118: return static_cast<u64>(screen()->width);   // DESKTOPHORZRES
    case 38: return 0x7E99;  // RASTERCAPS
    }
    return 0;
}

// Both BeginPaint and DefWindowProc consume the old update region before calling the
// window procedure. A new invalidation from WM_ERASEBKGND belongs to a later paint.
static u64 begin_paint(Call& c, Window* w, u64 ps, bool keep_dc) {
    // WM_NCPAINT may query or invalidate the client. Take the old region
    // first so that nested calls only see work added by the callback.
    Rect upd = intersect(w->update, w->client());
    EraseState request = w->erase;
    w->set_update(Rect{});
    if (w->ncpaint) {
        paint_frame(c, w);
        if (w->dead) return 0;
    }
    repaint_children(w, upd);
    const bool pending = request == EraseState::Pending && !upd.empty();
    if (!keep_dc && !pending) return 0;
    u64 hdc = window_dc(w, false, &upd);
    bool erase = request == EraseState::Deferred;
    if (pending) erase = send_message(c, w, 0x14 /*WM_ERASEBKGND*/, hdc, 0) == 0;
    if (!keep_dc || w->dead) {
        release_dc(hdc);
        return 0;
    }
    if (ps) {
        std::memset(gp<void>(ps), 0, 0x48);
        *gp<u64>(ps) = hdc;
        *gp<u32>(ps + 8) = erase ? 1 : 0;
        *gp<Rect>(ps + 0xc) = upd.empty() ? Rect{} : to_client(w, upd);
    }
    return hdc;
}

void default_paint(Call& c, Window* w) {
    begin_paint(c, w, 0, false);
}

// NtUserBeginPaint(hwnd, PAINTSTRUCT*) -> hdc
NTSYS(NtUserBeginPaint) {
    Window* w = window(c.arg(0));
    return w ? begin_paint(c, w, c.arg(1), true) : 0;
}

// NtUserEndPaint(hwnd, PAINTSTRUCT*)
NTSYS(NtUserEndPaint) {
    u64 ps = c.arg(1);
    if (ps) release_dc(*gp<u64>(ps));
    if (Window* w = window(c.arg(0))) match_scroll_bars(w);
    if (startup_explorer(process().image_path)) {
        static std::atomic<bool> painted{false};
        Window* w = window(c.arg(0));
        if (!painted.load(std::memory_order_relaxed) && w && w->cls && str(w->cls->name) == u"CabinetWClass" &&
            !painted.exchange(true)) {
            StartupSpan paint("first-client-paint", true);
        }
    }
    return 1;
}

NTSYS(NtGdiGetDCDpiScaleValue) { return 1; }

// NtGdiGetDCDword(hdc, index, *result). GetObjectType queries GdiGetIsMemDc.
NTSYS(NtGdiGetDCDword) {
    auto d = dc_get(c.arg(0));
    if (!d || !c.arg(2)) return 0;
    *gp<u32>(c.arg(2)) = c.arg32(1) == 7 && d->memory;
    return 1;
}

// NtGdiGetDCPoint(hdc, which, POINT* or SIZE*): 1 = viewport extent, 0x10 = aspect ratio filter,
// 0x60 = the DC's origin on the screen.
NTSYS(NtGdiGetDCPoint) {
    auto d = dc_get(c.arg(0));
    i32* p = gp<i32>(c.arg(2));
    if (!d || !c.arg(2)) return 0;
    switch (c.arg32(1)) {
        case 1: std::memcpy(p, gp<void>(d->user + dca::szlViewportExt), 8); return 1;
        case 0x10: p[0] = p[1] = 0; return 1;
        case 0x60: p[0] = d->base_x + d->top_x; p[1] = d->base_y + d->top_y; return 1;
        default: PN_INFO("[gdi] NtGdiGetDCPoint %x not supported", c.arg32(1)); return 0;
    }
}

// NtGdiGetDeviceWidth(hdc): with it gdi32 turns the regions of a layout from the right
NTSYS(NtGdiGetDeviceWidth) {
    auto d = dc_get(c.arg(0));
    return d ? static_cast<u64>(static_cast<i64>(d->wide)) : ~0ull;
}

// NtGdiSetLayout(hdc, width, layout) -> old layout; -1 = failure.
NTSYS(NtGdiSetLayout) {
    auto d = dc_get(c.arg(0));
    if (!d) return 0xFFFFFFFF;
    const u32 old = d->dir;
    set_layout(*d, c.arg32(2) & 0xF);
    return old;
}

// NtGdiUnrealizeObject(brush): brushes keep nothing between uses.
NTSYS(NtGdiUnrealizeObject) { return 1; }

// NtGdiSetBoundsRect(hdc, RECT*, flags) and NtGdiGetBoundsRect(hdc, RECT*, flags): what was drawn on.
// DCB_RESET 1, DCB_ACCUMULATE 2, DCB_ENABLE 4, DCB_DISABLE 8; the answer has 1 (empty) or 3 (set).
NTSYS(NtGdiSetBoundsRect) {
    auto d = dc_get(c.arg(0));
    if (!d) return 0;
    u32 fl = c.arg32(2), old = (d->bounds.empty() ? 1 : 3) | (d->bounds_on ? 4 : 8);
    if (fl & 1) d->bounds = {};
    if ((fl & 2) && c.arg(1)) d->bounds = unite(d->bounds, on_surface(*d, *gp<Rect>(c.arg(1))));
    if (fl & 4) d->bounds_on = true;
    if (fl & 8) d->bounds_on = false;
    return old;
}
NTSYS(NtGdiGetBoundsRect) {
    auto d = dc_get(c.arg(0));
    if (!d) return 0;
    bool set = !d->bounds.empty();
    if (c.arg(1)) *gp<Rect>(c.arg(1)) = set ? from_surface(*d, d->bounds) : Rect{};
    if (c.arg32(2) & 1) d->bounds = {};
    return set ? 3 : 1;
}

}  // namespace pn::win32k
