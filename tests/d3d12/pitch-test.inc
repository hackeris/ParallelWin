/* A tall crop from a large, persistently mapped staging allocation. Only
 * eleven pixels in each 2048-texel row are consumed by the copy. */
static int pitch_test(ID3D12Device *dev, ID3D12CommandQueue *queue) {
    enum { width = 11, height = 223, pitch = 8192, x0 = 1537, frames = 8 };
    ID3D12GraphicsCommandList *list = NULL;
    ID3D12CommandAllocator *allocator = NULL;
    ID3D12Fence *fence = NULL;
    OK(ID3D12Device_CreateCommandAllocator(dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator,
                                           (void **)&allocator));
    OK(ID3D12Device_CreateCommandList(dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, NULL,
                                      &IID_ID3D12GraphicsCommandList, (void **)&list));
    OK(ID3D12Device_CreateFence(dev, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&fence));
    ID3D12Resource *img = NULL, *upload = NULL, *read = NULL;
    D3D12_HEAP_PROPERTIES heap = {.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    D3D12_RESOURCE_DESC d = {.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                             .Width = width,
                             .Height = height,
                             .DepthOrArraySize = 1,
                             .MipLevels = 1,
                             .SampleDesc = {1, 0},
                             .Format = DXGI_FORMAT_R8G8B8A8_UNORM};
    OK(ID3D12Device_CreateCommittedResource(dev, &heap, D3D12_HEAP_FLAG_NONE, &d,
                                            D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                            (void **)&img));
    d = (D3D12_RESOURCE_DESC){.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                              .Width = pitch * height,
                              .Height = 1,
                              .DepthOrArraySize = 1,
                              .MipLevels = 1,
                              .SampleDesc = {1, 0},
                              .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    OK(ID3D12Device_CreateCommittedResource(dev, &heap, D3D12_HEAP_FLAG_NONE, &d,
                                            D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource,
                                            (void **)&upload));
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    d.Width = 256 * height;
    OK(ID3D12Device_CreateCommittedResource(dev, &heap, D3D12_HEAP_FLAG_NONE, &d,
                                            D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                            (void **)&read));
    const D3D12_TEXTURE_COPY_LOCATION image = {.pResource = img};
    D3D12_TEXTURE_COPY_LOCATION input =
        region_footprint(upload, DXGI_FORMAT_R8G8B8A8_UNORM, 0, pitch / 4, height);
    input.PlacedFootprint.Footprint.RowPitch = pitch;
    const D3D12_TEXTURE_COPY_LOCATION output =
        region_footprint(read, DXGI_FORMAT_R8G8B8A8_UNORM, 0, width, height);
    D3D12_BOX crop = {x0, 0, 0, x0 + width, height, 1};
    ID3D12GraphicsCommandList_CopyTextureRegion(list, &image, 0, 0, 0, &input, &crop);
    transition_region(list, img, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ID3D12GraphicsCommandList_CopyTextureRegion(list, &output, 0, 0, 0, &image, NULL);
    transition_region(list, img, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    OK(ID3D12GraphicsCommandList_Close(list));
    D3D12_RANGE empty = {0, 0}, range = {0, 256 * height};
    uint32_t *data = NULL;
    OK(ID3D12Resource_Map(upload, 0, &empty, (void **)&data));
    unsigned errors = 0;
    LARGE_INTEGER hz, start, end;
    QueryPerformanceFrequency(&hz);
    QueryPerformanceCounter(&start);
    for (unsigned frame = 0; frame < frames; ++frame) {
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < width; ++x)
                data[y * pitch / 4 + x + x0] = 0xff000000u | (frame << 16) | (y << 8) | x;
        ID3D12CommandList *cmd = (ID3D12CommandList *)list;
        ID3D12CommandQueue_ExecuteCommandLists(queue, 1, &cmd);
        OK(ID3D12CommandQueue_Signal(queue, fence, frame + 1));
        OK(ID3D12Fence_SetEventOnCompletion(fence, frame + 1, NULL));
        uint32_t *actual = NULL;
        OK(ID3D12Resource_Map(read, 0, &range, (void **)&actual));
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < width; ++x)
                errors += actual[y * 64 + x] != (0xff000000u | (frame << 16) | (y << 8) | x);
        ID3D12Resource_Unmap(read, 0, &empty);
    }
    QueryPerformanceCounter(&end);
    ID3D12Resource_Unmap(upload, 0, &empty);
    ID3D12GraphicsCommandList_Release(list);
    ID3D12CommandAllocator_Release(allocator);
    ID3D12Fence_Release(fence);
    ID3D12Resource_Release(img);
    ID3D12Resource_Release(read);
    ID3D12Resource_Release(upload);
    TRACE("pitch %s frames=%u words=%u errors=%u elapsed_us=%lld", errors ? "FAIL" : "PASS", frames,
          width * height * frames, errors,
          (long long)((end.QuadPart - start.QuadPart) * 1000000 / hz.QuadPart));
    return errors ? 2 : 0;
}
