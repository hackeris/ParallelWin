// Exercise GL base instances, command offsets and indirect batches through pixels and feedback.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <cstddef>
#include <array>
#include <algorithm>

template<typename T> T entry(const char* name)
{
    const auto p = reinterpret_cast<INT_PTR>(wglGetProcAddress(name));
    if (!p || p == -1 || (p >= 1 && p <= 3)) {
        std::printf("missing %s\n", name);
        std::exit(2);
    }
    return reinterpret_cast<T>(p);
}

static GLuint program()
{
    const auto shader = entry<PFNGLCREATESHADERPROC>("glCreateShader");
    const auto source = entry<PFNGLSHADERSOURCEPROC>("glShaderSource");
    const auto compile = entry<PFNGLCOMPILESHADERPROC>("glCompileShader");
    const auto getShader = entry<PFNGLGETSHADERIVPROC>("glGetShaderiv");
    const auto shaderLog = entry<PFNGLGETSHADERINFOLOGPROC>("glGetShaderInfoLog");
    const auto make = entry<PFNGLCREATEPROGRAMPROC>("glCreateProgram");
    const auto attach = entry<PFNGLATTACHSHADERPROC>("glAttachShader");
    const auto release = entry<PFNGLDELETESHADERPROC>("glDeleteShader");
    const auto link = entry<PFNGLLINKPROGRAMPROC>("glLinkProgram");
    const auto getProgram = entry<PFNGLGETPROGRAMIVPROC>("glGetProgramiv");
    const auto programLog = entry<PFNGLGETPROGRAMINFOLOGPROC>("glGetProgramInfoLog");
    const auto capture = entry<PFNGLTRANSFORMFEEDBACKVARYINGSPROC>("glTransformFeedbackVaryings");
    char log[2048]{};
    const char* vertex = R"(#version 330
layout(location=1) in float value;
layout(location=5) in float slot;
out vec4 captured;
void main() {
    captured = vec4(float(gl_VertexID), float(gl_InstanceID), slot, value);
    float x = 16.0 * slot + float(gl_VertexID);
    gl_Position = vec4((x + 0.5) / 128.0 - 1.0, (float(gl_InstanceID) + 0.5) / 16.0 - 1.0, 0, 1);
}
)";
    const char* fragment = "#version 330\nin vec4 captured; out vec4 pixel; void main(){ pixel=vec4(captured.xyz / 255.0, 1.0); }\n";
    const GLuint p = make();
    GLint ok = 0;
    for (int i = 0; i < 2; ++i) {
        const char* text = i ? fragment : vertex;
        const GLuint s = shader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        source(s, 1, &text, nullptr);
        compile(s);
        getShader(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            shaderLog(s, sizeof(log), nullptr, log);
            std::printf("shader %d failed %s\n", i, log);
            return 0;
        }
        attach(p, s);
        release(s);
    }
    const char* names[] = {"captured"};
    capture(p, 1, names, GL_INTERLEAVED_ATTRIBS);
    link(p);
    getProgram(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        programLog(p, sizeof(log), nullptr, log);
        std::printf("link failed %s\n", log);
        return 0;
    }
    return p;
}

