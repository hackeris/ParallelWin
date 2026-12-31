#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/wglext.h>

#include <array>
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
    std::printf("OPENGL_SAMPLERS_FAIL %s (GL error %#x, Win32 error %#lx)\n", stage, glGetError(), GetLastError());
    return 1;
}

using Pixel = std::array<GLubyte, 4>;

bool pixel(int x, Pixel expected)
{
    Pixel actual{};
    glReadPixels(x, 24, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
    std::printf("Sampler pixel %d: %u %u %u %u\n", x, actual[0], actual[1], actual[2], actual[3]);
    for (size_t i = 0; i < actual.size(); ++i) {
        const int delta = int(actual[i]) - int(expected[i]);
        if (delta < -1 || delta > 1) return false;
    }
    return glGetError() == GL_NO_ERROR;
}

GLuint program()
{
    const auto create_shader = entry<PFNGLCREATESHADERPROC>("glCreateShader");
    const auto shader_source = entry<PFNGLSHADERSOURCEPROC>("glShaderSource");
    const auto compile = entry<PFNGLCOMPILESHADERPROC>("glCompileShader");
    const auto get_shader = entry<PFNGLGETSHADERIVPROC>("glGetShaderiv");
    const auto delete_shader = entry<PFNGLDELETESHADERPROC>("glDeleteShader");
    const auto create_program = entry<PFNGLCREATEPROGRAMPROC>("glCreateProgram");
    const auto attach = entry<PFNGLATTACHSHADERPROC>("glAttachShader");
    const auto link = entry<PFNGLLINKPROGRAMPROC>("glLinkProgram");
    const auto get_program = entry<PFNGLGETPROGRAMIVPROC>("glGetProgramiv");
    if (!create_shader || !shader_source || !compile || !get_shader || !delete_shader ||
        !create_program || !attach || !link || !get_program) return 0;
    const char* vertex = "#version 150\n"
        "void main() { gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0,"
        " gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0); }";
    const char* fragment = "#version 150\n"
        "uniform sampler2D point_source, linear_source; uniform int edges; out vec4 color;"
        "void main() { float x = gl_FragCoord.x; vec2 uv = vec2(0.375, 0.5);"
        "if (edges != 0) uv.x = x < 12.0 ? -0.75 : x < 32.0 ? 0.375 : x < 44.0 ? -0.75 : x < 52.0 ? 0.0 : 1.0;"
        "color = gl_FragCoord.x < 32.0 ? "
        "texture(point_source, uv) : texture(linear_source, uv); }";
    const GLuint result = create_program();
    for (const GLenum stage : {GL_VERTEX_SHADER, GL_FRAGMENT_SHADER}) {
        const GLuint shader = create_shader(stage);
        shader_source(shader, 1, stage == GL_VERTEX_SHADER ? &vertex : &fragment, nullptr);
        compile(shader);
        GLint ok = 0;
        get_shader(shader, GL_COMPILE_STATUS, &ok);
        if (!ok) return 0;
        attach(result, shader);
        delete_shader(shader);
    }
    link(result);
    GLint ok = 0;
    get_program(result, GL_LINK_STATUS, &ok);
    return ok ? result : 0;
}
}

