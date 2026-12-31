/* Exercise the three command layouts through the public D3D12 API. Fill
 * arguments AFTER Close, and leave padding nonzero to catch stride errors. */
static int test_indirect, test_indirect_count;
enum { ARG_OFFSET = 12, ARG_STRIDE = 24, COUNT_OFFSET = 112 };
struct indirect_test {
    ID3D12CommandSignature *signature;
    ID3D12Resource *upload, *local;
    uint8_t *mapped;
};
static int create_indirect(ID3D12Device *dev, struct indirect_test *test, D3D12_INDIRECT_ARGUMENT_TYPE type,
                           int local) {
    D3D12_INDIRECT_ARGUMENT_DESC argument = {.Type = type};
    D3D12_COMMAND_SIGNATURE_DESC desc = {ARG_STRIDE, 1, &argument, 0};
    OK(ID3D12Device_CreateCommandSignature(dev, &desc, NULL, &IID_ID3D12CommandSignature,
                                           (void **)&test->signature));
    ID3D12Device *owner = NULL;
    OK(ID3D12CommandSignature_GetDevice(test->signature, &IID_ID3D12Device, (void **)&owner));
    if (owner != dev)
        return 2;
    ID3D12Device_Release(owner);
    ID3D12Pageable *pageable = NULL;
    OK(ID3D12CommandSignature_QueryInterface(test->signature, &IID_ID3D12Pageable, (void **)&pageable));
    ID3D12Pageable_Release(pageable);
    desc.ByteStride = 8;
    ID3D12CommandSignature *bad = NULL;
    if (ID3D12Device_CreateCommandSignature(dev, &desc, NULL, &IID_ID3D12CommandSignature, (void **)&bad) !=
            E_INVALIDARG ||
        bad)
        return 2;

    D3D12_HEAP_PROPERTIES props = {.Type = D3D12_HEAP_TYPE_UPLOAD};
    D3D12_RESOURCE_DESC buffer = {.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                  .Width = 128,
                                  .Height = 1,
                                  .DepthOrArraySize = 1,
                                  .MipLevels = 1,
                                  .SampleDesc = {1, 0},
                                  .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    OK(ID3D12Device_CreateCommittedResource(dev, &props, D3D12_HEAP_FLAG_NONE, &buffer,
                                            D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource,
                                            (void **)&test->upload));
    D3D12_RANGE empty = {0, 0};
    OK(ID3D12Resource_Map(test->upload, 0, &empty, (void **)&test->mapped));
    memset(test->mapped, 0xff, buffer.Width);
    if (local) {
        props.Type = D3D12_HEAP_TYPE_DEFAULT;
        OK(ID3D12Device_CreateCommittedResource(dev, &props, D3D12_HEAP_FLAG_NONE, &buffer,
                                                D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                                (void **)&test->local));
    }
    return 0;
}
static void execute_indirect(ID3D12GraphicsCommandList *list, struct indirect_test *test, int counted) {
    if (test->local) {
        /* The last dispatch is split between two ordered copies. */
        unsigned split = ARG_OFFSET + ARG_STRIDE + 4;
        ID3D12GraphicsCommandList_CopyBufferRegion(list, test->local, ARG_OFFSET, test->upload, ARG_OFFSET,
                                                   split - ARG_OFFSET);
        ID3D12GraphicsCommandList_CopyBufferRegion(list, test->local, split, test->upload, split,
                                                   ARG_OFFSET + ARG_STRIDE * 2 - split);
        transition_region(list, test->local, D3D12_RESOURCE_STATE_COPY_DEST,
                          D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    }
    ID3D12GraphicsCommandList_ExecuteIndirect(list, test->signature, counted ? 3 : 2,
                                              test->local ? test->local : test->upload, ARG_OFFSET,
                                              counted ? test->upload : NULL, counted ? COUNT_OFFSET : 0);
}
static void write_indirect(struct indirect_test *test, int compute) {
    uint8_t *p = test->mapped + ARG_OFFSET;
    if (compute) {
        D3D12_DISPATCH_ARGUMENTS first = {0, 1, 1}, second = {8, 1, 1};
        memcpy(p, &first, sizeof(first));
        memcpy(p + ARG_STRIDE, &second, sizeof(second));
    } else {
        D3D12_DRAW_ARGUMENTS first = {3, 0, 0, 0}, second = {3, 1, 0, 0};
        memcpy(p, &first, sizeof(first));
        memcpy(p + ARG_STRIDE, &second, sizeof(second));
    }
}
static void write_indexed_indirect(struct indirect_test *test, int base, unsigned frame) {
    /* The third record contains poison. In the last frame the count
     * buffer must actually suppress valid draws on the GPU. */
    uint32_t count = frame == 2 ? 0 : 2;
    memcpy(test->mapped + COUNT_OFFSET, &count, sizeof(count));
    for (unsigned i = 0; i < 2; ++i) {
        D3D12_DRAW_INDEXED_ARGUMENTS draw = {3, 2, 3 + 3 * i, base + (frame == 1 ? 4 : 0), 0};
        memcpy(test->mapped + ARG_OFFSET + i * ARG_STRIDE, &draw, sizeof(draw));
    }
}
static void release_indirect(struct indirect_test *test) {
    D3D12_RANGE empty = {0, 0};
    ID3D12Resource_Unmap(test->upload, 0, &empty);
    ID3D12Resource_Release(test->upload);
    if (test->local)
        ID3D12Resource_Release(test->local);
    ID3D12CommandSignature_Release(test->signature);
}
