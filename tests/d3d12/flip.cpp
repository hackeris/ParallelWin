// Public D3D12 + DXGI window test. The test intentionally uses neither
// driver headers nor private exports. Run next to the opt-in DLLs.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <initguid.h>
#include <dxgi1_6.h>
#include <d3d12.h>
#include <cstdio>
#include <cstring>

#define REQUIRE(c)                                                                                                \
    do {                                                                                                          \
        if (!(c)) {                                                                                               \
            std::printf("FAIL line=%d test=%s\n", __LINE__, #c);                                                  \
            return 1;                                                                                             \
        }                                                                                                         \
    } while (0)
#define CHECK(c)                                                                                                  \
    do {                                                                                                          \
        HRESULT hr_ = (c);                                                                                        \
        if (hr_ != S_OK) {                                                                                        \
            std::printf("FAIL line=%d hr=%08lx call=%s\n", __LINE__, hr_, #c);                                    \
            return 1;                                                                                             \
        }                                                                                                         \
    } while (0)

template <class T> struct Com {
    T* ptr = nullptr;
    ~Com() { reset(); }
    void reset() {
        if (ptr) {
            ptr->Release();
            ptr = nullptr;
        }
    }
    T* operator->() const { return ptr; }
};
void pump() {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}
int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    const bool bench = argc == 2 && !std::strcmp(argv[1], "--bench");
    const bool unscaled = argc == 2 && !std::strcmp(argv[1], "--unscaled");
    const bool copy_queue = argc == 2 && !std::strcmp(argv[1], "--copy-queue");
    REQUIRE(argc == 1 || bench || unscaled || copy_queue);
    std::puts("D3D12 DXGI flip test");
    SetProcessDPIAware();
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = DefWindowProcW;
    wc.lpszClassName = L"ParallelWin.DXGIFLip";
    REQUIRE(RegisterClassW(&wc));
    // Keep the row width off the D3D12 footprint alignment in both modes.
    const UINT width = bench ? 1281 : 321, height = bench ? 721 : 239;
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"D3D12", WS_VISIBLE | WS_POPUP, 116, 126, width, height,
                                nullptr, nullptr, wc.hInstance, nullptr);
    REQUIRE(hwnd != nullptr);
    pump();
    Com<IDXGIFactory4> factory;
    Com<ID3D12Device> device;
    Com<ID3D12CommandQueue> queue;
    Com<ID3D12CommandAllocator> allocator;
    Com<ID3D12GraphicsCommandList> list;
    Com<ID3D12DescriptorHeap> heap;
    Com<ID3D12Fence> fence;
    Com<IDXGISwapChain1> first;
    Com<IDXGISwapChain3> chain;
    Com<ID3D12Resource> marker;
    CHECK(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory.ptr)));
    std::puts("factory ready");
    Com<IDXGIAdapter1> primary;
    CHECK(factory->EnumAdapters1(0, &primary.ptr));
    DXGI_ADAPTER_DESC1 properties{};
    CHECK(primary->GetDesc1(&properties));
    std::printf("primary vendor=%x luid=%08lx:%08lx flags=%x\n", properties.VendorId,
                properties.AdapterLuid.HighPart, properties.AdapterLuid.LowPart, properties.Flags);
    REQUIRE(!(properties.Flags & DXGI_ADAPTER_FLAG_SOFTWARE));
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device.ptr)));
    D3D12_COMMAND_QUEUE_DESC q{};
    CHECK(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue.ptr)));
    CHECK(device->CreateCommandAllocator(q.Type, IID_PPV_ARGS(&allocator.ptr)));
    CHECK(device->CreateCommandList(0, q.Type, allocator.ptr, nullptr, IID_PPV_ARGS(&list.ptr)));
    CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence.ptr)));
    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1};
    CHECK(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap.ptr)));
    auto rtv = heap->GetCPUDescriptorHandleForHeapStart();
    std::puts("device and queue ready");
    DXGI_SWAP_CHAIN_DESC1 sc{};
    sc.BufferCount = 2;
    sc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sc.SampleDesc.Count = 1;
    sc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sc.SwapEffect = unscaled ? DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL : DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sc.Scaling = unscaled ? DXGI_SCALING_NONE : DXGI_SCALING_STRETCH;
    sc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    if (unscaled)
        sc.Flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    if (copy_queue) {
        D3D12_COMMAND_QUEUE_DESC copy_desc{};
        copy_desc.Type = D3D12_COMMAND_LIST_TYPE_COPY;
        Com<ID3D12CommandQueue> copy;
        CHECK(device->CreateCommandQueue(&copy_desc, IID_PPV_ARGS(&copy.ptr)));
        REQUIRE(factory->CreateSwapChainForHwnd(copy.ptr, hwnd, &sc, nullptr, nullptr, &first.ptr) ==
                DXGI_ERROR_INVALID_CALL);
        REQUIRE(!first.ptr);
        std::puts("COPY presentation rejected");
    }
    CHECK(factory->CreateSwapChainForHwnd(queue.ptr, hwnd, &sc, nullptr, nullptr, &first.ptr));
    CHECK(first->QueryInterface(IID_PPV_ARGS(&chain.ptr)));
    first.reset();
    if (unscaled) {
        DXGI_SWAP_CHAIN_DESC legacy{};
        CHECK(chain->GetDesc(&legacy));
        REQUIRE(legacy.Windowed && legacy.Flags == sc.Flags);
        REQUIRE(chain->SetFullscreenState(TRUE, nullptr) == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE);
        BOOL fullscreen = TRUE;
        CHECK(chain->GetFullscreenState(&fullscreen, nullptr));
        REQUIRE(!fullscreen);
        REQUIRE(FAILED(chain->ResizeTarget(nullptr)));
        DXGI_MODE_DESC hdrMode{};
        hdrMode.Width = 320;
        hdrMode.Height = 240;
        hdrMode.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
        REQUIRE(chain->ResizeTarget(&hdrMode) == DXGI_ERROR_UNSUPPORTED);
        Com<IDXGISwapChain4> fourth;
        CHECK(chain->QueryInterface(IID_PPV_ARGS(&fourth.ptr)));
        CHECK(fourth->SetRotation(DXGI_MODE_ROTATION_IDENTITY));
        REQUIRE(FAILED(fourth->SetRotation(DXGI_MODE_ROTATION_ROTATE90)));
        DXGI_MODE_ROTATION rotation{};
        CHECK(fourth->GetRotation(&rotation));
        REQUIRE(rotation == DXGI_MODE_ROTATION_IDENTITY);
        CHECK(fourth->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_NONE, 0, nullptr));
        DXGI_HDR_METADATA_HDR10 hdr{};
        REQUIRE(FAILED(fourth->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(hdr), &hdr)));
        DXGI_RGBA background{0.5f, 0.25f, 0.125f, 1.f};
        CHECK(fourth->SetBackgroundColor(&background));
        DXGI_RGBA read{};
        CHECK(fourth->GetBackgroundColor(&read));
        REQUIRE(!std::memcmp(&background, &read, sizeof(read)));
        // A white 8x8 square at the visible edge distinguishes clipping
        // from resampling even if the rest of the frame is a solid color.
        D3D12_HEAP_PROPERTIES upload{};
        upload.Type = D3D12_HEAP_TYPE_UPLOAD;
        upload.CreationNodeMask = upload.VisibleNodeMask = 1;
        D3D12_RESOURCE_DESC image{};
        image.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        image.Width = 8 * D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
        image.Height = image.DepthOrArraySize = image.MipLevels = image.SampleDesc.Count = 1;
        image.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        image.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
        CHECK(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &image,
                                               D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&marker.ptr)));
        void* data = nullptr;
        CHECK(marker->Map(0, nullptr, &data));
        std::memset(data, 255, image.Width);
        marker->Unmap(0, nullptr);
    }
    CHECK(chain->GetDesc1(&sc));
    std::printf("swap chain %ux%u, %u buffers\n", sc.Width, sc.Height, sc.BufferCount);
    REQUIRE(sc.Width == width && sc.Height == height && sc.BufferCount == 2);
    HANDLE ready = chain->GetFrameLatencyWaitableObject();
    REQUIRE(ready != nullptr);
    Com<ID3D12Device> same;
    CHECK(chain->GetDevice(IID_PPV_ARGS(&same.ptr)));
    REQUIRE(same.ptr == device.ptr);
    same.reset();
    Com<IDXGIFactory4> parent;
    CHECK(chain->GetParent(IID_PPV_ARGS(&parent.ptr)));
    REQUIRE(parent.ptr == factory.ptr);
    parent.reset();
    constexpr UINT warmup = 4;
    const UINT frames = bench ? warmup + 160 : 12;
    LARGE_INTEGER frequency{}, before{}, after{};
    LONGLONG present_ticks = 0;
    if (bench)
        REQUIRE(QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0);
    unsigned wrong = 0;
    UINT n = 0;
    const ULONGLONG start = GetTickCount64();
    for (UINT frame = 0; frame < frames; frame++) {
        if (frame) {
            CHECK(allocator->Reset());
            CHECK(list->Reset(allocator.ptr, nullptr));
        }
        if (!bench && (frame == 4 || frame == 8)) {
            const bool bgra = frame == 4;
            const UINT w = bgra ? 653 : 800, h = bgra ? 381 : 600;
            if (unscaled) {
                DXGI_MODE_DESC target{};
                target.Width = w;
                target.Height = h;
                target.Format = bgra ? sc.Format : DXGI_FORMAT_UNKNOWN;
                CHECK(chain->ResizeTarget(&target));
                RECT client{};
                REQUIRE(GetClientRect(hwnd, &client));
                REQUIRE(client.right == static_cast<LONG>(w) && client.bottom == static_cast<LONG>(h));
                DXGI_SWAP_CHAIN_DESC1 old{};
                CHECK(chain->GetDesc1(&old));
                REQUIRE(old.Width == sc.Width && old.Height == sc.Height && old.Format == sc.Format);
                REQUIRE(old.Flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH);
                std::printf("window target %ux%u buffers unchanged\n", w, h);
            } else
                REQUIRE(SetWindowPos(hwnd, nullptr, 0, 0, w, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
            pump();
            if (bgra)
                CHECK(chain->ResizeBuffers(3, unscaled ? w + 128 : 0, unscaled ? h + 64 : 0,
                                           DXGI_FORMAT_B8G8R8A8_UNORM, sc.Flags));
            else
                CHECK(chain->ResizeBuffers1(2, w / 2, h / 2, DXGI_FORMAT_R8G8B8A8_UNORM, sc.Flags, nullptr,
                                            nullptr));
            CHECK(chain->GetDesc1(&sc));
            std::printf("resize %ux%u format %u buffers %u\n", sc.Width, sc.Height, sc.Format, sc.BufferCount);
            REQUIRE(sc.Scaling == (unscaled ? DXGI_SCALING_NONE : DXGI_SCALING_STRETCH));
            REQUIRE(sc.Width == (bgra ? (unscaled ? w + 128 : w) : w / 2));
            REQUIRE(sc.Height == (bgra ? (unscaled ? h + 64 : h) : h / 2));
            n = 0;
        }
        REQUIRE(WaitForSingleObject(ready, 1000) == WAIT_OBJECT_0);
        CHECK(chain->Present(0, DXGI_PRESENT_TEST));
        REQUIRE(chain->GetCurrentBackBufferIndex() == n);
        Com<ID3D12Resource> buffer;
        CHECK(chain->GetBuffer(n, IID_PPV_ARGS(&buffer.ptr)));
        if (!frame) {
            REQUIRE(chain->ResizeBuffers(2, 133, 99, DXGI_FORMAT_UNKNOWN, sc.Flags) == DXGI_ERROR_INVALID_CALL);
            REQUIRE(chain->Present(5, 0) == DXGI_ERROR_INVALID_CALL);
        }
        D3D12_RESOURCE_DESC desc = buffer->GetDesc();
        REQUIRE(desc.Width == sc.Width && desc.Height == sc.Height && desc.Format == sc.Format);
        device->CreateRenderTargetView(buffer.ptr, nullptr, rtv);
        D3D12_RESOURCE_BARRIER step{};
        step.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        step.Transition.pResource = buffer.ptr;
        step.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        step.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
        list->ResourceBarrier(1, &step);
        const float color[4] = {float(frame % 3 == 0), float(frame % 3 == 1), float(frame % 3 == 2), 1.f};
        list->ClearRenderTargetView(rtv, color, 0, nullptr);
        step.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        const bool crop = unscaled && frame >= 4 && frame < 8;
        if (crop) {
            RECT client{};
            REQUIRE(GetClientRect(hwnd, &client));
            step.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
            list->ResourceBarrier(1, &step);
            D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
            src.pResource = marker.ptr;
            src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            src.PlacedFootprint.Footprint = {sc.Format, 8, 8, 1, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT};
            dst.pResource = buffer.ptr;
            dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            list->CopyTextureRegion(&dst, client.right - 8, client.bottom - 8, 0, &src, nullptr);
            step.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        }
        step.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        list->ResourceBarrier(1, &step);
        CHECK(list->Close());
        ID3D12CommandList* work[] = {list.ptr};
        queue->ExecuteCommandLists(1, work);
        DXGI_PRESENT_PARAMETERS options{};
        if (bench)
            REQUIRE(QueryPerformanceCounter(&before));
        if (frame % 2)
            CHECK(chain->Present1(bench ? 0 : 1, 0, &options));
        else
            CHECK(chain->Present(0, 0));
        if (bench && frame >= warmup) {
            REQUIRE(QueryPerformanceCounter(&after));
            present_ticks += after.QuadPart - before.QuadPart;
        }
        CHECK(queue->Signal(fence.ptr, frame + 1));
        const auto begin = GetTickCount64();
        while (fence->GetCompletedValue() < frame + 1 && GetTickCount64() - begin < 2000)
            Sleep(1);
        REQUIRE(fence->GetCompletedValue() == frame + 1);
        pump();
        RECT r{};
        REQUIRE(GetClientRect(hwnd, &r));
        HDC dc = GetDC(hwnd);
        REQUIRE(dc);
        const auto expected = RGB(color[0] * 255, color[1] * 255, color[2] * 255);
        const COLORREF actual[] = {GetPixel(dc, 3, 3), GetPixel(dc, r.right / 2, r.bottom / 2),
                                   GetPixel(dc, r.right - 4, r.bottom - 4)};
        ReleaseDC(hwnd, dc);
        const bool pad = unscaled && frame >= 8;
        const COLORREF middle = pad ? RGB(128, 64, 32) : expected;
        const COLORREF corner = crop ? RGB(255, 255, 255) : middle;
        wrong += (actual[0] != expected) + (actual[1] != middle) + (actual[2] != corner);
        if (!bench || wrong || frame < 2 || frame + 1 == frames)
            std::printf("frame %u index=%u color=%06lx/%06lx/%06lx expected=%06lx/%06lx/%06lx\n", frame, n,
                        actual[0], actual[1], actual[2], expected, middle, corner);
        n = (n + 1) % sc.BufferCount;
        REQUIRE(chain->GetCurrentBackBufferIndex() == n);
        UINT count = 0;
        CHECK(chain->GetLastPresentCount(&count));
        REQUIRE(count == frame + 1);
    }
    std::printf("frames=%u samples=%u mismatches=%u ms=%llu\n", frames, 3 * frames, wrong,
                GetTickCount64() - start);
    if (bench)
        std::printf("D3D12_PRESENT %ux%u n=%u mean_ms=%.3f\n", width, height, frames - warmup,
                    1000.0 * present_ticks / frequency.QuadPart / (frames - warmup));
    REQUIRE(DestroyWindow(hwnd));
    REQUIRE(FAILED(chain->Present(0, DXGI_PRESENT_TEST)));
    if (unscaled) {
        DXGI_MODE_DESC target{};
        target.Width = width;
        target.Height = height;
        REQUIRE(FAILED(chain->ResizeTarget(&target)));
    }
    CloseHandle(ready);
    chain.reset();
    REQUIRE(!wrong);
    std::puts(unscaled ? "D3D12_DXGI_UNSCALED_OK" : "D3D12_DXGI_OK");
    return 0;
}
