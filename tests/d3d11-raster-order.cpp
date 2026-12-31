// Direct3D always takes a non-interpolated value from the first corner.
// Check ordinary constants on two devices, including while one of them
// has explicitly negotiated the private OpenGL raster convention.
// C++20, link d3d11 and d3dcompiler_47. Pass "warp" to test the reference
// path, or "native" to require support for the optional ICD/UMD protocol.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <cstring>
#include "gl_raster.hpp"

namespace {
template <class T> struct Com {
    T* p = nullptr;
    ~Com() { reset(); }
    void reset() { if (p) p->Release(); p = nullptr; }
    T* operator->() const { return p; }
};

bool check(HRESULT hr, const char* what) {
    if (SUCCEEDED(hr)) return true;
    std::printf("%s HRESULT=%08lx\n", what, static_cast<unsigned long>(hr));
    return false;
}

unsigned checks;
struct Session {
    Com<ID3D11Device> d;
    Com<ID3D11DeviceContext> c;
    Com<ID3D11Texture2D> target, staging;
    Com<ID3D11Buffer> control;
    bool init(bool warp) {
        const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
        if (!check(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                     0, &level, 1, D3D11_SDK_VERSION, &d.p, nullptr, &c.p), "device")) return false;
        const char* src =
            "struct V{float4 pos:SV_Position; nointerpolation uint id:COLOR;};"
            "V vs(uint i:SV_VertexID){ V v; v.pos=float4(i==2?3:-1,i==1?3:-1,0,1); v.id=i+1; return v; }"
            "cbuffer A:register(b0){uint4 a;}; cbuffer B:register(b13){uint4 b;};"
            "uint4 ps(V v):SV_Target{return uint4(v.id,a.x,b.x,77);}";
        Com<ID3DBlob> vs, ps;
        Com<ID3D11VertexShader> vertex;
        Com<ID3D11PixelShader> pixel;
        if (!check(D3DCompile(src, std::strlen(src), nullptr, nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vs.p, nullptr), "compile VS") ||
            !check(D3DCompile(src, std::strlen(src), nullptr, nullptr, nullptr, "ps", "ps_5_0", 0, 0, &ps.p, nullptr), "compile PS") ||
            !check(d->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vertex.p), "VS") ||
            !check(d->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &pixel.p), "PS")) return false;
        D3D11_TEXTURE2D_DESC t{1, 1, 1, 1, DXGI_FORMAT_R32G32B32A32_UINT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
        Com<ID3D11RenderTargetView> view;
        if (!check(d->CreateTexture2D(&t, nullptr, &target.p), "target") ||
            !check(d->CreateRenderTargetView(target.p, nullptr, &view.p), "RTV")) return false;
        t.Usage = D3D11_USAGE_STAGING;
        t.BindFlags = 0;
        t.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (!check(d->CreateTexture2D(&t, nullptr, &staging.p), "staging")) return false;
        c->VSSetShader(vertex.p, nullptr, 0);
        c->PSSetShader(pixel.p, nullptr, 0);
        c->OMSetRenderTargets(1, &view.p, nullptr);
        D3D11_VIEWPORT viewport{0, 0, 1, 1, 0, 1};
        c->RSSetViewports(1, &viewport);
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        return true;
    }
    static void WINAPI send(void* context, const pntgl::RasterControl* value) {
        Session& s = *static_cast<Session*>(context);
        s.c->UpdateSubresource(s.control.p, 0, nullptr, value, 0, 0);
    }
    bool attach(pntgl::RegisterControl reg) {
        D3D11_BUFFER_DESC desc{sizeof(pntgl::RasterControl), D3D11_USAGE_DEFAULT};
        return reg && check(d->CreateBuffer(&desc, nullptr, &control.p), "control") && reg(send, this);
    }
    void set(bool last) {
        pntgl::RasterControl value{UINT(last)};
        send(this, &value);
    }
    bool draw(bool last) {
        // Identical packet sizes and data are not a registration. Reallocate
        // each time and use both the first and last constant buffer slots.
        D3D11_BUFFER_DESC desc{sizeof(pntgl::RasterControl), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER};
        Com<ID3D11Buffer> first, end;
        if (!check(d->CreateBuffer(&desc, nullptr, &first.p), "b0") ||
            !check(d->CreateBuffer(&desc, nullptr, &end.p), "b13")) return false;
        pntgl::RasterControl one{1}, zero{};
        c->UpdateSubresource(first.p, 0, nullptr, &one, 0, 0);
        c->UpdateSubresource(end.p, 0, nullptr, &zero, 0, 0);
        c->PSSetConstantBuffers(0, 1, &first.p);
        c->PSSetConstantBuffers(13, 1, &end.p);
        c->Draw(3, 0);
        c->CopyResource(staging.p, target.p);
        D3D11_MAPPED_SUBRESOURCE data{};
        if (!check(c->Map(staging.p, 0, D3D11_MAP_READ, 0, &data), "read")) return false;
        UINT p[4];
        std::memcpy(p, data.pData, sizeof p);
        c->Unmap(staging.p, 0);
        ++checks;
        if (p[0] == (last ? 3u : 1u) && p[1] == 1 && p[2] == 0 && p[3] == 77) return true;
        std::printf("draw=%u last=%d pixel=%u,%u,%u,%u\n", checks, last, p[0], p[1], p[2], p[3]);
        return false;
    }
};

bool exercise(bool warp, bool require) {
    Session a, b;
    if (!a.init(warp) || !b.init(warp)) return false;
#ifdef __x86_64__
    HMODULE driver = GetModuleHandleW(L"pntd3d64.dll");
#else
    HMODULE driver = GetModuleHandleW(L"pntd3d.dll");
#endif
    auto reg = !warp && driver ? reinterpret_cast<pntgl::RegisterControl>(GetProcAddress(driver, "PntGLRegisterRasterControl")) : nullptr;
    bool enabled = false;
    for (unsigned n = 0; n < 3; ++n) {
        if (!a.draw(false) || !b.draw(false)) return false;
        bool active = a.attach(reg);
        if (n == 0) enabled = active;
        if (active != enabled || (!active && require)) return false;
        if (active) a.set(true);
        if (!a.draw(active) || !b.draw(false) || !a.draw(active)) return false;
        if (active) a.set(false);
        if (!b.draw(false) || !a.draw(false)) return false;
        // A destroyed control must not leave the next ordinary resource in
        // last-corner mode, even when the UMD reuses the resource ID.
        if (active) a.set(true);
        a.control.reset();
        a.c->Flush();
        if (!a.draw(false) || !b.draw(false)) return false;
    }
    std::printf("checks=%u private=%u\n", checks, unsigned(enabled));
    return true;
}
}  // namespace

int main(int argc, char** argv) {
    bool ok = exercise(argc > 1 && !std::strcmp(argv[1], "warp"), argc > 1 && !std::strcmp(argv[1], "native"));
    std::puts(ok ? "D3D11_RASTER_ORDER_OK" : "D3D11_RASTER_ORDER_FAIL");
    return ok ? 0 : 1;
}
