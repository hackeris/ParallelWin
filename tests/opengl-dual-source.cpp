#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/wglext.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace {
template<class T> T entry(const char* name)
{
    const auto address = reinterpret_cast<INT_PTR>(wglGetProcAddress(name));
    return address > 3 ? reinterpret_cast<T>(address) : nullptr;
}

int fail(const char* stage)
{
    std::printf("OPENGL_DUAL_SOURCE_FAIL %s (GL error %#x, Win32 error %#lx)\n", stage, glGetError(), GetLastError());
    return 1;
}

using Color = std::array<float, 4>;
constexpr Color background{.125f, .25f, .375f, .625f};
constexpr Color outputs[2] = {{.25f, .5f, .125f, .25f}, {.375f, .125f, .5f, .375f}};
constexpr Color weights[2] = {{.5f, .25f, .75f, .5f}, {.25f, .75f, .5f, .25f}};

GLuint make_program(bool use_primitive_id = false)
{
    const auto create_shader = entry<PFNGLCREATESHADERPROC>("glCreateShader");
    const auto shader_source = entry<PFNGLSHADERSOURCEPROC>("glShaderSource");
    const auto compile = entry<PFNGLCOMPILESHADERPROC>("glCompileShader");
    const auto get_shader = entry<PFNGLGETSHADERIVPROC>("glGetShaderiv");
    const auto shader_log = entry<PFNGLGETSHADERINFOLOGPROC>("glGetShaderInfoLog");
    const auto erase = entry<PFNGLDELETESHADERPROC>("glDeleteShader");
    const auto create_program = entry<PFNGLCREATEPROGRAMPROC>("glCreateProgram");
    const auto attach = entry<PFNGLATTACHSHADERPROC>("glAttachShader");
    const auto bind_color = entry<PFNGLBINDFRAGDATALOCATIONPROC>("glBindFragDataLocation");
    const auto bind_index = entry<PFNGLBINDFRAGDATALOCATIONINDEXEDPROC>("glBindFragDataLocationIndexed");
    const auto get_color = entry<PFNGLGETFRAGDATALOCATIONPROC>("glGetFragDataLocation");
    const auto get_index = entry<PFNGLGETFRAGDATAINDEXPROC>("glGetFragDataIndex");
    const auto link = entry<PFNGLLINKPROGRAMPROC>("glLinkProgram");
    const auto get_program = entry<PFNGLGETPROGRAMIVPROC>("glGetProgramiv");
    const auto program_log = entry<PFNGLGETPROGRAMINFOLOGPROC>("glGetProgramInfoLog");
    if (!create_shader || !shader_source || !compile || !get_shader || !shader_log || !erase ||
        !create_program || !attach || !bind_color || !bind_index || !get_color || !get_index ||
        !link || !get_program || !program_log) return 0;

    const char* vertex = R"(#version 330 core
flat out int primitive;
void main() {
    primitive = gl_VertexID / 3 + gl_InstanceID;
    int c = gl_VertexID % 3;
    gl_Position = vec4(c == 1 ? 3 : -1, c == 2 ? 3 : -1, 0, 1);
})";
    std::string source = "#version 330 core\n";
    source += use_primitive_id ? "#define PRIMITIVE gl_PrimitiveID\n" : "#define PRIMITIVE primitive\n";
    source += R"(flat in int primitive;
out vec4 color;
out vec4 weight;
void main() {
    if (PRIMITIVE == 0) {
        color.rgb = vec3(.25, .5, .125);
        weight = vec4(.5, .25, .75, .5);
        color.a = .25;
        return;
    }
    weight.a = .25;
    color = vec4(.375, .125, .5, .375);
    weight.rgb = vec3(.25, .75, .5);
})";
    const char* fragment = source.c_str();
    const GLuint program = create_program();
    for (const GLenum stage : {GL_VERTEX_SHADER, GL_FRAGMENT_SHADER}) {
        const GLuint shader = create_shader(stage);
        shader_source(shader, 1, stage == GL_VERTEX_SHADER ? &vertex : &fragment, nullptr);
        compile(shader);
        GLint compiled = 0;
        get_shader(shader, GL_COMPILE_STATUS, &compiled);
        if (!compiled) {
            char message[512]{};
            shader_log(shader, sizeof(message), nullptr, message);
            std::printf("OPENGL_DUAL_SOURCE_SHADER %s\n", message);
            return 0;
        }
        attach(program, shader);
        erase(shader);
    }
    bind_color(program, 0, "color");
    bind_index(program, 0, 1, "weight");
    link(program);
    GLint linked = 0;
    get_program(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char message[512]{};
        program_log(program, sizeof(message), nullptr, message);
        std::printf("OPENGL_DUAL_SOURCE_LINK %s\n", message);
        return 0;
    }
    if (get_color(program, "color") != 0 || get_color(program, "weight") != 0 ||
        get_index(program, "color") != 0 || get_index(program, "weight") != 1 ||
        get_index(program, "missing") != -1) return 0;
    return program;
}

