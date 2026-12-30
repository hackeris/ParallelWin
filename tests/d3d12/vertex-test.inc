struct draw_case {
    const char *label;
    unsigned texture, constant, index_bits, depth, geometry, bundle, root_cbv, default_cbv, shadow, indirect;
    enum blend_test blend;
    DXGI_FORMAT sample_format;
};
static const struct draw_case draw_cases[] = {
    {.label = "vertex"},
    {.label = "bundle", .bundle = 1},
    {.label = "bundle CBV", .bundle = 1, .constant = 2},
    {.label = "texture 1.0", .texture = 1},
    {.label = "texture 1.1", .texture = 2},
    {.label = "texture BGRX", .texture = 2, .sample_format = DXGI_FORMAT_B8G8R8X8_UNORM},
    {.label = "texture R8", .texture = 2, .sample_format = DXGI_FORMAT_R8_UNORM},
    {.label = "constant 1.0", .constant = 1},
    {.label = "constant 1.1", .constant = 2},
    {.label = "root CBV 1.0", .constant = 1, .root_cbv = 1},
    {.label = "root CBV 1.1", .constant = 2, .root_cbv = 1},
    {.label = "DEFAULT CBV 1.0", .constant = 1, .default_cbv = 1},
    {.label = "DEFAULT CBV 1.1", .constant = 2, .default_cbv = 1},
    {.label = "DEFAULT root CBV 1.0", .constant = 1, .root_cbv = 1, .default_cbv = 1},
    {.label = "DEFAULT root CBV 1.1", .constant = 2, .root_cbv = 1, .default_cbv = 1},
    {.label = "indexed16", .index_bits = 16},
    {.label = "indexed32", .index_bits = 32},
    {.label = "depth LESS", .depth = 1},
    {.label = "depth GREATER", .depth = 2},
    {.label = "blend alpha", .blend = BLEND_ALPHA},
    {.label = "blend add mask", .blend = BLEND_ADD_MASK},
    {.label = "blend dynamic", .blend = BLEND_DYNAMIC},
    {.label = "blend min max", .blend = BLEND_MIN_MAX},
    {.label = "DEFAULT vertex", .geometry = 1},
    {.label = "DEFAULT indexed16", .geometry = 1, .index_bits = 16},
    {.label = "DEFAULT indexed32", .geometry = 1, .index_bits = 32}};
