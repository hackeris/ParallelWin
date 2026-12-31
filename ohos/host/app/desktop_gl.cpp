#include "desktop_gl.hpp"

#if defined(__OHOS__) && !defined(OHOS_PLATFORM)
#define OHOS_PLATFORM
#endif
#include <EGL/egl.h>
#include <GLES3/gl31.h>
#include <GLES2/gl2ext.h>

#include <cstring>

#include <pthread.h>

#include <cstddef>
#include <semaphore>
#include <thread>

#ifdef __OHOS__
#include <qos/qos.h>
#endif

namespace display::gles {
namespace {
struct State {
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;
    EGLConfig config{};
    GLuint program = 0, texture = 0, buffer = 0;
    uint8_t* pixels = nullptr;
    GLsync fence = nullptr;
    bool initialized = false;
    int width = 0, height = 0;
};
State state;

bool create_context()
{
    auto& s = state;
    s.display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (s.display == EGL_NO_DISPLAY || !eglInitialize(s.display, nullptr, nullptr)) return false;
    constexpr EGLint config_attrs[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE
    };
    EGLint count = 0;
    if (!eglChooseConfig(s.display, config_attrs, &s.config, 1, &count) || count != 1) return false;
    constexpr EGLint context_attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    s.context = eglCreateContext(s.display, s.config, EGL_NO_CONTEXT, context_attrs);
    return s.context != EGL_NO_CONTEXT;
}

bool attach(GLenum type, const char* version, const char* source)
{
    const GLuint shader = glCreateShader(type);
    if (!shader) return false;
    const char* parts[] = {version, source};
    glShaderSource(shader, 2, parts, nullptr);
    glCompileShader(shader);
    GLint success = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &success);
    if (success) glAttachShader(state.program, shader);
    glDeleteShader(shader);
    return success;
}

bool make_program(bool storage)
{
    // Both paths read top-down BGRA words and output opaque, unscaled RGB.
    constexpr const char* vertex = R"(
void main() {
    vec2 corners[3] = vec2[3](vec2(-1,-1), vec2(3,-1), vec2(-1,3));
    gl_Position = vec4(corners[gl_VertexID], 0., 1.);
})";
    constexpr const char* texture_fragment = R"(
precision highp float;
precision highp int;
uniform highp sampler2D desktop;
out vec4 color;
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    p.y = textureSize(desktop, 0).y - 1 - p.y;
    color = vec4(texelFetch(desktop, p, 0).bgr, 1.);
})";
    constexpr const char* buffer_fragment = R"(
precision highp float;
precision highp int;
layout(std430, binding = 0) readonly buffer Desktop { uint pixels[]; };
uniform ivec2 size;
out vec4 color;
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    int offset = (size.y - 1 - p.y) * size.x + p.x;
    color = vec4(unpackUnorm4x8(pixels[offset]).bgr, 1.);
})";
    auto& s = state;
    s.program = glCreateProgram();
    const char* version = storage ? "#version 310 es\n" : "#version 300 es\n";
    if (!s.program || !attach(GL_VERTEX_SHADER, version, vertex) ||
        !attach(GL_FRAGMENT_SHADER, version, storage ? buffer_fragment : texture_fragment)) return false;
    glLinkProgram(s.program);
    GLint linked = GL_FALSE;
    glGetProgramiv(s.program, GL_LINK_STATUS, &linked);
    if (!linked) return false;
    glUseProgram(s.program);
    if (!storage) glUniform1i(glGetUniformLocation(s.program, "desktop"), 0);
    glDisable(GL_DITHER);
    return glGetError() == GL_NO_ERROR;
}

PFNGLBUFFERSTORAGEEXTPROC storage_function()
{
    GLint minor = 0, blocks = 0, count = 0;
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    if (!minor) return nullptr;
    glGetIntegerv(GL_MAX_FRAGMENT_SHADER_STORAGE_BLOCKS, &blocks);
    if (blocks < 1) return nullptr;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    for (GLint i = 0; i < count; ++i) {
        auto ext = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, i));
        if (ext && std::strcmp(ext, "GL_EXT_buffer_storage") == 0)
            return reinterpret_cast<PFNGLBUFFERSTORAGEEXTPROC>(eglGetProcAddress("glBufferStorageEXT"));
    }
    return nullptr;
}

