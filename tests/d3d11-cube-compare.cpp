// zig c++ -std=c++20 -target aarch64-windows-gnu -O2 -s d3d11-cube-compare.cpp -o compare.exe -ld3d11
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {
template<class T> struct Com {
    T* ptr = nullptr;
    ~Com() { if (ptr) ptr->Release(); }
    T* operator->() const { return ptr; }
};

bool check(HRESULT hr, const char* step)
{
    if (SUCCEEDED(hr)) return true;
    std::printf("D3D11_CUBE_COMPARE_FAIL %s HRESULT=%08lx\n", step, static_cast<unsigned long>(hr));
    return false;
}

constexpr char shaders[] = R"(
TextureCube<float> cube : register(t0);
TextureCubeArray<float> layers : register(t1);
SamplerComparisonState nearest : register(s0);
SamplerComparisonState filtered : register(s1);
float4 vs(uint id : SV_VertexID) : SV_Position {
    return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0.5, 1);
}
float4 ps(float4 pos : SV_Position) : SV_Target {
    uint i = uint(pos.x);
    uint face=i%6;
    float3 d = face<2 ? float3(1,0,0) : face<4 ? float3(0,1,0) : float3(0,0,1);
    if ((face&1)!=0) d = -d;
    float z = (float(i/6)+.5)/8.;
    return float4(cube.SampleCmpLevelZero(nearest,d,z), cube.SampleCmp(filtered,d,z),
                  cube.GatherCmp(nearest,d,z).x, layers.SampleCmpLevelZero(nearest,float4(d,1),z));
}
)";

struct Probe {
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    Com<ID3D11Texture2D> output, staging;
    Com<ID3D11RenderTargetView> target;
    Com<ID3D11VertexShader> vs;
    Com<ID3D11PixelShader> ps;
    static constexpr UINT width = 48;

