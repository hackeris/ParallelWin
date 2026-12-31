// Import the Windows OpenGL 1.1 ABI directly. Loading the program already
// exercises the DLL import table, before any optional WGL extension lookup.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {
using Pixel = std::array<GLubyte, 4>;

int fail(const char* stage)
{
    std::printf("OPENGL_LEGACY_FAIL %s (GL error %#x, Win32 error %#lx)\n", stage, glGetError(), GetLastError());
    return 1;
}

bool at(GLint x, GLint y, Pixel expected)
{
    Pixel pixel{};
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
    if (pixel == expected) return true;
    std::printf("Pixel at %d,%d was %u,%u,%u,%u\n", x, y, pixel[0], pixel[1], pixel[2], pixel[3]);
    return false;
}

bool immediate()
{
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_POINTS);
    glColor3ub(1, 2, 3);
    glVertex2d(.5, .5);
    glEnd();
    glFinish();

    LARGE_INTEGER start{}, stop{}, freq{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&start);
    glBegin(GL_POINTS);
    for (unsigned i = 0; i < 2048; ++i) {
        glColor4ub(i & 127, 255, i >> 7, 255);
        glVertex2f((i & 127) + .5f, (i >> 7) + .5f);
    }
    glEnd();
    glFinish();
    QueryPerformanceCounter(&stop);
    std::printf("2048 points %.3f ms\n", 1000.0 * (stop.QuadPart - start.QuadPart) / freq.QuadPart);
    std::array<Pixel, 2048> pixels{};
    glReadPixels(0, 0, 128, 16, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    for (unsigned i = 0; i < pixels.size(); ++i) {
        const Pixel expected{GLubyte(i & 127), 255, GLubyte(i >> 7), 255};
        if (pixels[i] != expected) return false;
    }

    glBegin(GL_POINTS);
    const GLushort color[] = {0xffff, 0, 0xffff};
    glColor3usv(color);
    const GLdouble coords[] = {21, 41, 0, 2};
    glVertex4dv(coords);
    glMatrixMode(GL_MODELVIEW);  // Illegal inside Begin/End. It must not be reordered.
    glColor3ub(10, 20, 30);
    glVertex2d(12.5, 20.5);
    glEnd();
    if (glGetError() != GL_INVALID_OPERATION || glGetError() != GL_NO_ERROR) return false;
    return at(10, 20, {255, 0, 255, 255}) && at(12, 20, {10, 20, 30, 255});
}