int unorm(float value)
{
    return static_cast<int>(std::lround(std::clamp(value, 0.f, 1.f) * 255));
}

bool check_pixel(const char* mode, const std::array<int, 4>& expected)
{
    std::array<GLubyte, 4> result{};
    glReadPixels(15, 15, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, result.data());
    std::printf("OPENGL_DUAL_SOURCE_PIXEL %s RGBA=%u,%u,%u,%u expected=%d,%d,%d,%d\n",
                mode, result[0], result[1], result[2], result[3], expected[0], expected[1], expected[2], expected[3]);
    const GLenum error = glGetError();
    if (error != GL_NO_ERROR) {
        std::printf("OPENGL_DUAL_SOURCE_ERROR %s error=%#x\n", mode, error);
        return false;
    }
    for (size_t i = 0; i < result.size(); ++i)
        if (std::abs(int(result[i]) - expected[i]) > 2) return false;
    return true;
}

using Pixel = std::array<int, 4>;

Pixel cleared()
{
    Pixel stored{};
    for (size_t channel = 0; channel < stored.size(); ++channel)
        stored[channel] = unorm(background[channel]);
    return stored;
}

Pixel blend_pixel(Pixel stored, size_t primitive, const Color* constant = nullptr)
{
    for (size_t channel = 0; channel < stored.size(); ++channel) {
        const bool alpha = channel == 3;
        const float src_factor = constant ? (alpha ? weights[primitive][3] : (*constant)[channel]) : 1.f;
        const float dst_factor = alpha ? (constant ? (*constant)[3] : 1.f - weights[primitive][3]) : weights[primitive][channel];
        stored[channel] = unorm(outputs[primitive][channel] * src_factor + (stored[channel] / 255.f) * dst_factor);
    }
    return stored;
}

Pixel reference(const Color* constant = nullptr)
{
    return blend_pixel(blend_pixel(cleared(), 0, constant), 1, constant);
}

Pixel resolve_four(Pixel one, const Pixel& three)
{
    for (size_t c = 0; c < one.size(); ++c) one[c] = (one[c] + 3 * three[c] + 2) / 4;
    return one;
}

