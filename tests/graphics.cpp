// Build with Zig for aarch64-windows-gnu. Each run tests one graphics API.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/wglext.h>

#include <cstdio>
#include <cstring>
#include <initializer_list>

namespace {
template<class T>
struct Com {
    T* ptr = nullptr;
    ~Com() { if (ptr) ptr->Release(); }
    T* operator->() const { return ptr; }
};

int direct3d(D3D_DRIVER_TYPE driver)
{
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    const HRESULT created = D3D11CreateDevice(nullptr, driver, nullptr, 0, &level, 1, D3D11_SDK_VERSION,
                                               &device.ptr, nullptr, &context.ptr);
    if (FAILED(created)) {
        std::printf("D3D11CreateDevice: %#lx\n", static_cast<unsigned long>(created));
        return 1;
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = 16;
    desc.Height = 16;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    Com<ID3D11Texture2D> texture;
    Com<ID3D11RenderTargetView> target;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &texture.ptr)) ||
        FAILED(device->CreateRenderTargetView(texture.ptr, nullptr, &target.ptr))) return 2;
    const float color[4] = {1, 0, 0, 1};
    context->ClearRenderTargetView(target.ptr, color);
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Com<ID3D11Texture2D> readback;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &readback.ptr))) return 3;
    context->CopyResource(readback.ptr, texture.ptr);
    D3D11_MAPPED_SUBRESOURCE pixels{};
    if (FAILED(context->Map(readback.ptr, 0, D3D11_MAP_READ, 0, &pixels))) return 4;
    const bool matches = std::memcmp(pixels.pData, "\xff\x00\x00\xff", 4) == 0;
    context->Unmap(readback.ptr, 0);
    std::puts(matches ? "D3D11 render and readback passed" : "D3D11 readback color mismatch");
    return matches ? 0 : 5;
}

int direct3d_window(D3D_DRIVER_TYPE driver)
{
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = instance;
    wc.lpszClassName = L"HondowsDirect3DPresent";
    if (!RegisterClassW(&wc)) return 21;
    const bool hardware = driver == D3D_DRIVER_TYPE_HARDWARE;
    const auto title = hardware ? L"Hondows D3D11 hardware present" : L"Hondows D3D11 WARP present";
    const HWND window = CreateWindowExW(0, wc.lpszClassName, title, WS_OVERLAPPEDWINDOW,
                                         120, 80, 500, 360, nullptr, nullptr, instance, nullptr);
    if (!window) return 22;
    ShowWindow(window, SW_SHOW);

    DXGI_SWAP_CHAIN_DESC desc{};
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 1;
    desc.OutputWindow = window;
    desc.Windowed = TRUE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    Com<IDXGISwapChain> swap;
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    const auto created = D3D11CreateDeviceAndSwapChain(nullptr, driver, nullptr, 0, nullptr, 0,
                                                        D3D11_SDK_VERSION, &desc, &swap.ptr, &device.ptr, nullptr, &context.ptr);
    if (FAILED(created)) {
        std::printf("D3D11CreateDeviceAndSwapChain: %#lx\n", static_cast<unsigned long>(created));
        return 23;
    }
    Com<ID3D11Texture2D> buffer;
    Com<ID3D11RenderTargetView> target;
    if (FAILED(swap->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&buffer.ptr))) ||
        FAILED(device->CreateRenderTargetView(buffer.ptr, nullptr, &target.ptr))) return 24;

    const float color[4] = {32 / 255.0f, 192 / 255.0f, 128 / 255.0f, 1.0f};
    const auto until = GetTickCount64() + 15000;
    bool reported = false;
    while (GetTickCount64() < until && IsWindow(window)) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
        context->ClearRenderTargetView(target.ptr, color);
        const auto presented = swap->Present(0, 0);
        if (FAILED(presented)) {
            std::printf("IDXGISwapChain::Present: %#lx\n", static_cast<unsigned long>(presented));
            return 25;
        }
        if (!reported) {
            std::printf("D3D11 %s swap chain presented a frame\n", hardware ? "hardware" : "WARP");
            std::fflush(stdout);
            reported = true;
        }
        Sleep(100);
    }
    DestroyWindow(window);
    return 0;
}

template<class T>
T gl_entry(const char* name)
{
    const auto address = reinterpret_cast<INT_PTR>(wglGetProcAddress(name));
    return address > 3 ? reinterpret_cast<T>(address) : nullptr;
}

