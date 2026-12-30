// Compare the stream statistics, overflow predicate and actual output.
// Link d3d11 and d3dcompiler_47. Pass "warp" to use the software driver.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace {
template<typename T> struct Com {
    T* ptr = nullptr;
    ~Com() { if (ptr) ptr->Release(); }
    T* operator->() const { return ptr; }
};

bool check(HRESULT hr, const char* step)
{
    if (hr == S_OK) return true;
    std::printf("D3D11_STREAM_OUTPUT_FAIL %s HRESULT=%08lx\n", step, static_cast<unsigned long>(hr));
    return false;
}

template<typename T>
bool read(ID3D11DeviceContext* context, ID3D11Asynchronous* query, T& data)
{
    const auto start = GetTickCount();
    HRESULT hr = S_FALSE;
    while ((hr = context->GetData(query, &data, sizeof(data), 0)) == S_FALSE) {
        if (GetTickCount() - start >= 10000) break;
        Sleep(1);
    }
    return check(hr, "GetData");
}

constexpr UINT capacity = 8;
constexpr UINT stride = sizeof(float) * 4;

bool exercise(ID3D11Device* device, ID3D11DeviceContext* context, UINT first, UINT middle, UINT last, bool flush)
{
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = capacity * stride;
    desc.BindFlags = D3D11_BIND_STREAM_OUTPUT;
    Com<ID3D11Buffer> target, staging;
    if (!check(device->CreateBuffer(&desc, nullptr, &target.ptr), "stream buffer")) return false;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (!check(device->CreateBuffer(&desc, nullptr, &staging.ptr), "readback buffer")) return false;
    const D3D11_QUERY_DESC stats{D3D11_QUERY_SO_STATISTICS, 0}, overflow{D3D11_QUERY_SO_OVERFLOW_PREDICATE, 0};
    Com<ID3D11Query> outer, inner;
    Com<ID3D11Predicate> full;
    if (!check(device->CreateQuery(&stats, &outer.ptr), "statistics") ||
        !check(device->CreateQuery(&stats, &inner.ptr), "nested statistics") ||
        !check(device->CreatePredicate(&overflow, &full.ptr), "overflow predicate")) return false;

    const UINT offset = 0, count = first + middle + last;
    context->SOSetTargets(1, &target.ptr, &offset);
    context->Begin(outer.ptr);
    context->Begin(full.ptr);
    if (first) context->Draw(first, 0);
    context->Begin(inner.ptr);
    if (middle) context->Draw(middle, first);
    if (flush) context->Flush();
    if (last) context->Draw(last, first + middle);
    context->End(inner.ptr);
    context->End(full.ptr);
    context->End(outer.ptr);
    context->SOSetTargets(0, nullptr, nullptr);
    context->CopyResource(staging.ptr, target.ptr);

    D3D11_QUERY_DATA_SO_STATISTICS all{}, tail{};
    BOOL did_overflow = FALSE;
    if (!read(context, outer.ptr, all) || !read(context, full.ptr, did_overflow) || !read(context, inner.ptr, tail)) return false;
    const UINT expected = std::min(count, capacity);
    std::printf("draws=%u,%u,%u flush=%d total=%llu/%llu tail=%llu/%llu overflow=%d\n", first, middle, last,
                flush, all.NumPrimitivesWritten, all.PrimitivesStorageNeeded, tail.NumPrimitivesWritten,
                tail.PrimitivesStorageNeeded, did_overflow);
    bool ok = all.NumPrimitivesWritten == expected && all.PrimitivesStorageNeeded == count &&
              tail.NumPrimitivesWritten == expected - std::min(first, capacity) &&
              tail.PrimitivesStorageNeeded == middle + last && bool(did_overflow) == (count > capacity);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (!check(context->Map(staging.ptr, 0, D3D11_MAP_READ, 0, &mapped), "Map")) return false;
    const auto vertices = static_cast<const float*>(mapped.pData);
    for (UINT i = 0; i < expected; ++i) {
        // SV_VertexID starts at zero for each non-indexed D3D11 draw.
        // Only the stream output cursor carries over to the next draw.
        const UINT base = i < first ? 0 : i < first + middle ? first : first + middle;
        if (vertices[4 * i] != float(i - base + 1)) {
            std::printf("vertex %u captured %g\n", i, double(vertices[4 * i]));
            ok = false;
        }
    }
    context->Unmap(staging.ptr, 0);
    return ok;
}