bool state_vectors()
{
    // Place sentinels immediately after each query to catch length errors.
    GLdouble matrix[17]{};
    matrix[16] = 71;
    glPushMatrix();
    GLdouble move[16]{};
    move[0] = move[5] = move[10] = move[15] = 1;
    move[12] = -8;
    glLoadMatrixd(move);
    GLfloat scale[16]{};
    scale[0] = scale[5] = 2;
    scale[10] = scale[15] = 1;
    glMultMatrixf(scale);
    glGetDoublev(GL_MODELVIEW_MATRIX, matrix);
    glPopMatrix();
    if (matrix[0] != 2 || matrix[12] != -8 || matrix[15] != 1 || matrix[16] != 71) return false;
    GLboolean mask[5]{0, 0, 0, 0, 17};
    glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_FALSE);
    glGetBooleanv(GL_COLOR_WRITEMASK, mask);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    if (!mask[0] || mask[1] || !mask[2] || mask[3] || mask[4] != 17) return false;
    GLint viewport[5]{0, 0, 0, 0, -9};
    glGetIntegerv(GL_VIEWPORT, viewport);
    if (viewport[2] != 128 || viewport[3] != 96 || viewport[4] != -9) return false;
    GLint guard = 71;
    glGetIntegerv(0xffffffffu, &guard);
    if (guard != 71 || glGetError() != GL_INVALID_ENUM) return false;

    const GLdouble plane[]{1, 2, 3, -10};
    GLdouble result[5]{0, 0, 0, 0, 123};
    glClipPlane(GL_CLIP_PLANE0, plane);
    glGetClipPlane(GL_CLIP_PLANE0, result);
    if (std::memcmp(plane, result, sizeof(plane)) || result[4] != 123) return false;
    glTexGendv(GL_S, GL_OBJECT_PLANE, plane);
    GLuint texture = 0;
    glGenTextures(1, &texture);
    if (glIsTexture(texture)) return false;
    glBindTexture(GL_TEXTURE_2D, texture);
    if (!glIsTexture(texture)) return false;
    GLfloat values[5]{0, 0, 0, 0, 57};
    glGetTexGenfv(GL_S, GL_OBJECT_PLANE, values);
    if (values[0] != 1 || values[3] != -10 || values[4] != 57) return false;
    const GLfloat color[]{.125f, .25f, .5f, 1};
    glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, color);
    glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, values);
    if (std::memcmp(color, values, sizeof(color)) || values[4] != 57) return false;
    glDeleteTextures(1, &texture);
    if (glIsTexture(texture)) return false;
    GLint direction[]{1, 2, -3}, readback[]{0, 0, 0, 42};
    glLightiv(GL_LIGHT0, GL_SPOT_DIRECTION, direction);
    glGetLightiv(GL_LIGHT0, GL_SPOT_DIRECTION, readback);
    if (std::memcmp(direction, readback, sizeof(direction)) || readback[3] != 42) return false;
    glMaterialfv(GL_FRONT, GL_DIFFUSE, color);
    glGetMaterialfv(GL_FRONT, GL_DIFFUSE, values);
    return !std::memcmp(color, values, sizeof(color)) && values[4] == 57;
}

bool lists()
{
    const GLuint list = glGenLists(1);
    if (!list) return false;
    glNewList(list, GL_COMPILE);
    glColor3ub(88, 99, 111);
    const GLdouble a[]{0, 0}, b[]{8, 8};
    glRectdv(a, b);
    glEndList();
    if (!glIsList(list)) return false;
    glPushMatrix();
    glTranslated(20, 20, 0);
    glScaled(2, 2, 1);
    glCallList(list);
    glPopMatrix();
    glDeleteLists(list, 1);
    glFlush();
    return !glIsList(list) && at(34, 34, {88, 99, 111, 255}) && at(37, 34, {0, 0, 0, 255});
}

bool stipple()
{
    glEnable(GL_LINE_STIPPLE);
    glLineStipple(2, 0xaaaa);
    glBegin(GL_LINES);
    glColor3ub(255, 255, 255);
    glVertex2d(8, 50.5);
    glVertex2d(104, 50.5);
    glEnd();
    glDisable(GL_LINE_STIPPLE);
    std::array<Pixel, 96> line{};
    glReadPixels(8, 50, 96, 1, GL_RGBA, GL_UNSIGNED_BYTE, line.data());
    int lit = 0, changes = 0;
    for (unsigned i = 0; i < line.size(); ++i) {
        lit += line[i][0] == 255;
        changes += i && line[i] != line[i - 1];
    }
    std::printf("Stipple pixels %d transitions %d\n", lit, changes);
    return lit == 48 && changes == 47;
}
} // namespace

int main()
{
    HWND window = CreateWindowExW(0, L"STATIC", L"ParallelWin OpenGL 1.1", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                  120, 200, 320, 280, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) return fail("create window");
    HDC dc = GetDC(window);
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
    std::printf("OpenGL %s on %s\n", glGetString(GL_VERSION), glGetString(GL_RENDERER));
    glViewport(0, 0, 128, 96);
    glDisable(GL_DITHER);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, 128, 0, 96, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    if (!immediate() || glGetError()) return fail("immediate mode and ordering");
    if (!state_vectors() || glGetError()) return fail("state and vector queries");
    if (!lists() || glGetError()) return fail("display lists");
    if (!stipple() || glGetError()) return fail("line stipple");
    if (!SwapBuffers(dc)) return fail("present");
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(context);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    std::puts("OPENGL_LEGACY_OK");
    return 0;
}
