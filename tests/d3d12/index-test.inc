/* Two indexed quads. The R16 path exercises a negative base and a static
 * index range. The R32 path changes that range between replays of a single
 * command list, selecting a different set of vertices for the second frame. */
struct index_test {
    ID3D12Resource *upload;
    D3D12_INDEX_BUFFER_VIEW view;
    uint8_t *mapped;
    int32_t base;
};
static void quad_vertices(float vertices[9][7]) {
    memset(vertices, 0, 9 * 7 * sizeof(float));
    for (unsigned i = 0; i < 8; i++) {
        float *v = vertices[1 + i];
        v[0] = i & 1 ? 1 : -1;
        v[1] = i & 2 ? -1 : 1;
        v[3] = i < 4;
        v[4] = 1;
        v[5] = i >= 4;
        v[6] = 1;
    }
}
static void set_indices(struct index_test *test, unsigned frame) {
    static const unsigned indices[6] = {0, 1, 2, 2, 1, 3};
    unsigned step = test->view.Format == DXGI_FORMAT_R16_UINT ? 2 : 4;
    uint8_t *out = test->mapped + 16 + 3 * step;
    for (unsigned i = 0; i < 6; i++) {
        uint32_t index = 1 + indices[i] + (frame == 1 && step == 4 ? 4 : 0) - test->base;
        memcpy(out + i * step, &index, step);
    }
    memcpy(test->mapped + 96, test->mapped + 16, 40);
}
static int create_indices(ID3D12Device *dev, struct index_test *test, int dynamic) {
    D3D12_HEAP_PROPERTIES hp = {.Type = D3D12_HEAP_TYPE_UPLOAD, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    D3D12_RESOURCE_DESC buffer = {.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                  .Width = 256,
                                  .Height = 1,
                                  .DepthOrArraySize = 1,
                                  .MipLevels = 1,
                                  .SampleDesc = {1, 0},
                                  .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    OK(ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &buffer,
                                            D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource,
                                            (void **)&test->upload));
    D3D12_RANGE empty = {0, 0};
    OK(ID3D12Resource_Map(test->upload, 0, &empty, (void **)&test->mapped));
    memset(test->mapped, 0xff, 256);
    test->base = dynamic ? 1 : -2;
    test->view = (D3D12_INDEX_BUFFER_VIEW){ID3D12Resource_GetGPUVirtualAddress(test->upload) + 16,
                                           9u * (dynamic ? 4u : 2u),
                                           dynamic ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT};
    if (!dynamic) {
        set_indices(test, 0);
        ID3D12Resource_Unmap(test->upload, 0, NULL);
        test->mapped = NULL;
    }
    return 0;
}
static void draw_indices(ID3D12GraphicsCommandList *list, struct index_test *test) {
    ID3D12GraphicsCommandList_IASetIndexBuffer(list, &test->view);
    ID3D12GraphicsCommandList_DrawIndexedInstanced(list, 6, 2, 3, test->base, 7);
    ID3D12GraphicsCommandList_IASetIndexBuffer(list, NULL);
}
static void release_indices(struct index_test *test) {
    if (test->mapped) {
        D3D12_RANGE empty = {0, 0};
        ID3D12Resource_Unmap(test->upload, 0, &empty);
    }
    if (test->upload)
        ID3D12Resource_Release(test->upload);
}