// One long command buffer catches a stream query that consumes an adjacent
// result. The GS emits a data-dependent number of vertices to two buffers.
// The final queries overflow, so their required and written counts differ.
bool geometry_batch(ID3D11Device* device, ID3D11DeviceContext* context, UINT passes)
{
    constexpr char geometry[] = R"(
struct V { float4 p : SV_Position; };
struct O { float4 p : SV_Position; float4 c : COLOR; };
[maxvertexcount(2)]
void gs(point V input[1], inout PointStream<O> result) {
    O o;
    o.p = input[0].p;
    o.c = float4(o.p.x * 10 + 1, 0, 0, 0);
    result.Append(o);
    if (input[0].p.x < 1.5) {
        o.c.x += 1;
        result.Append(o);
    }
})";
    Com<ID3DBlob> geom;
    if (!check(D3DCompile(geometry, sizeof(geometry) - 1, nullptr, nullptr, nullptr, "gs", "gs_5_0", 0, 0, &geom.ptr, nullptr),
               "compile geometry shader")) return false;
    const D3D11_SO_DECLARATION_ENTRY entries[] = {{0, "SV_Position", 0, 0, 4, 0}, {0, "COLOR", 0, 0, 4, 1}};
    const UINT strides[] = {stride, stride};
    Com<ID3D11GeometryShader> so;
    if (!check(device->CreateGeometryShaderWithStreamOutput(geom->GetBufferPointer(), geom->GetBufferSize(), entries, 2, strides,
                        2, D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &so.ptr), "stream output")) return false;
    context->GSSetShader(so.ptr, nullptr, 0);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);

    constexpr UINT N = 32, per_query = 5, capacity = N * 4 + 3;
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = capacity * stride;
    desc.BindFlags = D3D11_BIND_STREAM_OUTPUT;
    Com<ID3D11Buffer> target[2], staging[2];
    for (auto& t : target) if (!check(device->CreateBuffer(&desc, nullptr, &t.ptr), "stream buffer")) return false;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    for (auto& t : staging) if (!check(device->CreateBuffer(&desc, nullptr, &t.ptr), "staging buffer")) return false;
    const D3D11_QUERY_DESC stats{D3D11_QUERY_SO_STATISTICS, 0}, stream0{D3D11_QUERY_SO_STATISTICS_STREAM0, 0},
        overflow{D3D11_QUERY_SO_OVERFLOW_PREDICATE, 0};
    Com<ID3D11Query> outer, inner[N];
    Com<ID3D11Predicate> full[N];
    if (!check(device->CreateQuery(&stats, &outer.ptr), "statistics")) return false;
    for (UINT i = 0; i < N; ++i) {
        if (!check(device->CreateQuery(&stream0, &inner[i].ptr), "nested statistics") ||
            !check(device->CreatePredicate(&overflow, &full[i].ptr), "overflow predicate")) return false;
    }

    UINT mismatch = 0, bad_data = 0;
    for (UINT run = 0; run < passes; ++run) {
        const UINT offsets[2]{};
        ID3D11Buffer* buffers[] = {target[0].ptr, target[1].ptr};
        context->SOSetTargets(2, buffers, offsets);
        context->Begin(outer.ptr);
        for (UINT i = 0; i < N; ++i) {
            context->Begin(inner[i].ptr);
            context->Begin(full[i].ptr);
            context->Draw(2, 0);
            context->Draw(1, 0);
            context->End(full[i].ptr);
            context->End(inner[i].ptr);
        }
        context->End(outer.ptr);
        context->SOSetTargets(0, nullptr, nullptr);
        for (int slot = 0; slot < 2; ++slot) context->CopyResource(staging[slot].ptr, target[slot].ptr);

        D3D11_QUERY_DATA_SO_STATISTICS all{};
        if (!read(context, outer.ptr, all)) return false;
        if ((all.NumPrimitivesWritten != capacity || all.PrimitivesStorageNeeded != N * per_query) && mismatch++ < 8)
            std::printf("run=%u outer=%llu/%llu expected=%u/%u\n", run,
                        all.NumPrimitivesWritten, all.PrimitivesStorageNeeded, capacity, N * per_query);
        for (UINT i = 0; i < N; ++i) {
            D3D11_QUERY_DATA_SO_STATISTICS part{};
            BOOL did_overflow = FALSE;
            if (!read(context, inner[i].ptr, part) || !read(context, full[i].ptr, did_overflow)) return false;
            const UINT written = std::min(capacity, (i + 1) * per_query) - std::min(capacity, i * per_query);
            if ((part.NumPrimitivesWritten != written || part.PrimitivesStorageNeeded != per_query ||
                 bool(did_overflow) != (written < per_query)) && mismatch++ < 8)
                std::printf("run=%u query=%u actual=%llu/%llu expected=%u/%u overflow=%d\n", run, i,
                            part.NumPrimitivesWritten, part.PrimitivesStorageNeeded, written, per_query, did_overflow);
        }
        for (int slot = 0; slot < 2; ++slot) {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (!check(context->Map(staging[slot].ptr, 0, D3D11_MAP_READ, 0, &mapped), "Map")) return false;
            const auto vertices = static_cast<const float*>(mapped.pData);
            const float expected[2][per_query] = {{1,1,2,1,1}, {11,12,21,11,12}};
            for (UINT i = 0; i < capacity; ++i) {
                if (vertices[4 * i] != expected[slot][i % per_query] && bad_data++ < 8)
                    std::printf("run=%u slot=%u vertex=%u actual=%g expected=%g\n", run, slot, i,
                                double(vertices[4 * i]), double(expected[slot][i % per_query]));
            }
            context->Unmap(staging[slot].ptr, 0);
        }
    }
    std::printf("queries=%u draws=%u stats_or_overflow_errors=%u bad_data=%u\n", N * passes, 2 * N * passes, mismatch, bad_data);
    return !mismatch && !bad_data;
}
} // namespace

