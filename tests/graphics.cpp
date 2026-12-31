// Build with Zig for aarch64-windows-gnu. Each run tests one graphics API.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/wglext.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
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

bool check_d3d(HRESULT result, const char* operation)
{
    if (SUCCEEDED(result)) return true;
    std::printf("%s: %#lx\n", operation, static_cast<unsigned long>(result));
    return false;
}

bool draw_msaa(ID3D11Device* device, ID3D11DeviceContext* context, UINT count, DXGI_FORMAT format,
               ID3D11VertexShader* vertex, ID3D11PixelShader* pixel, ID3D11PixelShader* read_sample = nullptr)
{
    const bool typeless = read_sample != nullptr;
    const bool snorm = format == DXGI_FORMAT_R8G8B8A8_SNORM;
    const bool bgra = format == DXGI_FORMAT_B8G8R8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    const bool srgb = format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = 16;
    desc.Height = 16;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = snorm && !typeless ? format : bgra ? DXGI_FORMAT_B8G8R8A8_TYPELESS : DXGI_FORMAT_R8G8B8A8_TYPELESS;
    desc.SampleDesc.Count = count;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    Com<ID3D11Texture2D> color;
    if (!check_d3d(device->CreateTexture2D(&desc, nullptr, &color.ptr), "CreateTexture2D (MSAA color)")) return false;

    D3D11_RENDER_TARGET_VIEW_DESC target_desc{};
    target_desc.Format = format;
    target_desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMS;
    Com<ID3D11RenderTargetView> target;
    if (!check_d3d(device->CreateRenderTargetView(color.ptr, &target_desc, &target.ptr), "CreateRenderTargetView (MSAA)")) return false;

    desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    Com<ID3D11Texture2D> depth;
    Com<ID3D11DepthStencilView> depth_view;
    if (!check_d3d(device->CreateTexture2D(&desc, nullptr, &depth.ptr), "CreateTexture2D (MSAA depth)") ||
        !check_d3d(device->CreateDepthStencilView(depth.ptr, nullptr, &depth_view.ptr), "CreateDepthStencilView (MSAA)")) return false;

    desc.Format = srgb ? DXGI_FORMAT_B8G8R8A8_TYPELESS : format;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = 0;
    Com<ID3D11Texture2D> resolved;
    if (!check_d3d(device->CreateTexture2D(&desc, nullptr, &resolved.ptr), "CreateTexture2D (resolved)")) return false;

    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Com<ID3D11Texture2D> readback;
    if (!check_d3d(device->CreateTexture2D(&desc, nullptr, &readback.ptr), "CreateTexture2D (readback)")) return false;

    const float red[] = {snorm ? -1.f : 1.f, 0, 0, 1};
    context->ClearRenderTargetView(target.ptr, red);
    if (snorm && typeless) context->Flush();  // Reopen the attachment with existing sample data.
    context->ClearDepthStencilView(depth_view.ptr, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
    Com<ID3D11BlendState> blend;
    if (snorm && typeless) {
        D3D11_BLEND_DESC desc{};
        desc.RenderTarget[0] = {TRUE, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD,
                               D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
        if (!check_d3d(device->CreateBlendState(&desc, &blend.ptr), "CreateBlendState (signed MSAA)")) return false;
    }
    context->OMSetRenderTargets(1, &target.ptr, depth_view.ptr);
    context->OMSetBlendState(blend.ptr, nullptr, 1);  // Draw to sample zero only.
    const D3D11_VIEWPORT viewport = {0, 0, 16, 16, 0, 1};
    context->RSSetViewports(1, &viewport);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vertex, nullptr, 0);
    context->PSSetShader(pixel, nullptr, 0);
    context->Draw(3, 0);
    context->OMSetRenderTargets(0, nullptr, nullptr);
    context->OMSetBlendState(nullptr, nullptr, ~0u);
    if (snorm && typeless) {
        // Sample 0 contains the shader output. The other samples must still
        // decode to the negative red clear value through a signed SRV.
        D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc{};
        srv_desc.Format = format;
        srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
        Com<ID3D11ShaderResourceView> srv;
        if (!check_d3d(device->CreateShaderResourceView(color.ptr, &srv_desc, &srv.ptr), "CreateShaderResourceView (signed MSAA)")) return false;
        D3D11_TEXTURE2D_DESC probe = desc;
        probe.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        probe.BindFlags = D3D11_BIND_RENDER_TARGET;
        probe.CPUAccessFlags = 0;
        probe.Usage = D3D11_USAGE_DEFAULT;
        Com<ID3D11Texture2D> output, staging;
        Com<ID3D11RenderTargetView> view;
        if (!check_d3d(device->CreateTexture2D(&probe, nullptr, &output.ptr), "signed sample target") ||
            !check_d3d(device->CreateRenderTargetView(output.ptr, nullptr, &view.ptr), "signed sample RTV")) return false;
        probe.Usage = D3D11_USAGE_STAGING;
        probe.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        probe.BindFlags = 0;
        if (!check_d3d(device->CreateTexture2D(&probe, nullptr, &staging.ptr), "signed sample staging")) return false;
        context->OMSetRenderTargets(1, &view.ptr, nullptr);
        context->OMSetBlendState(nullptr, nullptr, ~0u);
        context->PSSetShader(read_sample, nullptr, 0);
        context->PSSetShaderResources(0, 1, &srv.ptr);
        context->Draw(3, 0);
        context->OMSetRenderTargets(0, nullptr, nullptr);
        ID3D11ShaderResourceView* none = nullptr;
        context->PSSetShaderResources(0, 1, &none);
        context->CopyResource(staging.ptr, output.ptr);
        D3D11_MAPPED_SUBRESOURCE read{};
        if (!check_d3d(context->Map(staging.ptr, 0, D3D11_MAP_READ, 0, &read), "Map (signed sample)")) return false;
        const auto* b = static_cast<const unsigned char*>(read.pData) + 8 * read.RowPitch + 8 * 4;
        const bool ok = std::abs(b[0] - 255) <= 1 && std::abs(b[1] - 128) <= 2 && b[2] == 255 && b[3] == 255;
        std::printf("D3D11 SNORM %ux sample load %s, RGBA %u %u %u %u\n", count, ok ? "passed" : "failed", b[0], b[1], b[2], b[3]);
        context->Unmap(staging.ptr, 0);
        if (!ok) return false;
    }
    Com<ID3D11Texture2D> copy;
    if (snorm && typeless) {
        D3D11_TEXTURE2D_DESC typed{};
        color.ptr->GetDesc(&typed);
        typed.Format = format;
        if (!check_d3d(device->CreateTexture2D(&typed, nullptr, &copy.ptr), "CreateTexture2D (signed copy)")) return false;
        context->CopyResource(copy.ptr, color.ptr);
    }
    context->ResolveSubresource(resolved.ptr, 0, copy.ptr ? copy.ptr : color.ptr, 0, format);
    context->CopyResource(readback.ptr, resolved.ptr);

    D3D11_MAPPED_SUBRESOURCE pixels{};
    if (!check_d3d(context->Map(readback.ptr, 0, D3D11_MAP_READ, 0, &pixels), "Map (MSAA readback)")) return false;
    const auto* bytes = static_cast<const unsigned char*>(pixels.pData) + 8 * pixels.RowPitch + 8 * 4;
    if (snorm) {
        const auto* value = reinterpret_cast<const signed char*>(bytes);
        const bool matches = std::abs(value[0] - std::lround(-127.0 * (1 - 1.0 / count))) <= 1 &&
                             std::abs(value[1] - std::lround(127.0 / count)) <= 1 &&
                             std::abs(value[2] - std::lround(-63.5 / count)) <= 1 && value[3] == 127;
        std::printf("D3D11 SNORM %ux MSAA draw and resolve %s, RGBA %d %d %d %d\n",
                    count, matches ? "passed" : "failed", value[0], value[1], value[2], value[3]);
        context->Unmap(readback.ptr, 0);
        return matches;
    }
    const unsigned r = bytes[bgra ? 2 : 0], g = bytes[1], b = bytes[bgra ? 0 : 2], a = bytes[3];
    const auto encode = [srgb](double linear) {
        return std::lround(255 * (srgb ? 1.055 * std::pow(linear, 1.0 / 2.4) - 0.055 : linear));
    };
    const int expected_green = encode(1.0 / count);
    const int expected_red = encode(1 - 1.0 / count);
    const bool matches = std::abs(int(r) - expected_red) <= 1 &&
                         std::abs(int(g) - expected_green) <= 1 && b == 0 && a == 255;
    std::printf("D3D11 %s %ux MSAA draw and resolve %s, RGBA %u %u %u %u\n",
                srgb ? "BGRA8 sRGB" : bgra ? "BGRA8" : "RGBA8", count, matches ? "passed" : "failed", r, g, b, a);
    context->Unmap(readback.ptr, 0);
    return matches;
}

int direct3d_msaa(D3D_DRIVER_TYPE driver)
{
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    if (!check_d3d(D3D11CreateDevice(nullptr, driver, nullptr, 0, &level, 1, D3D11_SDK_VERSION,
                                    &device.ptr, nullptr, &context.ptr), "D3D11CreateDevice (MSAA)")) return 31;

    const auto library = LoadLibraryW(L"d3dcompiler_47.dll");
    const auto compile = library ? reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(library, "D3DCompile")) : nullptr;
    if (!compile) {
        std::puts("D3DCompile from d3dcompiler_47.dll is required");
        return 32;
    }
    const char shader[] = R"(
        float4 vs(uint id : SV_VertexID) : SV_Position {
            return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0.5, 1);
        }
        float4 ps() : SV_Target { return float4(0, 1, -0.5, 1); }
        Texture2DMS<float4> tex : register(t0);
        float4 read_sample() : SV_Target {
            float4 first = tex.Load(int2(8, 8), 0);
            float4 second = tex.Load(int2(8, 8), 1);
            return float4(first.g, -first.b, -second.r, second.a);
        }
    )";
    Com<ID3DBlob> vs, ps;
    if (!check_d3d(compile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vs.ptr, nullptr), "D3DCompile (vertex)") ||
        !check_d3d(compile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "ps", "ps_5_0", 0, 0, &ps.ptr, nullptr), "D3DCompile (pixel)")) return 33;
    Com<ID3D11VertexShader> vertex;
    Com<ID3D11PixelShader> pixel;
    if (!check_d3d(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vertex.ptr), "CreateVertexShader") ||
        !check_d3d(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &pixel.ptr), "CreatePixelShader")) return 34;

    Com<ID3DBlob> load;
    Com<ID3D11PixelShader> read_sample;
    if (!check_d3d(compile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "read_sample", "ps_5_0", 0, 0, &load.ptr, nullptr),
                   "D3DCompile (signed sample)") ||
        !check_d3d(device->CreatePixelShader(load->GetBufferPointer(), load->GetBufferSize(), nullptr, &read_sample.ptr),
                   "CreatePixelShader (signed sample)")) return 41;

    UINT support = 0;
    if (!check_d3d(device->CheckFormatSupport(DXGI_FORMAT_R8G8B8A8_SNORM, &support), "CheckFormatSupport (signed)")) return 38;
    bool drew = false;
    struct ColorFormat { DXGI_FORMAT format; const char* name; };
    const ColorFormat formats[] = {{DXGI_FORMAT_R8G8B8A8_UNORM, "RGBA8"}, {DXGI_FORMAT_B8G8R8A8_UNORM, "BGRA8"},
                                   {DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, "BGRA8 sRGB"}, {DXGI_FORMAT_R8G8B8A8_SNORM, "RGBA8 SNORM"}};
    for (const auto [format, name] : formats) {
        for (const UINT count : {2u, 4u, 8u}) {
            UINT color_levels = 0, depth_levels = 0;
            if (!check_d3d(device->CheckMultisampleQualityLevels(format, count, &color_levels), "CheckMultisampleQualityLevels (color)") ||
                !check_d3d(device->CheckMultisampleQualityLevels(DXGI_FORMAT_D24_UNORM_S8_UINT, count, &depth_levels), "CheckMultisampleQualityLevels (D24S8)")) return 35;
            std::printf("D3D11 %ux MSAA quality levels, %s %u, D24S8 %u\n", count, name, color_levels, depth_levels);
            if (!color_levels || !depth_levels) continue;
            if (!draw_msaa(device.ptr, context.ptr, count, format, vertex.ptr, pixel.ptr)) return 36;
            if (format == DXGI_FORMAT_R8G8B8A8_SNORM && (support & D3D11_FORMAT_SUPPORT_MULTISAMPLE_LOAD) &&
                !draw_msaa(device.ptr, context.ptr, count, format, vertex.ptr, pixel.ptr, read_sample.ptr)) return 40;
            drew = true;
        }
    }
    return drew ? 0 : 37;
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
    const auto title = hardware ? L"ParallelWin D3D11 hardware present" : L"ParallelWin D3D11 WARP present";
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
    const GLchar* vertex = textured ?
        "in vec2 point; in vec4 texcoord; out vec4 coords;"
        "void main() { gl_Position = vec4(point, 0.0, 1.0); coords = texcoord; }" :
        "in vec2 point; void main() { gl_Position = vec4(point, 0.0, 1.0); }";
    const GLchar* fragment = textured ?
        "uniform sampler2D source; in vec4 coords; out vec4 color;"
        "void main() { color = textureProj(source, coords); }" :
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
    constexpr GLfloat vertices[][6] = {
        {-1, -1, 0.375f, 1.125f, 0, 1.5f},
        {1, -1, 0.375f, 1.125f, 0, 1.5f},
        {-1, 1, 0.375f, 1.125f, 0, 1.5f},
    };
    GLuint buffer = 0;
    gen_buffers(1, &buffer);
    bind_buffer(GL_ARRAY_BUFFER, buffer);
    buffer_data(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
    attrib(position, 2, GL_FLOAT, GL_FALSE, sizeof(vertices[0]), nullptr);
    enable_attrib(position);
    glViewport(0, 0, width, height);
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (textured) {
        const GLint texcoord = locate(program, "texcoord");
        if (texcoord < 0) return false;
        attrib(texcoord, 4, GL_FLOAT, GL_FALSE, sizeof(vertices[0]),
               reinterpret_cast<const void*>(2 * sizeof(GLfloat)));
        enable_attrib(texcoord);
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

bool draw_framebuffer(HDC dc, const RECT& client)
{
    const auto gen_fbo = gl_entry<PFNGLGENFRAMEBUFFERSPROC>("glGenFramebuffers");
    const auto bind_fbo = gl_entry<PFNGLBINDFRAMEBUFFERPROC>("glBindFramebuffer");
    const auto delete_fbo = gl_entry<PFNGLDELETEFRAMEBUFFERSPROC>("glDeleteFramebuffers");
    const auto is_fbo = gl_entry<PFNGLISFRAMEBUFFERPROC>("glIsFramebuffer");
    const auto status = gl_entry<PFNGLCHECKFRAMEBUFFERSTATUSPROC>("glCheckFramebufferStatus");
    const auto attach_texture = gl_entry<PFNGLFRAMEBUFFERTEXTURE2DPROC>("glFramebufferTexture2D");
    const auto attach_renderbuffer = gl_entry<PFNGLFRAMEBUFFERRENDERBUFFERPROC>("glFramebufferRenderbuffer");
    const auto attachment = gl_entry<PFNGLGETFRAMEBUFFERATTACHMENTPARAMETERIVPROC>("glGetFramebufferAttachmentParameteriv");
    const auto blit = gl_entry<PFNGLBLITFRAMEBUFFERPROC>("glBlitFramebuffer");
    const auto gen_rbo = gl_entry<PFNGLGENRENDERBUFFERSPROC>("glGenRenderbuffers");
    const auto bind_rbo = gl_entry<PFNGLBINDRENDERBUFFERPROC>("glBindRenderbuffer");
    const auto delete_rbo = gl_entry<PFNGLDELETERENDERBUFFERSPROC>("glDeleteRenderbuffers");
    const auto is_rbo = gl_entry<PFNGLISRENDERBUFFERPROC>("glIsRenderbuffer");
    const auto storage = gl_entry<PFNGLRENDERBUFFERSTORAGEPROC>("glRenderbufferStorage");
    const auto multisample_storage = gl_entry<PFNGLRENDERBUFFERSTORAGEMULTISAMPLEPROC>("glRenderbufferStorageMultisample");
    const auto renderbuffer_parameter = gl_entry<PFNGLGETRENDERBUFFERPARAMETERIVPROC>("glGetRenderbufferParameteriv");
    const auto multisample_texture = gl_entry<PFNGLTEXIMAGE2DMULTISAMPLEPROC>("glTexImage2DMultisample");
    const auto draw_buffers = gl_entry<PFNGLDRAWBUFFERSPROC>("glDrawBuffers");
    const auto mipmap = gl_entry<PFNGLGENERATEMIPMAPPROC>("glGenerateMipmap");
    const auto sample_mask = gl_entry<PFNGLSAMPLEMASKIPROC>("glSampleMaski");
    if (!gen_fbo || !bind_fbo || !delete_fbo || !is_fbo || !status || !attach_texture || !attach_renderbuffer ||
        !attachment || !blit || !gen_rbo || !bind_rbo || !delete_rbo || !is_rbo || !storage ||
        !multisample_storage || !renderbuffer_parameter || !multisample_texture || !draw_buffers || !mipmap || !sample_mask) {
        std::puts("OpenGL framebuffer entry points unavailable");
        return false;
    }

    const auto fail = [](const char* step, GLenum error = glGetError()) {
        std::printf("OpenGL framebuffer %s failed (error %#x)\n", step, unsigned(error));
        return false;
    };
    GLint max_samples = 0, texture_samples = 0, default_read_buffer = 0;
    glGetIntegerv(GL_MAX_SAMPLES, &max_samples);
    glGetIntegerv(GL_MAX_COLOR_TEXTURE_SAMPLES, &texture_samples);
    glGetIntegerv(GL_READ_BUFFER, &default_read_buffer);
    const GLint samples = std::min({4, max_samples, texture_samples});
    if (samples < 2) return fail("multisample query");
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);

    constexpr GLsizei side = 32;
    constexpr GLenum color = GL_COLOR_ATTACHMENT0;
    GLuint framebuffers[2]{}, textures[2]{}, depth[2]{};
    gen_fbo(2, framebuffers);
    glGenTextures(2, textures);
    gen_rbo(2, depth);
    bind_fbo(GL_FRAMEBUFFER, framebuffers[0]);
    if (!is_fbo(framebuffers[0]) || status(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT)
        return fail("empty status");
    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, textures[0]);
    multisample_texture(GL_TEXTURE_2D_MULTISAMPLE, samples, GL_RGBA8, side, side, GL_TRUE);
    attach_texture(GL_FRAMEBUFFER, color, GL_TEXTURE_2D_MULTISAMPLE, textures[0], 0);
    bind_rbo(GL_RENDERBUFFER, depth[0]);
    multisample_storage(GL_RENDERBUFFER, samples, GL_DEPTH24_STENCIL8, side, side);
    attach_renderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth[0]);
    draw_buffers(1, &color);
    glReadBuffer(color);
    GLint stored_samples = 0, type = 0;
    renderbuffer_parameter(GL_RENDERBUFFER, GL_RENDERBUFFER_SAMPLES, &stored_samples);
    attachment(GL_FRAMEBUFFER, color, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &type);
    if (stored_samples != samples || type != GL_TEXTURE || !is_rbo(depth[0]) ||
        status(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return fail("multisample attachments");

    bind_fbo(GL_FRAMEBUFFER, framebuffers[1]);
    glBindTexture(GL_TEXTURE_2D, textures[1]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, side, side, 0, GL_RGBA, GL_FLOAT, nullptr);
    attach_texture(GL_FRAMEBUFFER, color, GL_TEXTURE_2D, textures[1], 0);
    bind_rbo(GL_RENDERBUFFER, depth[1]);
    storage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, side, side);
    attach_renderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth[1]);
    if (status(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return fail("resolve target attachments");
    glClearDepth(0.75);
    glClearStencil(0x25);
    glClear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    GLfloat cleared_depth = 0;
    GLuint depth_stencil = 0;
    glReadPixels(4, 4, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &cleared_depth);
    glReadPixels(4, 4, 1, 1, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, &depth_stencil);
    if (std::abs(cleared_depth - 0.75f) > 0.0001f || (depth_stencil & 0xff) != 0x25) return fail("depth and stencil readback");

    const auto resolve = [&]() {
        bind_fbo(GL_READ_FRAMEBUFFER, framebuffers[0]);
        bind_fbo(GL_DRAW_FRAMEBUFFER, framebuffers[1]);
        blit(0, 0, side, side, 0, 0, side, side, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        bind_fbo(GL_READ_FRAMEBUFFER, framebuffers[1]);
        std::array<GLubyte, 4> pixel{};
        glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
        return pixel;
    };

    bind_fbo(GL_FRAMEBUFFER, framebuffers[0]);
    glClearDepth(0.25);
    glClearStencil(1);
    glDepthMask(GL_TRUE);
    glStencilMask(0xff);
    glClear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_STENCIL_TEST);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    glDepthFunc(GL_LESS);
    glStencilFunc(GL_EQUAL, 1, 0xff);
    constexpr std::array<GLubyte, 4> red{255, 0, 0, 255};
    if (!draw_core_triangle(true, side, side, false) || resolve() != red) return fail("depth rejection");

    bind_fbo(GL_DRAW_FRAMEBUFFER, framebuffers[0]);
    glDepthFunc(GL_GREATER);
    glStencilFunc(GL_EQUAL, 2, 0xff);
    if (!draw_core_triangle(true, side, side, false) || resolve() != red) return fail("stencil rejection");

    bind_fbo(GL_DRAW_FRAMEBUFFER, framebuffers[0]);
    glStencilFunc(GL_EQUAL, 1, 0xff);
    glEnable(GL_SAMPLE_MASK);
    // Only sample zero should become green. The other samples remain red.
    sample_mask(0, 1);
    if (!draw_core_triangle(true, side, side, false)) return fail("masked multisample draw");
    const auto pixel = resolve();
    const int green = (255 + samples / 2) / samples;
    if (std::abs(int(pixel[0]) - (255 - green)) > 1 || std::abs(int(pixel[1]) - green) > 1 || pixel[2] || pixel[3] != 255) {
        std::printf("OpenGL framebuffer %dx resolve read RGBA %u %u %u %u\n", samples,
                    unsigned(pixel[0]), unsigned(pixel[1]), unsigned(pixel[2]), unsigned(pixel[3]));
        return fail("masked multisample resolve");
    }

    mipmap(GL_TEXTURE_2D);
    bind_fbo(GL_DRAW_FRAMEBUFFER, 0);
    blit(0, 0, side, side, 0, 0, client.right / 2, client.bottom / 2, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    bind_fbo(GL_DRAW_FRAMEBUFFER, framebuffers[0]);
    if (!SwapBuffers(dc)) return fail("present with offscreen bindings");
    GLint read = 0, draw = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    if (GLuint(read) != framebuffers[1] || GLuint(draw) != framebuffers[0]) return fail("present binding preservation");
    if (GetPixel(dc, client.right / 8, client.bottom - 1 - client.bottom / 8) != RGB(pixel[0], pixel[1], 0) ||
        GetPixel(dc, client.right - 4, 4) != RGB(0, 0, 255)) return fail("present window pixels");
    bind_fbo(GL_READ_FRAMEBUFFER, 0);
    glReadBuffer(GL_NONE);
    if (!SwapBuffers(dc) || GetPixel(dc, client.right - 4, 4) != RGB(0, 0, 255)) return fail("present with GL_NONE");
    GLint restored = 0;
    glGetIntegerv(GL_READ_BUFFER, &restored);
    if (restored != GL_NONE) return fail("present read buffer preservation");
    glReadBuffer(default_read_buffer);
    bind_fbo(GL_FRAMEBUFFER, 0);
    delete_fbo(2, framebuffers);
    delete_rbo(2, depth);
    glDeleteTextures(2, textures);
    if (const auto error = glGetError(); error != GL_NO_ERROR) return fail("cleanup", error);
    std::printf("OpenGL framebuffer %dx MSAA, depth/stencil, resolve and present passed; RGBA %u %u %u %u\n",
                samples, unsigned(pixel[0]), unsigned(pixel[1]), unsigned(pixel[2]), unsigned(pixel[3]));
    return true;
}

bool measure_present(HWND window, HDC dc)
{
    RECT client{}, frame{};
    LARGE_INTEGER frequency{};
    if (!GetClientRect(window, &client) || !GetWindowRect(window, &frame) || !QueryPerformanceFrequency(&frequency))
        return false;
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
    if (!SetWindowPos(window, nullptr, 0, 0, frame.right - frame.left + 96, frame.bottom - frame.top + 60,
                      SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE)) return false;
    RECT resized{};
    if (!GetClientRect(window, &resized) || resized.right <= client.right || resized.bottom <= client.bottom) {
        std::printf("OpenGL resize did not grow the client: %ld x %ld to %ld x %ld\n",
                    client.right, client.bottom, resized.right, resized.bottom);
        return false;
    }
    if (!SwapBuffers(dc)) return false;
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

bool draw_fixed_function(HDC dc, const RECT& bounds)
{
    const HMODULE driver = GetModuleHandleW(L"opengl32.dll");
#define GL_EXPORT(name) const auto name = reinterpret_cast<decltype(&gl##name)>(GetProcAddress(driver, "gl" #name))
    GL_EXPORT(MatrixMode);
    GL_EXPORT(LoadIdentity);
    GL_EXPORT(Ortho);
    GL_EXPORT(Lightfv);
    GL_EXPORT(ShadeModel);
    GL_EXPORT(GenLists);
    GL_EXPORT(NewList);
    GL_EXPORT(Materialfv);
    GL_EXPORT(Normal3f);
    GL_EXPORT(Begin);
    GL_EXPORT(Vertex2f);
    GL_EXPORT(End);
    GL_EXPORT(EndList);
    GL_EXPORT(PushMatrix);
    GL_EXPORT(Translatef);
    GL_EXPORT(Rotatef);
    GL_EXPORT(CallList);
    GL_EXPORT(PopMatrix);
    GL_EXPORT(DeleteLists);
#undef GL_EXPORT
    if (!MatrixMode || !LoadIdentity || !Ortho || !Lightfv || !ShadeModel || !GenLists || !NewList ||
        !Materialfv || !Normal3f || !Begin || !Vertex2f || !End || !EndList || !PushMatrix || !Translatef ||
        !Rotatef || !CallList || !PopMatrix || !DeleteLists) {
        std::puts("OpenGL fixed-function exports are missing");
        return false;
    }
    glViewport(0, 0, bounds.right, bounds.bottom);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    MatrixMode(GL_PROJECTION);
    LoadIdentity();
    Ortho(-1, 1, -1, 1, -1, 1);
    MatrixMode(GL_MODELVIEW);
    LoadIdentity();

    const GLfloat light[] = {0, 0, 1, 0};
    const GLfloat green[] = {0, 1, 0, 1};
    Lightfv(GL_LIGHT0, GL_POSITION, light);
    glEnable(GL_LIGHT0);
    glEnable(GL_LIGHTING);
    ShadeModel(GL_FLAT);
    const GLuint list = GenLists(1);
    if (!list) return false;
    NewList(list, GL_COMPILE);
    Materialfv(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE, green);
    Normal3f(0, 0, 1);
    Begin(GL_QUADS);
    Vertex2f(-0.25f, -0.25f);
    Vertex2f(0.25f, -0.25f);
    Vertex2f(0.25f, 0.25f);
    Vertex2f(-0.25f, 0.25f);
    End();
    EndList();
    PushMatrix();
    Translatef(0.5f, 0, 0);
    Rotatef(90, 0, 0, 1);
    CallList(list);
    PopMatrix();
    DeleteLists(list, 1);

    const int x = 3 * bounds.right / 4;
    const int y = bounds.bottom / 2;
    std::array<GLubyte, 4> inside{}, outside{};
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, inside.data());
    glReadPixels(bounds.right / 4, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, outside.data());
    const GLenum error = glGetError();
    const bool passed = error == GL_NO_ERROR && inside == std::array<GLubyte, 4>{0, 255, 0, 255} &&
        outside == std::array<GLubyte, 4>{0, 0, 255, 255} && SwapBuffers(dc) &&
        GetPixel(dc, x, bounds.bottom - 1 - y) == RGB(0, 255, 0);
    std::printf("OpenGL fixed-function draw: %s, error %#x, inside %u %u %u, outside %u %u %u\n",
                passed ? "passed" : "failed", error, inside[0], inside[1], inside[2], outside[0], outside[1], outside[2]);
    return passed;
}

bool draw_fixed_function_texture(HDC dc, const RECT& bounds)
{
    using Pixel = std::array<GLubyte, 4>;
    constexpr Pixel edge{20, 72, 192, 255}, center{32, 224, 76, 255};
    Pixel texels[8][8];
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x)
            texels[y][x] = x >= 2 && x < 6 && y >= 2 && y < 6 ? center : edge;

    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_LIGHTING);
    glDisable(GL_DITHER);
    glEnable(GL_TEXTURE_2D);
    glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glClearColor(1, 0, 1, 1);

    const GLint x = bounds.right / 2, y = bounds.bottom / 2;
    const auto check = [](const char* mode, GLint px, GLint py, const Pixel& expected) {
        Pixel actual{};
        glReadPixels(px, py, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, actual.data());
        const GLenum error = glGetError();
        const bool passed = error == GL_NO_ERROR && actual == expected;
        std::printf("OpenGL fixed-function texture %s: %s, RGBA %u %u %u %u, error %#x\n",
                    mode, passed ? "passed" : "failed", actual[0], actual[1], actual[2], actual[3], error);
        return passed;
    };
    constexpr GLfloat positions[][2] = {{2, 2}, {-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    constexpr GLfloat texcoords[][2] = {{0, 0}, {0, 0}, {1, 0}, {1, 1}, {0, 1}};
    glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_QUADS);
    for (size_t vertex = 1; vertex < std::size(positions); ++vertex) {
        glTexCoord2f(0.5f, 0.5f);
        glVertex2f(positions[vertex][0], positions[vertex][1]);
    }
    glEnd();
    const bool immediate = check("immediate", x, y, center);

    glClear(GL_COLOR_BUFFER_BIT);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, positions);
    glTexCoordPointer(2, GL_FLOAT, 0, texcoords);
    glDrawArrays(GL_QUADS, 1, 4);
    const bool array_center = check("array center", x, y, center);
    const bool array_edge = check("array edge", bounds.right / 8, bounds.bottom / 8, edge);

    constexpr GLushort indices[] = {0, 3, 1, 2, 4, 1, 3};
    constexpr GLuint offset_indices[] = {12, 10, 11, 13, 10, 12};
    constexpr GLubyte restart_indices[] = {1, 2, 3, 0, 1, 3, 4};
    const auto draw_base = gl_entry<PFNGLDRAWELEMENTSBASEVERTEXPROC>("glDrawElementsBaseVertex");
    const auto gen_buffers = gl_entry<PFNGLGENBUFFERSPROC>("glGenBuffers");
    const auto bind_buffer = gl_entry<PFNGLBINDBUFFERPROC>("glBindBuffer");
    const auto buffer_data = gl_entry<PFNGLBUFFERDATAPROC>("glBufferData");
    const auto delete_buffers = gl_entry<PFNGLDELETEBUFFERSPROC>("glDeleteBuffers");
    if (!draw_base || !gen_buffers || !bind_buffer || !buffer_data || !delete_buffers) return false;

    glClear(GL_COLOR_BUFFER_BIT);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, indices + 1);
    const bool client_indices = check("client indices", x, y, center);
    glClear(GL_COLOR_BUFFER_BIT);
    draw_base(GL_TRIANGLES, 6, GL_UNSIGNED_INT, offset_indices, -9);
    const bool base_vertex = check("client base vertex", x, y, center);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_PRIMITIVE_RESTART);
    glDrawElements(GL_TRIANGLE_FAN, 7, GL_UNSIGNED_BYTE, restart_indices);
    glDisable(GL_PRIMITIVE_RESTART);
    const bool restart_lower = check("client restart first triangle", 5 * bounds.right / 8, 3 * bounds.bottom / 8, center);
    const bool restart_upper = check("client restart second triangle", 3 * bounds.right / 8, 5 * bounds.bottom / 8, center);

    GLuint buffers[3]{};
    gen_buffers(3, buffers);
    bind_buffer(GL_ELEMENT_ARRAY_BUFFER, buffers[0]);
    buffer_data(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices, GL_STATIC_DRAW);
    bind_buffer(GL_ARRAY_BUFFER, buffers[1]);
    buffer_data(GL_ARRAY_BUFFER, sizeof(positions), positions, GL_STATIC_DRAW);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, reinterpret_cast<const void*>(sizeof(GLushort)));
    const bool element_buffer = check("buffered indices with client vertices", x, y, center);
    GLint vertex_binding = 0, element_binding = 0;
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &vertex_binding);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &element_binding);
    const bool preserved = static_cast<GLuint>(vertex_binding) == buffers[1] &&
        static_cast<GLuint>(element_binding) == buffers[0];
    std::printf("OpenGL indexed draw buffer bindings: %s\n", preserved ? "passed" : "failed");

    glVertexPointer(2, GL_FLOAT, 0, nullptr);
    bind_buffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, indices + 1);
    const bool mixed = check("client indices with mixed vertex arrays", x, y, center);
    bind_buffer(GL_ARRAY_BUFFER, buffers[2]);
    buffer_data(GL_ARRAY_BUFFER, sizeof(texcoords), texcoords, GL_STATIC_DRAW);
    glTexCoordPointer(2, GL_FLOAT, 0, nullptr);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, indices + 1);
    const bool buffered_vertices = check("client indices with buffered vertices", x, y, center);
    glDrawElements(GL_TRIANGLES, 0, GL_UNSIGNED_BYTE, nullptr);
    const bool empty_draw = glGetError() == GL_NO_ERROR;
    glDrawElements(GL_TRIANGLES, -1, GL_UNSIGNED_BYTE, nullptr);
    const bool invalid_count = glGetError() == GL_INVALID_VALUE;
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
    delete_buffers(3, buffers);
    const bool presented = SwapBuffers(dc) && GetPixel(dc, x, bounds.bottom - 1 - y) == RGB(center[0], center[1], center[2]);
    std::printf("OpenGL fixed-function texture window: %s\n", presented ? "passed" : "failed");
    glDeleteTextures(1, &texture);
    return immediate && array_center && array_edge && client_indices && base_vertex && restart_lower && restart_upper &&
        element_buffer && preserved && mixed && buffered_vertices && empty_draw && invalid_count && presented;
}

