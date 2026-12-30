/* Exercise each layout with static samplers and with a sampler heap. Rebind every descriptor
 * after each root-signature switch, even when returning to the first PSO. */
enum pair_layout {
    SEPARATE_VIEWS,
    ADJACENT_VIEWS,
    MIXED_VIEWS,
    JOINED_VIEWS,
    INTERLEAVED_VIEWS,
    ROOT_MATERIAL,
    TABLE_MATERIAL,
    PAIR_LAYOUTS
};
struct pair_pipeline {
    ID3D12RootSignature *root;
    ID3D12PipelineState *pso;
};
static int pair_pipeline(ID3D12Device *dev, struct pair_pipeline *out, enum pair_layout layout, int dynamic) {
    D3D12_STATIC_SAMPLER_DESC samplers[2] = {0};
    for (unsigned i = 0; i < 2; ++i) {
        D3D12_STATIC_SAMPLER_DESC *s = samplers + i;
        s->ShaderRegister = i;
        s->ShaderVisibility =
            layout == MIXED_VIEWS ? D3D12_SHADER_VISIBILITY_ALL : D3D12_SHADER_VISIBILITY_PIXEL;
        s->Filter = (i == (layout == SEPARATE_VIEWS ? 0 : 1)) ? D3D12_FILTER_MIN_MAG_MIP_POINT
                                                              : D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        s->AddressU = s->AddressV = s->AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        s->ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
        s->MaxLOD = D3D12_FLOAT32_MAX;
    }
    ID3DBlob *blob = NULL;
    /* CBV followed by two Texture2D views in one table, first with a
     * version 1.0 appended range, then an explicit offset in version 1.1. */
    if (layout == JOINED_VIEWS && !dynamic) {
        D3D12_DESCRIPTOR_RANGE ranges[2] = {
            {D3D12_DESCRIPTOR_RANGE_TYPE_CBV, 1, 0, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND},
            {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND}};
        D3D12_ROOT_PARAMETER p = {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                                  .DescriptorTable = {2, ranges},
                                  .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL};
        D3D12_ROOT_SIGNATURE_DESC desc = {1, &p, 2, samplers};
        OK(serialize(&desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, NULL));
    } else if (layout == JOINED_VIEWS) {
        D3D12_DESCRIPTOR_RANGE1 ranges[3] = {
            {D3D12_DESCRIPTOR_RANGE_TYPE_CBV, 1, 0, 0, D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE, 0},
            {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE, 1},
            {D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 2, 0, 0, D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE,
             0}};
        D3D12_ROOT_PARAMETER1 p[2] = {{.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                                       .DescriptorTable = {2, ranges},
                                       .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL},
                                      {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                                       .DescriptorTable = {1, ranges + 2},
                                       .ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL}};
        D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc = {.Version = D3D_ROOT_SIGNATURE_VERSION_1_1,
                                                    .Desc_1_1 = {2, p}};
        OK(serialize_versioned(&desc, &blob, NULL));
    } else if (layout == INTERLEAVED_VIEWS) {
        /* The non-leading CBV has a private upload range, so none of the
         * other strips can accidentally make its contents visible. */
        D3D12_DESCRIPTOR_RANGE ranges[] = {
            {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0},
            {D3D12_DESCRIPTOR_RANGE_TYPE_CBV, 1, 0, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND},
            {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1, 0, 2},
            {D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 2, 0, 0, 0},
        };
        D3D12_ROOT_PARAMETER p[] = {{.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                                     .DescriptorTable = {3, ranges},
                                     .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL},
                                    {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                                     .DescriptorTable = {1, ranges + 3},
                                     .ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL}};
        D3D12_ROOT_SIGNATURE_DESC desc = {dynamic ? 2u : 1u, p, dynamic ? 0u : 2u, dynamic ? NULL : samplers};
        OK(serialize(&desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, NULL));
    } else if (layout == ROOT_MATERIAL || layout == TABLE_MATERIAL) {
        /* b0 is a vertex CBV and either a one-word root constant or a
         * different pixel CBV. The heap ends at the last slot of t0..127. */
        D3D12_DESCRIPTOR_RANGE ranges[] = {
            {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 128, 0, 0, 0},
            {D3D12_DESCRIPTOR_RANGE_TYPE_CBV, 1, 0, 0, 0},
            {D3D12_DESCRIPTOR_RANGE_TYPE_CBV, 1, 0, 0, 0},
            {D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 2, 0, 0, 0},
        };
        D3D12_ROOT_PARAMETER p[4] = {0};
        for (unsigned i = 0; i < 4; ++i) {
            p[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            p[i].ShaderVisibility = i == 1 ? D3D12_SHADER_VISIBILITY_VERTEX : D3D12_SHADER_VISIBILITY_PIXEL;
            p[i].DescriptorTable = (D3D12_ROOT_DESCRIPTOR_TABLE){1, ranges + i};
        }
        if (layout == ROOT_MATERIAL) {
            p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
            p[2].Constants = (D3D12_ROOT_CONSTANTS){0, 0, 1};
        }
        D3D12_ROOT_SIGNATURE_DESC desc = {dynamic ? 4u : 3u, p, dynamic ? 0u : 2u, dynamic ? NULL : samplers};
        if (!dynamic) {
            /* Overlapping b0 is invalid. A 129-entry interval can be
             * serialized, but exceeds the renderer's current range. */
            p[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            if (SUCCEEDED(serialize(&desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, NULL)) || blob)
                return 2;
            p[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
            ranges[0].NumDescriptors = 129;
            OK(serialize(&desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, NULL));
            ID3D12RootSignature *too_large = NULL;
            if (SUCCEEDED(ID3D12Device_CreateRootSignature(dev, 0, ID3D10Blob_GetBufferPointer(blob),
                                                           ID3D10Blob_GetBufferSize(blob),
                                                           &IID_ID3D12RootSignature, (void **)&too_large)) ||
                too_large)
                return 2;
            ID3D10Blob_Release(blob);
            blob = NULL;
            ranges[0].NumDescriptors = 128;
        }
        OK(serialize(&desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, NULL));
    } else if (layout == SEPARATE_VIEWS) {
        D3D12_DESCRIPTOR_RANGE ranges[3] = {0};
        D3D12_ROOT_PARAMETER parameters[3] = {0};
        for (unsigned i = 0; i < 2; ++i) {
            ranges[i] = (D3D12_DESCRIPTOR_RANGE){D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, i, 0,
                                                 D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND};
            parameters[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            parameters[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            parameters[i].DescriptorTable = (D3D12_ROOT_DESCRIPTOR_TABLE){1, ranges + i};
        }
        D3D12_ROOT_SIGNATURE_DESC desc = {2, parameters, 2, samplers, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        if (dynamic) {
            ranges[2] = (D3D12_DESCRIPTOR_RANGE){D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 2, 0, 0,
                                                 D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND};
            parameters[2] = parameters[0];
            parameters[2].DescriptorTable.pDescriptorRanges = ranges + 2;
            desc.NumParameters = 3;
            desc.NumStaticSamplers = 0;
            desc.pStaticSamplers = NULL;
        }
        OK(serialize(&desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, NULL));
    } else {
        D3D12_DESCRIPTOR_RANGE1 ranges[3] = {
            {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC, 0},
            {D3D12_DESCRIPTOR_RANGE_TYPE_CBV, 1, 0, 0, D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE, 0}};
        D3D12_ROOT_PARAMETER1 parameters[3] = {0};
        for (unsigned i = 0; i < 2; ++i) {
            parameters[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            /* Both tables and the immutable samplers use ALL in the mixed layout. */
            parameters[i].ShaderVisibility =
                layout == MIXED_VIEWS ? D3D12_SHADER_VISIBILITY_ALL : D3D12_SHADER_VISIBILITY_PIXEL;
            parameters[i].DescriptorTable = (D3D12_ROOT_DESCRIPTOR_TABLE1){1, ranges + i};
        }
        D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc = {.Version = D3D_ROOT_SIGNATURE_VERSION_1_1,
                                                    .Desc_1_1 = {layout == MIXED_VIEWS ? 2u : 1u, parameters, 2,
                                                                 samplers, D3D12_ROOT_SIGNATURE_FLAG_NONE}};
        if (dynamic) {
            UINT at = desc.Desc_1_1.NumParameters++;
            ranges[at] = (D3D12_DESCRIPTOR_RANGE1){D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER,
                                                   2,
                                                   0,
                                                   0,
                                                   D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE,
                                                   0};
            parameters[at] = parameters[0];
            parameters[at].DescriptorTable.pDescriptorRanges = ranges + at;
            desc.Desc_1_1.NumStaticSamplers = 0;
            desc.Desc_1_1.pStaticSamplers = NULL;
        }
        OK(serialize_versioned(&desc, &blob, NULL));
    }
    OK(ID3D12Device_CreateRootSignature(dev, 0, ID3D10Blob_GetBufferPointer(blob),
                                        ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature,
                                        (void **)&out->root));
    ID3D10Blob_Release(blob);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d = {
        .pRootSignature = out->root, .VS = {pair_vs, sizeof(pair_vs)}, .PS = {pair_ps, sizeof(pair_ps)}};
    if (layout == MIXED_VIEWS || layout == JOINED_VIEWS || layout == INTERLEAVED_VIEWS)
        d.VS = (D3D12_SHADER_BYTECODE){pair_constant_vs, sizeof(pair_constant_vs)};
    if (layout == ROOT_MATERIAL || layout == TABLE_MATERIAL) {
        d.VS = (D3D12_SHADER_BYTECODE){material_vs, sizeof(material_vs)};
        d.PS = (D3D12_SHADER_BYTECODE){material_ps, sizeof(material_ps)};
    }
    d.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.RasterizerState.DepthClipEnable = TRUE;
    d.SampleMask = ~0u;
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1;
    d.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1;
    OK(ID3D12Device_CreateGraphicsPipelineState(dev, &d, &IID_ID3D12PipelineState, (void **)&out->pso));
    return 0;
}
/* A full visible heap is first populated with alternating images. Sparse
 * CPU-to-CPU and CPU-to-GPU copies then repair only the slots used by
 * the draw. The source heap is gone before the command list is closed. */
static int stage_pair(ID3D12Device *dev, ID3D12Resource **images, const D3D12_SHADER_RESOURCE_VIEW_DESC *srv,
                      const D3D12_CONSTANT_BUFFER_VIEW_DESC *cb, D3D12_CPU_DESCRIPTOR_HANDLE gpu, UINT step) {
    D3D12_DESCRIPTOR_HEAP_DESC desc = {.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, .NumDescriptors = 1024};
    ID3D12DescriptorHeap *heap = NULL;
    OK(ID3D12Device_CreateDescriptorHeap(dev, &desc, &IID_ID3D12DescriptorHeap, (void **)&heap));
    if (ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(heap).ptr ||
        ID3D12DescriptorHeap_GetDesc(heap).Flags != D3D12_DESCRIPTOR_HEAP_FLAG_NONE)
        return 2;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(heap);
    for (UINT i = 0; i < 1024; ++i) {
        D3D12_CPU_DESCRIPTOR_HANDLE slot = {cpu.ptr + i * step};
        ID3D12Device_CreateShaderResourceView(dev, images[(i + 1) % 2], srv, slot);
    }
    for (unsigned i = 0; i < 2; ++i)
        ID3D12Device_CopyDescriptorsSimple(dev, 1024, gpu, cpu, desc.Type);
    D3D12_CPU_DESCRIPTOR_HANDLE source[] = {
        {cpu.ptr + 41 * step}, {cpu.ptr + 70 * step}, {cpu.ptr + 180 * step}};
    ID3D12Device_CreateConstantBufferView(dev, cb, source[2]);
    D3D12_CPU_DESCRIPTOR_HANDLE packed = {cpu.ptr + 4 * step};
    UINT three = 3;
    ID3D12Device_CopyDescriptors(dev, 1, &packed, &three, 3, source, NULL, desc.Type);
    D3D12_CPU_DESCRIPTOR_HANDLE dest[] = {
        {cpu.ptr + 20 * step}, {gpu.ptr + 1022 * step}, {gpu.ptr + 10 * step}};
    UINT dest_sizes[] = {1, 2, 1};
    D3D12_CPU_DESCRIPTOR_HANDLE starts[] = {source[0], packed};
    UINT lengths[] = {1, 3};
    ID3D12Device_CopyDescriptors(dev, 3, dest, dest_sizes, 2, starts, lengths, desc.Type);
    ID3D12Device_CopyDescriptorsSimple(dev, 1, gpu, dest[0], desc.Type);
    ID3D12Device_CreateShaderResourceView(dev, images[1], srv, packed);
    ID3D12DescriptorHeap_Release(heap);
    return 0;
}
/* The sampler table selects either point + linear, or the reverse. The
 * second view starts at 1022 and reaches the last valid descriptor. */
static int pair_samplers(ID3D12Device *dev, ID3D12DescriptorHeap **out, int staged) {
    const D3D12_DESCRIPTOR_HEAP_TYPE type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
    D3D12_DESCRIPTOR_HEAP_DESC desc = {type, 1024, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    OK(ID3D12Device_CreateDescriptorHeap(dev, &desc, &IID_ID3D12DescriptorHeap, (void **)out));
    ID3D12DescriptorHeap *source = NULL;
    if (staged) {
        desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        OK(ID3D12Device_CreateDescriptorHeap(dev, &desc, &IID_ID3D12DescriptorHeap, (void **)&source));
    }
    D3D12_CPU_DESCRIPTOR_HANDLE base = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(*out);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu =
        staged ? ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(source) : base;
    UINT stride = ID3D12Device_GetDescriptorHandleIncrementSize(dev, type);
    for (UINT i = 0; i < 4; ++i) {
        D3D12_SAMPLER_DESC value = {.Filter = (i == 0 || i == 3) ? D3D12_FILTER_MIN_MAG_MIP_POINT
                                                                 : D3D12_FILTER_MIN_MAG_MIP_LINEAR,
                                    .AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                    .AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                    .AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                    .ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER,
                                    .MaxLOD = D3D12_FLOAT32_MAX};
        D3D12_CPU_DESCRIPTOR_HANDLE dst = {cpu.ptr + (staged || i < 2 ? i : 1020 + i) * stride};
        ID3D12Device_CreateSampler(dev, &value, dst);
    }
    if (staged) {
        D3D12_CPU_DESCRIPTOR_HANDLE outputs[] = {{cpu.ptr + 8 * stride}, base, {base.ptr + 1022 * stride}};
        UINT sizes[] = {4, 2, 2};
        D3D12_CPU_DESCRIPTOR_HANDLE inputs[] = {cpu, cpu};
        UINT lengths[] = {4, 4};
        ID3D12Device_CopyDescriptors(dev, 3, outputs, sizes, 2, inputs, lengths, type);
        ID3D12Device_CopyDescriptorsSimple(dev, 2, base, outputs[0], type);
        ID3D12DescriptorHeap_Release(source);
    }
    OK(ID3D12Device_GetDeviceRemovedReason(dev));
    return 0;
}
static int pair_test(ID3D12Device *dev, ID3D12CommandQueue *queue, int staged, int dynamic) {
    TRACE("test texture pair staged=%d dynamic=%d", staged, dynamic);
    ID3D12DescriptorHeap *samplers = NULL;
    if (dynamic && pair_samplers(dev, &samplers, staged))
        return 2;
    struct pair_pipeline pipelines[PAIR_LAYOUTS] = {0};
    for (unsigned i = 0; i < PAIR_LAYOUTS; ++i)
        if (pair_pipeline(dev, pipelines + i, i, dynamic))
            return 2;
    ID3D12GraphicsCommandList *list = NULL;
    ID3D12CommandAllocator *allocator = NULL;
    ID3D12Fence *fence = NULL;
    OK(ID3D12Device_CreateCommandAllocator(dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator,
                                           (void **)&allocator));
    OK(ID3D12Device_CreateCommandList(dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, NULL,
                                      &IID_ID3D12GraphicsCommandList, (void **)&list));
    OK(ID3D12Device_CreateFence(dev, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&fence));
    ID3D12DescriptorHeap *heap = NULL, *rtv = NULL;
    D3D12_DESCRIPTOR_HEAP_DESC h = {.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                    .NumDescriptors = 1024,
                                    .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    /* Test handles beyond 64 KiB. A smaller Vulkan descriptor budget
     * must keep the original 1024-entry path working. */
    if (dynamic && staged) {
        h.NumDescriptors = 16384;
        HRESULT hr = ID3D12Device_CreateDescriptorHeap(dev, &h, &IID_ID3D12DescriptorHeap, (void **)&heap);
        if (hr == E_INVALIDARG || hr == DXGI_ERROR_UNSUPPORTED)
            h.NumDescriptors = 1024;
        else
            OK(hr);
    }
    if (!heap)
        OK(ID3D12Device_CreateDescriptorHeap(dev, &h, &IID_ID3D12DescriptorHeap, (void **)&heap));
    UINT view_count = h.NumDescriptors;
    if (ID3D12DescriptorHeap_GetDesc(heap).NumDescriptors != view_count)
        return 2;
    h = (D3D12_DESCRIPTOR_HEAP_DESC){.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
                                     .NumDescriptors = dynamic && staged ? 16384 : 1};
    OK(ID3D12Device_CreateDescriptorHeap(dev, &h, &IID_ID3D12DescriptorHeap, (void **)&rtv));
    enum { width = 32, height = 16 };
    const DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
    ID3D12Resource *images[2] = {NULL, NULL}, *target = NULL, *upload = NULL, *read = NULL;
    D3D12_HEAP_PROPERTIES hp = {.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    D3D12_RESOURCE_DESC d = {.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                             .Width = 2,
                             .Height = 1,
                             .DepthOrArraySize = 1,
                             .MipLevels = 1,
                             .SampleDesc = {1, 0},
                             .Format = format};
    for (unsigned i = 0; i < 2; ++i)
        OK(ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &d,
                                                D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                                (void **)(images + i)));
    d.Width = width;
    d.Height = height;
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    OK(ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &d,
                                            D3D12_RESOURCE_STATE_RENDER_TARGET, NULL, &IID_ID3D12Resource,
                                            (void **)&target));
    d = (D3D12_RESOURCE_DESC){.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                              .Width = 2048,
                              .Height = 1,
                              .DepthOrArraySize = 1,
                              .MipLevels = 1,
                              .SampleDesc = {1, 0},
                              .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    hp.Type = D3D12_HEAP_TYPE_UPLOAD;
    OK(ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &d,
                                            D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource,
                                            (void **)&upload));
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    d.Width = height * 256;
    OK(ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST,
                                            NULL, &IID_ID3D12Resource, (void **)&read));
    D3D12_RANGE none = {0, 0};
    uint32_t *data = NULL;
    OK(ID3D12Resource_Map(upload, 0, &none, (void **)&data));
    data[0] = 0xff0000ff;
    data[1] = 0xff00ff00;
    data[128] = 0xffff0000;
    data[129] = 0xffffffff;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(heap);
    D3D12_CPU_DESCRIPTOR_HANDLE attachment = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(rtv);
    D3D12_GPU_DESCRIPTOR_HANDLE gpu = ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(heap);
    const unsigned step =
        ID3D12Device_GetDescriptorHandleIncrementSize(dev, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    cpu.ptr += (view_count - 1024) * step;
    gpu.ptr += (view_count - 1024) * step;
    attachment.ptr += (h.NumDescriptors - 1) * ID3D12Device_GetDescriptorHandleIncrementSize(dev, h.Type);
    if (dynamic && staged)
        TRACE("descriptor heap views=%u rtv=%u", view_count, h.NumDescriptors);
    ID3D12Device_CreateRenderTargetView(dev, target, NULL, attachment);
    D3D12_SHADER_RESOURCE_VIEW_DESC srv = {.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
                                           .Format = format,
                                           .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                                           .Texture2D = {.MipLevels = 1}};
    if (!staged)
        ID3D12Device_CreateShaderResourceView(dev, images[0], &srv, cpu);
    for (unsigned i = 0; i < 2; ++i) {
        D3D12_CPU_DESCRIPTOR_HANDLE handle = {cpu.ptr + (1022 + i) * step};
        if (!staged)
            ID3D12Device_CreateShaderResourceView(dev, images[i], &srv, handle);
        D3D12_TEXTURE_COPY_LOCATION dest = {.pResource = images[i]},
                                    src = region_footprint(upload, format, i * 512, 2, 1);
        ID3D12GraphicsCommandList_CopyTextureRegion(list, &dest, 0, 0, 0, &src, NULL);
        transition_region(list, images[i], D3D12_RESOURCE_STATE_COPY_DEST,
                          D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
    D3D12_CONSTANT_BUFFER_VIEW_DESC cb = {ID3D12Resource_GetGPUVirtualAddress(upload) + 1024, 256};
    D3D12_CPU_DESCRIPTOR_HANDLE cb_handle = {cpu.ptr + 10 * step};
    if (staged) {
        if (stage_pair(dev, images, &srv, &cb, cpu, step))
            return 2;
    } else
        ID3D12Device_CreateConstantBufferView(dev, &cb, cb_handle);
    for (unsigned i = 0; i < 2; ++i) {
        D3D12_CPU_DESCRIPTOR_HANDLE tex = {cb_handle.ptr + (i + 1) * step};
        ID3D12Device_CreateShaderResourceView(dev, images[i], &srv, tex);
    }
    cb.BufferLocation += 256;
    ID3D12Device_CreateConstantBufferView(dev, &cb, (D3D12_CPU_DESCRIPTOR_HANDLE){cpu.ptr + 13 * step});
    cb.BufferLocation += 512;
    ID3D12Device_CreateShaderResourceView(dev, images[0], &srv, (D3D12_CPU_DESCRIPTOR_HANDLE){cpu.ptr + 14 * step});
    ID3D12Device_CreateConstantBufferView(dev, &cb, (D3D12_CPU_DESCRIPTOR_HANDLE){cpu.ptr + 15 * step});
    ID3D12Device_CreateShaderResourceView(dev, images[1], &srv, (D3D12_CPU_DESCRIPTOR_HANDLE){cpu.ptr + 16 * step});
    for (unsigned i = 896; i < 1022; ++i)
        ID3D12Device_CreateShaderResourceView(dev, images[0], &srv,
                                              (D3D12_CPU_DESCRIPTOR_HANDLE){cpu.ptr + i * step});
    D3D12_VIEWPORT vp = {0, 0, width, height, 0, 1};
    ID3D12GraphicsCommandList_RSSetViewports(list, 1, &vp);
    ID3D12GraphicsCommandList_OMSetRenderTargets(list, 1, &attachment, FALSE, NULL);
    ID3D12GraphicsCommandList_IASetPrimitiveTopology(list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D12DescriptorHeap *heaps[] = {heap, samplers};
    ID3D12GraphicsCommandList_SetDescriptorHeaps(list, dynamic ? 2 : 1, heaps);
    ID3D12CommandAllocator *bundle_allocator = NULL;
    ID3D12GraphicsCommandList *bundle = NULL;
    if (dynamic && staged) {
        OK(ID3D12Device_CreateCommandAllocator(dev, D3D12_COMMAND_LIST_TYPE_BUNDLE, &IID_ID3D12CommandAllocator,
                                               (void **)&bundle_allocator));
        OK(ID3D12Device_CreateCommandList(dev, 0, D3D12_COMMAND_LIST_TYPE_BUNDLE, bundle_allocator, NULL,
                                          &IID_ID3D12GraphicsCommandList, (void **)&bundle));
    }
    /* The middle strip uses five layouts and must follow the current
     * vertex CBV. Signed clip coordinates may exceed both edges. */
    const enum pair_layout layouts[] = {SEPARATE_VIEWS, ADJACENT_VIEWS, MIXED_VIEWS,    JOINED_VIEWS,
                                        ROOT_MATERIAL,  TABLE_MATERIAL, INTERLEAVED_VIEWS, SEPARATE_VIEWS};
    const LONG x[] = {-8192, 8, 16, 17, 18, 20, 22, 24, 8192};
    for (unsigned i = 0; i < sizeof(layouts) / sizeof(layouts[0]); ++i) {
        enum pair_layout layout = layouts[i];
        D3D12_RECT rect = {x[i], INT32_MIN, x[i + 1], INT32_MAX};
        ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &rect);
        ID3D12GraphicsCommandList *draw = (bundle && layout == MIXED_VIEWS) ? bundle : list;
        if (draw == bundle) {
            ID3D12DescriptorHeap *reversed[] = {samplers, heap};
            ID3D12GraphicsCommandList_SetDescriptorHeaps(draw, 2, reversed);
            ID3D12GraphicsCommandList_IASetPrimitiveTopology(draw, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        }
        ID3D12GraphicsCommandList_SetPipelineState(draw, pipelines[layout].pso);
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(draw, pipelines[layout].root);
        int material = layout == ROOT_MATERIAL || layout == TABLE_MATERIAL;
        UINT slot = layout == SEPARATE_VIEWS ? 0 : layout == JOINED_VIEWS ? 10
                    : layout == INTERLEAVED_VIEWS ? 14 : material ? 896 : 1022;
        D3D12_GPU_DESCRIPTOR_HANDLE base = {gpu.ptr + slot * step};
        ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(draw, 0, base);
        if (layout == SEPARATE_VIEWS || layout == MIXED_VIEWS || material) {
            D3D12_GPU_DESCRIPTOR_HANDLE other = {gpu.ptr + (layout == SEPARATE_VIEWS ? 1023 : 10) * step};
            ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(draw, 1, other);
        }
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(draw, pipelines[layout].root);
        if (layout == ROOT_MATERIAL)
            ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstant(draw, 2, 127, 0);
        if (layout == TABLE_MATERIAL)
            ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
                draw, 2, (D3D12_GPU_DESCRIPTOR_HANDLE){gpu.ptr + 13 * step});
        if (dynamic) {
            D3D12_GPU_DESCRIPTOR_HANDLE table =
                ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(samplers);
            if (layout != SEPARATE_VIEWS)
                table.ptr += 1022 * ID3D12Device_GetDescriptorHandleIncrementSize(
                                        dev, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
            ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
                draw,
                material ? 3 : (layout == SEPARATE_VIEWS || layout == MIXED_VIEWS) ? 2 : 1,
                table);
            /* Heap order is irrelevant. Rebinding the same pair preserves tables. */
            ID3D12GraphicsCommandList_SetDescriptorHeaps(draw, 2, heaps);
        }
        ID3D12GraphicsCommandList_DrawInstanced(draw, 3, 1, 0, 0);
        if (draw == bundle) {
            OK(ID3D12GraphicsCommandList_Close(bundle));
            ID3D12GraphicsCommandList_ExecuteBundle(list, bundle);
        }
    }
    transition_region(list, target, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    const D3D12_TEXTURE_COPY_LOCATION output = region_footprint(read, format, 0, width, height),
                                      image = {.pResource = target};
    ID3D12GraphicsCommandList_CopyTextureRegion(list, &output, 0, 0, 0, &image, NULL);
    transition_region(list, target, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    for (unsigned i = 0; i < 2; ++i)
        transition_region(list, images[i], D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                          D3D12_RESOURCE_STATE_COPY_DEST);
    OK(ID3D12GraphicsCommandList_Close(list));
    unsigned errors = 0;
    for (unsigned frame = 0; frame < 2; ++frame) {
        float uv[] = {frame ? 0.375f : 0.625f, 0.5f, 0, 0};
        memcpy(data + 256, uv, sizeof(uv));
        memcpy(data + 260, uv, sizeof(uv));
        data[320] = 127;
        memcpy(data + 448, uv, sizeof(uv));
        memcpy(data + 452, uv, sizeof(uv));
        ID3D12CommandList *cmd = (ID3D12CommandList *)list;
        ID3D12CommandQueue_ExecuteCommandLists(queue, 1, &cmd);
        OK(ID3D12CommandQueue_Signal(queue, fence, frame + 1));
        OK(ID3D12Fence_SetEventOnCompletion(fence, frame + 1, NULL));
        D3D12_RANGE range = {0, height * 256};
        uint32_t *actual = NULL;
        OK(ID3D12Resource_Map(read, 0, &range, (void **)&actual));
        uint32_t expected[] = {0xff4000ff, 0xff0040bf, frame ? 0xff0040bf : 0xffffbf40, 0xff4000ff};
        TRACE("texture pair frame=%u %08x %08x %08x %08x", frame, actual[4], actual[12], actual[20],
              actual[28]);
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < width; ++x) {
                uint32_t color = actual[64 * y + x];
                for (unsigned c = 0; c < 32; c += 8) {
                    int diff = (int)((color >> c) & 255) - (int)((expected[x / 8] >> c) & 255);
                    if (diff < -1 || diff > 1) {
                        ++errors;
                        break;
                    }
                }
            }
        ID3D12Resource_Unmap(read, 0, &none);
    }
    ID3D12Resource_Unmap(upload, 0, &none);
    ID3D12GraphicsCommandList_Release(list);
    ID3D12CommandAllocator_Release(allocator);
    ID3D12Fence_Release(fence);
    ID3D12DescriptorHeap_Release(heap);
    ID3D12DescriptorHeap_Release(rtv);
    if (bundle) {
        ID3D12GraphicsCommandList_Release(bundle);
        ID3D12CommandAllocator_Release(bundle_allocator);
    }
    if (samplers)
        ID3D12DescriptorHeap_Release(samplers);
    for (unsigned i = 0; i < PAIR_LAYOUTS; ++i) {
        ID3D12PipelineState_Release(pipelines[i].pso);
        ID3D12RootSignature_Release(pipelines[i].root);
    }
    for (unsigned i = 0; i < 2; ++i)
        ID3D12Resource_Release(images[i]);
    ID3D12Resource_Release(target);
    ID3D12Resource_Release(read);
    ID3D12Resource_Release(upload);
    TRACE("texture pair %s pixels=1024 errors=%u staged=%d dynamic=%d joined=1 stage_b0=2 material=127 interleaved=1",
          errors ? "FAIL" : "PASS", errors, staged, dynamic);
    return errors ? 2 : 0;
}