int main(int argc, char** argv)
{
    const bool warp = argc == 2 && std::strcmp(argv[1], "warp") == 0;
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    if (!check(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                0, nullptr, 0, D3D11_SDK_VERSION, &device.ptr, nullptr, &context.ptr), "device")) return 1;
    constexpr char source[] = "float4 vs(uint i : SV_VertexID) : SV_Position { return float4(i + 1, 0, 0, 1); }";
    Com<ID3DBlob> code;
    if (!check(D3DCompile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, "vs", "vs_5_0", 0, 0, &code.ptr, nullptr),
               "compile vertex shader")) return 1;
    const D3D11_SO_DECLARATION_ENTRY entry{0, "SV_Position", 0, 0, 4, 0};
    Com<ID3D11VertexShader> vs;
    Com<ID3D11GeometryShader> so;
    if (!check(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vs.ptr), "VS") ||
        !check(device->CreateGeometryShaderWithStreamOutput(code->GetBufferPointer(), code->GetBufferSize(), &entry, 1, &stride,
                        1, D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &so.ptr), "stream output")) return 1;
    context->VSSetShader(vs.ptr, nullptr, 0);
    context->GSSetShader(so.ptr, nullptr, 0);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
    bool ok = exercise(device.ptr, context.ptr, 0, 0, 0, false);
    ok &= exercise(device.ptr, context.ptr, 0, 2, 1, false);
    ok &= exercise(device.ptr, context.ptr, 1, 3, 4, false);
    ok &= exercise(device.ptr, context.ptr, 2, 4, 5, false);
    ok &= exercise(device.ptr, context.ptr, 2, 1, 3, true);
    ok &= geometry_batch(device.ptr, context.ptr, warp ? 2 : 80);
    std::puts(ok ? "D3D11_STREAM_OUTPUT_OK" : "D3D11_STREAM_OUTPUT_FAIL");
    return ok ? 0 : 1;
}
