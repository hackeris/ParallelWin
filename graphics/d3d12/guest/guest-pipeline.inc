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
HRESULT WINAPI D3D12SerializeRootSignature(const D3D12_ROOT_SIGNATURE_DESC *d,
                                           D3D_ROOT_SIGNATURE_VERSION version, ID3DBlob **out,
                                           ID3DBlob **error) {
    if (error)
        *error = NULL;
    if (!out)
        return E_POINTER;
    *out = NULL;
    if (!d || version != D3D_ROOT_SIGNATURE_VERSION_1 || d->NumParameters > 2 || d->NumStaticSamplers ||
        (d->NumParameters && !d->pParameters) ||
        (d->Flags & ~D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT))
        return E_INVALIDARG;
    req r = MAKE(PW12_SERIALIZE, 0);
    r.a[0] = d->NumParameters;
    r.a[1] = d->Flags;
    for (unsigned i = 0; i < d->NumParameters; ++i) {
        const D3D12_ROOT_PARAMETER *p = d->pParameters + i;
        if ((p->ParameterType != D3D12_ROOT_PARAMETER_TYPE_UAV &&
             p->ParameterType != D3D12_ROOT_PARAMETER_TYPE_SRV) ||
            p->Descriptor.RegisterSpace || p->ShaderVisibility != D3D12_SHADER_VISIBILITY_ALL)
            return E_INVALIDARG;
        r.a[2 + i * 2] = p->ParameterType;
        r.a[3 + i * 2] = p->Descriptor.ShaderRegister;
    }
    pw12_blob *blob = alloc_bytes(sizeof(*blob) + PW12_MAX_READ);
    if (!blob)
        return E_OUTOFMEMORY;
    reply result;
    HRESULT hr = send_bytes(r, NULL, 0, &result, blob->data);
    if (FAILED(hr)) {
        free_bytes(blob);
        return hr;
    }
    blob->table = &blob_vtbl;
    blob->refs = 1;
    blob->size = result.a[0];
    *out = (ID3DBlob *)blob;
    return S_OK;
}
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
static HRESULT STDMETHODCALLTYPE Device_CreateGraphicsPipelineState(
    ID3D12Device *This, const D3D12_GRAPHICS_PIPELINE_STATE_DESC *desc, REFIID riid, void **pipeline_state) {
    if (!desc || !kind_of(desc->pRootSignature, PW12_ROOT) || !desc->VS.pShaderBytecode ||
        !desc->PS.pShaderBytecode || !desc->VS.BytecodeLength || !desc->PS.BytecodeLength ||
        desc->VS.BytecodeLength > PW12_MAX_READ ||
        desc->PS.BytecodeLength > PW12_MAX_READ - desc->VS.BytecodeLength || desc->DS.BytecodeLength ||
        desc->HS.BytecodeLength || desc->GS.BytecodeLength || desc->StreamOutput.NumEntries ||
        desc->StreamOutput.NumStrides || desc->InputLayout.NumElements > PW12_MAX_INPUT ||
        desc->IBStripCutValue || desc->PrimitiveTopologyType != D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE ||
        desc->NumRenderTargets != 1 || desc->SampleDesc.Count != 1 || desc->SampleDesc.Quality ||
        desc->NodeMask > 1 || desc->DSVFormat != DXGI_FORMAT_UNKNOWN || desc->DepthStencilState.DepthEnable ||
        desc->DepthStencilState.StencilEnable || desc->BlendState.AlphaToCoverageEnable ||
        desc->BlendState.IndependentBlendEnable || desc->BlendState.RenderTarget[0].BlendEnable ||
        desc->BlendState.RenderTarget[0].LogicOpEnable ||
        desc->RasterizerState.FillMode != D3D12_FILL_MODE_SOLID || desc->RasterizerState.DepthBias ||
        desc->RasterizerState.DepthBiasClamp || desc->RasterizerState.SlopeScaledDepthBias ||
        desc->RasterizerState.MultisampleEnable || desc->RasterizerState.AntialiasedLineEnable ||
        desc->RasterizerState.ForcedSampleCount || desc->RasterizerState.ConservativeRaster ||
        desc->CachedPSO.CachedBlobSizeInBytes || desc->Flags)
        return UNSUPPORTED;
    req r = MAKE(PW12_GRAPHICS, 0);
    r.a[0] = ((obj *)desc->pRootSignature)->id;
    r.a[1] = desc->RTVFormats[0];
    r.a[2] = (unsigned)desc->VS.BytecodeLength;
    r.a[3] = (unsigned)desc->PS.BytecodeLength;
    r.a[4] = desc->RasterizerState.CullMode;
    r.a[5] = !!desc->RasterizerState.FrontCounterClockwise | ((!!desc->RasterizerState.DepthClipEnable) << 1);
    r.a[6] = desc->SampleMask;
    r.a[7] = desc->BlendState.RenderTarget[0].RenderTargetWriteMask;
    r.x = desc->NodeMask;
    r.y = desc->InputLayout.NumElements;
    if (r.y && (!desc->InputLayout.pInputElementDescs ||
                r.y * sizeof(struct pw12_element) > PW12_MAX_READ - r.a[2] - r.a[3]))
        return E_INVALIDARG;
    uint32_t n = r.a[2] + r.a[3] + (uint32_t)r.y * sizeof(struct pw12_element);
    uint8_t *program = alloc_bytes(n);
    if (!program)
        return E_OUTOFMEMORY;
    memcpy(program, desc->VS.pShaderBytecode, r.a[2]);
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
    HRESULT hr =
        object_bytes(O, r, &table_PipelineState, &IID_ID3D12PipelineState, riid, pipeline_state, program, n);
    free_bytes(program);
    return hr;
}
static void STDMETHODCALLTYPE GraphicsCommandList_SetPipelineState(ID3D12GraphicsCommandList *This,
                                                                   ID3D12PipelineState *pipeline_state) {
    if (!kind_of(pipeline_state, PW12_GRAPHICS) && !kind_of(pipeline_state, PW12_COMPUTE)) {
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
static void STDMETHODCALLTYPE GraphicsCommandList_OMSetRenderTargets(
    ID3D12GraphicsCommandList *This, UINT render_target_descriptor_count,
    const D3D12_CPU_DESCRIPTOR_HANDLE *render_target_descriptors, WINBOOL single_descriptor_handle,
    const D3D12_CPU_DESCRIPTOR_HANDLE *depth_stencil_descriptor) {
    if (render_target_descriptor_count != 1 || !render_target_descriptors || depth_stencil_descriptor) {
        O->fault = E_INVALIDARG;
        return;
    }
    uint32_t index = 0;
    obj *h = lookup_rtv(*render_target_descriptors, &index);
    if (!h || !h->heap.target[index]) {
        O->fault = E_INVALIDARG;
        return;
    }
    cmd *c = record(O, PW12_RTV);
    if (!c)
        return;
    c->id = h->heap.target[index];
    c->other = h->id;
    c->aux = index;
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
    return (O->kind == PW12_UPLOAD || O->kind == PW12_BUFFER || O->kind == PW12_READBACK)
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
    if (!kind_of(dst_buffer, PW12_READBACK) ||
        (!kind_of(src_buffer, PW12_UPLOAD) && !kind_of(src_buffer, PW12_BUFFER)) ||
        dst_offset > PW12_MAX_READ || src_offset > PW12_MAX_READ || byte_count > PW12_MAX_READ) {
        O->fault = E_INVALIDARG;
        return;
    }
    cmd *c = record(O, PW12_COPY_BUFFER);
    if (!c)
        return;
    c->id = ((obj *)src_buffer)->id;
    c->other = ((obj *)dst_buffer)->id;
    c->a[0] = (uint32_t)byte_count;
    c->a[1] = (uint32_t)dst_offset;
    c->offset = src_offset;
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
