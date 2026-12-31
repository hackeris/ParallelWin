#include "fixture.h"
typedef HRESULT(WINAPI *serialize_fn)(const D3D12_ROOT_SIGNATURE_DESC *, D3D_ROOT_SIGNATURE_VERSION,
                                      ID3DBlob **, ID3DBlob **);
static serialize_fn serialize;
static int test_sparse, test_phi;
/* Compile against the same bindings as the ordinary compute test. A
 * rejected optional instruction must leave the device usable for it. */
static int optional_shader_test(ID3D12Device *dev, ID3D12RootSignature *root) {
    D3D12_FEATURE_DATA_SHADER_MODEL model = {D3D_SHADER_MODEL_6_0};
    OK(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_SHADER_MODEL, &model, sizeof(model)));
    if (model.HighestShaderModel < D3D_SHADER_MODEL_6_0)
        return 0;
    D3D12_FEATURE_DATA_D3D12_OPTIONS1 ops;
    OK(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_D3D12_OPTIONS1, &ops, sizeof(ops)));
    const D3D12_SHADER_BYTECODE shaders[] = {{wave_dxil, sizeof(wave_dxil)}, {int64_dxil, sizeof(int64_dxil)}};
    const BOOL allowed[] = {ops.WaveOps, ops.Int64ShaderOps};
    for (unsigned i = 0; i < ARRAYSIZE(shaders); ++i) {
        ID3D12PipelineState *pso = NULL;
        D3D12_COMPUTE_PIPELINE_STATE_DESC c = {.pRootSignature = root, .CS = shaders[i]};
        HRESULT hr = ID3D12Device_CreateComputePipelineState(dev, &c, &IID_ID3D12PipelineState, (void **)&pso);
        if (allowed[i] ? (FAILED(hr) || !pso) : (hr != E_INVALIDARG || pso)) {
            TRACE("FAIL optional shader %u expected=%d hr=%08x", i, (int)allowed[i], (unsigned)hr);
            return 2;
        }
        if (pso)
            ID3D12PipelineState_Release(pso);
    }
    OK(ID3D12Device_GetDeviceRemovedReason(dev));
    TRACE("optional DXIL wave=%u int64=%u verified", (unsigned)ops.WaveOps, (unsigned)ops.Int64ShaderOps);
    return 0;
}
static void load_constants(ID3D12GraphicsCommandList *list, ID3D12Resource *local, ID3D12Resource *upload,
                           UINT offset, UINT size) {
    ID3D12GraphicsCommandList_CopyBufferRegion(list, local, offset, upload, offset, size);
    D3D12_RESOURCE_BARRIER barrier = {
        .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {.pResource = local,
                       .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                       .StateBefore = D3D12_RESOURCE_STATE_COPY_DEST,
                       .StateAfter = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER}};
    ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &barrier);
}
static int pipeline_test(ID3D12Device *dev, ID3D12CommandQueue *queue, ID3D12CommandAllocator *allocator,
                         ID3D12GraphicsCommandList *list, ID3D12Fence *fence, D3D12_CPU_DESCRIPTOR_HANDLE rtv) {
    unsigned errors = 0;
    for (unsigned phase = 0; phase < 6u + test_sparse + test_phi; ++phase) {
        const int compute = phase >= 2, dxil = phase != 0, persistent = phase >= 3,
                  sparse = phase == 6 && test_sparse, phi = phase >= 6 && !sparse,
                  cbv = phase == 4 || phase == 5, default_cbv = phase == 5;
        UINT64 value = 4 + phase;
        struct indirect_test indirect = {0};
        if (test_indirect && (phase == 1 || phase == 3 || phase == 5) &&
            create_indirect(dev, &indirect,
                            compute ? D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH
                                    : D3D12_INDIRECT_ARGUMENT_TYPE_DRAW,
                            phase == 5))
            return 2;
        TRACE("test %s%s start",
              phi           ? "compute unreachable PHI predecessor"
              : sparse      ? "compute sparse registers"
              : default_cbv ? "compute DEFAULT CBV"
              : cbv         ? "compute root CBV"
              : compute     ? "compute DXIL"
              : dxil        ? "draw DXIL"
                            : "draw DXBC",
              persistent ? " persistent" : "");
        ULONGLONG start = GetTickCount64();
        OK(ID3D12CommandAllocator_Reset(allocator));
        OK(ID3D12GraphicsCommandList_Reset(list, allocator, NULL));
        D3D12_ROOT_PARAMETER p[3] = {
            {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV},
            {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV},
            {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS, .Constants = {1700000000, 0, 24}}};
        if (sparse) {
            p[0].Descriptor = (D3D12_ROOT_DESCRIPTOR){100100000, 3};
            p[1].Descriptor = (D3D12_ROOT_DESCRIPTOR){300000000, 7};
        }
        if (cbv)
            p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        D3D12_ROOT_SIGNATURE_DESC root_desc = {.NumParameters = sparse ? 3 : compute ? 2 : 0,
                                               .pParameters = compute ? p : NULL};
        ID3DBlob *blob = NULL;
        ID3D12RootSignature *root = NULL;
        ID3D12PipelineState *pipeline = NULL;
        OK(serialize(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, NULL));
        OK(ID3D12Device_CreateRootSignature(dev, 0, ID3D10Blob_GetBufferPointer(blob),
                                            ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature,
                                            (void **)&root));
        ID3D10Blob_Release(blob);
        const UINT width = 37, height = 23;
        ID3D12Resource *dest = NULL, *src = NULL, *upload = NULL, *local = NULL;
        D3D12_HEAP_PROPERTIES props = {
            .CreationNodeMask = 1, .VisibleNodeMask = 1, .Type = D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC buf = {.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                   .Width = 256,
                                   .Height = 1,
                                   .DepthOrArraySize = 1,
                                   .MipLevels = 1,
                                   .SampleDesc = {1, 0},
                                   .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
        D3D12_RANGE empty = {0, 0}, full = {0, 256};
        D3D12_TEXTURE_COPY_LOCATION dst = {.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
        UINT64 bytes = 256;
        /* Exercise the last 64 DWORDs, beyond the first transport packet. */
        const UINT uav_offset = test_buffers && (phase == 2 || phase == 3)
                                    ? (phase == 2 ? 288u : 1024u) * 1024u - 256u
                                    : 0;
        unsigned seed = 0x1000u * (phase + 1);
        if (compute) {
            if (phase == 2 && optional_shader_test(dev, root))
                return 2;
            D3D12_COMPUTE_PIPELINE_STATE_DESC c = {.pRootSignature = root,
                                                   .CS = {transform_dxil, sizeof(transform_dxil)}};
            if (cbv)
                c.CS = (D3D12_SHADER_BYTECODE){transform_cbv_dxil, sizeof(transform_cbv_dxil)};
            if (sparse)
                c.CS = (D3D12_SHADER_BYTECODE){sparse_dxil, sizeof(sparse_dxil)};
            if (phi) {
                static BYTE shader[16384];
                FILE *f = fopen("phi.dxil", "rb");
                if (!f) {
                    TRACE("FAIL build and copy phi.dxil before running --phi");
                    return 2;
                }
                size_t n = fread(shader, 1, sizeof(shader), f);
                int ok = n && feof(f) && !ferror(f);
                fclose(f);
                if (!ok)
                    return 2;
                c.CS = (D3D12_SHADER_BYTECODE){shader, n};
            }
            OK(ID3D12Device_CreateComputePipelineState(dev, &c, &IID_ID3D12PipelineState, (void **)&pipeline));
            buf.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            buf.Width += uav_offset;
            OK(ID3D12Device_CreateCommittedResource(dev, &props, D3D12_HEAP_FLAG_NONE, &buf,
                                                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS, NULL,
                                                    &IID_ID3D12Resource, (void **)&src));
            buf.Flags = 0;
            buf.Width -= uav_offset;
            if (default_cbv)
                OK(ID3D12Device_CreateCommittedResource(dev, &props, D3D12_HEAP_FLAG_NONE, &buf,
                                                        D3D12_RESOURCE_STATE_COPY_DEST, NULL,
                                                        &IID_ID3D12Resource, (void **)&local));
            props.Type = D3D12_HEAP_TYPE_UPLOAD;
            OK(ID3D12Device_CreateCommittedResource(dev, &props, D3D12_HEAP_FLAG_NONE, &buf,
                                                    D3D12_RESOURCE_STATE_GENERIC_READ, NULL,
                                                    &IID_ID3D12Resource, (void **)&upload));
            uint32_t *input = NULL;
            OK(ID3D12Resource_Map(upload, 0, &empty, (void **)&input));
            for (unsigned i = 0; i < 64; ++i)
                input[i] = seed + i * 17;
            if (!persistent)
                ID3D12Resource_Unmap(upload, 0, &full);
            ID3D12GraphicsCommandList_SetComputeRootSignature(list, root);
            ID3D12GraphicsCommandList_SetPipelineState(list, pipeline);
            if (cbv)
                ID3D12GraphicsCommandList_SetComputeRootConstantBufferView(
                    list, 0, ID3D12Resource_GetGPUVirtualAddress(local ? local : upload));
            else
                ID3D12GraphicsCommandList_SetComputeRootShaderResourceView(
                    list, 0, ID3D12Resource_GetGPUVirtualAddress(upload));
            ID3D12GraphicsCommandList_SetComputeRootUnorderedAccessView(
                list, 1, ID3D12Resource_GetGPUVirtualAddress(src) + uav_offset);
            /* Fill only seven words. All other reads must see the zeros in
             * the committed buffer, even though every upload word is nonzero. */
            if (local)
                load_constants(list, local, upload, 0, 7 * sizeof(UINT));
            if (sparse) {
                UINT words[24];
                for (unsigned i = 0; i < 24; ++i)
                    words[i] = 0x40200000u + i * 13;
                ID3D12GraphicsCommandList_SetComputeRoot32BitConstants(list, 2, 23, words + 1, 1);
                ID3D12GraphicsCommandList_SetComputeRootSignature(list, root);
                ID3D12GraphicsCommandList_SetComputeRoot32BitConstant(list, 2, words[0], 0);
            }
            if (indirect.signature)
                execute_indirect(list, &indirect, 0);
            else
                ID3D12GraphicsCommandList_Dispatch(list, 8, 1, 1);
        } else {
            D3D12_GRAPHICS_PIPELINE_STATE_DESC d = {.pRootSignature = root};
            d.VS = dxil ? (D3D12_SHADER_BYTECODE){dxil_vs, sizeof(dxil_vs)}
                        : (D3D12_SHADER_BYTECODE){dxbc_vs, sizeof(dxbc_vs)};
            d.PS = dxil ? (D3D12_SHADER_BYTECODE){dxil_ps, sizeof(dxil_ps)}
                        : (D3D12_SHADER_BYTECODE){dxbc_ps, sizeof(dxbc_ps)};
            d.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
            d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
            d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
            d.RasterizerState.DepthClipEnable = TRUE;
            d.SampleMask = ~0u;
            d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            d.NumRenderTargets = 1;
            d.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
            d.SampleDesc.Count = 1;
            OK(ID3D12Device_CreateGraphicsPipelineState(dev, &d, &IID_ID3D12PipelineState, (void **)&pipeline));
            D3D12_RESOURCE_DESC color = {.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                         .Width = width,
                                         .Height = height,
                                         .DepthOrArraySize = 1,
                                         .MipLevels = 1,
                                         .Format = d.RTVFormats[0],
                                         .SampleDesc = {1, 0},
                                         .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
                                         .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
            OK(ID3D12Device_CreateCommittedResource(dev, &props, D3D12_HEAP_FLAG_NONE, &color,
                                                    D3D12_RESOURCE_STATE_RENDER_TARGET, NULL,
                                                    &IID_ID3D12Resource, (void **)&src));
            ID3D12Device_CreateRenderTargetView(dev, src, NULL, rtv);
            ID3D12Device_GetCopyableFootprints(dev, &color, 0, 1, 0, &dst.PlacedFootprint, NULL, NULL, &bytes);
            D3D12_VIEWPORT vp = {0, 0, width, height, 0, 1};
            D3D12_RECT sc = {0, 0, width, height};
            FLOAT magenta[4] = {1, 0, 1, 1};
            ID3D12GraphicsCommandList_ClearRenderTargetView(list, rtv, magenta, 0, NULL);
            ID3D12GraphicsCommandList_SetGraphicsRootSignature(list, root);
            ID3D12GraphicsCommandList_SetPipelineState(list, pipeline);
            ID3D12GraphicsCommandList_RSSetViewports(list, 1, &vp);
            ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &sc);
            ID3D12GraphicsCommandList_OMSetRenderTargets(list, 1, &rtv, FALSE, NULL);
            ID3D12GraphicsCommandList_IASetPrimitiveTopology(list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            if (indirect.signature)
                execute_indirect(list, &indirect, 0);
            else
                ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
        }
        props.Type = D3D12_HEAP_TYPE_READBACK;
        buf.Width = bytes;
        OK(ID3D12Device_CreateCommittedResource(dev, &props, D3D12_HEAP_FLAG_NONE, &buf,
                                                D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                                (void **)&dest));
        D3D12_RESOURCE_BARRIER b = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                    .Transition = {.pResource = src,
                                                   .Subresource = 0,
                                                   .StateBefore = compute
                                                                      ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS
                                                                      : D3D12_RESOURCE_STATE_RENDER_TARGET,
                                                   .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
        ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &b);
        if (compute)
            ID3D12GraphicsCommandList_CopyBufferRegion(list, dest, 0, src, uav_offset, bytes);
        else {
            D3D12_TEXTURE_COPY_LOCATION source = {.pResource = src,
                                                  .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
            dst.pResource = dest;
            ID3D12GraphicsCommandList_CopyTextureRegion(list, &dst, 0, 0, 0, &source, NULL);
        }
        OK(ID3D12GraphicsCommandList_Close(list));
        if (indirect.signature)
            write_indirect(&indirect, compute);
        ID3D12CommandList *cmd = (ID3D12CommandList *)list;
        ID3D12CommandQueue_ExecuteCommandLists(queue, 1, &cmd);
        OK(ID3D12CommandQueue_Signal(queue, fence, value));
        ULONGLONG deadline = GetTickCount64() + 5000;
        UINT64 done = 0;
        while ((done = ID3D12Fence_GetCompletedValue(fence)) < value && GetTickCount64() < deadline)
            Sleep(1);
        if (done != value) {
            TRACE("FAIL fence=%llu", (unsigned long long)done);
            return 2;
        }
        if (persistent)
            ID3D12Resource_Unmap(upload, 0, &empty);
        D3D12_RANGE r = {0, (SIZE_T)bytes};
        uint32_t *data = NULL;
        OK(ID3D12Resource_Map(dest, 0, &r, (void **)&data));
        unsigned bad = 0;
        if (compute) {
            for (unsigned i = 0; i < 64; ++i) {
                unsigned expected = 0x40200000u + (default_cbv && i >= 7 ? 0 : seed + i * 17) * 19u + i +
                                    (sparse ? i % 24 * 13 : 0);
                bad += data[i] != (phi ? i + 1 : expected);
            }
            if (phi && !bad)
                TRACE("D3D12_PHI_OK iterations=1..64");
            if (sparse && !bad)
                TRACE("D3D12_SPARSE_OK constants=24 threads=64 spaces=3");
        } else {
            for (unsigned y = 0; y < height; ++y)
                for (unsigned x = 0; x < width; ++x)
                    bad += data[y * (dst.PlacedFootprint.Footprint.RowPitch / 4) + x] != 0xff00ff00u;
        }
        errors += bad;
        TRACE("phase=%u count=%u first=%08x errors=%u ms=%llu", phase, compute ? 64 : width * height, data[0],
              bad, (unsigned long long)(GetTickCount64() - start));
        ID3D12Resource_Unmap(dest, 0, &empty);
        if (indirect.signature)
            release_indirect(&indirect);
        if (phase == 1 && test_queries &&
            query_test(dev, queue, allocator, list, pipeline, root, src, rtv, &dst))
            return 2;
        if (phase == 1 && test_timestamps &&
            timestamp_test(dev, queue, allocator, list, pipeline, root, src, rtv, &dst))
            return 2;
        if (local)
            ID3D12Resource_Release(local);
        if (upload)
            ID3D12Resource_Release(upload);
        ID3D12Resource_Release(dest);
        ID3D12Resource_Release(src);
        ID3D12PipelineState_Release(pipeline);
        ID3D12RootSignature_Release(root);
    }
    TRACE("pipeline %s errors=%u", errors ? "FAIL" : "PASS", errors);
    return !!errors;
}
