// Exercise real pipeline statistics, overlapping boundaries and in-flight results.
// Link d3d11 and d3dcompiler_47. Pass "warp" to use the software driver.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace {
template <typename T> struct Com {
    T* ptr = nullptr;
    ~Com() {
        if (ptr)
            ptr->Release();
    }
    T* operator->() const { return ptr; }
};

bool check(HRESULT hr, const char* step) {
    if (hr == S_OK)
        return true;
    std::printf("D3D11_PIPELINE_STATS_FAIL %s HRESULT=%08lx\n", step, static_cast<unsigned long>(hr));
    return false;
}

template <typename T> bool read(ID3D11DeviceContext* context, ID3D11Asynchronous* query, T& data) {
    const auto start = GetTickCount();
    HRESULT hr = S_FALSE;
    while ((hr = context->GetData(query, &data, sizeof(data), 0)) == S_FALSE) {
        if (GetTickCount() - start >= 10000)
            break;
        Sleep(1);
    }
    return check(hr, "GetData");
}

using Stats = D3D11_QUERY_DATA_PIPELINE_STATISTICS;
void report(const char* name, const Stats& x) {
    std::printf("%s IA=%llu,%llu VS=%llu GS=%llu,%llu clip=%llu,%llu PS=%llu HS=%llu DS=%llu CS=%llu\n", name,
                x.IAVertices, x.IAPrimitives, x.VSInvocations, x.GSInvocations, x.GSPrimitives, x.CInvocations,
                x.CPrimitives, x.PSInvocations, x.HSInvocations, x.DSInvocations, x.CSInvocations);
}