static int vertex_test(ID3D12Device *dev, ID3D12CommandQueue *queue, const struct draw_case *test) {
    if (test->root_cbv && check_cbv_visibility(dev, test->constant))
        return 2;
    const char *label = test->label;
    int textured = test->texture, constant = test->constant, indexed = test->index_bits,
        with_depth = test->depth;
    int reversed = with_depth == 2;
    enum blend_test blend = test->blend;
    struct geometry_test geometry = {0};
    struct indirect_test indirect = {0};
    if (test->indirect && create_indirect(dev, &indirect, D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED, 0))
        return 2;
    struct bundle_test bundle = {0};
    struct depth_test depth = {0};
    struct shadow_test shadow = {0};
    struct index_test indices = {0};
    struct constant_test constants = {0};
    TRACE("test %s", label);
    struct sample_texture texture = {0};
    D3D12_ROOT_SIGNATURE_DESC rs = {.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
    ID3D12RootSignature *root = NULL;
    ID3D12PipelineState *pso = NULL;
    ID3D12CommandAllocator *allocator = NULL;
    ID3D12GraphicsCommandList *list = NULL;
    ID3D12Fence *fence = NULL;
    ID3D12DescriptorHeap *heap = NULL;
    ID3D12Resource *upload = NULL, *dest = NULL, *color[2] = {NULL, NULL};
    ID3DBlob *blob = NULL;
    if (constant) {
        OK(constant_signature(&blob, constant, test->root_cbv));
    } else if (textured) {
        OK(texture_signature(&blob, textured));
    } else {
        OK(serialize(&rs, D3D_ROOT_SIGNATURE_VERSION_1, &blob, NULL));
    }
    OK(ID3D12Device_CreateRootSignature(dev, 0, ID3D10Blob_GetBufferPointer(blob),
                                        ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature,
                                        (void **)&root));
    ID3D10Blob_Release(blob);
    D3D12_INPUT_ELEMENT_DESC layout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d = {.pRootSignature = root,
                                            .InputLayout = {layout, 2},
                                            .VS = {vertex_vs, sizeof(vertex_vs)},
                                            .PS = {vertex_ps, sizeof(vertex_ps)}};
    if (constant) {
        d.VS = (D3D12_SHADER_BYTECODE){constant_vs, sizeof(constant_vs)};
        d.PS = (D3D12_SHADER_BYTECODE){constant_ps, sizeof(constant_ps)};
    } else if (textured) {
        layout[1].SemanticName = "TEXCOORD";
        layout[1].Format = DXGI_FORMAT_R32G32_FLOAT;
        d.VS = (D3D12_SHADER_BYTECODE){texture_vs, sizeof(texture_vs)};
        d.PS = (D3D12_SHADER_BYTECODE){texture_ps, sizeof(texture_ps)};
    }
    d.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    if (blend || reversed)
        set_blend(&d.BlendState, blend ? blend : BLEND_ALPHA);
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_BACK;
    d.RasterizerState.DepthClipEnable = TRUE;
    d.SampleMask = ~0u;
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1;
    d.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1;
    if (with_depth) {
        d.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        d.DepthStencilState.DepthEnable = TRUE;
        d.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        d.DepthStencilState.DepthFunc = reversed ? D3D12_COMPARISON_FUNC_GREATER : D3D12_COMPARISON_FUNC_LESS;
    }
    OK(ID3D12Device_CreateGraphicsPipelineState(dev, &d, &IID_ID3D12PipelineState, (void **)&pso));
    OK(ID3D12Device_CreateCommandAllocator(dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator,
                                           (void **)&allocator));
    OK(ID3D12Device_CreateCommandList(dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, pso,
                                      &IID_ID3D12GraphicsCommandList, (void **)&list));
    OK(ID3D12GraphicsCommandList_Close(list));
    OK(ID3D12CommandAllocator_Reset(allocator));
    OK(ID3D12GraphicsCommandList_Reset(list, allocator, test->bundle ? NULL : pso));
    OK(ID3D12Device_CreateFence(dev, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&fence));
    HANDLE event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!event)
        return 2;
    D3D12_DESCRIPTOR_HEAP_DESC hd = {.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 2};
    OK(ID3D12Device_CreateDescriptorHeap(dev, &hd, &IID_ID3D12DescriptorHeap, (void **)&heap));
    D3D12_CPU_DESCRIPTOR_HANDLE h = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(heap);
    const unsigned stride = ID3D12Device_GetDescriptorHandleIncrementSize(dev, hd.Type);
    const UINT w = 37, height = 23;
    D3D12_HEAP_PROPERTIES hp = {.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    D3D12_RESOURCE_DESC image = {.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                 .Width = w,
                                 .Height = height,
                                 .DepthOrArraySize = 1,
                                 .MipLevels = 1,
                                 .Format = d.RTVFormats[0],
                                 .SampleDesc = {1, 0},
                                 .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
                                 .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
    for (unsigned i = 0; i < 2; ++i) {
        OK(ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &image,
                                                D3D12_RESOURCE_STATE_RENDER_TARGET, NULL, &IID_ID3D12Resource,
                                                (void **)&color[i]));
        D3D12_CPU_DESCRIPTOR_HANDLE r = {h.ptr + i * stride};
        ID3D12Device_CreateRenderTargetView(dev, color[i], NULL, r);
    }
    D3D12_TEXTURE_COPY_LOCATION dst = {.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    UINT64 bytes = 0;
    ID3D12Device_GetCopyableFootprints(dev, &image, 0, 1, 0, &dst.PlacedFootprint, NULL, NULL, &bytes);
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC buffer = {.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                  .Width = bytes,
                                  .Height = 1,
                                  .DepthOrArraySize = 1,
                                  .MipLevels = 1,
                                  .SampleDesc = {1, 0},
                                  .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    OK(ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &buffer,
                                            D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                            (void **)&dest));
    dst.pResource = dest;
    float vertices[9][7] = {{-1, 1, 0, 1, 1, 0, 1}, {3, 1, 0, 1, 1, 0, 1}, {-1, -3, 0, 1, 1, 0, 1}};
    if (blend)
        for (unsigned i = 0; i < 3; ++i)
            vertices[i][6] = blend == BLEND_DYNAMIC ? 0.0f : 64.0f / 255.0f;
    if (test->shadow) {
        if (create_shadow(dev, &shadow, image, d))
            return 2;
        for (unsigned i = 0; i < 3; ++i)
            vertices[i][2] = 0.25f;
    }
    if (with_depth) {
        depth_vertices(vertices, reversed);
        if (create_depth(dev, &depth, &image, &d, reversed))
            return 2;
    }
    if (indexed) {
        quad_vertices(vertices);
        if (create_indices(dev, &indices, indexed == 32))
            return 2;
    }
    if (textured)
        for (unsigned i = 0; i < 3; i++) {
            vertices[i][3] = i == 1 ? 2 : 0;
            vertices[i][4] = i == 2 ? 2 : 0;
        }
    hp.Type = D3D12_HEAP_TYPE_UPLOAD;
    buffer.Width = indexed || with_depth ? sizeof(vertices) : 3 * sizeof(vertices[0]);
    OK(ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &buffer,
                                            D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource,
                                            (void **)&upload));
    D3D12_RANGE none = {0, 0};
    void *data = NULL;
    OK(ID3D12Resource_Map(upload, 0, &none, &data));
    memcpy(data, vertices, (SIZE_T)buffer.Width);
    if (constant != 2)
        ID3D12Resource_Unmap(upload, 0, NULL);
    if (constant && create_constant(dev, &constants, constant, test->root_cbv, test->default_cbv))
        return 2;
    D3D12_VERTEX_BUFFER_VIEW vb = {ID3D12Resource_GetGPUVirtualAddress(upload), (UINT)buffer.Width,
                                   sizeof(vertices[0])};
    if (test->geometry && create_geometry(dev, &geometry, &vb, &indices))
        return 2;
    D3D12_VIEWPORT vp = {0, 0, w, height, 0, 1};
    D3D12_RECT sc = {1, 1, w - 1, height - 1};
    h.ptr += stride;
    int reinterpret = test->sample_format == DXGI_FORMAT_R8G8B8A8_TYPELESS ||
                      test->sample_format == DXGI_FORMAT_B8G8R8A8_TYPELESS;
    unsigned errors = 0;
    unsigned frames = constant || indexed || with_depth || test->geometry || test->shadow || reinterpret ? 3 : 1;
    for (unsigned frame = 0; frame < frames; frame++) {
        if (test->geometry && indexed == 32 && frame) {
            if (frame == 1) {
                /* Overwrite just one staging index with an invalid value.
                 * No GPU copy occurs, so the original DEFAULT indices must
                 * still pass validation and produce the original pixels. */
                D3D12_RANGE written = {108, 112};
                memset(indices.mapped + written.Begin, 0xff, 4);
                ID3D12Resource_Unmap(indices.upload, 0, &written);
            } else {
                OK(ID3D12Resource_Map(indices.upload, 0, &none, (void **)&indices.mapped));
                set_indices(&indices, 1);
                ID3D12Resource_Unmap(indices.upload, 0, NULL);
            }
            indices.mapped = NULL;
        } else if (indices.mapped)
            set_indices(&indices, frame);
        if (constant)
            update_constant(dev, &constants, constant, frame);
        if (!frame || constant == 2 || test->geometry || reinterpret) {
            if (frame) {
                OK(ID3D12CommandAllocator_Reset(allocator));
                OK(ID3D12GraphicsCommandList_Reset(list, allocator, test->bundle ? NULL : pso));
            }
            /* Populate DATA_STATIC buffers before binding. With volatile
             * 1.0 data the copy can occur after setting the root argument. */
            if (constants.local && constant == 2)
                load_constants(list, constants.local, constants.upload, constants.offset, 8 * sizeof(float));
            if (test->geometry)
                upload_geometry(list, &geometry, upload, vb.SizeInBytes, &indices, frame);
            ID3D12GraphicsCommandList_SetGraphicsRootSignature(list, root);
            if (test->root_cbv) {
                ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(list, 0, constants.address);
                ID3D12GraphicsCommandList_SetGraphicsRootSignature(list, root);
            } else if (constant) {
                ID3D12GraphicsCommandList_SetDescriptorHeaps(list, 1, &constants.heap);
                ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(list, 0, constants.handle);
            }
            if (constants.local && constant == 1)
                load_constants(list, constants.local, constants.upload, constants.offset, 8 * sizeof(float));
            if (textured && !test->shadow && !frame &&
                prepare_texture(dev, list, &texture, textured, test->sample_format))
                return 2;
            if (reinterpret && frame &&
                bind_sample_view(dev, list, &texture, test->sample_format, HEAP_COUNT - 1, frame == 1))
                return 2;
            ID3D12GraphicsCommandList_RSSetViewports(list, 1, &vp);
            ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &sc);
            ID3D12GraphicsCommandList_OMSetRenderTargets(list, 1, &h, FALSE,
                                                         with_depth ? &depth.writable : NULL);
            FLOAT blue[] = {0, 0, 1, 1};
            ID3D12GraphicsCommandList_ClearRenderTargetView(list, h, blue, 0, NULL);
            if (!test->bundle) {
                ID3D12GraphicsCommandList_IASetPrimitiveTopology(list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                ID3D12GraphicsCommandList_IASetVertexBuffers(list, 0, 1, &vb);
            }
            if (test->bundle) {
                if (draw_bundle(dev, list, &bundle, root, pso, &vb, sc, &constants, frame))
                    return 2;
            } else if (blend == BLEND_DYNAMIC)
                draw_dynamic_blend(list, &sc);
            else if (test->shadow)
                draw_shadow(list, &shadow, pso, h, sc);
            else if (with_depth)
                draw_depth(list, &depth, h, &sc);
            else if (test->indirect) {
                ID3D12GraphicsCommandList_IASetIndexBuffer(list, &indices.view);
                execute_indirect(list, &indirect, test_indirect_count);
                ID3D12GraphicsCommandList_IASetIndexBuffer(list, NULL);
            } else if (test->geometry && indexed && frame == 1) {
                /* Splitting the draw changes the two index windows. The
                 * previous frame's cached bounds cannot hide stale data. */
                ID3D12GraphicsCommandList_IASetIndexBuffer(list, &indices.view);
                ID3D12GraphicsCommandList_DrawIndexedInstanced(list, 3, 2, 3, indices.base, 7);
                ID3D12GraphicsCommandList_DrawIndexedInstanced(list, 3, 2, 6, indices.base, 7);
            } else if (indexed)
                draw_indices(list, &indices);
            else
                ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
            if (geometry.read) {
                unsigned step = indexed / 8;
                ID3D12GraphicsCommandList_CopyBufferRegion(list, geometry.read, 16, geometry.buffer,
                                                           IB_OFFSET + 3 * step, 6 * step);
            }
            D3D12_RESOURCE_BARRIER b = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                        .Transition = {.pResource = color[1],
                                                       .Subresource = 0,
                                                       .StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET,
                                                       .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
            ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &b);
            D3D12_TEXTURE_COPY_LOCATION src = {.pResource = color[1],
                                               .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
            ID3D12GraphicsCommandList_CopyTextureRegion(list, &dst, 0, 0, 0, &src, NULL);
            if (frames > 1) {
                b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
                b.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
                ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &b);
            }
            OK(ID3D12GraphicsCommandList_Close(list));
        }
        UINT64 fence_value = frame + 1;
        if (test->indirect)
            write_indexed_indirect(&indirect, indices.base, frame);
        OK(ID3D12Fence_SetEventOnCompletion(fence, fence_value, event));
        if (WaitForSingleObject(event, 0) != WAIT_TIMEOUT) {
            TRACE("FAIL premature event");
            return 2;
        }
        ID3D12CommandList *cmd = (ID3D12CommandList *)list;
        ID3D12CommandQueue_ExecuteCommandLists(queue, 1, &cmd);
        OK(ID3D12CommandQueue_Signal(queue, fence, fence_value));
        if (WaitForSingleObject(event, 5000) != WAIT_OBJECT_0 ||
            ID3D12Fence_GetCompletedValue(fence) != fence_value) {
            TRACE("FAIL async event");
            return 2;
        }
        OK(ID3D12Fence_SetEventOnCompletion(fence, fence_value, event));
        if (WaitForSingleObject(event, 1000) != WAIT_OBJECT_0) {
            TRACE("FAIL completed event");
            return 2;
        }
        OK(ID3D12Fence_SetEventOnCompletion(fence, fence_value, NULL));

        if (test->geometry && !frame) {
            ID3D12Resource_Release(upload);
            upload = NULL;
            if (indexed == 16) {
                ID3D12Resource_Release(indices.upload);
                indices.upload = NULL;
            }
        }
        if (geometry.read && check_geometry(&geometry, &indices, frame))
            return 2;
        D3D12_RANGE read = {0, (SIZE_T)bytes};
        OK(ID3D12Resource_Map(dest, 0, &read, &data));

        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < w; ++x) {
                uint32_t value = ((const uint32_t *)data)[y * (dst.PlacedFootprint.Footprint.RowPitch / 4) + x];
                uint32_t expected = (!x || !y || x == w - 1 || y == height - 1) ? 0xffff0000u : 0xff00ffffu;
                if ((indexed == 32 || test->indirect) && frame == (test->geometry ? 2u : 1u) && x && y &&
                    x < w - 1 && y < height - 1)
                    expected = 0xffffff00u;
                if (test->indirect && test_indirect_count && frame == 2)
                    expected = 0xffff0000u;
                if (with_depth && x >= w / 2 && y && x < w - 1 && y < height - 1)
                    expected = 0xff00ff00u;
                if (blend && x && y && x < w - 1 && y < height - 1)
                    expected = blend_color(blend, x, w);
                if (constant && x && y && x < w - 1 && y < height - 1)
                    expected = constant_color(frame, x, w);
                if (textured && x && y && x < w - 1 && y < height - 1)
                    expected = test->shadow ? (x < w / 2 ? 0xff000040u : 0xff0000bfu)
                                            : texel(test->sample_format, (2 * x + 1) * TEX_WIDTH / (2 * w),
                                                    (2 * y + 1) * TEX_HEIGHT / (2 * height));
                /* Sampling the same 128-valued channel through an sRGB view
                 * yields 55 in the linear UNORM target. */
                if (reinterpret && frame == 1 && x && y && x < w - 1 && y < height - 1)
                    expected = (expected & 0xffff00ffu) | (55u << 8);
                if (value != expected && !errors)
                    TRACE("first mismatch frame=%u x=%u y=%u value=%08x expected=%08x", frame, x, y, value,
                          expected);
                errors += value != expected;
            }
        ID3D12Resource_Unmap(dest, 0, &none);
    }
    CloseHandle(event);
    TRACE("%s %s size=%ux%u errors=%u RTV stride=%u fence=async+ready+null frames=%u", label,
          errors ? "FAIL" : "PASS", w, height, errors, stride, frames);
    ID3D12GraphicsCommandList_Release(list);
    if (test->bundle)
        release_bundle(&bundle);
    if (with_depth)
        release_depth(&depth);
    if (indexed)
        release_indices(&indices);
    if (test->indirect)
        release_indirect(&indirect);
    if (constant)
        release_constant(&constants);
    if (constant == 2)
        ID3D12Resource_Unmap(upload, 0, &none);
    if (test->shadow)
        release_shadow(&shadow);
    else if (textured)
        release_texture(&texture);
    ID3D12CommandAllocator_Release(allocator);
    ID3D12Resource_Release(color[1]);
    ID3D12Resource_Release(color[0]);
    ID3D12Resource_Release(dest);
    if (geometry.read)
        ID3D12Resource_Release(geometry.read);
    if (geometry.intermediate)
        ID3D12Resource_Release(geometry.intermediate);
    if (geometry.buffer)
        ID3D12Resource_Release(geometry.buffer);
    if (upload)
        ID3D12Resource_Release(upload);
    ID3D12DescriptorHeap_Release(heap);
    ID3D12Fence_Release(fence);
    ID3D12PipelineState_Release(pso);
    ID3D12RootSignature_Release(root);
    return !!errors;
}
