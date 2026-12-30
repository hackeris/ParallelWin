/* Near yellow covers only the left half. Far red covers the right half.
 * The read-only pass tries near yellow again, then draws middle green.
 * Its visibility on the right proves the previous read-only draw did not
 * change depth. Repeat the test with the depth direction reversed. */
struct depth_test {
    ID3D12Resource *image;
    ID3D12DescriptorHeap *heap;
    ID3D12PipelineState *read_pipeline;
    D3D12_CPU_DESCRIPTOR_HANDLE writable, read_only;
    float clear;
};
static int create_depth(ID3D12Device *dev, struct depth_test *depth, const D3D12_RESOURCE_DESC *image,
                        const D3D12_GRAPHICS_PIPELINE_STATE_DESC *initial, int reversed) {
    D3D12_DESCRIPTOR_HEAP_DESC hd = {.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV, .NumDescriptors = 3};
    OK(ID3D12Device_CreateDescriptorHeap(dev, &hd, &IID_ID3D12DescriptorHeap, (void **)&depth->heap));
    D3D12_HEAP_PROPERTIES hp = {.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    D3D12_RESOURCE_DESC desc = *image;
    desc.Format = DXGI_FORMAT_D32_FLOAT;
    if (reversed)
        desc.MipLevels = 0;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    if (reversed)
        desc.Flags |= D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
    depth->clear = reversed ? 0.0f : 1.0f;
    D3D12_CLEAR_VALUE optimized = {.Format = desc.Format, .DepthStencil = {depth->clear, 0}};
    OK(ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &desc,
                                            D3D12_RESOURCE_STATE_DEPTH_WRITE, reversed ? NULL : &optimized,
                                            &IID_ID3D12Resource, (void **)&depth->image));
    UINT levels = 1;
    if (reversed)
        for (UINT64 x = desc.Width > desc.Height ? desc.Width : desc.Height; x > 1; x >>= 1)
            ++levels;
    if (ID3D12Resource_GetDesc(depth->image).MipLevels != levels)
        return 2;
    depth->read_only = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(depth->heap);
    depth->writable.ptr = depth->read_only.ptr + ID3D12Device_GetDescriptorHandleIncrementSize(dev, hd.Type);
    D3D12_DEPTH_STENCIL_VIEW_DESC view = {.Format = DXGI_FORMAT_D32_FLOAT,
                                          .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D,
                                          .Flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH};
    ID3D12Device_CreateDepthStencilView(dev, depth->image, NULL, depth->writable);
    D3D12_CPU_DESCRIPTOR_HANDLE tmp = {depth->writable.ptr +
                                       ID3D12Device_GetDescriptorHandleIncrementSize(dev, hd.Type)};
    ID3D12Device_CreateDepthStencilView(dev, depth->image, &view, tmp);
    ID3D12Device_CopyDescriptorsSimple(dev, 1, depth->read_only, tmp, hd.Type);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC read = *initial;
    read.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    OK(ID3D12Device_CreateGraphicsPipelineState(dev, &read, &IID_ID3D12PipelineState,
                                                (void **)&depth->read_pipeline));
    return 0;
}
static void depth_vertices(float vertices[9][7], int reversed) {
    for (unsigned i = 3; i < 9; i++)
        memcpy(vertices[i], vertices[i % 3], sizeof(vertices[i]));
    for (unsigned i = 0; i < 9; i++) {
        float z = i < 3 ? 0.25f : i < 6 ? 0.75f : 0.5f;
        vertices[i][2] = reversed ? 1 - z : z;
        vertices[i][3] = i < 6;
        vertices[i][4] = i < 3 || i >= 6;
    }
}
static void draw_depth(ID3D12GraphicsCommandList *list, struct depth_test *depth,
                       D3D12_CPU_DESCRIPTOR_HANDLE color, const D3D12_RECT *scissor) {
    D3D12_RECT left = *scissor;
    left.right = (scissor->right + 1) / 2;
    ID3D12GraphicsCommandList_ClearDepthStencilView(list, depth->writable, D3D12_CLEAR_FLAG_DEPTH, depth->clear,
                                                    0, 0, NULL);
    ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &left);
    ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
    ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, scissor);
    ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 3, 0);
    ID3D12GraphicsCommandList_OMSetRenderTargets(list, 0, NULL, FALSE, NULL);
    D3D12_RESOURCE_BARRIER b = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                .Transition = {.pResource = depth->image,
                                               .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                               .StateBefore = D3D12_RESOURCE_STATE_DEPTH_WRITE,
                                               .StateAfter = D3D12_RESOURCE_STATE_DEPTH_READ}};
    ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &b);
    ID3D12GraphicsCommandList_SetPipelineState(list, depth->read_pipeline);
    ID3D12GraphicsCommandList_OMSetRenderTargets(list, 1, &color, FALSE, &depth->read_only);
    ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
    ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 6, 0);
    ID3D12GraphicsCommandList_OMSetRenderTargets(list, 0, NULL, FALSE, NULL);
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_DEPTH_READ;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &b);
}
static void release_depth(struct depth_test *depth) {
    ID3D12PipelineState_Release(depth->read_pipeline);
    ID3D12DescriptorHeap_Release(depth->heap);
    ID3D12Resource_Release(depth->image);
}
