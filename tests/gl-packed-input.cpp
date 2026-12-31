// zig c++ -std=c++20 -target aarch64-windows-gnu -O2 -s gl-packed-input.cpp -o gl-packed-input.exe -lopengl32 -lgdi32 -luser32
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
layout(location=1) in vec4 normal;
layout(location=5) in vec4 tangent;
layout(location=12) in vec4 color;
out vec4 first;
out vec4 second;
out vec4 third;
void main() {
    first = normal;
    second = tangent;
    third = color;
    gl_Position = vec4(0,0,0,1);
}
)";
    const char* fragment = "#version 330\nout vec4 pixel; void main(){ pixel=vec4(1.0); }\n";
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
    const char* names[] = {"first", "second", "third"};
    capture(p, 3, names, GL_INTERLEAVED_ATTRIBS);
    link(p);
    getProgram(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        programLog(p, sizeof(log), nullptr, log);
        std::printf("link failed %s\n", log);
        return 0;
    }
    return p;
}

using Vec = std::array<float, 4>;
struct Row {
    GLuint prefix, packed;
    Vec normal;
    GLubyte color[4];
    GLuint suffix;
};
struct Instance {
    GLuint prefix[2], packed;
    Vec tangent;
};
struct Result { Vec normal, tangent, color; };

constexpr GLuint pack(int x, int y, int z, int w)
{
    return (GLuint(x)&1023) | ((GLuint(y)&1023)<<10) | ((GLuint(z)&1023)<<20) | ((GLuint(w)&3)<<30);
}

static Vec unpack(GLuint value)
{
    Vec v;
    for (int i = 0; i < 4; ++i) {
        const int sign = i == 3 ? 2 : 512;
        const int raw = int((value >> (10*i)) & (sign*2-1));
        v[i] = std::max(-1.f, float(raw >= sign ? raw - sign*2 : raw) / float(sign-1));
    }
    return v;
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
    const auto draw = entry<PFNGLDRAWELEMENTSINSTANCEDBASEVERTEXPROC>("glDrawElementsInstancedBaseVertex");

    const GLuint shader = program();
    if (!shader) return false;
    use(shader);
    GLuint vao, b[4];
    newArray(1, &vao);
    array(vao);
    gen(4, b);
    Row rows[5]{};
    Instance extra[4]{};
    const GLuint values[] = {0, pack(-512,-511,511,-2), pack(-1,0,1,-1), pack(510,-510,255,0), pack(511,-512,-257,1)};
    for (int i = 0; i < 5; ++i) {
        rows[i] = {0xfeadcafe, values[i], {.125f*i, -.25f*i, .75f, .25f}, {GLubyte(20*i), 0, 128, 255}, 0xcccccccc};
        if (i < 4) extra[i] = {{0x12345678,0x87654321}, values[4-i], {1.f,0.f,-.25f*i,1.f}};
    }
    const GLushort indices[] = {99, 3, 1, 0, 2};
    bind(GL_ARRAY_BUFFER,b[0]);
    data(GL_ARRAY_BUFFER,sizeof(rows),rows,GL_DYNAMIC_DRAW);
    pointer(12,4,GL_UNSIGNED_BYTE,GL_TRUE,sizeof(Row),reinterpret_cast<void*>(offsetof(Row,color)));
    enable(12);
    bind(GL_ARRAY_BUFFER,b[1]);
    data(GL_ARRAY_BUFFER,sizeof(extra),extra,GL_STATIC_DRAW);
    bind(GL_ELEMENT_ARRAY_BUFFER,b[2]);
    data(GL_ELEMENT_ARRAY_BUFFER,sizeof(indices),indices,GL_STATIC_DRAW);
    Result got[16]{};
    bind(GL_TRANSFORM_FEEDBACK_BUFFER,b[3]);
    data(GL_TRANSFORM_FEEDBACK_BUFFER,sizeof(got),nullptr,GL_STREAM_READ);
    base(GL_TRANSFORM_FEEDBACK_BUFFER,0,b[3]);
    glEnable(GL_RASTERIZER_DISCARD);
    int misses = 0, tests = 0;
    for (int mode : {3, 2, 1, 0, 3, 7}) {
        bind(GL_ARRAY_BUFFER,b[0]);
        if (tests == 64) {
            rows[3].packed = pack(-17,-489,421,-2);
            sub(GL_ARRAY_BUFFER,3*sizeof(Row)+offsetof(Row,packed),sizeof(GLuint),&rows[3].packed);
        }
        const bool a = mode & 1, c = mode & 2;
        pointer(1,4,a ? GL_INT_2_10_10_10_REV : GL_FLOAT,a,sizeof(Row),
                reinterpret_cast<void*>(a ? offsetof(Row,packed) : offsetof(Row,normal)));
        enable(1);
        bind(GL_ARRAY_BUFFER,b[1]);
        pointer(5,4,c ? GL_INT_2_10_10_10_REV : GL_FLOAT,c,sizeof(Instance),
                reinterpret_cast<void*>(c ? offsetof(Instance,packed) : offsetof(Instance,tangent)));
        enable(5);
        const int step = mode & 4 ? 2 : 1;
        divisor(5,step);
        begin(GL_POINTS);
        draw(GL_POINTS,4,GL_UNSIGNED_SHORT,reinterpret_cast<void*>(sizeof(GLushort)),4,1);
        end();
        read(GL_TRANSFORM_FEEDBACK_BUFFER,0,sizeof(got),got);
        for (int i = 0; i < 16; ++i) {
            ++tests;
            const auto& row = rows[indices[1+i%4]+1];
            const auto& instance = extra[(i/4)/step];
            auto check = [&](const char* label, const Vec& actual, const Vec& expected) {
                for (int k = 0; k < 4; ++k) {
                    if (std::abs(actual[k] - expected[k]) <= .000002f) continue;
                    if (++misses <= 8) std::printf("mode=%d vertex=%d %s[%d]=%.6f expected=%.6f\n",
                        mode,i,label,k,actual[k],expected[k]);
                }
            };
            check("normal",got[i].normal,a ? unpack(row.packed) : row.normal);
            check("tangent",got[i].tangent,c ? unpack(instance.packed) : instance.tangent);
            check("color",got[i].color,{row.color[0]/255.f,0,128/255.f,1});
        }
    }
    glDisable(GL_RASTERIZER_DISCARD);
    use(0);
    destroy(4, b);
    removeProgram(shader);
    const auto error = glGetError();
    std::printf("vertices=%d misses=%d error=%04x\n",tests,misses,error);
    return !misses && error==GL_NO_ERROR;
}

int main()
{
    const auto window = CreateWindowW(L"STATIC", L"Packed input", WS_OVERLAPPEDWINDOW,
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
    std::puts(ok ? "GL_PACKED_INPUT_OK" : "GL_PACKED_INPUT_FAIL");
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(first);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    return ok ? 0 : 1;
}
