// Reuse the upstream DXBC and its embedded root signature. The heap starts
// with five unused slots, followed by a CBV and an unbounded Texture2D table.
// Only t0[0] and t0[6] are initialized. This is a bridge regression test:
// invalid draws must fail validation before reaching a native GPU command.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <d3d12.h>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include "nuklear_d3d12_vertex_shader.h"
#include "nuklear_d3d12_pixel_shader.h"

#define CHECK(expr)                                                                                            \
    do {                                                                                                       \
        HRESULT hr = (expr);                                                                                   \
        if (FAILED(hr)) {                                                                                      \
            std::printf("FAIL line=%d hr=%08lx %s\n", __LINE__, hr, #expr);                                    \
            return 1;                                                                                          \
        }                                                                                                      \
    } while (0)

namespace {
template <class T> struct Com {
    T *ptr = nullptr;
    T *operator->() const { return ptr; }
    ~Com() {
        if (ptr)
            ptr->Release();
    }
};
void transition(ID3D12GraphicsCommandList *list, ID3D12Resource *resource, D3D12_RESOURCE_STATES before,
                D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    list->ResourceBarrier(1, &barrier);
}
D3D12_TEXTURE_COPY_LOCATION footprint(ID3D12Resource *buffer, UINT64 offset, UINT w, UINT h) {
    D3D12_TEXTURE_COPY_LOCATION loc{};
    loc.pResource = buffer;
    loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    loc.PlacedFootprint = {offset, {DXGI_FORMAT_R8G8B8A8_UNORM, w, h, 1, 256}};
    return loc;
}
struct Vertex {
    float x, y, z, w, u, v;
    uint32_t rgba;
};
} // namespace

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (!GetProcAddress(GetModuleHandleW(L"d3d12.dll"), "ParallelWinD3D12ObjectV1"))
        return 2;
    constexpr UINT w = 16, h = 8, base = 5, last = 6;
    constexpr DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
    Com<ID3D12Device> dev;
    Com<ID3D12CommandQueue> queue;
    Com<ID3D12CommandAllocator> allocator;
    Com<ID3D12GraphicsCommandList> list;
    Com<ID3D12Fence> fence;
    Com<ID3D12RootSignature> root;
    Com<ID3D12PipelineState> pso;
    Com<ID3D12Resource> upload, read, images[2], target;
    Com<ID3D12DescriptorHeap> heap, rtv;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev.ptr)));
    D3D12_COMMAND_QUEUE_DESC q{};
    CHECK(dev->CreateCommandQueue(&q, IID_PPV_ARGS(&queue.ptr)));
    CHECK(dev->CreateCommandAllocator(q.Type, IID_PPV_ARGS(&allocator.ptr)));
    CHECK(dev->CreateCommandList(0, q.Type, allocator.ptr, nullptr, IID_PPV_ARGS(&list.ptr)));
    CHECK(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence.ptr)));
    CHECK(dev->CreateRootSignature(0, nk_d3d12_vertex_shader, sizeof(nk_d3d12_vertex_shader),
                                   IID_PPV_ARGS(&root.ptr)));
    D3D12_INPUT_ELEMENT_DESC layout[] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT},
                                         {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 16},
                                         {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 24}};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline{};
    pipeline.pRootSignature = root.ptr;
    pipeline.VS = {nk_d3d12_vertex_shader, sizeof(nk_d3d12_vertex_shader)};
    pipeline.PS = {nk_d3d12_pixel_shader, sizeof(nk_d3d12_pixel_shader)};
    pipeline.InputLayout = {layout, 3};
    pipeline.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pipeline.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pipeline.RasterizerState.DepthClipEnable = TRUE;
    pipeline.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pipeline.SampleMask = ~0u;
    pipeline.SampleDesc.Count = pipeline.NumRenderTargets = 1;
    pipeline.RTVFormats[0] = format;
    pipeline.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    CHECK(dev->CreateGraphicsPipelineState(&pipeline, IID_PPV_ARGS(&pso.ptr)));
    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, base + last + 2,
                                  D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    CHECK(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap.ptr)));
    auto cpu = heap->GetCPUDescriptorHandleForHeapStart();
    auto gpu = heap->GetGPUDescriptorHandleForHeapStart();
    UINT step = dev->GetDescriptorHandleIncrementSize(hd.Type);
    cpu.ptr += base * step;
    gpu.ptr += base * step;
    hd = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1};
    CHECK(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtv.ptr)));
    auto color = rtv->GetCPUDescriptorHandleForHeapStart();
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    d.Width = 256 * h;
    d.Height = d.DepthOrArraySize = d.MipLevels = d.SampleDesc.Count = 1;
    auto resource = [&](Com<ID3D12Resource> &out, D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state) {
        D3D12_HEAP_PROPERTIES hp{type};
        hp.CreationNodeMask = hp.VisibleNodeMask = 1;
        return dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, state, nullptr,
                                            IID_PPV_ARGS(&out.ptr));
    };
    CHECK(resource(upload, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ));
    CHECK(resource(read, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST));
    const uint32_t colors[] = {0xff0000ff, 0xff00ff00};
    const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const Vertex vertices[] = {
        {-1, -1, 0, 1, .5f, .5f, ~0u}, {3, -1, 0, 1, .5f, .5f, ~0u}, {-1, 3, 0, 1, .5f, .5f, ~0u}};
    void *mapped = nullptr;
    D3D12_RANGE empty{};
    CHECK(upload->Map(0, &empty, &mapped));
    auto bytes = static_cast<BYTE *>(mapped);
    std::memcpy(bytes, identity, sizeof(identity));
    std::memcpy(bytes + 256, vertices, sizeof(vertices));
    for (unsigned i = 0; i < 2; i++)
        std::memcpy(bytes + 512 * (i + 1), colors + i, sizeof(colors[i]));
    upload->Unmap(0, nullptr);
    D3D12_CONSTANT_BUFFER_VIEW_DESC cbv{upload->GetGPUVirtualAddress(), 256};
    dev->CreateConstantBufferView(&cbv, cpu);
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    d.Format = format;
    d.Width = 1;
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = format;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = 1;
    for (unsigned i = 0; i < 2; i++) {
        CHECK(resource(images[i], D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST));
        auto src = footprint(upload.ptr, 512 * (i + 1), 1, 1);
        D3D12_TEXTURE_COPY_LOCATION dst{images[i].ptr};
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        transition(list.ptr, images[i].ptr, D3D12_RESOURCE_STATE_COPY_DEST,
                   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        dev->CreateShaderResourceView(images[i].ptr, &srv, {cpu.ptr + (1 + last * i) * step});
    }
    d.Width = w;
    d.Height = h;
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    CHECK(resource(target, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_RENDER_TARGET));
    dev->CreateRenderTargetView(target.ptr, nullptr, color);
    const D3D12_VERTEX_BUFFER_VIEW vb{cbv.BufferLocation + 256, sizeof(vertices), sizeof(Vertex)};
    const D3D12_VIEWPORT viewport{0, 0, float(w), float(h), 0, 1};
    ID3D12CommandList *submit = list.ptr;
    const UINT indices[] = {0, 1, 5, 7, UINT32_MAX, last};
    unsigned rejected = 0, errors = 0;
    UINT64 point = 0;
    for (UINT index : indices) {
        if (index) {
            CHECK(allocator->Reset());
            CHECK(list->Reset(allocator.ptr, nullptr));
        }
        list->SetPipelineState(pso.ptr);
        list->SetGraphicsRootSignature(root.ptr);
        list->SetDescriptorHeaps(1, &heap.ptr);
        list->SetGraphicsRootDescriptorTable(0, gpu);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        list->IASetVertexBuffers(0, 1, &vb);
        list->RSSetViewports(1, &viewport);
        list->OMSetRenderTargets(1, &color, FALSE, nullptr);
        for (unsigned half = 0; half < 2; ++half) {
            D3D12_RECT rect{half ? LONG(w / 2) : -8192, -8192, half ? 8192 : LONG(w / 2), 8192};
            list->RSSetScissorRects(1, &rect);
            list->SetGraphicsRoot32BitConstant(1, half ? (index ? 0 : last) : index, 0);
            list->DrawInstanced(3, 1, 0, 0);
        }
        transition(list.ptr, target.ptr, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION src{target.ptr};
        auto dst = footprint(read.ptr, 0, w, h);
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        transition(list.ptr, target.ptr, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        CHECK(list->Close());
        queue->ExecuteCommandLists(1, &submit);
        HRESULT signal = queue->Signal(fence.ptr, ++point);
        if (index && index != last) {
            if (signal != E_INVALIDARG) {
                std::printf("FAIL index=%u hr=%08lx\n", index, signal);
                return 1;
            }
            ++rejected;
            continue;
        }
        CHECK(signal);
        CHECK(fence->SetEventOnCompletion(point, nullptr));
        CHECK(read->Map(0, nullptr, &mapped));
        for (unsigned y = 0; y < h; ++y)
            for (unsigned x = 0; x < w; ++x)
                errors += static_cast<uint32_t *>(mapped)[64 * y + x] != colors[(index != 0) ^ (x >= w / 2)];
        read->Unmap(0, &empty);
    }
    std::printf("indices=0,6 pixels=%u mismatches=%u rejected=%u/4\n", 2 * w * h, errors, rejected);
    std::puts(errors || rejected != 4 ? "D3D12_INDEX_FAIL" : "D3D12_INDEX_OK");
    return errors || rejected != 4;
}
