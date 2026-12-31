// The session host. It has no Windows code of its own: it composes the windows' surfaces
// into the frame buffer, feeds input in, and cleans up after processes that died.
//
// With a socket (--session NAME) it serves one display at a time over an abstract Unix
// stream socket, to the same user only. Everything is lines of text:
//
//   to the display:   f <width> <height> <stride> <header>   first, with the frame's descriptor
//                     d <x> <y> <width> <height>             this part of the frame is new
//                     i <x> <y> <width> <height>             where the caret is; zeros: none
//                     c <x> <y> <buttons>                    the pointer, where it is now
//                     k <left> <top> <right> <bottom>        where a mouse can go: a program may keep it in
//                     L <klid> <only>                        keyboard after a switch, or the only one for Ctrl+Shift
//                     n <count>                              visible top-level windows
//                     p <text>                               the clipboard's text (\n, \\ escaped)
//                     a 1                                    a program records: the microphone is needed
//                     y <0|1>                                whether a program needs the screen to stay on
//                     s <verb> <path or address>             Android is to open or share a file
//                     x <restart>                            the session has ended
//   from it:          input lines (input.cpp), and
//                     z <width> <height> [dpi]             desktop pixels and optional live scale
//                     r<TAB>program<TAB>argument...          starts a program
//
// Without one, input comes from the file or FIFO POCKETNT_INPUT, and the frame is also
// written to the BMP file POCKETNT_SCREEN when it has changed.
#include "host.hpp"

#include "blend.hpp"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/prctl.h>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

#ifdef __OHOS__
#include "../../../driver/common/desktop_damage.hpp"
#endif
#include "../../../driver/common/sound.hpp"
#include "../boot.hpp"
#include "../explorer_startup.hpp"
#include "../fs.hpp"
#include "../ke.hpp"
#include "../log.hpp"
#include "../oldlinux.hpp"
#include "../spawn.hpp"
#include "../nls.hpp"
#include "../nt/nsi.hpp"
#include "../nt/pad.hpp"
#include "../nt/power.hpp"
#include "draw.hpp"
#include "window.hpp"

