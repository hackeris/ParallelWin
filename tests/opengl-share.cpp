// Verifies legacy WGL sharing and sharing at context creation on real windows.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/wglext.h>

#include <array>
#include <cstdio>

namespace {
struct Surface {
    HWND window = nullptr;
    HDC dc = nullptr;

    explicit Surface(int x)
    {
        window = CreateWindowExW(0, L"STATIC", L"ParallelWin OpenGL sharing",
                                 WS_OVERLAPPEDWINDOW | WS_VISIBLE, x, 280, 370, 320,
                                 nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!window) return;
        dc = GetDC(window);
        if (!dc) return;
        PIXELFORMATDESCRIPTOR desc{};
        desc.nSize = sizeof(desc);
        desc.nVersion = 1;
        desc.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
        desc.iPixelType = PFD_TYPE_RGBA;
        desc.cColorBits = 32;
        const int format = ChoosePixelFormat(dc, &desc);
        if (!format || !SetPixelFormat(dc, format, &desc)) {
            ReleaseDC(window, dc);
            dc = nullptr;
        }
    }

    ~Surface()
    {
        if (dc) ReleaseDC(window, dc);
        if (window) DestroyWindow(window);
    }
};

using Pixel = std::array<GLubyte, 4>;

bool pixel_matches(const Pixel& expected)
{
    Pixel actual{};
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
    return actual == expected && glGetError() == GL_NO_ERROR;
}

bool shared_texture_matches(GLuint texture, const Pixel& expected)
{
    const auto gen = reinterpret_cast<PFNGLGENFRAMEBUFFERSPROC>(wglGetProcAddress("glGenFramebuffers"));
    const auto bind = reinterpret_cast<PFNGLBINDFRAMEBUFFERPROC>(wglGetProcAddress("glBindFramebuffer"));
    const auto attach = reinterpret_cast<PFNGLFRAMEBUFFERTEXTURE2DPROC>(wglGetProcAddress("glFramebufferTexture2D"));
    const auto status = reinterpret_cast<PFNGLCHECKFRAMEBUFFERSTATUSPROC>(wglGetProcAddress("glCheckFramebufferStatus"));
    const auto erase = reinterpret_cast<PFNGLDELETEFRAMEBUFFERSPROC>(wglGetProcAddress("glDeleteFramebuffers"));
    if (!gen || !bind || !attach || !status || !erase) return false;
    GLuint framebuffer = 0;
    gen(1, &framebuffer);
    bind(GL_FRAMEBUFFER, framebuffer);
    attach(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    const bool passed = status(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && pixel_matches(expected);
    bind(GL_FRAMEBUFFER, 0);
    erase(1, &framebuffer);
    return passed;
}

template<class Function>
Function entry(const char* name)
{
    const auto address = reinterpret_cast<INT_PTR>(wglGetProcAddress(name));
    return address > 3 ? reinterpret_cast<Function>(address) : nullptr;
}

bool shader_textures()
{
    const auto create_shader = entry<PFNGLCREATESHADERPROC>("glCreateShader");
    const auto shader_source = entry<PFNGLSHADERSOURCEPROC>("glShaderSource");
    const auto compile = entry<PFNGLCOMPILESHADERPROC>("glCompileShader");
    const auto create_program = entry<PFNGLCREATEPROGRAMPROC>("glCreateProgram");
    const auto attach = entry<PFNGLATTACHSHADERPROC>("glAttachShader");
    const auto link = entry<PFNGLLINKPROGRAMPROC>("glLinkProgram");
    const auto status = entry<PFNGLGETPROGRAMIVPROC>("glGetProgramiv");
    const auto use = entry<PFNGLUSEPROGRAMPROC>("glUseProgram");
    const auto location = entry<PFNGLGETUNIFORMLOCATIONPROC>("glGetUniformLocation");
    const auto tint = entry<PFNGLUNIFORM3FVPROC>("glUniform3fv");
    const auto offset = entry<PFNGLUNIFORM4FPROC>("glUniform4f");
    if (!create_shader || !shader_source || !compile || !create_program || !attach ||
        !link || !status || !use || !location || !tint || !offset) return false;

    const char* vertex = "#version 110\nvoid main() { gl_Position = gl_Vertex; }";
    const char* fragment = "#version 110\n"
        "uniform sampler2D image; uniform vec3 tint[2]; uniform vec4 offset;\n"
        "void main() { gl_FragColor = texture2D(image, vec2(0.5)) * vec4(tint[0] + tint[1], 1.0) + offset; }";
    const auto program = create_program();
    for (const GLenum stage : {GL_VERTEX_SHADER, GL_FRAGMENT_SHADER}) {
        const auto shader = create_shader(stage);
        shader_source(shader, 1, stage == GL_VERTEX_SHADER ? &vertex : &fragment, nullptr);
        compile(shader);
        attach(program, shader);
    }
    link(program);
    GLint linked = 0;
    status(program, GL_LINK_STATUS, &linked);
    if (!linked) return false;
    use(program);
    const GLint tint_location = location(program, "tint[0]");
    const GLint offset_location = location(program, "offset");
    if (tint_location < 0 || offset_location < 0) return false;
    constexpr GLfloat colors[] = {1, 0, 0, 0, 0, 1};
    tint(tint_location, -1, colors);
    if (glGetError() != GL_INVALID_VALUE) return false;
    tint(-1, 1, nullptr);
    tint(tint_location, 2, colors);
    offset(offset_location, 0, 32.0f / 255.0f, 0, 0);

    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    struct Texture {
        GLenum format;
        std::array<GLubyte, 2> texel;
        Pixel expected;
    };
    const Texture textures[] = {
        {GL_LUMINANCE, {64}, {64, 32, 64, 255}},
        {GL_LUMINANCE_ALPHA, {128, 96}, {128, 32, 128, 96}},
        {GL_ALPHA, {96}, {0, 32, 0, 96}},
    };
    glViewport(0, 0, 16, 16);
    for (const auto& image : textures) {
        const bool update = image.format == GL_LUMINANCE_ALPHA;
        glTexImage2D(GL_TEXTURE_2D, 0, image.format, 1, 1, 0, image.format, GL_UNSIGNED_BYTE,
                     update ? nullptr : image.texel.data());
        if (update) glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, image.format, GL_UNSIGNED_BYTE, image.texel.data());
        glBegin(GL_TRIANGLE_FAN);
        glVertex2f(-1, -1);
        glVertex2f(1, -1);
        glVertex2f(1, 1);
        glVertex2f(-1, 1);
        glEnd();
        if (!pixel_matches(image.expected)) {
            std::printf("OPENGL_SHARE texture format %#x or float uniforms failed\n", image.format);
            return false;
        }
    }
    glDeleteTextures(1, &texture);
    use(0);
    return true;
}
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const Surface first(410), second(810), third(1210);
    if (!first.dc || !second.dc || !third.dc) return 1;
    const HGLRC source = wglCreateContext(first.dc);
    const HGLRC receiver = wglCreateContext(second.dc);
    if (!source || !receiver || !wglMakeCurrent(first.dc, source)) return 2;

    std::printf("OPENGL_SHARE renderer %s\n", reinterpret_cast<const char*>(glGetString(GL_RENDERER)));
    constexpr Pixel texture_pixel{32, 160, 224, 255};
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texture_pixel.data());
    const GLuint drawing = glGenLists(1);
    glNewList(drawing, GL_COMPILE);
    glClearColor(0, 1, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEndList();
    glFinish();
    if (!texture || !drawing || glGetError() != GL_NO_ERROR) return 3;

    if (!wglMakeCurrent(second.dc, receiver)) return 4;
    glViewport(5, 9, 201, 123);
    const GLuint private_list = glGenLists(1);
    if (!private_list || wglShareLists(source, receiver)) return 5;
    glDeleteLists(private_list, 1);
    if (!wglShareLists(source, receiver) || !wglShareLists(source, receiver)) return 6;
    std::array<GLint, 4> viewport{};
    glGetIntegerv(GL_VIEWPORT, viewport.data());
    if (viewport != std::array<GLint, 4>{5, 9, 201, 123}) return 7;

    constexpr Pixel green{0, 255, 0, 255};
    glCallList(drawing);
    if (!pixel_matches(green) || !shared_texture_matches(texture, texture_pixel)) return 8;
    std::puts("OPENGL_SHARE post-creation lists, textures and viewport passed");

    const auto create = reinterpret_cast<PFNWGLCREATECONTEXTATTRIBSARBPROC>(wglGetProcAddress("wglCreateContextAttribsARB"));
    const int attrs[] = {WGL_CONTEXT_MAJOR_VERSION_ARB, 3, WGL_CONTEXT_MINOR_VERSION_ARB, 2,
                         WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB, 0};
    const HGLRC third_context = create ? create(third.dc, receiver, attrs) : nullptr;
    if (!third_context || !wglDeleteContext(source) || !wglDeleteContext(receiver)) return 9;
    if (!wglMakeCurrent(third.dc, third_context)) return 10;
    glCallList(drawing);
    if (!pixel_matches(green) || !shared_texture_matches(texture, texture_pixel)) return 11;
    if (!SwapBuffers(third.dc) || GetPixel(third.dc, 50, 50) != RGB(0, 255, 0)) return 12;
    if (!shader_textures()) return 14;
    std::puts("OPENGL_SHARE float uniforms and compatibility texture pixels passed");
    if (!wglMakeCurrent(nullptr, nullptr) || !wglDeleteContext(third_context)) return 13;
    std::puts("OPENGL_SHARE_OK");
}
