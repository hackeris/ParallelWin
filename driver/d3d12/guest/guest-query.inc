/* Keep query scope and read/write ranges local while recording. The
 * renderer checks completion in submission order, including other lists. */
static HRESULT STDMETHODCALLTYPE Device_CreateQueryHeap(ID3D12Device *This, const D3D12_QUERY_HEAP_DESC *desc,
                                                        REFIID riid, void **heap) {
    if (heap)
        *heap = NULL;
    if (!desc || !desc->Count || desc->NodeMask > 1)
        return E_INVALIDARG;
    uint32_t capability = desc->Type == D3D12_QUERY_HEAP_TYPE_OCCLUSION   ? PW12_OCCLUSION_QUERIES
                          : desc->Type == D3D12_QUERY_HEAP_TYPE_TIMESTAMP ? PW12_TIMESTAMPS
                                                                          : 0;
    if (!(O->dev.features & capability) || desc->Count > PW12_MAX_QUERIES)
        return UNSUPPORTED;
    req r = MAKE(PW12_QUERY_HEAP, 0);
    r.a[0] = desc->Count;
    r.a[1] = desc->NodeMask;
    r.a[2] = desc->Type;
    HRESULT hr = CHILD(QueryHeap, r, riid, heap);
    if (hr == S_OK && heap) {
        ((obj *)*heap)->queries.count = desc->Count;
        ((obj *)*heap)->queries.type = desc->Type;
    }
    return hr;
}
static cmd *record_query(obj *list, unsigned op, ID3D12QueryHeap *heap, D3D12_QUERY_TYPE type, UINT first,
                         UINT count) {
    obj *h = (obj *)heap;
    if ((list->list.type != D3D12_COMMAND_LIST_TYPE_DIRECT &&
         !(list->list.type == D3D12_COMMAND_LIST_TYPE_COMPUTE && type == D3D12_QUERY_TYPE_TIMESTAMP)) ||
        !kind_of(h, PW12_QUERY_HEAP) || first >= h->queries.count || count > h->queries.count - first ||
        (h->queries.type == D3D12_QUERY_HEAP_TYPE_TIMESTAMP
             ? type != D3D12_QUERY_TYPE_TIMESTAMP || op == PW12_BEGIN_QUERY
             : type != D3D12_QUERY_TYPE_BINARY_OCCLUSION && type != D3D12_QUERY_TYPE_OCCLUSION)) {
        list->fault = E_INVALIDARG;
        return NULL;
    }
    if (type == D3D12_QUERY_TYPE_OCCLUSION && !(list->owner->dev.features & PW12_PRECISE_OCCLUSION)) {
        list->fault = UNSUPPORTED;
        return NULL;
    }
    cmd *c = record(list, op);
    if (c) {
        c->id = h->id;
        c->aux = type;
        c->a[0] = first;
        c->a[1] = count;
    }
    return c;
}
static void STDMETHODCALLTYPE GraphicsCommandList_BeginQuery(ID3D12GraphicsCommandList *This,
                                                             ID3D12QueryHeap *heap, D3D12_QUERY_TYPE type,
                                                             UINT index) {
    cmd *c = record_query(O, PW12_BEGIN_QUERY, heap, type, index, 1);
    if (!c)
        return;
    if (O->list.active_query) {
        O->fault = UNSUPPORTED;
        return;
    }
    O->list.active_query = c->id;
    O->list.active_index = index;
    O->list.active_type = type;
}
static void STDMETHODCALLTYPE GraphicsCommandList_EndQuery(ID3D12GraphicsCommandList *This,
                                                           ID3D12QueryHeap *heap, D3D12_QUERY_TYPE type,
                                                           UINT index) {
    cmd *c = record_query(O, PW12_END_QUERY, heap, type, index, 1);
    /* D3D12 timestamps are points, independent of an active occlusion range. */
    if (!c || type == D3D12_QUERY_TYPE_TIMESTAMP)
        return;
    if (O->list.active_query != c->id || O->list.active_index != index || O->list.active_type != type)
        O->fault = E_INVALIDARG;
    O->list.active_query = 0;
}
static BOOL query_range(obj *v, UINT64 offset, UINT count) {
    return !(offset & 7) && offset <= v->resource.desc.Width &&
           count <= (v->resource.desc.Width - offset) / sizeof(uint64_t);
}
static void STDMETHODCALLTYPE GraphicsCommandList_ResolveQueryData(ID3D12GraphicsCommandList *This,
                                                                   ID3D12QueryHeap *heap, D3D12_QUERY_TYPE type,
                                                                   UINT first, UINT count,
                                                                   ID3D12Resource *buffer, UINT64 offset) {
    if (!count)
        return;
    obj *v = (obj *)buffer;
    if ((!kind_of(v, PW12_GEOMETRY) && !kind_of(v, PW12_READBACK)) || !query_range(v, offset, count)) {
        O->fault = E_INVALIDARG;
        return;
    }
    cmd *c = record_query(O, PW12_RESOLVE_QUERY, heap, type, first, count);
    if (!c)
        return;
    if (O->list.active_query == c->id && O->list.active_index >= first && O->list.active_index < first + count)
        O->fault = E_INVALIDARG;
    c->other = v->id;
    c->offset = offset;
}
static void STDMETHODCALLTYPE GraphicsCommandList_SetPredication(ID3D12GraphicsCommandList *This,
                                                                 ID3D12Resource *buffer, UINT64 offset,
                                                                 D3D12_PREDICATION_OP operation) {
    obj *v = (obj *)buffer;
    if (O->list.type != D3D12_COMMAND_LIST_TYPE_DIRECT ||
        (operation != D3D12_PREDICATION_OP_EQUAL_ZERO && operation != D3D12_PREDICATION_OP_NOT_EQUAL_ZERO) ||
        (v && ((!kind_of(v, PW12_GEOMETRY) && !kind_of(v, PW12_UPLOAD)) || !query_range(v, offset, 1)))) {
        O->fault = E_INVALIDARG;
        return;
    }
    if (!(O->owner->dev.features & PW12_DRAW_PREDICATION)) {
        if (v)
            O->fault = UNSUPPORTED;
        return;
    }
    cmd *c = record(O, PW12_SET_PREDICATION);
    if (c && v) {
        c->id = v->id;
        c->aux = operation;
        c->offset = offset;
    }
}
