// Link opengl32, user32 and gdi32. Programs and GL objects are private to
// each context. Their vertex stages and some pixel stages are identical.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <cstdio>
#include <cstdlib>

template<typename T> static T entry(const char* name) {
    auto p = reinterpret_cast<INT_PTR>(wglGetProcAddress(name));
    if (p == -1 || (p >= 0 && p <= 3)) {
        std::printf("missing %s\n", name);
        std::exit(2);
    }
    return reinterpret_cast<T>(p);
}

constexpr unsigned workers = 4, draws = 40;
static HANDLE start;

static unsigned value(unsigned lane, unsigned i) {
    return i % 4 == 0 ? 16 : 24 + ((lane * draws + i) * 43) % 200;
}

static bool link_and_draw(unsigned lane) {
    const auto makeShader = entry<PFNGLCREATESHADERPROC>("glCreateShader");
    const auto source = entry<PFNGLSHADERSOURCEPROC>("glShaderSource");
    const auto compile = entry<PFNGLCOMPILESHADERPROC>("glCompileShader");
    const auto destroyShader = entry<PFNGLDELETESHADERPROC>("glDeleteShader");
    const auto make = entry<PFNGLCREATEPROGRAMPROC>("glCreateProgram");
    const auto attach = entry<PFNGLATTACHSHADERPROC>("glAttachShader");
    const auto link = entry<PFNGLLINKPROGRAMPROC>("glLinkProgram");
    const auto get = entry<PFNGLGETPROGRAMIVPROC>("glGetProgramiv");
    const auto log = entry<PFNGLGETPROGRAMINFOLOGPROC>("glGetProgramInfoLog");
    const auto use = entry<PFNGLUSEPROGRAMPROC>("glUseProgram");
    const auto release = entry<PFNGLDELETEPROGRAMPROC>("glDeleteProgram");
    const auto newArray = entry<PFNGLGENVERTEXARRAYSPROC>("glGenVertexArrays");
    const auto array = entry<PFNGLBINDVERTEXARRAYPROC>("glBindVertexArray");
    GLuint vao = 0;
    newArray(1, &vao);
    array(vao);
    const char* vertex =
        "#version 330\nvoid main(){gl_Position=vec4(gl_VertexID==1 ? 3.0:-1.0,"
        "gl_VertexID==2 ? 3.0:-1.0,0.0,1.0);}";
    for (unsigned i = 0; i < draws; ++i) {
        char fragment[240];
        std::snprintf(fragment, sizeof fragment,
            "#version 330\nout vec4 color;void main(){color=vec4(%u.0/255.0,0.25,0.75,1.0);}", value(lane, i));
        const GLuint p = make();
        for (unsigned j = 0; j != 2; ++j) {
            const GLuint s = makeShader(j ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
            const char* text = j ? fragment : vertex;
            source(s, 1, &text, nullptr);
            compile(s);
            attach(p, s);
            destroyShader(s);
        }
        link(p);
        GLint linked = 0;
        get(p, GL_LINK_STATUS, &linked);
        if (!linked) {
            char error[320]{};
            log(p, sizeof error, nullptr, error);
            std::printf("thread %u program %u failed %s\n", lane, i, error);
            return false;
        }
        use(p);
        glViewport(i, 0, 1, 1);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        use(0);
        release(p);
    }
    GLubyte pixels[draws][4]{};
    glReadPixels(0, 0, draws, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    for (unsigned i = 0; i < draws; ++i) {
        if (std::abs(int(pixels[i][0]) - int(value(lane, i))) > 1 ||
            std::abs(int(pixels[i][1]) - 64) > 1 || std::abs(int(pixels[i][2]) - 191) > 1) {
            std::printf("thread %u pixel %u got %u/%u/%u expected %u/64/191\n",
                lane, i, pixels[i][0], pixels[i][1], pixels[i][2], value(lane, i));
            return false;
        }
    }
    return glGetError() == GL_NO_ERROR;
}

static DWORD WINAPI exercise(void* p) {
    if (WaitForSingleObject(start, INFINITE) != WAIT_OBJECT_0) return 1;
    auto window = CreateWindowW(L"STATIC", L"GL stages", WS_POPUP, 0, 0, 128, 48,
                                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    auto dc = window ? GetDC(window) : nullptr;
    PIXELFORMATDESCRIPTOR f{};
    f.nSize = sizeof f;
    f.nVersion = 1;
    f.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    f.iPixelType = PFD_TYPE_RGBA;
    f.cColorBits = 32;
    if (!dc || !SetPixelFormat(dc, ChoosePixelFormat(dc, &f), &f)) return 2;
    auto ctx = wglCreateContext(dc);
    if (!ctx || !wglMakeCurrent(dc, ctx)) return 3;
    const bool ok = link_and_draw(*static_cast<const unsigned*>(p));
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(ctx);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    return ok ? 0 : 4;
}

int main() {
    start = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!start) return 2;
    HANDLE threads[workers]{};
    unsigned lanes[workers]{};
    for (unsigned i = 0; i < workers; ++i) {
        lanes[i] = i;
        threads[i] = CreateThread(nullptr, 0, exercise, lanes + i, 0, nullptr);
        if (!threads[i]) return 3;
    }
    SetEvent(start);
    bool ok = true;
    for (unsigned i = 0; i < workers; ++i) {
        DWORD status = 1;
        if (WaitForSingleObject(threads[i], INFINITE) != WAIT_OBJECT_0 ||
            !GetExitCodeThread(threads[i], &status) || status) {
            std::printf("thread=%u status=%lu\n", i, status);
            ok = false;
        }
        CloseHandle(threads[i]);
    }
    CloseHandle(start);
    std::printf("contexts=%u programs=%u\n", workers, workers * draws);
    std::puts(ok ? "GL_STAGE_PARALLEL_OK" : "GL_STAGE_PARALLEL_FAIL");
    return ok ? 0 : 1;
}
