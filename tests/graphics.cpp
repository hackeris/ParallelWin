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

bool draw_core_triangle()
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
    if (!create_shader || !shader_source || !compile || !shader_status || !create_program || !attach || !link ||
        !program_status || !use || !gen_vao || !bind_vao) return false;

    const GLchar* vertex = "#version 330 core\n"
                          "void main() { vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));"
                          "gl_Position = vec4(2.0 * p - 1.0, 0.0, 1.0); }";
    const GLchar* fragment = "#version 330 core\n"
                            "out vec4 color; void main() { color = vec4(0.0, 1.0, 0.0, 1.0); }";
    const GLuint program = create_program();
    for (const auto stage : {GL_VERTEX_SHADER, GL_FRAGMENT_SHADER}) {
        const GLuint shader = create_shader(stage);
        shader_source(shader, 1, stage == GL_VERTEX_SHADER ? &vertex : &fragment, nullptr);
        compile(shader);
        GLint compiled = 0;
        shader_status(shader, GL_COMPILE_STATUS, &compiled);
        if (!compiled) return false;
        attach(program, shader);
    }
    link(program);
    GLint linked = 0;
    program_status(program, GL_LINK_STATUS, &linked);
    if (!linked) return false;
    use(program);
    GLuint vao = 0;
    gen_vao(1, &vao);
    bind_vao(vao);
    glViewport(0, 0, 64, 64);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    return glGetError() == GL_NO_ERROR;
}

int opengl(bool modern)
{
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = instance;
    wc.lpszClassName = L"HondowsGraphicsProbe";
    if (!RegisterClassW(&wc)) return 10;
    const HWND window = CreateWindowExW(0, wc.lpszClassName, L"OpenGL probe", WS_OVERLAPPEDWINDOW,
                                         0, 0, 120, 120, nullptr, nullptr, instance, nullptr);
    if (!window) return 11;
    ShowWindow(window, SW_SHOW);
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
        const int attributes[] = {WGL_CONTEXT_MAJOR_VERSION_ARB, 3, WGL_CONTEXT_MINOR_VERSION_ARB, 3,
                                  WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB, 0};
        const HGLRC core = create_context ? create_context(dc, nullptr, attributes) : nullptr;
        if (!core || !wglMakeCurrent(dc, core)) {
            std::puts("OpenGL 3.3 core context is unavailable");
            return 15;
        }
        wglDeleteContext(gl);
        gl = core;
        if (!draw_core_triangle()) {
            std::puts("OpenGL 3.3 shader draw failed");
            return 16;
        }
    } else {
        glClearColor(0, 1, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    GLubyte pixel[4]{};
    const int at = modern ? 16 : 0;
    glReadPixels(at, at, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    const bool matches = glGetError() == GL_NO_ERROR && pixel[0] == 0 && pixel[1] == 255 && pixel[2] == 0;
    std::printf("OpenGL %s (%s): %s\n", reinterpret_cast<const char*>(glGetString(GL_VERSION)),
                reinterpret_cast<const char*>(glGetString(GL_RENDERER)),
                matches ? "render and readback passed" : "readback color mismatch");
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
    if (std::strcmp(argv[1], "opengl") == 0) return opengl(false);
    if (std::strcmp(argv[1], "opengl-modern") == 0) return opengl(true);
    return 20;
}
