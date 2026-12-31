// Read back into GPU-backed pixel buffers and draw from the same storage.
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
    const char* vertex = "#version 330\nlayout(location=0) in vec4 tint; out vec4 sampleColor; void main() { sampleColor=tint;"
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
    const auto gen = entry<PFNGLGENBUFFERSPROC>("glGenBuffers");
    const auto bind = entry<PFNGLBINDBUFFERPROC>("glBindBuffer");
    const auto data = entry<PFNGLBUFFERDATAPROC>("glBufferData");
    const auto get = entry<PFNGLGETBUFFERSUBDATAPROC>("glGetBufferSubData");
    const auto map = entry<PFNGLMAPBUFFERRANGEPROC>("glMapBufferRange");
    const auto unmap = entry<PFNGLUNMAPBUFFERPROC>("glUnmapBuffer");
    const auto destroy = entry<PFNGLDELETEBUFFERSPROC>("glDeleteBuffers");
    const auto use = entry<PFNGLUSEPROGRAMPROC>("glUseProgram");
    const auto remove = entry<PFNGLDELETEPROGRAMPROC>("glDeleteProgram");
    const auto pointer = entry<PFNGLVERTEXATTRIBPOINTERPROC>("glVertexAttribPointer");
    const auto enable = entry<PFNGLENABLEVERTEXATTRIBARRAYPROC>("glEnableVertexAttribArray");
    const auto compressed = entry<PFNGLCOMPRESSEDTEXIMAGE2DPROC>("glCompressedTexImage2D");
    const auto readCompressed = entry<PFNGLGETCOMPRESSEDTEXIMAGEPROC>("glGetCompressedTexImage");
    const auto texBuffer = entry<PFNGLTEXBUFFERPROC>("glTexBuffer");
    const GLuint p = program("#version 330\nin vec4 sampleColor; out vec4 result;"
                             "void main() { result=sampleColor; }");
    const GLuint q = program("#version 330\nuniform samplerBuffer colors; out vec4 result;"
                             "void main() { result=texelFetch(colors,6); }");
    if (!p || !q) return false;
    constexpr GLubyte red[] = {255,0,0,255}, green[] = {0,255,0,255}, blue[] = {0,0,255,255};
    GLuint b, textures[2];
    gen(1,&b);
    bind(GL_ARRAY_BUFFER,b);
    GLubyte start[64];
    for (unsigned i=0;i<sizeof(start);i+=4) std::memcpy(start+i,red,4);
    data(GL_ARRAY_BUFFER,sizeof(start),start,GL_DYNAMIC_DRAW);
    enable(0);
    pointer(0,4,GL_UNSIGNED_BYTE,GL_TRUE,4,reinterpret_cast<void*>(24));
    glGenTextures(2,textures);
    glBindTexture(GL_TEXTURE_BUFFER,textures[0]);
    texBuffer(GL_TEXTURE_BUFFER,GL_RGBA8,b);
    glBindTexture(GL_TEXTURE_2D,textures[1]);
    const GLubyte image[12] = {0,0,255,255, 0,0,255,255, 0,0,255,255};
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,3,1,0,GL_RGBA,GL_UNSIGNED_BYTE,image);
    glViewport(0,0,8,8);
    int cases=0, errors=0;
    auto verify = [&](const char* label, const GLubyte* color) {
        GLubyte cpu[12]{};
        get(GL_ARRAY_BUFFER,24,sizeof(cpu),cpu);
        ++cases;
        if (std::memcmp(cpu,color,4) || std::memcmp(cpu+4,color,4) || std::memcmp(cpu+8,color,4)) {
            ++errors;
            std::printf("%s CPU=%u,%u,%u\n",label,cpu[0],cpu[1],cpu[2]);
        }
        for (auto programID : {p,q}) {
            use(programID);
            glClearColor(0,0,0,1);
            glClear(GL_COLOR_BUFFER_BIT);
            glDrawArrays(GL_TRIANGLES,0,3);
            GLubyte sample[4]{};
            glReadPixels(3,3,1,1,GL_RGBA,GL_UNSIGNED_BYTE,sample);
            const GLenum err = glGetError();
            ++cases;
            if (err || std::memcmp(sample,color,3)) {
                ++errors;
                std::printf("%s %s=%u,%u,%u error=%04x\n",label,programID==p?"VBO":"TBO",sample[0],sample[1],sample[2],err);
            }
        }
    };
    verify("initial",red);
    // Offset 4 + one 16-byte row + one pixel. Both GPU views already exist.
    auto pack = [&](bool on) {
        bind(GL_PIXEL_PACK_BUFFER,on ? b : 0);
        glPixelStorei(GL_PACK_ROW_LENGTH,on ? 4 : 0);
        glPixelStorei(GL_PACK_SKIP_ROWS,on ? 1 : 0);
        glPixelStorei(GL_PACK_SKIP_PIXELS,on ? 1 : 0);
    };
    pack(true);
    glClearColor(0,1,0,1);
    glClear(GL_COLOR_BUFFER_BIT);
    glReadPixels(0,0,3,1,GL_RGBA,GL_UNSIGNED_BYTE,reinterpret_cast<void*>(4));
    pack(false);
    verify("framebuffer",green);
    pack(true);
    glGetTexImage(GL_TEXTURE_2D,0,GL_RGBA,GL_UNSIGNED_BYTE,reinterpret_cast<void*>(4));
    pack(false);
    verify("texture",blue);
    bind(GL_PIXEL_PACK_BUFFER,b);
    if (!map(GL_ARRAY_BUFFER,0,sizeof(start),GL_MAP_READ_BIT)) return false;
    glReadPixels(0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
    ++cases;
    if (glGetError()!=GL_INVALID_OPERATION) ++errors;
    glGetTexImage(GL_TEXTURE_2D,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
    ++cases;
    if (glGetError()!=GL_INVALID_OPERATION) ++errors;
    bind(GL_PIXEL_UNPACK_BUFFER,b);
    glTexSubImage2D(GL_TEXTURE_2D,0,0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
    ++cases;
    if (glGetError()!=GL_INVALID_OPERATION) ++errors;
    bind(GL_PIXEL_UNPACK_BUFFER,0);
    if (!unmap(GL_ARRAY_BUFFER)) return false;
    glReadPixels(0,0,3,1,GL_RGBA,GL_UNSIGNED_BYTE,reinterpret_cast<void*>(56));
    ++cases;
    if (glGetError()!=GL_INVALID_OPERATION) ++errors;
    bind(GL_PIXEL_PACK_BUFFER,0);
    if (std::strstr(reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS)), "GL_EXT_texture_compression_s3tc")) {
        const GLubyte yellow[] = {255,255,0,255};
        GLubyte encoded[16];
        for (unsigned i=0;i<sizeof(encoded);i+=4) std::memcpy(encoded+i,yellow,4);
        compressed(GL_TEXTURE_2D,0,GL_COMPRESSED_RGBA_S3TC_DXT1_EXT,8,4,0,sizeof(encoded),encoded);
        bind(GL_PIXEL_PACK_BUFFER,b);
        readCompressed(GL_TEXTURE_2D,0,reinterpret_cast<void*>(24));
        bind(GL_PIXEL_PACK_BUFFER,0);
        verify("compressed",yellow);
    }
    use(0);
    remove(p);
    remove(q);
    glDeleteTextures(2,textures);
    destroy(1,&b);
    std::printf("cases=%d errors=%d\n",cases,errors);
    return !errors && glGetError()==GL_NO_ERROR;
}

int main()
{
    const auto window = CreateWindowW(L"STATIC", L"Pixel buffer aliases", WS_OVERLAPPEDWINDOW,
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
    std::puts(ok ? "GL_PACK_ALIAS_OK" : "GL_PACK_ALIAS_FAIL");
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(first);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    return ok ? 0 : 1;
}
