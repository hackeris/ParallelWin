// zig c++ -std=c++20 -target aarch64-windows-gnu -O2 -s gl-uniform-block.cpp -o gl-uniform-block.exe -lopengl32 -lgdi32 -luser32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

template<typename T> T entry(const char* name)
{
    const auto p = reinterpret_cast<INT_PTR>(wglGetProcAddress(name));
    if (!p || p == -1 || (p >= 1 && p <= 3)) {
        std::printf("missing %s\n", name);
        std::exit(2);
    }
    return reinterpret_cast<T>(p);
}

static GLuint program(bool padded)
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
    const auto block = entry<PFNGLGETUNIFORMBLOCKINDEXPROC>("glGetUniformBlockIndex");
    const auto map = entry<PFNGLUNIFORMBLOCKBINDINGPROC>("glUniformBlockBinding");
    char vertex[512], log[2048]{};
    std::snprintf(vertex, sizeof(vertex),
        "#version 330\nlayout(std140) uniform VertexBlock { %s vec4 tint; } v;\n"
        "out vec2 rg;\nvoid main() { rg = v.tint.rg;\n"
        " gl_Position = vec4(gl_VertexID==1 ? 3.0 : -1.0, gl_VertexID==2 ? 3.0 : -1.0, 0.0, 1.0); }\n",
        padded ? "vec4 pad0; vec4 pad1;" : "");
    const char* fragment =
        "#version 330\nlayout(std140) uniform PixelBlock { vec4 tint; } f;\n"
        "in vec2 rg; out vec4 color;\nvoid main() { color = vec4(rg, f.tint.b, 1.0); }\n";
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
    map(p, block(p, "VertexBlock"), 3);
    map(p, block(p, "PixelBlock"), 7);
    return p;
}

struct Color { float r, g, b, a; };

