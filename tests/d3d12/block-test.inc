/* Preserve the original BC bitstream across cropped, pitched transfers.
 * The hardware must sample the exact typed format. The buffer is filled
 * before each readback so writes into row padding are visible. */
static int block_roundtrip(ID3D12Device *dev, ID3D12CommandQueue *queue, DXGI_FORMAT format, UINT bytes) {
    enum { width = 32, height = 20, pitch = 256, size = 4096 };
    ID3D12CommandAllocator *allocator = NULL;
    ID3D12GraphicsCommandList *list = NULL;
    ID3D12Fence *fence = NULL;
    OK(ID3D12Device_CreateCommandAllocator(dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator,
                                           (void **)&allocator));
    OK(ID3D12Device_CreateCommandList(dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, NULL,
                                      &IID_ID3D12GraphicsCommandList, (void **)&list));
    OK(ID3D12Device_CreateFence(dev, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&fence));
    D3D12_HEAP_PROPERTIES hp = {.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    D3D12_RESOURCE_DESC desc = {.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                .Width = width,
                                .Height = height,
                                .DepthOrArraySize = 1,
                                .MipLevels = 1,
                                .SampleDesc = {1, 0},
                                .Format = format};
    ID3D12Resource *image = NULL, *mirror = NULL, *upload = NULL, *read = NULL;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp = {0};
    UINT rows = 0;
    UINT64 row = 0, total = 0;
    ID3D12Device_GetCopyableFootprints(dev, &desc, 0, 1, 512, &fp, &rows, &row, &total);
    if (fp.Offset != 512 || fp.Footprint.Format != format || fp.Footprint.Width != width ||
        fp.Footprint.Height != height || fp.Footprint.Depth != 1 || fp.Footprint.RowPitch != pitch ||
        rows != height / 4 || row != width / 4 * bytes || total != (rows - 1) * pitch + row) {
        TRACE("BC footprint FAIL format=%d rows=%u pitch=%u size=%llu", format, rows, fp.Footprint.RowPitch,
              total);
        return 2;
    }
    OK(ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &desc,
                                            D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                            (void **)&image));
    OK(ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &desc,
                                            D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                            (void **)&mirror));
    desc = (D3D12_RESOURCE_DESC){.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                 .Width = size * 2,
                                 .Height = 1,
                                 .DepthOrArraySize = 1,
                                 .MipLevels = 1,
                                 .SampleDesc = {1, 0},
                                 .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    hp.Type = D3D12_HEAP_TYPE_UPLOAD;
    OK(ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &desc,
                                            D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource,
                                            (void **)&upload));
    desc.Width = size;
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    OK(ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &desc,
                                            D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                            (void **)&read));
    const D3D12_TEXTURE_COPY_LOCATION dest = {.pResource = image}, copy = {.pResource = mirror},
                                      src = region_footprint(upload, format, 512, 40, 28),
                                      out = region_footprint(read, format, 1024, 40, 28);
    const D3D12_BOX crop = {4, 4, 0, 36, 24, 1};
    ID3D12GraphicsCommandList_CopyTextureRegion(list, &dest, 0, 0, 0, &src, &crop);
    transition_region(list, image, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ID3D12GraphicsCommandList_CopyResource(list, mirror, image);
    transition_region(list, mirror, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ID3D12GraphicsCommandList_CopyBufferRegion(list, read, 0, upload, size, size);
    ID3D12GraphicsCommandList_CopyTextureRegion(list, &out, 4, 4, 0, &copy, NULL);
    transition_region(list, mirror, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    transition_region(list, image, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    OK(ID3D12GraphicsCommandList_Close(list));
    D3D12_RANGE empty = {0, 0}, range = {0, size};
    unsigned char *data = NULL;
    OK(ID3D12Resource_Map(upload, 0, &empty, (void **)&data));
    UINT errors = 0;
    for (unsigned frame = 0; frame < 2; ++frame) {
        for (unsigned i = 0; i < size * 2; ++i)
            data[i] = (unsigned char)(i * 17u + (i >> 8) * 7u + frame * 97u);
        ID3D12CommandList *cmd = (ID3D12CommandList *)list;
        ID3D12CommandQueue_ExecuteCommandLists(queue, 1, &cmd);
        OK(ID3D12CommandQueue_Signal(queue, fence, frame + 1));
        OK(ID3D12Fence_SetEventOnCompletion(fence, frame + 1, NULL));
        unsigned char *actual = NULL;
        OK(ID3D12Resource_Map(read, 0, &range, (void **)&actual));
        for (unsigned i = 0; i < size; ++i) {
            unsigned x = i % pitch, y = i / pitch;
            unsigned at = y >= 5 && y < 5 + rows && x >= bytes && x < bytes + row ? i - 512 : size + i;
            if (actual[i] != data[at] && !errors++)
                TRACE("BC mismatch offset=%u got=%02x expected=%02x", i, actual[i], data[at]);
        }
        ID3D12Resource_Unmap(read, 0, &empty);
    }
    ID3D12Resource_Unmap(upload, 0, &empty);
    ID3D12GraphicsCommandList_Release(list);
    ID3D12CommandAllocator_Release(allocator);
    ID3D12Fence_Release(fence);
    ID3D12Resource_Release(image);
    ID3D12Resource_Release(mirror);
    ID3D12Resource_Release(read);
    ID3D12Resource_Release(upload);
    TRACE("BC %s format=%d bytes=%u errors=%u", errors ? "FAIL" : "PASS", (int)format, 2 * size, errors);
    return errors ? 2 : 0;
}
static int block_test(ID3D12Device *dev, ID3D12CommandQueue *queue) {
    D3D12_RESOURCE_DESC buffer = {.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                  .Width = 820248,
                                  .Height = 1,
                                  .DepthOrArraySize = 1,
                                  .MipLevels = 1,
                                  .SampleDesc = {1, 0},
                                  .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp = {0};
    UINT rows = 0;
    UINT64 row = 0, total = 0;
    ID3D12Device_GetCopyableFootprints(dev, &buffer, 0, 1, 512, &fp, &rows, &row, &total);
    if (fp.Offset != 512 || fp.Footprint.Format != DXGI_FORMAT_UNKNOWN || fp.Footprint.Width != buffer.Width ||
        fp.Footprint.Height != 1 || fp.Footprint.Depth != 1 ||
        fp.Footprint.RowPitch != ((buffer.Width + 255) & ~255ull) || rows != 1 || row != buffer.Width ||
        total != row)
        return 2;
    const DXGI_FORMAT formats[] = {DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC1_UNORM_SRGB,
                                   DXGI_FORMAT_BC2_UNORM, DXGI_FORMAT_BC2_UNORM_SRGB,
                                   DXGI_FORMAT_BC3_UNORM, DXGI_FORMAT_BC3_UNORM_SRGB};
    for (unsigned i = 0; i < sizeof(formats) / sizeof(*formats); ++i) {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT f = {.Format = formats[i]};
        OK(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_FORMAT_SUPPORT, &f, sizeof(f)));
        if (!(f.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE)) {
            TRACE("BC SKIP format=%d unavailable", (int)f.Format);
            continue;
        }
        if (block_roundtrip(dev, queue, formats[i], i < 2 ? 8 : 16))
            return 2;
    }
    return 0;
}
