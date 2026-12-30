// zig c++ -std=c++20 -target aarch64-windows-gnu -O2 -s d3d11-atomic.cpp -o atomic.exe -ld3d11
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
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
RWByteAddressBuffer raw : register(u0);
RWTexture2D<uint> tex : register(u1);
RWStructuredBuffer<uint> data : register(u2);
RWBuffer<uint> typed : register(u3);
AppendStructuredBuffer<uint> queue : register(u4);
groupshared uint part;

[numthreads(8,1,1)]
void cs(uint3 pos : SV_DispatchThreadID, uint index : SV_GroupIndex) {
    if (index == 0) part = 0;
    GroupMemoryBarrierWithGroupSync();
    InterlockedAdd(part,1);
    GroupMemoryBarrierWithGroupSync();
    uint a,b,c,d;
    raw.InterlockedAdd(4,1,a);
    InterlockedAdd(tex[uint2(1,0)],1,b);
    InterlockedAdd(data[1],1,c);
    InterlockedAdd(typed[1],1,d);
    if (pos.x < 24) queue.Append(pos.x);
    if (pos.x == 0) raw.Store(12,part);
    raw.InterlockedAdd(8,1);
    InterlockedAdd(tex[uint2(2,0)],1);
    InterlockedAdd(data[2],1);
    InterlockedAdd(typed[2],1);
    if (pos.x == 0) {
        uint v;
        raw.InterlockedOr(16, 256, v); raw.Store(48,v);
        raw.InterlockedAnd(20, 7, v); raw.Store(52,v);
        raw.InterlockedXor(24, 12, v); raw.Store(56,v);
        raw.InterlockedMin(28, 1, v); raw.Store(60,v);
        raw.InterlockedMax(32, 1000, v); raw.Store(64,v);
        raw.InterlockedCompareExchange(36, 25, 200, v); raw.Store(68,v);
        raw.InterlockedExchange(40,42,v); raw.Store(72,v);
        raw.InterlockedAdd(44,42,v); raw.Store(76,v);
    }
    raw.Store(4*(32+pos.x),a);
    tex[uint2(32+pos.x,0)] = b;
    data[32+pos.x] = c;
    typed[32+pos.x] = d;
}
)";

struct Probe {
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    Com<ID3D11ComputeShader> shader;
    static constexpr UINT words = 64, size = words*4;
    using Block = std::array<UINT, words>;
    std::array<Block,5> initial{}, result{};
    struct Pair {
        Com<ID3D11Buffer> buffer, staging;
        Com<ID3D11Texture2D> image, copy;
        Com<ID3D11UnorderedAccessView> uav;
        ID3D11Resource* dst() { return image.ptr ? static_cast<ID3D11Resource*>(image.ptr) : buffer.ptr; }
        ID3D11Resource* readback() { return copy.ptr ? static_cast<ID3D11Resource*>(copy.ptr) : staging.ptr; }
    };

