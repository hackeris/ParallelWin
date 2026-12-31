/* Exercise both the core R32 formats and the additional set through the
 * public API. A 17-texel row crosses 256 bytes only at the largest size. */
static int test_storage, test_large_heap, test_color_uav;
enum storage_encoding { SCALAR_FLOAT, SCALAR_HALF, SCALAR_UINT, SCALAR_SINT, SCALAR_UNORM };
struct storage_case {
    DXGI_FORMAT format;
    unsigned channels, width;
    enum storage_encoding encoding;
    D3D12_SHADER_BYTECODE shader;
};
static uint32_t storage_value(const struct storage_case *c, unsigned i, unsigned doubled) {
    /* Keep all values exactly representable, even in the smallest format. */
    unsigned n = ((i * 23 + 7) % 31 + 1) << doubled;
    if (c->encoding == SCALAR_FLOAT) {
        float f = (float)n;
        uint32_t bits;
        memcpy(&bits, &f, sizeof(bits));
        return bits;
    }
    if (c->encoding == SCALAR_HALF)
        return (15 + (i % 8) + doubled) << 10;
    return c->encoding == SCALAR_SINT ? 0u - n : n;
}
static int storage_case_test(ID3D12Device *dev, ID3D12CommandQueue *queue, ID3D12CommandAllocator *alloc,
                             ID3D12GraphicsCommandList *list, ID3D12Fence *fence, ID3D12RootSignature *root,
                             ID3D12DescriptorHeap *visible, ID3D12DescriptorHeap *cpu,
                             const struct storage_case *c, unsigned serial, unsigned target) {
    const UINT w = 17, h = 5, row = w * c->width * c->channels;
    D3D12_FEATURE_DATA_FORMAT_SUPPORT fmt = {.Format = c->format};
    OK(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_FORMAT_SUPPORT, &fmt, sizeof(fmt)));
    unsigned rw = D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD | D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE;
    if (!(fmt.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW) || (fmt.Support2 & rw) != rw) {
        TRACE("FAIL typed UAV format=%u support=%x/%x", c->format, fmt.Support1, fmt.Support2);
        return 2;
    }
    D3D12_RESOURCE_DESC desc = {.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                .Width = w,
                                .Height = h,
                                .DepthOrArraySize = 1,
                                .MipLevels = 1,
                                .Format = c->format,
                                .SampleDesc = {1},
                                .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
    if (target) {
        desc.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
        desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    }
    D3D12_RESOURCE_ALLOCATION_INFO info = ID3D12Device_GetResourceAllocationInfo(dev, 0, 1, &desc);
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp = {0};
    UINT rows = 0;
    UINT64 pitch_bytes = 0, bytes = 0;
    ID3D12Device_GetCopyableFootprints(dev, &desc, 0, 1, 0, &fp, &rows, &pitch_bytes, &bytes);
    UINT pitch = fp.Footprint.RowPitch;
    if (!info.Alignment || info.SizeInBytes == UINT64_MAX || info.SizeInBytes < h * row ||
        fp.Footprint.Format != desc.Format || pitch_bytes != row || rows != h ||
        pitch != ((row + 255u) & ~255u) || bytes != pitch * (h - 1) + row) {
        TRACE("FAIL typed footprint format=%u pitch=%u row=%llu bytes=%llu", c->format, pitch, pitch_bytes,
              bytes);
        return 2;
    }
    ID3D12Resource *image, *upload = NULL, *readback;
    ID3D12DescriptorHeap *rtvs = NULL;
    ID3D12Heap *backing = NULL;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = {0};
    D3D12_CLEAR_VALUE optimized = {.Format = c->format, .Color = {0, 0, 0, 1}};
    D3D12_HEAP_PROPERTIES heap = {.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    if (target == 2) {
        D3D12_HEAP_DESC hd = {.SizeInBytes = info.Alignment + info.SizeInBytes,
                              .Properties = heap,
                              .Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES |
                                       D3D12_HEAP_FLAG_ALLOW_SHADER_ATOMICS};
        OK(ID3D12Device_CreateHeap(dev, &hd, &IID_ID3D12Heap, (void **)&backing));
        OK(ID3D12Device_CreatePlacedResource(dev, backing, info.Alignment, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                             &optimized, &IID_ID3D12Resource, (void **)&image));
    } else {
        OK(ID3D12Device_CreateCommittedResource(dev, &heap, 0, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                                target ? &optimized : NULL, &IID_ID3D12Resource, (void **)&image));
    }
    if (target) {
        D3D12_DESCRIPTOR_HEAP_DESC hd = {.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1};
        OK(ID3D12Device_CreateDescriptorHeap(dev, &hd, &IID_ID3D12DescriptorHeap, (void **)&rtvs));
        rtv = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(rtvs);
        D3D12_RENDER_TARGET_VIEW_DESC view = {.Format = c->format, .ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D};
        ID3D12Device_CreateRenderTargetView(dev, image, &view, rtv);
    }
    desc = (D3D12_RESOURCE_DESC){.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                 .Width = bytes,
                                 .Height = 1,
                                 .DepthOrArraySize = 1,
                                 .MipLevels = 1,
                                 .SampleDesc = {1},
                                 .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    OK(ID3D12Device_CreateCommittedResource(dev, &heap, 0, &desc, D3D12_RESOURCE_STATE_COPY_DEST, NULL,
                                            &IID_ID3D12Resource, (void **)&readback));
    D3D12_RANGE empty = {0}, full = {0, (SIZE_T)bytes};
    uint8_t *ptr;
    if (!target) {
        heap.Type = D3D12_HEAP_TYPE_UPLOAD;
        OK(ID3D12Device_CreateCommittedResource(dev, &heap, 0, &desc, D3D12_RESOURCE_STATE_GENERIC_READ, NULL,
                                                &IID_ID3D12Resource, (void **)&upload));
        OK(ID3D12Resource_Map(upload, 0, &empty, (void **)&ptr));
        for (unsigned y = 0; y < h; ++y)
            for (unsigned x = 0; x < w * c->channels; ++x) {
                uint32_t v = storage_value(c, y * w * c->channels + x, 0);
                memcpy(ptr + y * pitch + x * c->width, &v, c->width);
            }
        ID3D12Resource_Unmap(upload, 0, &full);
    }
    D3D12_UNORDERED_ACCESS_VIEW_DESC view = {.Format = c->format,
                                             .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D};
    D3D12_CPU_DESCRIPTOR_HANDLE dst = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(visible);
    D3D12_GPU_DESCRIPTOR_HANDLE gpu = ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(visible);
    /* Use the last slot, including the largest valid 16-bit index. */
    unsigned last = ID3D12DescriptorHeap_GetDesc(visible).NumDescriptors - 1;
    unsigned offset =
        last * ID3D12Device_GetDescriptorHandleIncrementSize(dev, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    dst.ptr += offset;
    gpu.ptr += offset;
    if (target || (serial & 1)) {
        D3D12_CPU_DESCRIPTOR_HANDLE src = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(cpu);
        ID3D12Device_CreateUnorderedAccessView(dev, image, NULL, &view, src);
        ID3D12Device_CopyDescriptorsSimple(dev, 1, dst, src, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    } else
        ID3D12Device_CreateUnorderedAccessView(dev, image, NULL, NULL, dst);
    ID3D12PipelineState *pso;
    D3D12_COMPUTE_PIPELINE_STATE_DESC compute = {.pRootSignature = root, .CS = c->shader};
    OK(ID3D12Device_CreateComputePipelineState(dev, &compute, &IID_ID3D12PipelineState, (void **)&pso));
    OK(ID3D12CommandAllocator_Reset(alloc));
    OK(ID3D12GraphicsCommandList_Reset(list, alloc, pso));
    ID3D12GraphicsCommandList_SetComputeRootSignature(list, root);
    ID3D12GraphicsCommandList_SetDescriptorHeaps(list, 1, &visible);
    ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(list, 0, gpu);
    D3D12_TEXTURE_COPY_LOCATION buffer = {
        .pResource = upload, .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, .PlacedFootprint = fp};
    D3D12_TEXTURE_COPY_LOCATION tex = {.pResource = image, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    if (target) {
        /* Neither the optimized clear nor a stale upload can produce this pattern. */
        const float color[] = {4 / 255.f, 8 / 255.f, 16 / 255.f, 32 / 255.f};
        transition_region(list, image, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_RENDER_TARGET);
        ID3D12GraphicsCommandList_ClearRenderTargetView(list, rtv, color, 0, NULL);
        transition_region(list, image, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    } else {
        ID3D12GraphicsCommandList_CopyTextureRegion(list, &tex, 0, 0, 0, &buffer, NULL);
        transition_region(list, image, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
    ID3D12GraphicsCommandList_Dispatch(list, w, h, 1);
    D3D12_RESOURCE_BARRIER barrier = {.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV, .UAV = {.pResource = image}};
    ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &barrier);
    ID3D12GraphicsCommandList_Dispatch(list, w, h, 1);
    transition_region(list, image, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    buffer.pResource = readback;
    ID3D12GraphicsCommandList_CopyTextureRegion(list, &buffer, 0, 0, 0, &tex, NULL);
    OK(ID3D12GraphicsCommandList_Close(list));
    ID3D12CommandList *cmd = (ID3D12CommandList *)list;
    ID3D12CommandQueue_ExecuteCommandLists(queue, 1, &cmd);
    OK(ID3D12Device_GetDeviceRemovedReason(dev));
    OK(ID3D12CommandQueue_Signal(queue, fence, serial));
    ULONGLONG deadline = GetTickCount64() + 5000;
    while (ID3D12Fence_GetCompletedValue(fence) < serial && GetTickCount64() < deadline)
        Sleep(1);
    if (ID3D12Fence_GetCompletedValue(fence) != serial)
        return 2;
    OK(ID3D12Resource_Map(readback, 0, &full, (void **)&ptr));
    for (unsigned y = 0; y < h; ++y)
        for (unsigned x = 0; x < w * c->channels; ++x) {
            uint32_t v = target ? 16u << (x % 4) : storage_value(c, y * w * c->channels + x, 2), got = 0;
            memcpy(&got, ptr + y * pitch + x * c->width, c->width);
            if (memcmp(&got, &v, c->width)) {
                TRACE("FAIL typed format=%u at %u,%u got=%x expected=%x", c->format, x, y, got, v);
                return 2;
            }
        }
    ID3D12Resource_Unmap(readback, 0, &empty);
    if (upload)
        ID3D12Resource_Release(upload);
    ID3D12Resource_Release(readback);
    ID3D12Resource_Release(image);
    if (backing)
        ID3D12Heap_Release(backing);
    if (rtvs)
        ID3D12DescriptorHeap_Release(rtvs);
    ID3D12PipelineState_Release(pso);
    if (target)
        TRACE("color UAV %s pixels=%u OK", target == 1 ? "committed" : "placed", w * h);
    else
        TRACE("typed format=%u row=%u pitch=%u OK", c->format, row, pitch);
    return 0;
}
static int storage_test(ID3D12Device *dev, int targets) {
#define TEX(fmt, channels, width, encoding, type)                                                              \
    {                                                                                                          \
        DXGI_FORMAT_##fmt, channels, width, SCALAR_##encoding, {                                               \
            storage_##type, sizeof(storage_##type)                                                             \
        }                                                                                                      \
    }
    const struct storage_case cases[] = {TEX(R32_FLOAT, 1, 4, FLOAT, float),
                                         TEX(R32_UINT, 1, 4, UINT, uint),
                                         TEX(R32_SINT, 1, 4, SINT, int),
                                         TEX(R32G32B32A32_FLOAT, 4, 4, FLOAT, float4),
                                         TEX(R32G32B32A32_UINT, 4, 4, UINT, uint4),
                                         TEX(R32G32B32A32_SINT, 4, 4, SINT, int4),
                                         TEX(R16G16B16A16_FLOAT, 4, 2, HALF, float4),
                                         TEX(R16G16B16A16_UINT, 4, 2, UINT, uint4),
                                         TEX(R16G16B16A16_SINT, 4, 2, SINT, int4),
                                         TEX(R8G8B8A8_UNORM, 4, 1, UNORM, float4),
                                         TEX(R8G8B8A8_UINT, 4, 1, UINT, uint4),
                                         TEX(R8G8B8A8_SINT, 4, 1, SINT, int4),
                                         TEX(R16_FLOAT, 1, 2, HALF, float),
                                         TEX(R16_UINT, 1, 2, UINT, uint),
                                         TEX(R16_SINT, 1, 2, SINT, int),
                                         TEX(R8_UNORM, 1, 1, UNORM, float),
                                         TEX(R8_UINT, 1, 1, UINT, uint),
                                         TEX(R8_SINT, 1, 1, SINT, int)};
#undef TEX
    D3D12_FEATURE_DATA_D3D12_OPTIONS options;
    OK(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options)));
    if (!options.TypedUAVLoadAdditionalFormats) {
        TRACE("FAIL no additional typed UAV loads");
        return 2;
    }
    ID3D12CommandQueue *queue;
    ID3D12CommandAllocator *alloc;
    ID3D12GraphicsCommandList *list;
    ID3D12Fence *fence;
    D3D12_COMMAND_QUEUE_DESC q = {.Type = targets ? D3D12_COMMAND_LIST_TYPE_DIRECT : D3D12_COMMAND_LIST_TYPE_COMPUTE};
    OK(ID3D12Device_CreateCommandQueue(dev, &q, &IID_ID3D12CommandQueue, (void **)&queue));
    OK(ID3D12Device_CreateCommandAllocator(dev, q.Type, &IID_ID3D12CommandAllocator, (void **)&alloc));
    OK(ID3D12Device_CreateCommandList(dev, 0, q.Type, alloc, NULL, &IID_ID3D12GraphicsCommandList,
                                      (void **)&list));
    OK(ID3D12GraphicsCommandList_Close(list));
    OK(ID3D12Device_CreateFence(dev, 0, 0, &IID_ID3D12Fence, (void **)&fence));
    D3D12_DESCRIPTOR_RANGE range = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0,
                                    D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND};
    D3D12_ROOT_PARAMETER p = {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                              .DescriptorTable = {1, &range}};
    D3D12_ROOT_SIGNATURE_DESC d = {.NumParameters = 1, .pParameters = &p};
    ID3DBlob *blob;
    OK(serialize(&d, D3D_ROOT_SIGNATURE_VERSION_1, &blob, NULL));
    ID3D12RootSignature *root;
    OK(ID3D12Device_CreateRootSignature(dev, 0, ID3D10Blob_GetBufferPointer(blob),
                                        ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature,
                                        (void **)&root));
    ID3D10Blob_Release(blob);
    ID3D12DescriptorHeap *visible, *cpu;
    D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 4,
                                     D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    if (test_large_heap)
        hd.NumDescriptors = 65536;
    OK(ID3D12Device_CreateDescriptorHeap(dev, &hd, &IID_ID3D12DescriptorHeap, (void **)&visible));
    if (ID3D12DescriptorHeap_GetDesc(visible).NumDescriptors != hd.NumDescriptors)
        return 2;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    hd.NumDescriptors = 1;
    OK(ID3D12Device_CreateDescriptorHeap(dev, &hd, &IID_ID3D12DescriptorHeap, (void **)&cpu));
    for (unsigned i = 0; i < ARRAYSIZE(cases); ++i) {
        if (targets) {
            if (cases[i].format == DXGI_FORMAT_R8G8B8A8_UNORM)
                for (unsigned j = 1; j <= 2; ++j)
                    if (storage_case_test(dev, queue, alloc, list, fence, root, visible, cpu, &cases[i], j, j))
                        return 2;
        } else if (storage_case_test(dev, queue, alloc, list, fence, root, visible, cpu, &cases[i], i + 1, 0))
            return 2;
    }
    ID3D12DescriptorHeap_Release(cpu);
    ID3D12DescriptorHeap_Release(visible);
    ID3D12RootSignature_Release(root);
    ID3D12Fence_Release(fence);
    ID3D12GraphicsCommandList_Release(list);
    ID3D12CommandAllocator_Release(alloc);
    ID3D12CommandQueue_Release(queue);
    if (targets)
        TRACE("D3D12_COLOR_UAV_OK");
    else
        TRACE("D3D12_TYPED_UAV_OK formats=%u last=%u", (unsigned)ARRAYSIZE(cases), test_large_heap ? 65535u : 3u);
    return 0;
}