bool draw_core_triangle(bool hardware, GLsizei width, GLsizei height, bool textured)
{
    const auto create_shader = gl_entry<PFNGLCREATESHADERPROC>("glCreateShader");
    const auto shader_source = gl_entry<PFNGLSHADERSOURCEPROC>("glShaderSource");
    const auto compile = gl_entry<PFNGLCOMPILESHADERPROC>("glCompileShader");
    const auto shader_status = gl_entry<PFNGLGETSHADERIVPROC>("glGetShaderiv");
    const auto create_program = gl_entry<PFNGLCREATEPROGRAMPROC>("glCreateProgram");
    const auto attach = gl_entry<PFNGLATTACHSHADERPROC>("glAttachShader");
    const auto link = gl_entry<PFNGLLINKPROGRAMPROC>("glLinkProgram");
    const auto program_status = gl_entry<PFNGLGETPROGRAMIVPROC>("glGetProgramiv");
    const auto use = gl_entry<PFNGLUSEPROGRAMPROC>("glUseProgram");
    const auto gen_vao = gl_entry<PFNGLGENVERTEXARRAYSPROC>("glGenVertexArrays");
    const auto bind_vao = gl_entry<PFNGLBINDVERTEXARRAYPROC>("glBindVertexArray");
    const auto gen_buffers = gl_entry<PFNGLGENBUFFERSPROC>("glGenBuffers");
    const auto bind_buffer = gl_entry<PFNGLBINDBUFFERPROC>("glBindBuffer");
    const auto buffer_data = gl_entry<PFNGLBUFFERDATAPROC>("glBufferData");
    const auto locate = gl_entry<PFNGLGETATTRIBLOCATIONPROC>("glGetAttribLocation");
    const auto attrib = gl_entry<PFNGLVERTEXATTRIBPOINTERPROC>("glVertexAttribPointer");
    const auto enable_attrib = gl_entry<PFNGLENABLEVERTEXATTRIBARRAYPROC>("glEnableVertexAttribArray");
    const auto delete_buffers = gl_entry<PFNGLDELETEBUFFERSPROC>("glDeleteBuffers");
    const auto delete_vao = gl_entry<PFNGLDELETEVERTEXARRAYSPROC>("glDeleteVertexArrays");
    const auto delete_shader = gl_entry<PFNGLDELETESHADERPROC>("glDeleteShader");
    const auto delete_program = gl_entry<PFNGLDELETEPROGRAMPROC>("glDeleteProgram");
    if (!create_shader || !shader_source || !compile || !shader_status || !create_program || !attach || !link ||
        !program_status || !use || !gen_vao || !bind_vao || !gen_buffers || !bind_buffer || !buffer_data || !locate ||
        !attrib || !enable_attrib || !delete_buffers || !delete_vao || !delete_shader || !delete_program) return false;

    const char* version = hardware ? "#version 150 core\n" : "#version 330 core\n";
    const GLchar* vertex = "in vec2 point; void main() { gl_Position = vec4(point, 0.0, 1.0); }";
    const GLchar* fragment = textured ?
        "uniform sampler2D source; out vec4 color; void main() { color = texture(source, vec2(0.25, 0.75)); }" :
        "out vec4 color; void main() { color = vec4(0.0, 1.0, 0.0, 1.0); }";
    const GLuint program = create_program();
    for (const auto stage : {GL_VERTEX_SHADER, GL_FRAGMENT_SHADER}) {
        const GLuint shader = create_shader(stage);
        const GLchar* source[] = {version, stage == GL_VERTEX_SHADER ? vertex : fragment};
        shader_source(shader, 2, source, nullptr);
        compile(shader);
        GLint compiled = 0;
        shader_status(shader, GL_COMPILE_STATUS, &compiled);
        if (!compiled) return false;
        attach(program, shader);
        delete_shader(shader);
    }
    link(program);
    GLint linked = 0;
    program_status(program, GL_LINK_STATUS, &linked);
    if (!linked) return false;
    use(program);
    GLuint vao = 0;
    gen_vao(1, &vao);
    bind_vao(vao);
    const GLint position = locate(program, "point");
    if (position < 0) return false;
    constexpr GLfloat vertices[] = {-1, -1, 1, -1, -1, 1};
    GLuint buffer = 0;
    gen_buffers(1, &buffer);
    bind_buffer(GL_ARRAY_BUFFER, buffer);
    buffer_data(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
    attrib(position, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    enable_attrib(position);
    glViewport(0, 0, width, height);
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (textured) {
        const auto active_texture = gl_entry<PFNGLACTIVETEXTUREPROC>("glActiveTexture");
        const auto uniform_location = gl_entry<PFNGLGETUNIFORMLOCATIONPROC>("glGetUniformLocation");
        const auto uniform = gl_entry<PFNGLUNIFORM1IPROC>("glUniform1i");
        const auto draw_elements = gl_entry<PFNGLDRAWELEMENTSBASEVERTEXPROC>("glDrawElementsBaseVertex");
        if (!active_texture || !uniform_location || !uniform || !draw_elements) return false;
        active_texture(GL_TEXTURE1);
        const GLint sampler = uniform_location(program, "source");
        if (sampler < 0) return false;
        uniform(sampler, 1);
        GLuint texture = 0;
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        // Two RGB pixels per row with one extra pixel and four-byte alignment.
        constexpr GLubyte image[] = {255, 0, 0, 255, 0, 0, 7, 8, 9, 0, 0, 0, 0, 255, 0, 255, 0, 0};
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 3);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 2, GL_RGB, GL_UNSIGNED_BYTE, image);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        GLuint index = 0;
        gen_buffers(1, &index);
        constexpr GLushort indices[] = {0, 1, 2, 3};
        bind_buffer(GL_ELEMENT_ARRAY_BUFFER, index);
        buffer_data(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices, GL_STATIC_DRAW);
        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 0, width / 4, height / 4);
        draw_elements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, reinterpret_cast<const void*>(sizeof(GLushort)), -1);
        glDisable(GL_SCISSOR_TEST);
        delete_buffers(1, &index);
        glDeleteTextures(1, &texture);
    } else {
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    delete_buffers(1, &buffer);
    delete_vao(1, &vao);
    use(0);
    delete_program(program);
    return glGetError() == GL_NO_ERROR;
}

