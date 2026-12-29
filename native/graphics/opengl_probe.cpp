#include "opengl_probe.hpp"

#include "opengl_egl.hpp"
#include <GL/glcorearb.h>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {
constexpr EGLint side = 16;

using hondows::gl::Egl;

struct Surface {
    const Egl& egl;
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface pbuffer = EGL_NO_SURFACE;
    bool current = false;
    int shader_version = 0;

    ~Surface()
    {
        if (display == EGL_NO_DISPLAY) return;
        if (current) egl.make_current(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (pbuffer != EGL_NO_SURFACE) egl.destroy_surface(display, pbuffer);
        if (context != EGL_NO_CONTEXT) egl.destroy_context(display, context);
        egl.terminate(display);
    }

    const char* open(FILE* log)
    {
        display = egl.get_platform_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
        if (display == EGL_NO_DISPLAY || !egl.initialize(display, nullptr, nullptr)) return "eglInitialize";
        if (!egl.bind_api(EGL_OPENGL_API)) return "eglBindAPI(EGL_OPENGL_API)";
        const EGLint config_attrs[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
                                      EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
        EGLConfig config = nullptr;
        EGLint count = 0;
        if (!egl.choose_config(display, config_attrs, &config, 1, &count) || !count) return "eglChooseConfig";
        for (const auto minor : {3, 2}) {
            const EGLint context_attrs[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, minor,
                                            EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE};
            context = egl.create_context(display, config, EGL_NO_CONTEXT, context_attrs);
            if (context != EGL_NO_CONTEXT) {
                shader_version = minor == 3 ? 330 : 150;
                break;
            }
            if (minor == 3)
                std::fprintf(log, "OpenGL 3.3 Core: eglCreateContext failed (EGL 0x%x)\n", egl.get_error());
        }
        if (context == EGL_NO_CONTEXT) {
            egl.get_error();
            const EGLint defaults[] = {EGL_NONE};
            context = egl.create_context(display, config, EGL_NO_CONTEXT, defaults);
            shader_version = 120;
        }
        if (context == EGL_NO_CONTEXT) return "eglCreateContext";
        const EGLint surface_attrs[] = {EGL_WIDTH, side, EGL_HEIGHT, side, EGL_NONE};
        pbuffer = egl.create_pbuffer(display, config, surface_attrs);
        if (pbuffer == EGL_NO_SURFACE) return "eglCreatePbufferSurface";
        current = egl.make_current(display, pbuffer, pbuffer, context);
        return current ? nullptr : "eglMakeCurrent";
    }
};

template<typename T> T entry(const Egl& egl, const char* name)
{
    return reinterpret_cast<T>(egl.get_proc(name));
}

bool draw_triangle(FILE* log, const Egl& egl, int shader_version)
{
    const bool core = shader_version >= 150;
    const auto create_shader = entry<PFNGLCREATESHADERPROC>(egl, "glCreateShader");
    const auto shader_source = entry<PFNGLSHADERSOURCEPROC>(egl, "glShaderSource");
    const auto compile = entry<PFNGLCOMPILESHADERPROC>(egl, "glCompileShader");
    const auto shader_status = entry<PFNGLGETSHADERIVPROC>(egl, "glGetShaderiv");
    const auto create_program = entry<PFNGLCREATEPROGRAMPROC>(egl, "glCreateProgram");
    const auto attach = entry<PFNGLATTACHSHADERPROC>(egl, "glAttachShader");
    const auto link = entry<PFNGLLINKPROGRAMPROC>(egl, "glLinkProgram");
    const auto program_status = entry<PFNGLGETPROGRAMIVPROC>(egl, "glGetProgramiv");
    const auto use = entry<PFNGLUSEPROGRAMPROC>(egl, "glUseProgram");
    const auto gen_vao = entry<PFNGLGENVERTEXARRAYSPROC>(egl, "glGenVertexArrays");
    const auto bind_vao = entry<PFNGLBINDVERTEXARRAYPROC>(egl, "glBindVertexArray");
    const auto locate_attribute = entry<PFNGLGETATTRIBLOCATIONPROC>(egl, "glGetAttribLocation");
    const auto enable_attribute = entry<PFNGLENABLEVERTEXATTRIBARRAYPROC>(egl, "glEnableVertexAttribArray");
    const auto vertex_attribute = entry<PFNGLVERTEXATTRIBPOINTERPROC>(egl, "glVertexAttribPointer");
    const auto gen_buffers = entry<PFNGLGENBUFFERSPROC>(egl, "glGenBuffers");
    const auto bind_buffer = entry<PFNGLBINDBUFFERPROC>(egl, "glBindBuffer");
    const auto buffer_data = entry<PFNGLBUFFERDATAPROC>(egl, "glBufferData");
    const auto viewport = entry<PFNGLVIEWPORTPROC>(egl, "glViewport");
    const auto draw = entry<PFNGLDRAWARRAYSPROC>(egl, "glDrawArrays");
    if (!create_shader || !shader_source || !compile || !shader_status || !create_program ||
        !attach || !link || !program_status || !use || !viewport || !draw || !locate_attribute ||
        !enable_attribute || !vertex_attribute || !gen_buffers || !bind_buffer || !buffer_data ||
        (core && (!gen_vao || !bind_vao))) return false;

    const auto program = create_program();
    const auto version = "#version " + std::to_string(shader_version) + (core ? " core\n" : "\n");
    const auto vertex_source = version + (core ? "in" : "attribute") +
        " vec2 point; void main() { gl_Position = vec4(point, 0.0, 1.0); }";
    const auto fragment_source = version + (core
        ? "out vec4 color; void main() { color = vec4(0.0, 1.0, 0.0, 1.0); }"
        : "void main() { gl_FragColor = vec4(0.0, 1.0, 0.0, 1.0); }");
    for (const auto stage : {GL_VERTEX_SHADER, GL_FRAGMENT_SHADER}) {
        const auto shader = create_shader(stage);
        const auto* source = stage == GL_VERTEX_SHADER ? vertex_source.c_str() : fragment_source.c_str();
        shader_source(shader, 1, &source, nullptr);
        compile(shader);
        GLint compiled = GL_FALSE;
        shader_status(shader, GL_COMPILE_STATUS, &compiled);
        if (!compiled) {
            std::fprintf(log, "Could not compile GLSL %d shader 0x%x\n", shader_version, stage);
            return false;
        }
        attach(program, shader);
    }
    link(program);
    GLint linked = GL_FALSE;
    program_status(program, GL_LINK_STATUS, &linked);
    if (!linked) return false;

    if (core) {
        GLuint vao = 0;
        gen_vao(1, &vao);
        bind_vao(vao);
    }
    const auto location = locate_attribute(program, "point");
    if (location < 0) return false;
    constexpr GLfloat points[] = {-1, -1, 1, -1, -1, 1};
    GLuint buffer = 0;
    gen_buffers(1, &buffer);
    bind_buffer(GL_ARRAY_BUFFER, buffer);
    buffer_data(GL_ARRAY_BUFFER, sizeof(points), points, GL_STATIC_DRAW);
    vertex_attribute(location, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    enable_attribute(location);
    use(program);
    viewport(0, 0, side, side);
    draw(GL_TRIANGLES, 0, 3);
    return true;
}

bool verify_pixels(FILE* log, const Egl& egl, int shader_version)
{
    const auto get_string = entry<PFNGLGETSTRINGPROC>(egl, "glGetString");
    const auto clear_color = entry<PFNGLCLEARCOLORPROC>(egl, "glClearColor");
    const auto clear = entry<PFNGLCLEARPROC>(egl, "glClear");
    const auto read_pixels = entry<PFNGLREADPIXELSPROC>(egl, "glReadPixels");
    const auto get_error = entry<PFNGLGETERRORPROC>(egl, "glGetError");
    if (!get_string || !clear_color || !clear || !read_pixels || !get_error) return false;

    const auto* renderer = reinterpret_cast<const char*>(get_string(GL_RENDERER));
    const auto* version = reinterpret_cast<const char*>(get_string(GL_VERSION));
    if (!renderer || !version) return false;
    std::fprintf(log, "Desktop OpenGL %s | %s\n", version, renderer);
    if (!std::strstr(renderer, "zink") || std::strstr(renderer, "llvmpipe") ||
        std::strstr(renderer, "lavapipe") || std::strstr(renderer, "softpipe")) return false;
    clear_color(1, 0, 0, 1);
    clear(GL_COLOR_BUFFER_BIT);
    if (!draw_triangle(log, egl, shader_version)) return false;

    std::array<uint8_t, 4> inside{}, outside{};
    read_pixels(3, 3, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, inside.data());
    read_pixels(12, 12, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, outside.data());
    constexpr std::array<uint8_t, 4> green{0, 255, 0, 255}, red{255, 0, 0, 255};
    return get_error() == GL_NO_ERROR && inside == green && outside == red;
}

}

bool probe_zink(FILE* log)
{
    setenv("MESA_LOADER_DRIVER_OVERRIDE", "zink", 1);
    void* library = dlopen("libEGL_hondows.so", RTLD_LOCAL | RTLD_NOW);
    if (!library) return false;
    const Egl egl{library};
    if (!egl.usable(true)) return false;
    Surface gl{egl};
    if (const auto* error = gl.open(log)) {
        std::fprintf(log, "Zink: %s failed (EGL 0x%x)\n", error, egl.get_error());
        return false;
    }
    const bool matches = verify_pixels(log, egl, gl.shader_version);
    std::fprintf(log, "Zink pbuffer readback: %s\n", matches ? "passed" : "failed");
    return matches;
}