namespace pn::win32k {

Display& display() { return shared_state<Display>(SLOT_DISPLAY); }

namespace {

struct FrameHeader {
    u32 magic, width, height, stride;
    std::atomic<u64> frames;
#ifdef __OHOS__
    pnt_desktop::DamageHistory damage;
#endif
};
#ifdef __OHOS__
static_assert(offsetof(FrameHeader, damage) == sizeof(pnt_desktop::FrameHeader));
static_assert(sizeof(FrameHeader) <= kFrameHeader);
#endif

u8* g_frame = nullptr;  // the screen's
i32 g_w = 0, g_h = 0;
std::mutex g_held_mu;
std::string g_held_clip;  // from outside, before there is a desktop to put it on
std::vector<std::string> g_args;

// What is being composed: the screen, or a view of one window.
struct Target {
    u32* pixels = nullptr;
    i32 w = 0, h = 0;
    u64 view = 0;
} g_to;
u32* frame_pixels() { return g_to.pixels; }

// Whether the Windows side has set the desktop up.
bool ready() { return session_has(SLOT_SHARED) && session_has(SLOT_WINDOWS) && session_has(SLOT_QUEUES); }

std::string numbers(char what, std::initializer_list<i32> v) {
    std::string s(1, what);
    for (i32 n : v) s += " " + std::to_string(n);
    return s;
}

// ---- who shows it -------------------------------------------------------------------------
//
// The display connects once for the desktop, and once more for each window it shows alone. It says
// what it is first:
//   z <width> <height>          the desktop; 0 0 when nobody sees it at the moment
//   v <hwnd> <width> <height>   a view of this window; 0 0 when nobody sees it, and it keeps its size
// and again when it has another size. Then it may send what input.cpp describes, and
//   r<TAB>program<TAB>argument...   starts a program
//   f                               the input comes from here now
//   o <hwnd>                        asks for a window's icon
//   x <hwnd>                        asks a window to close
// It is told, by lines too:
//   f <width> <height> <bytes a row> <offset>   the picture, with its shared memory
//   d <x> <y> <width> <height>                  a part of it changed; it stays as it is until the display's g
//   i <x> <y> <w> <h> <x> <y> <w> <h>           the caret, and the window it is in
//   g <1|2> <x> <y>             what a finger that moves does there: 1 scroll, 2 drag
//   q <shape>                   the pointer (IDC_*), 0 for none
//   c <x> <y> <buttons>         where the pointer is, in screen pixels; buttons: 1 left, 2 right, 4 middle
//   e | m                       a view's window is gone | was minimized
// and, for the desktop:
//   l <hwnd> <1 if minimized><TAB>program<TAB>title   a window, new or changed;  - <hwnd>   it is gone
//   w <hwnd>                    the window in front, 0 for none;  u <hwnd>   the same, but it has a view
//   o <hwnd> <size> <hex>       an icon, BGRA
//   h 1                         the shell is there, with its taskbar
//   n <windows>, p <text>, a 1 (a program records), y <0|1> (the screen has to stay on), s <verb> <path>, x <1 to start again>

struct Client {
    int fd = -1;
    bool known = false, gone = false, fresh = false;
    u64 view = 0;
    i32 w = 0, h = 0;  // what it asks for
    std::atomic<u32> new_dpi{0};
    std::atomic<bool> hidden{false};
    std::string pending;     // an icon asked for
    // Only the composing thread uses these.
    int memory = -1;
    u8* frame = nullptr;
    i32 frame_w = 0, frame_h = 0;
    Rect caret, caret_in;
    DrawnCaret drawn;
    bool closed = false, minimized = false;
    i32 touch_x = -1, touch_y = -1;
    u32 touch = 0, shape = 1;
    i32 seen_x = -1, seen_y = -1;  // the pointer, as last told: where it is and which buttons are down
    u32 seen_buttons = ~0u;
    Rect clip;             // where the mouse can go, as last told
    bool mouse_held = false;  // whether a game holds it, as last told
#ifdef __OHOS__
    std::atomic_bool playback{false};
    u64 ime_target = 0;
    bool ime_password = false;
    u32 clipboard_revision = 0;
    std::string clipboard_reply;  // Under UserGuard, like the clipboard itself.
#endif
    ~Client() {
        if (frame) munmap(frame, kFrameHeader + size_t(frame_w) * frame_h * 4);
        if (memory >= 0) ::close(memory);
        if (fd >= 0) ::close(fd);
    }
};
std::mutex g_clients_mu;
std::vector<std::shared_ptr<Client>> g_clients;

std::vector<std::shared_ptr<Client>> clients() {
    std::lock_guard lk(g_clients_mu);
    std::erase_if(g_clients, [](auto& c) { return c->gone; });
    return g_clients;
}

// Only the composing thread writes to the display.
void say(Client& c, const std::string& line) {
    if (c.gone) return;
    std::string s = line + "\n";
    for (size_t at = 0; at < s.size();) {
        ssize_t n = ::send(c.fd, s.data() + at, s.size() - at, MSG_NOSIGNAL);
        if (n <= 0) {
            ::shutdown(c.fd, SHUT_RDWR);
            return;
        }
        at += static_cast<size_t>(n);
    }
}

void say(const std::string& line) {
    for (auto& c : clients())
        if (c->known && !c->view) say(*c, line);
}

// ---- composing ----------------------------------------------------------------------------

u32 mix(u32 s, u32 d, u32 a) {
    // Two channels at a time, each with 16 bits for itself; divided by 255 so that none spills into another.
    auto two = [&](u32 x, u32 y) {
        const u32 v = x * a + y * (255 - a) + 0x800080;
        return (v + (v >> 8 & 0xFF00FF)) >> 8 & 0xFF00FF;
    };
    return two(s & 0xFF00FF, d & 0xFF00FF) | two(s >> 8 & 0xFF, d >> 8 & 0xFF) << 8;
}

void copy_window(Window* w, const Rect& r0) {
    const Rect wr = w->rect();
    Rect r = intersect(r0, Rect{wr.left, wr.top, wr.left + w->surf_w, wr.top + w->surf_h});
    u32* out = frame_pixels();
    for (i32 y = r.top; y < r.bottom; ++y)
        std::memcpy(out + size_t(y) * g_to.w + r.left, w->surf + size_t(y - wr.top) * w->surf_w + (r.left - wr.left),
                    size_t(r.width()) * 4);
}

// Where a window's frame extends into its client area it is behind what the program drew, whose
// colours are multiplied by alpha.
void show_glass(Window* w, const Rect& r0) {
    const Rect wr = w->rect();
    for (const Rect& s : glass_region(w)) {
        Rect r = intersect(intersect(r0, s), Rect{wr.left, wr.top, wr.left + w->surf_w, wr.top + w->surf_h});
        if (r.empty()) continue;
        Painter p(frame_pixels(), g_to.w, g_to.h, r);
        draw_glass(p, w);
        r = intersect(r, w->client());
        for (i32 y = r.top; y < r.bottom; ++y) {
            const u32* from = w->surf + size_t(y - wr.top) * w->surf_w - wr.left;
            u32* to = frame_pixels() + size_t(y) * g_to.w;
            for (i32 x = r.left; x < r.right; ++x) {
                u32 f = from[x], back = mix(0, to[x], f >> 24), out = 0;
                for (int sh : {16, 8, 0}) out |= std::min<u32>(255, (f >> sh & 0xFF) + (back >> sh & 0xFF)) << sh;
                to[x] = out;
            }
        }
    }
}

// A window without a bitmap of its own (WS_EX_NOREDIRECTIONBITMAP) shows what is behind it where its
// children have drawn nothing: the desktop's icons are such a layer. A frame with a caption is DWM's, and never like that.
bool see_through(Window* w) { return (w->exstyle() & 0x200000) && !w->overlays && (w->style() & WS_CAPTION) != WS_CAPTION; }

// The same where a tree of visuals is all there is to see: docks, tips and the like have round corners and glass. One with a
// caption would have a backdrop by DWM (Mica) under its visuals, and has its surface instead.
bool visuals_alone(Window* w) { return (w->exstyle() & 0x200000) && w->overlays && (w->style() & WS_CAPTION) != WS_CAPTION; }

void blend_window(Window* w, const Rect& r0) {
    const Rect wr = w->rect();
    Rect r = intersect(r0, Rect{wr.left, wr.top, wr.left + w->surf_w, wr.top + w->surf_h});
    if (r.empty()) return;
    u32* out = frame_pixels();
    const bool colorkey = (w->layered & 1) != 0;
    const bool premul = (w->layered & 4) || see_through(w);
    const u32 alpha = w->alpha;
    for (i32 y = r.top; y < r.bottom; ++y) {
        const u32* from = w->surf + size_t(y - wr.top) * w->surf_w - wr.left;
        u32* to = out + size_t(y) * g_to.w;
        i32 x = r.left;
        if (!colorkey && !premul && alpha == 255) {
            std::memcpy(to + x, from + x, size_t(r.right - x) * 4);
            continue;
        }
#if defined(__ARM_NEON)
        if (!colorkey && premul) {
            // 8 pixels/iter saturating premultiplied blend with constant window alpha.
            const uint8x8_t v_alpha = vdup_n_u8(uint8_t(alpha));
            const uint8x8_t v_255 = vdup_n_u8(255);
            const uint16x8_t v_128 = vdupq_n_u16(128);
            for (; x + 8 <= r.right; x += 8) {
                uint8x8x4_t s = vld4_u8(reinterpret_cast<const uint8_t*>(from + x));  // B, G, R, A
                uint8x8x4_t d = vld4_u8(reinterpret_cast<const uint8_t*>(to + x));
                uint16x8_t a16 = vmull_u8(s.val[3], v_alpha);
                a16 = vaddq_u16(a16, v_128);
                a16 = vaddq_u16(a16, vshrq_n_u16(a16, 8));
                uint8x8_t inv = vsub_u8(v_255, vshrn_n_u16(a16, 8));
                for (int c = 0; c < 3; ++c) {
                    uint16x8_t sum = vqaddq_u16(vmull_u8(s.val[c], v_alpha), vmull_u8(d.val[c], inv));
                    sum = vqaddq_u16(sum, v_128);
                    sum = vqaddq_u16(sum, vshrq_n_u16(sum, 8));
                    d.val[c] = vqshrn_n_u16(sum, 8);
                }
                d.val[3] = vdup_n_u8(0);
                vst4_u8(reinterpret_cast<uint8_t*>(to + x), d);
            }
        }
#endif
        for (; x < r.right; ++x) {
            u32 s = from[x];
            if (colorkey && (s & 0xFFFFFF) == w->colorkey) continue;
            if (premul) {  // premultiplied, with a constant on top
                u32 a = (s >> 24) * alpha / 255, d = to[x];
                auto ch = [&](int sh) { return std::min<u32>(255, (s >> sh & 0xFF) * alpha / 255 + (d >> sh & 0xFF) * (255 - a) / 255) << sh; };
                to[x] = ch(16) | ch(8) | ch(0);
            } else {
                to[x] = alpha == 255 ? s : mix(s, to[x], alpha);
            }
        }
    }
}

// What DirectComposition shows on top of a window and the windows in it.
void lay_over(Window* w, const Rect& r0) {
    Rect r = intersect(r0, w->client());
    if (r.empty() || !w->visible()) return;
    const Rect at = w->client();
    if (w->over)
        for (i32 y = r.top; y < std::min(r.bottom, at.top + w->over_h); ++y) {
            const u32* from = w->over + size_t(y - at.top) * w->over_w + (r.left - at.left);
            over_row(frame_pixels() + size_t(y) * g_to.w + r.left, from, std::min(r.right, at.left + w->over_w) - r.left);
        }
    std::vector<Window*> kids;
    for (Window* k = w->first_child(); k; k = k->next()) kids.push_back(k);
    for (size_t i = kids.size(); i-- > 0;) lay_over(kids[i], r);
}

// The resize margins belong to the window for input and layout, but only
// one pixel beside the client belongs in the picture. A custom client can
// extend through any of the margins. Never cut into it or its scroll bars.
Rect visible_frame(Window* w) {
    const u32 s = w->style();
    if ((s & WS_CAPTION) != WS_CAPTION || (s & (WS_MINIMIZE | WS_MAXIMIZE)) ||
        w->layered || w->has_shape || w->server_proc || w->own_picture || see_through(w) || w->view_w) return {};
    Rect r = w->rect(), c = w->client();
    if (c.empty() || r.width() < dp(32) || r.height() < dp(32)) return {};
    const i32 inset = std::max(0, frame_width(w) - 1);
    r.left += std::clamp(c.left - r.left - 1, 0, inset);
    r.right -= std::clamp(r.right - c.right - 1, 0, inset);
    r.bottom -= std::clamp(r.bottom - c.bottom - 1, 0, inset);
    return r;
}

void opaque_window(Window* w, const Rect& r) {
    copy_window(w, r);
    show_glass(w, r);
    if (w->overlays) lay_over(w, r);
}

// Beside a maximized window: each row goes on in the colour that the window ends with.
void extend(Window* w, const Rect& r, int side) {
    const Rect work = work_area(), c = w->client();
    const i32 from = side ? std::min(work.right, c.right) - 1 : std::max(work.left, c.left);
    const Rect column{from, r.top, from + 1, r.bottom};
    if (from < 0 || from >= g_to.w || c.empty()) return;
    // Another window may cover the column: what is there comes back.
    std::vector<u32> kept(size_t(r.height()));
    for (i32 y = r.top; y < r.bottom; ++y) kept[size_t(y - r.top)] = frame_pixels()[size_t(y) * g_to.w + from];
    opaque_window(w, column);
    for (i32 y = r.top; y < r.bottom; ++y) {
        u32* row = frame_pixels() + size_t(y) * g_to.w;
        std::fill(row + r.left, row + r.right, row[from]);
        row[from] = kept[size_t(y - r.top)];
    }
}

// Signed distance to a rounded rectangle at the pixel centre. Straight
// edges, including most of the shadow, need no square root.
float frame_distance(const Rect& b, int x, int y, int radius) {
    int dx = std::max(b.left - x, x + 1 - b.right) + radius;
    int dy = std::max(b.top - y, y + 1 - b.bottom) + radius;
    if (dx <= 0 || dy <= 0) return std::max(dx, dy) - radius - 0.5f;
    return std::sqrt((dx - 0.5f) * (dx - 0.5f) + (dy - 0.5f) * (dy - 0.5f)) - radius;
}

void compose_frame(Window* w, const Rect& b, const Rect& clip) {
    const int radius = dp(8), drop = dp(5), reach = dp(20);
    const u32 line = w->nc_active ? 0x737373 : 0xA8A8A8;
    const int strength = w->nc_active ? 66 : 35;
    const Rect body = intersect(b, clip);
    const Rect center{b.left + radius, b.top + radius, b.right - radius, b.bottom - radius};
    if (!body.empty() && body.top >= center.top && body.bottom <= center.bottom &&
        clip.left > b.left && clip.right < b.right) {
        opaque_window(w, body);
        return;
    }

    // Save only the tiny patches of background needed by the antialiased
    // corners. The client, glass and DirectComposition use their usual paths.
    std::vector<u32> corners;
    if (!body.empty()) {
        for (int y = body.top; y < body.bottom; ++y) {
            if (y >= center.top && y < center.bottom) continue;
            const u32* row = frame_pixels() + size_t(y) * g_to.w;
            for (int x = body.left; x < std::min(body.right, center.left); ++x) corners.push_back(row[x]);
            for (int x = std::max(body.left, center.right); x < body.right; ++x) corners.push_back(row[x]);
        }
        opaque_window(w, body);
    }
    size_t at = 0;
    for (int y = clip.top; y < clip.bottom; ++y) {
        u32* row = frame_pixels() + size_t(y) * g_to.w;
        const bool middle = y >= center.top && y < center.bottom;
        // The client pixels have already been copied. Only shadow, borders
        // and the small corner patches can still change a row.
        if (middle && y > b.top && y < b.bottom - 1 && clip.left > b.left && clip.right < b.right) continue;
        for (int x = clip.left; x < clip.right; ++x) {
            if (y > b.top && y < b.bottom - 1 && x >= center.left && x < center.right) {
                x = center.right - 1;
                continue;
            }
            bool inside = x >= b.left && x < b.right && y >= b.top && y < b.bottom;
            bool corner = inside && !middle && (x < center.left || x >= center.right);
            if (inside && !corner) {
                if (x == b.left || x == b.right - 1 || y == b.top || y == b.bottom - 1) row[x] = line;
                continue;
            }
            u32 back = corner ? corners[at++] : row[x];
            float fade = std::clamp(1.f - frame_distance(b, x, y - drop, radius) / reach, 0.f, 1.f);
            back = mix(0, back, u32(strength * fade * fade));
            if (!corner) {
                row[x] = back;
                continue;
            }
            float d = frame_distance(b, x, y, radius);
            u32 edge = mix(line, back, u32(255 * std::clamp(0.5f - d, 0.f, 1.f)));
            row[x] = mix(row[x], edge, u32(255 * std::clamp(-0.5f - d, 0.f, 1.f)));
        }
    }
}

u64 g_waits = 0;  // when a window below is shown however it looks, 0 without one

// A window that is all the program's own appears with the program's first picture, as DWM does it: a white one flashed up before
// ShareX's and PotPlayer's. One that takes longer than a second is shown without.
bool awaits_picture(Window* w) {
    constexpr u64 kDrawn = 1, kLongest = 1000;
    if (w->blank_until == kDrawn || w->layered || w->overlays || w->own_picture || (w->style() & WS_CAPTION) == WS_CAPTION) return false;
    const u64 now = now_ms();
    // One without a surface of its own (WS_EX_NOREDIRECTIONBITMAP) has nothing to show before that, however long it takes.
    if (!w->blank_until) w->blank_until = w->exstyle() & 0x00200000 ? ~0ull : now + kLongest;
    bool blank = now < w->blank_until;
    for (i32 y = 0; blank && y < w->surf_h; y += 8) {
        const u32* row = w->surf + size_t(y) * w->surf_w;
        blank = std::all_of(row, row + w->surf_w, [](u32 c) { return c == kUndrawn; });
    }
    if (!blank) w->blank_until = kDrawn;
    else if (w->blank_until != ~0ull) g_waits = g_waits ? std::min(g_waits, w->blank_until) : w->blank_until;
    return blank;
}

// Match the desktop's maximized-window expansion for each region, then
// merge again to keep them disjoint. Damage is already in screen pixels.
pnt_desktop::FrameDamage separate_damage(const pnt_desktop::FrameDamage& pending, const Rect& dirty, const Rect& work) {
    pnt_desktop::FrameDamage parts;
    for (unsigned i = 0; i < pending.count; ++i) {
        auto r = pending.rects[i];
        if (r.left <= work.left + 1) r.left = 0;
        if (r.right >= work.right - 1) r.right = g_w;
        if (!r.fits(g_w, g_h) || !parts.add(r)) return {};
    }
    // draw_caret XORs the entire caret inside dirty once. Restore those
    // pixels first even when the caret falls in a gap between the regions.
    Rect caret;
    if (session_has(SLOT_CARET) && caret_position(caret)) {
        const auto r = intersect(dirty, caret);
        if (!r.empty() && !parts.add({r.left, r.top, r.right, r.bottom})) return {};
    }
    if (parts.count < 2) return {};
    Rect hull{};
    i64 saved = i64(dirty.width()) * dirty.height();
    for (unsigned i = 0; i < parts.count; ++i) {
        const auto& p = parts.rects[i];
        const Rect r{p.left, p.top, p.right, p.bottom};
        hull = unite(hull, r);
        saved -= i64(r.width()) * r.height();
    }
    if (hull.left != dirty.left || hull.top != dirty.top || hull.right != dirty.right || hull.bottom != dirty.bottom)
        return {};
    // Avoid extra clipping of non-client areas for closely spaced damage.
    if (saved < 128 * 128) return {};
    return parts;
}

// kFrameFd is the existing session framebuffer. The compositor already
// maps it; presentation and GDI processes need their own addresses.
static u8* desktop_map() {
    if (g_frame) return g_frame;
    static void* mapping = mmap(nullptr, kFrameSize, PROT_READ | PROT_WRITE, MAP_SHARED, kFrameFd, 0);
    return mapping == MAP_FAILED ? nullptr : static_cast<u8*>(mapping);
}

bool same_rect(const Rect& a, const Rect& b) {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

// Keep the rounded corners, resize border and maximized edge samples
// in the normal compositor. Nothing in the remaining rectangle may be
// painted over or blended, even by the shadow of a window above it.
Rect direct_rect(Window& w) {
    const auto& d = display();
    const Rect c = w.client();
    if (!d.direct.allowed || d.views || d.front || !w.top_level() || !w.visible() || !w.surf ||
        w.destroying || w.dead || (w.style() & WS_MINIMIZE) || w.own_picture || w.overlays ||
        w.glass || w.has_shape || w.layered || w.view_w || see_through(&w) || mirrored(&w) ||
        ((w.style() & WS_CAPTION) != WS_CAPTION && w.blank_until != 1) ||
        c.empty() || c.left < 0 || c.top < 0 || c.right > d.w || c.bottom > d.h) return {};
    if (session_has(SLOT_INPUT) && input_state().click != d.direct.click) return {};
    Rect caret;
    if (session_has(SLOT_CARET) && caret_position(caret) && !intersect(caret, c).empty()) return {};
    Window* p = desktop()->first_child();
    for (; p && p != &w; p = p->next()) {
        if (!p->visible() || !p->surf || p->destroying) continue;
        if (!intersect(shadow_bounds(p->rect()), c).empty()) return {};
        for (int side : {0, 1})
            if (!intersect(beside_maximized(p, side), c).empty()) return {};
    }
    if (!p) return {};
    // Keep full rows in one place. The ordinary frame extends one
    // pixel beyond the client. Non-standard borders and the source
    // columns for maximized margins stay with the window.
    Rect r = c;
    if (const auto b = visible_frame(&w); !b.empty()) {
        if (c.left <= b.left || c.right >= b.right) return {};
        const i32 radius = std::max(1, dp(8));
        r.top = std::max(c.top, b.top + radius);
        r.bottom = std::min(c.bottom, b.bottom - radius);
    } else if (!beside_maximized(&w, 0).empty() || !beside_maximized(&w, 1).empty()) {
        return {};
    }
    return r;
}

bool holds_client(const Window& w, const DirectClient& saved, const Rect& r) {
    return saved.hwnd == w.hwnd && saved.window_pixels == w.surf &&
           saved.desktop_stride == screen_w() && saved.window_stride == w.surf_w &&
           same_rect(saved.screen, r) && same_rect(saved.local, offset(r, -w.rect().left, -w.rect().top));
}

}  // namespace

void restore_client(u32* pixels) {
    auto& saved = display().direct;
    if (!pixels || pixels != saved.window_pixels) return;
    const u8* map = desktop_map();
    const size_t bytes = size_t(saved.local.width()) * 4;
    for (int i = 0; i < saved.local.height(); ++i) {
        auto* to = pixels + size_t(saved.local.top + i) * saved.window_stride + saved.local.left;
        const auto offset = kFrameHeader + (size_t(saved.screen.top + i) * saved.desktop_stride + saved.screen.left) * 4;
        if (map) {
            std::memcpy(to, map + offset, bytes);
            continue;
        }
        // A process short of address space can still read another
        // process's presentation without mapping the whole desktop.
        for (size_t done = 0; done < bytes;) {
            auto n = pread(kFrameFd, reinterpret_cast<u8*>(to) + done, bytes - done, offset + done);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            done += size_t(n);
        }
    }
    saved.window_pixels = nullptr;
}

bool put_client(Dc& dst, Window& w, const Rect& at, Bitmap& src, const Rect& from, bool rgba) {
#ifndef __OHOS__
    return false;
#else
    auto& d = display();
    auto& saved = d.direct;
    if (!saved.allowed || !user_lock_held() || !d.dirty.empty() || d.reading || now_ms() < d.not_before ||
        d.w <= 0 || d.h <= 0 || d.w > kScreenMost || d.h > kScreenMost ||
        dst.top_x != w.rect().left || dst.top_y != w.rect().top || !dst.hwnd ||
        src.dib_stride < size_t(from.right) * 4 ||
        at.left < 0 || at.top < 0 || at.right > w.surf_w || at.bottom > w.surf_h ||
        dst.surface->external != w.surf || !same_rect(offset(at, w.rect().left, w.rect().top), w.client()) ||
        dst.clips.size() != 1 || !same_rect(intersect(dst.clips.front(), at), at)) return false;
    const Rect r = direct_rect(w);
    if (r.empty() || i64(r.width()) * r.height() < 128 * 128) return false;
    if (saved.window_pixels && !holds_client(w, saved, r)) restore_client(saved.window_pixels);
    auto* map = desktop_map();
    if (!map) return false;
    auto* header = reinterpret_cast<FrameHeader*>(map);
    // The compositor publishes the sequence after releasing USER. Do
    // not join that write, even though its pixel work has finished.
    if ((__atomic_load_n(&header->damage.epoch, __ATOMIC_ACQUIRE) & 1) ||
        __atomic_load_n(&header->width, __ATOMIC_RELAXED) != u32(d.w) ||
        __atomic_load_n(&header->height, __ATOMIC_RELAXED) != u32(d.h) ||
        __atomic_load_n(&header->stride, __ATOMIC_RELAXED) != u32(d.w * 4)) return false;

    // The compositor owns publication, including finalizing the epoch.
    // Record the damage first so a dying producer cannot strand odd pixels.
    touched(dst, at);
    saved.pending = true;
    // A producer can exit while copying guest memory. In that case
    // leave the compositor its normal backing, never a torn loan.
    saved.window_pixels = nullptr;
    __atomic_fetch_or(&header->damage.epoch, 1, __ATOMIC_ACQ_REL);
    saved.hwnd = w.hwnd;
    saved.screen = r;
    saved.local = offset(r, -w.rect().left, -w.rect().top);
    saved.window_stride = w.surf_w;
    saved.desktop_stride = d.w;

    auto* screen = reinterpret_cast<u32*>(map + kFrameHeader);
    const i32 width = at.width();
    const size_t bytes = size_t(width) * 4;
    auto rows = [&](i32 first, i32 last, u32* output, i32 stride) {
        if (first >= last) return;
        const i32 y = first - at.top + from.top;
        if (!rgba && width == stride && src.dib_stride == bytes) {
            std::memcpy(output, src.row(y) + from.left, bytes * (last - first));
            return;
        }
        for (i32 i = 0; i < last - first; ++i) {
            auto* to = output + size_t(i) * stride;
            const auto* row = src.row(y + i) + from.left;
            if (rgba) swap_rb_row(to, row, width, 0);
            else std::memcpy(to, row, bytes);
        }
    };
    if (saved.local.top > at.top)
        rows(at.top, saved.local.top, w.surf + size_t(at.top) * w.surf_w + at.left, w.surf_w);
    rows(saved.local.top, saved.local.bottom, screen + size_t(r.top) * d.w + r.left, d.w);
    if (saved.local.bottom < at.bottom)
        rows(saved.local.bottom, at.bottom, w.surf + size_t(saved.local.bottom) * w.surf_w + at.left, w.surf_w);
    __atomic_store_n(&saved.window_pixels, w.surf, __ATOMIC_RELEASE);
    return true;
#endif
}

namespace {

// Recheck in the compositor. Z-order, view, geometry or a caret can
// change between the producer releasing USER and the desktop consuming it.
void keep_client(Rects& left) {
    auto& saved = display().direct;
    if (!saved.window_pixels) return;
    auto* w = window(saved.hwnd);
    if (g_to.view || !w || !holds_client(*w, saved, direct_rect(*w))) {
        restore_client(saved.window_pixels);
        return;
    }
    subtract(left, saved.screen);
}

// Keep the usual one-pass z-order walk. Only the initial list changes.
void compose(const Rect& dirty, const pnt_desktop::FrameDamage* parts = nullptr) {
    Rects left;
    if (parts && parts->count) {
        left.reserve(parts->count);
        for (unsigned i = 0; i < parts->count; ++i) {
            const auto& p = parts->rects[i];
            left.push_back(Rect{p.left, p.top, p.right, p.bottom});
        }
    } else {
        left.push_back(dirty);
    }
    keep_client(left);
    struct Later { Window* w; Rects r; Rect frame; };
    std::vector<Later> later;
    if (ready()) {
        for (Window* w = desktop()->first_child(); w && !left.empty(); w = w->next()) {
            if (!w->visible() || !w->surf || w->destroying || view_of(w) != g_to.view) continue;
            if (w->layered && !(w->layered & 8)) continue;  // not told how to look yet
            if (awaits_picture(w)) continue;
            if (Rect b = visible_frame(w); !b.empty()) {
                Rects area = intersect_with(left, shadow_bounds(b));
                if (area.empty()) continue;
                later.push_back({w, std::move(area), b});
                // Leave the background available beneath the corners and shadow.
                const int radius = dp(8);
                subtract(left, Rect{b.left, b.top + radius, b.right, b.bottom - radius});
                // The strips between the two corners are also opaque. A
                // client present often reaches the bottom strip every frame.
                if (!left.empty() && b.width() > 2 * radius)
                    subtract(left, Rect{b.left + radius, b.top, b.right - radius, b.bottom});
                continue;
            }
            if (!w->layered && !see_through(w) && !g_to.view)
                for (int side : {0, 1})
                    if (const Rect beside = beside_maximized(w, side); !beside.empty())
                        for (const Rect& r : intersect_with(left, beside)) {
                            extend(w, r, side);
                            subtract(left, r);
                        }
            Rects mine = intersect_with(left, w->rect());
            if (mine.empty()) continue;
            if (w->has_shape) mine = intersect_all(mine, shifted(Rects(w->shape.begin(), w->shape.end()), w->rect().left, w->rect().top));
            if ((w->layered & ~0x88 && !((w->layered & 7) == 2 && w->alpha == 255)) || see_through(w) || visuals_alone(w)) {
                later.push_back({w, mine, {}});
                continue;
            }
            for (const Rect& r : mine) {
                opaque_window(w, r);
                subtract(left, r);
            }
        }
    }
    const u32* bg = g_to.view ? nullptr : reinterpret_cast<const u32*>(display().background);
    for (const Rect& r : left)
        for (i32 y = r.top; y < r.bottom; ++y) {
            u32* to = frame_pixels() + size_t(y) * g_to.w;
            if (bg) std::memcpy(to + r.left, bg + size_t(y) * g_to.w + r.left, size_t(r.width()) * 4);
            else std::fill(to + r.left, to + r.right, 0x00202020);
        }
    for (size_t i = later.size(); i-- > 0;)
        for (const Rect& r : later[i].r) {
            if (!later[i].frame.empty()) {
                compose_frame(later[i].w, later[i].frame, r);
                continue;
            }
            if (!visuals_alone(later[i].w)) blend_window(later[i].w, r);
            if (later[i].w->overlays) lay_over(later[i].w, r);
        }
    if (ready()) draw_caret(frame_pixels(), g_to.w, g_to.h, dirty);
}

void write_bmp(const std::string& path) {
    std::string tmp = path + ".tmp";
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return;
    u8 h[54] = {'B', 'M'};
    auto p32 = [&](int at, u32 v) { std::memcpy(h + at, &v, 4); };
    u32 bytes = static_cast<u32>(g_w * g_h * 4);
    p32(2, 54 + bytes);
    p32(10, 54);
    p32(14, 40);
    p32(18, static_cast<u32>(g_w));
    p32(22, static_cast<u32>(-g_h));
    p32(26, 1 | 32 << 16);
    p32(34, bytes);
    bool ok = ::write(fd, h, 54) == 54;
    const u8* p = g_frame + kFrameHeader;
    for (u32 left = bytes; ok && left;) {
        ssize_t n = ::write(fd, p, left);
        if (n <= 0) ok = false;
        else {
            p += n;
            left -= static_cast<u32>(n);
        }
    }
    ::close(fd);
    if (ok) ::rename(tmp.c_str(), path.c_str());
}

std::string escape(const std::u16string& s) {
    std::string out;
    for (char ch : cp_from_utf16(65001, s)) {
        if (ch == '\r') continue;
        if (ch == '\n') out += "\\n";
        else if (ch == '\\') out += "\\\\";
        else out += ch;
    }
    return out;
}

bool g_records = false;  // a program has recorded

// Tells the desktop's display what else changed: the clipboard and the windows.
struct Outside {
    struct Known {
        bool minimized;
        sstring title;
    };
#ifndef __OHOS__
    u32 clip = 0;
#endif
    i32 count = -1;
    bool records = false, shell = false;
    std::map<u64, Known> windows;
    void look(std::vector<std::string>& out) {
        if (!ready()) return;
#ifndef __OHOS__
        if (session_has(SLOT_CLIPBOARD) && clipboard_sequence() != clip) {
            clip = clipboard_sequence();
            std::u16string s;
            if (auto image = clipboard_image(); !image.empty()) out.push_back(std::move(image));
            else if (clipboard_text(s) && s.size() < 100000) out.push_back("p " + escape(s));
        }
#endif
        i32 n = 0;
        std::map<u64, Known> now;
        for (Window* w = desktop()->first_child(); w; w = w->next()) {
            if (w->visible() && !w->server_proc && w->rect().width() > 1) ++n;
            if (!main_window(w)) continue;
            Known k{(w->style() & WS_MINIMIZE) != 0, w->text};
            auto old = windows.find(w->hwnd);
            if (old == windows.end() || old->second.minimized != k.minimized || old->second.title != k.title) {
                std::u16string title = w->title(), program = str(w->program);
                if (program.starts_with(u"\\??\\")) program.erase(0, 4);
                for (char16_t& ch : title)
                    if (ch < 0x20) ch = u' ';
                out.push_back(numbers('l', {static_cast<i32>(w->hwnd), k.minimized}) + "\t" + cp_from_utf16(65001, program) + "\t" + cp_from_utf16(65001, title));
            }
            now.emplace(w->hwnd, std::move(k));
        }
        for (auto& [h, k] : windows)
            if (!now.contains(h)) out.push_back(numbers('-', {static_cast<i32>(h)}));
        windows = std::move(now);
        if (n != count) {
            count = n;
            out.push_back(numbers('n', {n}));
        }
        if (!shell && shell_shown()) {
            shell = true;
            out.push_back(numbers('h', {1}));
        }
        if (g_records && !records) {
            records = true;
            out.push_back(numbers('a', {1}));
        }
    }
};

// What each connection is told of its own part.
void look_at(Client& c, std::vector<std::string>& out) {
#ifdef __OHOS__
    if (!c.view && ready() && session_has(SLOT_CLIPBOARD)) {
        const u32 revision = clipboard_sequence();
        if (revision != c.clipboard_revision) {
            c.clipboard_revision = revision;
            out.push_back("C " + std::to_string(revision));
        }
    }
    if (!c.clipboard_reply.empty()) out.push_back(std::exchange(c.clipboard_reply, {}));
#endif
    if (!ready()) return;
#ifdef __OHOS__
    if (!c.view) {
        bool password;
        const u64 target = text_focus(password);
        if (target != c.ime_target || password != c.ime_password) {
            c.ime_target = target;
            c.ime_password = password;
            out.push_back("I " + std::to_string(target) + (password ? " 1" : " 0"));
        }
    }
#endif
    if (c.view) {
        Window* w = window(c.view);
        if (!w || !w->visible()) {
            if (!c.closed) out.push_back("e");
            c.closed = true;
            return;
        }
        const bool minimized = (w->style() & WS_MINIMIZE) != 0;
        if (minimized && !c.minimized) out.push_back("m");
        c.minimized = minimized;
    }
    Rect k, in;
    if (!caret_position(k, &in)) {
        const u8* frame = c.view ? c.frame : g_frame;
        if (!frame || !c.drawn.position(reinterpret_cast<const u32*>(frame + kFrameHeader), c.view ? c.frame_w : g_w, c.view ? c.frame_h : g_h, k, in)) k = in = Rect{};
    }
    if (std::memcmp(&k, &c.caret, sizeof k) != 0 || std::memcmp(&in, &c.caret_in, sizeof in) != 0) {
        c.caret = k;
        c.caret_in = in;
        out.push_back(numbers('i', {k.left, k.top, k.width(), k.height(), in.left, in.top, in.width(), in.height()}));
    }
    if (!session_has(SLOT_INPUT)) return;
    Input& now = input_state();
    if (now.touch && (now.touch != c.touch || now.touch_x != c.touch_x || now.touch_y != c.touch_y)) {
        c.touch = now.touch;
        c.touch_x = now.touch_x;
        c.touch_y = now.touch_y;
        out.push_back(numbers('g', {static_cast<i32>(c.touch), c.touch_x, c.touch_y}));
    }
    if (u32 shape = pointer_shape(); shape != c.shape) {
        c.shape = shape;
        out.push_back(numbers('q', {static_cast<i32>(shape)}));
    }
    if (const Rect r = cursor_clip(); std::memcmp(&r, &c.clip, sizeof r) != 0) {
        c.clip = r;
        out.push_back(numbers('k', {r.left, r.top, r.right, r.bottom}));
    }
    // The app takes the mouse from Android then, or gives it back, which ends a press: not while a button is down.
    if (const bool held = pointer_held(); held != c.mouse_held && !now.buttons) {
        c.mouse_held = held;
        out.push_back(numbers('m', {held}));
    }
    if (now.x != c.seen_x || now.y != c.seen_y || now.buttons != c.seen_buttons) {
        c.seen_x = now.x;
        c.seen_y = now.y;
        c.seen_buttons = now.buttons;
        out.push_back(numbers('c', {now.x, now.y, static_cast<i32>(now.buttons)}));
    }
    std::string asked;
    {
        std::lock_guard lk(g_clients_mu);
        std::swap(asked, c.pending);
    }
    if (asked.empty()) return;
    const u64 h = std::strtoull(asked.c_str(), nullptr, 10);
    std::vector<u32> px;
    i32 size = 0;
    if (Window* w = window(h))
        for (u64 icon : {w->icon, w->cls ? w->cls->icon : 0, w->icon_small, w->cls ? w->cls->icon_small : 0})
            if (icon && !size) size = icon_pixels(icon, px);
    if (!size) return;
    std::string line = numbers('o', {static_cast<i32>(h), size}) + " ";
    static const char kHex[] = "0123456789abcdef";
    for (u32 v : px)
        for (int sh = 28; sh >= 0; sh -= 4) line += kHex[v >> sh & 15];
    out.push_back(std::move(line));
}

bool send_memory(Client& c, int memory, std::string line);
bool send_frame(Client& c, int memory, i32 w, i32 h) {
    return send_memory(c, memory, numbers('f', {w, h, w * 4, static_cast<i32>(kFrameHeader)}) + "\n");
}

// Gives the screen and the views the sizes they are to have.
void arrange(std::vector<std::shared_ptr<Client>>& all) {
    static std::vector<std::shared_ptr<Client>> before;
    if (!ready()) {
        for (auto& c : all)  // nothing has drawn yet
            if (c->known && !c->view && c->fresh) {
                c->fresh = false;
                if (c->w > 0) own_screen(c->w, c->h, c->new_dpi.exchange(0));
                g_w = screen_w(), g_h = screen_h();
                send_frame(*c, kFrameFd, g_w, g_h);
            }
        return;
    }
    for (auto& c : before)  // a view that ended: its window is on the desktop again
        if (c->gone && c->view)
            if (Window* w = window(c->view);
                w && std::none_of(all.begin(), all.end(), [&](auto& o) { return o->view == c->view; }))
                set_view(w, 0, 0);
    before = all;
    i32 sw = 0, sh = 0;
    u32 dpi = 0;
    for (auto& c : all) {
        if (!c->known) continue;
        if (!c->view) {
            if (c->hidden || c->w <= 0) continue;
            if (u32 next = c->new_dpi.exchange(0)) dpi = next;
        } else if (Window* w = window(c->view)) {
            // One that cannot be sized may need more.
            const bool fixed = !(w->style() & (WS_THICKFRAME | WS_MINIMIZE));
            i32 vw = std::min(kScreenMost, std::max(c->w, fixed ? w->rect().width() : 0));
            i32 vh = std::min(kScreenMost, std::max(c->h, fixed ? w->rect().height() : 0));
            const i32 room_w = vw, room_h = vh;  // what it needs of the screen
            // Or it wanted a screen of another size, and draws for that.
            if (const Queue* q = display().mode_pid ? find_queue(w->tid) : nullptr; q && q->pid == display().mode_pid && c->w > 0)
                vw = screen_w(), vh = screen_h();
            if (vw <= 0 || vh <= 0) continue;
            if (vw != c->frame_w || vh != c->frame_h || !c->frame) {
                if (c->frame) munmap(c->frame, kFrameHeader + size_t(c->frame_w) * c->frame_h * 4);
                if (c->memory >= 0) ::close(c->memory);
                const size_t size = kFrameHeader + size_t(vw) * vh * 4;
                c->memory = static_cast<int>(syscall(SYS_memfd_create, "pocketnt-view", 1 /*MFD_CLOEXEC*/));
                c->frame = nullptr;
                c->frame_w = vw;
                c->frame_h = vh;
                if (c->memory < 0 || ftruncate(c->memory, static_cast<off_t>(size)) != 0) continue;
                void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, c->memory, 0);
                if (p == MAP_FAILED) continue;
                c->frame = static_cast<u8*>(p);
                c->fresh = true;
                set_view(w, vw, vh);
            } else if (!w->view_w) {
                set_view(w, vw, vh);
            }
            // All share one screen, which has room for what is seen. A program that is upright behind the desktop would
            // make that as high as it is wide.
            if (c->hidden) continue;
            sw = std::max(sw, room_w);
            sh = std::max(sh, room_h);
            continue;
        } else {
            continue;
        }
        sw = std::max(sw, c->w);
        sh = std::max(sh, c->h);
    }
    if (sw > 0 && sh > 0) own_screen(std::min(sw, kScreenMost), std::min(sh, kScreenMost), dpi);
    const bool other = g_w != screen_w() || g_h != screen_h();
    g_w = screen_w(), g_h = screen_h();
    for (auto& c : all) {
        if (!c->known) continue;
        // Nothing is composed for a desktop that nobody sees: what is in its memory still has the size from before. It
        // gets the frame when it is seen again, with all of it drawn anew.
        if (!c->view && c->hidden) {
            c->fresh |= other;
            continue;
        }
        if (!c->view && (c->fresh || other)) send_frame(*c, kFrameFd, g_w, g_h);
        if (c->view && c->fresh && c->frame) send_frame(*c, c->memory, c->frame_w, c->frame_h);
        if (c->fresh || (other && !c->view)) display().redraw_screen(g_w, g_h);
        c->fresh = false;
    }
}

pid_t run_program(const std::string& line, bool service = false);

#ifdef __OHOS__
// The app owns OHAudio. A desktop that accepts playback sends A once on
// connection. Give it the session rings only when a stream actually starts.
struct SoundProcess {
    sound::Shared* shared = nullptr;
    u64 last_send = 0, last_sweep = 0;