static bool exercise(HDC dc, HGLRC first, HGLRC other)
{
    const auto use = entry<PFNGLUSEPROGRAMPROC>("glUseProgram");
    const auto gen = entry<PFNGLGENBUFFERSPROC>("glGenBuffers");
    const auto bind = entry<PFNGLBINDBUFFERPROC>("glBindBuffer");
    const auto base = entry<PFNGLBINDBUFFERBASEPROC>("glBindBufferBase");
    const auto range = entry<PFNGLBINDBUFFERRANGEPROC>("glBindBufferRange");
    const auto data = entry<PFNGLBUFFERDATAPROC>("glBufferData");
    const auto sub = entry<PFNGLBUFFERSUBDATAPROC>("glBufferSubData");
    const auto copy = entry<PFNGLCOPYBUFFERSUBDATAPROC>("glCopyBufferSubData");
    const auto map = entry<PFNGLMAPBUFFERRANGEPROC>("glMapBufferRange");
    const auto flush = entry<PFNGLFLUSHMAPPEDBUFFERRANGEPROC>("glFlushMappedBufferRange");
    const auto unmap = entry<PFNGLUNMAPBUFFERPROC>("glUnmapBuffer");
    const auto destroy = entry<PFNGLDELETEBUFFERSPROC>("glDeleteBuffers");
    const auto removeProgram = entry<PFNGLDELETEPROGRAMPROC>("glDeleteProgram");
    const auto newArray = entry<PFNGLGENVERTEXARRAYSPROC>("glGenVertexArrays");
    const auto array = entry<PFNGLBINDVERTEXARRAYPROC>("glBindVertexArray");
    const auto init = [&]() {
        GLuint vao = 0;
        newArray(1, &vao);
        array(vao);
        glDisable(GL_DITHER);
    };
    init();
    const GLuint plain = program(false), wide = program(true);
    if (!plain || !wide) return false;
    GLint alignment = 0;
    glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &alignment);
    if (alignment <= 0 || 256 % alignment != 0) return false;
    constexpr auto target = GL_UNIFORM_BUFFER;
    GLuint b[3]{};
    gen(3, b);
    const Color red{1,0,0,1}, green{0,1,0,1}, blue{0,0,1,1}, yellow{1,1,0,1};
    bind(target, b[1]);
    data(target, sizeof(blue), &blue, GL_DYNAMIC_DRAW);
    base(target, 7, b[1]);
    bind(GL_COPY_READ_BUFFER, b[1]);
    bind(target, b[2]);
    data(target, sizeof(yellow), &yellow, GL_STATIC_DRAW);
    bind(target, b[0]);
    Color initial[20] = {red, {}, yellow};
    initial[16] = green;
    initial[18] = red;
    data(target, sizeof(initial), initial, GL_DYNAMIC_DRAW);
    base(target, 3, b[0]);
    glClearColor(0,0,0,0);
    glClear(GL_COLOR_BUFFER_BIT);

    // Record all pixels before reading. An upload that overwrites the backing
    // of outstanding draws will change pixels from earlier iterations.
    constexpr int width = 256;
    Color expected[width]{};
    int n = 0;
    auto draw = [&](Color a, Color f) {
        expected[n] = {a.r, a.g, f.b, 1};
        glViewport(n++, 0, 1, 1);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    };
    use(plain);
    draw(red, blue);
    draw(red, blue);
    use(wide);
    draw(yellow, blue);
    range(target, 3, b[0], 256, 48);
    draw(red, blue);
    use(plain);
    draw(green, blue);
    range(target, 3, b[0], 0, 16);
    draw(red, blue);
    initial[0] = yellow;
    data(target, sizeof(initial), initial, GL_DYNAMIC_DRAW);
    initial[0] = green;
    draw(yellow, blue);
    sub(target, 0, sizeof(green), &green);
    draw(green, blue);
    range(target, 3, b[0], 256, 16);
    auto* mapped = map(target, 256, sizeof(red), GL_MAP_WRITE_BIT | GL_MAP_FLUSH_EXPLICIT_BIT);
    if (!mapped) return false;
    std::memcpy(mapped, &red, sizeof(red));
    flush(target, 0, sizeof(red));
    if (!unmap(target)) return false;
    draw(red, blue);
    copy(GL_COPY_READ_BUFFER, target, 0, 256, sizeof(blue));
    draw(blue, blue);
    base(target, 7, b[2]);
    draw(blue, yellow);
    base(target, 3, b[0]);
    draw(green, yellow);

    // Both contexts use the same D3D device, but have independent indexed
    // bindings. Make the shared write visible with a finish and a rebind.
    glFinish();
    if (!wglMakeCurrent(dc, other)) return false;
    init();
    use(plain);
    base(target, 7, b[1]);
    base(target, 3, b[2]);
    draw(yellow, blue);
    bind(target, b[0]);
    sub(target, 0, sizeof(red), &red);
    glFinish();
    if (glGetError() != GL_NO_ERROR || !wglMakeCurrent(dc, first)) return false;
    base(target, 3, b[0]);
    draw(red, yellow);
    base(target, 7, b[1]);
    draw(red, blue);
    base(target, 3, b[0]);

    // No binding change accompanies a write through the generic target.
    // Repack, map without explicit flush, then recycle same-sized storage.
    data(target, sizeof(initial), initial, GL_DYNAMIC_DRAW);
    draw(green, blue);
    draw(green, blue);
    mapped = map(target, 0, sizeof(yellow), GL_MAP_WRITE_BIT);
    if (!mapped) return false;
    std::memcpy(mapped, &yellow, sizeof(yellow));
    if (!unmap(target)) return false;
    draw(yellow, blue);
    destroy(1, b);
    gen(1, b);
    bind(target, b[0]);
    data(target, sizeof(initial), initial, GL_DYNAMIC_DRAW);
    base(target, 3, b[0]);
    draw(green, blue);
    draw(green, blue);
    while (n < width) {
        const Color value = {float(n % 17) / 16, float(n % 13) / 12, 0, 1};
        sub(target, 0, sizeof(value), &value);
        draw(value, blue);
        if (n < width) draw(value, blue);
    }
    GLubyte got[width][4]{};
    glReadPixels(0, 0, width, 1, GL_RGBA, GL_UNSIGNED_BYTE, got);
    int misses = 0;
    for (int i = 0; i < n; ++i) {
        const auto& x = expected[i];
        const int want[] = {int(x.r*255+.5f), int(x.g*255+.5f), int(x.b*255+.5f)};
        const auto& v = got[i];
        if (std::abs(v[0]-want[0]) > 1 || std::abs(v[1]-want[1]) > 1 || std::abs(v[2]-want[2]) > 1) {
            if (++misses <= 8) std::printf("pixel=%d got=%d/%d/%d want=%d/%d/%d\n",
                i, v[0], v[1], v[2], want[0], want[1], want[2]);
        }
    }
    use(0);
    destroy(3, b);
    removeProgram(plain);
    removeProgram(wide);
    const auto error = glGetError();
    std::printf("pixels=%d misses=%d error=%04x\n", n, misses, error);
    return !misses && error == GL_NO_ERROR;
}

int main()
{
    const auto window = CreateWindowW(L"STATIC", L"Uniform blocks", WS_OVERLAPPEDWINDOW,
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
    const auto first = wglCreateContext(dc), other = wglCreateContext(dc);
    if (!first || !other || !wglShareLists(first, other) || !wglMakeCurrent(dc, first)) return 4;
    std::printf("renderer=%s version=%s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    const bool ok = exercise(dc, first, other);
    std::puts(ok ? "GL_UNIFORM_BLOCK_OK" : "GL_UNIFORM_BLOCK_FAIL");
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(other);
    wglDeleteContext(first);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    return ok ? 0 : 1;
}
