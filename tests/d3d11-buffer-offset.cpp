// zig c++ -std=c++20 -target aarch64-windows-gnu -O2 -s d3d11-buffer-offset.cpp -o offset.exe -ld3d11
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
Buffer<uint> tex : register(t0);
StructuredBuffer<uint3> rows : register(t1);
ByteAddressBuffer raw : register(t2);
RWBuffer<uint> pixels : register(u0);
RWStructuredBuffer<uint3> data : register(u1);
RWByteAddressBuffer stream : register(u2);

[numthreads(1,1,1)]
void cs() {
    uint width, count, stride, step, old;
    tex.GetDimensions(width);
    pixels.GetDimensions(count);
    pixels[1] = tex[2];
    pixels[2] = pixels[3];
    InterlockedAdd(pixels[4], 123, old);
    pixels[5] = width;
    pixels[6] = count;
    pixels[7] = old;

    rows.GetDimensions(width,stride);
    data.GetDimensions(count,step);
    data[1] = rows[2];
    data[2] = data[3];
    InterlockedAdd(data[4].x, 123, old);
    data[5] = uint3(width,count,old);
    data[6] = uint3(stride,step,rows[1].z);

    raw.GetDimensions(width);
    stream.GetDimensions(count);
    stream.Store(4, raw.Load(8));
    stream.Store(8, stream.Load(12));
    stream.InterlockedAdd(16, 123, old);
    stream.Store(20, width);
    stream.Store(24, count);
    stream.Store(28, old);
}
)";

struct Probe {
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    Com<ID3D11ComputeShader> shader;
    unsigned tests = 0, misses = 0;
    static constexpr UINT size = 1536, words = size/4;
    static constexpr UINT srcCount = 13, dstCount = 17;
    using Block = std::array<UINT, words>;
    std::array<Block,3> src{}, dst{};
    struct Pair {
        Com<ID3D11Buffer> in, out, readback;
        Com<ID3D11ShaderResourceView> srv;
        Com<ID3D11UnorderedAccessView> uav;
    };

    bool run(UINT first)
    {
        Pair b[3];
        ID3D11ShaderResourceView* srvs[3]{};
        ID3D11UnorderedAccessView* uavs[3]{};
        for (UINT i=0; i<3; ++i) {
            const bool raw = i==2, structured = i==1;
            const UINT begin = first*(raw ? 4 : 1), other = begin + (first ? raw ? 4 : 1 : 0);
            for (UINT n=0;n<words;++n) {
                src[i][n] = 10000 + n*19 + i;
                dst[i][n] = 20000 + n*17 + i;
            }
            D3D11_BUFFER_DESC d{size,D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE,0,0,0};
            if (raw) d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
            if (structured) {
                d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
                d.StructureByteStride = 12;
            }
            D3D11_SUBRESOURCE_DATA init{src[i].data(),0,0};
            if (!check(device->CreateBuffer(&d,&init,&b[i].in.ptr),"in")) return false;
            d.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
            init.pSysMem = dst[i].data();
            if (!check(device->CreateBuffer(&d,&init,&b[i].out.ptr),"out")) return false;
            d = {size,D3D11_USAGE_STAGING,0,D3D11_CPU_ACCESS_READ,0,0};
            if (!check(device->CreateBuffer(&d,nullptr,&b[i].readback.ptr),"readback")) return false;
            D3D11_SHADER_RESOURCE_VIEW_DESC s{};
            s.Format = raw ? DXGI_FORMAT_R32_TYPELESS : structured ? DXGI_FORMAT_UNKNOWN : DXGI_FORMAT_R32_UINT;
            s.ViewDimension = raw ? D3D11_SRV_DIMENSION_BUFFEREX : D3D11_SRV_DIMENSION_BUFFER;
            s.BufferEx.FirstElement = other;
            s.BufferEx.NumElements = srcCount;
            if (raw) s.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
            if (!check(device->CreateShaderResourceView(b[i].in.ptr,&s,&b[i].srv.ptr),"srv")) return false;
            D3D11_UNORDERED_ACCESS_VIEW_DESC u{};
            u.Format = s.Format;
            u.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            u.Buffer.FirstElement = begin;
            u.Buffer.NumElements = dstCount;
            if (raw) u.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
            if (!check(device->CreateUnorderedAccessView(b[i].out.ptr,&u,&b[i].uav.ptr),"uav")) return false;
            srvs[i] = b[i].srv.ptr;
            uavs[i] = b[i].uav.ptr;
            const UINT* r = src[i].data()+other*(structured ? 3 : 1);
            UINT* w = dst[i].data()+begin*(structured ? 3 : 1);
            if (structured) {
                for (UINT j=0;j<3;++j) {
                    w[3+j] = r[6+j];
                    w[6+j] = w[9+j];
                }
                w[15] = srcCount; w[16] = dstCount; w[17] = w[12]; w[12] += 123;
                w[18] = 12; w[19] = 12; w[20] = r[5];
            } else {
                w[1] = r[2]; w[2] = w[3]; w[7] = w[4]; w[4] += 123;
                w[5] = srcCount * (raw ? 4 : 1);
                w[6] = dstCount * (raw ? 4 : 1);
            }
        }
        context->CSSetShaderResources(0,3,srvs);
        context->CSSetUnorderedAccessViews(0,3,uavs,nullptr);
        context->Dispatch(1,1,1);
        ID3D11UnorderedAccessView* none[3]{};
        context->CSSetUnorderedAccessViews(0,3,none,nullptr);
        for (auto& pair : b) context->CopyResource(pair.readback.ptr,pair.out.ptr);
        for (UINT i=0;i<3;++i) {
            ++tests;
            D3D11_MAPPED_SUBRESOURCE m{};
            if (!check(context->Map(b[i].readback.ptr,0,D3D11_MAP_READ,0,&m),"map")) return false;
            const auto* result = static_cast<const UINT*>(m.pData);
            unsigned bad = 0;
            for (UINT n=0;n<words;++n) {
                if (result[n]==dst[i][n]) continue;
                if (!bad++) std::printf("%s first=%u", i==0 ? "typed" : i==1 ? "structure" : "raw", first);
                if (bad<=8) std::printf(" [%u]=%u/%u", n,result[n],dst[i][n]);
            }
            if (bad) { ++misses; std::printf(" errors=%u\n",bad); }
            context->Unmap(b[i].readback.ptr,0);
        }
        return true;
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
        for (UINT first : {0u,1u,3u,4u,7u,16u,63u,64u,0u}) if (!run(first)) return false;
        std::printf("D3D11 buffer offsets tests=%u misses=%u\n",tests,misses);
        return misses==0;
    }
};
}

int main(int argc,char** argv)
{
    Probe p;
    const bool warp = argc==2 && std::strcmp(argv[1],"warp")==0;
    const bool ok = p.exercise(warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE);
    std::puts(ok ? "D3D11_BUFFER_OFFSET_OK" : "D3D11_BUFFER_OFFSET_FAIL");
    return ok ? 0 : 1;
}
