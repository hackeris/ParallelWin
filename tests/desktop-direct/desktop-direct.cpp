// Linux stand-ins supply window state and a shared framebuffer. Both sides
// execute the prepared win32k pixel paths. Only the direct path is toggled.
#include "desktop_damage.hpp"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace fixture {
using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using i32 = int32_t;
using u64 = uint64_t;
using i64 = int64_t;

// The producer can exit in the middle of reading rows of a guest DIB.
int until_exit = 0;
template <class T> T *gp(u64 p) {
    if (until_exit && !--until_exit) _exit(29);
    return reinterpret_cast<T *>(p);
}
struct Window;
struct Dc;
#define __OHOS__ 1
#include "types.inc"
void Bitmap::attach_window_pixels() { std::abort(); }
using Rects = std::vector<Rect>;
struct Dc {
    i32 org_x, org_y, top_x, top_y;
    u64 hwnd;
    Bitmap *surface;
    Rects clips;
};
constexpr u32 WS_CAPTION = 0xc00000, WS_MINIMIZE = 0x20000000, WS_MAXIMIZE = 0x01000000;
struct Window {
    Rect box, area;
    u64 hwnd = 1, blank_until = 1;
    u32 *surf = nullptr;
    i32 surf_w = 0, surf_h = 0, view_w = 0;
    u32 flags = WS_CAPTION, layered = 0, alpha = 255, colorkey = 0;
    bool nc_active = false, shown = true, dead = false, destroying = false, own_picture = false, overlays = false,
         glass = false, has_shape = false, server_proc = false, rtl = false;
    Rects shape;
    Window *child = nullptr;
    Window *sibling = nullptr;
    Window *first_child() { return child; }
    Window *next() { return sibling; }
    Window *top() { return this; }
    bool visible() const { return shown; }
    bool top_level() const { return true; }
    Rect rect() const { return box; }
    Rect client() const { return area; }
    u32 style() const { return flags; }
    u32 exstyle() const { return 0; }
} desk, app, popup;
Window *desktop() { return &desk; }
Window *window(u64 id) { return id == app.hwnd ? &app : nullptr; }
bool mirrored(Window *w) { return w->rtl; }
struct Display {
    DirectClient direct;
    int w, h, views, front, reading;
    u64 not_before, background;
    Rect dirty;
};
Display *shared;
Display &display() { return *shared; }
int kFrameFd, dpi;
u8 *g_frame;
struct {
    int w, h, view;
    u32 *pixels;
} g_to;
Rect work, caret;
bool fail_map = false, locked = true;
int screen_w() { return display().w; }
int dp(int px) { return (px * dpi + 48) / 96; }
int frame_width(Window *) { return dp(8); }
Rect work_area() { return work; }
bool user_lock_held() { return locked; }
bool ready() { return true; }
int view_of(Window *w) { return w->view_w; }
u64 now_ms() { return 1000; }
u32 *frame_pixels() { return g_to.pixels; }
struct Input {
    u64 click;
} input;
Input &input_state() { return input; }
constexpr int SLOT_INPUT = 0, SLOT_CARET = 1;
bool session_has(int slot) { return slot == SLOT_INPUT || !caret.empty(); }
bool caret_position(Rect &r) {
    r = caret;
    return !r.empty();
}
void draw_caret(u32 *px, int w, int, const Rect &dirty) {
    const Rect v = intersect(caret, dirty);
    for (int y = v.top; y < v.bottom; ++y)
        for (int x = v.left; x < v.right; ++x) px[y * w + x] ^= 0xffffff;
}
void touched(Dc &dc, const Rect &r) { display().dirty = unite(display().dirty, offset(r, dc.top_x, dc.top_y)); }
void lay_over(Window *, const Rect &) {}
void show_glass(Window *, const Rect &) {}
bool awaits_picture(Window *) { return false; }
#define mmap(...) (fail_map ? MAP_FAILED : mmap(__VA_ARGS__))
#include "screen.inc"
#undef mmap
#undef __OHOS__

constexpr int W = 430, H = 332, count = W * H;
u32 *backing;
u32 image[count], obscurer[count];
FrameHeader &header() { return *reinterpret_cast<FrameHeader *>(g_frame); }

