/* Serialized root signatures and shader bytes are copied to the host once,
 * at object creation. All recorded commands use generation-checked IDs. */
typedef struct pw12_blob {
    ID3D10BlobVtbl *table;
    LONG refs;
    size_t size;
    unsigned char data[];
} pw12_blob;
static HRESULT STDMETHODCALLTYPE blob_query(ID3D10Blob *self, REFIID iid, void **out) {
    if (!out)
        return E_POINTER;
    *out = NULL;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_ID3D10Blob))
        return E_NOINTERFACE;
    *out = self;
    InterlockedIncrement(&((pw12_blob *)self)->refs);
    return S_OK;
}
static ULONG STDMETHODCALLTYPE blob_addref(ID3D10Blob *self) {
    return InterlockedIncrement(&((pw12_blob *)self)->refs);
}
static ULONG STDMETHODCALLTYPE blob_release(ID3D10Blob *self) {
    ULONG n = InterlockedDecrement(&((pw12_blob *)self)->refs);
    if (!n)
        free_bytes(self);
    return n;
}
static void *STDMETHODCALLTYPE blob_ptr(ID3D10Blob *self) {
    return ((pw12_blob *)self)->data;
}
static SIZE_T STDMETHODCALLTYPE blob_size(ID3D10Blob *self) {
    return ((pw12_blob *)self)->size;
}
static ID3D10BlobVtbl blob_vtbl = {blob_query, blob_addref, blob_release, blob_ptr, blob_size};
static HRESULT STDMETHODCALLTYPE Device_CreateRootSignature(ID3D12Device *This, UINT node_mask,
                                                            const void *bytecode, SIZE_T bytecode_length,
                                                            REFIID riid, void **root_signature) {
    if (!bytecode || bytecode_length < 32 || bytecode_length > PW12_MAX_READ || node_mask > 1)
        return E_INVALIDARG;
    req r = MAKE(PW12_ROOT, 0);
    r.a[0] = node_mask;
    return object_bytes(O, r, &table_RootSignature, &IID_ID3D12RootSignature, riid, root_signature, bytecode,
                        (uint32_t)bytecode_length);
}
static HRESULT STDMETHODCALLTYPE Device_CreateComputePipelineState(
    ID3D12Device *This, const D3D12_COMPUTE_PIPELINE_STATE_DESC *desc, REFIID riid, void **pipeline_state) {
    if (!desc || !kind_of(desc->pRootSignature, PW12_ROOT) || !desc->CS.pShaderBytecode ||
        !desc->CS.BytecodeLength || desc->CS.BytecodeLength > PW12_MAX_READ ||
        desc->CachedPSO.CachedBlobSizeInBytes || desc->Flags || desc->NodeMask > 1)
        return UNSUPPORTED;
    req r = MAKE(PW12_COMPUTE, 0);
    r.a[0] = ((obj *)desc->pRootSignature)->id;
    r.x = desc->NodeMask;
    return object_bytes(O, r, &table_PipelineState, &IID_ID3D12PipelineState, riid, pipeline_state,
                        desc->CS.pShaderBytecode, (uint32_t)desc->CS.BytecodeLength);
}
static struct pw12_blend encode_blend(const D3D12_RENDER_TARGET_BLEND_DESC *rt) {
    return (struct pw12_blend){rt->SrcBlend,      rt->DestBlend,      rt->BlendOp,
                               rt->SrcBlendAlpha, rt->DestBlendAlpha, rt->BlendOpAlpha};
}
static HRESULT STDMETHODCALLTYPE Device_CreateGraphicsPipelineState(
    ID3D12Device *This, const D3D12_GRAPHICS_PIPELINE_STATE_DESC *desc, REFIID riid, void **pipeline_state) {
    if (!desc || !kind_of(desc->pRootSignature, PW12_ROOT) || !desc->VS.pShaderBytecode ||
        !desc->VS.BytecodeLength ||
        (desc->NumRenderTargets
             ? (!desc->PS.pShaderBytecode || !desc->PS.BytecodeLength)
             : (!(O->dev.features & PW12_DEPTH_ONLY) || desc->PS.BytecodeLength ||
                desc->DSVFormat != DXGI_FORMAT_D32_FLOAT || !desc->DepthStencilState.DepthEnable)) ||
        desc->VS.BytecodeLength > PW12_MAX_READ ||
        desc->PS.BytecodeLength > PW12_MAX_READ - desc->VS.BytecodeLength || desc->DS.BytecodeLength ||
        desc->HS.BytecodeLength || desc->GS.BytecodeLength || desc->StreamOutput.NumEntries ||
        desc->StreamOutput.NumStrides || desc->InputLayout.NumElements > PW12_MAX_INPUT ||
        desc->IBStripCutValue || desc->PrimitiveTopologyType < D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT ||
        desc->PrimitiveTopologyType > D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE || desc->NumRenderTargets > 2 ||
        desc->SampleDesc.Count != 1 || desc->SampleDesc.Quality || desc->NodeMask > 1 ||
        (desc->DSVFormat != DXGI_FORMAT_UNKNOWN && desc->DSVFormat != DXGI_FORMAT_D32_FLOAT) ||
        (desc->DepthStencilState.DepthEnable && desc->DSVFormat == DXGI_FORMAT_UNKNOWN) ||
        desc->DepthStencilState.StencilEnable || desc->BlendState.AlphaToCoverageEnable ||
        desc->BlendState.RenderTarget[0].LogicOpEnable ||
        (desc->NumRenderTargets == 2 && desc->BlendState.IndependentBlendEnable &&
         desc->BlendState.RenderTarget[1].LogicOpEnable) ||
        desc->RasterizerState.FillMode != D3D12_FILL_MODE_SOLID || desc->RasterizerState.DepthBias ||
        desc->RasterizerState.DepthBiasClamp || desc->RasterizerState.SlopeScaledDepthBias ||
        desc->RasterizerState.MultisampleEnable || desc->RasterizerState.AntialiasedLineEnable ||
        desc->RasterizerState.ForcedSampleCount || desc->RasterizerState.ConservativeRaster ||
        desc->CachedPSO.CachedBlobSizeInBytes || desc->Flags)
        return UNSUPPORTED;
    req r = MAKE(PW12_GRAPHICS, 0);
    r.a[0] = ((obj *)desc->pRootSignature)->id;
    r.a[1] = desc->NumRenderTargets ? desc->RTVFormats[0] : DXGI_FORMAT_UNKNOWN;
    r.a[2] = (unsigned)desc->VS.BytecodeLength;
    r.a[3] = (unsigned)desc->PS.BytecodeLength;
    r.a[4] = desc->RasterizerState.CullMode;
    r.a[5] = !!desc->RasterizerState.FrontCounterClockwise | ((!!desc->RasterizerState.DepthClipEnable) << 1);
    if (desc->PrimitiveTopologyType == D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE)
        r.a[5] |= PW12_PSO_LINE;
    if (desc->PrimitiveTopologyType == D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT)
        r.a[5] |= PW12_PSO_POINT;
    r.a[6] = desc->SampleMask;
    r.a[7] = desc->NumRenderTargets ? desc->BlendState.RenderTarget[0].RenderTargetWriteMask : 0;
    r.x = desc->NodeMask;
    r.y = desc->InputLayout.NumElements;
    if (r.y && (!desc->InputLayout.pInputElementDescs ||
                r.y * sizeof(struct pw12_element) > PW12_MAX_READ - r.a[2] - r.a[3]))
        return E_INVALIDARG;
    uint32_t n = r.a[2] + r.a[3] + (uint32_t)r.y * sizeof(struct pw12_element);
    uint32_t state_offset = n;
    if (desc->DSVFormat != DXGI_FORMAT_UNKNOWN) {
        r.a[5] |= PW12_PSO_DEPTH;
        n += sizeof(struct pw12_depth);
    }
    if (desc->NumRenderTargets && desc->BlendState.RenderTarget[0].BlendEnable) {
        r.a[5] |= PW12_PSO_BLEND;
        n += sizeof(struct pw12_blend);
    }
    if (desc->NumRenderTargets && desc->BlendState.IndependentBlendEnable)
        r.a[5] |= PW12_PSO_INDEPENDENT_BLEND;
    if (desc->NumRenderTargets == 2) {
        r.a[5] |= PW12_PSO_MRT;
        n += sizeof(struct pw12_second_color);
    }
    if (n > PW12_MAX_READ)
        return E_INVALIDARG;
    uint8_t *program = alloc_bytes(n);
    if (!program)
        return E_OUTOFMEMORY;
    memcpy(program, desc->VS.pShaderBytecode, r.a[2]);
    if (r.a[3])
        memcpy(program + r.a[2], desc->PS.pShaderBytecode, r.a[3]);
    for (unsigned i = 0; i < r.y; ++i) {
        const D3D12_INPUT_ELEMENT_DESC *in = desc->InputLayout.pInputElementDescs + i;
        struct pw12_element e = {.index = in->SemanticIndex,
                                 .format = in->Format,
                                 .offset = in->AlignedByteOffset,
                                 .slot = in->InputSlot,
                                 .classification = in->InputSlotClass,
                                 .step = in->InstanceDataStepRate};
        if (!in->SemanticName || strlen(in->SemanticName) >= sizeof(e.semantic)) {
            free_bytes(program);
            return E_INVALIDARG;
        }
        strcpy(e.semantic, in->SemanticName);
        memcpy(program + r.a[2] + r.a[3] + i * sizeof(e), &e, sizeof(e));
    }
    if (r.a[5] & PW12_PSO_DEPTH) {
        const D3D12_DEPTH_STENCIL_DESC *z = &desc->DepthStencilState;
        struct pw12_depth depth = {desc->DSVFormat, !!z->DepthEnable,
                                   z->DepthEnable ? z->DepthWriteMask : D3D12_DEPTH_WRITE_MASK_ZERO,
                                   z->DepthEnable ? z->DepthFunc : D3D12_COMPARISON_FUNC_ALWAYS};
        memcpy(program + state_offset, &depth, sizeof(depth));
        state_offset += sizeof(depth);
    }
    if (r.a[5] & PW12_PSO_BLEND) {
        struct pw12_blend blend = encode_blend(desc->BlendState.RenderTarget);
        memcpy(program + state_offset, &blend, sizeof(blend));
        state_offset += sizeof(blend);
    }
    if (r.a[5] & PW12_PSO_MRT) {
        struct pw12_second_color extra = {.format = desc->RTVFormats[1]};
        if (desc->BlendState.IndependentBlendEnable) {
            const D3D12_RENDER_TARGET_BLEND_DESC *rt = desc->BlendState.RenderTarget + 1;
            extra.write_mask = rt->RenderTargetWriteMask;
            if (rt->BlendEnable) {
                extra.enabled = 1;
                extra.blend = encode_blend(rt);
            }
        }
        memcpy(program + state_offset, &extra, sizeof(extra));
    }
    HRESULT hr =
        object_bytes(O, r, &table_PipelineState, &IID_ID3D12PipelineState, riid, pipeline_state, program, n);
    free_bytes(program);
    return hr;
}
static void STDMETHODCALLTYPE GraphicsCommandList_SetPipelineState(ID3D12GraphicsCommandList *This,
                                                                   ID3D12PipelineState *pipeline_state) {
    if (!kind_of(pipeline_state, PW12_COMPUTE) &&
        (O->list.type == D3D12_COMMAND_LIST_TYPE_COMPUTE || !kind_of(pipeline_state, PW12_GRAPHICS))) {
        O->fault = E_INVALIDARG;
        return;
    }
    cmd *c = record(O, PW12_PSO);
    if (c)
        c->id = ((obj *)pipeline_state)->id;
}
static void record_root(obj *list, ID3D12RootSignature *root, unsigned op) {
    if (!kind_of(root, PW12_ROOT)) {
        list->fault = E_INVALIDARG;
        return;
    }
    cmd *c = record(list, op);
    if (c)
        c->id = ((obj *)root)->id;
}
static void STDMETHODCALLTYPE GraphicsCommandList_SetGraphicsRootSignature(
    ID3D12GraphicsCommandList *This, ID3D12RootSignature *root_signature) {
    record_root(O, root_signature, PW12_ROOT_GFX);
}
static void STDMETHODCALLTYPE GraphicsCommandList_SetComputeRootSignature(ID3D12GraphicsCommandList *This,
                                                                          ID3D12RootSignature *root_signature) {
    record_root(O, root_signature, PW12_ROOT_CS);
}
static void STDMETHODCALLTYPE GraphicsCommandList_RSSetViewports(ID3D12GraphicsCommandList *This,
                                                                 UINT viewport_count,
                                                                 const D3D12_VIEWPORT *viewports) {
    if (viewport_count != 1 || !viewports) {
        O->fault = E_INVALIDARG;
        return;
    }
    cmd *c = record(O, PW12_VIEWPORT);
    if (!c)
        return;
    c->rgba[0] = viewports->TopLeftX;
    c->rgba[1] = viewports->TopLeftY;
    c->rgba[2] = viewports->Width;
    c->rgba[3] = viewports->Height;
    memcpy(c->a, &viewports->MinDepth, 2 * sizeof(float));
}
static void STDMETHODCALLTYPE GraphicsCommandList_RSSetScissorRects(ID3D12GraphicsCommandList *This,
                                                                    UINT rect_count, const D3D12_RECT *rects) {
    if (rect_count != 1 || !rects) {
        O->fault = E_INVALIDARG;
        return;
    }
    cmd *c = record(O, PW12_SCISSOR);
    if (!c)
        return;
    c->a[0] = rects->left;
    c->a[1] = rects->top;
    c->a[2] = rects->right;
    c->a[3] = rects->bottom;
}
static void STDMETHODCALLTYPE GraphicsCommandList_IASetPrimitiveTopology(
    ID3D12GraphicsCommandList *This, D3D12_PRIMITIVE_TOPOLOGY primitive_topology) {
    cmd *c = record(O, PW12_TOPOLOGY);
    if (c)
        c->a[0] = primitive_topology;
}
static void STDMETHODCALLTYPE GraphicsCommandList_OMSetStencilRef(ID3D12GraphicsCommandList *This,
                                                                  UINT reference) {
    /* The reference is dynamic command-list state even when the bound
     * pipeline disables the stencil test. Keep it across PSO changes. */
    if (!(O->owner->dev.features & PW12_STENCIL_REFERENCE)) {
        O->fault = UNSUPPORTED;
        return;
    }
    cmd *c = record(O, PW12_STENCIL_REF);
    if (c)
        c->a[0] = reference;
}
static void STDMETHODCALLTYPE GraphicsCommandList_OMSetBlendFactor(ID3D12GraphicsCommandList *This,
                                                                   const FLOAT blend_factor[4]) {
    cmd *c = record(O, PW12_BLEND_FACTOR);
    if (!c)
        return;
    /* The public API resets to all ones on a null argument. The native
     * backend expects an actual array. */
    for (unsigned i = 0; i < 4; i++)
        c->rgba[i] = blend_factor ? blend_factor[i] : 1.0f;
}
static void STDMETHODCALLTYPE GraphicsCommandList_OMSetRenderTargets(
    ID3D12GraphicsCommandList *This, UINT render_target_descriptor_count,
    const D3D12_CPU_DESCRIPTOR_HANDLE *render_target_descriptors, WINBOOL single_descriptor_handle,
    const D3D12_CPU_DESCRIPTOR_HANDLE *depth_stencil_descriptor) {
    if (render_target_descriptor_count > 2 || (render_target_descriptor_count && !render_target_descriptors)) {
        O->fault = E_INVALIDARG;
        return;
    }
    if (!render_target_descriptor_count && depth_stencil_descriptor &&
        !(O->owner->dev.features & PW12_DEPTH_ONLY)) {
        O->fault = UNSUPPORTED;
        return;
    }
    uint32_t index = 0;
    obj *h = NULL;
    cmd *c = record(O, render_target_descriptor_count == 2 ? PW12_RTV_PAIR : PW12_RTV);
    if (!c)
        return;
    if (render_target_descriptor_count) {
        h = lookup_rtv(*render_target_descriptors, &index);
        if (!h || !h->heap.attachments[index].target) {
            O->fault = E_INVALIDARG;
            return;
        }
        c->id = h->heap.attachments[index].target;
        c->a[4] = h->heap.attachments[index].color_format;
        c->other = h->id;
        c->aux = index;
    }
    if (render_target_descriptor_count == 2) {
        /* A contiguous range supplies just one handle. Resolve the next
         * slot in that heap without reading a second handle from the app. */
        obj *next = h;
        if (single_descriptor_handle) {
            if (++index >= h->heap.desc.NumDescriptors)
                next = NULL;
        } else
            next = lookup_rtv(render_target_descriptors[1], &index);
        if (!next || !next->heap.attachments[index].target || next->heap.attachments[index].target == c->id) {
            O->fault = E_INVALIDARG;
            return;
        }
        c->second.image = next->heap.attachments[index].target;
        c->a[5] = next->heap.attachments[index].color_format;
        c->second.heap = next->id;
        c->second.index = index;
    }
    if (depth_stencil_descriptor) {
        obj *dsv =
            lookup_descriptor(depth_stencil_descriptor->ptr, CPU_BASE, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, &index);
        if (!dsv || !dsv->heap.attachments[index].target) {
            O->fault = E_INVALIDARG;
            return;
        }
        c->a[0] = dsv->heap.attachments[index].target;
        c->a[1] = dsv->id;
        c->a[2] = index;
        c->a[3] = dsv->heap.attachments[index].read_only;
    }
}
static void STDMETHODCALLTYPE GraphicsCommandList_DrawInstanced(ID3D12GraphicsCommandList *This,
                                                                UINT vertex_count_per_instance,
                                                                UINT instance_count, UINT start_vertex_location,
                                                                UINT start_instance_location) {
    cmd *c = record(O, PW12_DRAW);
    if (!c)
        return;
    c->a[0] = vertex_count_per_instance;
    c->a[1] = instance_count;
    c->a[2] = start_vertex_location;
    c->a[3] = start_instance_location;
}
static void STDMETHODCALLTYPE GraphicsCommandList_Dispatch(ID3D12GraphicsCommandList *This, UINT x, UINT u,
                                                           UINT z) {
    cmd *c = record(O, PW12_DISPATCH);
    if (!c)
        return;
    c->a[0] = x;
    c->a[1] = u;
    c->a[2] = z;
}
static D3D12_GPU_VIRTUAL_ADDRESS STDMETHODCALLTYPE Resource_GetGPUVirtualAddress(ID3D12Resource *This) {
    return (O->kind == PW12_UPLOAD || O->kind == PW12_BUFFER || O->kind == PW12_GEOMETRY ||
            O->kind == PW12_READBACK)
               ? ((uint64_t)O->id << 32)
               : 0;
}
static void record_address(obj *list, unsigned index, uint64_t address, unsigned type) {
    cmd *c = record(list, PW12_ADDRESS);
    if (!c)
        return;
    c->id = (uint32_t)(address >> 32);
    c->offset = (uint32_t)address;
    c->a[0] = index;
    c->a[1] = type;
}
static void record_cbv(obj *list, UINT index, D3D12_GPU_VIRTUAL_ADDRESS address, BOOL compute) {
    if (index >= PW12_MAX_PARAMETERS || !address || address % PW12_CBV_ALIGNMENT) {
        list->fault = E_INVALIDARG;
        return;
    }
    cmd *c = record(list, PW12_ROOT_CBV);
    if (!c)
        return;
    c->id = (uint32_t)(address >> 32);
    c->offset = (uint32_t)address;
    c->a[0] = index;
    c->a[1] = compute;
}
static void STDMETHODCALLTYPE GraphicsCommandList_SetGraphicsRootConstantBufferView(
    ID3D12GraphicsCommandList *This, UINT index, D3D12_GPU_VIRTUAL_ADDRESS address) {
    record_cbv(O, index, address, FALSE);
}
static void STDMETHODCALLTYPE GraphicsCommandList_SetComputeRootConstantBufferView(
    ID3D12GraphicsCommandList *This, UINT index, D3D12_GPU_VIRTUAL_ADDRESS address) {
    record_cbv(O, index, address, TRUE);
}
static void STDMETHODCALLTYPE GraphicsCommandList_SetComputeRootUnorderedAccessView(
    ID3D12GraphicsCommandList *This, UINT root_parameter_index, D3D12_GPU_VIRTUAL_ADDRESS address) {
    record_address(O, root_parameter_index, address, D3D12_ROOT_PARAMETER_TYPE_UAV);
}
static void STDMETHODCALLTYPE GraphicsCommandList_SetComputeRootShaderResourceView(
    ID3D12GraphicsCommandList *This, UINT root_parameter_index, D3D12_GPU_VIRTUAL_ADDRESS address) {
    record_address(O, root_parameter_index, address, D3D12_ROOT_PARAMETER_TYPE_SRV);
}
static void STDMETHODCALLTYPE GraphicsCommandList_CopyBufferRegion(ID3D12GraphicsCommandList *This,
                                                                   ID3D12Resource *dst_buffer,
                                                                   UINT64 dst_offset,
                                                                   ID3D12Resource *src_buffer,
                                                                   UINT64 src_offset, UINT64 byte_count) {
    int upload = kind_of(src_buffer, PW12_UPLOAD);
    int to_default = kind_of(dst_buffer, PW12_GEOMETRY);
    int geometry = kind_of(src_buffer, PW12_GEOMETRY);
    if (src_buffer == dst_buffer ||
        !(to_default ? upload || geometry
                     : (kind_of(dst_buffer, PW12_READBACK) ||
                        (kind_of(dst_buffer, PW12_BUFFER) && (O->owner->dev.features & PW12_ASYNC_QUEUES))) &&
                           (upload || kind_of(src_buffer, PW12_BUFFER) || geometry))) {
        O->fault = E_INVALIDARG;
        return;
    }
    UINT64 src_width = ((obj *)src_buffer)->resource.desc.Width;
    UINT64 dst_width = ((obj *)dst_buffer)->resource.desc.Width;
    if (src_offset > src_width || byte_count > src_width - src_offset || dst_offset > dst_width ||
        byte_count > dst_width - dst_offset) {
        O->fault = E_INVALIDARG;
        return;
    }
    if (!byte_count)
        return;
    cmd *c = record(O, PW12_COPY_BUFFER);
    if (!c)
        return;
    c->id = ((obj *)src_buffer)->id;
    c->other = ((obj *)dst_buffer)->id;
    c->a[0] = (uint32_t)byte_count;
    c->a[1] = (uint32_t)dst_offset;
    c->offset = src_offset;
}

