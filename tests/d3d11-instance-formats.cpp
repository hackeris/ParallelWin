#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <array>
#include <cstdio>
#include <cmath>
#include <cstring>
namespace {
template<class T> struct Com {
    T* ptr=nullptr;
    ~Com(){if(ptr)ptr->Release();}
    T* operator->()const{return ptr;}
};
bool ok(HRESULT r, const char* stage) {
    if(r==S_OK) return true;
    std::printf("%s HRESULT=%08lx\n",stage,(unsigned long)r);
    return false;
}
constexpr char hlsl[]=R"(
float4 vsf(float4 value: VALUE) : DATA { return value; }
uint4 vsu(uint4 value: VALUE) : DATA { return value; }
int4 vsi(int4 value: VALUE) : DATA { return value; }
)";
struct Format { DXGI_FORMAT format; UINT bytes, kind; const char* name; };
#define F(format,n,t) {DXGI_FORMAT_##format,n,t,#format}
constexpr Format formats[]{
    F(R32_FLOAT,4,0), F(R32G32_FLOAT,8,0), F(R32G32B32_FLOAT,12,0), F(R32G32B32A32_FLOAT,16,0),
    F(R16_FLOAT,2,0), F(R16G16_FLOAT,4,0), F(R16G16B16A16_FLOAT,8,0),
    F(R8_UNORM,1,0), F(R8G8_UNORM,2,0), F(R8G8B8A8_UNORM,4,0), F(R8_SNORM,1,0), F(R8G8_SNORM,2,0), F(R8G8B8A8_SNORM,4,0),
    F(R16_UNORM,2,0), F(R16G16_UNORM,4,0), F(R16G16B16A16_UNORM,8,0), F(R16_SNORM,2,0), F(R16G16_SNORM,4,0), F(R16G16B16A16_SNORM,8,0),
    F(R10G10B10A2_UNORM,4,0), F(B8G8R8A8_UNORM,4,0), F(B8G8R8X8_UNORM,4,0), F(R11G11B10_FLOAT,4,0),
    F(R8_UINT,1,1), F(R8G8_UINT,2,1), F(R8G8B8A8_UINT,4,1), F(R16_UINT,2,1), F(R16G16_UINT,4,1),
    F(R16G16B16A16_UINT,8,1), F(R32_UINT,4,1), F(R32G32_UINT,8,1), F(R32G32B32_UINT,12,1),F(R32G32B32A32_UINT,16,1),
    F(R10G10B10A2_UINT,4,1), F(R8_SINT,1,2), F(R8G8_SINT,2,2), F(R8G8B8A8_SINT,4,2),
    F(R16_SINT,2,2), F(R16G16_SINT,4,2), F(R16G16B16A16_SINT,8,2),
    F(R32_SINT,4,2), F(R32G32_SINT,8,2), F(R32G32B32_SINT,12,2), F(R32G32B32A32_SINT,16,2),
};
#undef F
struct Probe {
    using Element=std::array<UINT,4>;
    static constexpr UINT count=6;
    using Results=std::array<Element,count>;
    Com<ID3D11Device> d;
    Com<ID3D11DeviceContext> c;
    Com<ID3DBlob> code[3];
    Com<ID3D11VertexShader> vs[3];
    Com<ID3D11GeometryShader> so[3];
    Com<ID3D11Buffer> indirect,output,rb;
    UINT tests=0,misses=0;
    bool init(D3D_DRIVER_TYPE driver) {
        D3D_FEATURE_LEVEL level=D3D_FEATURE_LEVEL_11_0;
        if(!ok(D3D11CreateDevice(nullptr,driver,nullptr,0,&level,1,D3D11_SDK_VERSION,&d.ptr,nullptr,&c.ptr),"device")) return false;
        const char* names[]{"vsf","vsu","vsi"};
        for(UINT i=0;i<3;++i) {
            Com<ID3DBlob> log;
            auto hr=D3DCompile(hlsl,sizeof(hlsl)-1,nullptr,nullptr,nullptr,names[i],"vs_5_0",0,0,&code[i].ptr,&log.ptr);
            if(log.ptr) std::puts(static_cast<const char*>(log->GetBufferPointer()));
            if(!ok(hr,names[i])) return false;
            const UINT size=16;
            const D3D11_SO_DECLARATION_ENTRY decl{0,"DATA",0,0,4,0};
            const auto* b=code[i]->GetBufferPointer();
            auto bytes=code[i]->GetBufferSize();
            if(!ok(d->CreateVertexShader(b,bytes,nullptr,&vs[i].ptr),"vs") ||
               !ok(d->CreateGeometryShaderWithStreamOutput(b,bytes,&decl,1,&size,1,D3D11_SO_NO_RASTERIZED_STREAM,nullptr,&so[i].ptr),"so")) return false;
        }
        D3D11_BUFFER_DESC bd{16,D3D11_USAGE_DEFAULT,0,0,D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS,0};
        const UINT args[]{1,count,0,3};
        D3D11_SUBRESOURCE_DATA initial{args,0,0};
        Com<ID3D11Buffer> upload;
        if(!ok(d->CreateBuffer(&bd,&initial,&upload.ptr),"upload") || !ok(d->CreateBuffer(&bd,nullptr,&indirect.ptr),"indirect")) return false;
        c->CopyResource(indirect.ptr,upload.ptr);
        bd={3*sizeof(Results),D3D11_USAGE_DEFAULT,D3D11_BIND_STREAM_OUTPUT,0,0,0};
        if(!ok(d->CreateBuffer(&bd,nullptr,&output.ptr),"output"))return false;
        bd.Usage=D3D11_USAGE_STAGING;bd.BindFlags=0;bd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        if(!ok(d->CreateBuffer(&bd,nullptr,&rb.ptr),"staging"))return false;
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
        return true;
    }
    bool test(const Format& fmt, UINT step) {
        UINT flags=0;
        if (FAILED(d->CheckFormatSupport(fmt.format,&flags)) || !(flags&D3D11_FORMAT_SUPPORT_IA_VERTEX_BUFFER)) {
            std::printf("skip %s\n",fmt.name);
            return true;
        }
        ++tests;
        D3D11_INPUT_ELEMENT_DESC input{"VALUE",0,fmt.format,0,0,D3D11_INPUT_PER_INSTANCE_DATA,step};
        Com<ID3D11InputLayout> layout, referenceLayout;
        if(!ok(d->CreateInputLayout(&input,1,code[fmt.kind]->GetBufferPointer(),code[fmt.kind]->GetBufferSize(),&layout.ptr),fmt.name))return false;
        input.InstanceDataStepRate=1;
        if(!ok(d->CreateInputLayout(&input,1,code[fmt.kind]->GetBufferPointer(),code[fmt.kind]->GetBufferSize(),&referenceLayout.ptr),"native fetch"))return false;
        UINT bits[64]{};
        for (UINT i=0; i<64; ++i) bits[i]=0x3c00bc00u+0x00080103u*i;
        if(fmt.format==DXGI_FORMAT_R11G11B10_FLOAT) for (UINT i=0;i<64;++i) bits[i]=0x781e03c0u+i;
        D3D11_BUFFER_DESC bd{sizeof(bits),D3D11_USAGE_IMMUTABLE,D3D11_BIND_VERTEX_BUFFER,0,0,0};
        const D3D11_SUBRESOURCE_DATA data{bits,0,0};
        Com<ID3D11Buffer> vb;
        if(!ok(d->CreateBuffer(&bd,&data,&vb.ptr),"vb"))return false;
        const UINT offset=fmt.bytes;
        // Both stepped draws may use the same shader implementation.
        // Build an independent reference with the native unit divisor.
        unsigned char linear[sizeof(bits)]{};
        for (UINT i=0; i<count; ++i)
            std::memcpy(linear+i*fmt.bytes, reinterpret_cast<const unsigned char*>(bits)+offset+(3+(step?i/step:0))*fmt.bytes, fmt.bytes);
        const D3D11_SUBRESOURCE_DATA expanded{linear,0,0};
        Com<ID3D11Buffer> reference;
        if(!ok(d->CreateBuffer(&bd,&expanded,&reference.ptr),"reference"))return false;
        c->VSSetShader(vs[fmt.kind].ptr,nullptr,0);
        c->GSSetShader(so[fmt.kind].ptr,nullptr,0);
        const UINT zero=0;
        c->SOSetTargets(1,&output.ptr,&zero);
        c->IASetInputLayout(referenceLayout.ptr);
        c->IASetVertexBuffers(0,1,&reference.ptr,&fmt.bytes,&zero);
        c->DrawInstanced(1,count,0,0);
        c->IASetInputLayout(layout.ptr);
        c->IASetVertexBuffers(0,1,&vb.ptr,&fmt.bytes,&offset);
        c->DrawInstanced(1,count,0,3);
        c->DrawInstancedIndirect(indirect.ptr,0);
        c->SOSetTargets(0,nullptr,nullptr);
        c->CopyResource(rb.ptr,output.ptr);
        c->Flush();
        D3D11_MAPPED_SUBRESOURCE m{};
        if(!ok(c->Map(rb.ptr,0,D3D11_MAP_READ,0,&m),"map"))return false;
        auto* v=static_cast<const Results*>(m.pData);
        UINT bad=0;
        for(UINT path : {1u,2u}) for(UINT j=0;j<count;++j) for(UINT i=0;i<4;++i) {
            UINT a=v[0][j][i], b=v[path][j][i];
            if (fmt.format==DXGI_FORMAT_B8G8R8X8_UNORM && i==3) {
                if ((a!=0x3f800000 || b!=0x3f800000) && !bad++)
                    std::printf("BGRX alpha path=%u step=%u inst=%u native=%08x got=%08x\n",path,step,j,a,b);
                continue;
            }
            if(a==b) continue;
            if(!fmt.kind) {
                float x,y;
                std::memcpy(&x,&a,4); std::memcpy(&y,&b,4);
                if(std::fabs(x-y)<1e-5f || (std::isnan(x)&&std::isnan(y))) continue;
            }
            if(!bad++) std::printf("format=%s path=%u step=%u inst=%u component=%u reference=%08x got=%08x\n",fmt.name,path,step,j,i,a,b);
        }
        if(bad)++misses;
        c->Unmap(rb.ptr,0);
        return true;
    }
    bool run(D3D_DRIVER_TYPE driver) {
        if(!init(driver))return false;
        for(auto& fmt:formats)for(UINT step:{0u,2u})if(!test(fmt,step))return false;
        std::printf("D3D11 instance formats tests=%u misses=%u\n",tests,misses);
        return misses==0&&tests>=30;
    }
};
}
int main(int argc,char** argv) {
    Probe p;
    bool success=p.run(argc==2 && !std::strcmp(argv[1],"warp")?D3D_DRIVER_TYPE_WARP:D3D_DRIVER_TYPE_HARDWARE);
    std::puts(success?"D3D11_INSTANCE_FORMAT_OK":"D3D11_INSTANCE_FORMAT_FAIL");
    return success?0:1;
}
