#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/wglext.h>

#include <cstdio>
#include <cstring>

namespace {
template<class T> T entry(const char* name)
{
    const auto address = reinterpret_cast<INT_PTR>(wglGetProcAddress(name));
    return address > 3 ? reinterpret_cast<T>(address) : nullptr;
}

int fail(const char* stage)
{
    std::printf("OPENGL_TIMER_FAIL %s (GL error %#x, Win32 error %#lx)\n", stage, glGetError(), GetLastError());
    return 1;
}
}

int main(int argc, char** argv)
{
    const bool compatibility = argc == 2 && std::strcmp(argv[1], "compat") == 0;
    const auto window = CreateWindowExW(0, L"STATIC", L"ParallelWin OpenGL timer", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                       120, 180, 320, 280, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) return fail("create window");
    const HDC dc = GetDC(window);
    PIXELFORMATDESCRIPTOR pfd{};
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    const int format = ChoosePixelFormat(dc, &pfd);
    if (!format || !SetPixelFormat(dc, format, &pfd)) return fail("set pixel format");
    HGLRC context = wglCreateContext(dc);
    if (!context || !wglMakeCurrent(dc, context)) return fail("bootstrap context");
    if (!compatibility) {
        const auto create = entry<PFNWGLCREATECONTEXTATTRIBSARBPROC>("wglCreateContextAttribsARB");
        const int attrs[] = {WGL_CONTEXT_MAJOR_VERSION_ARB, 3, WGL_CONTEXT_MINOR_VERSION_ARB, 2,
                             WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB,
                             WGL_CONTEXT_FLAGS_ARB, WGL_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB, 0};
        const auto core = create ? create(dc, nullptr, attrs) : nullptr;
        if (!core || !wglMakeCurrent(dc, core)) return fail("create core context");
        wglDeleteContext(context);
        context = core;
    }

    const auto gen = entry<PFNGLGENQUERIESPROC>("glGenQueries");
    const auto erase = entry<PFNGLDELETEQUERIESPROC>("glDeleteQueries");
    const auto is_query = entry<PFNGLISQUERYPROC>("glIsQuery");
    const auto begin = entry<PFNGLBEGINQUERYPROC>("glBeginQuery");
    const auto end = entry<PFNGLENDQUERYPROC>("glEndQuery");
    const auto counter = entry<PFNGLQUERYCOUNTERPROC>("glQueryCounter");
    const auto get = entry<PFNGLGETQUERYIVPROC>("glGetQueryiv");
    const auto get_signed = entry<PFNGLGETQUERYOBJECTIVPROC>("glGetQueryObjectiv");
    const auto get_unsigned = entry<PFNGLGETQUERYOBJECTUIVPROC>("glGetQueryObjectuiv");
    const auto get_signed64 = entry<PFNGLGETQUERYOBJECTI64VPROC>("glGetQueryObjecti64v");
    const auto get_unsigned64 = entry<PFNGLGETQUERYOBJECTUI64VPROC>("glGetQueryObjectui64v");
    const auto get_integer64 = entry<PFNGLGETINTEGER64VPROC>("glGetInteger64v");
    const auto get_string_i = entry<PFNGLGETSTRINGIPROC>("glGetStringi");
    if (!gen || !erase || !is_query || !begin || !end || !counter || !get || !get_signed || !get_unsigned ||
        !get_signed64 || !get_unsigned64 || !get_integer64 || !get_string_i) return fail("get query functions");

    GLint count = 0;
    GLint64 count64 = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    get_integer64(GL_NUM_EXTENSIONS, &count64);
    bool advertised = false;
    for (GLint i = 0; i < count; ++i) {
        const auto* name = reinterpret_cast<const char*>(get_string_i(GL_EXTENSIONS, i));
        advertised |= name && std::strcmp(name, "GL_ARB_timer_query") == 0;
    }
    if (compatibility) {
        const auto* names = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
        advertised = advertised && names && std::strstr(names, "GL_ARB_timer_query");
    }
    if (!advertised || count64 != count) return fail("advertise timer queries");
    GLint timestamp_bits = 0, elapsed_bits = 0;
    get(GL_TIMESTAMP, GL_QUERY_COUNTER_BITS, &timestamp_bits);
    get(GL_TIME_ELAPSED, GL_QUERY_COUNTER_BITS, &elapsed_bits);
    if (timestamp_bits < 30 || elapsed_bits < 30) return fail("timer counter sizes");

    GLuint queries[3]{};
    gen(3, queries);
    if (!queries[0] || !queries[1] || !queries[2] || is_query(queries[0])) return fail("allocate query names");
    counter(queries[0], GL_TIMESTAMP);
    begin(GL_TIME_ELAPSED, queries[1]);
    GLint active = 0;
    get(GL_TIME_ELAPSED, GL_CURRENT_QUERY, &active);
    if (active != static_cast<GLint>(queries[1]) || !is_query(queries[1])) return fail("active elapsed query");
    glClearColor(0.3f, 0.5f, 0.7f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    end(GL_TIME_ELAPSED);
    counter(queries[2], GL_TIMESTAMP);

    GLuint64 start = 0, elapsed = 0, stop = 0;
    get_unsigned64(queries[0], GL_QUERY_RESULT, &start);
    get_unsigned64(queries[1], GL_QUERY_RESULT, &elapsed);
    get_unsigned64(queries[2], GL_QUERY_RESULT, &stop);
    GLint available = 0;
    GLuint available_unsigned = 0;
    get_signed(queries[1], GL_QUERY_RESULT_AVAILABLE, &available);
    get_unsigned(queries[2], GL_QUERY_RESULT_AVAILABLE, &available_unsigned);
    GLint64 signed_elapsed = 0, current = 0;
    get_signed64(queries[1], GL_QUERY_RESULT, &signed_elapsed);
    get_integer64(GL_TIMESTAMP, &current);
    GLfloat float_timestamp = 0;
    glGetFloatv(GL_TIMESTAMP, &float_timestamp);
    std::printf("OpenGL timer bits=%d/%d start=%llu elapsed=%llu stop=%llu current=%lld float=%.0f\n",
                timestamp_bits, elapsed_bits, static_cast<unsigned long long>(start), static_cast<unsigned long long>(elapsed),
                static_cast<unsigned long long>(stop), static_cast<long long>(current), static_cast<double>(float_timestamp));
    if (stop <= start || !elapsed || elapsed > stop - start || signed_elapsed != static_cast<GLint64>(elapsed) ||
        !available || !available_unsigned) return fail("GPU timer values");
    // The synchronous and queued queries must report nanoseconds on the same clock.
    constexpr GLuint64 tolerance_ns = 2000000000ull;
    if (current <= 0 || static_cast<GLuint64>(current) < stop || static_cast<GLuint64>(current) - stop > tolerance_ns)
        return fail("timestamp clock mismatch");
    const double float_delta = static_cast<double>(float_timestamp) - static_cast<double>(current);
    if (float_delta < -double(tolerance_ns) || float_delta > double(tolerance_ns) || glGetError() != GL_NO_ERROR)
        return fail("floating timestamp");

    GLuint64 unchanged = 0x1234567812345678ull;
    get_unsigned64(0, GL_QUERY_RESULT, &unchanged);
    if (glGetError() != GL_INVALID_OPERATION || unchanged != 0x1234567812345678ull) return fail("invalid query");
    erase(3, queries);
    if (is_query(queries[0]) || is_query(queries[1]) || is_query(queries[2]) || !SwapBuffers(dc))
        return fail("release queries and present");
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(context);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    std::puts("OPENGL_TIMER_OK");
    return 0;
}