bool context_flags_match(GLint expected)
{
    GLint flags = 0, profile = 0;
    glGetIntegerv(GL_CONTEXT_FLAGS, &flags);
    glGetIntegerv(GL_CONTEXT_PROFILE_MASK, &profile);
    const auto error = glGetError();
    std::printf("OpenGL context flags %#x, profile %#x, error %#x\n", flags, profile, error);
    return (flags & (GL_CONTEXT_FLAG_FORWARD_COMPATIBLE_BIT | GL_CONTEXT_FLAG_DEBUG_BIT)) == expected &&
        profile == GL_CONTEXT_CORE_PROFILE_BIT && error == GL_NO_ERROR;
}

bool check_context_requests(PFNWGLCREATECONTEXTATTRIBSARBPROC create, HDC dc, HGLRC original)
{
    const auto rejects = [&](const int* attrs, DWORD expected) {
        const auto context = create(dc, nullptr, attrs);
        const auto error = GetLastError();
        if (context) wglDeleteContext(context);
        if (!context && error == expected) return true;
        std::printf("Rejected context expected error %#lx, got %#lx\n", expected, error);
        return false;
    };
    const int old_forward[] = {WGL_CONTEXT_MAJOR_VERSION_ARB, 2, WGL_CONTEXT_MINOR_VERSION_ARB, 1,
                               WGL_CONTEXT_FLAGS_ARB, WGL_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB, 0};
    const int unknown_flag[] = {WGL_CONTEXT_FLAGS_ARB, 0x4000, 0};
    const int invalid_profile[] = {WGL_CONTEXT_MAJOR_VERSION_ARB, 3, WGL_CONTEXT_MINOR_VERSION_ARB, 2,
                                   WGL_CONTEXT_PROFILE_MASK_ARB, 0, 0};
    if (!rejects(old_forward, ERROR_INVALID_VERSION_ARB) || !rejects(unknown_flag, ERROR_INVALID_PARAMETER) ||
        !rejects(invalid_profile, ERROR_INVALID_PROFILE_ARB)) return false;

    for (const int flag : {WGL_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB, WGL_CONTEXT_DEBUG_BIT_ARB}) {
        // The profile defaults to core for OpenGL 3.2 and later.
        const int attrs[] = {WGL_CONTEXT_MAJOR_VERSION_ARB, 3, WGL_CONTEXT_MINOR_VERSION_ARB, 2,
                             WGL_CONTEXT_LAYER_PLANE_ARB, 0, WGL_CONTEXT_FLAGS_ARB, flag, 0};
        const auto context = create(dc, nullptr, attrs);
        if (!context) {
            std::printf("OpenGL context request bits %#x failed: %#lx\n", flag, GetLastError());
            return false;
        }
        const auto expected = flag == WGL_CONTEXT_DEBUG_BIT_ARB ? GL_CONTEXT_FLAG_DEBUG_BIT : GL_CONTEXT_FLAG_FORWARD_COMPATIBLE_BIT;
        const bool matched = wglMakeCurrent(dc, context) && context_flags_match(expected);
        const bool restored = wglMakeCurrent(dc, original);
        wglDeleteContext(context);
        if (!matched || !restored) return false;
    }
    return true;
}

