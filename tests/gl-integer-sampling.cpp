// Check 32-bit integer samples, mip selection, address modes and sampler overrides.
// Link opengl32, gdi32 and user32.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <string>
#include <array>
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

using Pixel = std::array<GLuint, 4>;
static bool check(const char* type, const char* expression, Pixel expected) {
    const auto use = entry<PFNGLUSEPROGRAMPROC>("glUseProgram");
    const auto destroy = entry<PFNGLDELETEPROGRAMPROC>("glDeleteProgram");
    std::string source = std::string("#version 330\nuniform ") + type + " image; out vec4 color;\n"
        "void main() { uvec4 actual=uvec4(" + expression + "); color=actual==uvec4(";
    for (size_t i=0; i<expected.size(); ++i) source += (i ? "," : "") + std::to_string(expected[i]) + "u";
    source += ") ? vec4(0,1,0,1) : vec4(1,0,0,1); }";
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
    std::printf("%s %s pixel=%u,%u,%u error=%04x\n",type,expression,pixel[0],pixel[1],pixel[2],error);
    return false;
}

static bool exercise() {
    const auto setBorder = entry<PFNGLTEXPARAMETERIUIVPROC>("glTexParameterIuiv");
    const auto getBorder = entry<PFNGLGETTEXPARAMETERIUIVPROC>("glGetTexParameterIuiv");
    const auto setSigned = entry<PFNGLSAMPLERPARAMETERIIVPROC>("glSamplerParameterIiv");
    const auto getSigned = entry<PFNGLGETSAMPLERPARAMETERIIVPROC>("glGetSamplerParameterIiv");
    const auto gen = entry<PFNGLGENSAMPLERSPROC>("glGenSamplers");
    const auto param = entry<PFNGLSAMPLERPARAMETERIPROC>("glSamplerParameteri");
    const auto bind = entry<PFNGLBINDSAMPLERPROC>("glBindSampler");
    const auto destroy = entry<PFNGLDELETESAMPLERSPROC>("glDeleteSamplers");
    const auto upload = entry<PFNGLTEXIMAGE3DPROC>("glTexImage3D");
    int cases=0, errors=0;
    auto test = [&](const char* expr, Pixel expected, const char* sampler="usampler2D") {
        ++cases;
        errors += !check(sampler,expr,expected);
    };
    auto pixel = [](GLuint i) { return Pixel{0xff000001u+i, 0x7fffffffu-i, 91u+i, 0x80000001u}; };
    GLuint textures[4];
    glGenTextures(4,textures);
    auto setup = [&](GLuint id, GLenum target) {
        glBindTexture(target,textures[id]);
        glTexParameteri(target,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        glTexParameteri(target,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    };
    setup(0,GL_TEXTURE_2D);
    Pixel data[30];
    for (int i=0; i<30; ++i) data[i]=pixel(i);
    const int first[] = {0,15,17};
    for (int i=0; i<3; ++i)
        glTexImage2D(GL_TEXTURE_2D,i,GL_RGBA32UI,5>>i,i ? 1 : 3,0,GL_RGBA_INTEGER,GL_UNSIGNED_INT,data+first[i]);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAX_LEVEL,0);
    test("texture(image,vec2(0.51,0.51))",pixel(7));
    test("texture(image,gl_FragCoord.xy)",pixel(7));
    test("texture(image,vec2(-0.11,-0.11))",pixel(14));
    test("textureOffset(image,vec2(0.99,0.51),ivec2(1,-1))",pixel(0));
    test("textureProj(image,vec3(1.0,1.0,2.0))",pixel(7));
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_MIRRORED_REPEAT);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    test("texture(image,vec2(1.3,-0.1))",pixel(3));
    test("texture(image,vec2(-0.3,1.6))",pixel(11));
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_BORDER);
    const Pixel border=pixel(71);
    Pixel stored{};
    setBorder(GL_TEXTURE_2D,GL_TEXTURE_BORDER_COLOR,border.data());
    getBorder(GL_TEXTURE_2D,GL_TEXTURE_BORDER_COLOR,stored.data());
    ++cases;
    errors += stored!=border;
    test("texture(image,vec2(0.5,1.6))",border);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAX_LEVEL,2);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST_MIPMAP_NEAREST);
    test("textureLod(image,vec2(0.29),1.0)",pixel(15));
    test("textureLodOffset(image,vec2(0.1),1.0,ivec2(-1,0))",pixel(16));
    test("textureLod(image,vec2(0.51,0.51),2.0)",pixel(17));
    test("textureGrad(image,vec2(0.1),vec2(0.8,0.0),vec2(0.0))",pixel(17));
    test("texture(image,gl_FragCoord.xy * 0.5)",pixel(16));
    test("texture(image,gl_FragCoord.xy * 0.5,1.0)",pixel(17));
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAX_LOD,1);
    test("textureLod(image,vec2(0.11),2.0)",pixel(15));
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_BASE_LEVEL,1);
    test("textureLod(image,vec2(0.8),0.0)",pixel(16));
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_SWIZZLE_R,GL_BLUE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_SWIZZLE_B,GL_ONE);
    const auto v=pixel(16);
    test("textureLod(image,vec2(0.8),0.0)",Pixel{v[2],v[1],1,v[3]});

    setup(1,GL_TEXTURE_2D);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA32I,5,3,0,GL_RGBA_INTEGER,GL_INT,data);
    test("texture(image,vec2(0.5))",pixel(7),"isampler2D");
    GLuint sampler;
    gen(1,&sampler);
    param(sampler,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    param(sampler,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    param(sampler,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_BORDER);
    const std::array<GLint,4> signedBorder = {-123456789,-1,2147483647,731};
    std::array<GLint,4> signedStored{};
    setSigned(sampler,GL_TEXTURE_BORDER_COLOR,signedBorder.data());
    getSigned(sampler,GL_TEXTURE_BORDER_COLOR,signedStored.data());
    ++cases;
    errors += signedStored != signedBorder;
    bind(0,sampler);
    test("texture(image,vec2(-0.2,0.3))",Pixel{GLuint(-123456789),GLuint(-1),2147483647,731},"isampler2D");
    bind(0,0);
    destroy(1,&sampler);

    setup(2,GL_TEXTURE_2D_ARRAY);
    upload(GL_TEXTURE_2D_ARRAY,0,GL_RGBA32UI,5,3,2,0,GL_RGBA_INTEGER,GL_UNSIGNED_INT,data);
    test("texture(image,vec3(0.5,0.5,0.6))",pixel(22),"usampler2DArray");
    test("textureOffset(image,vec3(0.5,0.5,-2.0),ivec2(0,1))",pixel(12),"usampler2DArray");
    setup(3,GL_TEXTURE_RECTANGLE);
    glTexImage2D(GL_TEXTURE_RECTANGLE,0,GL_RGBA32UI,5,3,0,GL_RGBA_INTEGER,GL_UNSIGNED_INT,data);
    test("texture(image,vec2(3.5,0.5))",pixel(3),"usampler2DRect");
    glDeleteTextures(4,textures);
    std::printf("cases=%d errors=%d\n",cases,errors);
    return !errors;
}

int main()
{
    const auto window = CreateWindowW(L"STATIC", L"Integer sampling", WS_OVERLAPPEDWINDOW,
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
    std::puts(ok ? "GL_INTEGER_SAMPLING_OK" : "GL_INTEGER_SAMPLING_FAIL");
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(first);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    return ok ? 0 : 1;
}
