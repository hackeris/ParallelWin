/* One DEFAULT allocation with separate vertex and index regions. The high
 * offset makes truncating byte offsets to the reply packet limit visible.
 * Copy the index stream from disjoint staging regions to test range joins. */
enum { VB_OFFSET = 128, IB_OFFSET = 65536 + 16 };
struct geometry_test {
    ID3D12Resource *buffer, *read, *intermediate;
    D3D12_GPU_VIRTUAL_ADDRESS base;
};
static int create_geometry(ID3D12Device *dev, struct geometry_test *test, D3D12_VERTEX_BUFFER_VIEW *vb,
                           struct index_test *indices) {
    D3D12_HEAP_PROPERTIES heap = {.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    D3D12_RESOURCE_DESC d = {.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                             .Width = IB_OFFSET + 256,
                             .Height = 1,
                             .DepthOrArraySize = 1,
                             .MipLevels = 1,
                             .SampleDesc = {1, 0},
                             .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    D3D12_RESOURCE_STATES state =
        indices->mapped ? D3D12_RESOURCE_STATE_COMMON : D3D12_RESOURCE_STATE_COPY_DEST;
    OK(ID3D12Device_CreateCommittedResource(dev, &heap, D3D12_HEAP_FLAG_NONE, &d, state, NULL,
                                            &IID_ID3D12Resource, (void **)&test->buffer));
    test->base = ID3D12Resource_GetGPUVirtualAddress(test->buffer);
    if (!test->base)
        return 2;
    vb->BufferLocation = test->base + VB_OFFSET;
    if (indices->upload) {
        indices->view.BufferLocation = test->base + IB_OFFSET;
        d.Width = 256;
        if (indices->mapped)
            OK(ID3D12Device_CreateCommittedResource(dev, &heap, D3D12_HEAP_FLAG_NONE, &d,
                                                    D3D12_RESOURCE_STATE_COMMON, NULL, &IID_ID3D12Resource,
                                                    (void **)&test->intermediate));
        heap.Type = D3D12_HEAP_TYPE_READBACK;
        OK(ID3D12Device_CreateCommittedResource(dev, &heap, D3D12_HEAP_FLAG_NONE, &d,
                                                D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                                (void **)&test->read));
    }
    return 0;
}
static void upload_geometry(ID3D12GraphicsCommandList *list, struct geometry_test *test,
                            ID3D12Resource *vertices, unsigned vb_size, struct index_test *indices,
                            unsigned frame) {
    int dynamic = indices->view.Format == DXGI_FORMAT_R32_UINT;
    if (frame && (!dynamic || frame == 1))
        return;
    D3D12_RESOURCE_STATES readable =
        dynamic ? D3D12_RESOURCE_STATE_GENERIC_READ
                : (D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_INDEX_BUFFER |
                   D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_RESOURCE_BARRIER barrier = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                      .Transition = {.pResource = test->buffer,
                                                     .StateBefore = readable,
                                                     .StateAfter = D3D12_RESOURCE_STATE_COPY_DEST}};
    if (frame)
        ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &barrier);
    else
        ID3D12GraphicsCommandList_CopyBufferRegion(list, test->buffer, VB_OFFSET, vertices, 0, vb_size);
    if (indices->upload) {
        /* For R32, chain both source fragments through one GPU copy before
         * drawing. Reusing the upload must not change the previous indices. */
        ID3D12Resource *dst = dynamic ? test->intermediate : test->buffer;
        unsigned first = dynamic ? 32 : IB_OFFSET;
        ID3D12GraphicsCommandList_CopyBufferRegion(list, dst, first, indices->upload, 16, 8);
        ID3D12GraphicsCommandList_CopyBufferRegion(list, dst, first + 8, indices->upload, 104,
                                                   dynamic ? 28 : 12);
        if (dynamic) {
            transition_region(list, dst, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
            ID3D12GraphicsCommandList_CopyBufferRegion(list, test->buffer, IB_OFFSET, dst, first, 36);
            transition_region(list, dst, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
        }
    }
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter = readable;
    ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &barrier);
}
static int check_geometry(struct geometry_test *test, const struct index_test *indices, unsigned frame) {
    const unsigned order[] = {0, 1, 2, 2, 1, 3};
    const unsigned step = indices->view.Format == DXGI_FORMAT_R32_UINT ? 4 : 2;
    D3D12_RANGE range = {16, 16 + 6 * step};
    uint8_t *bytes = NULL;
    OK(ID3D12Resource_Map(test->read, 0, &range, (void **)&bytes));
    unsigned errors = 0;
    for (unsigned i = 0; i < 6; ++i) {
        unsigned actual = 0;
        memcpy(&actual, bytes + 16 + i * step, step);
        unsigned expected = order[i] + 1 - indices->base + (step == 4 && frame == 2 ? 4 : 0);
        errors += expected != actual;
    }
    range.Begin = range.End = 0;
    ID3D12Resource_Unmap(test->read, 0, &range);
    if (errors)
        TRACE("FAIL DEFAULT index readback frame=%u errors=%u", frame, errors);
    return errors ? 2 : 0;
}