struct Scene {
    Bitmap dst, src;
    Rect to, from;
    Dc dc{};
    Scene(bool enabled, bool full = false) {
        auto &d = display();
        d = {};
        d.w = W;
        d.h = H;
        d.direct.allowed = enabled;
        input = {1};
        d.direct.click = input.click;
        caret = {};
        work = {0, 0, W, H};
        locked = true;
        g_to = {W, H, 0, reinterpret_cast<u32 *>(g_frame + kFrameHeader)};
        header().width = W;
        header().height = H;
        header().stride = W * 4;
        header().damage.epoch = 0;
        std::fill_n(frame_pixels(), count, 0x33445566u);
        std::fill_n(backing, count, 0xddee8044u);
        app = {};
        popup = {};
        desk.child = &popup;
        popup.sibling = &app;
        popup.shown = false;
        popup.hwnd = 2;
        popup.box = popup.area = {171, 90, 271, 190};
        popup.surf = obscurer;
        popup.surf_w = popup.surf_h = 100;
        app.flags = full ? 0 : WS_CAPTION;
        app.box = full ? work : Rect{34, 24, 396, 297};
        app.area = full ? work : Rect{38, 56, 392, 293};
        dst.width = app.surf_w = app.box.width();
        dst.height = app.surf_h = app.box.height();
        dst.external = app.surf = backing;
        dst.direct = &d.direct.window_pixels;
        const auto local = offset(app.area, -app.box.left, -app.box.top);
        dc = {local.left, local.top, app.box.left, app.box.top, app.hwnd, &dst, {local}};
        to = {0, 0, app.area.width(), app.area.height()};
        from = full ? to : offset(to, 3, 2);
        src.width = from.right;
        src.height = from.bottom;
        src.dib_stride = (src.width + (full ? 0 : 7)) * 4;
        src.dib_bits = reinterpret_cast<u64>(image);
    }
    void paint(bool rgba) { put_frame(dc, to, src, from, rgba); }
    void publish() {
        auto &d = display();
        Rect dirty = d.dirty;
        d.dirty = {};
        d.direct.pending = false;
        header().damage.epoch |= 1;
        compose(dirty);
        ++header().damage.epoch;
    }
};

enum Case {
    Regular,
    Full,
    Clip,
    Stretch,
    Mirrored,
    Occluded,
    Glass,
    Overlay,
    Shape,
    Layered,
    Reading,
    Deferred,
    Odd,
    WrongSize,
    Caret,
    Click,
    MaximizedMargin,
    OtherView,
    NoLock,
    BottomUp,
    Pending,
    Move,
    Resize,
    Screen,
    NewCover,
    NewCaret,
    NewClick,
    NewLayer,
    Hidden,
    Destroy,
    Repaint,
    ReadWrite,
    Last
};

unsigned frames = 0, accepted = 0;
void compare(Case which, bool rgba, bool enabled) {
    static u32 reference[3][count], window_copy[count];
    Scene scene(enabled, which == Full);
    auto &d = display();
    Rect cursor{130, 128, 132, 160};
    switch (which) {
    case OtherView: d.views = 1; break;
    case NoLock: locked = false; break;
    case BottomUp: scene.src.bottom_up = true; break;
    case Clip: scene.dc.clips.front().left += 2; break;
    case Stretch: scene.from.right -= 11; break;
    case Mirrored: app.rtl = true; break;
    case Occluded: popup.shown = true; break;
    case Glass: app.glass = true; break;
    case Overlay: app.overlays = true; break;
    case Shape:
        app.has_shape = true;
        app.shape = {{0, 21, 172, 222}};
        break;
    case Layered:
        app.layered = 10;
        app.alpha = 190;
        break;
    case Reading: d.reading = 1; break;
    case Deferred: d.not_before = 1200; break;
    case WrongSize: ++header().width; break;
    case Click: ++input.click; break;
    case Caret: caret = cursor; break;
    case MaximizedMargin:
        app.flags |= WS_MAXIMIZE;
        work = {39, 0, 390, H};
        break;
    default: break;
    }
    for (unsigned f = 0; f < 3; ++f) {
        for (unsigned j = 0; j < count; ++j) image[j] = 0xb301461au + f * 0x87213u + j * 0x22459183u;
        if (which == Pending) d.dirty = {1, 1, 5, 5};
        if (which == Odd) header().damage.epoch |= 1;
        scene.paint(rgba);
        const bool direct = enabled && (which <= Full || which >= Move);
        assert(d.direct.pending == direct);
        if (direct) {
            assert(header().damage.epoch & 1);
            ++accepted;
        }
        // USER state can change after writing but before composing.
        if (f == 2) {
            switch (which) {
            case Move:
                app.area = offset(app.area, 13, 7);
                app.box = offset(app.box, 13, 7);
                break;
            case Resize: app.area.right -= 23; break;
            case Screen:
                d.w = g_to.w = W - 12;
                d.h = g_to.h = H - 12;
                break;
            case NewCover: popup.shown = true; break;
            case NewClick: ++input.click; break;
            case NewCaret: caret = cursor; break;
            case NewLayer:
                app.layered = 10;
                app.alpha = 170;
                break;
            case Hidden: app.shown = false; break;
            case Destroy: app.destroying = true; break;
            case Repaint:
                scene.dc.clips.front().right -= 25;
                scene.paint(!rgba);
                break;
            case ReadWrite: scene.dst.row(71)[126] ^= 0x12abc034; break;
            default: break;
            }
            d.dirty = {0, 0, d.w, d.h};
        }
        scene.publish();
        if (!enabled)
            std::copy_n(frame_pixels(), count, reference[f]);
        else {
            ++frames;
            assert(std::equal(frame_pixels(), frame_pixels() + count, reference[f]));
        }
    }
    const auto *bits = scene.dst.bits();
    assert(!d.direct.window_pixels);
    if (!enabled)
        std::copy_n(bits, count, window_copy);
    else
        assert(std::equal(bits, bits + count, window_copy));
}

