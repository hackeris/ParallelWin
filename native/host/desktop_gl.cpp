#include "desktop_gl.hpp"

#if defined(__OHOS__) && !defined(OHOS_PLATFORM)
#define OHOS_PLATFORM
#endif
#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include <cstddef>
#include <thread>

namespace display::gles {
namespace {
struct State {
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;
    EGLConfig config{};
    GLuint program = 0, texture = 0;
    int width = 0, height = 0;
    std::thread::id owner;
};
State state;

bool create_context()
{
    auto& s = state;
    s.owner = std::this_thread::get_id();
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

bool attach(GLenum type, const char* source)
{
    const GLuint shader = glCreateShader(type);
    if (!shader) return false;
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint success = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &success);
    if (success) glAttachShader(state.program, shader);
    glDeleteShader(shader);
    return success;
}

bool setup()
{
    // The top-down BGRA rows are byte-compatible with an RGBA upload.
    // Fetch exact pixels in the shader, including the vertical inversion.
    constexpr const char* vertex = R"(#version 300 es
void main() {
    vec2 corners[3] = vec2[3](vec2(-1,-1), vec2(3,-1), vec2(-1,3));
    gl_Position = vec4(corners[gl_VertexID], 0., 1.);
})";
    constexpr const char* fragment = R"(#version 300 es
precision highp float;
precision highp int;
uniform highp sampler2D desktop;
out vec4 color;
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    p.y = textureSize(desktop, 0).y - 1 - p.y;
    color = vec4(texelFetch(desktop, p, 0).bgr, 1.);
})";
    GLint version = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &version);
    if (version < 3) return false;
    auto& s = state;
    s.program = glCreateProgram();
    if (!s.program || !attach(GL_VERTEX_SHADER, vertex) || !attach(GL_FRAGMENT_SHADER, fragment)) return false;
    glLinkProgram(s.program);
    GLint linked = GL_FALSE;
    glGetProgramiv(s.program, GL_LINK_STATUS, &linked);
    if (!linked) return false;
    glUseProgram(s.program);
    glUniform1i(glGetUniformLocation(s.program, "desktop"), 0);
    glDisable(GL_DITHER);
    return glGetError() == GL_NO_ERROR;
}

bool allocate(int width, int height)
{
    GLint limit = 0, viewport[2]{};
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &limit);
    glGetIntegerv(GL_MAX_VIEWPORT_DIMS, viewport);
    if (width > limit || height > limit || width > viewport[0] || height > viewport[1]) return false;
    auto& s = state;
    if (s.texture) glDeleteTextures(1, &s.texture);
    glGenTextures(1, &s.texture);
    glBindTexture(GL_TEXTURE_2D, s.texture);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    if (!s.texture || glGetError() != GL_NO_ERROR) return false;
    s.width = width;
    s.height = height;
    return true;
}

// Restore both surfaces. ArkUI can have its own EGL context on this thread.
// If a direct restoration fails, release only our binding and retry once
// before switching the desktop back to the CPU.
template<class Action>
Result with_surface(int width, int height, Action action)
{
    auto& s = state;
    if (s.owner != std::this_thread::get_id() || eglQueryAPI() != EGL_OPENGL_ES_API) return Result::Failed;
    const auto context = eglGetCurrentContext();
    const auto display = context == EGL_NO_CONTEXT ? s.display : eglGetCurrentDisplay();
    const auto read = eglGetCurrentSurface(EGL_READ);
    const auto draw = eglGetCurrentSurface(EGL_DRAW);
    if (display == EGL_NO_DISPLAY || !eglMakeCurrent(s.display, s.surface, s.surface, s.context))
        return Result::Failed;
    EGLint w = 0, h = 0;
    const bool matches = eglQuerySurface(s.display, s.surface, EGL_WIDTH, &w) &&
        eglQuerySurface(s.display, s.surface, EGL_HEIGHT, &h) && w == width && h == height;
    const auto result = matches ? action() : Result::Failed;
    if (eglMakeCurrent(display, draw, read, context)) return result;
    eglGetError();
    if (eglGetCurrentContext() == s.context)
        eglMakeCurrent(s.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (context != EGL_NO_CONTEXT) eglMakeCurrent(display, draw, read, context);
    return Result::Failed;
}
}  // namespace

bool detach()
{
    auto& s = state;
    if (s.surface == EGL_NO_SURFACE) return true;
    if (!eglDestroySurface(s.display, s.surface)) return false;
    s.surface = EGL_NO_SURFACE;
    return true;
}

void release()
{
    // The desktop has a private context. Its GL objects die with it. The
    // EGL display may also belong to ArkUI and must remain initialized.
    auto& s = state;
    if (s.context != EGL_NO_CONTEXT && eglGetCurrentContext() == s.context)
        eglMakeCurrent(s.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    detach();
    if (s.context != EGL_NO_CONTEXT) eglDestroyContext(s.display, s.context);
    s = {};
}

Result prepare(NativeWindow* window, int width, int height, const uint8_t* source,
               const pnt_desktop::DamageRegions& updates, uint64_t epoch, bool (*stable)(uint64_t),
               uint64_t& copied_bytes)
{
    auto& s = state;
    if (!window || !source || width < 1 || height < 1 || eglQueryAPI() != EGL_OPENGL_ES_API)
        return Result::Failed;
    if (s.context == EGL_NO_CONTEXT && !create_context()) return Result::Failed;
    if (s.owner != std::this_thread::get_id()) return Result::Failed;
    const bool attaching = s.surface == EGL_NO_SURFACE;
    if (attaching) {
        s.surface = eglCreateWindowSurface(s.display, s.config, reinterpret_cast<EGLNativeWindowType>(window), nullptr);
        if (s.surface == EGL_NO_SURFACE) return Result::Failed;
    }
    return with_surface(width, height, [&] {
        if (attaching && (!eglSwapInterval(s.display, 0) ||
                          glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE))
            return Result::Failed;
        if (!s.program && !setup()) return Result::Failed;
        const bool resized = s.width != width || s.height != height;
        if (resized && !allocate(width, height)) return Result::Failed;
        if (!stable(epoch)) return Result::Changed;

        glPixelStorei(GL_UNPACK_ROW_LENGTH, width);
        const auto upload = [&](pnt_desktop::DamageRect r) {
            const int w = r.right - r.left, h = r.bottom - r.top;
            const auto* p = source + (size_t(r.top) * width + r.left) * 4;
            glTexSubImage2D(GL_TEXTURE_2D, 0, r.left, r.top, w, h, GL_RGBA, GL_UNSIGNED_BYTE, p);
            copied_bytes += uint64_t(w) * h * 4;
        };
        if (resized || !updates.count) upload({0, 0, width, height});
        else for (unsigned i = 0; i < updates.count; ++i) upload(updates.rects[i]);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        if (glGetError() != GL_NO_ERROR) return Result::Failed;

        // No unpack buffer is bound. The upload consumed the client memory
        // before returning, so the producer can resume after this check.
        if (!stable(epoch)) return Result::Changed;
        glViewport(0, 0, width, height);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        return glGetError() == GL_NO_ERROR ? Result::Ready : Result::Failed;
    });
}

bool submit(int width, int height)
{
    auto& s = state;
    if (!s.texture || s.surface == EGL_NO_SURFACE || s.width != width || s.height != height) return false;
    return with_surface(width, height, [&] {
        return eglSwapBuffers(s.display, s.surface) ? Result::Ready : Result::Failed;
    }) == Result::Ready;
}
}  // namespace display::gles
