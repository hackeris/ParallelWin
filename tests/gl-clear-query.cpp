// zig c++ -target aarch64-windows-gnu -O2 gl-clear-query.cpp -o gl-clear-query.exe -lgdi32 -lopengl32 -luser32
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

void triangle()
{
    glColor4ub(32, 64, 96, 128);
    glBegin(GL_TRIANGLES);
    glVertex2f(-1, -1);
    glVertex2f(3, -1);
    glVertex2f(-1, 3);
    glEnd();
}

void clear()
{
    glEnable(GL_SCISSOR_TEST);
    glScissor(1, 1, 2, 2);
    glColorMask(GL_TRUE, GL_FALSE, GL_FALSE, GL_TRUE);
    glStencilMask(0x0f);
    glClearColor(1, 0, 0, 1);
    glClearDepth(.5);
    glClearStencil(11);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glStencilMask(0xff);
    glDisable(GL_SCISSOR_TEST);
}

bool exercise()
{
    const auto gen = entry<PFNGLGENQUERIESPROC>("glGenQueries");
    const auto begin = entry<PFNGLBEGINQUERYPROC>("glBeginQuery");
    const auto end = entry<PFNGLENDQUERYPROC>("glEndQuery");
    const auto get = entry<PFNGLGETQUERYOBJECTUIVPROC>("glGetQueryObjectuiv");
    const auto remove = entry<PFNGLDELETEQUERIESPROC>("glDeleteQueries");
    glViewport(0, 0, 4, 4);
    bool ok = true;
    for (GLenum kind : {GL_SAMPLES_PASSED, GL_ANY_SAMPLES_PASSED, GL_PRIMITIVES_GENERATED}) {
        GLuint q;
        gen(1, &q);
        GLuint answers[3]{};
        for (int i = 0; i < 3; ++i) {
            begin(kind, q);
            if (i != 0) triangle();
            if (i != 1) clear();
            if (i != 0) triangle();
            end(kind);
            glFlush();
            DWORD start = GetTickCount();
            GLuint available = 0;
            do {
                get(q, GL_QUERY_RESULT_AVAILABLE, &available);
                if (GetTickCount() - start > 5000) return false;
                if (!available) Sleep(2);
            } while (!available);
            get(q, GL_QUERY_RESULT, &answers[i]);
        }
        remove(1, &q);
        GLubyte pixel[4]{};
        glReadPixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        const auto err = glGetError();
        std::printf("target=%04x clear=%u pair=%u pair_clear=%u pixel=%u,%u,%u,%u err=%04x\n",kind,
                    answers[0], answers[1], answers[2], pixel[0], pixel[1], pixel[2], pixel[3], err);
        ok &= answers[0] == 0 && answers[1] == answers[2] && err == GL_NO_ERROR;
        ok &= pixel[0] == 32 && pixel[1] == 64 && pixel[2] == 96 && pixel[3] == 128;
        if (kind != GL_PRIMITIVES_GENERATED) ok &= answers[1] != 0;
    }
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
    std::puts(ok ? "GL_CLEAR_QUERY_OK" : "GL_CLEAR_QUERY_FAIL");
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(context);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    return ok ? 0 : 1;
}
