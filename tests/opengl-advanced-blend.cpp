#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/wglext.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {
template<class T> T entry(const char* name)
{
    const auto address = reinterpret_cast<INT_PTR>(wglGetProcAddress(name));
    return address > 3 ? reinterpret_cast<T>(address) : nullptr;
}

int fail(const char* stage)
{
    std::printf("OPENGL_ADVANCED_BLEND_FAIL %s (GL error %#x, Win32 error %#lx)\n", stage, glGetError(), GetLastError());
    return 1;
}

GLuint make_program()
{
    const auto create_shader = entry<PFNGLCREATESHADERPROC>("glCreateShader");
    const auto shader_source = entry<PFNGLSHADERSOURCEPROC>("glShaderSource");
    const auto compile = entry<PFNGLCOMPILESHADERPROC>("glCompileShader");
    const auto get_shader = entry<PFNGLGETSHADERIVPROC>("glGetShaderiv");
    const auto get_log = entry<PFNGLGETSHADERINFOLOGPROC>("glGetShaderInfoLog");
    const auto erase = entry<PFNGLDELETESHADERPROC>("glDeleteShader");
    const auto create_program = entry<PFNGLCREATEPROGRAMPROC>("glCreateProgram");
    const auto attach = entry<PFNGLATTACHSHADERPROC>("glAttachShader");
    const auto link = entry<PFNGLLINKPROGRAMPROC>("glLinkProgram");
    const auto get_program = entry<PFNGLGETPROGRAMIVPROC>("glGetProgramiv");
    if (!create_shader || !shader_source || !compile || !get_shader || !get_log || !erase ||
        !create_program || !attach || !link || !get_program) return 0;
    const char* vertex = R"(#version 150
        flat out int primitive;
        void main() {
            primitive = gl_VertexID / 3;
            int corner = gl_VertexID % 3;
            gl_Position = vec4(corner == 1 ? 3 : -1, corner == 2 ? 3 : -1, 0, 1);
        }
    )";
    const char* fragment = R"(#version 150
        #extension GL_KHR_blend_equation_advanced : require
        layout(blend_support_all_equations) out;
        flat in int primitive;
        out vec4 color;
        void main() {
            color = primitive == 0 ? vec4(0.5, 0.75, 0.25, 1) : vec4(0.25, 0.5, 0.75, 1);
        }
    )";
    const GLuint program = create_program();
    for (const GLenum stage : {GL_VERTEX_SHADER, GL_FRAGMENT_SHADER}) {
        const GLuint shader = create_shader(stage);
        shader_source(shader, 1, stage == GL_VERTEX_SHADER ? &vertex : &fragment, nullptr);
        compile(shader);
        GLint compiled = 0;
        get_shader(shader, GL_COMPILE_STATUS, &compiled);
        if (!compiled) {
            char message[512]{};
            get_log(shader, sizeof(message), nullptr, message);
            std::printf("OPENGL_ADVANCED_BLEND_SHADER %s\n", message);
            return 0;
        }
        attach(program, shader);
        erase(shader);
    }
    link(program);
    GLint linked = 0;
    get_program(program, GL_LINK_STATUS, &linked);
    return linked ? program : 0;
}

