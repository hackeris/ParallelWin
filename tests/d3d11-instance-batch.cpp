// C++20, link d3d11 and d3dcompiler_47. Pass "warp" for a software reference.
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

bool check(HRESULT hr, const char* step) {
    if (hr == S_OK) return true;
    std::printf("%s HRESULT=%08lx\n", step, static_cast<unsigned long>(hr));
    return false;
}

constexpr char source[] = R"(
struct Input {
    uint full : A;
    float hold : B;
    uint pair : C;
    uint triple : D;
    uint payload : E;
    uint instance : SV_InstanceID;
    uint vertex : SV_VertexID;
};
uint4 vs(Input i) : DATA {
    uint packed = i.full | (uint(round(255*i.hold)) << 8) | (i.pair << 16) | (i.triple << 24);
    return uint4(packed, i.instance, i.vertex, i.payload);
}
cbuffer Params : register(b0) { uint4 a; uint4 b; };
RWBuffer<uint> args : register(u0);
[numthreads(1,1,1)]
void cs() {
    args[1] = a.x; args[2] = a.y; args[3] = a.z; args[4] = a.w; args[5] = b.x;
}
)";

using Vec = std::array<UINT,4>;
struct Box {
    Com<ID3D11Device> d;
    Com<ID3D11DeviceContext> c;
    Com<ID3D11Buffer> args, gpu, params, output, readback;
    Com<ID3D11UnorderedAccessView> uav;
    UINT tests = 0, misses = 0;
    static constexpr UINT indices[]{5,2,7};
    static constexpr UINT count = 5;
    using Result = std::array<Vec, 3*count>;
    enum Mode { Direct, Initial, Update, Copy, Compute };

    bool init(D3D_DRIVER_TYPE driver) {
        const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
        if (!check(D3D11CreateDevice(nullptr, driver, nullptr, 0, &level, 1, D3D11_SDK_VERSION,
                                    &d.ptr, nullptr, &c.ptr), "device")) return false;
        auto compile = [&](const char* name, const char* profile, Com<ID3DBlob>& out) {
            Com<ID3DBlob> log;
            auto hr = D3DCompile(source, sizeof(source)-1, nullptr, nullptr, nullptr, name, profile, 0, 0,
                                 &out.ptr, &log.ptr);
            if (log.ptr) std::puts(static_cast<const char*>(log->GetBufferPointer()));
            return check(hr,name);
        };
        Com<ID3DBlob> v, s;
        Com<ID3D11VertexShader> vs;
        Com<ID3D11ComputeShader> cs;
        if (!compile("vs","vs_5_0",v) || !compile("cs","cs_5_0",s) ||
            !check(d->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &vs.ptr), "VS") ||
            !check(d->CreateComputeShader(s->GetBufferPointer(), s->GetBufferSize(), nullptr, &cs.ptr), "CS")) return false;
        const D3D11_INPUT_ELEMENT_DESC inputs[]{
            {"A",0,DXGI_FORMAT_R32_UINT,0,0,D3D11_INPUT_PER_INSTANCE_DATA,1},
            {"B",0,DXGI_FORMAT_R8_UNORM,1,0,D3D11_INPUT_PER_INSTANCE_DATA,0},
            {"C",0,DXGI_FORMAT_R32_UINT,2,0,D3D11_INPUT_PER_INSTANCE_DATA,2},
            {"D",0,DXGI_FORMAT_R32_UINT,3,4,D3D11_INPUT_PER_INSTANCE_DATA,3},
            {"E",0,DXGI_FORMAT_R32_UINT,3,0,D3D11_INPUT_PER_INSTANCE_DATA,3},
        };
        Com<ID3D11InputLayout> layout;
        if (!check(d->CreateInputLayout(inputs,5,v->GetBufferPointer(),v->GetBufferSize(),&layout.ptr),"layout")) return false;
        const D3D11_SO_DECLARATION_ENTRY decl[]{ {0,"DATA",0,0,4,0} };
        const UINT stride = 16;
        Com<ID3D11GeometryShader> so;
        if (!check(d->CreateGeometryShaderWithStreamOutput(v->GetBufferPointer(),v->GetBufferSize(),decl,1,
                   &stride,1,D3D11_SO_NO_RASTERIZED_STREAM,nullptr,&so.ptr),"SO")) return false;

