/* Copy between a cropped staging footprint, two GPU images and an offset
 * readback footprint. Sentinel bytes around the copied region must survive.
 * The second submission uses different source data and the same recording. */
static D3D12_TEXTURE_COPY_LOCATION region_footprint(ID3D12Resource *buffer, DXGI_FORMAT format, unsigned offset,
                                                    unsigned width, unsigned height) {
    return (D3D12_TEXTURE_COPY_LOCATION){.pResource = buffer,
                                         .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
                                         .PlacedFootprint = {offset, {format, width, height, 1, 256}}};
}
static void transition_region(ID3D12GraphicsCommandList *list, ID3D12Resource *image,
                              D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                .Transition = {.pResource = image, .StateBefore = before, .StateAfter = after}};
    ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &b);
}
static int test_atlas;
static int region_copy_test(ID3D12Device *dev, ID3D12CommandQueue *queue, DXGI_FORMAT format, int atlas) {
    /* Center the original test region across perpendicular seams. The
     * same staging data and readback oracle apply to both layouts. */
    unsigned ay = atlas ? 14272 / 2 - 4 : 0;
    unsigned bx = atlas ? 16384 / 2 - 12 : 0;
    ID3D12GraphicsCommandList *list = NULL;
    ID3D12CommandAllocator *allocator = NULL;
    ID3D12Fence *fence = NULL;
    OK(ID3D12Device_CreateCommandAllocator(dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator,
                                           (void **)&allocator));
    OK(ID3D12Device_CreateCommandList(dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, NULL,
                                      &IID_ID3D12GraphicsCommandList, (void **)&list));
    OK(ID3D12Device_CreateFence(dev, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&fence));

    ID3D12Resource *a = NULL, *b = NULL, *mirror = NULL, *upload = NULL, *read = NULL;
    D3D12_HEAP_PROPERTIES heap = {.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    D3D12_RESOURCE_DESC d = {.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                             .Width = 17,
                             .Height = atlas ? 14272 : 9,
                             .DepthOrArraySize = 1,
                             .MipLevels = 1,
                             .SampleDesc = {1, 0},
                             .Format = format};
    OK(ID3D12Device_CreateCommittedResource(dev, &heap, D3D12_HEAP_FLAG_NONE, &d,
                                            D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                            (void **)&a));
    d.Width = atlas ? 16384 : 31;
    d.Height = 16;
    d.Flags = atlas ? D3D12_RESOURCE_FLAG_NONE : D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    unsigned bytes = format == DXGI_FORMAT_R8_UNORM ? 1 : 4;
    unsigned pitch = atlas ? 16384 * bytes : 0;
    if (atlas) {
        D3D12_RESOURCE_ALLOCATION_INFO info = ID3D12Device_GetResourceAllocationInfo(dev, 0, 1, &d);
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
        UINT rows = 0;
        UINT64 size = 0, row = 0;
        ID3D12Device_GetCopyableFootprints(dev, &d, 0, 1, 0, &fp, &rows, &row, &size);
        if (!info.Alignment || info.SizeInBytes == UINT64_MAX || info.SizeInBytes < pitch * 16 ||
            fp.Footprint.Width != d.Width || fp.Footprint.Height != d.Height ||
            fp.Footprint.RowPitch != pitch || rows != 16 || row != pitch || size != 16 * pitch) {
            TRACE("FAIL atlas footprint format=%d rows=%u row=%llu size=%llu", (int)format, rows, row, size);
            return 2;
        }
    }
    OK(ID3D12Device_CreateCommittedResource(dev, &heap, D3D12_HEAP_FLAG_NONE, &d,
                                            D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                            (void **)&b));
    OK(ID3D12Device_CreateCommittedResource(dev, &heap, D3D12_HEAP_FLAG_NONE, &d,
                                            D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                            (void **)&mirror));
    d = (D3D12_RESOURCE_DESC){.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                              .Width = 24576,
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
    d.Width = 8192 + pitch * 16;
    OK(ID3D12Device_CreateCommittedResource(dev, &heap, D3D12_HEAP_FLAG_NONE, &d,
                                            D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                            (void **)&read));

    const D3D12_TEXTURE_COPY_LOCATION first = {.pResource = a}, second = {.pResource = b};
    const D3D12_TEXTURE_COPY_LOCATION src = region_footprint(upload, format, 512, 23, 13);
    const D3D12_TEXTURE_COPY_LOCATION full = region_footprint(upload, format, 4096, 31, 16);
    const D3D12_TEXTURE_COPY_LOCATION part = region_footprint(upload, format, 8192, 7, 5);
    const D3D12_TEXTURE_COPY_LOCATION out = region_footprint(read, format, 512, 39, 20);
    D3D12_BOX crop = {3, 2, 0, 20, 11, 1}, tile = {1, 1, 0, 15, 8, 1}, visible = {1, 2, 0, 30, 16, 1};
    tile.top += ay;
    tile.bottom += ay;
    visible.left += bx;
    visible.right += bx;
    ID3D12GraphicsCommandList_CopyTextureRegion(list, &first, 0, ay, 0, &src, &crop);
    ID3D12GraphicsCommandList_CopyTextureRegion(list, &second, bx, 0, 0, &full, NULL);
    ID3D12GraphicsCommandList_CopyTextureRegion(list, &second, bx + 19, 10, 0, &part, NULL);
    transition_region(list, a, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ID3D12GraphicsCommandList_CopyTextureRegion(list, &second, bx + 5, 4, 0, &first, &tile);
    transition_region(list, b, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ID3D12GraphicsCommandList_CopyBufferRegion(list, read, 0, upload, 16384, 8192);
    ID3D12GraphicsCommandList_CopyResource(list, mirror, b);
    transition_region(list, mirror, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    const D3D12_TEXTURE_COPY_LOCATION copy = {.pResource = mirror};
    ID3D12GraphicsCommandList_CopyTextureRegion(list, &out, 2, 2, 0, &copy, &visible);
    if (atlas) {
        D3D12_TEXTURE_COPY_LOCATION wide = region_footprint(read, format, 8192, 16384, 16);
        wide.PlacedFootprint.Footprint.RowPitch = pitch;
        ID3D12GraphicsCommandList_CopyTextureRegion(list, &wide, bx + 1, 2, 0, &copy, &visible);
    }
    transition_region(list, mirror, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    transition_region(list, a, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    transition_region(list, b, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    OK(ID3D12GraphicsCommandList_Close(list));
    D3D12_RANGE empty = {0, 0}, range = {0, 8192 + 16 * pitch};
    uint32_t *data = NULL;
    OK(ID3D12Resource_Map(upload, 0, &empty, (void **)&data));
    unsigned errors = 0;
    for (unsigned frame = 0; frame < 2; ++frame) {
        for (unsigned i = 0; i < 24576 / 4; ++i)
            data[i] = (frame ? 0x81aa2345u : 0x4167bd82u) + i * 0x1267bu;
        ID3D12CommandList *cmd = (ID3D12CommandList *)list;
        ID3D12CommandQueue_ExecuteCommandLists(queue, 1, &cmd);
        OK(ID3D12CommandQueue_Signal(queue, fence, frame + 1));
        OK(ID3D12Fence_SetEventOnCompletion(fence, frame + 1, NULL));
        uint8_t *actual = NULL;
        OK(ID3D12Resource_Map(read, 0, &range, (void **)&actual));
        /* Include odd offsets and row widths with one-byte footprints. */
        const uint8_t *source = (const uint8_t *)data;
        for (unsigned i = 0; i < 8192; ++i) {
            /* The destination origin is (2,2); its source starts at (1,2). */
            int x = (int)((i % 256) / bytes) - 1, y = (int)(i / 256) - 2;
            unsigned at = 16384 + i;
            if (x >= 1 && x < 30 && y >= 2 && y < 16) {
                at = 4096 + y * 256 + x * bytes;
                if (x >= 19 && x < 26 && y >= 10 && y < 15)
                    at = 8192 + (y - 10) * 256 + (x - 19) * bytes;
                if (x >= 5 && x < 19 && y >= 4 && y < 11)
                    at = 512 + (y - 1) * 256 + (x - 1) * bytes;
                at += i % bytes;
                if (atlas) {
                    unsigned wide = 8192 + y * pitch + (bx + x) * bytes + i % bytes;
                    if (actual[wide] != source[at] && !errors++)
                        TRACE("first wide read mismatch frame=%u x=%d y=%d", frame, x, y);
                }
            }
            if (actual[i] != source[at] && !errors++)
                TRACE("first region mismatch frame=%u byte=%u value=%02x expected=%02x", frame, i, actual[i],
                      source[at]);
        }
        ID3D12Resource_Unmap(read, 0, &empty);
    }
    ID3D12Resource_Unmap(upload, 0, &empty);
    ID3D12GraphicsCommandList_Release(list);
    ID3D12CommandAllocator_Release(allocator);
    ID3D12Fence_Release(fence);
    ID3D12Resource_Release(a);
    ID3D12Resource_Release(b);
    ID3D12Resource_Release(mirror);
    ID3D12Resource_Release(read);
    ID3D12Resource_Release(upload);
    TRACE("%s region %s format=%d words=4096 errors=%u", atlas ? "atlas" : "texture",
          errors ? "FAIL" : "PASS", (int)format, errors);
    return errors ? 2 : 0;
}
static int region_test(ID3D12Device *dev, ID3D12CommandQueue *queue, DXGI_FORMAT format) {
    return region_copy_test(dev, queue, format, 0) || (test_atlas && region_copy_test(dev, queue, format, 1));
}
