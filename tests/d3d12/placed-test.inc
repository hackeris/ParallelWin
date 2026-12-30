/* Cross a real COPY queue in both directions. No explicit transition is
 * needed for implicit COPY writes on that queue or implicit DIRECT reads
 * because each completed Execute returns those textures to COMMON. */
static int test_placed;
static int placed_test(ID3D12Device *dev, ID3D12CommandQueue *direct) {
    enum { side = 32, stride = 256, plane = side * stride, bytes = plane * 2 };
    D3D12_RESOURCE_DESC image = {.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                 .Width = side,
                                 .Height = side,
                                 .Format = test_typeless ? DXGI_FORMAT_R8G8B8A8_TYPELESS : DXGI_FORMAT_R8G8B8A8_UNORM,
                                 .DepthOrArraySize = 1,
                                 .MipLevels = 1,
                                 .SampleDesc = {1, 0},
                                 .Alignment = D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT};
    D3D12_RESOURCE_ALLOCATION_INFO info = ID3D12Device_GetResourceAllocationInfo(dev, 0, 1, &image);
    if (info.Alignment != image.Alignment) {
        image.Alignment = 0;
        info = ID3D12Device_GetResourceAllocationInfo(dev, 0, 1, &image);
        if (info.Alignment != D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT)
            return 2;
    }
    if (!info.SizeInBytes || info.SizeInBytes > UINT32_MAX || info.SizeInBytes % info.Alignment)
        return 2;
    D3D12_HEAP_DESC desc = {
        .SizeInBytes = info.SizeInBytes * 2,
        .Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES,
        .Properties = {.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1}};
    ID3D12Heap *heap = NULL;
    OK(ID3D12Device_CreateHeap(dev, &desc, &IID_ID3D12Heap, (void **)&heap));
    D3D12_HEAP_DESC actual = ID3D12Heap_GetDesc(heap);
    if (actual.SizeInBytes != desc.SizeInBytes || actual.Flags != desc.Flags ||
        actual.Alignment != D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT)
        return 2;
    ID3D12Resource *images[2] = {0}, *staging[2] = {0};
    for (unsigned i = 0; i < 2; ++i) {
        OK(ID3D12Device_CreatePlacedResource(dev, heap, i * info.SizeInBytes, &image,
                                             D3D12_RESOURCE_STATE_COMMON, NULL, &IID_ID3D12Resource,
                                             (void **)&images[i]));
        D3D12_HEAP_PROPERTIES props;
        D3D12_HEAP_FLAGS flags;
        OK(ID3D12Resource_GetHeapProperties(images[i], &props, &flags));
        if (props.Type != desc.Properties.Type || flags != desc.Flags ||
            ID3D12Resource_GetDesc(images[i]).Alignment != image.Alignment)
            return 2;
    }
    /* Drop the public heap object before the first GPU access. Both images
     * still need its backing allocation for their entire native lifetime. */
    ID3D12Heap_Release(heap);
    ID3D12CommandQueue *copy = NULL;
    D3D12_COMMAND_QUEUE_DESC q = {.Type = D3D12_COMMAND_LIST_TYPE_COPY};
    OK(ID3D12Device_CreateCommandQueue(dev, &q, &IID_ID3D12CommandQueue, (void **)&copy));
    if (ID3D12CommandQueue_GetDesc(copy).Type != q.Type)
        return 2;
    ID3D12Fence *fence = NULL;
    OK(ID3D12Device_CreateFence(dev, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&fence));
    ID3D12GraphicsCommandList *lists[2] = {0};
    ID3D12CommandAllocator *allocators[2] = {0};
    D3D12_RESOURCE_DESC buffer = {.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                  .Width = bytes,
                                  .Height = 1,
                                  .DepthOrArraySize = 1,
                                  .MipLevels = 1,
                                  .SampleDesc = {1, 0},
                                  .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    for (unsigned i = 0; i < 2; ++i) {
        D3D12_HEAP_PROPERTIES props = {.Type = i ? D3D12_HEAP_TYPE_READBACK : D3D12_HEAP_TYPE_UPLOAD,
                                       .CreationNodeMask = 1,
                                       .VisibleNodeMask = 1};
        OK(ID3D12Device_CreateCommittedResource(dev, &props, D3D12_HEAP_FLAG_NONE, &buffer,
                                                i ? D3D12_RESOURCE_STATE_COPY_DEST
                                                  : D3D12_RESOURCE_STATE_GENERIC_READ,
                                                NULL, &IID_ID3D12Resource, (void **)&staging[i]));
        D3D12_COMMAND_LIST_TYPE type = i ? D3D12_COMMAND_LIST_TYPE_DIRECT : D3D12_COMMAND_LIST_TYPE_COPY;
        OK(ID3D12Device_CreateCommandAllocator(dev, type, &IID_ID3D12CommandAllocator,
                                               (void **)&allocators[i]));
        OK(ID3D12Device_CreateCommandList(dev, 0, type, allocators[i], NULL, &IID_ID3D12GraphicsCommandList,
                                          (void **)&lists[i]));
        if (ID3D12GraphicsCommandList_GetType(lists[i]) != type)
            return 2;
        for (unsigned j = 0; j < 2; ++j) {
            D3D12_TEXTURE_COPY_LOCATION texture = {.pResource = images[j],
                                                   .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
            D3D12_TEXTURE_COPY_LOCATION linear =
                region_footprint(staging[i], image.Format, plane * j, side, side);
            if (!i) {
                D3D12_RESOURCE_BARRIER barrier = {.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING,
                                                  .Aliasing = {.pResourceAfter = images[j]}};
                ID3D12GraphicsCommandList_ResourceBarrier(lists[i], 1, &barrier);
            }
            ID3D12GraphicsCommandList_CopyTextureRegion(lists[i], i ? &linear : &texture, 0, 0, 0,
                                                        i ? &texture : &linear, NULL);
        }
        OK(ID3D12GraphicsCommandList_Close(lists[i]));
    }
    D3D12_RANGE empty = {0};
    unsigned errors = 0;
    for (unsigned frame = 0; frame < 2; ++frame) {
        uint32_t *data = NULL;
        OK(ID3D12Resource_Map(staging[0], 0, &empty, (void **)&data));
        for (unsigned i = 0; i < bytes / 4; ++i)
            data[i] = copy_pattern(frame, i);
        ID3D12Resource_Unmap(staging[0], 0, NULL);
        for (unsigned i = 0; i < 2; ++i) {
            ID3D12CommandList *list = (ID3D12CommandList *)lists[i];
            ID3D12CommandQueue *queue = i ? direct : copy;
            UINT64 value = frame * 2 + i + 1;
            ID3D12CommandQueue_ExecuteCommandLists(queue, 1, &list);
            OK(ID3D12CommandQueue_Signal(queue, fence, value));
            OK(ID3D12Fence_SetEventOnCompletion(fence, value, NULL));
        }
        OK(ID3D12Resource_Map(staging[1], 0, NULL, (void **)&data));
        for (unsigned row = 0; row < 2 * side; ++row)
            for (unsigned x = 0; x < side; ++x) {
                unsigned i = row * (stride / 4) + x;
                errors += data[i] != copy_pattern(frame, i);
            }
        ID3D12Resource_Unmap(staging[1], 0, &empty);
    }
    for (unsigned i = 0; i < 2; ++i) {
        ID3D12GraphicsCommandList_Release(lists[i]);
        ID3D12CommandAllocator_Release(allocators[i]);
        ID3D12Resource_Release(staging[i]);
        ID3D12Resource_Release(images[i]);
    }
    ID3D12Fence_Release(fence);
    ID3D12CommandQueue_Release(copy);
    TRACE("placed %s alignment=%llu stride=%llu pixels=4096 errors=%u", errors ? "FAIL" : "PASS",
          (unsigned long long)info.Alignment, (unsigned long long)info.SizeInBytes, errors);
    return errors ? 2 : 0;
}