    bool run()
    {
        Pair b[5];
        ID3D11UnorderedAccessView* views[5]{};
        for (UINT i=0;i<5;++i) {
            const bool raw = i==0, structured = i==2 || i==4;
            initial[i].fill(25);
            D3D11_SUBRESOURCE_DATA init{initial[i].data(),size,size};
            D3D11_UNORDERED_ACCESS_VIEW_DESC u{};
            if (i==1) {
                D3D11_TEXTURE2D_DESC d{words,1,1,1,DXGI_FORMAT_R32_UINT,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_UNORDERED_ACCESS,0,0};
                if (!check(device->CreateTexture2D(&d,&init,&b[i].image.ptr),"image")) return false;
                d.BindFlags=0; d.Usage=D3D11_USAGE_STAGING; d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
                if (!check(device->CreateTexture2D(&d,nullptr,&b[i].copy.ptr),"texture readback")) return false;
                u.Format = DXGI_FORMAT_R32_UINT; u.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
            } else {
                D3D11_BUFFER_DESC d{size,D3D11_USAGE_DEFAULT,D3D11_BIND_UNORDERED_ACCESS,0,0,0};
                if (raw) d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
                if (structured) {
                    d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
                    d.StructureByteStride = 4;
                }
                if (!check(device->CreateBuffer(&d,&init,&b[i].buffer.ptr),"buffer")) return false;
                d = {size,D3D11_USAGE_STAGING,0,D3D11_CPU_ACCESS_READ,0,0};
                if (!check(device->CreateBuffer(&d,nullptr,&b[i].staging.ptr),"buffer readback")) return false;
                u.Format = raw ? DXGI_FORMAT_R32_TYPELESS : structured ? DXGI_FORMAT_UNKNOWN : DXGI_FORMAT_R32_UINT;
                u.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
                u.Buffer.NumElements = words;
                if (raw) u.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
                if (i==4) u.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_APPEND;
            }
            if (!check(device->CreateUnorderedAccessView(b[i].dst(),&u,&b[i].uav.ptr),"uav")) return false;
            views[i] = b[i].uav.ptr;
        }
        const UINT counts[5]{};
        context->CSSetUnorderedAccessViews(0,5,views,counts);
        context->Dispatch(4,1,1);
        ID3D11UnorderedAccessView* none[5]{};
        context->CSSetUnorderedAccessViews(0,5,none,nullptr);
        context->CopyStructureCount(b[0].buffer.ptr,20*4,views[4]);
        for (auto& pair : b) context->CopyResource(pair.readback(),pair.dst());
        for (UINT i=0;i<5;++i) {
            D3D11_MAPPED_SUBRESOURCE m{};
            if (!check(context->Map(b[i].readback(),0,D3D11_MAP_READ,0,&m),"map")) return false;
            std::memcpy(result[i].data(),m.pData,size);
            context->Unmap(b[i].readback(),0);
        }
        unsigned errors = 0;
        const char* names[]{"raw","texture","structured","typed"};
        for (UINT i=0;i<4;++i) {
            const auto& x=result[i];
            UINT mask = 0;
            for (UINT j=32;j<words;++j) if (x[j]-25<32) mask |= 1u << (x[j]-25);
            std::printf("%s used=%u unused=%u old set=%08x\n",names[i],x[1],x[2],mask);
            errors += x[1]!=57 || x[2]!=57 || mask!=~0u;
        }
        const auto& x=result[0];
        const UINT expect[]{281,1,21,1,1000,200,42,67};
        std::printf("OR AND XOR MIN MAX CMP EXCHANGE ADD");
        for (UINT i=0;i<8;++i) {
            std::printf(" %u/%u",x[4+i],x[12+i]);
            errors += x[4+i]!=expect[i] || x[12+i]!=25;
        }
        UINT mask = 0;
        for (UINT j=0;j<24;++j) if (result[4][j]<24) mask |= 1u << result[4][j];
        std::printf("\ngroup=%u append=%u values=%08x\n",x[3],x[20],mask);
        errors += x[3]!=8 || x[20]!=24 || mask!=0xffffff;
        return errors==0;
    }

    bool exercise(D3D_DRIVER_TYPE driver)
    {
        const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
        if (!check(D3D11CreateDevice(nullptr,driver,nullptr,0,&level,1,D3D11_SDK_VERSION,
                                     &device.ptr,nullptr,&context.ptr), "device")) return false;
        const auto dll = LoadLibraryW(L"d3dcompiler_47.dll");
        const auto compile = dll ? reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(dll,"D3DCompile")) : nullptr;
        if (!compile) return check(HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND), "D3DCompile");
        Com<ID3DBlob> code, log;
        const auto status = compile(source,sizeof(source)-1,nullptr,nullptr,nullptr,"cs","cs_5_0",
                                    0,0,&code.ptr,&log.ptr);
        if (log.ptr) std::printf("%s\n",static_cast<const char*>(log->GetBufferPointer()));
        if (!check(status,"cs") || !check(device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),
                                           nullptr,&shader.ptr),"shader")) return false;
        context->CSSetShader(shader.ptr,nullptr,0);
        return run();
    }
};
}

int main(int argc,char** argv)
{
    Probe p;
    const bool warp = argc==2 && std::strcmp(argv[1],"warp")==0;
    const bool ok = p.exercise(warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE);
    std::puts(ok ? "D3D11_ATOMIC_OK" : "D3D11_ATOMIC_FAIL");
    return ok ? 0 : 1;
}
