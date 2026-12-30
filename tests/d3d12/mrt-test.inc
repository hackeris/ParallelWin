/* First draw on the left using shared blending. A second draw covers both
 * halves but depth testing keeps its independent masks on the right. */
static int mrt_test(ID3D12Device *dev, ID3D12CommandQueue *queue, int srgb, int bgrx) {
    TRACE("test multiple render targets srgb=%d bgrx=%d", srgb, bgrx);
    enum { width = 32, height = 16, stride = 256, attachment_size = height * stride };
    const DXGI_FORMAT formats[] = {DXGI_FORMAT_R8G8B8A8_UNORM,
                                   bgrx ? DXGI_FORMAT_B8G8R8X8_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM};
    ID3D12RootSignature *root = NULL;
    ID3DBlob *blob = NULL;
    /* The same shader can run with a larger signature. Neither stage reads
     * constants, so no command needs to set the extra vertex b0. */
    D3D12_ROOT_PARAMETER unused = {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV,
                                   .ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX};
    D3D12_ROOT_SIGNATURE_DESC signature = {0};
    if (srgb) {
        signature.NumParameters = 1;
        signature.pParameters = &unused;
    }
    OK(serialize(&signature, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, NULL));
    OK(ID3D12Device_CreateRootSignature(dev, 0, ID3D10Blob_GetBufferPointer(blob),
                                        ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature,
                                        (void **)&root));
    ID3D10Blob_Release(blob);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC p = {.pRootSignature = root,
                                            .VS = {mrt_vs, sizeof(mrt_vs)},
                                            .PS = {mrt_ps, sizeof(mrt_ps)},
                                            .SampleMask = ~0u,
                                            .PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE,
                                            .NumRenderTargets = 2,
                                            .RTVFormats = {formats[0], formats[1]},
                                            .SampleDesc = {1, 0},
                                            .DSVFormat = DXGI_FORMAT_D32_FLOAT};
    if (srgb) {
        p.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        p.RTVFormats[1] = bgrx ? DXGI_FORMAT_B8G8R8X8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    }
    p.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    p.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    p.RasterizerState.DepthClipEnable = TRUE;
    p.DepthStencilState.DepthEnable = TRUE;
    p.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    p.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    p.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    set_blend(&p.BlendState, BLEND_ALPHA);
    if (bgrx) {
        /* Both clear values have alpha zero. A shared equation must still
         * see destination alpha one on the X8 attachment alone. */
        p.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_DEST_ALPHA;
        p.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_INV_DEST_ALPHA;
    }
    ID3D12PipelineState *shared = NULL;
    OK(ID3D12Device_CreateGraphicsPipelineState(dev, &p, &IID_ID3D12PipelineState, (void **)&shared));
    p.BlendState.RenderTarget[1] = p.BlendState.RenderTarget[0];
    p.BlendState.RenderTarget[1].RenderTargetWriteMask =
        D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_ALPHA;
    set_blend(&p.BlendState, BLEND_ADD_MASK);
    D3D12_RESOURCE_DESC d = {.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                             .Width = width,
                             .Height = height,
                             .MipLevels = 1,
                             .DepthOrArraySize = 1,
                             .SampleDesc = {1, 0},
                             .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
    struct depth_test depth = {0};
    if (create_depth(dev, &depth, &d, &p, 0))
        return 2;

    ID3D12DescriptorHeap *heap = NULL;
    D3D12_DESCRIPTOR_HEAP_DESC hd = {.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 3};
    OK(ID3D12Device_CreateDescriptorHeap(dev, &hd, &IID_ID3D12DescriptorHeap, (void **)&heap));
    D3D12_CPU_DESCRIPTOR_HANDLE views[2] = {ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(heap)};
    UINT step = ID3D12Device_GetDescriptorHandleIncrementSize(dev, hd.Type);
    views[1].ptr = views[0].ptr + 2 * step;
    D3D12_CPU_DESCRIPTOR_HANDLE next = {views[0].ptr + step};
    ID3D12Resource *color[2] = {0}, *read = NULL;
    D3D12_HEAP_PROPERTIES props = {
        .Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    for (unsigned i = 0; i < 2; ++i) {
        d.Format = formats[i];
        OK(ID3D12Device_CreateCommittedResource(dev, &props, D3D12_HEAP_FLAG_NONE, &d,
                                                D3D12_RESOURCE_STATE_RENDER_TARGET, NULL, &IID_ID3D12Resource,
                                                (void **)&color[i]));
        D3D12_RENDER_TARGET_VIEW_DESC view = {.Format = p.RTVFormats[i],
                                              .ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D};
        ID3D12Device_CreateRenderTargetView(dev, color[i], srgb ? &view : NULL, views[i]);
    }
    ID3D12Device_CopyDescriptors(dev, 1, &next, NULL, 1, views + 1, NULL, hd.Type);
    props.Type = D3D12_HEAP_TYPE_READBACK;
    d = (D3D12_RESOURCE_DESC){.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                              .Width = 2 * attachment_size,
                              .Height = 1,
                              .DepthOrArraySize = 1,
                              .MipLevels = 1,
                              .SampleDesc = {1, 0},
                              .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    OK(ID3D12Device_CreateCommittedResource(dev, &props, D3D12_HEAP_FLAG_NONE, &d,
                                            D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                            (void **)&read));
    ID3D12GraphicsCommandList *list = NULL;
    ID3D12CommandAllocator *allocator = NULL;
    ID3D12Fence *fence = NULL;
    OK(ID3D12Device_CreateCommandAllocator(dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator,
                                           (void **)&allocator));
    OK(ID3D12Device_CreateCommandList(dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, shared,
                                      &IID_ID3D12GraphicsCommandList, (void **)&list));
    OK(ID3D12Device_CreateFence(dev, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&fence));
    D3D12_VIEWPORT viewport = {0, 0, width, height, 0, 1};
    D3D12_RECT clip = {0, 0, width / 2, height};
    FLOAT blue[] = {0, 0, 1, !bgrx}, green[] = {0, 1, 0, !bgrx};
    ID3D12GraphicsCommandList_ClearRenderTargetView(list, views[0], blue, 0, NULL);
    ID3D12GraphicsCommandList_ClearRenderTargetView(list, views[1], green, 0, NULL);
    ID3D12GraphicsCommandList_ClearDepthStencilView(list, depth.writable, D3D12_CLEAR_FLAG_DEPTH, depth.clear,
                                                    0, 0, NULL);
    ID3D12GraphicsCommandList_SetGraphicsRootSignature(list, root);
    ID3D12GraphicsCommandList_RSSetViewports(list, 1, &viewport);
    ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &clip);
    ID3D12GraphicsCommandList_IASetPrimitiveTopology(list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D12GraphicsCommandList_OMSetRenderTargets(list, 2, views, FALSE, &depth.writable);
    ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
    ID3D12GraphicsCommandList_OMSetRenderTargets(list, 0, NULL, FALSE, NULL);
    transition_region(list, depth.image, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_DEPTH_READ);
    ID3D12GraphicsCommandList_SetPipelineState(list, depth.read_pipeline);
    clip.right = width;
    ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &clip);
    D3D12_CPU_DESCRIPTOR_HANDLE first = views[0];
    ID3D12GraphicsCommandList_OMSetRenderTargets(list, 2, &first, TRUE, &depth.read_only);
    ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
    ID3D12GraphicsCommandList_OMSetRenderTargets(list, 0, NULL, FALSE, NULL);
    transition_region(list, depth.image, D3D12_RESOURCE_STATE_DEPTH_READ, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    for (unsigned i = 0; i < 2; ++i) {
        transition_region(list, color[i], D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION out =
                                        region_footprint(read, formats[i], i * attachment_size, width, height),
                                    img = {.pResource = color[i]};
        ID3D12GraphicsCommandList_CopyTextureRegion(list, &out, 0, 0, 0, &img, NULL);
        transition_region(list, color[i], D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    }
    OK(ID3D12GraphicsCommandList_Close(list));
    /* The captured CPU descriptors must survive post-recording overwrites. */
    ID3D12Device_CreateRenderTargetView(dev, color[0], NULL, next);
    ID3D12Device_CreateRenderTargetView(dev, color[0], NULL, views[1]);
    unsigned errors = 0;
    for (unsigned frame = 0; frame < 2; ++frame) {
        ID3D12CommandList *cmd = (ID3D12CommandList *)list;
        ID3D12CommandQueue_ExecuteCommandLists(queue, 1, &cmd);
        OK(ID3D12CommandQueue_Signal(queue, fence, frame + 1));
        OK(ID3D12Fence_SetEventOnCompletion(fence, frame + 1, NULL));
        D3D12_RANGE range = {0, 2 * attachment_size};
        uint32_t *actual = NULL;
        OK(ID3D12Resource_Map(read, 0, &range, (void **)&actual));
        const uint32_t linear[2][2] = {{0xffaa5555, 0xaaff00ff}, {0xffaa55aa, 0xffaaff00}};
        /* sRGB encodes one third as 156 and two thirds as 213. Alpha
         * remains linear, including independent writes on the right. */
        const uint32_t encoded[2][2] = {{0xffd59c9c, 0xaaff00ff}, {0xffd59cd5, 0xffd5ff00}};
        const uint32_t missing_alpha[2][2] = {{0x55ff0000, 0x00ff00ff}, {0x00ff00ff, 0x00ffff00}};
        const uint32_t (*expected)[2] = bgrx ? missing_alpha : srgb ? encoded : linear;
        for (unsigned i = 0; i < 2; ++i) {
            const uint32_t *data = actual + i * attachment_size / 4;
            TRACE("MRT frame=%u format=%u left=%08x right=%08x", frame, (unsigned)p.RTVFormats[i], data[0],
                  data[width - 1]);
            for (unsigned y = 0; y < height; ++y)
                for (unsigned x = 0; x < width; ++x) {
                    uint32_t actual_pixel = data[y * stride / 4 + x], ref = expected[i][x >= width / 2];
                    int mismatch = !(bgrx && i == 1) && actual_pixel >> 24 != ref >> 24;
                    for (unsigned shift = 0; shift < 24; shift += 8) {
                        int delta = (int)((actual_pixel >> shift) & 255) - (int)((ref >> shift) & 255);
                        mismatch |= delta < -srgb || delta > srgb;
                    }
                    errors += mismatch;
                }
        }
        D3D12_RANGE none = {0, 0};
        ID3D12Resource_Unmap(read, 0, &none);
    }
    TRACE("MRT%s%s %s pixels=%u errors=%u", srgb ? " sRGB" : "", bgrx ? " BGRX" : "", errors ? "FAIL" : "PASS",
          4u * width * height, errors);
    ID3D12GraphicsCommandList_Release(list);
    ID3D12CommandAllocator_Release(allocator);
    ID3D12Fence_Release(fence);
    for (unsigned i = 0; i < 2; ++i)
        ID3D12Resource_Release(color[i]);
    ID3D12Resource_Release(read);
    ID3D12DescriptorHeap_Release(heap);
    release_depth(&depth);
    ID3D12PipelineState_Release(shared);
    ID3D12RootSignature_Release(root);
    return errors ? 2 : 0;
}
