/* Draw two strips from one bundle and a third from the parent. The
 * parent supplies the output state, descriptor heap and scissor. The
 * final draw depends on the bundle's PSO, topology and vertex buffer. */
struct bundle_test {
    ID3D12CommandAllocator *allocator;
    ID3D12GraphicsCommandList *list;
};
static int draw_bundle(ID3D12Device *dev, ID3D12GraphicsCommandList *parent, struct bundle_test *b,
                       ID3D12RootSignature *root, ID3D12PipelineState *pso, const D3D12_VERTEX_BUFFER_VIEW *vb,
                       D3D12_RECT clip, const struct constant_test *constants, unsigned frame) {
    if (!frame) {
        OK(ID3D12Device_CreateCommandAllocator(dev, D3D12_COMMAND_LIST_TYPE_BUNDLE, &IID_ID3D12CommandAllocator,
                                               (void **)&b->allocator));
        OK(ID3D12Device_CreateCommandList(dev, 0, D3D12_COMMAND_LIST_TYPE_BUNDLE, b->allocator, pso,
                                          &IID_ID3D12GraphicsCommandList, (void **)&b->list));
        if (ID3D12GraphicsCommandList_GetType(b->list) != D3D12_COMMAND_LIST_TYPE_BUNDLE ||
            ID3D12GraphicsCommandList_GetType(parent) != D3D12_COMMAND_LIST_TYPE_DIRECT ||
            ID3D12CommandAllocator_Reset(b->allocator) != E_FAIL)
            return 2;
        if (!constants->heap)
            ID3D12GraphicsCommandList_SetGraphicsRootSignature(b->list, root);
    } else if (frame == 2) {
        /* The first two frames inherited their descriptors. After reset,
         * set an explicit PSO and matching descriptor heap in the bundle. */
        OK(ID3D12CommandAllocator_Reset(b->allocator));
        OK(ID3D12GraphicsCommandList_Reset(b->list, b->allocator, NULL));
        ID3D12GraphicsCommandList_SetPipelineState(b->list, pso);
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(b->list, root);
        ID3D12GraphicsCommandList_SetDescriptorHeaps(b->list, 1, &constants->heap);
        ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(b->list, 0, constants->handle);
    }
    if (frame != 1) {
        ID3D12GraphicsCommandList_IASetPrimitiveTopology(b->list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D12GraphicsCommandList_IASetVertexBuffers(b->list, 0, 1, vb);
        ID3D12GraphicsCommandList_DrawInstanced(b->list, 3, 1, 0, 0);
        OK(ID3D12GraphicsCommandList_Close(b->list));
    }
    LONG end = clip.right;
    for (unsigned i = 0; i < 3; ++i) {
        clip.right = (LONG)(i + 1) * end / 3;
        ID3D12GraphicsCommandList_RSSetScissorRects(parent, 1, &clip);
        if (i < 2)
            ID3D12GraphicsCommandList_ExecuteBundle(parent, b->list);
        else
            ID3D12GraphicsCommandList_DrawInstanced(parent, 3, 1, 0, 0);
        clip.left = clip.right;
    }
    if (SUCCEEDED(ID3D12GraphicsCommandList_Reset(b->list, b->allocator, pso))) {
        TRACE("bundle reset while unsubmitted succeeded");
        return 2;
    }
    return 0;
}
static void release_bundle(struct bundle_test *b) {
    ID3D12GraphicsCommandList_Release(b->list);
    ID3D12CommandAllocator_Release(b->allocator);
}