    bool playing() const { return shared && shared->alive; }

    void look(u64 now) {
        if (!shared) {
            void* p = mmap(nullptr, sound::kHeader, PROT_READ | PROT_WRITE, MAP_SHARED, kSoundFd, 0);
            if (p == MAP_FAILED) return;
            shared = static_cast<sound::Shared*>(p);
        }
        if (now - last_sweep >= 1000) {
            last_sweep = now;
            for (auto& s : shared->streams) {
                u32 pid = s.pid;
                if (pid && kill(static_cast<pid_t>(pid), 0) != 0 && errno == ESRCH && s.pid == pid) {
                    s.running = 0;
                    s.pid.compare_exchange_strong(pid, 0);
                }
            }
        }
        if (!shared->wanted || shared->alive || now - last_send < 500) return;
        last_send = now;
        for (auto& c : clients()) {
            if (c->playback && c->known && !c->view && send_memory(*c, kSoundFd, "A\n")) break;
        }
    }
};
#else
// The program that has Android's audio (driver/sound), next to the kernel under its own name or the
// one files need to be unpacked from an app. It runs while something plays or records.
struct SoundProcess {
    sound::Shared* shared = nullptr;
    pid_t pid = -1;
    u64 started = 0;

    bool playing() const { return pid > 0; }

