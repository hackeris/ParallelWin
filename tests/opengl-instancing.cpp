#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/wglext.h>

#include <array>
#include <cstdio>
#include <cstring>

namespace {
template<typename T>
T entry(const char* name)
{
    const auto value = reinterpret_cast<INT_PTR>(wglGetProcAddress(name));
    return value > 3 ? reinterpret_cast<T>(value) : nullptr;
}

int fail(const char* stage)
{
    std::printf("OPENGL_INSTANCING_FAIL %s (GL error %#x)\n", stage, glGetError());
    return 1;
}

GLuint make_program(bool compat)
{
    const auto make_shader = entry<PFNGLCREATESHADERPROC>("glCreateShader");
    const auto source = entry<PFNGLSHADERSOURCEPROC>("glShaderSource");
    const auto compile = entry<PFNGLCOMPILESHADERPROC>("glCompileShader");
    const auto shader_status = entry<PFNGLGETSHADERIVPROC>("glGetShaderiv");
    const auto shader_log = entry<PFNGLGETSHADERINFOLOGPROC>("glGetShaderInfoLog");
    const auto delete_shader = entry<PFNGLDELETESHADERPROC>("glDeleteShader");
    const auto make = entry<PFNGLCREATEPROGRAMPROC>("glCreateProgram");
    const auto attach = entry<PFNGLATTACHSHADERPROC>("glAttachShader");
    const auto bind = entry<PFNGLBINDATTRIBLOCATIONPROC>("glBindAttribLocation");
    const auto link = entry<PFNGLLINKPROGRAMPROC>("glLinkProgram");
    const auto program_status = entry<PFNGLGETPROGRAMIVPROC>("glGetProgramiv");
    if (!make_shader || !source || !compile || !shader_status || !shader_log || !delete_shader ||
        !make || !attach || !bind || !link || !program_status) return 0;

    const char* vertex[] = {
        compat ? "#version 330 compatibility\n#define POSITION gl_Vertex.xy\n" :
                 "#version 330 core\nin vec2 position;\n#define POSITION position\n",
        R"(
in float group;
in vec4 tint;
uniform ivec2 mask;
flat out vec4 paint;
void main() {
    vec2 offset = vec2(-.75 + .5 * float(gl_InstanceID), 0);
    gl_Position = vec4(POSITION + offset, 0, 1);
    paint = vec4(group, 1.0 - group, tint.b * float(mask.y), 1);
}
)",
    };
    const char* fragment = R"(#version 330
flat in vec4 paint;
out vec4 pixel;
void main() { pixel = paint; }
)";
    const GLuint program = make();
    for (const auto stage : {GL_VERTEX_SHADER, GL_FRAGMENT_SHADER}) {
        const GLuint shader = make_shader(stage);
        if (stage == GL_VERTEX_SHADER) source(shader, 2, vertex, nullptr);
        else source(shader, 1, &fragment, nullptr);
        compile(shader);
        GLint ok = 0;
        shader_status(shader, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char message[512]{};
            shader_log(shader, sizeof(message), nullptr, message);
            std::puts(message);
            return 0;
        }
        attach(program, shader);
        delete_shader(shader);
    }
    bind(program, 0, "position");
    bind(program, 5, "group");
    bind(program, 6, "tint");
    link(program);
    GLint ok = 0;
    program_status(program, GL_LINK_STATUS, &ok);
    return ok ? program : 0;
}

bool pixels(bool drawn)
{
    for (int i = 0; i < 4; ++i) {
        std::array<GLubyte, 4> pixel{};
        glReadPixels(8 + i * 16, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
        const int blue = pixel[2];
        if (pixel[0] != (drawn && i < 2 ? 255 : 0) ||
            pixel[1] != (drawn && i >= 2 ? 255 : 0) ||
            (drawn ? (blue < 63 || blue > 64) : blue != 0)) {
            std::printf("OPENGL_INSTANCING_PIXEL %d RGB=%u,%u,%u\n", i, pixel[0], pixel[1], pixel[2]);
            return false;
        }
    }
    return glGetError() == GL_NO_ERROR;
}
}

