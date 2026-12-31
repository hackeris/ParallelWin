/* One action without a root change has the same binary argument layout
 * in D3D12 and Vulkan. Keep a native signature and the original stride. */
static HRESULT STDMETHODCALLTYPE Device_CreateCommandSignature(ID3D12Device *This,
                                                               const D3D12_COMMAND_SIGNATURE_DESC *desc,
                                                               ID3D12RootSignature *root, REFIID riid,
                                                               void **out) {
    if (out)
        *out = NULL;
    if (!desc || !desc->NumArgumentDescs || !desc->pArgumentDescs || desc->NodeMask > 1)
        return E_INVALIDARG;
    if (!(O->dev.features & PW12_INDIRECT) || desc->NumArgumentDescs != 1)
        return UNSUPPORTED;
    D3D12_INDIRECT_ARGUMENT_TYPE type = desc->pArgumentDescs[0].Type;
    unsigned op = type == D3D12_INDIRECT_ARGUMENT_TYPE_DRAW           ? PW12_DRAW
                  : type == D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED ? PW12_DRAW_INDEXED
                  : type == D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH     ? PW12_DISPATCH
                                                                      : 0;
    if (!op)
        return UNSUPPORTED;
    if (root || !pw12_valid_signature(op, desc->ByteStride))
        return E_INVALIDARG;
    req r = MAKE(PW12_SIGNATURE, 0);
    r.a[0] = op;
    r.a[1] = desc->ByteStride;
    r.a[2] = desc->NodeMask;
    HRESULT hr = CHILD(CommandSignature, r, riid, out);
    if (hr == S_OK && out) {
        ((obj *)*out)->signature.op = op;
        ((obj *)*out)->signature.stride = desc->ByteStride;
    }
    return hr;
}
static BOOL argument_buffer(obj *owner, const obj *buffer) {
    return (kind_of(buffer, PW12_UPLOAD) || kind_of(buffer, PW12_GEOMETRY)) && buffer->owner == owner;
}
static void STDMETHODCALLTYPE GraphicsCommandList_ExecuteIndirect(ID3D12GraphicsCommandList *This,
                                                                  ID3D12CommandSignature *signature,
                                                                  UINT maximum, ID3D12Resource *arguments,
                                                                  UINT64 offset, ID3D12Resource *counter,
                                                                  UINT64 counter_offset) {
    obj *sig = (obj *)signature, *args = (obj *)arguments, *count = (obj *)counter;
    if (!kind_of(sig, PW12_SIGNATURE) || sig->owner != O->owner || !argument_buffer(O->owner, args) ||
        !pw12_argument_range(args->resource.desc.Width, offset, sig->signature.stride, maximum) ||
        (count && (!argument_buffer(O->owner, count) ||
                   !pw12_argument_range(count->resource.desc.Width, counter_offset, 4, 1)))) {
        O->fault = E_INVALIDARG;
        return;
    }
    unsigned op = sig->signature.op;
    if ((O->list.type == D3D12_COMMAND_LIST_TYPE_COMPUTE && op != PW12_DISPATCH) ||
        (count && (op == PW12_DISPATCH || !(O->owner->dev.features & PW12_INDIRECT_COUNT) ||
                   O->list.type == D3D12_COMMAND_LIST_TYPE_BUNDLE))) {
        O->fault = UNSUPPORTED;
        return;
    }
    if (!maximum)
        return;
    cmd *c = record(O, PW12_EXECUTE_INDIRECT);
    if (c) {
        c->id = args->id;
        c->offset = offset;
        c->other = sig->id;
        c->aux = op;
        c->a[0] = maximum;
        c->a[1] = sig->signature.stride;
        c->a[2] = count ? count->id : 0;
        c->a[3] = count ? (uint32_t)counter_offset : 0;
    }
}
