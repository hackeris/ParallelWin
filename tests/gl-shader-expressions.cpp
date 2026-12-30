// Verify GLSL overload selection and dynamic vector updates by inspecting pixels.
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
    int fails=0, cases=0;
    auto run = [&](const char* label, const std::string& body) {
        ++cases;
        fails += !check(label,body);
    };
    run("overloads",R"(
        int route(uint a, uint b) { return 11; }
        int route(int a, uint b) { return 22; }
        int route(int a, int b);
        int throughPrototype(int i) { return route(i, 1 << 29); }
        int route(int a, int b) { return 33; }
        bool ok() {
            int i = int(gl_FragCoord.x);
            return throughPrototype(i)==33 && route(i, 1u<<29)==22 && route(uint(i),1u)==11;
        }
    )");
    run("float assignment",R"(
        bool ok() {
            int i = int(gl_FragCoord.x)-2;
            vec3 v = vec3(0,1,2);
            float a = (v[i++] = 4.5);
            float b = ++v[i];
            float c = v[i]--;
            float d = (v[--i] += 1.5);
            return i==1 && a==4.5 && b==3.0 && c==3.0 && d==6.0 && v==vec3(0,6,2);
        }
    )");
    run("integer shifts",R"(
        bool ok() {
            int i = int(gl_FragCoord.x);
            uvec4 v = uvec4(2,3,4,5);
            v[i] <<= 28;
            v[i] ^= 0x10000001u;
            uint old = v[i]++;
            return old==0x40000001u && v==uvec4(2,3,4,0x40000002u);
        }
    )");
    run("swizzle",R"(
        bool ok() {
            int i = int(gl_FragCoord.x)-3;
            ivec3 v = ivec3(3,4,5);
            v.zy[i] *= 7;
            int result = (v[i] %= 2);
            return result==1 && v==ivec3(1,4,35);
        }
    )");
    run("bool",R"(
        bool ok() {
            int i = int(gl_FragCoord.x)-2;
            bvec2 v = bvec2(false);
            (v[i]) = true;
            return v==bvec2(false,true);
        }
    )");
    run("array",R"(
        bool ok() {
            int i = int(gl_FragCoord.x)-2;
            ivec2 v[2];
            v[0] = ivec2(1,2);
            v[1] = ivec2(3,4);
            v[i][i] = 7;
            return v[0]==ivec2(1,2) && v[1]==ivec2(3,7);
        }
    )");
    std::printf("cases=%d errors=%d\n",cases,fails);
    return !fails;
}

int main()
{
    const auto window = CreateWindowW(L"STATIC", L"GLSL expressions", WS_OVERLAPPEDWINDOW,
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
    std::puts(ok ? "GL_SHADER_EXPRESSIONS_OK" : "GL_SHADER_EXPRESSIONS_FAIL");
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(first);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    return ok ? 0 : 1;
}