int main(int argc, char** argv)
{
    const bool compat = argc == 2 && std::strcmp(argv[1], "compat") == 0;
    const HWND window = CreateWindowW(L"STATIC", L"OpenGL instancing", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                      100, 100, 160, 140, nullptr, nullptr, nullptr, nullptr);
    const HDC dc = GetDC(window);
    PIXELFORMATDESCRIPTOR format{};
    format.nSize = sizeof(format);
    format.nVersion = 1;
    format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    format.iPixelType = PFD_TYPE_RGBA;
    format.cColorBits = 24;
    if (!window || !dc || !SetPixelFormat(dc, ChoosePixelFormat(dc, &format), &format)) return fail("pixel format");
    const HGLRC legacy = wglCreateContext(dc);
    if (!legacy || !wglMakeCurrent(dc, legacy)) return fail("legacy context");
    const auto create = entry<PFNWGLCREATECONTEXTATTRIBSARBPROC>("wglCreateContextAttribsARB");
    const int attributes[] = {WGL_CONTEXT_MAJOR_VERSION_ARB, 3, WGL_CONTEXT_MINOR_VERSION_ARB, 3,
        WGL_CONTEXT_PROFILE_MASK_ARB, compat ? WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB :
                                               WGL_CONTEXT_CORE_PROFILE_BIT_ARB, 0};
    const HGLRC context = create ? create(dc, nullptr, attributes) : nullptr;
    if (!context || !wglMakeCurrent(dc, context) || !wglDeleteContext(legacy)) return fail("3.3 context");

    const auto arrays = entry<PFNGLDRAWARRAYSINSTANCEDPROC>("glDrawArraysInstancedARB");
    const auto elements = entry<PFNGLDRAWELEMENTSINSTANCEDPROC>("glDrawElementsInstanced");
    const auto base_elements = entry<PFNGLDRAWELEMENTSINSTANCEDBASEVERTEXPROC>("glDrawElementsInstancedBaseVertex");
    const auto divisor = entry<PFNGLVERTEXATTRIBDIVISORPROC>("glVertexAttribDivisorARB");
    const auto get_divisor = entry<PFNGLGETVERTEXATTRIBIVPROC>("glGetVertexAttribiv");
    const auto get_attrib = entry<PFNGLGETVERTEXATTRIBDVPROC>("glGetVertexAttribdv");
    const auto attrib = entry<PFNGLVERTEXATTRIB4FVPROC>("glVertexAttrib4fv");
    const auto gen_vao = entry<PFNGLGENVERTEXARRAYSPROC>("glGenVertexArrays");
    const auto bind_vao = entry<PFNGLBINDVERTEXARRAYPROC>("glBindVertexArray");
    const auto gen_buffers = entry<PFNGLGENBUFFERSPROC>("glGenBuffers");
    const auto bind_buffer = entry<PFNGLBINDBUFFERPROC>("glBindBuffer");
    const auto upload = entry<PFNGLBUFFERDATAPROC>("glBufferData");
    const auto pointer = entry<PFNGLVERTEXATTRIBPOINTERPROC>("glVertexAttribPointer");
    const auto enable = entry<PFNGLENABLEVERTEXATTRIBARRAYPROC>("glEnableVertexAttribArray");
    const auto use = entry<PFNGLUSEPROGRAMPROC>("glUseProgram");
    const auto location = entry<PFNGLGETUNIFORMLOCATIONPROC>("glGetUniformLocation");
    const auto uniform = entry<PFNGLUNIFORM2IVPROC>("glUniform2iv");
    if (!arrays || !elements || !base_elements || !divisor || !get_divisor || !get_attrib || !attrib ||
        !gen_vao || !bind_vao || !gen_buffers || !bind_buffer || !upload || !pointer || !enable ||
        !use || !location || !uniform) return fail("resolve instancing functions");

    const GLuint program = make_program(compat);
    if (!program) return fail("shader program");
    use(program);
    const GLint mask = location(program, "mask");
    const GLint mask_value[] = {0, 1};
    if (mask < 0) return fail("locate integer uniform");
    uniform(mask, 1, mask_value);

    GLuint vaos[2]{}, buffers[3]{};
    gen_vao(2, vaos);
    bind_vao(compat ? 0 : vaos[0]);
    gen_buffers(3, buffers);
    const GLfloat positions[] = {-.20f, -.6f, .20f, -.6f, 0.f, .6f};
    if (compat) {
        glVertexPointer(2, GL_FLOAT, 0, positions);
        glEnableClientState(GL_VERTEX_ARRAY);
    } else {
        bind_buffer(GL_ARRAY_BUFFER, buffers[0]);
        upload(GL_ARRAY_BUFFER, sizeof(positions), positions, GL_STATIC_DRAW);
        pointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
        enable(0);
    }
    const GLfloat groups[] = {1.f, 0.f};
    bind_buffer(GL_ARRAY_BUFFER, buffers[1]);
    upload(GL_ARRAY_BUFFER, sizeof(groups), groups, GL_STATIC_DRAW);
    pointer(5, 1, GL_FLOAT, GL_FALSE, 0, nullptr);
    enable(5);
    divisor(5, 2);
    GLint value = -1;
    bind_vao(vaos[1]);
    get_divisor(5, GL_VERTEX_ATTRIB_ARRAY_DIVISOR, &value);
    if (value != 0) return fail("divisor in new VAO");
    bind_vao(compat ? 0 : vaos[0]);
    get_divisor(5, GL_VERTEX_ATTRIB_ARRAY_DIVISOR, &value);
    if (value != 2) return fail("restore divisor");
    GLint max_attributes = 0;
    glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &max_attributes);
    get_divisor(max_attributes, GL_VERTEX_ATTRIB_ARRAY_DIVISOR, &value);
    if (glGetError() != GL_INVALID_VALUE || value != 2) return fail("invalid query preserves output");
    const GLfloat tint[] = {0, 0, .25f, 1};
    GLdouble current[4]{};
    attrib(6, tint);
    get_attrib(6, GL_CURRENT_VERTEX_ATTRIB, current);
    if (current[2] != .25 || current[3] != 1.) return fail("constant vertex attribute");

    glViewport(0, 0, 64, 64);
    glClearColor(0, 0, 0, 1);
    glFrontFace(GL_CW);
    glCullFace(GL_FRONT);
    glEnable(GL_CULL_FACE);
    glClear(GL_COLOR_BUFFER_BIT);
    arrays(GL_TRIANGLES, 0, 3, 0);
    if (!pixels(false)) return fail("zero instances");
    arrays(GL_TRIANGLES, 0, 3, 4);
    if (!pixels(true)) return fail("array draw");

    const GLushort indices[] = {77, 0, 1, 2, 2, 3, 4};
    if (!compat) {
        bind_buffer(GL_ELEMENT_ARRAY_BUFFER, buffers[2]);
        upload(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices, GL_STATIC_DRAW);
    }
    const auto* first = compat ? indices + 1 : reinterpret_cast<const GLushort*>(sizeof(GLushort));
    const auto* base = compat ? indices + 4 : reinterpret_cast<const GLushort*>(4 * sizeof(GLushort));
    glClear(GL_COLOR_BUFFER_BIT);
    elements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, first, 4);
    if (!pixels(true)) return fail("indexed draw");
    glClear(GL_COLOR_BUFFER_BIT);
    base_elements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, base, 4, -2);
    if (!pixels(true) || !SwapBuffers(dc)) return fail("base vertex draw and present");

    const auto* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    std::printf("OPENGL_INSTANCING_OK %s renderer=%s\n", compat ? "compat" : "core", renderer);
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(context);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    return 0;
}
