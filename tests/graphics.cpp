// Build with Zig for aarch64-windows-gnu. Each run tests one graphics API.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <GL/gl.h>

#include <cstdio>
#include <cstring>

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

int opengl()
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
    format.dwFlags = PFD_SUPPORT_OPENGL | PFD_DRAW_TO_WINDOW;
    format.iPixelType = PFD_TYPE_RGBA;
    format.cColorBits = 24;
    const int id = ChoosePixelFormat(dc, &format);
    if (!id || !SetPixelFormat(dc, id, &format)) {
        std::printf("OpenGL pixel format: %#lx\n", static_cast<unsigned long>(GetLastError()));
        return 12;
    }
    const HGLRC gl = wglCreateContext(dc);
    if (!gl || !wglMakeCurrent(dc, gl)) {
        std::printf("OpenGL context: %#lx\n", static_cast<unsigned long>(GetLastError()));
        return 13;
    }
    glClearColor(0, 1, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    GLubyte pixel[4]{};
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    const bool matches = glGetError() == GL_NO_ERROR && pixel[0] == 0 && pixel[1] == 255 && pixel[2] == 0;
    std::printf("OpenGL %s: %s\n", reinterpret_cast<const char*>(glGetString(GL_VERSION)),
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
    if (std::strcmp(argv[1], "opengl") == 0) return opengl();
    return 20;
}
