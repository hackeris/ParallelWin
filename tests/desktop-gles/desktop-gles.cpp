// Exercise the event-loop glue and the real GLSL program in the same process.
// No connected device is needed. Run with the accompanying Python launcher.
#include "display.cpp"
#include <EGL/egl.h>
#include <GLES3/gl31.h>
#define Region XRegion
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#undef Region
#include <fstream>
#include <thread>
namespace playback {
void attach(int) {}
void detach() {}
} // namespace playback
namespace d = display;
using namespace pnt_desktop;
static DamageHistory hist{};
bool change = false, fail_swap = false, fail_attach = false;
unsigned int swaps = 0, parts = 0, full = 0;
bool testStorage = false;
unsigned persistentMaps = 0;
enum class Fault {
    Clean,
    Map,
    Busy,
    Wait,
    Api,
    Config,
    Context,
    Bind,
    Shaders,
    Version,
    Texture,
    Viewport,
    Storage,
    Upload,
    Incomplete,
    Interval,
    Size,
    Detach,
    Unbind,
    Change
};
static Fault fault = Fault::Clean;
static EGLContext caller = EGL_NO_CONTEXT;
static std::thread::id eventThread;
static unsigned workerBindings = 0;
static unsigned liveSurfaces = 0;
bool trigger(Fault target) {
    if (fault != target) return false;
    fault = Fault::Clean;
    return true;
}