    void look(u64 now) {
        if (!shared) {
            void* p = mmap(nullptr, sound::kHeader, PROT_READ | PROT_WRITE, MAP_SHARED, kSoundFd, 0);
            if (p == MAP_FAILED) return;
            shared = static_cast<sound::Shared*>(p);
        }
        if (pid > 0 && kill(pid, 0) != 0) {
            pid = -1;
            shared->alive = 0;
            shared->wanted = std::any_of(std::begin(shared->streams), std::end(shared->streams), [](auto& s) { return s.pid && s.running; });
        }
        if (!g_records)
            g_records = std::any_of(std::begin(shared->streams), std::end(shared->streams), [](auto& s) { return s.pid && s.running && s.recording; });
        if (pid > 0 || !shared->wanted || now - started < 500) return;
        started = now;
        char self[512];
        ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
        if (n <= 0) return;
        std::string dir(self, n);
        dir.resize(dir.rfind('/') + 1);
        std::string path;
        for (const char* name : {"pntsound", "libpntsound.so"})
            if (path.empty() && access((dir + name).c_str(), X_OK) == 0) path = dir + name;
        if (path.empty()) return;
        pid = fork();
        if (pid) return;
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        for (int s : {SIGCHLD, SIGPIPE}) signal(s, SIG_DFL);
        int fd = fcntl(kSoundFd, F_DUPFD, 200);
        dup2(fd, 3);
        close_from(4);
        execl(path.c_str(), "pntsound", nullptr);
        _exit(127);
    }
};
#endif

// How often the time that programs read goes on. Each time wakes the phone's processor: every 4 ms only while there is
// something to draw, as often as Windows does (64 times a second) while nothing happens, and less when nobody looks.
constexpr u32 kTimeBusy = 4000, kTimeIdle = 15625, kTimeUnseen = 62500;
std::atomic<u32> g_time_step{kTimeBusy};

bool signalled(const char16_t* event) {
    std::lock_guard lk(wait_mutex());
    ke::Guard g;
    ke::Cell* cell = ke::find_name(event);
    return cell && cell->state;
}

bool exists(const char16_t* object) {
    std::lock_guard lk(wait_mutex());
    ke::Guard g;
    return ke::find_name(object);
}

// The desktop's process is a program like others, and can crash; Windows starts it again, too. Not when it fails at once.
std::atomic<int> g_edge{0};  // what it was told last of the screen's round corners

struct ShellKeeper {
    u32 pid = 0;
    u64 since = 0;
    int left = 5;

