// Exercise packed, padded and transposed uniform updates across successive frames.
// Link opengl32, gdi32 and user32.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <string>
#include <array>
#include <cstring>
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

static bool exercise() {
    const auto use = entry<PFNGLUSEPROGRAMPROC>("glUseProgram");
    const auto destroy = entry<PFNGLDELETEPROGRAMPROC>("glDeleteProgram");
    const auto location = entry<PFNGLGETUNIFORMLOCATIONPROC>("glGetUniformLocation");
    const auto vector3 = entry<PFNGLUNIFORM3FVPROC>("glUniform3fv");
    const auto vector4 = entry<PFNGLUNIFORM4FVPROC>("glUniform4fv");
    const auto integer = entry<PFNGLUNIFORM3IVPROC>("glUniform3iv");
    const auto word = entry<PFNGLUNIFORM4UIVPROC>("glUniform4uiv");
    const auto matrix = entry<PFNGLUNIFORMMATRIX4FVPROC>("glUniformMatrix4fv");
    const auto tall = entry<PFNGLUNIFORMMATRIX2X4FVPROC>("glUniformMatrix2x4fv");
    const auto wide = entry<PFNGLUNIFORMMATRIX4X3FVPROC>("glUniformMatrix4x3fv");
    const auto get = entry<PFNGLGETUNIFORMFVPROC>("glGetUniformfv");
    const GLuint p = program(R"(#version 330
        uniform mat4 transform;
        uniform vec3 position, normal;
        uniform vec4 palette[12];
        uniform vec3 strided[2];
        uniform mat2x4 columns[2];
        uniform mat4x3 rows[2];
        uniform uvec4 ids[2];
        uniform bvec3 flags;
        out vec4 color;
        void main() {
            bool ok = transform[3].y==14.0 && position==vec3(1,2,3) && normal==vec3(4,5,6)
                && palette[0]==vec4(1,2,3,4) && palette[11]==vec4(45,46,47,48)
                && strided[1]==vec3(4,5,6) && columns[1][1]==vec4(13,14,15,16)
                && rows[1][2]==vec3(15,19,23) && ids[1]==uvec4(4294967295u,3u,65536u,7u)
                && flags==bvec3(false,true,true);
            color = ok ? vec4(transform[0].x, 1.0, 0.0, 1.0) : vec4(1,0,1,1);
        }
    )");
    if (!p) return false;
    use(p);
    auto at = [&](const char* name) { return location(p,name); };
    const GLint m = at("transform"), a = at("position"), b = at("normal"), c = at("palette[0]");
    GLfloat source[48];
    for (int i=0;i<48;++i) source[i]=float(i+1);
    const GLint flags[]={0,-9,37};
    const GLuint ids[]={0,1,2,3,0xffffffffu,3,65536,7};
    auto reset = [&] {
        vector3(a,1,source);
        vector3(b,1,source+3);
        vector4(c,12,source);
    };
    reset();
    vector3(at("strided[0]"),2,source);
    tall(at("columns[0]"),2,GL_FALSE,source);
    wide(at("rows[0]"),2,GL_TRUE,source);
    word(at("ids[0]"),2,ids);
    integer(at("flags"),1,flags);
    int errors=0;
    glViewport(0,0,8,8);
    for (int i=0;i<24;++i) {
        reset();
        GLfloat v[16];
        std::memcpy(v,source,sizeof v);
        v[0]=float((i/3)%2);
        matrix(m,1,GL_FALSE,v);
        // A write starting at the final element may not touch its neighbors.
        const GLfloat tail[]={45,46,47,48, 9,9,9,9};
        vector4(at("palette[11]"),2,tail);
        glDrawArrays(GL_TRIANGLES,0,3);
        GLubyte sample[4]{};
        glReadPixels(3,3,1,1,GL_RGBA,GL_UNSIGNED_BYTE,sample);
        const auto error=glGetError();
        if (error || sample[0]!=int(v[0]*255) || sample[1]!=255 || sample[2]!=0) {
            if (!errors) std::printf("round=%d pixel=%u,%u,%u error=%04x\n",i,sample[0],sample[1],sample[2],error);
            ++errors;
        }
    }
    // Equal by floating-point comparison is not necessarily a bytewise match.
    const GLfloat signs[]={-0.0f,0.0f,-0.0f};
    GLfloat values[3]{};
    vector3(a,1,signs);
    get(p,a,values);
    errors+=std::memcmp(signs,values,sizeof signs)!=0;
    vector3(a,-1,source);
    errors+=glGetError()!=GL_INVALID_VALUE;
    std::printf("cases=26 errors=%d\n",errors);
    use(0);
    destroy(p);
    return !errors && glGetError()==GL_NO_ERROR;
}

int main()
{
    const auto window = CreateWindowW(L"STATIC", L"Uniform updates", WS_OVERLAPPEDWINDOW,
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
    std::puts(ok ? "GL_UNIFORM_UPDATES_OK" : "GL_UNIFORM_UPDATES_FAIL");
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(first);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    return ok ? 0 : 1;
}