extern "C" EGLenum __real_eglQueryAPI();
extern "C" EGLenum __wrap_eglQueryAPI() { return trigger(Fault::Api) ? EGL_OPENGL_API : __real_eglQueryAPI(); }
extern "C" EGLBoolean __real_eglChooseConfig(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
extern "C" EGLBoolean __wrap_eglChooseConfig(EGLDisplay d, const EGLint *opts, EGLConfig *c, EGLint n,
                                             EGLint *count) {
    if (trigger(Fault::Config)) return EGL_FALSE;
    return __real_eglChooseConfig(d, opts, c, n, count);
}
extern "C" EGLContext __real_eglCreateContext(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
extern "C" EGLContext __wrap_eglCreateContext(EGLDisplay d, EGLConfig c, EGLContext share, const EGLint *opts) {
    return trigger(Fault::Context) ? EGL_NO_CONTEXT : __real_eglCreateContext(d, c, share, opts);
}
extern "C" EGLBoolean __real_eglMakeCurrent(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
extern "C" EGLBoolean __wrap_eglMakeCurrent(EGLDisplay d, EGLSurface draw, EGLSurface read, EGLContext context) {
    if (context != EGL_NO_CONTEXT && context != caller && caller != EGL_NO_CONTEXT) {
        assert(std::this_thread::get_id() != eventThread);
        ++workerBindings;
        if (trigger(Fault::Bind)) return EGL_FALSE;
    }
    if (context == EGL_NO_CONTEXT && trigger(Fault::Unbind)) return EGL_FALSE;
    return __real_eglMakeCurrent(d, draw, read, context);
}
extern "C" EGLBoolean __real_eglSwapInterval(EGLDisplay, EGLint);
extern "C" EGLBoolean __wrap_eglSwapInterval(EGLDisplay d, EGLint interval) {
    if (trigger(Fault::Interval)) return EGL_FALSE;
    return __real_eglSwapInterval(d, interval);
}
extern "C" EGLBoolean __real_eglDestroySurface(EGLDisplay, EGLSurface);
extern "C" EGLBoolean __wrap_eglDestroySurface(EGLDisplay d, EGLSurface surface) {
    if (trigger(Fault::Detach)) return EGL_FALSE;
    EGLBoolean ok = __real_eglDestroySurface(d, surface);
    if (ok && std::this_thread::get_id() != eventThread) {
        assert(liveSurfaces);
        --liveSurfaces;
    }
    return ok;
}
extern "C" EGLBoolean __real_eglQuerySurface(EGLDisplay, EGLSurface, EGLint, EGLint *);
extern "C" EGLBoolean __wrap_eglQuerySurface(EGLDisplay d, EGLSurface s, EGLint attr, EGLint *value) {
    auto result = __real_eglQuerySurface(d, s, attr, value);
    if (attr == EGL_WIDTH && trigger(Fault::Size)) ++*value;
    if (attr == EGL_HEIGHT && trigger(Fault::Change)) hist.epoch += 2;
    return result;
}
extern "C" void __real_glGetIntegerv(GLenum, GLint *);
extern "C" void __wrap_glGetIntegerv(GLenum key, GLint *value) {
    __real_glGetIntegerv(key, value);
    if (key == GL_MAX_TEXTURE_SIZE && trigger(Fault::Texture)) value[0] = 64;
    if (key == GL_MAX_VIEWPORT_DIMS && trigger(Fault::Viewport)) value[1] = 64;
    if (key == GL_MINOR_VERSION && !testStorage) value[0] = 0;
    if (key == GL_MAJOR_VERSION && trigger(Fault::Version)) value[0] = 2;
}

extern "C" void* __real_glMapBufferRange(GLenum, GLintptr, GLsizeiptr, GLbitfield);
extern "C" void* __wrap_glMapBufferRange(GLenum target, GLintptr offset, GLsizeiptr size, GLbitfield access) {
    assert(testStorage && target == GL_SHADER_STORAGE_BUFFER);
    if (trigger(Fault::Map)) return nullptr;
    auto* ptr = __real_glMapBufferRange(target, offset, size, access);
    if (ptr) ++persistentMaps;
    return ptr;
}
extern "C" GLenum __real_glClientWaitSync(GLsync, GLbitfield, GLuint64);
extern "C" GLenum __wrap_glClientWaitSync(GLsync sync, GLbitfield flags, GLuint64 timeout) {
    assert(testStorage && !flags && !timeout);
    if (trigger(Fault::Busy)) return GL_TIMEOUT_EXPIRED;
    if (trigger(Fault::Wait)) return GL_WAIT_FAILED;
    return __real_glClientWaitSync(sync, flags, timeout);
}
extern "C" GLuint __real_glCreateShader(GLenum);
extern "C" GLuint __wrap_glCreateShader(GLenum kind) {
    if (trigger(Fault::Shaders)) return 0;
    return __real_glCreateShader(kind);
}
extern "C" GLenum __real_glCheckFramebufferStatus(GLenum);
extern "C" GLenum __wrap_glCheckFramebufferStatus(GLenum target) {
    if (trigger(Fault::Incomplete)) return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
    return __real_glCheckFramebufferStatus(target);
}
extern "C" void __real_glTexStorage2D(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
extern "C" void __wrap_glTexStorage2D(GLenum target, GLsizei levels, GLenum fmt, GLsizei width, GLsizei height) {
    __real_glTexStorage2D(target, levels, fmt, trigger(Fault::Storage) ? -1 : width, height);
}
extern "C" EGLSurface __real_eglCreateWindowSurface(EGLDisplay, EGLConfig, EGLNativeWindowType, const EGLint *);
extern "C" EGLSurface __wrap_eglCreateWindowSurface(EGLDisplay display, EGLConfig config, EGLNativeWindowType window,
                                                    const EGLint *attrs) {
    if (fail_attach) {
        fail_attach = false;
        return EGL_NO_SURFACE;
    }
    EGLSurface result = __real_eglCreateWindowSurface(display, config, window, attrs);
    if (result != EGL_NO_SURFACE) {
        assert(std::this_thread::get_id() != eventThread);
        ++liveSurfaces;
    }
    return result;
}
extern "C" EGLBoolean __real_eglSwapBuffers(EGLDisplay, EGLSurface);
extern "C" EGLBoolean __wrap_eglSwapBuffers(EGLDisplay display, EGLSurface surface) {
    assert(std::this_thread::get_id() != eventThread);
    assert(eglGetCurrentContext() != EGL_NO_CONTEXT && eglGetCurrentContext() != caller);
    if (fail_swap) {
        fail_swap = false;
        return EGL_FALSE;
    }
    ++swaps;
    return __real_eglSwapBuffers(display, surface);
}
extern "C" void __real_glTexSubImage2D(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *);
extern "C" void __wrap_glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h,
                                       GLenum format, GLenum type, const void *pixels) {
    if (w == test::w && h == test::h) ++full;
    else ++parts;
    __real_glTexSubImage2D(target, level, x, y, trigger(Fault::Upload) ? -1 : w, h, format, type, pixels);
    if (change) {
        change = false;
        hist.epoch += 2;
    }
}
// eglSwapInterval(0) can return before another X connection observes the
// swap. Wait only in this test and compare every pixel of the resulting scanout.
template <class Pixel> void check_image(Display *connection, Window win, int width, int height, Pixel expected) {
    for (int attempt = 0; attempt < 80; ++attempt) {
        if (attempt) usleep(2000);
        auto *image = XGetImage(connection, win, 0, 0, width, height, AllPlanes, ZPixmap);
        assert(image);
        bool match = true;
        for (int y = 0; match && y < height; ++y)
            for (int x = 0; x < width; ++x) {
                const auto px = XGetPixel(image, x, y) & 0xffffff;
                const auto exp = expected(y * width + x) & 0xffffff;
                if (px != exp) {
                    if (attempt == 79)
                        fprintf(stderr, "readback %dx%d at (%d,%d): got=%lx expected=%x\n", width, height, x, y, px,
                                exp);
                    match = false;
                    break;
                }
            }
        XDestroyImage(image);
        if (match) return;
    }
    std::abort();
}
int main() {
    using namespace test;

    eventThread = std::this_thread::get_id();
    assert(XInitThreads());
    auto *x = XOpenDisplay(nullptr);
    assert(x);
    auto display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    assert(eglInitialize(display, nullptr, nullptr));
    const EGLint ca[] = {EGL_SURFACE_TYPE,
                         EGL_WINDOW_BIT | EGL_PBUFFER_BIT,
                         EGL_RENDERABLE_TYPE,
                         EGL_OPENGL_ES3_BIT,
                         EGL_RED_SIZE,
                         8,
                         EGL_GREEN_SIZE,
                         8,
                         EGL_BLUE_SIZE,
                         8,
                         EGL_ALPHA_SIZE,
                         8,
                         EGL_NONE},
                 pb[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE}, ctx[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EGLConfig c{};
    EGLint n = 0;
    assert(eglChooseConfig(display, ca, &c, 1, &n) && n == 1);
    auto draw = eglCreatePbufferSurface(display, c, pb), read = eglCreatePbufferSurface(display, c, pb);
    auto context = eglCreateContext(display, c, EGL_NO_CONTEXT, ctx);
    assert(eglMakeCurrent(display, draw, read, context));
    caller = context;
    glViewport(2, 3, 5, 7);
    auto check = [&] {
        assert(eglGetCurrentDisplay() == display && eglGetCurrentContext() == context &&
               eglGetCurrentSurface(EGL_DRAW) == draw && eglGetCurrentSurface(EGL_READ) == read);
        GLint v[4];
        glGetIntegerv(GL_VIEWPORT, v);
        assert(v[0] == 2 && v[1] == 3 && v[2] == 5 && v[3] == 7);
    };
    for (uint32_t i = 0; i < test::buffers.size(); ++i)
        test::buffers[i].id = i + 1;
    static FrameHeader hdr{kFrameMagic, w, h, w * 4, 0};
    hist.magic = kDamageMagic;
    hist.reserved = kRegionsMagic;
    auto *raw =
        static_cast<uint32_t *>(mmap(nullptr, w * h * 4, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    assert(raw != MAP_FAILED);
    for (int i = 0; i < w * h; i++) {
        raw[i] = i * 0x89abcd13u + 0x120008feu;
        expected[i] = raw[i] | 0xff000000;
    }
    int sw = w, sh = h;
    auto win = XCreateSimpleWindow(x, DefaultRootWindow(x), 0, 0, sw, sh, 0, 0, 0);
    XMapWindow(x, win);
    XSync(x, False);
    auto id = std::to_string(win);
    d::surface(id);
    d::begin("dummy", ".", true);
    assert(d::use_gles);
    d::frame = {w, h};
    d::header = &hdr;
    d::damage_history = &hist;
    d::mapping = raw;
    d::mapped_size = w * h * 4;
    d::set_visible(true);
    unsigned verified = 0, races = 0;
    for (unsigned i = 1; i <= 225; ++i) {
        if (i == 55 || i == 125 || i == 176) {
            sw = i == 176 ? w : (i == 55 ? h : 312);
            sh = i == 176 ? h : (i == 55 ? w : 230);
            XResizeWindow(x, win, sw, sh);
            XSync(x, False);
            hdr.width = sw;
            hdr.height = sh;
            hdr.stride = sw * 4;
            d::frame = {sw, sh};
            d::seen = UINT64_MAX;
        }
        if (i == 68 || i == 136 || i == 193) {
            d::surface("");
            assert(!windows);
            XDestroyWindow(x, win);
            win = XCreateSimpleWindow(x, DefaultRootWindow(x), 0, 0, sw, sh, 0, 0, 0);
            XMapWindow(x, win);
            XSync(x, False);
            id = std::to_string(win);
            d::surface(id);
        }
        FrameDamage update{};
        for (unsigned j = 0; j < 2; ++j) {
            const int x0 = (i * 7 + j * 97) % (sw - 20), y0 = (i * 13 + j * 61) % (sh - 20);
            assert(update.add({x0, y0, x0 + 9, y0 + 17}));
            for (int y = y0; y < y0 + 17; ++y)
                for (int xx = x0; xx < x0 + 9; ++xx) {
                    raw[sw * y + xx] ^= 0x71c2e345u;
                    expected[sw * y + xx] = raw[sw * y + xx] | 0xff000000;
                }
        }
        hist.updates[i % kHistoryFrames] = {i, {0, 0, sw, sh}};
        store_parts(hist.parts[i % kHistoryFrames], update);
        hdr.sequence = i;
        hist.epoch = i * 2;
        if ((i >= 10 && i < 45) || (i % 31 == 0)) continue;
        if (i % 19 == 0) {
            d::set_visible(false);
            d::set_visible(true);
        }
        if (i % 11 == 0) {
            ++hist.epoch;
            assert(d::present_frame());
            --hist.epoch;
        }
        if (i % 13 == 0) {
            const unsigned before = swaps;
            change = true;
            const auto seen_before = d::seen;
            assert(d::present_frame());
            check();
            assert(!change && swaps == before && !d::prepared.accelerated && d::seen == seen_before);
            raw[w * 0 + update.rects[0].top * sw + update.rects[0].left] ^= 0x0ff1e230;
            ++races;
        }
        d::frame_available = [] {};
        d::notify_frame();
        d::frame_available = nullptr;
        assert(d::prepared.accelerated);
        if (i % 17 == 0) {
            d::set_visible(false);
            assert(!d::prepared.accelerated);
            d::set_visible(true);
            d::prepare_gles();
        }
        assert(d::prepared.accelerated);
        raw[0] ^= 0x00ffffff;
        ++hist.epoch;
        assert(d::present_frame());
        check();
        raw[0] ^= 0x00ffffff;
        --hist.epoch;
        assert(!d::present_frame() && d::seen == i && d::use_gles);
        XSync(x, False);
        check_image(x, win, sw, sh, [&](int i) { return raw[i]; });
        verified += sw * sh;
    }
    assert(races && parts && full && swaps);
    for (int i = 0; i < w * h; ++i)
        expected[i] = raw[i] | 0xff000000;
    for (int i = 0; i < 5; i++) {
        if (i == 2) fail_config = true;
        if (i == 3) fail_size = true;
        if (i == 4) {
            XResizeWindow(x, win, h, w);
            XSync(x, False);
        }
        d::use_gles = true;
        d::open_window();
        if (i == 1) fail_attach = true;
        if (i == 0) fail_swap = true;
        ++hdr.sequence;
        hist.epoch += 2;
        assert(d::present_frame());
        check();
        assert(!d::use_gles && flushes == i + 1);
    }
    // Exercise EGL failures independently of app tracing.
    XResizeWindow(x, win, w, h);
    XSync(x, False);
    for (auto f : {Fault::Api, Fault::Config, Fault::Context, Fault::Bind, Fault::Shaders, Fault::Version,
                   Fault::Texture, Fault::Viewport, Fault::Storage, Fault::Upload, Fault::Incomplete, Fault::Interval,
                   Fault::Size, Fault::Detach, Fault::Unbind}) {
        d::use_gles = true;
        d::open_window();
        assert(windows == 1);
        ++hdr.sequence;
        hist.epoch += 2;
        const int prior = flushes;
        if (f == Fault::Size || f == Fault::Detach || f == Fault::Unbind) {
            assert(d::prepare_frame() && d::prepared.accelerated);
            if (f == Fault::Detach || f == Fault::Unbind) {
                d::discard_prepared_frame();
                d::buffer_size = {};
            }
        }
        fault = f;
        assert(d::present_frame());
        assert(fault == Fault::Clean);
        assert(!d::use_gles && flushes == prior + 1 && !d::prepared.ready());
        check();
        d::set_visible(false);
        d::set_visible(true);
        assert(!d::use_gles && d::present_frame() && flushes == prior + 2);
    }
    // A sequence change before upload leaves the last good texture untouched.
    d::use_gles = true;
    d::open_window();
    ++hdr.sequence;
    hist.epoch += 2;
    fault = Fault::Change;
    const auto oldswaps = swaps;
    assert(d::present_frame() && fault == Fault::Clean && swaps == oldswaps);
    assert(d::present_frame() && swaps == oldswaps + 1);
    check();
    // No rebinding on the fast path. Only the event loop can submit a frame.
    const auto bindings = workerBindings;
    ++hdr.sequence;
    hist.epoch += 2;
    assert(d::prepare_frame() && d::prepared.accelerated);
    std::thread other([] { assert(!d::gles::submit(test::w, test::h)); });
    other.join();
    assert(d::present_frame());
    assert(bindings && bindings == workerBindings);
    check();
    // A second mapping can replace a prepared frame. It must force a full upload
    // before any bytes from the previous geometry can reach the new desktop.
    auto map = [&](unsigned width, unsigned height, unsigned seed) {
        const size_t length = 4096 + size_t(width) * height * 4;
        const int fd = memfd_create("screen", MFD_CLOEXEC);
        assert(fd >= 0 && !ftruncate(fd, length));
        void *p = mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        assert(p != MAP_FAILED);
        auto *hd = new (p) FrameHeader{kFrameMagic, width, height, width * 4, 0};
        auto *damage = new (hd + 1) DamageHistory{};
        damage->magic = kDamageMagic;
        damage->reserved = kRegionsMagic;
        auto *data = reinterpret_cast<uint32_t *>(static_cast<uint8_t *>(p) + 4096);
        for (unsigned i = 0; i < width * height; i++)
            data[i] = i * 0x23b4d9u + seed;
        d::received_fds.push_back(fd);
        const auto message =
            "f " + std::to_string(width) + " " + std::to_string(height) + " " + std::to_string(width * 4) + " 4096";
        assert(d::map_frame(message) && !d::prepared.ready());
        assert(!d::present_frame());
        __atomic_store_n(&hd->sequence, 1, __ATOMIC_RELEASE);
        __atomic_store_n(&damage->epoch, 2, __ATOMIC_RELEASE);
        assert(!munmap(p, length));
    };
    for (auto size : {std::pair{3120, 2080}, std::pair{2080, 3120}, std::pair{391, 281}}) {
        auto [width, height] = size;
        XResizeWindow(x, win, width, height);
        XSync(x, False);
        map(width, height, 19);
        assert(d::prepare_frame() && d::prepared.accelerated);
        map(width, height, 67);
        assert(d::present_frame() && d::use_gles);
        check();
        XSync(x, False);
        check_image(x, win, width, height, [](int i) { return uint32_t(i) * 0x23b4d9u + 67; });
        verified += width * height;
    }
    for (int i = 0; i < w * h; i++)
        expected[i] = (uint32_t(i) * 0x23b4d9u + 67) | 0xff000000u;
    d::surface("bad");
    assert(!windows && !d::window);
    d::surface(id);
    assert(windows == 1);
    // Acceleration follows the resolved graphics mode even with a trace file.
    std::ofstream("trace.display") << "7\n";
    d::begin("cpu", ".", false);
    assert(!d::use_gles);
    map(w, h, 67);
    assert(d::prepare_frame() && d::prepared.buffer);
    const auto oldabort = aborts;
    std::ofstream("trace.display") << "3\n";
    d::begin("automatic", ".", true);
    assert(aborts == oldabort + 1 && d::use_gles && windows == 1);
    map(w, h, 67);
    assert(d::present_frame());
    check();
    d::end();
    std::ifstream log("display.log");
    std::string data((std::istreambuf_iterator<char>(log)), {});
    assert(data.find("backend=gles") != std::string::npos && data.find("upload=texture") != std::string::npos);
    std::ofstream("trace.display") << "3\n";
    d::begin("compatible", ".", false);
    assert(!d::use_gles);
    map(w, h, 67);
    assert(d::present_frame());
    check();
    d::end();
    assert(!windows && maps == unmaps && references == unreferences);
    std::ifstream cpu("display.log");
    data.assign((std::istreambuf_iterator<char>(cpu)), {});
    assert(data.find("backend=cpu") != std::string::npos);
    // Without a pre-existing context, never leave the desktop context bound.
    assert(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT));
    d::begin("on", ".", true);
    map(w, h, 67);
    assert(d::present_frame() && d::use_gles);
    assert(eglGetCurrentContext() == EGL_NO_CONTEXT);
    for (auto f : {Fault::Unbind, Fault::Detach}) {
        assert(liveSurfaces == 1);
        fault = f;
        d::set_visible(false);
        assert(fault == Fault::Clean && !liveSurfaces);
        d::set_visible(true);
        assert(d::present_frame() && d::use_gles);
    }
    d::end();
    assert(!liveSurfaces);
    assert(eglGetCurrentContext() == EGL_NO_CONTEXT);
    assert(eglMakeCurrent(display, draw, read, context));
    check();
    // Render directly out of persistently mapped storage. A failed map
    // falls back to the GLES 3.0 texture without losing the desktop.
    testStorage = true;
    for (auto f : {Fault::Shaders, Fault::Map, Fault::Clean}) {
        d::begin("on", ".", true);
        map(w, h, 71);
        fault = f;
        assert(d::present_frame() && d::use_gles && fault == Fault::Clean);
        check();
        XSync(x, False);
        check_image(x, win, w, h, [](int i) { return uint32_t(i) * 0x23b4d9u + 71; });
        verified += w * h;
        assert(persistentMaps == unsigned(f == Fault::Clean));
        d::end();
    }
    d::begin("on", ".", true);
    map(w, h, 11);
    assert(d::present_frame() && d::use_gles);
    assert(persistentMaps == 2);
    // A busy GPU is distinct from a write race. In both cases retrying must
    // be possible without exposing a partially updated desktop.
    const auto published = d::seen;
    const auto previous = swaps;
    fault = Fault::Busy;
    assert(d::prepare_gles() == d::gles::Result::Busy && fault == Fault::Clean);
    assert(d::seen == published && swaps == previous && !d::prepared.ready());
    assert(d::copy_statistics.gpu_busy == 1 && !d::copy_statistics.copy_races);
    std::vector<uint32_t> pixels(w * h);
    for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = i * 0x23b4d9u + 11;
    const auto rect = DamageRect{57, 17, 130, 42};
    DamageRegions regions{};
    regions.count = 1;
    regions.rects[0] = rect;
    d::gles::Upload upload;
    auto update_buffer = [&](bool (*stable)(uint64_t)) {
        return d::gles::prepare(d::window, w, h, reinterpret_cast<const uint8_t*>(pixels.data()),
                                regions, 0, stable, upload);
    };
    auto stable = [](uint64_t) { return true; };
    fault = Fault::Busy;
    using UploadResult = d::gles::Result;
    assert(update_buffer(stable) == UploadResult::Busy && !upload.copied_bytes && upload.persistent && fault == Fault::Clean);
    XSync(x, False);
    check_image(x, win, w, h, [&](int i) { return pixels[i]; });
    const unsigned bytes = (rect.right - rect.left) * (rect.bottom - rect.top) * 4;
    pixels[w * 18 + 76] = 0x123456;
    // A write concurrent with the upload invalidates the whole attempt.
    auto racing = [](uint64_t) { static unsigned calls = 0; return ++calls == 1; };
    for (unsigned i = 0; ; ++i) {
        assert(i < 100);
        auto result = update_buffer(racing);
        assert(result == UploadResult::Changed || result == UploadResult::Busy);
        if (upload.copied_bytes) break;
        usleep(1000);
    }
    assert(upload.copied_bytes == bytes);
    pixels[w * 18 + 76] = 0xabcdef;
    assert(update_buffer(stable) == UploadResult::Ready && upload.copied_bytes == bytes && upload.persistent);
    assert(d::gles::submit(w, h));
    XSync(x, False);
    check_image(x, win, w, h, [&](int i) { return pixels[i]; });
    verified += 2 * w * h;
    fault = Fault::Wait;
    assert(update_buffer(stable) == UploadResult::Failed && !upload.copied_bytes && fault == Fault::Clean);
    d::end();
    std::ifstream storage("display.log");
    data.assign((std::istreambuf_iterator<char>(storage)), {});
    assert(data.find("upload=storage") != std::string::npos && data.find("gpu_busy=1") != std::string::npos);
    // Resize while a draw is pending, then force the new mapping to
    // fail. The replacement texture must contain the new frame in full.
    d::begin("on", ".", true);
    for (auto [width, height] : {std::pair{w, h}, {h, w}, {3120, 2080}, {w, h}}) {
        XResizeWindow(x, win, width, height);
        XSync(x, False);
        map(width, height, 37);
        if (width == 3120) fault = Fault::Map;
        assert(d::present_frame() && d::use_gles && fault == Fault::Clean);
        check();
        XSync(x, False);
        check_image(x, win, width, height, [](int i) { return uint32_t(i) * 0x23b4d9u + 37; });
        verified += width * height;
    }
    assert(persistentMaps == 4);
    d::end();
    testStorage = false;
    check();
    // Older frame metadata cannot protect an asynchronous upload.
    d::begin("older", ".", true);
    map(w, h, 67);
    d::damage_history = nullptr;
    assert(d::present_frame() && !d::use_gles);
    check();
    d::surface("");
    assert(!windows);
    d::end();
    check();
    XDestroyWindow(x, win);
    XCloseDisplay(x);
    assert(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT));
    eglDestroySurface(display, read);
    eglDestroySurface(display, draw);
    eglDestroyContext(display, context);
    eglTerminate(display);
    printf("EGL passes=%u pixels=%u partial=%u full=%u races=%u cpu_frames=%d\n", swaps, verified, parts, full, races,
           flushes);
}