    bool look(u64 now) {
        const u32 now_there = shell_pid();
        if (now_there && now_there != pid) {
            pid = now_there;
            since = now;
        }
        if (now_there && now - since > 60000) left = 5;
        if (!pid || now_there || process_alive(pid)) return false;
        pid = 0;
        return left-- > 0;
    }
};

i64 now_us() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return i64{t.tv_sec} * 1000000 + t.tv_nsec / 1000;
}

volatile sig_atomic_t g_told_to_end;  // SIGTERM came: the display of the session has ended (linux/desktop)

[[noreturn]] void compose_loop(bool write_file) {
    const char* path = write_file ? std::getenv("POCKETNT_SCREEN") : nullptr;
    auto* h = reinterpret_cast<FrameHeader*>(g_frame);
    u64 written = 0, last_reap = 0, last_drawn = 0;
    pid_t loader = -1, lsass = -1, logon = -1, present = -1;
    bool unwritten = false;
    Outside outside;
    ShellKeeper keeper;
    Client* desk = nullptr;
    u64 front = 0;
    Rect unseen;
    int shaking[4] = {};  // what it was told of the motors of game controllers
    int awake = -1;  // what the desktop's display was told of the screen
    SoundProcess sounds;
    ShmEvent* ev;
    {
        UserGuard g;
        ev = &display().ev;
    }
    for (;;) {
        const i64 began = now_us();
        u32 seen = ev->seq.load();
        Rect dirty;
        pnt_desktop::FrameDamage parts;
        std::vector<std::string> lines;
        std::vector<std::shared_ptr<Client>> all = clients();
        std::map<Client*, std::vector<std::string>> own;
        bool seen_by_nobody = false;
        DrawnCaret* drawn = nullptr;  // on the desktop
        {
            UserGuard g;
            arrange(all);
            if (u32 klid = std::exchange(display().keyboard_notice, 0u))
                lines.push_back(numbers('L', {static_cast<i32>(klid), display().only_keyboard}));
            if (g_waits && now_ms() >= g_waits) g_waits = 0, damage(Rect{0, 0, screen_w(), screen_h()});
            auto& direct = display().direct;
            if (direct.pending || now_ms() >= display().not_before) {
                std::swap(dirty, display().dirty);
                if (unseen.empty() && display().parts.count > 1) parts = display().parts;
                display().parts.count = 0;
            }
            dirty = intersect(dirty, Rect{0, 0, g_w, g_h});
            // Views first, then the screen: it is not composed while nobody looks.
            for (auto& c : all) {
                if (!c->known) continue;
                Rect part = c->view ? intersect(dirty, Rect{0, 0, c->frame_w, c->frame_h}) : dirty;
                if (c->view && c->frame && !part.empty()) {
                    g_to = {reinterpret_cast<u32*>(c->frame + kFrameHeader), c->frame_w, c->frame_h, c->view};
                    c->drawn.before(g_to.pixels, g_to.w, g_to.h, c->view, part);
                    compose(part);
                    if (c->drawn.after(g_to.pixels, g_to.w)) ev->notify_all();
                    own[c.get()].push_back(numbers('d', {part.left, part.top, part.width(), part.height()}));
                }
                look_at(*c, own[c.get()]);
                if (!c->view) {
                    if (c.get() != desk) outside = Outside{}, awake = -1;
                    desk = c.get();
                    drawn = &c->drawn;
                    seen_by_nobody = c->hidden;
                    outside.look(lines);
                    // The user brought a window up that has a view.
                    if (ready()) {
                        Queue* q = find_queue(foreground_thread());
                        Window* w = q && !display().front ? window(q->active) : nullptr;
                        while (w && !main_window(w) && w->owner()) w = w->owner()->top();
                        u64 v = w && main_window(w) ? w->hwnd : 0;
                        if (v != front) lines.push_back(numbers(w && w->view_w ? 'u' : 'w', {static_cast<i32>(v)}));
                        front = v;
                    }
                }
            }
            if (seen_by_nobody && !direct.pending && !display().reading) {
                unseen = unite(unseen, dirty);
                dirty = Rect{};
            } else {
                dirty = intersect(unite(dirty, unseen), Rect{0, 0, g_w, g_h});
                unseen = Rect{};
                display().reading = 0;
            }
            g_to = {reinterpret_cast<u32*>(g_frame + kFrameHeader), g_w, g_h, 0};
            if (!dirty.empty()) {
                if (ready()) {  // what is beside a maximized window goes with its last column
                    const Rect work = work_area();
                    if (dirty.left <= work.left + 1) dirty.left = 0;
                    if (dirty.right >= work.right - 1) dirty.right = g_w;
                    if (parts.count) parts = separate_damage(parts, dirty, work);
                } else parts.count = 0;
#ifdef __OHOS__
                // An accepted client began this epoch under USER. Setting
                // the low bit again is safe even if its producer has exited.
                direct.pending = false;
                __atomic_fetch_or(&h->damage.epoch, 1, __ATOMIC_ACQ_REL);
#endif
                if (drawn) drawn->before(g_to.pixels, g_w, g_h, 0, dirty);
                compose(dirty, &parts);
                if (drawn && drawn->after(g_to.pixels, g_w)) ev->notify_all();  // to be told of
            }
            direct.allowed = !path && drawn && !seen_by_nobody && ready() && !drawn->tracking();
            if (direct.allowed && !dirty.empty() && session_has(SLOT_INPUT)) direct.click = input_state().click;
        }
        for (auto& c : all)
            for (auto& l : own[c.get()]) say(*c, l);
        if (!dirty.empty()) {
#ifdef __OHOS__
            __atomic_store_n(&h->width, static_cast<u32>(g_w), __ATOMIC_RELAXED);
            __atomic_store_n(&h->height, static_cast<u32>(g_h), __ATOMIC_RELAXED);
            __atomic_store_n(&h->stride, static_cast<u32>(g_w * 4), __ATOMIC_RELAXED);
            const u64 sequence = h->frames.load(std::memory_order_relaxed) + 1;
            const auto slot = sequence % pnt_desktop::kHistoryFrames;
            auto& update = h->damage.updates[slot];
            pnt_desktop::store_parts(h->damage.parts[slot], parts);
            __atomic_store_n(&update.bounds.left, dirty.left, __ATOMIC_RELAXED);
            __atomic_store_n(&update.bounds.top, dirty.top, __ATOMIC_RELAXED);
            __atomic_store_n(&update.bounds.right, dirty.right, __ATOMIC_RELAXED);
            __atomic_store_n(&update.bounds.bottom, dirty.bottom, __ATOMIC_RELAXED);
            __atomic_store_n(&update.sequence, sequence, __ATOMIC_RELAXED);
            h->frames.store(sequence, std::memory_order_release);
            __atomic_fetch_add(&h->damage.epoch, 1, __ATOMIC_RELEASE);
#else
            h->width = static_cast<u32>(g_w);
            h->height = static_cast<u32>(g_h);
            h->stride = static_cast<u32>(g_w * 4);
            h->frames.fetch_add(1, std::memory_order_release);
#endif
            // Not to one that does not know the frame's size yet.
            for (auto& c : all)
                if (c->known && !c->view && !c->fresh) say(*c, numbers('d', {dirty.left, dirty.top, dirty.width(), dirty.height()}));
            unwritten = true;
        }
        if (const int needed = (power_required(now_ms()) & kDisplayRequired) != 0; desk && needed != awake) {
            lines.push_back(numbers('y', {needed}));
            awake = needed;
        }
        for (int i = 0; i < 4; ++i) {
            u8 strong = 0, weak = 0;
            pad_motors(i, strong, weak);
            if (shaking[i] == (strong | weak << 8)) continue;
            shaking[i] = strong | weak << 8;
            lines.push_back(numbers('j', {i, strong, weak}));
        }
        for (auto& l : lines) say(l);
        if (display().said) {
            say(std::string("s ") + display().message);
            display().said = 0;
        }
        if (u32 how = display().ending) {
            say(numbers('x', {how == 2}));
            if (path) write_bmp(path);
            ke::kill_all();
            _exit(0);
        }
        if (g_told_to_end) {  // from outside: at once, with all programs
            ke::kill_all();
            _exit(0);
        }
        u64 t = now_ms();
        if (path && unwritten && t - written >= 200) {
            write_bmp(path);
            written = now_ms();
            unwritten = false;
        }
        if (!dirty.empty()) last_drawn = t;
        const bool asleep = !all.empty() && std::all_of(all.begin(), all.end(), [](auto& c) { return c->hidden.load(); }) && !sounds.playing() &&
                            display().services == 3 && t - last_drawn >= 2000;
        g_time_step = asleep ? kTimeUnseen : t - last_drawn < 2000 ? kTimeBusy : kTimeIdle;
        if (t - last_reap >= (asleep ? 2000 : 500)) {
            last_reap = t;
            ke::reap_dead();
            power_reap();
            bool again = false;
            if (ready()) {
                UserGuard g;
                for (u32 pid : gui_processes())
                    if (!process_alive(pid)) {
                        logf("[session] process %u died", pid);
                        process_gone(pid);
                    }
                again = keeper.look(t);
            }
            if (again) {
                logf("[session] the desktop ended, starting it again");
                run_program(g_edge ? "r\tpntshell.exe\tedge\t" + std::to_string(g_edge) : "r\tpntshell.exe");
            }
        }
        if (display().services == 1) {
            display().services = 2;
            lsass = run_program("r\t--no-console\t--system\tlsass.exe", true);
        } else if (display().services == 2) {
            if (!host_process_alive(lsass)) {  // it has made its databases (nt/accounts.cpp), or cannot run
                ke::reap_dead();
                if (display().accounts.exchange(0) != kAccountsMaking) display().accounts = kAccountsReady;
                else lsass = run_program("r\t--no-console\t--system\tlsass.exe", true);
                if (display().accounts == kAccountsReady) display().services = 3;
            } else if (display().accounts != kAccountsMaking && signalled(u"\\SAM_SERVICE_STARTED")) {
                display().services = 3;
                logon = run_program("r\t--no-console\t--system\tpntshell.exe\tlogon", true);
                run_program("r\t--no-console\t--system\tservices.exe", true);
                // Our desktop asks for this service as it comes up, and sleeps for half a second if it does not run by then. It cannot start
                // it in time itself: programs are held back until the automatic services run (nt/sync.cpp).
                if (exists(u"\\Sessions\\1\\BaseNamedObjects\\PocketNT.Shell")) run_program("r\t--no-console\t--system\tsc.exe\tstart\tAppinfo", true);
            }
        }
        sounds.look(t);
        // Its process ends at once if the services it calls are not there yet.
        if (display().event_log == 1 && display().services == 3 && signalled(u"\\BaseNamedObjects\\SC_AutoStartComplete")) {
            display().event_log = 2;
            run_program("r\t--no-console\t--system\tsc.exe\tstart\tEventLog", true);
        }
        if (display().workstation == 1 && display().services == 3 && signalled(u"\\BaseNamedObjects\\SC_AutoStartComplete")) {
            display().workstation = 2;
            StartupSpan launch("workstation-launch", startup_services_enabled(), "sc.exe");
            launch.child(run_program("r\t--no-console\t--system\tsc.exe\tstart\tLanmanWorkstation", true));
        }
        if (display().triggers_pending && display().services == 3 && signalled(u"\\BaseNamedObjects\\SC_AutoStartComplete")) {
            svector<sstring> pending;
            {
                UserGuard lock;
                pending.swap(display().service_requests);
                display().triggers_pending = false;
            }
            // Launch outside the shared USER lock. RPC waits for the interface to appear.
            for (const auto& name : pending)
                run_program("r\t--no-console\t--system\tsc.exe\tstart\t" + narrow(str(name)), true);
        }
        if (logon > 0 && !host_process_alive(logon)) {
            logon = -1;
            display().accounts = kAccountsReady;
        }
        // Keep service startup and the client DLL loader independent. A
        // service may wait for logon, and a client can itself be a service.
        if (present > 0 && !host_process_alive(present)) present = -1;
        if (present <= 0 && display().accounts == kAccountsReady && display().user_manager_pending.exchange(false)) {
            present = run_program("r\t--no-console\t--system\tpntshell.exe\tpresent", true);
            if (present <= 0) logf("[session] could not start the User Manager notification");
        }
        if (display().theme == 1) {
            display().theme = 2;
            setenv("POCKETNT_THEME_LOADER", "1", 1);
            loader = run_program("r\t--no-console\trundll32.exe\tUXInit.dll,ThemesOnEarlyCreateSession", true);
            unsetenv("POCKETNT_THEME_LOADER");
        } else if (display().theme == 2 && !host_process_alive(loader)) {
            display().theme = 3;
        }
        // At most about 120 frames a second. What composing took is part of the time, but programs always get a moment to draw.
        if (!dirty.empty()) ::usleep(static_cast<useconds_t>(std::clamp<i64>(8000 - (now_us() - began), 1000, 8000)));
        ev->wait(seen, display().theme == 2 || display().services == 2 || logon > 0 || present > 0 || display().triggers_pending ? 10 : unwritten && path ? 50 : asleep ? 1000 : 250);
    }
}

// ---- input --------------------------------------------------------------------------------

// service: one that does not keep the session alive.
pid_t run_program(const std::string& line, bool service) {
    std::vector<std::string> args = {"pocketnt"};
    args.insert(args.end(), g_args.begin(), g_args.end());
    for (size_t at = line.find('\t'); at != std::string::npos;) {
        size_t next = line.find('\t', at + 1);
        args.push_back(line.substr(at + 1, next == std::string::npos ? next : next - at - 1));
        at = next;
    }
    if (args.size() == g_args.size() + 1) return -1;
#ifdef __OHOS__
    return spawn_program(args, service);
#else
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    pid_t pid = fork();
    if (pid) return pid;
    for (int s : {SIGCHLD, SIGPIPE}) signal(s, SIG_DFL);
    int null = ::open("/dev/null", O_RDONLY);
    dup2(null, 0);
    if (service) {
        ::close(kLivenessFd);
        prctl(PR_SET_PDEATHSIG, SIGKILL);  // the host normally ends the services; this is for when it cannot
    }
    execv("/proc/self/exe", argv.data());
    _exit(127);
#endif
}

#ifdef __OHOS__
constexpr size_t kClipboardPayloadLimit = 64 * 1024;

// P id reads text, P id text pastes, and S id revision text replaces the clipboard if it has not changed.
void clipboard_request(Client& client, const std::string& line) {
    unsigned id = 0;
    unsigned expected = 0;
    int end = 0;
    const bool set_only = line[0] == 'S';
    if (set_only ? std::sscanf(line.c_str(), "S %u %u%n", &id, &expected, &end) != 2 :
                   std::sscanf(line.c_str(), "P %u%n", &id, &end) != 1) return;
    if (!id || (set_only && size_t(end) >= line.size())) return;
    const bool has_text = size_t(end) < line.size();
    if (has_text && line[end] != ' ') return;

    UserGuard lock;
    if (client.view) return;
    std::string result;
    const u32 revision = session_has(SLOT_CLIPBOARD) ? clipboard_sequence() : 0;
    if (!ready()) result = "unavailable";
    else if (set_only && revision != expected) result = "changed";
    else if (clipboard_busy()) result = "busy";
    else if (has_text) {
        const auto text = std::string_view(line).substr(end + 1);
        if (text.empty() || text.find('\0') != std::string_view::npos) result = "no-text";
        else if (text.size() > kClipboardPayloadLimit) result = "too-large";
        else if (set_only) {
            clipboard_set_text(clipboard_unescape(text));
            result = "set " + std::to_string(clipboard_sequence());
        } else if (paste_clipboard_text(clipboard_unescape(text))) {
            result = "pasted " + std::to_string(clipboard_sequence());
        } else {
            result = "no-target";
        }
    } else {
        std::u16string text;
        if (clipboard_text(text, kClipboardPayloadLimit * 2 + 2) && !text.empty()) {
            result = escape(text);
            result = result.size() > kClipboardPayloadLimit ? "too-large" : "text " + result;
        } else {
            result = "no-text";
        }
    }
    client.clipboard_reply = "P " + std::to_string(id) + ' ' + result;
    display().ev.notify_all();
}
#endif

void take_line(const std::string& line, Client* from = nullptr) {
    if (line.empty()) return;
#ifdef __OHOS__
    if (from && line == "A") {
        from->playback = true;
        display().ev.notify_all();
        return;
    }
    if (from && (line.starts_with("P ") || line.starts_with("S "))) {
        clipboard_request(*from, line);
        return;
    }
#endif
    if (line[0] == 'r') {
        int edge = 0;
        if (std::sscanf(line.c_str(), "r\tpntshell.exe\tedge\t%d", &edge) == 1) g_edge = edge;
        run_program(line);
        return;
    }
    if (line[0] == 'z' || line[0] == 'v') {
        unsigned long long hwnd = 0;
        i32 w = 0, h = 0;
        unsigned dpi = 0;
        if (line[0] == 'z') {
            if (std::sscanf(line.c_str(), "z %d %d %u", &w, &h, &dpi) < 2) return;
            if (dpi < 96 || dpi > 480) dpi = 0;
        } else if (!from || std::sscanf(line.c_str(), "v %llu %d %d", &hwnd, &w, &h) != 3) return;
        if (!from) {  // for tests
            UserGuard g;
            if (w >= 200 && h >= 200) own_screen(std::min(w, kScreenMost), std::min(h, kScreenMost), dpi);
            g_w = screen_w(), g_h = screen_h();
            return;
        }
        {
            std::lock_guard lk(g_clients_mu);
            from->hidden = w <= 0 || h <= 0;
            if (!from->hidden) {
                from->w = std::clamp(w, 200, kScreenMost);
                from->h = std::clamp(h, 200, kScreenMost);
                if (dpi) from->new_dpi = dpi;
            }
            from->view = hwnd;
            if (!from->known) from->known = from->fresh = true;
        }
        display().ev.notify_all();
        return;
    }
    if (line[0] == 'j') return input_line(line);  // a controller is there before the desktop is
    if (line[0] == 'N') {
        std::thread([network = std::strtoull(line.c_str() + 1, nullptr, 10)] { network_changed(network); }).detach();  // it waits for a service
        return;
    }
    if (line[0] == 'B') {
        unsigned state;
        if (std::sscanf(line.c_str(), "B %u", &state) == 1 && state < 0x8000 && (state & 255) <= 100)
            power_changed(state);
        return;
    }
    if (from && line[0] == 'o') {
        std::lock_guard lk(g_clients_mu);
        from->pending = line.substr(1);
        display().ev.notify_all();
        return;
    }
    if (!ready()) {
        if (line[0] == 'p' || line[0] == 'I') {
            std::lock_guard lk(g_held_mu);
            g_held_clip = line;
        }
        return;
    }
    std::string held;
    {
        std::lock_guard lk(g_held_mu);
        std::swap(held, g_held_clip);
    }
    if (!held.empty() && line[0] != 'p' && line[0] != 'I') input_line(held);
    if (line[0] == 'x') {
        UserGuard g;
        if (Window* w = window(std::strtoull(line.c_str() + 1, nullptr, 10))) post_message(w, 0x112 /*WM_SYSCOMMAND*/, 0xF060 /*SC_CLOSE*/, 0);
        return;
    }
    // The input goes where the user is.
    if (from && std::strchr("fkctmwh", line[0])) {
        UserGuard g;
        if (line[0] == 'f') {
            if (Window* w = window(from->view); w && (w->style() & WS_MINIMIZE)) fit_later(w);
            bring_to_front(from->view);
        } else if (display().front != from->view) {
            unsigned buttons = 0;
            if (line[0] == 'm' && std::sscanf(line.c_str(), "m %*d %*d %u", &buttons) == 1 && !buttons) return;  // a mouse that only passes
            bring_to_front(from->view);
        }
    }
    if (line[0] != 'f') input_line(line);
}

void follow_input_file(std::string p) {
    off_t pos = 0;  // for a plain file: what has been read; it is followed as it grows
    for (;;) {
        int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            ::usleep(200000);
            continue;
        }
        struct stat st {};
        bool plain = ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode);
        if (plain) ::lseek(fd, pos, SEEK_SET);
        std::string line;
        char buf[512];
        ssize_t n;
        while ((n = ::read(fd, buf, sizeof buf)) > 0)
            for (ssize_t i = 0; i < n; ++i) {
                if (plain) ++pos;
                if (buf[i] == '\n') {
                    take_line(line);
                    line.clear();
                } else {
                    line.push_back(buf[i]);
                }
            }
        ::close(fd);
        if (!line.empty()) {
            if (plain) pos -= static_cast<off_t>(line.size());  // its end is still to come
            else take_line(line);
        }
        ::usleep(30000);
    }
}