bool measure_present(HWND window, HDC dc)
{
    RECT client{};
    LARGE_INTEGER frequency{};
    if (!GetClientRect(window, &client) || !QueryPerformanceFrequency(&frequency)) return false;
    constexpr int warmup = 20, frames = 120;
    LONGLONG elapsed = 0;
    for (int i = -warmup; i < frames; ++i) {
        const bool green = i % 2;
        glClearColor(green ? 0 : 1, green ? 1 : 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        LARGE_INTEGER start{}, end{};
        QueryPerformanceCounter(&start);
        if (!SwapBuffers(dc)) return false;
        QueryPerformanceCounter(&end);
        if (i >= 0) elapsed += end.QuadPart - start.QuadPart;
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
        if (!IsWindow(window)) return false;
    }
    GLubyte last[4]{};
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, last);
    if (glGetError() != GL_NO_ERROR || last[0] != 0 || last[1] != 255 || last[2] != 0) return false;
    if (!SetWindowPos(window, nullptr, 0, 0, client.right + 96, client.bottom + 60,
                      SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE)) return false;
    RECT resized{};
    if (!GetClientRect(window, &resized) || resized.right <= client.right || resized.bottom <= client.bottom ||
        !SwapBuffers(dc)) return false;
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glReadPixels(resized.right - 8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, last);
    if (glGetError() != GL_NO_ERROR || last[0] != 0 || last[1] != 0 || last[2] != 255 ||
        !SwapBuffers(dc) || GetPixel(dc, resized.right - 8, 8) != RGB(0, 0, 255)) return false;
    std::printf("OpenGL resized and presented: %ld x %ld\n", resized.right, resized.bottom);
    std::printf("OpenGL SwapBuffers: %ld x %ld, %d frames, %.3f ms/frame\n", client.right, client.bottom, frames,
                elapsed * 1000.0 / frequency.QuadPart / frames);
    return true;
}

enum class GlProbe { Legacy, Modern, Hardware, Textured, Present };

