// GL client arrays through the compatibility profile. Each draw reads
// new bytes at the same address, interleaved or in separate arrays.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>

#include <cstdio>

struct Color {
    GLubyte r, g, b, a;
    bool operator==(const Color&) const = default;
};

struct Vertex {
    GLfloat x, y;
    Color color;
    GLfloat s, t;
};

// A single indexed draw spans more than the initial 1 MiB of streaming
// space. A discard between the position and color uploads loses positions.
static bool separated() {
    constexpr unsigned n = 65538;
    static GLfloat position[n][2]{}, floating[n][4]{};
    static GLushort normalized[n][3]{};
    glDisable(GL_DITHER);
    glViewport(0, 0, 8, 8);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, position);
    const GLuint indices[][3]{{0, 1, n - 1}, {n - 3, n - 2, n - 1}};
    for (unsigned i = 0; i < 2; ++i) {
        const auto& list = indices[i];
        for (unsigned j = 0; j < 3; ++j) {
            const unsigned k = list[j];
            position[k][0] = j == 1 ? 3 : -1;
            position[k][1] = j == 2 ? 3 : -1;
            floating[k][0] = floating[k][2] = floating[k][3] = 1;
            normalized[k][1] = normalized[k][2] = 65535;
        }
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        if (i == 0) glColorPointer(4, GL_FLOAT, 0, floating);
        else glColorPointer(3, GL_UNSIGNED_SHORT, 0, normalized);
        glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_INT, list);
        Color got{};
        glReadPixels(3, 3, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &got);
        const Color expected = i == 0 ? Color{255, 0, 255, 255} : Color{0, 255, 255, 255};
        if (got != expected || glGetError()) {
            std::printf("large client arrays pass %u got %d,%d,%d,%d\n", i, got.r, got.g, got.b, got.a);
            return false;
        }
    }
    return true;
}

// Repeat the same converted indices with a different first vertex. Then
// mutate one client array in place and grow the dynamic index buffer.
static bool repeated() {
    const Color ink[2]{{255, 0, 0, 255}, {0, 255, 0, 255}};
    Vertex v[8]{};
    for (unsigned i = 0; i < 8; ++i)
        v[i] = {(i + 1) & 2 ? 1.f : -1.f, i & 2 ? 1.f : -1.f, ink[i / 4], 0, 0};
    glVertexPointer(2, GL_FLOAT, sizeof(Vertex), &v[0].x);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(Vertex), &v[0].color);
    const GLubyte order[]{0, 1, 2, 0, 2, 3};
    GLubyte list[6];
    for (unsigned pass = 0; pass < 10; ++pass) {
        glClear(GL_COLOR_BUFFER_BIT);
        const unsigned which = pass < 4 ? pass % 2 : (pass / 2) % 2;
        if (pass < 4) {
            glDrawArrays(pass < 2 ? GL_TRIANGLE_FAN : GL_QUADS, which * 4, 4);
        } else {
            for (unsigned i = 0; i < 6; ++i) list[i] = order[i] + which * 4;
            glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_BYTE, list);
        }
        Color got{};
        glReadPixels(2, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &got);
        if (got != ink[which] || glGetError()) {
            std::printf("repeated indices pass %u got %d,%d,%d,%d\n", pass, got.r, got.g, got.b, got.a);
            return false;
        }
        if (pass == 6) {
            static GLuint degenerate[262146]{};
            glDrawElements(GL_TRIANGLES, 262146, GL_UNSIGNED_INT, degenerate);
        }
    }
    return true;
}

