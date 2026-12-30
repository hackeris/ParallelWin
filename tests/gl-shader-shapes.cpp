// Exercise nested types, non-square matrix conversions and one-dimensional array sizes.
// Link opengl32, gdi32 and user32.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <string>
#include <cstdio>
#include <cstdlib>

template<typename T> T entry(const char* name) {
    const auto p = reinterpret_cast<INT_PTR>(wglGetProcAddress(name));
    if (!p || p == -1 || (p >= 1 && p <= 3)) {
        std::printf("missing %s\n", name);
        std::exit(2);
    }
    return reinterpret_cast<T>(p);
}

static GLuint program(const char* fragment)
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
    char log[2048]{};
    const char* vertex = "#version 330\nvoid main() {"
        "gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0); }";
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
    link(p);
    getProgram(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        programLog(p, sizeof(log), nullptr, log);
        std::printf("link failed %s\n", log);
        return 0;
    }
    return p;
}

static bool check(const char* label, const std::string& code) {
    const auto use = entry<PFNGLUSEPROGRAMPROC>("glUseProgram");
    const auto destroy = entry<PFNGLDELETEPROGRAMPROC>("glDeleteProgram");
    const std::string source = "#version 330\nout vec4 color;\n" + code +
        "\nvoid main() { color = ok() ? vec4(0,1,0,1) : vec4(1,0,0,1); }";
    const GLuint p = program(source.c_str());
    if (!p) return false;
    use(p);
    glViewport(0,0,8,8);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES,0,3);
    GLubyte pixel[4]{};
    glReadPixels(3,3,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
    use(0);
    destroy(p);
    const auto error = glGetError();
    if (!error && !pixel[0] && pixel[1] == 255 && !pixel[2]) return true;
    std::printf("%s pixel=%u,%u,%u error=%04x\n",label,pixel[0],pixel[1],pixel[2],error);
    return false;
}

static bool exercise() {
    const auto gen = entry<PFNGLGENBUFFERSPROC>("glGenBuffers");
    const auto bind = entry<PFNGLBINDBUFFERPROC>("glBindBuffer");
    const auto data = entry<PFNGLBUFFERDATAPROC>("glBufferData");
    const auto base = entry<PFNGLBINDBUFFERBASEPROC>("glBindBufferBase");
    const auto destroy = entry<PFNGLDELETEBUFFERSPROC>("glDeleteBuffers");
    const GLfloat v[] = {1,2,3,4};
    GLuint buffer;
    gen(1,&buffer);
    bind(GL_UNIFORM_BUFFER,buffer);
    data(GL_UNIFORM_BUFFER,sizeof(v),v,GL_STATIC_DRAW);
    base(GL_UNIFORM_BUFFER,0,buffer);
    int fails = !check("structures",R"(
        struct Unused { vec4 spare[70000]; };
        struct AlsoUnused { Unused inner; };
        struct A { vec4 field; };
        struct B { A item; };
        layout(std140) uniform Config { B config; };
        struct C { float value; };
        bool ok() { return config.item.field == vec4(1,2,3,4) && C(5.0).value == 5.0; }
    )");
    destroy(1,&buffer);

    // Distinct entries expose transposition. New rows/columns come from
    // the identity matrix and a source expression is evaluated only once.
    using std::string;
    using std::to_string;
    auto type = [](int c, int r) { return "mat" + to_string(c) + "x" + to_string(r); };
    for (int c=2; c<=4; ++c) for (int r=2; r<=4; ++r) {
        auto matrix = [&](int w, int h) {
            string s = type(w,h) + "(";
            for (int i=0; i<w; ++i) for (int j=0; j<h; ++j) {
                if (i || j) s += ",";
                s += to_string(i<c && j<r ? 10*i+j+2 : int(i==j)) + ".0";
            }
            return s + ")";
        };
        string text = type(c,r) + " source(inout int n) { n++; return " + matrix(c,r) + "; }\n";
        text += "bool ok() { int n=0;\n";
        for (int w=2; w<=4; ++w) for (int h=2; h<=4; ++h)
            text += "if (" + type(w,h) + "(source(n)) != " + matrix(w,h) + ") return false;\n";
        fails += !check(type(c,r).c_str(),text+"return n==9; }");
    }

    const struct { const char* sampler; GLint format; GLenum channels, type; } tests[] = {
        {"sampler1DArray",GL_R8,GL_RED,GL_UNSIGNED_BYTE},
        {"isampler1DArray",GL_R8I,GL_RED_INTEGER,GL_BYTE},
        {"usampler1DArray",GL_R8UI,GL_RED_INTEGER,GL_UNSIGNED_BYTE}
    };
    for (const auto& t : tests) {
        GLuint tex;
        glGenTextures(1,&tex);
        glBindTexture(GL_TEXTURE_1D_ARRAY,tex);
        glTexParameteri(GL_TEXTURE_1D_ARRAY,GL_TEXTURE_MIN_FILTER,GL_NEAREST_MIPMAP_NEAREST);
        glTexParameteri(GL_TEXTURE_1D_ARRAY,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        for (int level=0; level<4; ++level)
            glTexImage2D(GL_TEXTURE_1D_ARRAY,level,t.format,11>>level,3,0,t.channels,t.type,nullptr);
        fails += !check(t.sampler,string("uniform ") + t.sampler + " layers; bool ok() {"
            "return textureSize(layers,0)==ivec2(11,3) && textureSize(layers,2)==ivec2(2,3); }");
        glDeleteTextures(1,&tex);
    }
    std::printf("cases=13 errors=%d\n",fails);
    return !fails;
}

int main()
{
    const auto window = CreateWindowW(L"STATIC", L"GLSL types", WS_OVERLAPPEDWINDOW,
        0, 0, 650, 320, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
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
    std::puts(ok ? "GL_SHADER_SHAPES_OK" : "GL_SHADER_SHAPES_FAIL");
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(first);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    return ok ? 0 : 1;
}
