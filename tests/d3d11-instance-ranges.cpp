#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>

#include <vector>
#include <cstdio>
#include <cstring>
namespace {
template<class T> struct Com {
    T* ptr=nullptr;
    ~Com(){if(ptr)ptr->Release();}
    T* operator->() const{return ptr;}
};
bool check(HRESULT hr,const char* name){
    if(hr==S_OK)return true;
    std::printf("%s HRESULT=%08lx\n",name,(unsigned long)hr);
    return false;
}
constexpr char source[]=R"(
uint2 vs(uint data : A, uint id : SV_InstanceID) : DATA { return uint2(data,id); }
)";
struct Test {
    Com<ID3D11Device> d;
    Com<ID3D11DeviceContext> c;
    Com<ID3DBlob> code;
    UINT tests=0,misses=0;

    bool init(D3D_DRIVER_TYPE driver){
        const D3D_FEATURE_LEVEL level=D3D_FEATURE_LEVEL_11_0;
        if(!check(D3D11CreateDevice(nullptr,driver,nullptr,0,&level,1,D3D11_SDK_VERSION,&d.ptr,nullptr,&c.ptr),"device"))return false;
        Com<ID3DBlob> log;
        auto hr=D3DCompile(source,sizeof(source)-1,nullptr,nullptr,nullptr,"vs","vs_5_0",0,0,&code.ptr,&log.ptr);
        if(log.ptr)std::puts(static_cast<const char*>(log->GetBufferPointer()));
        if(!check(hr,"compile"))return false;
        Com<ID3D11VertexShader> vs;
        Com<ID3D11GeometryShader> so;
        const UINT stride=8;
        const D3D11_SO_DECLARATION_ENTRY layout{0,"DATA",0,0,2,0};
        if(!check(d->CreateVertexShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&vs.ptr),"VS") ||
            !check(d->CreateGeometryShaderWithStreamOutput(code->GetBufferPointer(),code->GetBufferSize(),&layout,1,&stride,1,
                    D3D11_SO_NO_RASTERIZED_STREAM,nullptr,&so.ptr),"SO"))return false;
        c->VSSetShader(vs.ptr,nullptr,0);
        c->GSSetShader(so.ptr,nullptr,0);
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
        return true;
    }

    bool run(UINT step, UINT first, UINT instances, bool dynamic){
        ++tests;
        const UINT repeats=dynamic?6:1;
        const UINT capacity=(first+instances)*2+32;
        Com<ID3D11Buffer> input,out,rb;
        D3D11_BUFFER_DESC bd{capacity*4,dynamic?D3D11_USAGE_DYNAMIC:D3D11_USAGE_DEFAULT,
                             D3D11_BIND_VERTEX_BUFFER,dynamic?UINT(D3D11_CPU_ACCESS_WRITE):0,0,0};
        if(!check(d->CreateBuffer(&bd,nullptr,&input.ptr),"input"))return false;
        bd={8*repeats*instances,D3D11_USAGE_DEFAULT,D3D11_BIND_STREAM_OUTPUT,0,0,0};
        if(!check(d->CreateBuffer(&bd,nullptr,&out.ptr),"out"))return false;
        bd.Usage=D3D11_USAGE_STAGING;bd.BindFlags=0;bd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        if(!check(d->CreateBuffer(&bd,nullptr,&rb.ptr),"readback"))return false;

        D3D11_INPUT_ELEMENT_DESC element{"A",0,DXGI_FORMAT_R32_UINT,7,0,D3D11_INPUT_PER_INSTANCE_DATA,step};
        Com<ID3D11InputLayout> il;
        if(!check(d->CreateInputLayout(&element,1,code->GetBufferPointer(),code->GetBufferSize(),&il.ptr),"layout"))return false;
        c->IASetInputLayout(il.ptr);
        const UINT zero=0;
        c->SOSetTargets(1,&out.ptr,&zero);
        std::vector<UINT> stream(capacity),expected;
        for(UINT r=0;r<repeats;++r){
            const UINT offset=4*(1+(r/2)%2),stride=4*(1+(r/3)%2);
            for(UINT i=0;i<capacity;++i)stream[i]=i+1+r*100000;
            if(dynamic){
                D3D11_MAPPED_SUBRESOURCE m{};
                if(!check(c->Map(input.ptr,0,D3D11_MAP_WRITE_DISCARD,0,&m),"discard"))return false;
                std::memcpy(m.pData,stream.data(),4*capacity);
                c->Unmap(input.ptr,0);
            }else c->UpdateSubresource(input.ptr,0,nullptr,stream.data(),0,0);
            if (r==0 || r==2 || r==3 || r==4) c->IASetVertexBuffers(7,1,&input.ptr,&stride,&offset);
            c->DrawInstanced(1,instances,0,first);
            for(UINT i=0;i<instances;++i){
                const UINT index=first+(step?i/step:0);
                expected.push_back(stream[(offset+index*stride)/4]);
                expected.push_back(i);
            }
        }
        c->SOSetTargets(0,nullptr,nullptr);
        c->CopyResource(rb.ptr,out.ptr);
        c->Flush();
        D3D11_MAPPED_SUBRESOURCE m{};
        if(!check(c->Map(rb.ptr,0,D3D11_MAP_READ,0,&m),"readback"))return false;
        const auto* result=static_cast<const UINT*>(m.pData);
        UINT errors=0;
        for(UINT i=0;i<expected.size();++i)if (result[i]!=expected[i] && !errors++)
            std::printf("step=%u first=%u instances=%u dynamic=%d word=%u expected=%u got=%u\n",
                        step,first,instances,dynamic,i,expected[i],result[i]);
        c->Unmap(rb.ptr,0);
        if(errors)++misses;
        return true;
    }

    bool exercise(D3D_DRIVER_TYPE driver){
        if(!init(driver))return false;
        for(UINT step:{0u,2u,3u}){
            if(!run(step,5,7,true) || !run(step,1048577,6,false) || !run(step,2,65537,false))return false;
        }
        std::printf("D3D11 instance ranges tests=%u misses=%u\n",tests,misses);
        return misses==0;
    }
};
}
int main(int argc,char** argv){
    Test t;
    bool ok=t.exercise(argc==2&&!std::strcmp(argv[1],"warp")?D3D_DRIVER_TYPE_WARP:D3D_DRIVER_TYPE_HARDWARE);
    std::puts(ok?"D3D11_INSTANCE_RANGES_OK":"D3D11_INSTANCE_RANGES_FAIL");
    return ok?0:1;
}