    bool init(D3D_DRIVER_TYPE driver)
    {
        const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
        if (!check(D3D11CreateDevice(nullptr, driver, nullptr, 0, &level, 1, D3D11_SDK_VERSION,
                                     &device.ptr, nullptr, &context.ptr), "device")) return false;
        const auto dll = LoadLibraryW(L"d3dcompiler_47.dll");
        const auto compile = dll ? reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(dll, "D3DCompile")) : nullptr;
        if (!compile) return check(HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND), "D3DCompile");
        Com<ID3DBlob> vertex, pixel;
        auto build = [&](const char* name, const char* profile, ID3DBlob** result) {
            Com<ID3DBlob> log;
            const auto status = compile(shaders, sizeof(shaders) - 1, nullptr, nullptr, nullptr, name, profile,
                                        0, 0, result, &log.ptr);
            if (log.ptr) std::printf("%s %s\n", profile, static_cast<const char*>(log->GetBufferPointer()));
            return check(status, profile);
        };
        if (!build("vs", "vs_5_0", &vertex.ptr) || !build("ps", "ps_5_0", &pixel.ptr) ||
            !check(device->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(), nullptr, &vs.ptr), "vs") ||
            !check(device->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), nullptr, &ps.ptr), "ps")) return false;

        D3D11_TEXTURE2D_DESC desc{width, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                                  D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
        if (!check(device->CreateTexture2D(&desc, nullptr, &output.ptr), "output") ||
            !check(device->CreateRenderTargetView(output.ptr, nullptr, &target.ptr), "target")) return false;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (!check(device->CreateTexture2D(&desc, nullptr, &staging.ptr), "staging")) return false;
        const D3D11_VIEWPORT viewport{0, 0, float(width), 1, 0, 1};
        context->RSSetViewports(1, &viewport);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(vs.ptr, nullptr, 0);
        context->PSSetShader(ps.ptr, nullptr, 0);
        return true;
    }

    bool draw(const char* name, DXGI_FORMAT resource, DXGI_FORMAT sampled, DXGI_FORMAT depth)
    {
        Com<ID3D11Texture2D> images[2];
        Com<ID3D11ShaderResourceView> views[2];
        for (UINT i=0;i<2;++i) {
            D3D11_TEXTURE2D_DESC td{4,4,1,6*(i+1),resource,{1,0},D3D11_USAGE_DEFAULT,
                D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_DEPTH_STENCIL,0,D3D11_RESOURCE_MISC_TEXTURECUBE};
            if (!check(device->CreateTexture2D(&td,nullptr,&images[i].ptr),"cube")) return false;
            for (UINT face=0;face<td.ArraySize;++face) {
                D3D11_DEPTH_STENCIL_VIEW_DESC ds{};
                ds.Format = depth;
                ds.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
                ds.Texture2DArray.ArraySize = 1;
                ds.Texture2DArray.FirstArraySlice = face;
                Com<ID3D11DepthStencilView> dsv;
                if (!check(device->CreateDepthStencilView(images[i].ptr,&ds,&dsv.ptr),"dsv")) return false;
                context->ClearDepthStencilView(dsv.ptr,D3D11_CLEAR_DEPTH,(face<6 ? face+1 : 12-face)/8.f,0);
            }
            D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
            srv.Format = sampled;
            if (i) {
                srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBEARRAY;
                srv.TextureCubeArray.MipLevels = 1;
                srv.TextureCubeArray.NumCubes = 2;
            } else {
                srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
                srv.TextureCube.MipLevels = 1;
            }
            if (!check(device->CreateShaderResourceView(images[i].ptr,&srv,&views[i].ptr),"srv")) return false;
        }
        D3D11_SAMPLER_DESC desc{};
        desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        desc.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
        desc.MaxLOD = D3D11_FLOAT32_MAX;
        Com<ID3D11SamplerState> nearest, filtered;
        desc.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_MIP_POINT;
        if (!check(device->CreateSamplerState(&desc,&nearest.ptr),"nearest")) return false;
        desc.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR;
        if (!check(device->CreateSamplerState(&desc,&filtered.ptr),"filtered")) return false;
        ID3D11SamplerState* samplers[]{nearest.ptr,filtered.ptr};
        ID3D11ShaderResourceView* resources[]{views[0].ptr,views[1].ptr};
        context->PSSetSamplers(0,2,samplers);
        context->PSSetShaderResources(0,2,resources);
        context->OMSetRenderTargets(1,&target.ptr,nullptr);
        context->Draw(3,0);
        context->OMSetRenderTargets(0,nullptr,nullptr);
        context->CopyResource(staging.ptr,output.ptr);
        D3D11_MAPPED_SUBRESOURCE map{};
        if (!check(context->Map(staging.ptr,0,D3D11_MAP_READ,0,&map),"readback")) return false;
        UINT misses[4]{};
        for (UINT i=0;i<width;++i) {
            const auto* result=static_cast<const BYTE*>(map.pData)+i*4;
            for (UINT c=0;c<4;++c) {
                const UINT limit = c==3 ? 6-i%6 : i%6+1;
                const UINT want = i/6<limit ? 255 : 0;
                if (result[c]!=want) ++misses[c];
            }
        }
        std::printf("%s pixels=%u misses level0=%u pcf=%u gather=%u array=%u\n",name,width,misses[0],misses[1],misses[2],misses[3]);
        context->Unmap(staging.ptr,0);
        return !(misses[0]|misses[1]|misses[2]|misses[3]);
    }
};
}

int main(int argc,char** argv)
{
    Probe p;
    const bool warp = argc==2 && std::strcmp(argv[1],"warp")==0;
    if (!p.init(warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE)) return 1;
    bool ok = p.draw("D32",DXGI_FORMAT_R32_TYPELESS,DXGI_FORMAT_R32_FLOAT,DXGI_FORMAT_D32_FLOAT);
    ok &= p.draw("D16",DXGI_FORMAT_R16_TYPELESS,DXGI_FORMAT_R16_UNORM,DXGI_FORMAT_D16_UNORM);
    ok &= p.draw("D24S8",DXGI_FORMAT_R24G8_TYPELESS,DXGI_FORMAT_R24_UNORM_X8_TYPELESS,DXGI_FORMAT_D24_UNORM_S8_UINT);
    std::puts(ok ? "D3D11_CUBE_COMPARE_OK" : "D3D11_CUBE_COMPARE_FAIL");
    return ok ? 0 : 1;
}
