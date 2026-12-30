// zig c++ -std=c++20 -target aarch64-windows-gnu -O2 -s d3d11-uav-buffer.cpp -o uav.exe -ld3d11
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <type_traits>
#include <vector>

namespace {
template<class T> struct Com {
    T* ptr = nullptr;
    ~Com() { if (ptr) ptr->Release(); }
    T* operator->() const { return ptr; }
};

bool check(HRESULT status, const char* name)
{
    if (SUCCEEDED(status)) return true;
    std::printf("%s HRESULT=%08lx\n",name,static_cast<unsigned long>(status));
    return false;
}

struct Probe {
    Com<ID3D11Device> d;
    Com<ID3D11DeviceContext> x;
    unsigned tests = 0, misses = 0;

    template<class Color, class Pixel>
    void run(const char* name, DXGI_FORMAT fmt, UINT first, UINT count, const Color& color, const Pixel& pixel)
    {
        ++tests;
        if (!clear(name,fmt,first,count,color,pixel)) ++misses;
    }

    template<class Color, class Pixel>
    bool clear(const char* name, DXGI_FORMAT fmt, UINT first, UINT count, const Color& color, const Pixel& pixel)
    {
        constexpr UINT texel = sizeof(Pixel);
        const UINT size = ((first+count+64)*texel + 47)/48*48;
        std::vector<BYTE> bytes(size,0xa5);
        D3D11_BUFFER_DESC desc{size,D3D11_USAGE_DEFAULT,D3D11_BIND_UNORDERED_ACCESS,0,0,0};
        const bool raw = fmt == DXGI_FORMAT_R32_TYPELESS;
        if (raw) desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        if (fmt == DXGI_FORMAT_UNKNOWN) {
            desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
            desc.StructureByteStride = texel;
        }
        const D3D11_SUBRESOURCE_DATA initial{bytes.data(),0,0};
        Com<ID3D11Buffer> buffer, readback;
        Com<ID3D11UnorderedAccessView> uav;
        if (!check(d->CreateBuffer(&desc,&initial,&buffer.ptr),name)) return false;
        D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
        view.Format = fmt;
        view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        view.Buffer.FirstElement = first;
        view.Buffer.NumElements = count;
        if (raw) view.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        if (!check(d->CreateUnorderedAccessView(buffer.ptr,&view,&uav.ptr),name)) return false;
        desc = {size,D3D11_USAGE_STAGING,0,D3D11_CPU_ACCESS_READ,0,0};
        if (!check(d->CreateBuffer(&desc,nullptr,&readback.ptr),name)) return false;
        if constexpr (std::is_same_v<typename Color::value_type, float>)
            x->ClearUnorderedAccessViewFloat(uav.ptr,color.data());
        else
            x->ClearUnorderedAccessViewUint(uav.ptr,color.data());
        x->CopyResource(readback.ptr,buffer.ptr);
        D3D11_MAPPED_SUBRESOURCE map{};
        if (!check(x->Map(readback.ptr,0,D3D11_MAP_READ,0,&map),name)) return false;
        for (UINT i = 0; i < count; ++i)
            std::memcpy(bytes.data()+(i+first)*texel,&pixel,texel);
        const auto* got = static_cast<const BYTE*>(map.pData);
        unsigned mismatches = 0, adjacent = 0;
        for (UINT i = 0; i < size; ++i) {
            if (bytes[i] == got[i]) continue;
            if (!mismatches++) std::printf("%s byte %u got %02x expected %02x",name,i,got[i],bytes[i]);
            if (i < first*texel || i >= (first+count)*texel) ++adjacent;
        }
        if (mismatches) std::printf(" mismatches=%u outside=%u\n",mismatches,adjacent);
        x->Unmap(readback.ptr,0);
        return !mismatches;
    }

