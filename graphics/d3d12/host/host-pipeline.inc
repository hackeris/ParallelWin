/* Guest command batches and shader blobs are copied before validation.
 * Preflight checks IDs, resource states and descriptor slots before recording. */
static uint32_t read_le32(const uint8_t *p) {
    uint32_t x;
    memcpy(&x, p, sizeof(x));
    return x;
}
static int dxbc(const uint8_t *data, unsigned n, int signature) {
    if (n < 36 || n > PW12_MAX_READ || memcmp(data, "DXBC", 4) || read_le32(data + 24) != n)
        return 0;
    unsigned count = read_le32(data + 28);
    if (!count || count > 64 || count > (n - 32) / 4)
        return 0;
    unsigned found = 0;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t offset = read_le32(data + 32 + i * 4);
        if (offset < 32 + count * 4 || offset > n - 8 || read_le32(data + offset + 4) > n - offset - 8)
            return 0;
        const uint8_t *p = data + offset;
        int selected = signature ? !memcmp(p, "RTS0", 4)
                                 : (!memcmp(p, "SHDR", 4) || !memcmp(p, "SHEX", 4) || !memcmp(p, "DXIL", 4));
        found += selected;
    }
    return found == 1;
}
static HRESULT root_create(const request *r, struct slot *s, const uint8_t *payload, unsigned bytes) {
    if (!dxbc(payload, bytes, 1) || r->a[0] > 1)
        return E_INVALIDARG;
    ID3D12VersionedRootSignatureDeserializer *ds = NULL;
    TRY(vkd3d_create_versioned_root_signature_deserializer(
        payload, bytes, &IID_ID3D12VersionedRootSignatureDeserializer, (void **)&ds));
    const D3D12_VERSIONED_ROOT_SIGNATURE_DESC *d = NULL;
    HRESULT hr = ID3D12VersionedRootSignatureDeserializer_GetRootSignatureDescAtVersion(
        ds, D3D_ROOT_SIGNATURE_VERSION_1_1, &d);
    if (SUCCEEDED(hr))
        hr = d ? validate_signature(s, &d->Desc_1_1) : E_INVALIDARG;
    ID3D12VersionedRootSignatureDeserializer_Release(ds);
    if (FAILED(hr))
        return hr;
    return ID3D12Device_CreateRootSignature(device, r->a[0], payload, bytes, &IID_ID3D12RootSignature,
                                            (void **)&s->as.root);
}
static unsigned vertex_size(uint32_t format) {
    switch (format) {
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
        return 4;
    case DXGI_FORMAT_R32G32_FLOAT:
        return 8;
    case DXGI_FORMAT_R32G32B32_FLOAT:
        return 12;
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
        return 16;
    default:
        return 0;
    }
}
static HRESULT pipeline_create(const request *r, struct slot *s, const uint8_t *payload, unsigned bytes) {
    struct slot *root = get(r->a[0], PW12_ROOT);
    if (!root || r->x > 1)
        return E_INVALIDARG;
    s->root = r->a[0];
    if (s->kind == PW12_COMPUTE) {
        if (root->table_resource || !dxbc(payload, bytes, 0))
            return E_INVALIDARG;
        D3D12_COMPUTE_PIPELINE_STATE_DESC p = {
            .pRootSignature = root->as.root, .CS = {payload, bytes}, .NodeMask = (UINT)r->x};
        return ID3D12Device_CreateComputePipelineState(device, &p, &IID_ID3D12PipelineState,
                                                       (void **)&s->as.pso);
    }
    if ((root->param_count && !root->table_resource) || !valid_color(r->a[1]) || r->a[2] > bytes ||
        r->a[3] > bytes - r->a[2] || r->y > PW12_MAX_INPUT ||
        r->y * sizeof(struct pw12_element) != bytes - r->a[2] - r->a[3] || !dxbc(payload, r->a[2], 0) ||
        !dxbc(payload + r->a[2], r->a[3], 0) || r->a[4] < D3D12_CULL_MODE_NONE ||
        r->a[4] > D3D12_CULL_MODE_BACK || r->a[5] > 3 || r->a[7] > 15)
        return E_INVALIDARG;
    s->format = r->a[1];
    D3D12_GRAPHICS_PIPELINE_STATE_DESC p = {.pRootSignature = root->as.root, .NodeMask = (UINT)r->x};
    struct pw12_element elements[PW12_MAX_INPUT];
    D3D12_INPUT_ELEMENT_DESC inputs[PW12_MAX_INPUT] = {0};
    if (r->y) {
        memcpy(elements, payload + r->a[2] + r->a[3], (size_t)r->y * sizeof(*elements));
        unsigned cursor = 0;
        for (unsigned i = 0; i < r->y; ++i) {
            struct pw12_element *e = elements + i;
            unsigned n = vertex_size(e->format);
            if (!n || !e->semantic[0] || !memchr(e->semantic, 0, sizeof(e->semantic)) || e->slot || e->step ||
                e->classification != D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA || e->index > 31)
                return OUT_OF_SCOPE;
            unsigned offset = e->offset == D3D12_APPEND_ALIGNED_ELEMENT ? cursor : e->offset;
            if ((offset & 3) || offset > 2048 - n)
                return E_INVALIDARG;
            cursor = offset + n;
            if (cursor > s->element_end)
                s->element_end = cursor;
            inputs[i] =
                (D3D12_INPUT_ELEMENT_DESC){.SemanticName = e->semantic,
                                           .SemanticIndex = e->index,
                                           .Format = (DXGI_FORMAT)e->format,
                                           .AlignedByteOffset = offset,
                                           .InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA};
        }
        p.InputLayout = (D3D12_INPUT_LAYOUT_DESC){inputs, (UINT)r->y};
    }
    p.VS = (D3D12_SHADER_BYTECODE){payload, r->a[2]};
    p.PS = (D3D12_SHADER_BYTECODE){payload + r->a[2], r->a[3]};
    p.BlendState.RenderTarget[0].RenderTargetWriteMask = (UINT8)r->a[7];
    p.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    p.RasterizerState.CullMode = (D3D12_CULL_MODE)r->a[4];
    p.RasterizerState.FrontCounterClockwise = (r->a[5] & 1) != 0;
    p.RasterizerState.DepthClipEnable = (r->a[5] & 2) != 0;
    p.SampleMask = r->a[6];
    p.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    p.NumRenderTargets = 1;
    p.RTVFormats[0] = (DXGI_FORMAT)s->format;
    p.SampleDesc.Count = 1;
    return ID3D12Device_CreateGraphicsPipelineState(device, &p, &IID_ID3D12PipelineState, (void **)&s->as.pso);
}
static HRESULT publish_upload(struct slot *s, uint64_t offset, const uint8_t *bytes, unsigned n) {
    if (s->kind != PW12_UPLOAD || !n || offset > s->w || n > s->w - offset)
        return E_INVALIDARG;
    D3D12_RANGE empty = {0, 0}, written = {(SIZE_T)offset, (SIZE_T)offset + n};
    uint8_t *dst = NULL;
    TRY(ID3D12Resource_Map(s->as.resource, 0, &empty, (void **)&dst));
    memcpy(dst + written.Begin, bytes, n);
    ID3D12Resource_Unmap(s->as.resource, 0, &written);
    return S_OK;
}
struct command_state {
    struct slot *pso, *graphics, *compute, *rtv, *view_heap, *view;
    unsigned index;
    unsigned viewport, scissor, topology, addresses, vertex_size, vertex_stride;
    uint64_t work;
};
static HRESULT validate_command(const command *c, struct command_state *st, struct batch *b, uint32_t *states) {
    struct slot *s = get(c->id, 0);
    struct slot *other = get(c->other, 0);
    switch (c->op) {
    case PW12_PSO:
        if (!s || (s->kind != PW12_GRAPHICS && s->kind != PW12_COMPUTE))
            return E_INVALIDARG;
        st->pso = s;
        break;
    case PW12_ROOT_GFX:
    case PW12_ROOT_CS:
        if (!s || s->kind != PW12_ROOT)
            return E_INVALIDARG;
        if (c->op == PW12_ROOT_GFX) {
            if (st->graphics != s)
                st->view = NULL;
            st->graphics = s;
        } else {
            if (st->compute != s)
                st->addresses = 0;
            st->compute = s;
        }
        break;
    case PW12_VIEWPORT: {
        float depths[2];
        memcpy(depths, c->a, sizeof(depths));
        for (unsigned i = 0; i < 4; ++i)
            if (!isfinite(c->rgba[i]) || fabsf(c->rgba[i]) > 16384)
                return E_INVALIDARG;
        if (c->rgba[2] <= 0 || c->rgba[3] <= 0 ||
            !(depths[0] >= 0 && depths[0] <= 1 && depths[1] >= 0 && depths[1] <= 1))
            return E_INVALIDARG;
        st->viewport = 1;
        return S_OK;
    }
    case PW12_SCISSOR:
        if (c->a[0] > c->a[2] || c->a[1] > c->a[3] || c->a[2] > 32767 || c->a[3] > 32767)
            return E_INVALIDARG;
        st->scissor = 1;
        return S_OK;
    case PW12_TOPOLOGY:
        if (c->a[0] != D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST)
            return OUT_OF_SCOPE;
        st->topology = 1;
        return S_OK;
    case PW12_SET_HEAP:
        if (!s || s->kind != PW12_HEAP || !s->views)
            return E_INVALIDARG;
        if (st->view_heap != s)
            st->view = NULL;
        st->view_heap = s;
        break;
    case PW12_SET_TABLE:
        if (!s || s != st->view_heap || !st->graphics || !st->graphics->table_resource || c->aux >= s->w)
            return E_INVALIDARG;
        st->view = get(s->views[c->aux].resource, st->graphics->table_resource);
        if (!st->view || (st->view->kind == PW12_IMAGE && !st->view->sampled))
            return E_INVALIDARG;
        st->index = c->aux;
        b->pinned[st->view - slots] = 1;
        break;
    case PW12_RTV:
        if (!s || s->kind != PW12_IMAGE || s->sampled || !other || other->kind != PW12_HEAP || other->views ||
            c->aux >= other->w)
            return E_INVALIDARG;
        st->rtv = s;
        b->pinned[other - slots] = 1;
        break;
    case PW12_VERTEX_BUFFER:
        if (!s || s->kind != PW12_UPLOAD || c->offset > s->w || c->a[0] > s->w - c->offset || !c->a[1] ||
            c->a[1] > 2048)
            return E_INVALIDARG;
        st->vertex_size = c->a[0];
        st->vertex_stride = c->a[1];
        break;
    case PW12_DRAW:
        if (!st->pso || st->pso->kind != PW12_GRAPHICS || !st->graphics ||
            get(st->pso->root, PW12_ROOT) != st->graphics || !st->rtv || st->rtv->format != st->pso->format ||
            states[st->rtv - slots] != D3D12_RESOURCE_STATE_RENDER_TARGET || !st->viewport || !st->scissor ||
            !st->topology)
            return E_INVALIDARG;
        if (st->graphics->table_resource) {
            unsigned state = st->graphics->table_resource == PW12_IMAGE
                                 ? D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
                                 : D3D12_RESOURCE_STATE_GENERIC_READ;
            if (!st->view || states[st->view - slots] != state || b->view_count >= PW12_MAX_COMMANDS)
                return E_INVALIDARG;
            b->views[b->view_count].heap = st->view_heap;
            b->views[b->view_count++].index = st->index;
        }
        if (c->a[0] > 65536 || c->a[1] > 1024)
            return OUT_OF_SCOPE;
        if (c->a[0] && st->pso->element_end &&
            (!st->vertex_stride ||
             ((uint64_t)c->a[0] + c->a[2] - 1) * st->vertex_stride + st->pso->element_end > st->vertex_size))
            return E_INVALIDARG;
        st->work += (uint64_t)c->a[0] * c->a[1];
        return st->work <= 1048576 ? S_OK : OUT_OF_SCOPE;
    case PW12_ADDRESS: {
        unsigned index = c->a[0], kind = c->a[1];
        if (!st->compute || index >= st->compute->param_count || kind != st->compute->param_type[index] || !s ||
            c->offset >= s->w || (c->offset & 3u))
            return E_INVALIDARG;
        if (kind == D3D12_ROOT_PARAMETER_TYPE_SRV && s->kind != PW12_UPLOAD)
            return OUT_OF_SCOPE;
        if (kind == D3D12_ROOT_PARAMETER_TYPE_UAV &&
            (s->kind != PW12_BUFFER || states[s - slots] != D3D12_RESOURCE_STATE_UNORDERED_ACCESS))
            return OUT_OF_SCOPE;
        st->addresses |= 1u << index;
        break;
    }
    case PW12_DISPATCH:
        if (!st->pso || st->pso->kind != PW12_COMPUTE || !st->compute ||
            get(st->pso->root, PW12_ROOT) != st->compute ||
            st->addresses != (1u << st->compute->param_count) - 1u)
            return E_INVALIDARG;
        if (c->a[0] > 512 || c->a[1] > 512 || c->a[2] > 512)
            return OUT_OF_SCOPE;
        st->work += (uint64_t)c->a[0] * c->a[1] * c->a[2] * 1024u;
        return st->work <= 1048576 ? S_OK : OUT_OF_SCOPE;
    case PW12_COPY_BUFFER:
        if (!s || !other || other->kind != PW12_READBACK ||
            !(s->kind == PW12_UPLOAD ||
              (s->kind == PW12_BUFFER && states[s - slots] == D3D12_RESOURCE_STATE_COPY_SOURCE)) ||
            !c->a[0] || c->offset > s->w || c->a[0] > s->w - c->offset || c->a[1] > other->w ||
            c->a[0] > other->w - c->a[1])
            return E_INVALIDARG;
        b->pinned[other - slots] = 1;
        break;
    default:
        return E_INVALIDARG;
    }
    b->pinned[s - slots] = 1;
    return S_OK;
}
static void emit_command(ID3D12GraphicsCommandList *list, const command *c) {
    struct slot *s = get(c->id, 0);
    switch (c->op) {
    case PW12_PSO:
        ID3D12GraphicsCommandList_SetPipelineState(list, s->as.pso);
        break;
    case PW12_ROOT_GFX:
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(list, s->as.root);
        break;
    case PW12_ROOT_CS:
        ID3D12GraphicsCommandList_SetComputeRootSignature(list, s->as.root);
        break;
    case PW12_VIEWPORT: {
        D3D12_VIEWPORT vp = {c->rgba[0], c->rgba[1], c->rgba[2], c->rgba[3]};
        memcpy(&vp.MinDepth, c->a, 2 * sizeof(float));
        ID3D12GraphicsCommandList_RSSetViewports(list, 1, &vp);
        break;
    }
    case PW12_SCISSOR: {
        D3D12_RECT sc = {(LONG)c->a[0], (LONG)c->a[1], (LONG)c->a[2], (LONG)c->a[3]};
        ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &sc);
        break;
    }
    case PW12_TOPOLOGY:
        ID3D12GraphicsCommandList_IASetPrimitiveTopology(list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        break;
    case PW12_SET_HEAP:
        ID3D12GraphicsCommandList_SetDescriptorHeaps(list, 1, &s->as.heap);
        break;
    case PW12_SET_TABLE: {
        D3D12_GPU_DESCRIPTOR_HANDLE gpu;
        s->as.heap->lpVtbl->GetGPUDescriptorHandleForHeapStart(s->as.heap, &gpu);
        gpu.ptr += (uint64_t)c->aux * ID3D12Device_GetDescriptorHandleIncrementSize(
                                          device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(list, 0, gpu);
        break;
    }
    case PW12_RTV: {
        ID3D12DescriptorHeap *heap = get(c->other, PW12_HEAP)->as.heap;
        D3D12_CPU_DESCRIPTOR_HANDLE cpu;
        heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(heap, &cpu);
        cpu.ptr +=
            c->aux * ID3D12Device_GetDescriptorHandleIncrementSize(device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        ID3D12Device_CreateRenderTargetView(device, s->as.resource, NULL, cpu);
        ID3D12GraphicsCommandList_OMSetRenderTargets(list, 1, &cpu, FALSE, NULL);
        break;
    }
    case PW12_VERTEX_BUFFER: {
        D3D12_VERTEX_BUFFER_VIEW view = {ID3D12Resource_GetGPUVirtualAddress(s->as.resource) + c->offset,
                                         c->a[0], c->a[1]};
        ID3D12GraphicsCommandList_IASetVertexBuffers(list, 0, 1, &view);
        break;
    }
    case PW12_DRAW:
        ID3D12GraphicsCommandList_DrawInstanced(list, c->a[0], c->a[1], c->a[2], c->a[3]);
        break;
    case PW12_ADDRESS: {
        D3D12_GPU_VIRTUAL_ADDRESS address = ID3D12Resource_GetGPUVirtualAddress(s->as.resource) + c->offset;
        if (c->a[1] == D3D12_ROOT_PARAMETER_TYPE_SRV)
            ID3D12GraphicsCommandList_SetComputeRootShaderResourceView(list, c->a[0], address);
        else
            ID3D12GraphicsCommandList_SetComputeRootUnorderedAccessView(list, c->a[0], address);
        break;
    }
    case PW12_DISPATCH:
        ID3D12GraphicsCommandList_Dispatch(list, c->a[0], c->a[1], c->a[2]);
        break;
    case PW12_COPY_BUFFER:
        ID3D12GraphicsCommandList_CopyBufferRegion(list, get(c->other, PW12_READBACK)->as.resource, c->a[1],
                                                   s->as.resource, c->offset, c->a[0]);
        break;
    }
}
