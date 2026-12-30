// zig c++ -std=c++20 -target aarch64-windows-gnu -O2 -s d3d11-sample-position.cpp -o sample.exe -ld3d11
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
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
    std::printf("%s HRESULT=%08lx\n",step,static_cast<unsigned long>(hr));
    return false;
}

constexpr char source[] = R"(
Texture2DMS<float4> inputMS : register(t0);
float4 vs(uint id:SV_VertexID) : SV_Position {
    return float4(id==1 ? 3 : -1, id==2 ? -3 : 1, .5, 1);
}
float4 target(float4 pos:SV_Position) : SV_Target {
    uint i = uint(pos.x);
    return float4(GetRenderTargetSampleCount()/16., GetRenderTargetSamplePosition(i)+.5, 1);
}
float4 textureMS(float4 pos:SV_Position) : SV_Target {
    uint w,h,n;
    inputMS.GetDimensions(w,h,n);
    return float4(n/16., inputMS.GetSamplePosition(uint(pos.x))+.5, 1);
}
)";

struct Probe {
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    Com<ID3D11VertexShader> vs;
    Com<ID3D11PixelShader> ps, sample;
    static constexpr UINT width=9;
    static constexpr DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
    unsigned tests=0, misses=0;

    bool init(D3D_DRIVER_TYPE driver)
    {
        const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
        if (!check(D3D11CreateDevice(nullptr,driver,nullptr,0,&level,1,D3D11_SDK_VERSION,
                                     &device.ptr,nullptr,&context.ptr),"device")) return false;
        const auto dll = LoadLibraryW(L"d3dcompiler_47.dll");
        const auto compile = dll ? reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(dll,"D3DCompile")) : nullptr;
        if (!compile) return check(HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND),"D3DCompile");
        Com<ID3DBlob> v,p,s;
        auto build = [&](const char* name, const char* profile, ID3DBlob** result) {
            Com<ID3DBlob> log;
            const auto status=compile(source,sizeof(source)-1,nullptr,nullptr,nullptr,name,profile,0,0,result,&log.ptr);
            if (log.ptr) std::printf("%s\n",static_cast<const char*>(log->GetBufferPointer()));
            return check(status,name);
        };
        if (!build("vs","vs_5_0",&v.ptr) || !build("target","ps_5_0",&p.ptr) || !build("textureMS","ps_5_0",&s.ptr) ||
            !check(device->CreateVertexShader(v->GetBufferPointer(),v->GetBufferSize(),nullptr,&vs.ptr),"vs") ||
            !check(device->CreatePixelShader(p->GetBufferPointer(),p->GetBufferSize(),nullptr,&ps.ptr),"ps") ||
            !check(device->CreatePixelShader(s->GetBufferPointer(),s->GetBufferSize(),nullptr,&sample.ptr),"ms")) return false;
        context->VSSetShader(vs.ptr,nullptr,0);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        return true;
    }

    bool read(ID3D11Texture2D* src,ID3D11Texture2D* staging,UINT count,const char* name)
    {
        // D3D11 standard locations as signed sixteenths relative to pixel center.
        static constexpr int positions[][2] = {
            {0,0}, {4,4},{-4,-4}, {-2,-6},{6,-2},{-6,2},{2,6},
            {1,-3},{-1,3},{5,1},{-3,-5},{-5,5},{-7,-1},{3,7},{7,-7}
        };
        context->CopyResource(staging,src);
        D3D11_MAPPED_SUBRESOURCE map{};
        if (!check(context->Map(staging,0,D3D11_MAP_READ,0,&map),"map")) return false;
        auto* x = static_cast<const BYTE*>(map.pData);
        std::printf("%s %ux",name,count);
        for (UINT i=0;i<=count;++i) {
            const auto& pos=positions[i==count ? 0 : count-1+i];
            const int expected[4]{int(count),pos[0]+8,pos[1]+8,16};
            bool bad=false;
            for (UINT k=0;k<4;++k)
                bad |= std::abs(int(x[4*i+k])-int(std::lround(expected[k]*255.0/16)))>1;
            ++tests;
            if (bad) {
                ++misses;
                std::printf(" [%u]=%u,%u,%u,%u",i,x[4*i],x[4*i+1],x[4*i+2],x[4*i+3]);
            }
        }
        std::puts("");
        context->Unmap(staging,0);
        return true;
    }

    bool draw(UINT n)
    {
        UINT levels=0;
        if (!check(device->CheckMultisampleQualityLevels(format,n,&levels),"quality")) return false;
        if (!levels) { std::printf("%ux unsupported\n",n); return true; }
        Com<ID3D11Texture2D> out, resolved, staging;
        Com<ID3D11RenderTargetView> target, single;
        Com<ID3D11ShaderResourceView> srv;
        D3D11_TEXTURE2D_DESC d{width,1,1,1,format,{n,n>1?UINT(D3D11_STANDARD_MULTISAMPLE_PATTERN):0u},
                                D3D11_USAGE_DEFAULT,D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE,0,0};
        if (!check(device->CreateTexture2D(&d,nullptr,&out.ptr),"source") ||
            !check(device->CreateRenderTargetView(out.ptr,nullptr,&target.ptr),"target")) return false;
        d.SampleDesc = {1,0};
        d.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (!check(device->CreateTexture2D(&d,nullptr,&resolved.ptr),"resolved") ||
            !check(device->CreateRenderTargetView(resolved.ptr,nullptr,&single.ptr),"single")) return false;
        d.Usage = D3D11_USAGE_STAGING; d.BindFlags=0; d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        if (!check(device->CreateTexture2D(&d,nullptr,&staging.ptr),"staging")) return false;
        const D3D11_VIEWPORT vp{0,0,float(n+1),1,0,1};
        context->RSSetViewports(1,&vp);
        context->OMSetRenderTargets(1,&target.ptr,nullptr);
        context->PSSetShader(ps.ptr,nullptr,0);
        context->Draw(3,0);
        context->OMSetRenderTargets(0,nullptr,nullptr);
        if (n>1) context->ResolveSubresource(resolved.ptr,0,out.ptr,0,format);
        if (!read(n>1?resolved.ptr:out.ptr,staging.ptr,n,"rt")) return false;
        if (n==1) return true;
        if (!check(device->CreateShaderResourceView(out.ptr,nullptr,&srv.ptr),"srv")) return false;
        context->PSSetShaderResources(0,1,&srv.ptr);
        context->OMSetRenderTargets(1,&single.ptr,nullptr);
        context->PSSetShader(sample.ptr,nullptr,0);
        context->Draw(3,0);
        context->OMSetRenderTargets(0,nullptr,nullptr);
        ID3D11ShaderResourceView* none=nullptr;
        context->PSSetShaderResources(0,1,&none);
        return read(resolved.ptr,staging.ptr,n,"srv");
    }

    bool exercise(D3D_DRIVER_TYPE driver)
    {
        if (!init(driver)) return false;
        for (UINT n : {1u,4u,2u,8u,4u,1u}) if (!draw(n)) return false;
        std::printf("D3D11 sample positions tests=%u misses=%u\n",tests,misses);
        return tests>2 && misses==0;
    }
};
}

int main(int argc,char** argv)
{
    Probe p;
    const bool warp = argc==2 && std::strcmp(argv[1],"warp")==0;
    const bool ok = p.exercise(warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE);
    std::puts(ok ? "D3D11_SAMPLE_POSITION_OK" : "D3D11_SAMPLE_POSITION_FAIL");
    return ok ? 0 : 1;
}
