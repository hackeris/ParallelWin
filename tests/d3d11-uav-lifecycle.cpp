// zig c++ -std=c++20 -target aarch64-windows-gnu -O2 -s d3d11-uav-lifecycle.cpp -o uavlife.exe -ld3d11
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <algorithm>
#include <array>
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
Buffer<uint> previous : register(t0);
RWBuffer<uint> current : register(u0);
RWByteAddressBuffer args : register(u1);
[numthreads(1,1,1)]
void init() {
    args.Store3(4,uint3(2,1,1));
}
[numthreads(16,1,1)]
void step(uint3 i : SV_DispatchThreadID) {
    uint old;
    InterlockedAdd(current[i.x],previous[i.x]+17,old);
    current[32+i.x] = old;
}
)";

struct Probe {
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    Com<ID3D11ComputeShader> init, step;
    static constexpr UINT size = 64*4;
    using Block = std::array<UINT,64>;
    struct Target {
        Com<ID3D11Buffer> buffer;
        Com<ID3D11UnorderedAccessView> uav;
        Com<ID3D11ShaderResourceView> srv;
        Block words{};
    };
    unsigned tests=0, misses=0;

    bool verify(Target& t, ID3D11Buffer* mapped, UINT round, UINT iteration) {
        context->CopyResource(mapped,t.buffer.ptr);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (!check(context->Map(mapped,0,D3D11_MAP_READ,0,&m),"read")) return false;
        auto* got = static_cast<const UINT*>(m.pData);
        ++tests;
        for (UINT j=0;j<64;++j) {
            if (got[j]==t.words[j]) continue;
            if (++misses<6) std::printf("round=%u step=%u at=%u got=%u expected=%u\n",round,iteration,j,got[j],t.words[j]);
            break;
        }
        context->Unmap(mapped,0);
        return true;
    }

