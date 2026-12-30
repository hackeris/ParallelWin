/* Copy across fragmented GPU ranges. The nonzero read offset and buffer
 * size verify both nested maps and retrieval beyond one transport reply. */
static uint32_t copy_pattern(unsigned frame, unsigned at) {
    return (frame ? 0xe2722fc7u : 0x24d8b302u) + at * 0x6d895a19u;
}
static int copy_test(ID3D12Device *dev, ID3D12CommandQueue *queue, D3D12_RESOURCE_FLAGS flags) {
    TRACE("test resource copies");
    enum { first = 65512, second = 131040 };
    BOOL uav = flags == D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    const UINT size = uav ? 1024 * 1024 : 128 * 1024 + 512;
    D3D12_COMMAND_LIST_TYPE type = uav ? D3D12_COMMAND_LIST_TYPE_COPY : D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (uav) {
        D3D12_COMMAND_QUEUE_DESC q = {.Type = type};
        OK(ID3D12Device_CreateCommandQueue(dev, &q, &IID_ID3D12CommandQueue, (void **)&queue));
    }
    ID3D12GraphicsCommandList *list = NULL;
    ID3D12CommandAllocator *allocator = NULL;
    ID3D12Fence *fence = NULL;
    OK(ID3D12Device_CreateCommandAllocator(dev, type, &IID_ID3D12CommandAllocator, (void **)&allocator));
    OK(ID3D12Device_CreateCommandList(dev, 0, type, allocator, NULL, &IID_ID3D12GraphicsCommandList,
                                      (void **)&list));
    OK(ID3D12Device_CreateFence(dev, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&fence));
    D3D12_HEAP_PROPERTIES props = {.CreationNodeMask = 1, .VisibleNodeMask = 1};
    D3D12_RESOURCE_DESC d = {.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                             .Width = size,
                             .Height = 1,
                             .DepthOrArraySize = 1,
                             .MipLevels = 1,
                             .SampleDesc = {1, 0},
                             .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
                             .Flags = flags};
    D3D12_RESOURCE_ALLOCATION_INFO info = ID3D12Device_GetResourceAllocationInfo(dev, 0, 1, &d);
    if (info.Alignment != D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT ||
        info.SizeInBytes != (size + info.Alignment - 1) / info.Alignment * info.Alignment)
        return 2;
    ID3D12Resource *buffers[4] = {0};
    for (unsigned i = 0; i < 4; ++i) {
        props.Type = i == 0   ? D3D12_HEAP_TYPE_UPLOAD
                     : i == 3 ? D3D12_HEAP_TYPE_READBACK
                              : D3D12_HEAP_TYPE_DEFAULT;
        d.Flags = uav && props.Type != D3D12_HEAP_TYPE_DEFAULT ? D3D12_RESOURCE_FLAG_NONE : flags;
        D3D12_RESOURCE_STATES state = i == 0   ? D3D12_RESOURCE_STATE_GENERIC_READ
                                      : i == 3 ? D3D12_RESOURCE_STATE_COPY_DEST
                                               : D3D12_RESOURCE_STATE_COMMON;
        OK(ID3D12Device_CreateCommittedResource(dev, &props, D3D12_HEAP_FLAG_NONE, &d, state, NULL,
                                                &IID_ID3D12Resource, (void **)&buffers[i]));
        if (ID3D12Resource_GetDesc(buffers[i]).Flags != d.Flags)
            return 2;
    }
    ID3D12Resource *upload = buffers[0], *a = buffers[1], *b = buffers[2], *read = buffers[3];
    ID3D12GraphicsCommandList_CopyResource(list, a, upload);
    ID3D12GraphicsCommandList_CopyBufferRegion(list, a, first, upload, 32768, 80);
    transition_region(list, a, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ID3D12GraphicsCommandList_CopyResource(list, b, a);
    ID3D12GraphicsCommandList_CopyBufferRegion(list, b, second, a, 65472, 160);
    transition_region(list, b, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ID3D12GraphicsCommandList_CopyResource(list, read, b);
    transition_region(list, a, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    transition_region(list, b, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    OK(ID3D12GraphicsCommandList_Close(list));
    unsigned errors = 0;
    for (unsigned frame = 0; frame < 2; ++frame) {
        uint32_t *data = NULL;
        D3D12_RANGE empty = {4, 0};
        OK(ID3D12Resource_Map(upload, 0, &empty, NULL));
        OK(ID3D12Resource_Map(upload, 0, &empty, (void **)&data));
        for (unsigned i = 0; i < size / 4; ++i)
            data[i] = copy_pattern(frame, i);
        ID3D12Resource_Unmap(upload, 0, &empty);
        /* The engine may supply no useful tooling hint at all, or just
         * describe a small part of the writes. Neither limits GPU reads. */
        D3D12_RANGE hint = {0, frame ? 64 : 0};
        ID3D12Resource_Unmap(upload, 0, flags ? &hint : NULL);
        ID3D12CommandList *cmd = (ID3D12CommandList *)list;
        ID3D12CommandQueue_ExecuteCommandLists(queue, 1, &cmd);
        OK(ID3D12CommandQueue_Signal(queue, fence, frame + 1));
        OK(ID3D12Fence_SetEventOnCompletion(fence, frame + 1, NULL));
        D3D12_RANGE head = {0, 12}, rest = {12, size};
        uint32_t *base = NULL;
        OK(ID3D12Resource_Map(read, 0, &head, (void **)&base));
        OK(ID3D12Resource_Map(read, 0, flags && !frame ? &empty : &rest, (void **)&data));
        if (data != base)
            return 2;
        for (unsigned i = 0; i < size; i += 4) {
            unsigned at = i;
            if (at >= second && at < second + 160)
                at = 65472 + (at - second);
            if (at >= first && at < first + 80)
                at = 32768 + (at - first);
            uint32_t expected = copy_pattern(frame, at / 4);
            if (data[i / 4] != expected && !errors++)
                TRACE("copy mismatch frame=%u offset=%u value=%08x expected=%08x", frame, i, data[i / 4],
                      expected);
        }
        ID3D12Resource_Unmap(read, 0, &empty);
        ID3D12Resource_Unmap(read, 0, &empty);
    }
    TRACE("resource copies %s bytes=%u errors=%u flags=%x", errors ? "FAIL" : "PASS", 2u * size, errors,
          flags);
    ID3D12GraphicsCommandList_Release(list);
    ID3D12CommandAllocator_Release(allocator);
    ID3D12Fence_Release(fence);
    if (uav)
        ID3D12CommandQueue_Release(queue);
    for (unsigned i = 0; i < 4; ++i)
        ID3D12Resource_Release(buffers[i]);
    return errors ? 2 : 0;
}