/* All textures accepted by CreateCommittedResource currently have one
 * subresource. Lower a whole-resource copy to that single region only
 * after checking the stricter identity, mapping and size requirements. */
static void STDMETHODCALLTYPE GraphicsCommandList_CopyResource(ID3D12GraphicsCommandList *This,
                                                               ID3D12Resource *dst_resource,
                                                               ID3D12Resource *src_resource) {
    int texture = kind_of(src_resource, PW12_IMAGE);
    if (dst_resource == src_resource ||
        !(texture ? kind_of(dst_resource, PW12_IMAGE)
                  : (kind_of(src_resource, PW12_UPLOAD) || kind_of(src_resource, PW12_BUFFER) ||
                     kind_of(src_resource, PW12_GEOMETRY)) &&
                        (kind_of(dst_resource, PW12_GEOMETRY) || kind_of(dst_resource, PW12_READBACK) ||
                         kind_of(dst_resource, PW12_BUFFER)))) {
        O->fault = E_INVALIDARG;
        return;
    }
    obj *src = (obj *)src_resource, *dst = (obj *)dst_resource;
    const D3D12_RESOURCE_DESC *a = &src->resource.desc, *b = &dst->resource.desc;
    if (src->resource.maps || dst->resource.maps || a->Width != b->Width || a->Height != b->Height) {
        O->fault = E_INVALIDARG;
        return;
    }
    if (texture) {
        D3D12_TEXTURE_COPY_LOCATION source = {.pResource = src_resource}, target = {.pResource = dst_resource};
        GraphicsCommandList_CopyTextureRegion(This, &target, 0, 0, 0, &source, NULL);
    } else
        GraphicsCommandList_CopyBufferRegion(This, dst_resource, 0, src_resource, 0, a->Width);
}
static void STDMETHODCALLTYPE GraphicsCommandList_IASetVertexBuffers(ID3D12GraphicsCommandList *This,
                                                                     UINT start_slot, UINT view_count,
                                                                     const D3D12_VERTEX_BUFFER_VIEW *views) {
    if (start_slot || view_count != 1 || !views) {
        O->fault = E_INVALIDARG;
        return;
    }
    cmd *c = record(O, PW12_VERTEX_BUFFER);
    if (!c)
        return;
    c->id = (uint32_t)(views->BufferLocation >> 32);
    c->offset = (uint32_t)views->BufferLocation;
    c->a[0] = views->SizeInBytes;
    c->a[1] = views->StrideInBytes;
}