enum class GlProbe { Legacy, Modern, Hardware, Textured, Present, Framebuffer, FixedFunction, ContextFlags };

int opengl(GlProbe kind)
{
    const bool modern = kind != GlProbe::Legacy && kind != GlProbe::FixedFunction;
    const bool hardware = kind != GlProbe::Legacy && kind != GlProbe::Modern;
    const bool textured = kind == GlProbe::Textured;
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = instance;
    wc.lpszClassName = L"HondowsGraphicsProbe";
    if (!RegisterClassW(&wc)) return 10;
    const auto title = hardware ? L"ParallelWin OpenGL via Zink" : L"OpenGL probe";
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
        const bool check_flags = kind == GlProbe::ContextFlags;
        if (check_flags && (!create_context || !check_context_requests(create_context, dc, gl))) return 19;
        const int flags = check_flags ? WGL_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB | WGL_CONTEXT_DEBUG_BIT_ARB : 0;
        const int attributes[] = {WGL_CONTEXT_MAJOR_VERSION_ARB, 3, WGL_CONTEXT_MINOR_VERSION_ARB, hardware ? 2 : 3,
                                  WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB, WGL_CONTEXT_FLAGS_ARB, flags, 0};
        const HGLRC core = create_context ? create_context(dc, nullptr, attributes) : nullptr;
        if (!core || !wglMakeCurrent(dc, core)) {
            std::printf("OpenGL 3.%d core context is unavailable\n", hardware ? 2 : 3);
            return 15;
        }
        wglDeleteContext(gl);
        gl = core;
        if (check_flags && !context_flags_match(GL_CONTEXT_FLAG_FORWARD_COMPATIBLE_BIT | GL_CONTEXT_FLAG_DEBUG_BIT)) return 19;
        if (kind != GlProbe::Framebuffer && !draw_core_triangle(hardware, bounds.right, bounds.bottom, textured)) {
            std::puts("OpenGL core shader draw failed");
            return 16;
        }
    } else {
        glClearColor(0, 1, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    const auto* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    const bool zink = renderer && std::strstr(renderer, "zink") && !std::strstr(renderer, "llvmpipe") &&
                      !std::strstr(renderer, "lavapipe");
    if (kind == GlProbe::Framebuffer || kind == GlProbe::FixedFunction) {
        const bool framebuffer = kind == GlProbe::Framebuffer;
        std::printf("OpenGL %s backend: %s\n", framebuffer ? "framebuffer" : "fixed-function",
                    renderer ? renderer : "unknown");
        const bool passed = zink && (framebuffer ? draw_framebuffer(dc, bounds) :
            (draw_fixed_function(dc, bounds) && draw_fixed_function_texture(dc, bounds)));
        wglMakeCurrent(nullptr, nullptr);
        wglDeleteContext(gl);
        ReleaseDC(window, dc);
        DestroyWindow(window);
        return passed ? 0 : 18;
    }
    GLubyte pixel[4]{};
    const int at = modern ? 8 : 0;
    glReadPixels(at, at, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    GLubyte outside[4]{255, 0, 0, 255};
    if (modern) glReadPixels(bounds.right - 8, bounds.bottom - 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, outside);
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
    if (std::strcmp(argv[1], "hardware-msaa") == 0) return direct3d_msaa(D3D_DRIVER_TYPE_HARDWARE);
    if (std::strcmp(argv[1], "warp-msaa") == 0) return direct3d_msaa(D3D_DRIVER_TYPE_WARP);
    if (std::strcmp(argv[1], "warp-window") == 0) return direct3d_window(D3D_DRIVER_TYPE_WARP);
    if (std::strcmp(argv[1], "hardware-window") == 0) return direct3d_window(D3D_DRIVER_TYPE_HARDWARE);
    if (std::strcmp(argv[1], "opengl") == 0) return opengl(GlProbe::Legacy);
    if (std::strcmp(argv[1], "opengl-modern") == 0) return opengl(GlProbe::Modern);
    if (std::strcmp(argv[1], "opengl-hardware") == 0) return opengl(GlProbe::Hardware);
    if (std::strcmp(argv[1], "opengl-textured") == 0) return opengl(GlProbe::Textured);
    if (std::strcmp(argv[1], "opengl-present") == 0) return opengl(GlProbe::Present);
    if (std::strcmp(argv[1], "opengl-framebuffer") == 0) return opengl(GlProbe::Framebuffer);
    if (std::strcmp(argv[1], "opengl-fixed-function") == 0) return opengl(GlProbe::FixedFunction);
    if (std::strcmp(argv[1], "opengl-context-flags") == 0) return opengl(GlProbe::ContextFlags);
    return 20;
}