bool allocate_storage(int width, int height)
{
    const auto allocate = storage_function();
    GLint64 limit = 0;
    if (!allocate) return false;
    glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &limit);
    const GLsizeiptr size = GLsizeiptr(width) * height * 4;
    if (size > limit) return false;
    auto& s = state;
    if (!s.program && !make_program(true)) return false;
    constexpr GLenum target = GL_SHADER_STORAGE_BUFFER;
    constexpr GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT_EXT | GL_MAP_COHERENT_BIT_EXT;
    glGenBuffers(1, &s.buffer);
    glBindBuffer(target, s.buffer);
    allocate(target, size, nullptr, flags);
    if (glGetError() != GL_NO_ERROR) return false;
    s.pixels = static_cast<uint8_t*>(glMapBufferRange(target, 0, size, flags));
    if (!s.pixels) return false;
    glBindBufferBase(target, 0, s.buffer);
    glUniform2i(glGetUniformLocation(s.program, "size"), width, height);
    return glGetError() == GL_NO_ERROR;
}

void release_buffer()
{
    auto& s = state;
    if (s.fence) glDeleteSync(s.fence);
    // Deleting a buffer implicitly unmaps it. The driver retains storage
    // referenced by older draws until they complete, including on resize.
    if (s.buffer) glDeleteBuffers(1, &s.buffer);
    s.fence = nullptr;
    s.buffer = 0;
    s.pixels = nullptr;
}

bool allocate(int width, int height)
{
    GLint version = 0, viewport[2]{};
    glGetIntegerv(GL_MAJOR_VERSION, &version);
    glGetIntegerv(GL_MAX_VIEWPORT_DIMS, viewport);
    if (version < 3 || width > viewport[0] || height > viewport[1]) return false;
    auto& s = state;
    if (!s.texture) {
        release_buffer();
        if (allocate_storage(width, height)) return true;
        release_buffer();
        if (s.program) glDeleteProgram(s.program);
        s.program = 0;
        // A failed optional allocation must not poison the texture path.
        (void)glGetError();
        if (!make_program(false)) return false;
    }
    GLint limit = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &limit);
    if (width > limit || height > limit) return false;
    if (s.texture) glDeleteTextures(1, &s.texture);
    glGenTextures(1, &s.texture);
    glBindTexture(GL_TEXTURE_2D, s.texture);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    return s.texture && glGetError() == GL_NO_ERROR;
}

bool matches(int width, int height)
{
    auto& s = state;
    EGLint w = 0, h = 0;
    return s.surface != EGL_NO_SURFACE && eglGetCurrentContext() == s.context &&
        eglQuerySurface(s.display, s.surface, EGL_WIDTH, &w) &&
        eglQuerySurface(s.display, s.surface, EGL_HEIGHT, &h) && w == width && h == height;
}

bool detach_surface()
{
    auto& s = state;
    if (s.surface == EGL_NO_SURFACE) return true;
    if (eglGetCurrentContext() == s.context &&
        !eglMakeCurrent(s.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT)) return false;
    if (!eglDestroySurface(s.display, s.surface)) return false;
    s.surface = EGL_NO_SURFACE;
    return true;
}

void destroy()
{
    auto& s = state;
    // On teardown, still mark a bound surface for deletion after a failed
    // unbind. eglReleaseThread releases the worker's last EGL binding.
    if (!detach_surface()) eglDestroySurface(s.display, s.surface);
    if (s.context != EGL_NO_CONTEXT) eglDestroyContext(s.display, s.context);
    // The EGL display is shared with ArkUI. Never terminate it here.
    s = {};
}