        UINT values[32]{}, wide[32][2]{};
        BYTE bytes[32]{};
        for (UINT i=0; i<32; ++i) {
            values[i] = i+1;
            bytes[i] = BYTE(i+33);
            wide[i][0] = i + 0x12340000;
            wide[i][1] = i + 65;
        }
        const UINT idx[]{0,0,indices[0],indices[1],indices[2]};
        auto immutable = [&](UINT size, UINT bind, const void* data, Com<ID3D11Buffer>& b) {
            const D3D11_BUFFER_DESC desc{size,D3D11_USAGE_IMMUTABLE,bind,0,0,0};
            const D3D11_SUBRESOURCE_DATA initial{data,0,0};
            return check(d->CreateBuffer(&desc,&initial,&b.ptr),"vertex/index");
        };
        Com<ID3D11Buffer> a,b,e,ib;
        if (!immutable(sizeof(values), D3D11_BIND_VERTEX_BUFFER, values, a) ||
            !immutable(sizeof(bytes), D3D11_BIND_VERTEX_BUFFER, bytes, b) ||
            !immutable(sizeof(wide), D3D11_BIND_VERTEX_BUFFER, wide, e) ||
            !immutable(sizeof(idx), D3D11_BIND_INDEX_BUFFER, idx, ib)) return false;
        ID3D11Buffer* buffers[]{a.ptr,b.ptr,a.ptr,e.ptr};
        const UINT strides[]{4,1,4,8}, offsets[]{4,3,8,16};
        c->IASetInputLayout(layout.ptr);
        c->IASetVertexBuffers(0,4,buffers,strides,offsets);
        c->IASetIndexBuffer(ib.ptr,DXGI_FORMAT_R32_UINT,0);
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
        c->VSSetShader(vs.ptr,nullptr,0);
        c->GSSetShader(so.ptr,nullptr,0);
        c->CSSetShader(cs.ptr,nullptr,0);