bool send_memory(Client& c, int memory, std::string s) {
    iovec io{s.data(), s.size()};
    char ctl[CMSG_SPACE(sizeof(int))] = {};
    msghdr m{};
    m.msg_iov = &io;
    m.msg_iovlen = 1;
    m.msg_control = ctl;
    m.msg_controllen = sizeof ctl;
    cmsghdr* k = CMSG_FIRSTHDR(&m);
    k->cmsg_level = SOL_SOCKET;
    k->cmsg_type = SCM_RIGHTS;
    k->cmsg_len = CMSG_LEN(sizeof(int));
    std::memcpy(CMSG_DATA(k), &memory, sizeof memory);
    return ::sendmsg(c.fd, &m, MSG_NOSIGNAL) == static_cast<ssize_t>(s.size());
}

void serve(std::shared_ptr<Client> c) {
    std::string line;
    char buf[4096];
    ssize_t k;
    while ((k = ::recv(c->fd, buf, sizeof buf, 0)) > 0)
        for (ssize_t i = 0; i < k; ++i) {
            if (buf[i] == '\n') {
                take_line(line, c.get());
                line.clear();
            } else {
#ifdef __OHOS__
                if (line.size() > kClipboardPayloadLimit + 4096) {
                    ::shutdown(c->fd, SHUT_RDWR);
                    break;
                }
#endif
                line.push_back(buf[i]);
            }
        }
    {
        std::lock_guard lk(g_clients_mu);
        c->gone = true;
    }
    display().ev.notify_all();
}