Result upload(NativeWindow* window, int width, int height, const uint8_t* source,
               const pnt_desktop::DamageRegions& updates, uint64_t epoch, bool (*stable)(uint64_t),
               uint64_t& copied_bytes)
{
    auto& s = state;
    if (!window || !source || width < 1 || height < 1 || eglQueryAPI() != EGL_OPENGL_ES_API)
        return Result::Failed;
    if (s.context == EGL_NO_CONTEXT && !create_context()) return Result::Failed;
    const bool attaching = s.surface == EGL_NO_SURFACE;
    if (attaching) {
        s.surface = eglCreateWindowSurface(s.display, s.config, reinterpret_cast<EGLNativeWindowType>(window), nullptr);
        if (s.surface == EGL_NO_SURFACE || !eglMakeCurrent(s.display, s.surface, s.surface, s.context))
            return Result::Failed;
    }
    if (!matches(width, height)) return Result::Failed;
    if (attaching && (!eglSwapInterval(s.display, 0) ||
                      glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE))
        return Result::Failed;
    const bool resized = s.width != width || s.height != height;
    if (resized) {
        if (!allocate(width, height)) return Result::Failed;
        s.width = width;
        s.height = height;
        s.initialized = false;
    }
    if (s.fence) {
        // Coherence covers the CPU-to-GPU direction. Never overwrite a
        // region while the previous draw can still read it. If busy, leave
        // the sequence untouched for the next publication or VSync.
        const auto result = glClientWaitSync(s.fence, 0, 0);
        if (result == GL_TIMEOUT_EXPIRED) return Result::Busy;
        if (result == GL_WAIT_FAILED) return Result::Failed;
        glDeleteSync(s.fence);
        s.fence = nullptr;
    }
    if (!stable(epoch)) return Result::Changed;

    if (!s.pixels) glPixelStorei(GL_UNPACK_ROW_LENGTH, width);
    const auto upload = [&](pnt_desktop::DamageRect r) {
        const int w = r.right - r.left, h = r.bottom - r.top;
        size_t offset = (size_t(r.top) * width + r.left) * 4;
        const size_t bytes = size_t(w) * 4;
        if (!s.pixels) {
            glTexSubImage2D(GL_TEXTURE_2D, 0, r.left, r.top, w, h, GL_RGBA, GL_UNSIGNED_BYTE, source + offset);
        } else if (w == width) {
            std::memcpy(s.pixels + offset, source + offset, bytes * h);
        } else {
            for (int y = 0; y < h; ++y, offset += size_t(width) * 4)
                std::memcpy(s.pixels + offset, source + offset, bytes);
        }
        copied_bytes += bytes * h;
    };
    if (!s.initialized || !updates.count) upload({0, 0, width, height});
    else for (unsigned i = 0; i < updates.count; ++i) upload(updates.rects[i]);
    if (!s.pixels) {
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        if (glGetError() != GL_NO_ERROR) return Result::Failed;
    }

    // Neither path retains the producer's memory after this check.
    if (!stable(epoch)) return Result::Changed;
    s.initialized = true;
    glViewport(0, 0, width, height);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (s.pixels) {
        s.fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        if (!s.fence) return Result::Failed;
    }
    // Start GPU work now. The event loop posts the swap on VSync.
    glFlush();
    return glGetError() == GL_NO_ERROR ? Result::Ready : Result::Failed;
}

// The event loop lends one frame at a time and waits for the call to
// finish. That keeps the window, damage history and mappings owned by
// display.cpp valid while the render thread reads them. A private thread
// also lets EGL stay bound across frames without borrowing ArkUI's context.
class Renderer {
public:
    ~Renderer() { stop(); }

    bool start()
    {
        if (running_) return caller_ == std::this_thread::get_id();
        caller_ = std::this_thread::get_id();
        running_ = pthread_create(&thread_, nullptr, run, this) == 0;
        return running_;
    }

    bool running() const { return running_; }

    template<class Action>
    bool invoke(Action action)
    {
        if (!running_ || caller_ != std::this_thread::get_id()) return false;
        action_ = [](void* data) { (*static_cast<Action*>(data))(); };
        data_ = &action;
        work_.release();
        done_.acquire();
        data_ = nullptr;
        return true;
    }

    void stop()
    {
        if (!running_) return;
        action_ = nullptr;
        work_.release();
        pthread_join(thread_, nullptr);
        running_ = false;
    }

private:
    static void* run(void* arg)
    {
        auto& self = *static_cast<Renderer*>(arg);
#ifdef __OHOS__
        // Best effort. Failure leaves the system's default scheduling policy.
        OH_QoS_SetThreadQoS(QOS_USER_INTERACTIVE);
#endif
        for (;;) {
            self.work_.acquire();
            if (!self.action_) break;
            self.action_(self.data_);
            self.done_.release();
        }
        destroy();
        eglReleaseThread();
        return nullptr;
    }

    pthread_t thread_{};
    std::thread::id caller_{};
    bool running_ = false;
    std::binary_semaphore work_{0}, done_{0};
    void (*action_)(void*) = nullptr;
    void* data_ = nullptr;
};

Renderer renderer;
}  // namespace

bool detach()
{
    if (!renderer.running()) return true;
    bool detached = false;
    return renderer.invoke([&] { detached = detach_surface(); }) && detached;
}

void release()
{
    renderer.stop();
}

Result prepare(NativeWindow* window, int width, int height, const uint8_t* source,
               const pnt_desktop::DamageRegions& updates, uint64_t epoch, bool (*stable)(uint64_t),
               Upload& out)
{
    out = {};
    Result result = Result::Failed;
    if (renderer.start()) {
        renderer.invoke([&] {
            result = upload(window, width, height, source, updates, epoch, stable, out.copied_bytes);
            out.persistent = state.pixels != nullptr;
        });
    }
    return result;
}

bool submit(int width, int height)
{
    bool swapped = false;
    return renderer.invoke([&] {
        swapped = matches(width, height) && eglSwapBuffers(state.display, state.surface);
    }) && swapped;
}
}  // namespace display::gles
