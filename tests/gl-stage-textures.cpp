// zig c++ -std=c++20 -target aarch64-windows-gnu -O2 -s gl-stage-textures.cpp -o gl-stage-textures.exe -lopengl32
// -lgdi32 -luser32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

template <typename T> T entry(const char* name) {
    const auto p = reinterpret_cast<INT_PTR>(wglGetProcAddress(name));
    if (!p || p == -1 || (p >= 1 && p <= 3)) {
        std::printf("missing %s\n", name);
        std::exit(2);
    }
    return reinterpret_cast<T>(p);
}

static GLuint program(const char* vs, const char* gs, const char* fs) {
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
    const GLuint p = make();
    GLint ok = 0;
    const GLenum type[]{GL_VERTEX_SHADER, GL_GEOMETRY_SHADER, GL_FRAGMENT_SHADER};
    const char* text[]{vs, gs, fs};
    for (int i = 0; i < 3; ++i) {
        if (!text[i]) continue;
        const GLuint s = shader(type[i]);
        source(s, 1, text + i, nullptr);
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

constexpr const char* vertex = R"(#version 330
void main() {
  gl_Position = vec4(gl_VertexID==1 ? 3.0 : -1.0, gl_VertexID==2 ? 3.0 : -1.0, 0.0, 1.0);
}
)";
constexpr const char* vertexSample = R"(#version 330
uniform sampler2D source;
out vec3 rgb;
void main() {
  rgb = textureLod(source,vec2(0.5),0.0).rgb;
  gl_Position = vec4(gl_VertexID==1 ? 3.0 : -1.0, gl_VertexID==2 ? 3.0 : -1.0, 0.0, 1.0);
}
)";
constexpr const char* geometrySample = R"(#version 330
layout(triangles) in;
layout(triangle_strip,max_vertices=3) out;
uniform sampler2D source;
out vec3 rgb;
void main() {
  for (int i=0;i<3;++i) {
    rgb = textureLod(source,vec2(0.5),0.0).rgb;
    gl_Position=gl_in[i].gl_Position;
    EmitVertex();
  }
  EndPrimitive();
}
)";
constexpr const char* pass = R"(#version 330
in vec3 rgb;
out vec4 color;
void main() { color=vec4(rgb,1.0); }
)";
constexpr const char* fragmentSample = R"(#version 330
uniform sampler2D source;
out vec4 color;
void main() { color=texture(source,vec2(0.5)); }
)";
constexpr const char* vertexShared = R"(#version 330
uniform sampler2D commonSource;
uniform sampler2D other;
out vec2 rg;
void main() {
  rg = vec2(textureLod(commonSource, vec2(0.5), 0.0).r, textureLod(other, vec2(0.5), 0.0).g);
  gl_Position = vec4(gl_VertexID==1 ? 3.0 : -1.0, gl_VertexID==2 ? 3.0 : -1.0, 0.0, 1.0);
}
)";
// Shared register 0 and array registers 2,3. The vertex stage alone declares register 1.
constexpr const char* fragmentShared = R"(#version 330
uniform sampler2D commonSource;
uniform sampler2D pairSource[2];
in vec2 rg;
out vec4 color;
void main() {
  color=vec4(rg.x, rg.y + texture(commonSource,vec2(0.5)).g,
             texture(pairSource[0],vec2(0.5)).r + texture(pairSource[1],vec2(0.5)).b, 1.0);
}
)";
constexpr const char* fragmentWide = R"(#version 330
uniform sampler2D highSource[16];
out vec4 color;
void main() { color=texture(highSource[15],vec2(0.5)); }
)";