int opengl(GlProbe kind)
{
    const bool modern = kind != GlProbe::Legacy;
    const bool hardware = kind == GlProbe::Hardware || kind == GlProbe::Textured || kind == GlProbe::Present;
    const bool textured = kind == GlProbe::Textured;
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = instance;
    wc.lpszClassName = L"HondowsGraphicsProbe";
    if (!RegisterClassW(&wc)) return 10;
    const auto title = hardware ? L"Hondows OpenGL via Zink" : L"OpenGL probe";
    const int size = hardware ? 360 : 120;
    const int width = kind == GlProbe::Present ? 1056 : size;
    const int height = kind == GlProbe::Present ? 648 : size;
    const HWND window = CreateWindowExW(0, wc.lpszClassName, title, WS_OVERLAPPEDWINDOW, 120, 80, width, height,
                                         nullptr, nullptr, instance, nullptr);
    if (!window) return 11;
    ShowWindow(window, SW_SHOW);
    RECT bounds{};
    if (!GetClientRect(window, &bounds)) return 11;
    const HDC dc = GetDC(window);
    PIXELFORMATDESCRIPTOR format{};
    format.nSize = sizeof(format);
    format.nVersion = 1;
    format.dwFlags = PFD_SUPPORT_OPENGL | PFD_DRAW_TO_WINDOW | (modern ? PFD_DOUBLEBUFFER : 0);
    format.iPixelType = PFD_TYPE_RGBA;
    format.cColorBits = 24;
    const int id = ChoosePixelFormat(dc, &format);
    if (!id || !SetPixelFormat(dc, id, &format)) {
        std::printf("OpenGL pixel format: %#lx\n", static_cast<unsigned long>(GetLastError()));
        return 12;
    }
    HGLRC gl = wglCreateContext(dc);
    if (!gl || !wglMakeCurrent(dc, gl)) {
        std::printf("OpenGL context: %#lx\n", static_cast<unsigned long>(GetLastError()));
        return 13;
    }
    if (modern) {
        const auto create_context = gl_entry<PFNWGLCREATECONTEXTATTRIBSARBPROC>("wglCreateContextAttribsARB");
        const int attributes[] = {WGL_CONTEXT_MAJOR_VERSION_ARB, 3, WGL_CONTEXT_MINOR_VERSION_ARB, hardware ? 2 : 3,
                                  WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB, 0};
        const HGLRC core = create_context ? create_context(dc, nullptr, attributes) : nullptr;
        if (!core || !wglMakeCurrent(dc, core)) {
            std::printf("OpenGL 3.%d core context is unavailable\n", hardware ? 2 : 3);
            return 15;
        }
        wglDeleteContext(gl);
        gl = core;
        if (!draw_core_triangle(hardware, bounds.right, bounds.bottom, textured)) {
            std::puts("OpenGL core shader draw failed");
            return 16;
        }
    } else {
        glClearColor(0, 1, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    GLubyte pixel[4]{};
    const int at = modern ? 8 : 0;
    glReadPixels(at, at, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    GLubyte outside[4]{255, 0, 0, 255};
    if (modern) glReadPixels(bounds.right - 8, bounds.bottom - 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, outside);
    const auto* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    const bool zink = renderer && std::strstr(renderer, "zink") && !std::strstr(renderer, "llvmpipe") &&
                      !std::strstr(renderer, "lavapipe");
    GLubyte clipped[4]{255, 0, 0, 255};
    if (textured) glReadPixels(bounds.right / 2, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, clipped);
    const bool matches = glGetError() == GL_NO_ERROR && pixel[0] == 0 && pixel[1] == 255 && pixel[2] == 0 &&
                         outside[0] == 255 && outside[1] == 0 && outside[2] == 0 &&
                         clipped[0] == 255 && clipped[1] == 0 && clipped[2] == 0 && (!hardware || zink);
    std::printf("OpenGL %s (%s): %s\n", reinterpret_cast<const char*>(glGetString(GL_VERSION)),
                renderer ? renderer : "unknown",
                matches ? (textured ? "indexed texture and scissor readback passed" : "render and readback passed") :
                          "readback color mismatch");
    if (kind == GlProbe::Present && matches) {
        if (!measure_present(window, dc)) return 17;
    } else if (hardware && matches) {
        if (!SwapBuffers(dc)) {
            std::puts("OpenGL window presentation failed");
            return 17;
        }
        if (textured && (GetPixel(dc, 8, bounds.bottom - 9) != RGB(0, 255, 0) ||
                         GetPixel(dc, 8, 8) != RGB(255, 0, 0))) {
            std::puts("OpenGL window surface color mismatch");
            return 17;
        }
        std::puts("OpenGL window presented a frame");
        std::fflush(stdout);
        const auto until = GetTickCount64() + 12000;
        while (GetTickCount64() < until && IsWindow(window)) {
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
            Sleep(30);
        }
    }
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(gl);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    return matches ? 0 : 14;
}
}

int main(int argc, char** argv)
{
    if (argc == 1 || std::strcmp(argv[1], "warp") == 0) return direct3d(D3D_DRIVER_TYPE_WARP);
    if (std::strcmp(argv[1], "hardware") == 0) return direct3d(D3D_DRIVER_TYPE_HARDWARE);
    if (std::strcmp(argv[1], "warp-window") == 0) return direct3d_window(D3D_DRIVER_TYPE_WARP);
    if (std::strcmp(argv[1], "hardware-window") == 0) return direct3d_window(D3D_DRIVER_TYPE_HARDWARE);
    if (std::strcmp(argv[1], "opengl") == 0) return opengl(GlProbe::Legacy);
    if (std::strcmp(argv[1], "opengl-modern") == 0) return opengl(GlProbe::Modern);
    if (std::strcmp(argv[1], "opengl-hardware") == 0) return opengl(GlProbe::Hardware);
    if (std::strcmp(argv[1], "opengl-textured") == 0) return opengl(GlProbe::Textured);
    if (std::strcmp(argv[1], "opengl-present") == 0) return opengl(GlProbe::Present);
    return 20;
}