static bool exercise()
{
    const auto use = entry<PFNGLUSEPROGRAMPROC>("glUseProgram");
    const auto gen = entry<PFNGLGENBUFFERSPROC>("glGenBuffers");
    const auto bind = entry<PFNGLBINDBUFFERPROC>("glBindBuffer");
    const auto base = entry<PFNGLBINDBUFFERBASEPROC>("glBindBufferBase");
    const auto data = entry<PFNGLBUFFERDATAPROC>("glBufferData");
    const auto sub = entry<PFNGLBUFFERSUBDATAPROC>("glBufferSubData");
    const auto read = entry<PFNGLGETBUFFERSUBDATAPROC>("glGetBufferSubData");
    const auto destroy = entry<PFNGLDELETEBUFFERSPROC>("glDeleteBuffers");
    const auto removeProgram = entry<PFNGLDELETEPROGRAMPROC>("glDeleteProgram");
    const auto newArray = entry<PFNGLGENVERTEXARRAYSPROC>("glGenVertexArrays");
    const auto array = entry<PFNGLBINDVERTEXARRAYPROC>("glBindVertexArray");
    const auto pointer = entry<PFNGLVERTEXATTRIBPOINTERPROC>("glVertexAttribPointer");
    const auto enable = entry<PFNGLENABLEVERTEXATTRIBARRAYPROC>("glEnableVertexAttribArray");
    const auto divisor = entry<PFNGLVERTEXATTRIBDIVISORPROC>("glVertexAttribDivisor");
    const auto begin = entry<PFNGLBEGINTRANSFORMFEEDBACKPROC>("glBeginTransformFeedback");
    const auto end = entry<PFNGLENDTRANSFORMFEEDBACKPROC>("glEndTransformFeedback");
    const auto draw = entry<PFNGLDRAWARRAYSINSTANCEDBASEINSTANCEPROC>("glDrawArraysInstancedBaseInstance");
    const auto indexed = entry<PFNGLDRAWELEMENTSINSTANCEDBASEINSTANCEPROC>("glDrawElementsInstancedBaseInstance");
    const auto full = entry<PFNGLDRAWELEMENTSINSTANCEDBASEVERTEXBASEINSTANCEPROC>("glDrawElementsInstancedBaseVertexBaseInstance");
    const auto arrays = entry<PFNGLDRAWARRAYSINDIRECTPROC>("glDrawArraysIndirect");
    const auto elements = entry<PFNGLDRAWELEMENTSINDIRECTPROC>("glDrawElementsIndirect");
    const auto many = entry<PFNGLMULTIDRAWARRAYSINDIRECTPROC>("glMultiDrawArraysIndirect");
    const auto manyIndexed = entry<PFNGLMULTIDRAWELEMENTSINDIRECTPROC>("glMultiDrawElementsIndirect");
    const auto map = entry<PFNGLMAPBUFFERRANGEPROC>("glMapBufferRange");
    const auto unmap = entry<PFNGLUNMAPBUFFERPROC>("glUnmapBuffer");

    GLuint shader = program();
    if (!shader) return false;
    use(shader);
    GLuint vao, b[5];
    newArray(1, &vao);
    array(vao);
    gen(5, b);
    const auto at = [](size_t n) { return reinterpret_cast<const void*>(n); };
    GLfloat vertices[16]{};
    for (int i = 0; i < 16; ++i) vertices[i] = float(i + 32);
    bind(GL_ARRAY_BUFFER, b[0]);
    data(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
    pointer(1, 1, GL_FLOAT, GL_FALSE, 4, nullptr);
    enable(1);
    const GLushort indices[] = {14, 4, 6, 5, 7, 8, 9};
    bind(GL_ELEMENT_ARRAY_BUFFER, b[1]);
    data(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices, GL_STATIC_DRAW);

    using Vec = std::array<float, 4>;
    Vec result[64]{};
    bind(GL_TRANSFORM_FEEDBACK_BUFFER, b[2]);
    data(GL_TRANSFORM_FEEDBACK_BUFFER, sizeof(result), nullptr, GL_STREAM_READ);
    base(GL_TRANSFORM_FEEDBACK_BUFFER, 0, b[2]);

    struct Args { GLuint count, instances, first; GLint fourth; GLuint fifth, pad; };
    const Args commands[] = {{3,5,1,-2,3,0}, {0,2,1,0,0,0}, {3,5,4,2,7,0}};
    bind(GL_DRAW_INDIRECT_BUFFER, b[3]);
    data(GL_DRAW_INDIRECT_BUFFER, sizeof(commands) + 4, nullptr, GL_DYNAMIC_DRAW);
    sub(GL_DRAW_INDIRECT_BUFFER, 4, sizeof(commands), commands);
    GLint name = 0;
    glGetIntegerv(GL_DRAW_INDIRECT_BUFFER_BINDING, &name);
    if (GLuint(name) != b[3]) return false;
    const GLuint nonindexed[] = {3,5,2,3,3,5,9,7};
    auto error = [](GLenum expected) {
        const GLenum e = glGetError();
        if (e != expected) std::printf("error %04x expected %04x\n", e, expected);
        return e == expected;
    };
    if (!error(GL_NO_ERROR)) return false;
    many(GL_POINTS, at(4), 0, sizeof(Args));
    if (!error(GL_NO_ERROR)) return false;
    many(GL_POINTS, at(4), -1, 0);
    if (!error(GL_INVALID_VALUE)) return false;
    many(GL_POINTS, nullptr, 1, 6);
    if (!error(GL_INVALID_VALUE)) return false;
    arrays(GL_POINTS, at(1));
    if (!error(GL_INVALID_OPERATION)) return false;
    elements(GL_POINTS, GL_FLOAT, at(4));
    if (!error(GL_INVALID_ENUM)) return false;
    manyIndexed(GL_POINTS, GL_UNSIGNED_SHORT, at(4), 4, sizeof(Args));
    if (!error(GL_INVALID_OPERATION)) return false;
    if (!map(GL_DRAW_INDIRECT_BUFFER, 0, sizeof(Args), GL_MAP_READ_BIT)) return false;
    arrays(GL_POINTS, at(4));
    if (!error(GL_INVALID_OPERATION) || !unmap(GL_DRAW_INDIRECT_BUFFER)) return false;
    if (!map(GL_ARRAY_BUFFER, 0, sizeof(vertices), GL_MAP_READ_BIT)) return false;
    arrays(GL_POINTS, at(4));
    if (!error(GL_INVALID_OPERATION) || !unmap(GL_ARRAY_BUFFER)) return false;
    if (!map(GL_ELEMENT_ARRAY_BUFFER, 0, sizeof(indices), GL_MAP_READ_BIT)) return false;
    elements(GL_POINTS, GL_UNSIGNED_SHORT, at(4));
    if (!error(GL_INVALID_OPERATION) || !unmap(GL_ELEMENT_ARRAY_BUFFER)) return false;
    const Args invalid[] = {{3,5,1,-2,3,0}, {2,3,~0u,0,0,0}};
    sub(GL_DRAW_INDIRECT_BUFFER, 4, sizeof(invalid), invalid);
    manyIndexed(GL_POINTS, GL_UNSIGNED_SHORT, at(4), 2, sizeof(Args));
    if (!error(GL_INVALID_OPERATION)) return false;
    sub(GL_DRAW_INDIRECT_BUFFER, 4, sizeof(commands), commands);
    bind(GL_ELEMENT_ARRAY_BUFFER, 0);
    elements(GL_POINTS, GL_UNSIGNED_SHORT, at(4));
    if (!error(GL_INVALID_OPERATION)) return false;
    bind(GL_ELEMENT_ARRAY_BUFFER, b[1]);

    glViewport(0, 0, 256, 32);
    glClearColor(0, 0, 0, 1);
    glDisable(GL_DITHER);
    unsigned checks = 0, errors = 0;
    for (unsigned stride : {4u, 5u}) {
        // A misaligned stride exercises the converted input path.
        std::array<GLubyte, 80> packed{};
        for (int i = 0; i < 16; ++i) {
            const float f = float(i);
            std::memcpy(&packed[stride * i], &f, 4);
        }
        bind(GL_ARRAY_BUFFER, b[4]);
        data(GL_ARRAY_BUFFER, packed.size(), packed.data(), GL_STATIC_DRAW);
        pointer(5, 1, GL_FLOAT, GL_FALSE, stride, nullptr);
        enable(5);
        for (unsigned rate : {1u, 2u, 3u}) {
            divisor(5, rate);
            for (int test = 0; test < 8; ++test) {
                bind(GL_DRAW_INDIRECT_BUFFER, b[3]);
                sub(GL_DRAW_INDIRECT_BUFFER, 4, sizeof(commands), commands);
                if (test == 3 || test == 5) sub(GL_DRAW_INDIRECT_BUFFER, 4, sizeof(nonindexed), nonindexed);
                if (test == 7) bind(GL_DRAW_INDIRECT_BUFFER, 0);
                auto submit = [&] {
                    switch (test) {
                    case 0: draw(GL_POINTS, 2, 3, 5, 3); break;
                    case 1: indexed(GL_POINTS, 3, GL_UNSIGNED_SHORT, at(2), 5, 3); break;
                    case 2: full(GL_POINTS, 3, GL_UNSIGNED_SHORT, at(2), 5, -2, 3); break;
                    case 3: arrays(GL_POINTS, at(4)); break;
                    case 4: elements(GL_POINTS, GL_UNSIGNED_SHORT, at(4)); break;
                    case 5: many(GL_POINTS, at(4), 2, 0); break;
                    case 6: manyIndexed(GL_POINTS, GL_UNSIGNED_SHORT, at(4), 3, sizeof(Args)); break;
                    case 7: arrays(GL_POINTS, nonindexed); break;
                    }
                };
                glClear(GL_COLOR_BUFFER_BIT);
                submit();
                GLubyte pixels[32][256][4];
                glReadPixels(0, 0, 256, 32, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
                glEnable(GL_RASTERIZER_DISCARD);
                begin(GL_POINTS);
                submit();
                end();
                glDisable(GL_RASTERIZER_DISCARD);
                read(GL_TRANSFORM_FEEDBACK_BUFFER, 0, sizeof(result), result);
                if (!error(GL_NO_ERROR)) return false;
                const int draws = test == 5 || test == 6 ? 2 : 1;
                for (int k = 0; k < draws; ++k) for (int i = 0; i < 5; ++i) for (int v = 0; v < 3; ++v) {
                    const bool idx = test == 1 || test == 2 || test == 4 || test == 6;
                    const int id = idx ? indices[1 + 3*k + v] + (test == 1 ? 0 : k ? 2 : -2) : (k ? 9 : 2) + v;
                    const int slot = (k ? 7 : 3) + i / rate;
                    const Vec expected{float(id), float(i), float(slot), float(id+32)};
                    const auto& got = result[k * 15 + i * 3 + v];
                    const auto* px = pixels[i][16 * slot + id];
                    ++checks;
                    if (got != expected || px[0] != id || px[1] != i || px[2] != slot || px[3] != 255) {
                        if (++errors <= 8) std::printf("test=%d stride=%u rate=%u want=%d/%d/%d got=%g/%g/%g/%g pixel=%u/%u/%u/%u\n",
                          test, stride, rate, id, i, slot, got[0], got[1], got[2], got[3], px[0], px[1], px[2], px[3]);
                    }
                }
            }
        }
    }
    bind(GL_DRAW_INDIRECT_BUFFER, b[3]);
    destroy(5, b);
    glGetIntegerv(GL_DRAW_INDIRECT_BUFFER_BINDING, &name);
    use(0);
    removeProgram(shader);
    std::printf("vertices=%u errors=%u binding=%d\n", checks, errors, name);
    return checks == 900 && !errors && !name && error(GL_NO_ERROR);
}

int main()
{
    const auto window = CreateWindowW(L"STATIC", L"Indirect draws", WS_OVERLAPPEDWINDOW,
        0, 0, 600, 250, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    const auto dc = window ? GetDC(window) : nullptr;
    PIXELFORMATDESCRIPTOR f{};
    f.nSize = sizeof(f);
    f.nVersion = 1;
    f.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    f.iPixelType = PFD_TYPE_RGBA;
    f.cColorBits = 32;
    f.cDepthBits = 24;
    f.cStencilBits = 8;
    if (!dc || !SetPixelFormat(dc, ChoosePixelFormat(dc, &f), &f)) return 3;
    const auto first = wglCreateContext(dc);
    if (!first || !wglMakeCurrent(dc, first)) return 4;
    std::printf("renderer=%s version=%s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    const bool ok = exercise();
    std::puts(ok ? "GL_INDIRECT_OK" : "GL_INDIRECT_FAIL");
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(first);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    return ok ? 0 : 1;
}
