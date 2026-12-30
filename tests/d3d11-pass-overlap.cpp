// Compile with -ld3d11 -ld3dcompiler_47 -luuid -ldxgi -luser32. Pass "warp" for a reference run.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <initializer_list>

namespace {
template <class T> struct Com {
    T *ptr = nullptr;
    void reset() {
        if (ptr) ptr->Release();
        ptr = nullptr;
    }
    ~Com() { reset(); }
    T *operator->() const { return ptr; }
};
#define TRY(expr)                                                                                                    \
    do {                                                                                                             \
        const HRESULT hr_ = (expr);                                                                                  \
        if (FAILED(hr_)) {                                                                                           \
            std::printf("line %d failed %08lx\n", __LINE__, (unsigned long)hr_);                                     \
            return false;                                                                                            \
        }                                                                                                            \
    } while (0)
constexpr unsigned W = 640, H = 384, stripes = 32, frames = 160;
constexpr char source[] = R"(
float4 vertex(uint i:SV_VertexID):SV_Position {
    return float4((i==1 ? 3 : -1), (i==2 ? 3 : -1), .25, 1);
}
Texture2D stageIn:register(t0);
cbuffer TintData:register(b0) { float4 tint; };
float4 seed(float4 pos:SV_Position):SV_Target { return tint; }
float4 copy_color(float4 pos:SV_Position):SV_Target { return stageIn.Load(int3(int2(pos.xy),0)).gbra; }
)";
struct Window {
    HWND wnd{};
    ~Window() {
        if (wnd) DestroyWindow(wnd);
    }
};
bool test(bool warp) {
    Window w;
    w.wnd = CreateWindowW(L"STATIC", L"D3D pass transitions", WS_POPUP | WS_VISIBLE, 144, 120, W, H, nullptr, nullptr,
                          GetModuleHandleW(nullptr), nullptr);
    if (!w.wnd) return false;
    DXGI_SWAP_CHAIN_DESC sc{};
    sc.BufferDesc.Width = W;
    sc.BufferDesc.Height = H;
    sc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sc.BufferCount = 1;
    sc.OutputWindow = w.wnd;
    sc.SampleDesc.Count = 1;
    sc.Windowed = TRUE;
    sc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    Com<IDXGISwapChain> chain;
    Com<ID3D11Device> d;
    Com<ID3D11DeviceContext> c;
    TRY(D3D11CreateDeviceAndSwapChain(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                      nullptr, 0, D3D11_SDK_VERSION, &sc, &chain.ptr, &d.ptr, nullptr, &c.ptr));
    Com<ID3D11Texture2D> pass[3], stage;
    TRY(chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void **>(&pass[2].ptr)));
    D3D11_TEXTURE2D_DESC t{};
    t.Width = W;
    t.Height = H;
    t.SampleDesc.Count = t.ArraySize = t.MipLevels = 1;
    t.Format = sc.BufferDesc.Format;
    t.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    Com<ID3D11ShaderResourceView> srv[2];
    Com<ID3D11RenderTargetView> rtv[3];
    for (unsigned i = 0; i < 3; i++) {
        if (i < 2) {
            TRY(d->CreateTexture2D(&t, nullptr, &pass[i].ptr));
            TRY(d->CreateShaderResourceView(pass[i].ptr, nullptr, &srv[i].ptr));
        }
        TRY(d->CreateRenderTargetView(pass[i].ptr, nullptr, &rtv[i].ptr));
    }
    t.BindFlags = 0;
    t.Usage = D3D11_USAGE_STAGING;
    t.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    TRY(d->CreateTexture2D(&t, nullptr, &stage.ptr));
    Com<ID3D11VertexShader> vs;
    Com<ID3D11PixelShader> ps[2];
    for (unsigned i = 0; i < 3; i++) {
        Com<ID3DBlob> code, err;
        auto hr = D3DCompile(source, sizeof(source) - 1, nullptr, nullptr, nullptr,
                             i == 0   ? "vertex"
                             : i == 1 ? "seed"
                                      : "copy_color",
                             i == 0 ? "vs_5_0" : "ps_5_0", 0, 0, &code.ptr, &err.ptr);
        if (FAILED(hr) && err.ptr) std::printf("%s\n", static_cast<const char *>(err->GetBufferPointer()));
        TRY(hr);
        if (!i) TRY(d->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vs.ptr));
        else TRY(d->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &ps[i - 1].ptr));
    }
    Com<ID3D11Buffer> tint;
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = 16;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    TRY(d->CreateBuffer(&bd, nullptr, &tint.ptr));
    Com<ID3D11RasterizerState> rs;
    D3D11_RASTERIZER_DESC r{};
    r.CullMode = D3D11_CULL_NONE;
    r.FillMode = D3D11_FILL_SOLID;
    r.DepthClipEnable = TRUE;
    TRY(d->CreateRasterizerState(&r, &rs.ptr));
    Com<ID3D11Query> occ;
    D3D11_QUERY_DESC query{D3D11_QUERY_OCCLUSION, 0};
    TRY(d->CreateQuery(&query, &occ.ptr));
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(vs.ptr, nullptr, 0);
    c->RSSetState(rs.ptr);
    c->PSSetConstantBuffers(0, 1, &tint.ptr);
    unsigned errors = 0, reads = 0, queries = 0;
    auto start = GetTickCount64();
    for (unsigned f = 0; f < frames; f++) {
        MSG m{};
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        unsigned colors[stripes]{};
        // The last 32 frames span the same passes with an active query.
        bool count = (f >= 128);
        if (count) c->Begin(occ.ptr);
        for (unsigned p = 0; p < 3; p++) {
            const float clear[4]{.2f, .4f, .6f, .0f};
            // Exercise both a bind and a clear of another target as the
            // operation that forces the previous render pass to close.
            if (f & 1) c->ClearRenderTargetView(rtv[p].ptr, clear);
            c->OMSetRenderTargets(1, &rtv[p].ptr, nullptr);
            if (!(f & 1)) c->ClearRenderTargetView(rtv[p].ptr, clear);
            c->PSSetShader(ps[p ? 1 : 0].ptr, nullptr, 0);
            if (p) c->PSSetShaderResources(0, 1, &srv[p - 1].ptr);
            for (unsigned i = 0; i < stripes; i++) {
                D3D11_VIEWPORT vp{float(i * (W / stripes)), 0, float(W / stripes), float(H), 0, 1};
                c->RSSetViewports(1, &vp);
                if (!p) {
                    const unsigned R = (f * 17 + i * 27 + 3) & 255, G = (f * 31 + i * 51 + 9) & 255,
                                   B = (f * 47 + i * 71 + 15) & 255;
                    colors[i] = 0xff000000u | (G << 16) | (R << 8) | B;
                    float rgba[4]{R / 255.f, G / 255.f, B / 255.f, 1.f};
                    D3D11_MAPPED_SUBRESOURCE mem{};
                    TRY(c->Map(tint.ptr, 0, D3D11_MAP_WRITE_DISCARD, 0, &mem));
                    std::memcpy(mem.pData, rgba, sizeof(rgba));
                    c->Unmap(tint.ptr, 0);
                }
                c->Draw(3, 0);
                // Let the renderer consume the first part of the draw batch
                // before switching to an attachment that samples its output.
                // Do not flush or wait on the GPU here.
                if (!p && i == 27) Sleep(2);
            }
            ID3D11ShaderResourceView *empty = nullptr;
            if (p) c->PSSetShaderResources(0, 1, &empty);
        }
        if (count) c->End(occ.ptr);
        c->CopyResource(stage.ptr, pass[2].ptr);
        TRY(chain->Present(0, 0));
        D3D11_MAPPED_SUBRESOURCE mem{};
        TRY(c->Map(stage.ptr, 0, D3D11_MAP_READ, 0, &mem));
        for (unsigned y : {0u, H / 2, H - 1})
            for (unsigned x = 0; x < W; x++) {
                unsigned got;
                std::memcpy(&got, static_cast<const unsigned char *>(mem.pData) + size_t(y) * mem.RowPitch + x * 4,
                            4);
                auto expected = colors[x / (W / stripes)];
                if (got != expected && errors++ < 6)
                    std::printf("f=%u xy=%u,%u got=%08x expected=%08x\n", f, x, y, got, expected);
                ++reads;
            }
        c->Unmap(stage.ptr, 0);
        if (count) {
            UINT64 result = 0;
            HRESULT hr;
            auto end = GetTickCount64() + 3000;
            while ((hr = c->GetData(occ.ptr, &result, sizeof(result), 0)) == S_FALSE && GetTickCount64() <= end)
                Sleep(1);
            if (hr != S_OK || result != W * H * 3u) {
                if (errors++ < 6)
                    std::printf("f=%u query=%llu hr=%08lx\n", f, (unsigned long long)result, (unsigned long)hr);
            }
            ++queries;
        }
    }
    std::printf("frames=%u reads=%u queries=%u errors=%u elapsed=%llu\n", frames, reads, queries, errors,
                (unsigned long long)(GetTickCount64() - start));
    return !errors;
}
} // namespace
int main(int argc, char **argv) {
    SetProcessDPIAware();
    const bool ok = test(argc > 1 && !std::strcmp(argv[1], "warp"));
    puts(ok ? "D3D11_OVERLAP_OK" : "D3D11_OVERLAP_FAIL");
    return !ok;
}
