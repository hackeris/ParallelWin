/* Optional pw12-draw.exe --queries. The device must support 64-bit
 * predication. Reuse the DXIL phase's green full-screen triangle and
 * its target, but use a separate fence to keep timeline values unique. */
static int test_queries;
static void transition_region(ID3D12GraphicsCommandList *, ID3D12Resource *, D3D12_RESOURCE_STATES,
                              D3D12_RESOURCE_STATES);
static int query_test(ID3D12Device *dev, ID3D12CommandQueue *queue, ID3D12CommandAllocator *allocator,
                      ID3D12GraphicsCommandList *list, ID3D12PipelineState *pipeline, ID3D12RootSignature *root,
                      ID3D12Resource *image, D3D12_CPU_DESCRIPTOR_HANDLE rtv,
                      const D3D12_TEXTURE_COPY_LOCATION *output) {
    ID3D12Fence *done = NULL;
    ID3D12QueryHeap *heap = NULL;
    D3D12_QUERY_HEAP_DESC desc = {.Type = D3D12_QUERY_HEAP_TYPE_OCCLUSION, .Count = 3};
    OK(ID3D12Device_CreateQueryHeap(dev, &desc, &IID_ID3D12QueryHeap, (void **)&heap));
    ID3D12Device *owner = NULL;
    OK(ID3D12QueryHeap_GetDevice(heap, &IID_ID3D12Device, (void **)&owner));
    if (owner != dev)
        return 2;
    ID3D12Device_Release(owner);
    OK(ID3D12Device_CreateFence(dev, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&done));
    ID3D12Resource *gpu = NULL, *cpu = NULL, *input = NULL;
    D3D12_HEAP_PROPERTIES hp = {.CreationNodeMask = 1, .VisibleNodeMask = 1, .Type = D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC d = {.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                             .Width = 24,
                             .Height = 1,
                             .DepthOrArraySize = 1,
                             .MipLevels = 1,
                             .SampleDesc = {1, 0},
                             .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    OK(ID3D12Device_CreateCommittedResource(dev, &hp, 0, &d, D3D12_RESOURCE_STATE_COPY_DEST, NULL,
                                            &IID_ID3D12Resource, (void **)&gpu));
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    OK(ID3D12Device_CreateCommittedResource(dev, &hp, 0, &d, D3D12_RESOURCE_STATE_COPY_DEST, NULL,
                                            &IID_ID3D12Resource, (void **)&cpu));
    hp.Type = D3D12_HEAP_TYPE_UPLOAD;
    OK(ID3D12Device_CreateCommittedResource(dev, &hp, 0, &d, D3D12_RESOURCE_STATE_GENERIC_READ, NULL,
                                            &IID_ID3D12Resource, (void **)&input));
    D3D12_RANGE none = {0};
    uint64_t *values = NULL;
    OK(ID3D12Resource_Map(input, 0, &none, (void **)&values));

    const D3D12_QUERY_TYPE type = D3D12_QUERY_TYPE_BINARY_OCCLUSION;
    const D3D12_SUBRESOURCE_FOOTPRINT *fp = &output->PlacedFootprint.Footprint;
    unsigned w = fp->Width, h = fp->Height, errors = 0;
    for (unsigned pass = 0; pass < 3; ++pass) {
        OK(ID3D12CommandAllocator_Reset(allocator));
        OK(ID3D12GraphicsCommandList_Reset(list, allocator, pipeline));
        D3D12_VIEWPORT vp = {0, 0, w, h, 0, 1};
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(list, root);
        ID3D12GraphicsCommandList_RSSetViewports(list, 1, &vp);
        transition_region(list, image, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        ID3D12GraphicsCommandList_OMSetRenderTargets(list, 1, &rtv, FALSE, NULL);
        ID3D12GraphicsCommandList_IASetPrimitiveTopology(list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D12GraphicsCommandList_ClearRenderTargetView(list, rtv, (FLOAT[]){1, 0, 1, 1}, 0, NULL);
        if (pass == 0) {
            /* Only the first scissor intersects the viewport. */
            for (UINT i = 0; i < 2; ++i) {
                D3D12_RECT rect = {i * w, 0, (i + 1) * w, h};
                ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &rect);
                ID3D12GraphicsCommandList_BeginQuery(list, heap, type, i + 1);
                ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
                ID3D12GraphicsCommandList_EndQuery(list, heap, type, i + 1);
            }
            ID3D12GraphicsCommandList_ResolveQueryData(list, heap, type, 1, 2, gpu, 8);
            transition_region(list, gpu, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PREDICATION);
        } else {
            /* Resolve again on a later list. The last two strips use a
             * mapped predicate with only bit 32 set, then a zero value. */
            ID3D12GraphicsCommandList_ResolveQueryData(list, heap, type, 1, 2, cpu, 8);
            values[1] = pass == 1 ? (UINT64_C(1) << 32) : 0;
            for (unsigned i = 0; i < 6; ++i) {
                D3D12_RECT rect = {i * w / 6, 0, (i + 1) * w / 6, h};
                D3D12_PREDICATION_OP op = (i == 2 || i == 3 || i == 5) ? D3D12_PREDICATION_OP_NOT_EQUAL_ZERO
                                                                       : D3D12_PREDICATION_OP_EQUAL_ZERO;
                ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &rect);
                ID3D12GraphicsCommandList_SetPredication(list, i < 4 ? gpu : input, i < 4 && (i & 1) ? 16 : 8,
                                                         op);
                ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
            }
            ID3D12GraphicsCommandList_SetPredication(list, NULL, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
        }
        transition_region(list, image, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION source = {.pResource = image};
        ID3D12GraphicsCommandList_CopyTextureRegion(list, output, 0, 0, 0, &source, NULL);
        OK(ID3D12GraphicsCommandList_Close(list));
        ID3D12CommandList *cmd = (ID3D12CommandList *)list;
        ID3D12CommandQueue_ExecuteCommandLists(queue, 1, &cmd);
        OK(ID3D12CommandQueue_Signal(queue, done, pass + 1));
        OK(ID3D12Fence_SetEventOnCompletion(done, pass + 1, NULL));
        if (!pass)
            continue;
        uint64_t *results = NULL;
        D3D12_RANGE range = {8, 24};
        OK(ID3D12Resource_Map(cpu, 0, &range, (void **)&results));
        errors += results[1] != 1 || results[2] != 0;
        TRACE("queries pass=%u visible=%llu hidden=%llu", pass, (unsigned long long)results[1],
              (unsigned long long)results[2]);
        ID3D12Resource_Unmap(cpu, 0, &none);
        range = (D3D12_RANGE){0, (h - 1) * fp->RowPitch + 4 * w};
        uint32_t *pixels = NULL;
        OK(ID3D12Resource_Map(output->pResource, 0, &range, (void **)&pixels));
        for (unsigned i = 0; i < 6; ++i) {
            uint32_t expected = (i == 0 || i == 3 || i == pass + 3) ? 0xff00ff00u : 0xffff00ffu;
            for (unsigned y = 0; y < h; ++y)
                for (unsigned x = i * w / 6; x < (i + 1) * w / 6; ++x)
                    errors += pixels[y * (fp->RowPitch / 4) + x] != expected;
        }
        ID3D12Resource_Unmap(output->pResource, 0, &none);
    }
    ID3D12Resource_Unmap(input, 0, &none);
    ID3D12Resource_Release(input);
    ID3D12Resource_Release(cpu);
    ID3D12Resource_Release(gpu);
    ID3D12QueryHeap_Release(heap);
    ID3D12Fence_Release(done);
    TRACE("predication %s query64=1 pixels=%u errors=%u", errors ? "FAIL" : "PASS", 2 * w * h, errors);
    return errors ? 2 : 0;
}

/* Optional --timestamps. Sample the GPU before, amid and after the
 * workload. The same ticks must resolve again at a second byte offset.
 * The host never sends a CPU clock reading in place of a GPU timestamp. */
static int test_timestamps;
static int timestamp_test(ID3D12Device *dev, ID3D12CommandQueue *queue, ID3D12CommandAllocator *allocator,
                          ID3D12GraphicsCommandList *list, ID3D12PipelineState *pipeline,
                          ID3D12RootSignature *root, ID3D12Resource *image, D3D12_CPU_DESCRIPTOR_HANDLE rtv,
                          const D3D12_TEXTURE_COPY_LOCATION *output) {
    UINT64 frequency, previous = 0;
    LARGE_INTEGER cpu;
    if (!QueryPerformanceFrequency(&cpu))
        return 2;
    OK(ID3D12CommandQueue_GetTimestampFrequency(queue, &frequency));
    if (!frequency)
        return 2;
    ID3D12Fence *done = NULL;
    OK(ID3D12Device_CreateFence(dev, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&done));
    ID3D12QueryHeap *heap = NULL;
    D3D12_QUERY_HEAP_DESC desc = {.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP, .Count = 4};
    OK(ID3D12Device_CreateQueryHeap(dev, &desc, &IID_ID3D12QueryHeap, (void **)&heap));
    ID3D12Resource *cpu_results = NULL;
    D3D12_HEAP_PROPERTIES hp = {.CreationNodeMask = 1, .VisibleNodeMask = 1, .Type = D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC d = {.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                             .Width = 64,
                             .Height = 1,
                             .DepthOrArraySize = 1,
                             .MipLevels = 1,
                             .SampleDesc = {1, 0},
                             .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    OK(ID3D12Device_CreateCommittedResource(dev, &hp, 0, &d, D3D12_RESOURCE_STATE_COPY_DEST, NULL,
                                            &IID_ID3D12Resource, (void **)&cpu_results));
    const D3D12_QUERY_TYPE type = D3D12_QUERY_TYPE_TIMESTAMP;
    const D3D12_SUBRESOURCE_FOOTPRINT *fp = &output->PlacedFootprint.Footprint;
    unsigned errors = 0;
    enum { draws = 128 };
    for (unsigned pass = 0; pass < 3; ++pass) {
        OK(ID3D12CommandAllocator_Reset(allocator));
        OK(ID3D12GraphicsCommandList_Reset(list, allocator, pipeline));
        D3D12_VIEWPORT vp = {0, 0, fp->Width, fp->Height, 0, 1};
        D3D12_RECT rect = {0, 0, fp->Width, fp->Height};
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(list, root);
        ID3D12GraphicsCommandList_RSSetViewports(list, 1, &vp);
        ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &rect);
        transition_region(list, image, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        ID3D12GraphicsCommandList_OMSetRenderTargets(list, 1, &rtv, FALSE, NULL);
        ID3D12GraphicsCommandList_IASetPrimitiveTopology(list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D12GraphicsCommandList_EndQuery(list, heap, type, 1);
        for (UINT i = 0; i < draws; ++i) {
            if (i == draws / 2)
                ID3D12GraphicsCommandList_EndQuery(list, heap, type, 2);
            ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
        }
        ID3D12GraphicsCommandList_EndQuery(list, heap, type, 3);
        transition_region(list, image, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        ID3D12GraphicsCommandList_ResolveQueryData(list, heap, type, 1, 3, cpu_results, 8);
        ID3D12GraphicsCommandList_ResolveQueryData(list, heap, type, 1, 3, cpu_results, 40);
        OK(ID3D12GraphicsCommandList_Close(list));
        ID3D12CommandList *cmd = (ID3D12CommandList *)list;
        LARGE_INTEGER start, submitted, complete;
        QueryPerformanceCounter(&start);
        ID3D12CommandQueue_ExecuteCommandLists(queue, 1, &cmd);
        QueryPerformanceCounter(&submitted);
        OK(ID3D12CommandQueue_Signal(queue, done, pass + 1));
        OK(ID3D12Fence_SetEventOnCompletion(done, pass + 1, NULL));
        QueryPerformanceCounter(&complete);
        uint64_t *results = NULL;
        D3D12_RANGE range = {8, 64}, none = {0};
        OK(ID3D12Resource_Map(cpu_results, 0, &range, (void **)&results));
        for (unsigned i = 1; i <= 3; i++)
            errors += results[i] != results[i + 4];
        errors += previous > results[1] || results[1] > results[2] || results[2] > results[3] ||
                  results[1] == results[3];
        previous = results[3];
        TRACE("timestamps pass=%u draws=%u hz=%llu ticks=%llu,%llu,%llu gpu_us=%llu execute_us=%llu "
              "wait_us=%llu errors=%u",
              pass, draws, (unsigned long long)frequency, (unsigned long long)results[1],
              (unsigned long long)results[2], (unsigned long long)results[3],
              (unsigned long long)((results[3] - results[1]) * 1000000 / frequency),
              (unsigned long long)((submitted.QuadPart - start.QuadPart) * 1000000 / cpu.QuadPart),
              (unsigned long long)((complete.QuadPart - submitted.QuadPart) * 1000000 / cpu.QuadPart), errors);
        ID3D12Resource_Unmap(cpu_results, 0, &none);
    }
    ID3D12Resource_Release(cpu_results);
    ID3D12QueryHeap_Release(heap);
    ID3D12Fence_Release(done);
    return errors ? 2 : 0;
}
