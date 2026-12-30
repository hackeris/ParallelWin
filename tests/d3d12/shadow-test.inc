/* --shadow builds a typeless image, renders depth using a pipeline
 * without a pixel stage, then samples it from the regular texture PS.
 * The geometry, root signature and output readback come from vertex_test. */
static int test_shadow;
struct shadow_test {
    ID3D12Resource *depth;
    ID3D12DescriptorHeap *dsv, *views;
    D3D12_CPU_DESCRIPTOR_HANDLE writable;
    D3D12_GPU_DESCRIPTOR_HANDLE empty, sampled;
    ID3D12PipelineState *pipeline;
};
static int create_shadow(ID3D12Device *dev, struct shadow_test *s, D3D12_RESOURCE_DESC d,
                         D3D12_GRAPHICS_PIPELINE_STATE_DESC p) {
    D3D12_FEATURE_DATA_FORMAT_SUPPORT f = {.Format = DXGI_FORMAT_R32_TYPELESS};
    OK(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_FORMAT_SUPPORT, &f, sizeof(f)));
    if (!(f.Support1 & D3D12_FORMAT_SUPPORT1_TEXTURE2D))
        return 2;
    f.Format = DXGI_FORMAT_R32_FLOAT;
    OK(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_FORMAT_SUPPORT, &f, sizeof(f)));
    if (!(f.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE))
        return 2;
    d.Format = DXGI_FORMAT_R32_TYPELESS;
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    D3D12_RESOURCE_ALLOCATION_INFO info = ID3D12Device_GetResourceAllocationInfo(dev, 0, 1, &d);
    if (!info.SizeInBytes || info.SizeInBytes == UINT64_MAX)
        return 2;
    D3D12_HEAP_PROPERTIES hp = {.CreationNodeMask = 1, .VisibleNodeMask = 1, .Type = D3D12_HEAP_TYPE_DEFAULT};
    D3D12_CLEAR_VALUE clear = {.Format = DXGI_FORMAT_D32_FLOAT, .DepthStencil = {0.75f, 0}};
    OK(ID3D12Device_CreateCommittedResource(dev, &hp, 0, &d, D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear,
                                            &IID_ID3D12Resource, (void **)&s->depth));
    D3D12_DESCRIPTOR_HEAP_DESC hd = {.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV, .NumDescriptors = 1};
    OK(ID3D12Device_CreateDescriptorHeap(dev, &hd, &IID_ID3D12DescriptorHeap, (void **)&s->dsv));
    s->writable = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(s->dsv);
    D3D12_DEPTH_STENCIL_VIEW_DESC depth = {.Format = DXGI_FORMAT_D32_FLOAT,
                                           .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D};
    ID3D12Device_CreateDepthStencilView(dev, s->depth, &depth, s->writable);
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = 2;
    ID3D12DescriptorHeap *cpu = NULL;
    OK(ID3D12Device_CreateDescriptorHeap(dev, &hd, &IID_ID3D12DescriptorHeap, (void **)&cpu));
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    OK(ID3D12Device_CreateDescriptorHeap(dev, &hd, &IID_ID3D12DescriptorHeap, (void **)&s->views));
    UINT stride = ID3D12Device_GetDescriptorHandleIncrementSize(dev, hd.Type);
    D3D12_CPU_DESCRIPTOR_HANDLE target = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(s->views);
    D3D12_CPU_DESCRIPTOR_HANDLE source = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(cpu);
    D3D12_SHADER_RESOURCE_VIEW_DESC srv = {.Format = DXGI_FORMAT_R8G8B8A8_UNORM,
                                           .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
                                           .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                                           .Texture2D = {.MipLevels = 1}};
    ID3D12Device_CreateShaderResourceView(dev, NULL, &srv, source);
    srv.Format = DXGI_FORMAT_R32_FLOAT;
    ID3D12Device_CreateShaderResourceView(dev, s->depth, &srv,
                                          ((D3D12_CPU_DESCRIPTOR_HANDLE){source.ptr + stride}));
    ID3D12Device_CopyDescriptorsSimple(dev, 2, target, source, hd.Type);
    ID3D12DescriptorHeap_Release(cpu);
    OK(ID3D12Device_GetDeviceRemovedReason(dev));
    s->empty = ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(s->views);
    s->sampled.ptr = s->empty.ptr + stride;
    p.DSVFormat = DXGI_FORMAT_D32_FLOAT;
    p.DepthStencilState.DepthEnable = TRUE;
    p.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    p.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    p.PS = (D3D12_SHADER_BYTECODE){0};
    p.RTVFormats[0] = DXGI_FORMAT_UNKNOWN;
    p.NumRenderTargets = 0;
    OK(ID3D12Device_CreateGraphicsPipelineState(dev, &p, &IID_ID3D12PipelineState, (void **)&s->pipeline));
    return 0;
}
static void draw_shadow(ID3D12GraphicsCommandList *list, const struct shadow_test *s,
                        ID3D12PipelineState *color, D3D12_CPU_DESCRIPTOR_HANDLE output, D3D12_RECT scissor) {
    ID3D12GraphicsCommandList_SetDescriptorHeaps(list, 1, &s->views);
    ID3D12GraphicsCommandList_SetPipelineState(list, s->pipeline);
    ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(list, 0, s->empty);
    ID3D12GraphicsCommandList_OMSetRenderTargets(list, 0, NULL, FALSE, &s->writable);
    ID3D12GraphicsCommandList_ClearDepthStencilView(list, s->writable, D3D12_CLEAR_FLAG_DEPTH, 0.75f, 0, 0,
                                                    NULL);
    D3D12_RECT left = scissor;
    left.right = (scissor.right + 1) / 2;
    ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &left);
    ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
    ID3D12GraphicsCommandList_OMSetRenderTargets(list, 1, &output, FALSE, NULL);
    transition_region(list, s->depth, D3D12_RESOURCE_STATE_DEPTH_WRITE,
                      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    ID3D12GraphicsCommandList_SetPipelineState(list, color);
    ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(list, 0, s->sampled);
    ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &scissor);
    ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
    transition_region(list, s->depth, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                      D3D12_RESOURCE_STATE_DEPTH_WRITE);
}
static void release_shadow(struct shadow_test *s) {
    ID3D12PipelineState_Release(s->pipeline);
    ID3D12DescriptorHeap_Release(s->views);
    ID3D12DescriptorHeap_Release(s->dsv);
    ID3D12Resource_Release(s->depth);
}