bool run(ID3D11Device* d, ID3D11DeviceContext* c, bool warp) {
    constexpr char source[] = R"(
    float4 vs(uint i:SV_VertexID):SV_Position {
        float2 p = i%3 == 0 ? float2(-0.75,-0.75) : i%3 == 1 ? float2(0,0.75) : float2(0.75,-0.75);
        return float4(p + float2(i/3 * 4.0,0),0.5,1);
    }
    struct Vertex { float4 p: SV_Position; };
    [maxvertexcount(6)]
    void gs(triangle Vertex verts[3], inout TriangleStream<Vertex> outputStream) {
        [unroll] for(uint i=0;i<2;i++){
            [unroll] for(uint j=0;j<3;j++) outputStream.Append(verts[j]);
            outputStream.RestartStrip();
        }
    }
    float4 ps():SV_Target {return float4(0,1,0,1);}
    [numthreads(4,2,2)] void cs(uint3 i : SV_DispatchThreadID) {}
    )";
    auto compile = [&](const char* entry, const char* profile, Com<ID3DBlob>& code) {
        Com<ID3DBlob> err;
        auto hr = D3DCompile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, entry, profile, 0, 0,
                             &code.ptr, &err.ptr);
        if (FAILED(hr) && err.ptr)
            std::printf("%s\n", static_cast<const char*>(err->GetBufferPointer()));
        return check(hr, entry);
    };
    Com<ID3DBlob> vc, pc, cc;
    Com<ID3D11VertexShader> vs;
    Com<ID3D11PixelShader> ps;
    Com<ID3D11ComputeShader> cs;
    if (!compile("vs", "vs_5_0", vc) || !compile("ps", "ps_5_0", pc) || !compile("cs", "cs_5_0", cc) ||
        !check(d->CreateVertexShader(vc->GetBufferPointer(), vc->GetBufferSize(), nullptr, &vs.ptr), "VS") ||
        !check(d->CreatePixelShader(pc->GetBufferPointer(), pc->GetBufferSize(), nullptr, &ps.ptr), "PS") ||
        !check(d->CreateComputeShader(cc->GetBufferPointer(), cc->GetBufferSize(), nullptr, &cs.ptr), "CS"))
        return false;
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = desc.Height = 64;
    desc.ArraySize = desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    Com<ID3D11Texture2D> tex;
    Com<ID3D11RenderTargetView> rtv;
    if (!check(d->CreateTexture2D(&desc, nullptr, &tex.ptr), "target") ||
        !check(d->CreateRenderTargetView(tex.ptr, nullptr, &rtv.ptr), "RTV"))
        return false;
    c->OMSetRenderTargets(1, &rtv.ptr, nullptr);
    const D3D11_VIEWPORT vp = {0, 0, 64, 64, 0, 1};
    c->RSSetViewports(1, &vp);
    D3D11_RASTERIZER_DESC raster = {};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    Com<ID3D11RasterizerState> rs;
    if (!check(d->CreateRasterizerState(&raster, &rs.ptr), "rasterizer"))
        return false;
    c->RSSetState(rs.ptr);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(vs.ptr, nullptr, 0);
    c->PSSetShader(ps.ptr, nullptr, 0);
    c->CSSetShader(cs.ptr, nullptr, 0);
    Com<ID3D11Query> outer, inner, compute, clipped, occ, empty;
    D3D11_QUERY_DESC qd = {D3D11_QUERY_PIPELINE_STATISTICS, 0};
    for (auto q : {&outer, &inner, &compute, &clipped, &empty})
        if (!check(d->CreateQuery(&qd, &q->ptr), "stats"))
            return false;
    qd.Query = D3D11_QUERY_OCCLUSION;
    if (!check(d->CreateQuery(&qd, &occ.ptr), "occlusion"))
        return false;
    c->Draw(3, 0);
    c->Begin(outer.ptr);
    c->DrawInstanced(3, 2, 0, 0);
    c->Flush();
    c->Begin(inner.ptr);
    c->Begin(occ.ptr);
    c->Draw(3, 0);
    c->End(occ.ptr);
    c->End(inner.ptr);
    c->Begin(compute.ptr);
    c->Dispatch(2, 3, 5);
    c->End(compute.ptr);
    c->End(outer.ptr);
    c->Begin(clipped.ptr);
    c->Draw(6, 0);
    c->End(clipped.ptr);
    c->Begin(empty.ptr);
    c->End(empty.ptr);
    c->Draw(3, 0);
    c->Flush();
    Stats x{}, y{}, z{}, t{}, e{}, none{};
    UINT64 samples = 0;
    if (!read(c, outer.ptr, x) || !read(c, inner.ptr, y) || !read(c, compute.ptr, z) || !read(c, clipped.ptr, t) ||
        !read(c, empty.ptr, e) || !read(c, occ.ptr, samples))
        return false;
    report("outer", x);
    report("inner", y);
    report("compute", z);
    report("clipped", t);
    report("empty", e);
    std::printf("occlusion=%llu\n", samples);
    Com<ID3DBlob> gc;
    Com<ID3D11GeometryShader> gs;
    if (!compile("gs", "gs_5_0", gc) ||
        !check(d->CreateGeometryShader(gc->GetBufferPointer(), gc->GetBufferSize(), nullptr, &gs.ptr), "GS"))
        return false;
    auto make_buffer = [&](Com<ID3D11Buffer>& buffer, const void* data, UINT size, bool args) {
        D3D11_BUFFER_DESC bd = {};
        bd.ByteWidth = size;
        bd.BindFlags = args ? 0 : D3D11_BIND_INDEX_BUFFER;
        bd.MiscFlags = args ? D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS : 0;
        D3D11_SUBRESOURCE_DATA init = {data};
        return check(d->CreateBuffer(&bd, &init, &buffer.ptr), "create buffer");
    };
    const UINT indirect[] = {77, 3, 2, 0, 0, 7, 1, 1, 0, 0, 3, 2, 1};
    const UINT16 indices16[] = {88, 99, 0, 1, 2, 0xffff, 0, 1, 2};
    const UINT indices32[] = {88, 99, 0, 1, 2, 0xffffffff, 0, 1, 2};
    Com<ID3D11Buffer> args, ib16, ib32;
    if (!make_buffer(args, indirect, sizeof(indirect), true) ||
        !make_buffer(ib16, indices16, sizeof(indices16), false) ||
        !make_buffer(ib32, indices32, sizeof(indices32), false))
        return false;
    c->Begin(inner.ptr);
    c->DrawInstancedIndirect(args.ptr, 4);
    c->DispatchIndirect(args.ptr, 40);
    c->End(inner.ptr);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    c->IASetIndexBuffer(ib16.ptr, DXGI_FORMAT_R16_UINT, 2);
    c->Begin(outer.ptr);
    c->DrawIndexedInstanced(7, 2, 1, 0, 0);
    c->End(outer.ptr);
    c->IASetIndexBuffer(ib32.ptr, DXGI_FORMAT_R32_UINT, 4);
    c->Begin(clipped.ptr);
    c->DrawIndexedInstancedIndirect(args.ptr, 20);
    c->End(clipped.ptr);
    c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->GSSetShader(gs.ptr, nullptr, 0);
    c->Begin(compute.ptr);
    c->Draw(6, 0);
    c->End(compute.ptr);
    c->GSSetShader(nullptr, nullptr, 0);
    c->Flush();
    Stats a{}, b{}, g{}, h{};
    if (!read(c, inner.ptr, a) || !read(c, outer.ptr, b) || !read(c, clipped.ptr, g) || !read(c, compute.ptr, h))
        return false;
    report("indirect", a);
    report("short-strip", b);
    report("long-strip-indirect", g);
    report("geometry", h);
    if (a.IAVertices != 6 || a.IAPrimitives != 2 || a.CSInvocations != 96 ||
        a.PSInvocations != y.PSInvocations * 2 || b.IAVertices != 14 || b.IAPrimitives != 4 ||
        b.CInvocations != 4 || b.CPrimitives != 4 || b.PSInvocations != y.PSInvocations * 4 || g.IAVertices != 7 ||
        g.IAPrimitives != 2 || g.CInvocations != 2 || g.CPrimitives != 2 ||
        g.PSInvocations != y.PSInvocations * 2 || h.GSInvocations != 2 || h.GSPrimitives != 4 ||
        h.CInvocations != 4 || h.CPrimitives != 2 || h.PSInvocations != y.PSInvocations * 2)
        return false;
    // While one context owns an open query, real work on another
    // device in this process must not contribute to it.
    Com<ID3D11Device> second;
    Com<ID3D11DeviceContext> other;
    Com<ID3D11ComputeShader> otherCs;
    Com<ID3D11Query> otherQuery;
    qd.Query = D3D11_QUERY_PIPELINE_STATISTICS;
    if (!check(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                 nullptr, 0, D3D11_SDK_VERSION, &second.ptr, nullptr, &other.ptr),
               "second device") ||
        !check(second->CreateComputeShader(cc->GetBufferPointer(), cc->GetBufferSize(), nullptr, &otherCs.ptr),
               "second CS") ||
        !check(second->CreateQuery(&qd, &otherQuery.ptr), "second stats"))
        return false;
    other->CSSetShader(otherCs.ptr, nullptr, 0);
    c->Begin(outer.ptr);
    c->Dispatch(3, 1, 2);
    c->Flush();
    other->Begin(otherQuery.ptr);
    other->Dispatch(5, 3, 2);
    other->Flush();
    // Cross the renderer's per-submission budget without an explicit Flush.
    for (int i = 0; i < 18; i++)
        c->DrawInstancedIndirect(args.ptr, 4);
    c->End(outer.ptr);
    c->Flush();
    other->Dispatch(1, 1, 2);
    other->End(otherQuery.ptr);
    other->Flush();
    Stats first{}, secondResult{};
    if (!read(c, outer.ptr, first) || !read(other.ptr, otherQuery.ptr, secondResult))
        return false;
    report("device1", first);
    report("device2", secondResult);
    if (first.CSInvocations != 96 || first.CInvocations != 36 || first.CPrimitives != 36 ||
        first.PSInvocations != y.PSInvocations * 36 || secondResult.CSInvocations != 512 ||
        secondResult.IAVertices || secondResult.PSInvocations)
        return false;
    return x.IAVertices == 9 && x.IAPrimitives == 3 && x.VSInvocations >= 9 && x.PSInvocations >= 3 * samples &&
           x.CInvocations == 3 && x.CPrimitives == 3 && x.CSInvocations == 480 && y.IAVertices == 3 &&
           y.IAPrimitives == 1 && y.VSInvocations >= 3 && y.PSInvocations >= samples && !y.CSInvocations &&
           z.CSInvocations == 480 && !z.IAVertices && !z.PSInvocations && t.IAVertices == 6 &&
           t.CInvocations == 2 && t.CPrimitives == 1 && t.PSInvocations == y.PSInvocations && samples > 0 &&
           !std::memcmp(&e, &none, sizeof e);
}
} // namespace

int main(int argc, char** argv) {
    const bool warp = argc > 1 && !std::strcmp(argv[1], "warp");
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    if (!check(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                 nullptr, 0, D3D11_SDK_VERSION, &device.ptr, nullptr, &context.ptr),
               "device"))
        return 2;
    bool ok = run(device.ptr, context.ptr, warp);
    std::puts(ok ? "D3D11_PIPELINE_STATS_OK" : "D3D11_PIPELINE_STATS_FAIL");
    return !ok;
}