void accept_all(int listener) {
    for (;;) {
        int fd = ::accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
        if (fd < 0) {
            ::usleep(100000);
            continue;
        }
        ucred who{};
        socklen_t n = sizeof who;
        if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &who, &n) != 0 || who.uid != getuid()) {
            ::close(fd);
            continue;
        }
        auto c = std::make_shared<Client>();
        c->fd = fd;
        {
            std::lock_guard lk(g_clients_mu);
            g_clients.push_back(c);
        }
        std::thread(serve, c).detach();
    }
}

}  // namespace

// POCKETNT_SHARED: a folder whose files the computer around this Linux has in its memory as well (macos/).
int frame_memory() {
    const char* folder = std::getenv("POCKETNT_SHARED");
    if (!folder || !*folder) return static_cast<int>(syscall(SYS_memfd_create, "pocketnt-frame", 0));
    const std::string path = std::string(folder) + "/frame." + std::to_string(getpid());
    return ::open(path.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
}

bool want_services() {
    if (fcntl(kLivenessFd, F_GETFD) < 0) return false;
    u32 none = 0;
    if (display().services.compare_exchange_strong(none, 1)) display().ev.notify_all();
    return true;
}

void want_workstation() {
    u32 none = 0;
    if (display().workstation.compare_exchange_strong(none, 1)) display().ev.notify_all();
}

void want_service(const std::u16string& name) {
    // A service name is a single argument in the host's tab-separated command.
    if (name.empty() || name.size() > 256 || name.find_first_of(u"\\/\t\r\n") != name.npos || name.find(u'\0') != name.npos) return;
    UserGuard lock;
    auto& pending = display().service_requests;
    auto service = sstr(name);
    if (std::find(pending.begin(), pending.end(), service) != pending.end()) return;
    pending.push_back(std::move(service));
    display().triggers_pending = true;
    display().ev.notify_all();
}

void user_manager_started() {
    display().user_manager_pending = true;
    display().ev.notify_all();
}

void want_event_log() {
    u32 none = 0;
    if (display().event_log.compare_exchange_strong(none, 1)) display().ev.notify_all();
}

bool tell_display(const std::string& text) {
    if (text.size() >= sizeof display().message) return false;
    for (int tries = 0; display().said; ++tries) {
        if (tries > 200) return false;
        ::usleep(5000);
    }
    UserGuard g;
    if (display().said) return false;
    std::memcpy(display().message, text.c_str(), text.size() + 1);
    display().said = 1;
    display().ev.notify_all();
    return true;
}

void end_session(bool restart) {
    display().ending = restart ? 2 : 1;
    display().ev.notify_all();
}

bool theme_loader() { return std::getenv("POCKETNT_THEME_LOADER") != nullptr; }

void want_theme() {
    if (fcntl(kLivenessFd, F_GETFD) < 0) return;  // the loader itself, or a service
    for (auto* f : {u"\\SystemRoot\\System32\\UXInit.dll", u"\\SystemRoot\\System32\\rundll32.exe",
                    u"\\SystemRoot\\Resources\\Themes\\aero\\aero.msstyles"}) {
        ResolvedPath rp;
        if (!nt_success(resolve_nt_path(f, rp)) || !rp.exists) return;
    }
    u32 none = 0;
    if (display().theme.compare_exchange_strong(none, 1)) display().ev.notify_all();
    u64 until = now_ms() + 15000;
    while (display().theme != 3 && now_ms() < until) ::usleep(4000);
}

void host_main(int liveness, int liveness_write, int w, int h, const std::string& socket,
               const std::vector<std::string>& kernel_args) {
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_IGN);  // started programs are reaped automatically
    signal(SIGINT, SIG_IGN);
    trap_report_init();
    g_w = w;
    g_h = h;
    g_args = kernel_args;
    g_frame = static_cast<u8*>(mmap(nullptr, kFrameSize, PROT_READ | PROT_WRITE, MAP_SHARED, kFrameFd, 0));
    if (g_frame == MAP_FAILED) fatal("cannot map the frame: %s", strerror(errno));
    auto* fh = reinterpret_cast<FrameHeader*>(g_frame);
    fh->magic = 0x46544E50;  // 'PNTF'
    fh->width = static_cast<u32>(w);
    fh->height = static_cast<u32>(h);
    fh->stride = static_cast<u32>(w * 4);
#ifdef __OHOS__
    fh->damage = {};
    fh->damage.magic = pnt_desktop::kDamageMagic;
    fh->damage.reserved = pnt_desktop::kRegionsMagic;
#endif
    std::thread([] { keep_time(g_time_step); }).detach();
    if (!socket.empty()) {
        // Programs inherit the write end of the liveness pipe; this host stays for the display.
        if (liveness_write != kLivenessFd) {
            dup2(liveness_write, kLivenessFd);
            ::close(liveness_write);
        }
        fcntl(liveness, F_SETFD, FD_CLOEXEC);
        int s = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        std::strncpy(a.sun_path + 1, socket.c_str(), sizeof a.sun_path - 2);
        socklen_t len = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + std::min(socket.size(), sizeof a.sun_path - 2));
        if (s < 0 || ::bind(s, reinterpret_cast<sockaddr*>(&a), len) != 0 || ::listen(s, 4) != 0)
            fatal("session socket %s: %s", socket.c_str(), strerror(errno));
        std::thread(accept_all, s).detach();
        static ShmEvent* ev;
        ev = &display().ev;
        signal(SIGTERM, [](int) { g_told_to_end = true, ev->notify_all(); });
        compose_loop(false);
    }
    if (const char* in = std::getenv("POCKETNT_INPUT")) std::thread(follow_input_file, std::string(in)).detach();
    std::thread([liveness, launcher = getppid()] {
        char b;
        while (::read(liveness, &b, 1) < 0 && errno == EINTR) {}
        // The first program and all it started are gone. What the services started for the user
        // stays as long as it shows a window, and has a while to come up with one.
        for (u64 until = now_ms() + 10000; now_ms() < until; ::usleep(100000)) {
            std::vector<u32> left = ke::user_programs();
            if (left.empty() || getppid() != launcher) break;
            UserGuard g;
            for (Window* w = desktop()->first_child(); w; w = w->next())
                if (w->visible() && std::find(left.begin(), left.end(), w->pid) != left.end()) until = now_ms() + 10000;
        }
        ke::kill_all();  // the services
        _exit(0);
    }).detach();
    compose_loop(true);
}

}  // namespace pn::win32k
