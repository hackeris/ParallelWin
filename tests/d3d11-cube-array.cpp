// zig c++ -std=c++20 -target aarch64-windows-gnu -O2 -s d3d11-cube-array.cpp -o compare.exe -ld3d11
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
    std::printf("D3D11_CUBE_ARRAY_FAIL %s HRESULT=%08lx\n", step, static_cast<unsigned long>(hr));
    return false;
}

constexpr char shaders[] = R"(
TextureCubeArray<float> layers : register(t3);
SamplerComparisonState nearest : register(s4);
SamplerComparisonState filtered : register(s5);
float4 vs(uint id : SV_VertexID) : SV_Position {
    return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0.5, 1);
}
float4 ps(float4 pos : SV_Position) : SV_Target {
    uint i = uint(pos.x);
    uint face=i%6;
    float3 d = face==0 ? float3(1,.25,.25) : face==1 ? float3(-1,.25,-.25) :
               face==2 ? float3(-.25,1,-.25) : face==3 ? float3(-.25,-1,.25) :
               face==4 ? float3(-.25,.25,1) : float3(.25,.25,-1);
    uint w,h,n;
    layers.GetDimensions(w,h,n);
    float4 u = float4(d, (i/6)%max(n,1u));
    return float4(layers.SampleCmpLevelZero(nearest,u,.5), layers.SampleCmp(filtered,u,.5),
                  layers.GatherCmp(nearest,u,.5).x,float(n)/16);
}
)";

struct Probe {
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    Com<ID3D11Texture2D> output, staging;
    Com<ID3D11RenderTargetView> target;
    Com<ID3D11VertexShader> vs;
    Com<ID3D11PixelShader> ps;
    static constexpr UINT width = 72;
    static constexpr UINT faces = 12*6;
    Com<ID3D11Texture2D> tex;
    unsigned tests=0, misses=0;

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

    static bool lit(UINT face,UINT mip,UINT x,UINT y) {
        return (face*17 + x*3 + y*11 + mip) % 7 < 3;
    }

    bool make_array() {
        std::array<std::array<float,64>,faces*2> data{};
        std::array<D3D11_SUBRESOURCE_DATA,faces*2> initial{};
        for (UINT face=0;face<faces;++face) for (UINT mip=0;mip<2;++mip) {
            const UINT n = 8>>mip;
            const UINT k = 2*face+mip;
            for (UINT y=0;y<n;++y) for (UINT x=0;x<n;++x)
                data[k][y*n+x]=lit(face,mip,x,y) ? .75f : .25f;
            initial[k] = {data[k].data(),n*4,n*n*4};
        }
        D3D11_TEXTURE2D_DESC td{8,8,2,faces,DXGI_FORMAT_R32_TYPELESS,{1,0},D3D11_USAGE_DEFAULT,
            D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_DEPTH_STENCIL,0,D3D11_RESOURCE_MISC_TEXTURECUBE};
        return check(device->CreateTexture2D(&td,initial.data(),&tex.ptr),"cube texture");
    }

    bool draw(UINT first,UINT count,UINT mip)
    {
        Com<ID3D11ShaderResourceView> view;
        D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = DXGI_FORMAT_R32_FLOAT;
        srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBEARRAY;
        srv.TextureCubeArray.MostDetailedMip = mip;
        srv.TextureCubeArray.MipLevels = 1;
        srv.TextureCubeArray.First2DArrayFace = first*6;
        srv.TextureCubeArray.NumCubes = count;
        if (!check(device->CreateShaderResourceView(tex.ptr,&srv,&view.ptr),"srv")) return false;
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
        context->PSSetSamplers(4,2,samplers);
        context->PSSetShaderResources(3,1,&view.ptr);
        context->OMSetRenderTargets(1,&target.ptr,nullptr);
        context->Draw(3,0);
        context->OMSetRenderTargets(0,nullptr,nullptr);
        context->CopyResource(staging.ptr,output.ptr);
        D3D11_MAPPED_SUBRESOURCE map{};
        if (!check(context->Map(staging.ptr,0,D3D11_MAP_READ,0,&map),"readback")) return false;
        UINT bad[4]{};
        for (UINT i=0;i<width;++i) {
            const auto* result=static_cast<const BYTE*>(map.pData)+i*4;
            const UINT face = (first+(i/6)%count)*6+i%6;
            // All directions project to (.375,.375). The base mip hits a
            // bilinear corner, the smaller mip hits the center of (1,1).
            float linear = 0;
            for (UINT y=2;y<=3;++y) for (UINT x=2;x<=3;++x) linear+=.25f*lit(face,0,x,y);
            const float nearest = lit(face,mip,mip?1:3,mip?1:3);
            const float values[]{nearest,mip?nearest:linear,float(lit(face,mip,mip?1:2,mip?2:3)),count/16.f};
            ++tests;
            for (UINT c=0;c<4;++c) {
                const long want=std::lround(255*values[c]);
                if (std::abs(long(result[c])-want)>1) ++bad[c];
            }
        }
        std::printf("first=%u cubes=%u mip=%u bad level0=%u pcf=%u gather=%u size=%u\n",first,count,mip,bad[0],bad[1],bad[2],bad[3]);
        context->Unmap(staging.ptr,0);
        misses += bad[0]+bad[1]+bad[2]+bad[3];
        return true;
    }

    bool exercise(D3D_DRIVER_TYPE driver) {
        if (!init(driver) || !make_array()) return false;
        for (UINT mip : {1u,0u}) {
            for (UINT count : {2u,1u,8u,10u,3u,2u})
                if (!draw(count%3,count,mip)) return false;
        }
        std::printf("D3D11 cube-array pixels=%u channel errors=%u\n",tests,misses);
        return !misses;
    }
};
}

int main(int argc,char** argv)
{
    Probe p;
    const bool warp = argc==2 && std::strcmp(argv[1],"warp")==0;
    const bool ok = p.exercise(warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE);
    std::puts(ok ? "D3D11_CUBE_ARRAY_OK" : "D3D11_CUBE_ARRAY_FAIL");
    return ok ? 0 : 1;
}