static bool exercise(unsigned turn) {
    auto blend = reinterpret_cast<PFNGLBLENDCOLORPROC>(wglGetProcAddress("glBlendColor"));
    if (!blend) return false;
    constexpr int width = 32, height = 16;
    glViewport(0, 0, width, height);
    glDisable(GL_DITHER);
    glEnable(GL_TEXTURE_2D);
    GLuint textures[2]{};
    glGenTextures(2, textures);
    const Color ink[2]{{255, 255, 69, 255}, {255, 255, 178, 255}};
    for (unsigned i = 0; i < 2; ++i) {
        glBindTexture(GL_TEXTURE_2D, textures[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &ink[i]);
    }
    Vertex v[3]{{-1, -1, {}, 0, 0}, {3, -1, {}, 2, 0}, {-1, 3, {}, 0, 2}};
    Color separate[3]{};
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glVertexPointer(2, GL_FLOAT, sizeof(Vertex), &v[0].x);
    glTexCoordPointer(2, GL_FLOAT, sizeof(Vertex), &v[0].s);
    glEnable(GL_SCISSOR_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_CONSTANT_COLOR, GL_ZERO);
    Color expected[width * height]{};
    for (int i = 0; i < width * height; ++i) {
        const unsigned index = i + turn;
        glScissor(i % width, i / width, 1, 1);
        if (index % 19 == 0) {
            // The masked clear uses a private draw with its own bindings.
            glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_FALSE);
            glClearColor(0, 1, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        }
        const bool split = index % 7 == 0;
        Color color{GLubyte(index), GLubyte(251 - index % 251), 255, GLubyte(index * 107)};
        for (int j = 0; j < 3; ++j) {
            separate[j] = color;
            v[j].color = split ? Color{} : color;
        }
        if (split) glColorPointer(4, GL_UNSIGNED_BYTE, 0, separate);
        else glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(Vertex), &v[0].color);
        const unsigned tile = index % 2;
        glBindTexture(GL_TEXTURE_2D, textures[tile]);
        const bool red = (index & 2) != 0;
        blend(red ? 1 : 0, red ? 0 : 1, 1, 1);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        expected[i] = {GLubyte(red ? color.r : 0), GLubyte(red ? 0 : color.g), ink[tile].b, color.a};
    }
    Color got[width * height]{};
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, got);
    // BGRA readback into misaligned, padded rows. Guard bytes after
    // each row must remain unchanged, including the end of the last one.
    constexpr unsigned pitch = (width + 1) * sizeof(Color);
    GLubyte reversed[1 + pitch * height]{};
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ROW_LENGTH, width + 1);
    glReadPixels(0, 0, width, height, GL_BGRA, turn % 2 ? GL_UNSIGNED_BYTE : GL_UNSIGNED_INT_8_8_8_8_REV, reversed + 1);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    glDeleteTextures(2, textures);
    unsigned mismatches = reversed[0] != 0;
    for (unsigned row = 0; row < height; ++row)
        for (unsigned b = 0; b < sizeof(Color); ++b)
            mismatches += reversed[1 + row * pitch + width * sizeof(Color) + b] != 0;
    for (int i = 0; i < width * height; ++i) {
        const auto* p = reversed + 1 + pitch * (i / width) + sizeof(Color) * (i % width);
        const Color bgra{p[2], p[1], p[0], p[3]};
        if (got[i] == expected[i] && bgra == expected[i]) continue;
        if (mismatches++ < 3)
            std::printf("pixel %d rgba=%d,%d,%d,%d bgra=%d,%d,%d,%d expected=%d,%d,%d,%d\n", i, got[i].r,
                        got[i].g, got[i].b, got[i].a, p[0], p[1], p[2], p[3],
                        expected[i].r, expected[i].g, expected[i].b, expected[i].a);
    }
    const auto error = glGetError();
    std::printf("turn %u pixels %d mismatches %u error %x\n", turn, width * height, mismatches, error);
    return !mismatches && !error;
}

int main() {
    HWND window = CreateWindowW(L"STATIC", L"Client arrays", WS_OVERLAPPEDWINDOW, 0, 0, 300, 240,
                                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    HDC dc = window ? GetDC(window) : nullptr;
    PIXELFORMATDESCRIPTOR pfd{sizeof(pfd), 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER,
                              PFD_TYPE_RGBA, 32};
    int format = dc ? ChoosePixelFormat(dc, &pfd) : 0;
    if (!format || !SetPixelFormat(dc, format, &pfd)) return 2;
    HGLRC contexts[] = {wglCreateContext(dc), wglCreateContext(dc)};
    bool ok = true;
    for (unsigned i = 0; i < 4; ++i) {
        if (!contexts[i % 2] || !wglMakeCurrent(dc, contexts[i % 2])) return 3;
        if (i < 2) ok &= separated() && repeated();
        ok &= exercise(i);
    }
    wglMakeCurrent(nullptr, nullptr);
    for (auto rc : contexts) wglDeleteContext(rc);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    std::puts(ok ? "GL_CLIENT_ARRAYS_OK" : "GL_CLIENT_ARRAYS_FAIL");
    return ok ? 0 : 1;
}