bool pixel(const char* stage, const std::array<int, 4>& expected)
{
    std::array<GLubyte, 4> rgba{};
    glReadPixels(15, 15, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    std::printf("OPENGL_ADVANCED_BLEND_PIXEL %s rgba=%u,%u,%u,%u expected=%d,%d,%d,%d\n",
                stage, rgba[0], rgba[1], rgba[2], rgba[3], expected[0], expected[1], expected[2], expected[3]);
    for (size_t i = 0; i < rgba.size(); ++i)
        if (std::abs(int(rgba[i]) - expected[i]) > 2) return false;
    return glGetError() == GL_NO_ERROR;
}

bool multisample(PFNGLBLENDEQUATIONPROC blend_equation)
{
    const auto gen = entry<PFNGLGENFRAMEBUFFERSPROC>("glGenFramebuffers");
    const auto bind = entry<PFNGLBINDFRAMEBUFFERPROC>("glBindFramebuffer");
    const auto erase = entry<PFNGLDELETEFRAMEBUFFERSPROC>("glDeleteFramebuffers");
    const auto attach = entry<PFNGLFRAMEBUFFERTEXTURE2DPROC>("glFramebufferTexture2D");
    const auto status = entry<PFNGLCHECKFRAMEBUFFERSTATUSPROC>("glCheckFramebufferStatus");
    const auto storage = entry<PFNGLTEXIMAGE2DMULTISAMPLEPROC>("glTexImage2DMultisample");
    const auto blit = entry<PFNGLBLITFRAMEBUFFERPROC>("glBlitFramebuffer");
    const auto mask = entry<PFNGLSAMPLEMASKIPROC>("glSampleMaski");
    if (!gen || !bind || !erase || !attach || !status || !storage || !blit || !mask) return false;
    const auto check = [](const char* stage) {
        const GLenum error = glGetError();
        if (error != GL_NO_ERROR) std::printf("OPENGL_ADVANCED_BLEND_MSAA %s error=%#x\n", stage, error);
        return error == GL_NO_ERROR;
    };

    GLuint fb[2]{}, textures[2]{};
    gen(2, fb);
    glGenTextures(2, textures);
    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, textures[0]);
    storage(GL_TEXTURE_2D_MULTISAMPLE, 4, GL_RGBA8, 32, 32, GL_TRUE);
    bind(GL_FRAMEBUFFER, fb[0]);
    attach(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D_MULTISAMPLE, textures[0], 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    if (status(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE || !check("multisample framebuffer")) return false;
    glBindTexture(GL_TEXTURE_2D, textures[1]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 32, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    bind(GL_FRAMEBUFFER, fb[1]);
    attach(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[1], 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    if (status(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE || !check("resolve framebuffer")) return false;

    bind(GL_FRAMEBUFFER, fb[0]);
    glEnable(GL_MULTISAMPLE);
    glEnable(GL_BLEND_ADVANCED_COHERENT_KHR);
    glClear(GL_COLOR_BUFFER_BIT);
    blend_equation(GL_MULTIPLY_KHR);
    if (!check("clear and set blend equation")) return false;
    // Give sample two its own color before drawing over all four samples.
    glEnable(GL_SAMPLE_MASK);
    mask(0, 1u << 2);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glDisable(GL_SAMPLE_MASK);
    glDrawArrays(GL_TRIANGLES, 3, 3);
    if (!check("draw")) return false;
    bind(GL_READ_FRAMEBUFFER, fb[0]);
    bind(GL_DRAW_FRAMEBUFFER, fb[1]);
    blit(0, 0, 32, 32, 0, 0, 32, 32, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    if (!check("blit")) return false;
    bind(GL_FRAMEBUFFER, fb[1]);
    GLint samples = -1, read_framebuffer = -1, read_buffer = -1;
    glGetIntegerv(GL_SAMPLES, &samples);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_framebuffer);
    glGetIntegerv(GL_READ_BUFFER, &read_buffer);
    if (samples || read_framebuffer != static_cast<GLint>(fb[1]) || read_buffer != GL_COLOR_ATTACHMENT0 || !check("read framebuffer")) {
        std::printf("OPENGL_ADVANCED_BLEND_MSAA read=%d expected=%u buffer=%#x samples=%d\n",
                    read_framebuffer, fb[1], read_buffer, samples);
        return false;
    }
    const bool ok = pixel("4x multisample resolve", {45, 48, 93, 255});
    bind(GL_FRAMEBUFFER, 0);
    erase(2, fb);
    glDeleteTextures(2, textures);
    return ok;
}
}

int main(int argc, char** argv)
{
    const bool compatibility = argc == 2 && std::strcmp(argv[1], "compat") == 0;
    const auto window = CreateWindowExW(0, L"STATIC", L"ParallelWin OpenGL advanced blend", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                       120, 180, 320, 280, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) return fail("create window");
    const HDC dc = GetDC(window);
    PIXELFORMATDESCRIPTOR pfd{};
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    const int format = ChoosePixelFormat(dc, &pfd);
    if (!format || !SetPixelFormat(dc, format, &pfd)) return fail("set pixel format");
    const auto bootstrap = wglCreateContext(dc);
    if (!bootstrap || !wglMakeCurrent(dc, bootstrap)) return fail("bootstrap context");
    const auto create = entry<PFNWGLCREATECONTEXTATTRIBSARBPROC>("wglCreateContextAttribsARB");
    const int attrs[] = {WGL_CONTEXT_MAJOR_VERSION_ARB, 3, WGL_CONTEXT_MINOR_VERSION_ARB, 2,
                         WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB, 0};
    HGLRC context = bootstrap;
    if (!compatibility) {
        context = create ? create(dc, nullptr, attrs) : nullptr;
        if (!context || !wglMakeCurrent(dc, context)) return fail("create core context");
        wglDeleteContext(bootstrap);
    }

    const auto get_string_i = entry<PFNGLGETSTRINGIPROC>("glGetStringi");
    const auto blend_equation = entry<PFNGLBLENDEQUATIONPROC>("glBlendEquation");
    const auto barrier = entry<PFNGLBLENDBARRIERKHRPROC>("glBlendBarrierKHR");
    const auto gen_vao = entry<PFNGLGENVERTEXARRAYSPROC>("glGenVertexArrays");
    const auto bind_vao = entry<PFNGLBINDVERTEXARRAYPROC>("glBindVertexArray");
    const auto use = entry<PFNGLUSEPROGRAMPROC>("glUseProgram");
    if (!get_string_i || !blend_equation || !barrier || !gen_vao || !bind_vao || !use) return fail("resolve blend functions");
    GLint count = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    bool advanced = false, coherent = false;
    for (GLint i = 0; i < count; ++i) {
        const auto* name = reinterpret_cast<const char*>(get_string_i(GL_EXTENSIONS, i));
        advanced |= name && std::strcmp(name, "GL_KHR_blend_equation_advanced") == 0;
        coherent |= name && std::strcmp(name, "GL_KHR_blend_equation_advanced_coherent") == 0;
    }
    if (!advanced || !coherent) return fail("advertise coherent blend extensions");
    if (compatibility) {
        const auto* names = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
        if (!names || !std::strstr(names, "GL_KHR_blend_equation_advanced GL_KHR_blend_equation_advanced_coherent"))
            return fail("compatibility extension string");
    }

    const GLuint program = make_program();
    if (!program) return fail("compile advanced blend shaders");
    GLuint vao = 0;
    gen_vao(1, &vao);
    bind_vao(vao);
    use(program);
    glViewport(0, 0, 32, 32);
    glEnable(GL_BLEND);
    glEnable(GL_BLEND_ADVANCED_COHERENT_KHR);
    glClearColor(0.8f, 0.4f, 0.6f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
    blend_equation(GL_MULTIPLY_KHR);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    if (!pixel("overlapping primitives", {26, 38, 29, 255})) return fail("coherent multiply");

    glDisable(GL_BLEND_ADVANCED_COHERENT_KHR);
    glClear(GL_COLOR_BUFFER_BIT);
    blend_equation(GL_SCREEN_KHR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    barrier();
    glDrawArrays(GL_TRIANGLES, 3, 3);
    if (!pixel("explicit blend barrier", {236, 236, 236, 255})) return fail("screen after barrier");
    if (!SwapBuffers(dc)) return fail("present");
    if (argc == 2 && std::strcmp(argv[1], "msaa") == 0 && !multisample(blend_equation))
        return fail("multisample multiply");
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(context);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    std::puts("OPENGL_ADVANCED_BLEND_OK");
    return 0;
}