struct Color {
    GLubyte r, g, b, a;
};
static bool exercise() {
    const auto use = entry<PFNGLUSEPROGRAMPROC>("glUseProgram");
    const auto active = entry<PFNGLACTIVETEXTUREPROC>("glActiveTexture");
    const auto remove = entry<PFNGLDELETEPROGRAMPROC>("glDeleteProgram");
    const auto location = entry<PFNGLGETUNIFORMLOCATIONPROC>("glGetUniformLocation");
    const auto assign = entry<PFNGLUNIFORM1IPROC>("glUniform1i");
    const auto mipmap = entry<PFNGLGENERATEMIPMAPPROC>("glGenerateMipmap");
    const auto blit = entry<PFNGLBLITFRAMEBUFFERPROC>("glBlitFramebuffer");
    const auto gen = entry<PFNGLGENFRAMEBUFFERSPROC>("glGenFramebuffers");
    const auto bind = entry<PFNGLBINDFRAMEBUFFERPROC>("glBindFramebuffer");
    const auto attach = entry<PFNGLFRAMEBUFFERTEXTURE2DPROC>("glFramebufferTexture2D");
    const auto check = entry<PFNGLCHECKFRAMEBUFFERSTATUSPROC>("glCheckFramebufferStatus");
    const auto destroy = entry<PFNGLDELETEFRAMEBUFFERSPROC>("glDeleteFramebuffers");
    const auto newArray = entry<PFNGLGENVERTEXARRAYSPROC>("glGenVertexArrays");
    const auto array = entry<PFNGLBINDVERTEXARRAYPROC>("glBindVertexArray");
    GLuint vao = 0;
    newArray(1, &vao);
    array(vao);
    const GLuint programs[]{program(vertex, nullptr, fragmentSample), program(vertexSample, nullptr, pass),
                            program(vertex, geometrySample, pass), program(vertexShared, nullptr, fragmentShared),
                            program(vertex, nullptr, fragmentWide)};
    for (GLuint p : programs)
        if (!p) return false;
    auto set = [&](int k, const char* name, int unit) {
        use(programs[k]);
        const auto loc = location(programs[k], name);
        if (loc < 0) {
            std::printf("missing uniform %s\n", name);
            std::exit(5);
        }
        assign(loc, unit);
    };
    for (int i = 0; i < 3; ++i)
        set(i, "source", 0);
    set(3, "commonSource", 0);
    set(3, "other", 1);
    set(3, "pairSource[0]", 2);
    set(3, "pairSource[1]", 3);
    set(4, "highSource[15]", 4);
    glDisable(GL_DITHER);
    GLuint tex[5]{};
    glGenTextures(5, tex);
    Color colors[]{{11, 22, 33, 255}, {84, 73, 62, 255}, {13, 65, 77, 255}, {23, 99, 112, 255}, {91, 43, 55, 255}};
    for (int i = 0; i < 5; ++i) {
        active(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, tex[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, colors + i);
    }
    GLuint fbo = 0;
    gen(1, &fbo);
    bind(GL_FRAMEBUFFER, fbo);
    attach(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex[0], 0);
    if (check(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return false;
    bind(GL_FRAMEBUFFER, 0);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);

    Color expected[256]{}, got[256]{};
    int n = 0;
    auto draw = [&](int index, Color value) {
        expected[n] = value;
        glViewport(n++, 0, 1, 1);
        use(programs[index]);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    };
    for (int row = 0; row < 32; ++row) {
        int next = 1 + (row % 3);
        draw(0, colors[0]);
        // The ICD may temporarily unbind the draw target for either operation.
        // The next draw still targets the window with the same GL bindings.
        if (row % 4 == 1) mipmap(GL_TEXTURE_2D);
        if (row % 4 == 2) {
            bind(GL_READ_FRAMEBUFFER, fbo);
            blit(0, 0, 1, 1, n - 1, 0, n, 1, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            bind(GL_READ_FRAMEBUFFER, 0);
        }
        draw(1, colors[0]);
        draw(2, colors[0]);
        // Force the old SRV out of all three stages by using it as the output.
        bind(GL_FRAMEBUFFER, fbo);
        glViewport(0, 0, 1, 1);
        set(0, "source", next);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        bind(GL_FRAMEBUFFER, 0);
        colors[0] = colors[next];
        set(0, "source", 0);
        draw(2, colors[0]);
        draw(1, colors[0]);
        draw(0, colors[0]);
        draw(3, {colors[0].r, GLubyte(colors[0].g + colors[1].g), GLubyte(colors[2].r + colors[3].b), 255});
        draw(4, colors[4]);
    }
    glReadPixels(0, 0, n, 1, GL_RGBA, GL_UNSIGNED_BYTE, got);
    int misses = 0;
    for (int i = 0; i < n; ++i) {
        const auto& x = got[i];
        const auto& y = expected[i];
        if (std::abs(x.r - y.r) > 1 || std::abs(x.g - y.g) > 1 || std::abs(x.b - y.b) > 1)
            if (++misses <= 10)
                std::printf("pixel=%d mode=%d got=%u/%u/%u expected=%u/%u/%u\n", i, i % 8, x.r, x.g, x.b, y.r, y.g,
                            y.b);
    }
    use(0);
    for (auto p : programs)
        remove(p);
    destroy(1, &fbo);
    glDeleteTextures(5, tex);
    const auto error = glGetError();
    std::printf("tests=%d misses=%d error=%04x\n", n, misses, error);
    return !misses && error == GL_NO_ERROR;
}
int main() {
    const auto window = CreateWindowW(L"STATIC", L"Stage textures", WS_OVERLAPPEDWINDOW, 0, 0, 600, 250, nullptr,
                                      nullptr, GetModuleHandleW(nullptr), nullptr);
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
    std::puts(ok ? "GL_STAGE_TEXTURES_OK" : "GL_STAGE_TEXTURES_FAIL");
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(first);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    return ok ? 0 : 1;
}