bool multisample(PFNGLBLENDFUNCSEPARATEPROC blend)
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
    GLuint fb[2]{}, textures[2]{};
    gen(2, fb);
    glGenTextures(2, textures);
    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, textures[0]);
    storage(GL_TEXTURE_2D_MULTISAMPLE, 4, GL_RGBA8, 32, 32, GL_TRUE);
    bind(GL_FRAMEBUFFER, fb[0]);
    attach(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D_MULTISAMPLE, textures[0], 0);
    if (status(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return false;
    glBindTexture(GL_TEXTURE_2D, textures[1]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 32, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    bind(GL_FRAMEBUFFER, fb[1]);
    attach(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[1], 0);
    if (status(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return false;

    const auto check = [](const char* stage) {
        const GLenum error = glGetError();
        if (error != GL_NO_ERROR) std::printf("OPENGL_DUAL_SOURCE_ERROR %s error=%#x\n", stage, error);
        return error == GL_NO_ERROR;
    };
    const auto resolve = [&](const char* label, const Pixel& want) {
        bind(GL_READ_FRAMEBUFFER, fb[0]);
        bind(GL_DRAW_FRAMEBUFFER, fb[1]);
        blit(0, 0, 32, 32, 0, 0, 32, 32, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        bind(GL_FRAMEBUFFER, fb[1]);
        return check("resolve") && check_pixel(label, want);
    };
    bind(GL_FRAMEBUFFER, fb[0]);
    glEnable(GL_MULTISAMPLE);
    glEnable(GL_BLEND);
    blend(GL_ONE, GL_SRC1_COLOR, GL_ONE, GL_ONE_MINUS_SRC1_ALPHA);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SAMPLE_MASK);
    mask(0, 1u << 2);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glDisable(GL_SAMPLE_MASK);
    glDrawArrays(GL_TRIANGLES, 3, 3);
    const bool sample_order = resolve("4x sample indices", resolve_four(reference(), blend_pixel(cleared(), 1)));

    bind(GL_FRAMEBUFFER, fb[0]);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    const bool coverage = check("alpha coverage draw") &&
        resolve("4x alpha coverage", resolve_four(blend_pixel(cleared(), 0), cleared()));
    bind(GL_FRAMEBUFFER, 0);
    erase(2, fb);
    glDeleteTextures(2, textures);
    return sample_order && coverage;
}
}

int main(int argc, char** argv)
{
    const auto window = CreateWindowExW(0, L"STATIC", L"ParallelWin OpenGL 3.3", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                       120, 150, 320, 280, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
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
    const HGLRC bootstrap = wglCreateContext(dc);
    if (!bootstrap || !wglMakeCurrent(dc, bootstrap)) return fail("bootstrap context");
    const auto create = entry<PFNWGLCREATECONTEXTATTRIBSARBPROC>("wglCreateContextAttribsARB");
    const int attrs[] = {WGL_CONTEXT_MAJOR_VERSION_ARB, 3, WGL_CONTEXT_MINOR_VERSION_ARB, 3,
                         WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB,
                         WGL_CONTEXT_FLAGS_ARB, WGL_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB, 0};
    const auto context = create ? create(dc, nullptr, attrs) : nullptr;
    if (!context || !wglMakeCurrent(dc, context)) return fail("create OpenGL 3.3 Core context");
    wglDeleteContext(bootstrap);
    GLint major = 0, minor = 0, profile = 0, flags = 0, dual_buffers = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    glGetIntegerv(GL_CONTEXT_PROFILE_MASK, &profile);
    glGetIntegerv(GL_CONTEXT_FLAGS, &flags);
    glGetIntegerv(GL_MAX_DUAL_SOURCE_DRAW_BUFFERS, &dual_buffers);
    const auto* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    std::printf("OPENGL_DUAL_SOURCE_CONTEXT %d.%d profile=%#x flags=%#x targets=%d renderer=%s\n",
                major, minor, profile, flags, dual_buffers, renderer ? renderer : "");
    if (major < 3 || (major == 3 && minor < 3) || profile != GL_CONTEXT_CORE_PROFILE_BIT ||
        !(flags & GL_CONTEXT_FLAG_FORWARD_COMPATIBLE_BIT) || dual_buffers < 1)
        return fail("reported context capabilities");
    const auto get_string_i = entry<PFNGLGETSTRINGIPROC>("glGetStringi");
    if (!get_string_i) return fail("resolve extension query");
    GLint count = 0;
    bool advertised = false;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    for (GLint i = 0; i < count; ++i) {
        const auto* name = reinterpret_cast<const char*>(get_string_i(GL_EXTENSIONS, i));
        advertised |= name && std::strcmp(name, "GL_ARB_blend_func_extended") == 0;
    }
    if (!advertised) return fail("advertise dual source");
    const auto gen_vao = entry<PFNGLGENVERTEXARRAYSPROC>("glGenVertexArrays");
    const auto bind_vao = entry<PFNGLBINDVERTEXARRAYPROC>("glBindVertexArray");
    const auto use = entry<PFNGLUSEPROGRAMPROC>("glUseProgram");
    const auto blend = entry<PFNGLBLENDFUNCSEPARATEPROC>("glBlendFuncSeparate");
    const auto set_constant = entry<PFNGLBLENDCOLORPROC>("glBlendColor");
    const GLuint program = make_program();
    if (!gen_vao || !bind_vao || !use || !blend || !set_constant || !program) return fail("compile and bind shader outputs");
    GLuint vao = 0;
    gen_vao(1, &vao);
    bind_vao(vao);
    use(program);
    glViewport(0, 0, 32, 32);
    glClearColor(background[0], background[1], background[2], background[3]);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_BLEND);
    blend(GL_ONE, GL_SRC1_COLOR, GL_ONE, GL_ONE_MINUS_SRC1_ALPHA);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    if (!check_pixel("same draw", reference())) return fail("dual source with overlap");
    const auto arrays = entry<PFNGLDRAWARRAYSINSTANCEDPROC>("glDrawArraysInstanced");
    const auto elements = entry<PFNGLDRAWELEMENTSINSTANCEDPROC>("glDrawElementsInstanced");
    const auto gen_buffers = entry<PFNGLGENBUFFERSPROC>("glGenBuffers");
    const auto bind_buffer = entry<PFNGLBINDBUFFERPROC>("glBindBuffer");
    const auto buffer_data = entry<PFNGLBUFFERDATAPROC>("glBufferData");
    if (!arrays || !elements || !gen_buffers || !bind_buffer || !buffer_data) return fail("resolve instanced drawing");
    glClear(GL_COLOR_BUFFER_BIT);
    arrays(GL_TRIANGLES, 0, 3, 2);
    if (!check_pixel("two instances", reference())) return fail("preserve instance ID");
    GLuint ibo = 0;
    gen_buffers(1, &ibo);
    bind_buffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
    // A sentinel before the first index catches draws that silently lose the byte offset.
    const GLushort indices[]{7, 0, 1, 2, 3, 4, 5};
    buffer_data(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices, GL_STATIC_DRAW);
    const auto start = reinterpret_cast<const void*>(sizeof(GLushort));
    glClear(GL_COLOR_BUFFER_BIT);
    elements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, start, 2);
    if (!check_pixel("indexed instances", reference())) return fail("indexed instance overlap");
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, start);
    if (!check_pixel("indexed draw", reference())) return fail("indexed primitive overlap");
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    if (!check_pixel("triangle strip", reference())) return fail("strip order");
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_SHORT, start);
    if (!check_pixel("indexed triangle strip", reference())) return fail("indexed strip order");
    const GLushort fan[]{0, 1, 2, 4};
    buffer_data(GL_ELEMENT_ARRAY_BUFFER, sizeof(fan), fan, GL_STATIC_DRAW);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawElements(GL_TRIANGLE_FAN, 4, GL_UNSIGNED_SHORT, nullptr);
    if (!check_pixel("indexed triangle fan", reference())) return fail("indexed fan order");
    bind_buffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    const GLuint primitive_program = make_program(true);
    if (!primitive_program) return fail("compile primitive ID shader");
    use(primitive_program);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    if (!check_pixel("fragment primitive ID", reference())) return fail("preserve primitive ID");
    use(program);
    blend(GL_CONSTANT_COLOR, GL_SRC1_COLOR, GL_SRC1_ALPHA, GL_CONSTANT_ALPHA);
    for (const Color constant : {Color{.25f, .5f, .75f, 1.f}, Color{.75f, .5f, .25f, .5f}}) {
        glClear(GL_COLOR_BUFFER_BIT);
        set_constant(constant[0], constant[1], constant[2], constant[3]);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        if (!check_pixel("constant", reference(&constant))) return fail("update blend constant");
    }
    glClear(GL_COLOR_BUFFER_BIT);
    glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_TRUE);
    blend(GL_ONE, GL_SRC1_COLOR, GL_ONE, GL_ONE_MINUS_SRC1_ALPHA);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    auto masked = reference();
    masked[1] = cleared()[1];
    if (!check_pixel("color mask", masked)) return fail("preserve disabled channel");
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_BLEND);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    if (!check_pixel("blend disabled", {96, 32, 128, 96}) || !SwapBuffers(dc))
        return fail("draw without second output and present");
    if (argc == 2 && std::strcmp(argv[1], "msaa") == 0 && !multisample(blend))
        return fail("multisample dual source");
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(context);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    std::puts("OPENGL_DUAL_SOURCE_OK");
    return 0;
}