int main(int argc, char** argv)
{
    const bool legacy = argc == 2 && std::strcmp(argv[1], "compat") == 0;
    const int minor = argc == 2 && std::strcmp(argv[1], "core33") == 0 ? 3 : 2;
    const auto window = CreateWindowExW(0, L"STATIC", L"ParallelWin OpenGL samplers", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                       120, 200, 320, 280, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) return fail("create window");
    HDC dc = GetDC(window);
    PIXELFORMATDESCRIPTOR pfd{};
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    const int format = ChoosePixelFormat(dc, &pfd);
    if (!format || !SetPixelFormat(dc, format, &pfd)) return fail("set pixel format");
    HGLRC context = wglCreateContext(dc);
    if (!context || !wglMakeCurrent(dc, context)) return fail("bootstrap context");
    const auto core = entry<PFNWGLCREATECONTEXTATTRIBSARBPROC>("wglCreateContextAttribsARB");
    const int attrs[] = {WGL_CONTEXT_MAJOR_VERSION_ARB, 3, WGL_CONTEXT_MINOR_VERSION_ARB, minor,
                         WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB,
                         WGL_CONTEXT_FLAGS_ARB, WGL_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB, 0};
    if (!legacy) {
        const auto next = core ? core(dc, nullptr, attrs) : nullptr;
        if (!next || !wglMakeCurrent(dc, next)) return fail("create core context");
        wglDeleteContext(context);
        context = next;
    }
    const auto* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
    const auto* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    std::printf("Sampler context %s, renderer %s\n", version ? version : "unknown", renderer ? renderer : "unknown");

    const auto gen = entry<PFNGLGENSAMPLERSPROC>("glGenSamplers");
    const auto erase = entry<PFNGLDELETESAMPLERSPROC>("glDeleteSamplers");
    const auto is_sampler = entry<PFNGLISSAMPLERPROC>("glIsSampler");
    const auto bind = entry<PFNGLBINDSAMPLERPROC>("glBindSampler");
    const auto set_i = entry<PFNGLSAMPLERPARAMETERIPROC>("glSamplerParameteri");
    const auto set_f = entry<PFNGLSAMPLERPARAMETERFPROC>("glSamplerParameterf");
    const auto set_iv = entry<PFNGLSAMPLERPARAMETERIVPROC>("glSamplerParameteriv");
    const auto set_fv = entry<PFNGLSAMPLERPARAMETERFVPROC>("glSamplerParameterfv");
    const auto set_iiv = entry<PFNGLSAMPLERPARAMETERIIVPROC>("glSamplerParameterIiv");
    const auto set_iuiv = entry<PFNGLSAMPLERPARAMETERIUIVPROC>("glSamplerParameterIuiv");
    const auto get_iv = entry<PFNGLGETSAMPLERPARAMETERIVPROC>("glGetSamplerParameteriv");
    const auto get_fv = entry<PFNGLGETSAMPLERPARAMETERFVPROC>("glGetSamplerParameterfv");
    const auto get_iiv = entry<PFNGLGETSAMPLERPARAMETERIIVPROC>("glGetSamplerParameterIiv");
    const auto get_iuiv = entry<PFNGLGETSAMPLERPARAMETERIUIVPROC>("glGetSamplerParameterIuiv");
    const auto get_string_i = entry<PFNGLGETSTRINGIPROC>("glGetStringi");
    const auto active_texture = entry<PFNGLACTIVETEXTUREPROC>("glActiveTexture");
    if (!gen || !erase || !is_sampler || !bind || !set_i || !set_f || !set_iv || !set_fv || !set_iiv || !set_iuiv ||
        !get_iv || !get_fv || !get_iiv || !get_iuiv || !get_string_i || !active_texture) return fail("resolve sampler API");

    GLint extensions = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &extensions);
    bool advertised = false;
    for (GLint i = 0; i < extensions; ++i) {
        const auto* name = reinterpret_cast<const char*>(get_string_i(GL_EXTENSIONS, i));
        advertised |= name && std::strcmp(name, "GL_ARB_sampler_objects") == 0;
    }
    if (!advertised || glGetError() != GL_NO_ERROR) return fail("indexed extension list");
    if (legacy) {
        const auto* names = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
        if (!names || !std::strstr(names, "GL_ARB_sampler_objects")) return fail("compatibility extension list");
    }

    GLuint names[2]{};
    gen(2, names);
    if (!is_sampler(names[0]) || !is_sampler(names[1]) || is_sampler(0)) return fail("sampler names");
    const GLint nearest = GL_NEAREST;
    set_i(names[0], GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    set_iv(names[0], GL_TEXTURE_MAG_FILTER, &nearest);
    set_f(names[0], GL_TEXTURE_LOD_BIAS, 0.5f);
    set_i(names[1], GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    set_i(names[1], GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    GLint mag = 0;
    GLfloat lod = 0;
    get_iv(names[0], GL_TEXTURE_MAG_FILTER, &mag);
    get_fv(names[0], GL_TEXTURE_LOD_BIAS, &lod);
    const std::array<GLfloat, 4> floats{0.25f, 0.5f, 0.75f, 1.0f};
    const std::array<GLint, 4> signed_values{-17, 31, -513, 1024};
    const std::array<GLuint, 4> unsigned_values{128, 4096, 0x80000000u, 0xffffffffu};
    std::array<GLfloat, 4> float_read{};
    std::array<GLint, 4> signed_read{};
    std::array<GLuint, 4> unsigned_read{};
    set_fv(names[0], GL_TEXTURE_BORDER_COLOR, floats.data());
    get_fv(names[0], GL_TEXTURE_BORDER_COLOR, float_read.data());
    set_iiv(names[0], GL_TEXTURE_BORDER_COLOR, signed_values.data());
    get_iiv(names[0], GL_TEXTURE_BORDER_COLOR, signed_read.data());
    set_iuiv(names[0], GL_TEXTURE_BORDER_COLOR, unsigned_values.data());
    get_iuiv(names[0], GL_TEXTURE_BORDER_COLOR, unsigned_read.data());
    if (mag != nearest || lod != 0.5f || float_read != floats ||
        signed_read != signed_values || unsigned_read != unsigned_values || glGetError() != GL_NO_ERROR)
        return fail("sampler parameters");
    get_iv(0, GL_TEXTURE_MAG_FILTER, &mag);
    if (glGetError() != GL_INVALID_OPERATION || mag != nearest) return fail("invalid sampler query");
    set_i(names[0], GL_TEXTURE_BORDER_COLOR, 0);
    if (glGetError() != GL_INVALID_ENUM) return fail("scalar border color rejected");

    const auto gen_vao = entry<PFNGLGENVERTEXARRAYSPROC>("glGenVertexArrays");
    const auto bind_vao = entry<PFNGLBINDVERTEXARRAYPROC>("glBindVertexArray");
    const auto use = entry<PFNGLUSEPROGRAMPROC>("glUseProgram");
    const auto locate = entry<PFNGLGETUNIFORMLOCATIONPROC>("glGetUniformLocation");
    const auto uniform = entry<PFNGLUNIFORM1IPROC>("glUniform1i");
    const GLuint shader = program();
    if (!gen_vao || !bind_vao || !use || !locate || !uniform || !shader) return fail("texture sampling program");
    GLuint vao = 0, texture = 0;
    gen_vao(1, &vao);
    bind_vao(vao);
    use(shader);
    uniform(locate(shader, "point_source"), 0);
    uniform(locate(shader, "linear_source"), 1);
    constexpr GLubyte image[] = {255, 0, 0, 255, 0, 0, 255, 255};
    active_texture(GL_TEXTURE0);
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
    bind(0, names[0]);
    active_texture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, texture);
    bind(1, names[1]);
    GLint active_sampler = 0;
    glGetIntegerv(GL_SAMPLER_BINDING, &active_sampler);
    if (active_sampler != static_cast<GLint>(names[1])) return fail("active sampler binding");
    glViewport(0, 0, 64, 64);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (!pixel(16, {255, 0, 0, 255}) || !pixel(48, {191, 0, 64, 255})) return fail("independent filter sampling");
    // Sampling covers exterior texels, interior texels and both filter edges.
    // A sampler parameter round-trip alone cannot verify the rendered border.
    const GLint edges = locate(shader, "edges");
    const GLfloat green[]{.25f, .75f, .5f, 1};
    const GLfloat pink[]{1, .5f, .75f, 1};
    for (GLuint name : names) set_i(name, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
    set_fv(names[0], GL_TEXTURE_BORDER_COLOR, green);
    set_fv(names[1], GL_TEXTURE_BORDER_COLOR, pink);
    uniform(edges, 1);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    bool correct = pixel(8, {64, 191, 128, 255});
    correct &= pixel(16, {255, 0, 0, 255});
    correct &= pixel(40, {255, 128, 191, 255});
    correct &= pixel(48, {255, 64, 96, 255});
    correct &= pixel(56, {128, 64, 223, 255});
    if (!correct) return fail("custom texture border sampling");
    set_fv(names[1], GL_TEXTURE_BORDER_COLOR, green);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (!pixel(40, {64, 191, 128, 255}) || !pixel(48, {159, 96, 64, 255})) return fail("replace sampler border");
    if (minor >= 3) {
        const GLint swap[]{GL_BLUE, GL_ONE, GL_RED, GL_ALPHA};
        glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, swap);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        if (!pixel(8, {128, 255, 64, 255}) || !pixel(48, {64, 255, 159, 255}))
            return fail("swizzle applies to the border before filtering");
        const GLint normal[]{GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA};
        glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, normal);
    }
    const GLfloat outside[]{-1, 2, .5f, 1};
    set_fv(names[1], GL_TEXTURE_BORDER_COLOR, outside);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (!pixel(48, {128, 128, 64, 255}) || !pixel(56, {0, 128, 191, 255}))
        return fail("clamp normalized border before filtering");
    uniform(edges, 0);
    erase(1, &names[1]);
    glGetIntegerv(GL_SAMPLER_BINDING, &active_sampler);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (active_sampler || is_sampler(names[1]) || !pixel(48, {255, 0, 0, 255}) || !SwapBuffers(dc))
        return fail("revert to texture state after sampler deletion");

    if (!legacy) {
        const auto shared = core(dc, context, attrs);
        if (!shared || !wglMakeCurrent(dc, shared) || !is_sampler(names[0])) return fail("shared sampler name");
        glGetIntegerv(GL_SAMPLER_BINDING, &active_sampler);
        if (active_sampler || !wglMakeCurrent(dc, context) || !wglDeleteContext(shared))
            return fail("separate bindings in shared contexts");
    }
    erase(1, names);
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(context);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    std::puts("OPENGL_SAMPLERS_OK");
    return 0;
}