static void STDMETHODCALLTYPE GraphicsCommandList_IASetIndexBuffer(ID3D12GraphicsCommandList *This,
                                                                   const D3D12_INDEX_BUFFER_VIEW *view) {
    if (view && (!view->BufferLocation ||
                 (view->Format != DXGI_FORMAT_R16_UINT && view->Format != DXGI_FORMAT_R32_UINT))) {
        O->fault = E_INVALIDARG;
        return;
    }
    cmd *c = record(O, PW12_INDEX_BUFFER);
    if (!c || !view)
        return;
    c->id = (uint32_t)(view->BufferLocation >> 32);
    c->offset = (uint32_t)view->BufferLocation;
    c->a[0] = view->SizeInBytes;
    c->a[1] = view->Format;
}
static void STDMETHODCALLTYPE GraphicsCommandList_DrawIndexedInstanced(ID3D12GraphicsCommandList *This,
                                                                       UINT count, UINT instances, UINT start,
                                                                       INT base, UINT first_instance) {
    if (!count || !instances)
        return;
    cmd *c = record(O, PW12_DRAW_INDEXED);
    if (!c)
        return;
    c->a[0] = count;
    c->a[1] = instances;
    c->a[2] = start;
    c->a[3] = (uint32_t)base;
    c->a[4] = first_instance;
}
