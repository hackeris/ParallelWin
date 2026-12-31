// zig c++ -target aarch64-windows-gnu -O2 gl-clear-extra.cpp -o gl-clear-extra.exe -lgdi32 -lopengl32 -luser32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>

template<typename T> T entry(const char* name)
{
    auto address = reinterpret_cast<INT_PTR>(wglGetProcAddress(name));
    if (!address || address == -1 || (address >= 1 && address <= 3)) {
        std::printf("missing %s\n", name);
        std::exit(2);
    }
    return reinterpret_cast<T>(address);
}

bool exercise()
{
    const auto gen = entry<PFNGLGENFRAMEBUFFERSPROC>("glGenFramebuffers");
    const auto bind = entry<PFNGLBINDFRAMEBUFFERPROC>("glBindFramebuffer");
    const auto attach = entry<PFNGLFRAMEBUFFERTEXTURE2DPROC>("glFramebufferTexture2D");
    const auto status = entry<PFNGLCHECKFRAMEBUFFERSTATUSPROC>("glCheckFramebufferStatus");
    const auto remove = entry<PFNGLDELETEFRAMEBUFFERSPROC>("glDeleteFramebuffers");
    const auto cleari = entry<PFNGLCLEARBUFFERIVPROC>("glClearBufferiv");
    const auto clearf = entry<PFNGLCLEARBUFFERFVPROC>("glClearBufferfv");
    const auto clearui = entry<PFNGLCLEARBUFFERUIVPROC>("glClearBufferuiv");
    const auto clearfi = entry<PFNGLCLEARBUFFERFIPROC>("glClearBufferfi");
    glClearColor(.25f, .5f, .75f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_RASTERIZER_DISCARD);
    glClearColor(0, 1, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    const GLfloat ignored[] = {1.f, 0.f, 1.f, 0.f};
    clearf(GL_COLOR, 0, ignored);
    glDisable(GL_RASTERIZER_DISCARD);
    GLubyte rgba[4]{};
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    std::printf("discard=%u,%u,%u,%u error=%04x\n",rgba[0],rgba[1],rgba[2],rgba[3],glGetError());
    bool ok = std::abs(int(rgba[0])-64)<=1 && std::abs(int(rgba[1])-128)<=1 &&
              std::abs(int(rgba[2])-191)<=1 && rgba[3]==255;
    clearfi(GL_COLOR, 0, .5f, 0);
    GLenum a = glGetError();
    clearfi(GL_DEPTH_STENCIL, 1, .5f, 123);
    GLenum b = glGetError();
    std::printf("errors=%04x,%04x expected=%04x,%04x\n",a,b,GL_INVALID_ENUM,GL_INVALID_VALUE);
    ok &= a==GL_INVALID_ENUM && b==GL_INVALID_VALUE;
    const GLint iv[4] = {};
    const GLuint uv[4] = {};
    cleari(GL_DEPTH, 0, iv);
    GLenum d = glGetError();
    clearui(GL_STENCIL, 0, uv);
    GLenum e = glGetError();
    clearf(GL_STENCIL, 0, ignored);
    GLenum f = glGetError();
    clearf(GL_DEPTH, 1, ignored);
    GLenum g = glGetError();
    cleari(GL_STENCIL, -1, iv);
    GLenum h = glGetError();
    std::printf("invalid typed buffers=%04x,%04x,%04x indices=%04x,%04x\n", d,e,f,g,h);
    ok &= d==GL_INVALID_ENUM && e==GL_INVALID_ENUM && f==GL_INVALID_ENUM && g==GL_INVALID_VALUE && h==GL_INVALID_VALUE;
    GLuint ff, tex;
    gen(1,&ff);
    bind(GL_FRAMEBUFFER,ff);
    glClear(GL_COLOR_BUFFER_BIT);
    GLenum incomplete = glGetError();
    std::printf("incomplete framebuffer=%04x\n", incomplete);
    ok &= incomplete == GL_INVALID_FRAMEBUFFER_OPERATION;
    glGenTextures(1,&tex);
    glBindTexture(GL_TEXTURE_2D,tex);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA32UI,4,4,0,GL_RGBA_INTEGER,GL_UNSIGNED_INT,nullptr);
    attach(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,tex,0);
    if (status(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE || glGetError()!=GL_NO_ERROR) return false;
    const GLuint full[]={0x81234567u, 0x12345678u, 0x89abcdefu, 0x77777777u};
    const GLuint partial[]={0xdeadbeefu, 13, 0xabcdef09u, 102};
    for (int k=0;k<2;++k) {
        if (k) glColorMask(GL_TRUE,GL_FALSE,GL_TRUE,GL_FALSE);
        clearui(GL_COLOR,0,k?partial:full);
        GLuint p[4]{};
        glReadPixels(1,1,1,1,GL_RGBA_INTEGER,GL_UNSIGNED_INT,p);
        GLenum err=glGetError();
        std::printf("%s u32=%08x,%08x,%08x,%08x error=%04x\n",k?"partial":"full",p[0],p[1],p[2],p[3],err);
        ok &= err==GL_NO_ERROR;
        for(int i=0;i<4;++i)ok &= p[i]==(k && !(i&1) ? partial[i] : full[i]);
    }
    glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA32I,4,4,0,GL_RGBA_INTEGER,GL_INT,nullptr);
    if (status(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE || glGetError()!=GL_NO_ERROR) return false;
    const GLint signed_values[] = {-2147483647, 2147483647, -0x01020305, 123456789};
    const GLint signed_next[] = {99, -322333437, 88, 0x12345678};
    const GLint zeros[4] = {};
    cleari(GL_COLOR,0,zeros);
    glEnable(GL_RASTERIZER_DISCARD);
    cleari(GL_COLOR,0,signed_values);
    glDisable(GL_RASTERIZER_DISCARD);
    glScissor(1,1,2,2);
    glEnable(GL_SCISSOR_TEST);
    cleari(GL_COLOR,0,signed_values);
    glColorMask(GL_FALSE,GL_TRUE,GL_FALSE,GL_TRUE);
    cleari(GL_COLOR,0,signed_next);
    glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
    glDisable(GL_SCISSOR_TEST);
    GLint inside[4]{}, outside[4]{};
    glReadPixels(1,1,1,1,GL_RGBA_INTEGER,GL_INT,inside);
    glReadPixels(0,0,1,1,GL_RGBA_INTEGER,GL_INT,outside);
    GLenum error=glGetError();
    std::printf("signed inside=%d,%d,%d,%d outside=%d,%d,%d,%d error=%04x\n",
                inside[0],inside[1],inside[2],inside[3],outside[0],outside[1],outside[2],outside[3],error);
    ok &= error==GL_NO_ERROR;
    for(int i=0;i<4;++i) ok &= outside[i]==0 && inside[i]==(i&1 ? signed_next[i] : signed_values[i]);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA32F,4,4,0,GL_RGBA,GL_FLOAT,nullptr);
    if (status(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE || glGetError()!=GL_NO_ERROR) return false;
    glClearColor(1.5f,-2.f,3.25f,4.125f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLfloat hdr[4]{};
    glReadPixels(0,0,1,1,GL_RGBA,GL_FLOAT,hdr);
    error=glGetError();
    std::printf("hdr=%.3f,%.3f,%.3f,%.3f error=%04x\n",hdr[0],hdr[1],hdr[2],hdr[3],error);
    ok &= error==GL_NO_ERROR && hdr[0]==1.5f && hdr[1]==-2.f && hdr[2]==3.25f && hdr[3]==4.125f;
    bind(GL_FRAMEBUFFER,0);
    remove(1,&ff);
    glDeleteTextures(1,&tex);
    return ok;
}
int main()
{
    const auto window = CreateWindowW(L"STATIC", L"GL clear", WS_OVERLAPPEDWINDOW,
                                       0, 0, 300, 240, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    const auto dc = window ? GetDC(window) : nullptr;
    PIXELFORMATDESCRIPTOR format{};
    format.nSize = sizeof(format);
    format.nVersion = 1;
    format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    format.iPixelType = PFD_TYPE_RGBA;
    format.cColorBits = 32;
    format.cDepthBits = 24;
    format.cStencilBits = 8;
    if (!dc || !SetPixelFormat(dc, ChoosePixelFormat(dc, &format), &format)) return 4;
    const auto context = wglCreateContext(dc);
    if (!context || !wglMakeCurrent(dc, context)) return 5;
    std::printf("renderer=%s version=%s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    const bool ok = exercise();
    std::puts(ok ? "GL_CLEAR_EXTRA_OK" : "GL_CLEAR_EXTRA_FAIL");
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(context);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    return ok ? 0 : 1;
}