void check_exit(pid_t child, int expected = 0) {
    int status;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == expected);
}
enum Failure { None, NoWriterMap, NoReaderMap, ProducerExit };
void cross_process(bool full, bool rgba, Failure failure) {
    const bool interrupted = failure == ProducerExit;
    Scene scene(true, full);
    for (unsigned j = 0; j < count; ++j) image[j] = j * 0x17202261u + 0x14020053u;
    scene.paint(!rgba);
    scene.publish();
    assert(display().direct.window_pixels == backing);
    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        assert(!munmap(g_frame, kFrameSize));
        g_frame = nullptr;
        fail_map = failure == NoWriterMap;
        if (interrupted) until_exit = 7;
        scene.paint(rgba);
        _exit(0);
    }
    check_exit(child, interrupted ? 29 : 0);
    const bool direct = failure != NoWriterMap;
    assert(display().direct.pending == direct && (header().damage.epoch & 1) == direct);
    assert((display().direct.window_pixels == backing) == (direct && !interrupted));
    scene.publish();
    assert(!(header().damage.epoch & 1));
    if (interrupted) {
        for (int y : {app.area.top + 1, 100})
            assert(frame_pixels()[y * W + 124] == backing[(y - app.box.top) * app.surf_w + 124 - app.box.left]);
        scene.paint(rgba);
        scene.publish();
    }
    child = fork();
    assert(child >= 0);
    if (!child) {
        assert(!munmap(g_frame, kFrameSize));
        g_frame = nullptr;
        fail_map = failure == NoReaderMap;
        const auto &dc = scene.dc;
        for (int y = 0; y < scene.to.height(); ++y) {
            const auto *row = scene.dst.row(y + dc.org_y) + dc.org_x;
            const auto *pixels = scene.src.row(y + scene.from.top) + scene.from.left;
            for (int x = 0; x < scene.to.width(); ++x) {
                const u32 c = pixels[x];
                const u32 v = rgba ? (c & 0xff00ff00u) | (c & 0xff) << 16 | (c >> 16 & 0xff) : c;
                if (row[x] != v) _exit(8);
            }
        }
        _exit(0);
    }
    check_exit(child);
    assert(!display().direct.window_pixels);
}
} // namespace fixture

int main() {
    using namespace fixture;
    kFrameFd = memfd_create("desktop-direct", MFD_CLOEXEC);
    assert(kFrameFd >= 0 && !ftruncate(kFrameFd, kFrameSize));
    g_frame = static_cast<u8 *>(mmap(nullptr, kFrameSize, PROT_READ | PROT_WRITE, MAP_SHARED, kFrameFd, 0));
    auto allocate = [](size_t size) {
        auto *p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        assert(p != MAP_FAILED);
        return p;
    };
    assert(g_frame != MAP_FAILED);
    shared = new (allocate(sizeof(Display))) Display{};
    backing = static_cast<u32 *>(allocate(count * 4));
    for (int density : {96, 156, 288}) {
        dpi = density;
        for (bool rgba : {false, true})
            for (int i = 0; i < Last; ++i) {
                compare(Case(i), rgba, false);
                compare(Case(i), rgba, true);
            }
    }
    unsigned transfers = 0;
    for (bool rgba : {false, true})
        for (bool full : {false, true})
            for (auto failure : {None, NoWriterMap, NoReaderMap, ProducerExit}) {
                // Tightly packed full-screen BGRA is copied in a single operation.
                if (full && !rgba && failure == ProducerExit) continue;
                cross_process(full, rgba, failure);
                ++transfers;
            }
    assert(!munmap(shared, sizeof(Display)) && !munmap(backing, count * 4));
    assert(!munmap(g_frame, kFrameSize) && !close(kFrameFd));
    std::printf("DESKTOP_DIRECT_OK frames=%u direct=%u pixels=%u cross_process=%u\n", frames, accepted, frames * count,
                transfers);
}
