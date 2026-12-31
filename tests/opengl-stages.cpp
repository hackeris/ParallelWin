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
    std::printf("OPENGL_STAGES_FAIL %s (GL error %#x, Win32 error %#lx)\n", stage, glGetError(), GetLastError());
    return 1;
}

// Consume both arrayed builtins and ordinary varyings. The test can only be
// green on the right and black on the left when all stage interfaces agree.
const char* vertex = R"(#version 400
out float weight;
void main() {
    float x = gl_VertexID == 1 ? 3.0 : -1.0;
    gl_Position = vec4(x, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0);
    gl_PointSize = 2.0;
    gl_ClipDistance[0] = x;
    weight = 0.25;
})";

const char* geometry = R"(#version 400
layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;
in float weight[];
out float factor;
void main() {
    for (int i = 0; i < 3; ++i) {
        gl_Position = gl_in[i].gl_Position;
        gl_ClipDistance[0] = gl_in[i].gl_ClipDistance[0];
        factor = gl_in[i].gl_PointSize * weight[i];
        EmitVertex();
    }
    EndPrimitive();
})";

const char* control = R"(#version 400
layout(vertices = 3) out;
in float weight[];
out float multiplier[];
void main() {
    gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;
    gl_out[gl_InvocationID].gl_ClipDistance[0] = gl_in[gl_InvocationID].gl_ClipDistance[0];
    multiplier[gl_InvocationID] = gl_in[gl_InvocationID].gl_PointSize * weight[gl_InvocationID];
    if (gl_InvocationID == 0) {
        gl_TessLevelOuter[0] = gl_TessLevelOuter[1] = gl_TessLevelOuter[2] = 2.0;
        gl_TessLevelInner[0] = 2.0;
    }
})";

const char* evaluation = R"(#version 400
layout(triangles, equal_spacing, ccw) in;
in float multiplier[];
out float factor;
void main() {
    gl_Position = vec4(0.0);
    gl_ClipDistance[0] = 0.0;
    factor = 0.0;
    for (int i = 0; i < 3; ++i) {
        gl_Position += gl_in[i].gl_Position * gl_TessCoord[i];
        gl_ClipDistance[0] += gl_in[i].gl_ClipDistance[0] * gl_TessCoord[i];
        factor += multiplier[i] * gl_TessCoord[i];
    }
})";

const char* fragment = R"(#version 400
in float factor;
out vec4 result;
void main() {
    result = abs(factor - 0.5) < 0.001 ? vec4(0, 1, 0, 1) : vec4(1, 0, 0, 1);
})";

struct Stage { GLenum type; const char* source; };

bool draw(bool tessellation)
{
    const auto create_shader = entry<PFNGLCREATESHADERPROC>("glCreateShader");
    const auto shader_source = entry<PFNGLSHADERSOURCEPROC>("glShaderSource");
    const auto compile = entry<PFNGLCOMPILESHADERPROC>("glCompileShader");
    const auto get_shader = entry<PFNGLGETSHADERIVPROC>("glGetShaderiv");
    const auto shader_log = entry<PFNGLGETSHADERINFOLOGPROC>("glGetShaderInfoLog");
    const auto delete_shader = entry<PFNGLDELETESHADERPROC>("glDeleteShader");
    const auto create_program = entry<PFNGLCREATEPROGRAMPROC>("glCreateProgram");
    const auto attach = entry<PFNGLATTACHSHADERPROC>("glAttachShader");
    const auto link = entry<PFNGLLINKPROGRAMPROC>("glLinkProgram");
    const auto get_program = entry<PFNGLGETPROGRAMIVPROC>("glGetProgramiv");
    const auto program_log = entry<PFNGLGETPROGRAMINFOLOGPROC>("glGetProgramInfoLog");
    const auto use = entry<PFNGLUSEPROGRAMPROC>("glUseProgram");
    const auto delete_program = entry<PFNGLDELETEPROGRAMPROC>("glDeleteProgram");
    if (!create_shader || !shader_source || !compile || !get_shader || !shader_log || !delete_shader ||
        !create_program || !attach || !link || !get_program || !program_log || !use || !delete_program)
        return false;

    GLuint program = create_program();
    const Stage stages[] = {
        {GL_VERTEX_SHADER, vertex},
        {GL_GEOMETRY_SHADER, tessellation ? nullptr : geometry},
        {GL_TESS_CONTROL_SHADER, tessellation ? control : nullptr},
        {GL_TESS_EVALUATION_SHADER, tessellation ? evaluation : nullptr},
        {GL_FRAGMENT_SHADER, fragment},
    };
    GLint ok{};
    char log[1024]{};
    for (const auto& stage : stages) {
        if (!stage.source) continue;
        GLuint shader = create_shader(stage.type);
        shader_source(shader, 1, &stage.source, nullptr);
        compile(shader);
        get_shader(shader, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            shader_log(shader, sizeof(log), nullptr, log);
            std::printf("Compile %#x %s\n", stage.type, log);
            return false;
        }
        attach(program, shader);
        delete_shader(shader);
    }
    link(program);
    get_program(program, GL_LINK_STATUS, &ok);
    if (!ok) {
        program_log(program, sizeof(log), nullptr, log);
        std::printf("Link %s\n", log);
        return false;
    }
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_CLIP_DISTANCE0);
    use(program);
    glDrawArrays(tessellation ? GL_PATCHES : GL_TRIANGLES, 0, 3);
    std::array<std::array<GLubyte, 4>, 128> row{};
    glReadPixels(0, 47, row.size(), 1, GL_RGBA, GL_UNSIGNED_BYTE, row.data());
    use(0);
    delete_program(program);
    for (unsigned x = 0; x < row.size(); ++x) {
        const auto& p = row[x];
        if (p[0] || p[1] != (x < 64 ? 0 : 255) || p[2] || p[3] != 255) {
            std::printf("Pixel %u was %u,%u,%u,%u\n", x, p[0], p[1], p[2], p[3]);
            return false;
        }
    }
    return glGetError() == GL_NO_ERROR;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc > 2 || (argc == 2 && std::strcmp(argv[1], "geometry") && std::strcmp(argv[1], "tessellation")))
        return 2;
    HWND window = CreateWindowExW(0, L"STATIC", L"ParallelWin OpenGL 1.1", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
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
    std::printf("OpenGL %s on %s\n", glGetString(GL_VERSION), glGetString(GL_RENDERER));
    glViewport(0, 0, 128, 96);
    glDisable(GL_DITHER);
    if ((argc == 1 || !std::strcmp(argv[1], "geometry")) && !draw(false)) return fail("geometry");
    if ((argc == 1 || !std::strcmp(argv[1], "tessellation")) && !draw(true)) return fail("tessellation");
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(context);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    std::puts("OPENGL_STAGES_OK");
    return 0;
}
