// High-numbered vertex locations stress hosts with only 16 native attributes.
// Build with zig c++ -std=c++20 -target aarch64-windows-gnu -O2 -s d3d11-instance-wide.cpp -ld3d11 -ld3dcompiler_47
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <array>
#include <cstdio>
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
struct Probe {
    static constexpr UINT n=32, vertices=3, copies=5, base=3, records=vertices*copies;
    using Row=std::array<UINT,4>;
    Com<ID3D11Device> d;
    Com<ID3D11DeviceContext> c;
    Com<ID3D11Buffer> output,readback,indirect,indices,vb;
    UINT tests=0,misses=0;
    UINT data[n][10]{};
    UINT index[3]{3,1,2};
    bool init(D3D_DRIVER_TYPE driver) {
        D3D_FEATURE_LEVEL level=D3D_FEATURE_LEVEL_11_0;
        if(!ok(D3D11CreateDevice(nullptr,driver,nullptr,0,&level,1,D3D11_SDK_VERSION,&d.ptr,nullptr,&c.ptr),"device"))return false;
        D3D11_BUFFER_DESC bd{2*records*sizeof(Row),D3D11_USAGE_DEFAULT,D3D11_BIND_STREAM_OUTPUT,0,0,0};
        if(!ok(d->CreateBuffer(&bd,nullptr,&output.ptr),"output"))return false;
        bd.Usage=D3D11_USAGE_STAGING;bd.BindFlags=0;bd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        if(!ok(d->CreateBuffer(&bd,nullptr,&readback.ptr),"readback"))return false;
        bd={sizeof(index),D3D11_USAGE_IMMUTABLE,D3D11_BIND_INDEX_BUFFER,0,0,0};
        D3D11_SUBRESOURCE_DATA initial{index,0,0};
        if(!ok(d->CreateBuffer(&bd,&initial,&indices.ptr),"index"))return false;
        for(UINT i=0;i<n;++i)for(UINT j=0;j<10;++j)data[i][j]=1+100*i+j;
        bd={sizeof(data),D3D11_USAGE_IMMUTABLE,D3D11_BIND_VERTEX_BUFFER,0,0,0};
        initial.pSysMem=data;
        if(!ok(d->CreateBuffer(&bd,&initial,&vb.ptr),"vb"))return false;
        bd={20,D3D11_USAGE_DEFAULT,0,0,D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS,0};
        const UINT args[]{vertices,copies,0,UINT(-1),base};
        initial.pSysMem=args;
        Com<ID3D11Buffer> src;
        if(!ok(d->CreateBuffer(&bd,&initial,&src.ptr),"upload")||!ok(d->CreateBuffer(&bd,nullptr,&indirect.ptr),"indirect"))return false;
        c->CopyResource(indirect.ptr,src.ptr);
        c->IASetIndexBuffer(indices.ptr,DXGI_FORMAT_R32_UINT,0);
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
        return true;
    }
    bool test(UINT inputs, UINT mode) {
        ++tests;
        char hlsl[8192]{};
        int pos=std::sprintf(hlsl,"struct V {\n");
        for(UINT i=0;i<inputs;++i)pos+=std::sprintf(hlsl+pos,"uint a%u : ATTR%u;\n",i,i);
        pos+=std::sprintf(hlsl+pos,"}; uint4 vs(V v) : DATA { uint4 o=0;\n");
        for(UINT i=0;i<inputs;++i)pos+=std::sprintf(hlsl+pos,"o[%u] += v.a%u * %uu;\n",i%4,i,i+1);
        pos+=std::sprintf(hlsl+pos,"return o;}\n");
        Com<ID3DBlob> code,log;
        HRESULT hr=D3DCompile(hlsl,pos,nullptr,nullptr,nullptr,"vs","vs_5_0",0,0,&code.ptr,&log.ptr);
        if(log.ptr)std::puts(static_cast<const char*>(log->GetBufferPointer()));
        if(!ok(hr,"compile VS"))return false;
        auto* b=code->GetBufferPointer();
        auto bytes=code->GetBufferSize();
        Com<ID3D11VertexShader> vs;
        Com<ID3D11GeometryShader> so;
        const D3D11_SO_DECLARATION_ENTRY decl{0,"DATA",0,0,4,0};
        const UINT size=16;
        if(!ok(d->CreateVertexShader(b,bytes,nullptr,&vs.ptr),"vs")||
           !ok(d->CreateGeometryShaderWithStreamOutput(b,bytes,&decl,1,&size,1,D3D11_SO_NO_RASTERIZED_STREAM,nullptr,&so.ptr),"so"))return false;
        D3D11_INPUT_ELEMENT_DESC desc[n]{};
        ID3D11Buffer* buffers[n]{};
        UINT strides[n]{},offsets[n]{};
        for(UINT i=0;i<inputs;++i) {
            const UINT slot=mode==0?0:mode==3?inputs-1-i:i;
            const bool instance=mode==2&&i%2;
            const UINT step=instance?((i/2)%3):0;
            desc[i]={"ATTR",i,DXGI_FORMAT_R32_UINT,slot,mode?0u:40*i,
                     instance?D3D11_INPUT_PER_INSTANCE_DATA:D3D11_INPUT_PER_VERTEX_DATA,step};
            buffers[slot]=(mode==4&&i>=16)?nullptr:vb.ptr;
            strides[slot]=4;
            offsets[slot]=mode?40*i:0;
        }
        if(mode==3)for(UINT i=0;i<inputs/2;++i)std::swap(desc[i],desc[inputs-i-1]);
        Com<ID3D11InputLayout> layout;
        if(!ok(d->CreateInputLayout(desc,inputs,b,bytes,&layout.ptr),"layout"))return false;
        c->IASetInputLayout(layout.ptr);
        c->IASetVertexBuffers(0,inputs,buffers,strides,offsets);
        c->VSSetShader(vs.ptr,nullptr,0);
        c->GSSetShader(so.ptr,nullptr,0);
        const UINT zero=0;
        c->SOSetTargets(1,&output.ptr,&zero);
        c->DrawIndexedInstanced(vertices,copies,0,-1,base);
        c->DrawIndexedInstancedIndirect(indirect.ptr,0);
        c->SOSetTargets(0,nullptr,nullptr);
        c->CopyResource(readback.ptr,output.ptr);
        c->Flush();
        D3D11_MAPPED_SUBRESOURCE m{};
        if(!ok(c->Map(readback.ptr,0,D3D11_MAP_READ,0,&m),"map"))return false;
        const auto* got=static_cast<const Row*>(m.pData);
        bool bad=false;
        for(UINT j=0;j<2*records;++j) {
            Row expected{};
            const UINT instance=(j%records)/vertices;
            const UINT vertex=index[j%vertices]-1;
            for(UINT i=0;i<inputs;++i) {
                if(mode==4&&i>=16)continue;
                const UINT step=(i/2)%3;
                const UINT at=mode==2&&i%2?base+(step?instance/step:0):vertex;
                expected[i%4]+=data[i][at]*(i+1);
            }
            if(expected!=got[j]&&!bad) {
                ++misses;bad=true;
                std::printf("inputs=%u mode=%u j=%u expected=%u/%u/%u/%u got=%u/%u/%u/%u\n",inputs,mode,j,
                    expected[0],expected[1],expected[2],expected[3],got[j][0],got[j][1],got[j][2],got[j][3]);
            }
        }
        c->Unmap(readback.ptr,0);
        return true;
    }
    bool run(D3D_DRIVER_TYPE driver) {
        if(!init(driver))return false;
        for(UINT count:{16u,17u,32u})for(UINT mode=0;mode<5;++mode)if(!test(count,mode))return false;
        std::printf("D3D11 wide inputs tests=%u misses=%u\n",tests,misses);
        return !misses;
    }
};
}
int main(int argc, char** argv) {
    Probe p;
    const bool ok=p.run(argc==2&&!std::strcmp(argv[1],"warp")?D3D_DRIVER_TYPE_WARP:D3D_DRIVER_TYPE_HARDWARE);
    std::puts(ok?"D3D11_WIDE_INPUT_OK":"D3D11_WIDE_INPUT_FAIL");
    return ok?0:1;
}