    bool run(UINT round) {
        Target pair[2];
        Com<ID3D11Buffer> args, staging;
        Com<ID3D11UnorderedAccessView> indirect;
        D3D11_BUFFER_DESC desc{size,D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS,0,0,0};
        D3D11_UNORDERED_ACCESS_VIEW_DESC u{};
        u.Format = DXGI_FORMAT_R32_UINT;
        u.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        u.Buffer.NumElements = 64;
        D3D11_SHADER_RESOURCE_VIEW_DESC s{};
        s.Format = DXGI_FORMAT_R32_UINT;
        s.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        s.Buffer.NumElements = 64;
        for (UINT k=0;k<2;++k) {
            auto& t=pair[k];
            for (UINT j=0;j<64;++j) t.words[j]=round*711+j;
            const D3D11_SUBRESOURCE_DATA data{t.words.data(),0,0};
            if (!check(device->CreateBuffer(&desc,k ? nullptr : &data,&t.buffer.ptr),"buffer") ||
                !check(device->CreateShaderResourceView(t.buffer.ptr,&s,&t.srv.ptr),"srv") ||
                !check(device->CreateUnorderedAccessView(t.buffer.ptr,&u,&t.uav.ptr),"uav")) return false;
        }
        const UINT clear[]{round+2, 88, 99, 666};
        context->ClearUnorderedAccessViewUint(pair[1].uav.ptr,clear);
        pair[1].words.fill(clear[0]);

        desc = {size,D3D11_USAGE_STAGING,0,D3D11_CPU_ACCESS_READ|D3D11_CPU_ACCESS_WRITE,0,0};
        if (!check(device->CreateBuffer(&desc,nullptr,&staging.ptr),"staging")) return false;
        desc = {16,D3D11_USAGE_DEFAULT,D3D11_BIND_UNORDERED_ACCESS,0,
                D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS|D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS,0};
        u.Format = DXGI_FORMAT_R32_TYPELESS;
        u.Buffer.NumElements = 4;
        u.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        if (!check(device->CreateBuffer(&desc,nullptr,&args.ptr),"args") ||
            !check(device->CreateUnorderedAccessView(args.ptr,&u,&indirect.ptr),"args uav")) return false;
        ID3D11UnorderedAccessView* none=nullptr;
        ID3D11ShaderResourceView* empty=nullptr;
        context->CSSetShader(init.ptr,nullptr,0);
        context->CSSetUnorderedAccessViews(1,1,&indirect.ptr,nullptr);
        context->Dispatch(1,1,1);
        context->CSSetUnorderedAccessViews(1,1,&none,nullptr);
        context->CSSetShader(step.ptr,nullptr,0);

        for (UINT i=0;i<64;++i) {
            auto& in=pair[i&1];
            auto& out=pair[1-(i&1)];
            const D3D11_BOX box{5*4,0,0,13*4,1,1};
            Block update{};
            for (UINT j=0;j<64;++j) update[j]=round*19+i*317+j*131;
            switch (i%13) {
            case 2:
                context->UpdateSubresource(out.buffer.ptr,0,&box,update.data(),0,0);
                std::copy_n(update.data(),8,out.words.data()+5);
                break;
            case 4: {
                D3D11_MAPPED_SUBRESOURCE m{};
                if (!check(context->Map(staging.ptr,0,D3D11_MAP_WRITE,0,&m),"write")) return false;
                std::memcpy(m.pData,update.data(),size);
                context->Unmap(staging.ptr,0);
                context->CopySubresourceRegion(in.buffer.ptr,0,9*4,0,0,staging.ptr,0,&box);
                std::copy_n(update.data()+5,8,in.words.data()+9);
                break;
            }
            case 6:
                context->CopySubresourceRegion(out.buffer.ptr,0,7*4,0,0,in.buffer.ptr,0,&box);
                std::copy_n(in.words.data()+5,8,out.words.data()+7);
                break;
            case 9:
                context->UpdateSubresource(in.buffer.ptr,0,nullptr,update.data(),0,0);
                in.words=update;
                break;
            case 11:
                context->CopyResource(out.buffer.ptr,in.buffer.ptr);
                out.words=in.words;
                break;
            }
            update.fill(0);
            context->CSSetShaderResources(0,1,&in.srv.ptr);
            context->CSSetUnorderedAccessViews(0,1,&out.uav.ptr,nullptr);
            if (i&1) context->DispatchIndirect(args.ptr,4);
            else context->Dispatch(2,1,1);
            context->CSSetUnorderedAccessViews(0,1,&none,nullptr);
            context->CSSetShaderResources(0,1,&empty);
            for (UINT j=0;j<32;++j) {
                out.words[32+j]=out.words[j];
                out.words[j]+=in.words[j]+17;
            }
            if ((i%7==0 || i==63) && !verify(out,staging.ptr,round,i)) return false;
        }
        return true;
    }

    bool exercise(D3D_DRIVER_TYPE driver)
    {
        const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
        if (!check(D3D11CreateDevice(nullptr,driver,nullptr,0,&level,1,D3D11_SDK_VERSION,
                                     &device.ptr,nullptr,&context.ptr),"device")) return false;
        const auto dll = LoadLibraryW(L"d3dcompiler_47.dll");
        const auto compile = dll ? reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(dll,"D3DCompile")) : nullptr;
        if (!compile) return check(HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND),"D3DCompile");
        auto build = [&](const char* name, ID3D11ComputeShader** result) {
            Com<ID3DBlob> code,log;
            const auto status = compile(source,sizeof(source)-1,nullptr,nullptr,nullptr,name,"cs_5_0",0,0,&code.ptr,&log.ptr);
            if (log.ptr) std::printf("%s\n",static_cast<const char*>(log->GetBufferPointer()));
            return check(status,name) && check(device->CreateComputeShader(code->GetBufferPointer(),
                                    code->GetBufferSize(),nullptr,result),"shader");
        };
        if (!build("init",&init.ptr) || !build("step",&step.ptr)) return false;
        for (UINT r=0;r<8;++r) if (!run(r)) return false;
        std::printf("D3D11 UAV lifecycle tests=%u misses=%u\n",tests,misses);
        return misses==0;
    }
};
}

int main(int argc,char** argv)
{
    Probe p;
    const bool warp = argc==2 && std::strcmp(argv[1],"warp")==0;
    const bool ok = p.exercise(warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE);
    std::puts(ok ? "D3D11_UAV_LIFECYCLE_OK" : "D3D11_UAV_LIFECYCLE_FAIL");
    return ok ? 0 : 1;
}