        D3D11_BUFFER_DESC bd{sizeof(Result),D3D11_USAGE_DEFAULT,D3D11_BIND_STREAM_OUTPUT,0,0,0};
        if (!check(d->CreateBuffer(&bd,nullptr,&output.ptr),"output")) return false;
        bd.Usage=D3D11_USAGE_STAGING; bd.BindFlags=0; bd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        if (!check(d->CreateBuffer(&bd,nullptr,&readback.ptr),"readback")) return false;
        bd={32,D3D11_USAGE_DEFAULT,D3D11_BIND_CONSTANT_BUFFER,0,0,0};
        if (!check(d->CreateBuffer(&bd,nullptr,&params.ptr),"params")) return false;
        bd.BindFlags=0; bd.MiscFlags=D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
        if (!check(d->CreateBuffer(&bd,nullptr,&args.ptr),"args")) return false;
        bd.BindFlags=D3D11_BIND_UNORDERED_ACCESS;
        if (!check(d->CreateBuffer(&bd,nullptr,&gpu.ptr),"GPU args")) return false;
        D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
        view.Format=DXGI_FORMAT_R32_UINT;
        view.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;
        view.Buffer.NumElements=8;
        return check(d->CreateUnorderedAccessView(gpu.ptr,&view,&uav.ptr),"GPU args view");
    }

    bool batch(bool indexed, bool updateCount, bool track) {
        ++tests;
        constexpr UINT n = 12;
        UINT words[128]{};
        const UINT offsets[]{1,8,15,24,33,40,47,56,65,72,79,88};
        std::array<Result, n> expected{};
        UINT at = 0;
        for (UINT j=0; j<n; ++j) {
            const UINT first = (j*5+3)%11;
            auto* v = words + offsets[j];
            const UINT instances = j == 5 ? 0u : count;
            v[0] = 3; v[1] = updateCount ? 0u : instances; v[2] = indexed?2:7+j;
            v[3] = indexed?UINT((j&1)?-2:3):first;
            v[4] = first;
            if (instances) {
                for (UINT i=0; i<count; ++i) for (UINT k=0;k<3;++k) {
                    const UINT a=2+first+i, b=36+first, c=3+first+i/2, d=67+first+i/3;
                    expected[at][3*i+k] = {a | (b<<8) | (c<<16) | (d<<24), i, indexed?indices[k]:k, 0x12340002u+first+i/3};
                }
                ++at;
            }
        }
        Com<ID3D11Buffer> cmd, source, counter, results, mapped;
        Com<ID3D11UnorderedAccessView> view;
        Com<ID3D11Query> stats;
        D3D11_BUFFER_DESC bd{sizeof(words),D3D11_USAGE_DEFAULT,0,0,D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS,0};
        const D3D11_SUBRESOURCE_DATA initial{words,0,0};
        if (!check(d->CreateBuffer(&bd,&initial,&source.ptr),"packets") || !check(d->CreateBuffer(&bd,nullptr,&cmd.ptr),"copy target")) return false;
        c->CopyResource(cmd.ptr,source.ptr);
        if (updateCount) {
            bd={64,D3D11_USAGE_DEFAULT,D3D11_BIND_UNORDERED_ACCESS,0,D3D11_RESOURCE_MISC_BUFFER_STRUCTURED,4};
            D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
            ud.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;
            ud.Buffer.NumElements=16;
            ud.Buffer.Flags=D3D11_BUFFER_UAV_FLAG_COUNTER;
            if (!check(d->CreateBuffer(&bd,nullptr,&counter.ptr),"counter") ||
                !check(d->CreateUnorderedAccessView(counter.ptr,&ud,&view.ptr),"counter view")) return false;
            const UINT value = count;
            c->CSSetUnorderedAccessViews(0,1,&view.ptr,&value);
            ID3D11UnorderedAccessView* clear = nullptr;
            c->CSSetUnorderedAccessViews(0,1,&clear,nullptr);
            for (UINT i=0;i<n;++i) if (i!=5) c->CopyStructureCount(cmd.ptr,(offsets[i]+1)*4,view.ptr);
        }
        const D3D11_QUERY_DESC q{D3D11_QUERY_PIPELINE_STATISTICS,0};
        if (track && !check(d->CreateQuery(&q,&stats.ptr),"statistics")) return false;
        const std::array<Result,n> clear{};
        const D3D11_SUBRESOURCE_DATA zeros{clear.data(),0,0};
        bd={sizeof(expected),D3D11_USAGE_DEFAULT,D3D11_BIND_STREAM_OUTPUT,0,0,0};
        if (!check(d->CreateBuffer(&bd,&zeros,&results.ptr),"batch output")) return false;
        bd.Usage=D3D11_USAGE_STAGING; bd.BindFlags=0; bd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        if (!check(d->CreateBuffer(&bd,nullptr,&mapped.ptr),"batch staging")) return false;
        const UINT zero=0;
        c->SOSetTargets(1,&results.ptr,&zero);
        if (track) c->Begin(stats.ptr);
        for (UINT at : offsets) {
            if (indexed) c->DrawIndexedInstancedIndirect(cmd.ptr,4*at);
            else c->DrawInstancedIndirect(cmd.ptr,4*at);
        }
        if (track) c->End(stats.ptr);
        c->SOSetTargets(0,nullptr,nullptr);
        c->CopyResource(mapped.ptr,results.ptr);
        c->Flush();
        D3D11_MAPPED_SUBRESOURCE m{};
        if (!check(c->Map(mapped.ptr,0,D3D11_MAP_READ,0,&m),"map")) return false;
        const auto* data=static_cast<const Result*>(m.pData);
        UINT errors=0;
        for (UINT j=0;j<n;++j) for(UINT k=0;k<3*count;++k) {
            const auto& a=data[j][k];
            const auto& e=expected[j][k];
            if (a!=e && !errors++)
                std::printf("idx=%u copy=%u stats=%u draw=%u output=%u got=%08x/%u/%u/%08x expected=%08x/%u/%u/%08x\n",
                    indexed,updateCount,track,j,k,a[0],a[1],a[2],a[3],e[0],e[1],e[2],e[3]);
        }
        c->Unmap(mapped.ptr,0);
        D3D11_QUERY_DATA_PIPELINE_STATISTICS counts{};
        if (track) {
            if (!check(c->GetData(stats.ptr,&counts,sizeof(counts),0),"get stats")) return false;
            if (counts.IAVertices!=3*count*(n-1)) ++errors;
        }
        std::printf("idx=%u copy=%u stats=%u IA=%llu errors=%u\n",indexed,updateCount,track,counts.IAVertices,errors);
        if (errors) ++misses;
        return true;
    }
    bool run(D3D_DRIVER_TYPE driver) {
        if (!init(driver)) return false;
        for (bool indexed : {false,true}) for (bool updateCount : {false,true}) for (bool track : {false,true})
            if (!batch(indexed,updateCount,track)) return false;
        std::printf("D3D11 instance tests=%u misses=%u\n",tests,misses);
        return !misses;
    }
};
}
int main(int argc, char** argv) {
    Box probe;
    const bool warp=argc==2 && !std::strcmp(argv[1],"warp");
    const bool ok=probe.run(warp?D3D_DRIVER_TYPE_WARP:D3D_DRIVER_TYPE_HARDWARE);
    std::puts(ok?"D3D11_INSTANCE_BATCH_OK":"D3D11_INSTANCE_BATCH_FAIL");
    return ok?0:1;
}
