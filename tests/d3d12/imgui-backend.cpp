// Four frames exercise both ImGui renderer buffer slots and their reuse.
// Each readback waits for its own submission to finish.
#include <windows.h>
#include <d3d12.h>
#include <stdio.h>
#include <stdint.h>
#include "imgui.h"
#include "imgui_impl_dx12.h"
static FILE *log_file;
#define LOG(...)                                                                                             \
    do {                                                                                                     \
        fprintf(log_file, __VA_ARGS__);                                                                      \
        fputc('\n', log_file);                                                                               \
        fflush(log_file);                                                                                    \
    } while (0)
#define CHECK(x)                                                                                             \
    do {                                                                                                     \
        HRESULT h = (x);                                                                                     \
        if (FAILED(h)) {                                                                                     \
            LOG("FAIL %d hr=%08x %s", __LINE__, (unsigned)h, #x);                                            \
            return 2;                                                                                        \
        }                                                                                                    \
    } while (0)
int main() {

    wchar_t where[32768];
    DWORD length = GetModuleFileNameW(nullptr, where, 32768);
    if (!length || length > 32755)
        return 2;
    wchar_t *leaf = wcsrchr(where, L'\\');
    if (!leaf)
        return 2;
    wcscpy(leaf + 1, L"gui.log");
    log_file = _wfopen(where, L"wb");
    if (!log_file)
        return 2;
    LOG("create");
    ID3D12Device *dev = nullptr;
    ID3D12CommandQueue *queue = nullptr;
    ID3D12GraphicsCommandList *list = nullptr;
    ID3D12CommandAllocator *alloc = nullptr;
    ID3D12Fence *fence = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev)));
    D3D12_COMMAND_QUEUE_DESC q = {};
    q.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    CHECK(dev->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)));
    CHECK(dev->CreateCommandAllocator(q.Type, IID_PPV_ARGS(&alloc)));
    CHECK(dev->CreateCommandList(0, q.Type, alloc, nullptr, IID_PPV_ARGS(&list)));
    CHECK(list->Close());
    CHECK(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    ID3D12DescriptorHeap *rtv = nullptr, *srv = nullptr;
    D3D12_DESCRIPTOR_HEAP_DESC hd = {};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    hd.NumDescriptors = 1;
    CHECK(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtv)));
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = 64;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    CHECK(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&srv)));
    ID3D12Resource *image = nullptr, *read = nullptr;
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = 128;
    d.Height = 96;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    D3D12_HEAP_PROPERTIES hp = {};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    hp.CreationNodeMask = hp.VisibleNodeMask = 1;
    CHECK(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                       nullptr, IID_PPV_ARGS(&image)));
    D3D12_CPU_DESCRIPTOR_HANDLE target = rtv->GetCPUDescriptorHandleForHeapStart();
    dev->CreateRenderTargetView(image, nullptr, target);
    D3D12_TEXTURE_COPY_LOCATION dst = {};
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    UINT64 bytes = 0;
    dev->GetCopyableFootprints(&d, 0, 1, 0, &dst.PlacedFootprint, nullptr, nullptr, &bytes);
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Format = DXGI_FORMAT_UNKNOWN;
    d.Width = bytes;
    d.Height = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    d.Flags = D3D12_RESOURCE_FLAG_NONE;
    CHECK(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                       IID_PPV_ARGS(&read)));
    if (dst.PlacedFootprint.Offset || dst.PlacedFootprint.Footprint.RowPitch != 128 * sizeof(uint32_t) ||
        bytes != 128 * 96 * sizeof(uint32_t)) {
        LOG("FAIL footprint");
        return 2;
    }
    dst.pResource = read;
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(128, 96);
    io.IniFilename = nullptr;
    ImGui_ImplDX12_InitInfo cfg;
    cfg.Device = dev;
    cfg.CommandQueue = queue;
    cfg.NumFramesInFlight = 2;
    cfg.RTVFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    cfg.SrvDescriptorHeap = srv;
    // The only texture is the font atlas. Its descriptor lives until backend shutdown.
    cfg.SrvDescriptorAllocFn = [](auto *info, auto *cpu, auto *gpu) {
        *cpu = info->SrvDescriptorHeap->GetCPUDescriptorHandleForHeapStart();
        *gpu = info->SrvDescriptorHeap->GetGPUDescriptorHandleForHeapStart();
    };
    cfg.SrvDescriptorFreeFn = [](auto *, auto, auto) {};
    if (!ImGui_ImplDX12_Init(&cfg)) {
        LOG("FAIL init");
        return 2;
    }
    LOG("create objects");
    if (!ImGui_ImplDX12_CreateDeviceObjects()) {
        LOG("FAIL create objects");
        return 2;
    }
    unsigned errors = 0;
    for (unsigned frame = 0; frame < 4; ++frame) {
        LOG("frame=%u", frame);
        ImGui_ImplDX12_NewFrame();
        ImGui::NewFrame();
        auto *dl = ImGui::GetBackgroundDrawList();
        dl->AddRectFilled({4, 4}, {44, 44},
                          frame & 1 ? IM_COL32(255, 255, 0, 255) : IM_COL32(255, 0, 0, 255));
        dl->PushClipRect({60, 4}, {86, 44}, true);
        dl->AddRectFilled({50, 0}, {110, 45}, IM_COL32(0, 255, 0, 255));
        dl->PopClipRect();
#if IMGUI_VERSION_NUM >= 19200
        // Request a new baked size on each later frame so the renderer
        // must update a subrectangle of the existing texture.
        if (frame)
            dl->AddText(ImGui::GetFont(), 14.0f + frame * 2.0f, {4, 52}, IM_COL32_WHITE, "Bright QXZ");
        else
#endif
            dl->AddText({4, 52}, IM_COL32_WHITE, "Parallel 12");
        ImGui::Render();
        auto *draw = ImGui::GetDrawData();
        CHECK(alloc->Reset());
        CHECK(list->Reset(alloc, nullptr));
        list->SetDescriptorHeaps(1, &srv);
        FLOAT blue[] = {0, 0, 1, 1};
        list->ClearRenderTargetView(target, blue, 0, nullptr);
        list->OMSetRenderTargets(1, &target, FALSE, nullptr);
#if IMGUI_VERSION_NUM >= 19200
        bool partial = false;
        for (auto *tex : ImGui::GetPlatformIO().Textures) {
            if (tex->Status == ImTextureStatus_WantUpdates && (tex->UpdateRect.x || tex->UpdateRect.y))
                partial = true;
            LOG("texture status=%d size=%dx%d rect=(%d,%d) %dx%d", int(tex->Status), tex->Width, tex->Height,
                tex->UpdateRect.x, tex->UpdateRect.y, tex->UpdateRect.w, tex->UpdateRect.h);
        }
        errors += frame && !partial;
#endif
        ImGui_ImplDX12_RenderDrawData(draw, list);
        D3D12_RESOURCE_BARRIER b = {};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = image;
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        list->ResourceBarrier(1, &b);
        D3D12_TEXTURE_COPY_LOCATION src = {};
        src.pResource = image;
        src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
        list->ResourceBarrier(1, &b);
        CHECK(list->Close());
        ID3D12CommandList *live = list;
        queue->ExecuteCommandLists(1, &live);
        CHECK(queue->Signal(fence, frame + 1));
        CHECK(fence->SetEventOnCompletion(frame + 1, nullptr));
        D3D12_RANGE range = {0, (size_t)bytes};
        uint32_t *data = nullptr;
        CHECK(read->Map(0, &range, (void **)&data));
        unsigned white = 0;
        for (unsigned y = 52; y < 75; y++)
            for (unsigned x = 4; x < 100; x++) {
                const uint32_t pixel = data[y * 128 + x];
                white += (pixel & 255) >= 220 && ((pixel >> 8) & 255) >= 220 && ((pixel >> 16) & 255) >= 220;
            }
        LOG("%d vertices %d indices pixels %08x %08x %08x text=%u", draw->TotalVtxCount, draw->TotalIdxCount,
            data[20 * 128 + 20], data[20 * 128 + 62], data[20 * 128 + 93], white);
        errors += data[20 * 128 + 20] != (frame & 1 ? 0xff00ffff : 0xff0000ff);
        errors += data[20 * 128 + 62] != 0xff00ff00;
        errors += data[20 * 128 + 55] != 0xffff0000;
        errors += data[20 * 128 + 93] != 0xffff0000;
        errors += white < 16;
        range.End = 0;
        read->Unmap(0, &range);
    }
    CHECK(dev->GetDeviceRemovedReason());
    ImGui_ImplDX12_Shutdown();
    ImGui::DestroyContext();
    read->Release();
    image->Release();
    rtv->Release();
    srv->Release();
    list->Release();
    alloc->Release();
    queue->Release();
    fence->Release();
    ULONG refs = dev->Release();
    LOG("%s errors=%u refs=%lu", errors || refs ? "FAIL" : "PASS", errors, refs);
    fclose(log_file);
    return errors || refs;
}