    bool exercise(D3D_DRIVER_TYPE driver)
    {
        const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
        if (!check(D3D11CreateDevice(nullptr,driver,nullptr,0,&level,1,D3D11_SDK_VERSION,&d.ptr,nullptr,&x.ptr),"device"))
            return false;
        const std::array<UINT,4> u{0x89abcdefu,0x76543210u,0x01020304u,0xfedcba98u};
        const std::array<float,4> f{.25f,.75f,-.5f,1.f};
        run("raw",DXGI_FORMAT_R32_TYPELESS,4,7,u,u[0]);
        run("structured",DXGI_FORMAT_UNKNOWN,3,7,u,std::array<UINT,3>{u[0],u[0],u[0]});
        run("R32",DXGI_FORMAT_R32_UINT,3,7,u,u[0]);
        run("R32F",DXGI_FORMAT_R32_FLOAT,3,7,f,f[0]);
        run("R8",DXGI_FORMAT_R8_UINT,5,7,u,uint8_t(0xef));
        run("RG8",DXGI_FORMAT_R8G8_UINT,3,7,u,uint16_t(0x10ef));
        run("R16",DXGI_FORMAT_R16_UINT,3,7,u,uint16_t(0xcdef));
        run("RG16",DXGI_FORMAT_R16G16_UINT,3,7,u,0x3210cdefu);
        run("RGBA8",DXGI_FORMAT_R8G8B8A8_UINT,3,7,u,0x980410efu);
        run("RGBA8 reinterpret",DXGI_FORMAT_R8G8B8A8_UNORM,3,7,u,0x980410efu);
        run("RGBA16",DXGI_FORMAT_R16G16B16A16_UINT,3,7,u,std::array<uint16_t,4>{0xcdef,0x3210,0x0304,0xba98});
        run("R8 aligned",DXGI_FORMAT_R8_UINT,4,12,u,uint8_t(0xef));
        run("RG8 aligned",DXGI_FORMAT_R8G8_UINT,4,12,u,uint16_t(0x10ef));
        run("R16 aligned",DXGI_FORMAT_R16_UINT,4,12,u,uint16_t(0xcdef));
        run("R8 tail",DXGI_FORMAT_R8_UINT,4,1,u,uint8_t(0xef));
        run("R8 zero",DXGI_FORMAT_R8_UINT,5,1,std::array<UINT,4>{},uint8_t(0));
        run("RGBA32",DXGI_FORMAT_R32G32B32A32_UINT,3,4201,u,u);
        run("R8 UNORM",DXGI_FORMAT_R8_UNORM,7,7,f,uint8_t(64));
        run("RG8 UNORM",DXGI_FORMAT_R8G8_UNORM,3,7,f,uint16_t(0xbf40));
        run("RGBA8 UNORM",DXGI_FORMAT_R8G8B8A8_UNORM,3,7,f,0xff00bf40u);
        run("R16F",DXGI_FORMAT_R16_FLOAT,3,7,f,uint16_t(0x3400));
        run("R16F large",DXGI_FORMAT_R16_FLOAT,7,161803,f,uint16_t(0x3400));
        run("RG16F",DXGI_FORMAT_R16G16_FLOAT,3,7,f,0x3a003400u);
        run("RGBA16F",DXGI_FORMAT_R16G16B16A16_FLOAT,3,7,f,std::array<uint16_t,4>{0x3400,0x3a00,0xb800,0x3c00});
        run("RGBA32F",DXGI_FORMAT_R32G32B32A32_FLOAT,3,7,f,f);
        std::printf("typed and untyped buffer clears tests=%u misses=%u\n",tests,misses);
        return misses == 0;
    }
};
}

int main(int argc,char** argv)
{
    Probe p;
    const bool warp = argc==2 && std::strcmp(argv[1],"warp")==0;
    const bool ok = p.exercise(warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE);
    std::puts(ok ? "D3D11_UAV_BUFFER_OK" : "D3D11_UAV_BUFFER_FAIL");
    return ok ? 0 : 1;
}
