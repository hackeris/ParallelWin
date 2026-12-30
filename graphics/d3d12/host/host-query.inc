/* Only a completed query of the requested type can be resolved. Track
 * types rather than reading back the results: the GPU owns all 64 bits.
 * The second half holds a per-execution draft, copied on first EndQuery.
 * A rejected command list must not leave a query looking initialized. */
static HRESULT create_queries(const request *r, struct slot *s) {
    unsigned count = r->a[0];
    if (!count || count > PW12_MAX_QUERIES || r->a[1] > 1)
        return E_INVALIDARG;
    D3D12_QUERY_HEAP_TYPE type = r->a[2];
    if (type != D3D12_QUERY_HEAP_TYPE_OCCLUSION &&
        (type != D3D12_QUERY_HEAP_TYPE_TIMESTAMP || !timestamp_queries))
        return OUT_OF_SCOPE;
    uint64_t charge = count * (sizeof(uint64_t) + 2u);
    if (charge > MAX_LIVE_BYTES - allocated)
        return E_OUTOFMEMORY;
    D3D12_QUERY_HEAP_DESC d = {type, count, r->a[1]};
    s->query_heap_type = type;
    s->query_types = calloc(count, 2);
    if (!s->query_types)
        return E_OUTOFMEMORY;
    TRY(ID3D12Device_CreateQueryHeap(device, &d, &IID_ID3D12QueryHeap, (void **)&s->as.queries));
    s->bytes = charge;
    allocated += charge;
    s->w = count;
    return S_OK;
}
static void commit_queries(const struct command_state *st) {
    if (!st->dirty_queries)
        return;
    for (unsigned i = 0; i < slot_count; ++i)
        if (st->query_changed[i]) {
            struct slot *s = slots + i;
            memcpy(s->query_types, s->query_types + s->w, s->w);
        }
}
static int query_bytes(const struct slot *s, uint64_t offset, unsigned count) {
    return !(offset & 7) && offset <= s->w && count <= (s->w - offset) / sizeof(uint64_t);
}
static HRESULT check_predicate(const command *c, struct slot *s, struct command_state *st, struct batch *b,
                               uint32_t *states) {
    if (!(pw12_query_features() & PW12_DRAW_PREDICATION))
        return OUT_OF_SCOPE;
    if (c->aux != D3D12_PREDICATION_OP_EQUAL_ZERO && c->aux != D3D12_PREDICATION_OP_NOT_EQUAL_ZERO)
        return E_INVALIDARG;
    if (c->id) {
        if (!s || (s->kind != PW12_UPLOAD && s->kind != PW12_GEOMETRY) || !query_bytes(s, c->offset, 1) ||
            !implicit_use(s, states, st->promoted, D3D12_RESOURCE_STATE_PREDICATION))
            return E_INVALIDARG;
        b->pinned[s - slots] = 1;
    } else if (c->offset)
        return E_INVALIDARG;
    st->predicated = !!c->id;
    return S_OK;
}
static HRESULT check_query(const command *c, struct slot *heap, struct slot *dst, struct command_state *st,
                           struct batch *b, uint32_t *states) {
    unsigned first = c->a[0], count = c->a[1];
    if (!heap || heap->kind != PW12_QUERY_HEAP || first >= heap->w || !count || count > heap->w - first ||
        (heap->query_heap_type == D3D12_QUERY_HEAP_TYPE_TIMESTAMP
             ? c->aux != D3D12_QUERY_TYPE_TIMESTAMP || c->op == PW12_BEGIN_QUERY
             : c->aux != D3D12_QUERY_TYPE_OCCLUSION && c->aux != D3D12_QUERY_TYPE_BINARY_OCCLUSION))
        return E_INVALIDARG;
    if (c->aux == D3D12_QUERY_TYPE_OCCLUSION && !(pw12_query_features() & PW12_PRECISE_OCCLUSION))
        return OUT_OF_SCOPE;
    unsigned i = heap - slots;
    unsigned type = 1 + c->aux;
    const command *active = st->active_query;
    b->pinned[i] = 1;
    uint8_t *types = heap->query_types;
    if (c->op == PW12_RESOLVE_QUERY) {
        if (!dst || (dst->kind != PW12_READBACK && dst->kind != PW12_GEOMETRY) ||
            !query_bytes(dst, c->offset, count) ||
            !implicit_use(dst, states, st->promoted, D3D12_RESOURCE_STATE_COPY_DEST))
            return E_INVALIDARG;
        if (active && active->id == c->id && active->a[0] >= first && active->a[0] < first + count)
            return E_INVALIDARG;
        st->resolved += count;
        if (st->resolved > 65536u)
            return OUT_OF_SCOPE;
        if (st->query_changed[i])
            types += heap->w;
        for (unsigned j = 0; j < count; ++j)
            if (types[first + j] != type)
                return E_INVALIDARG;
        if (dst->kind == PW12_GEOMETRY)
            st->geometry_copies = 1;
        b->pinned[dst - slots] = 1;
        return S_OK;
    }
    if (count != 1 || c->other || c->offset)
        return E_INVALIDARG;
    if (c->op == PW12_BEGIN_QUERY) {
        if (active)
            return OUT_OF_SCOPE;
        st->active_query = c;
    } else {
        if (c->aux != D3D12_QUERY_TYPE_TIMESTAMP) {
            if (!active || active->id != c->id || active->aux != c->aux || active->a[0] != first)
                return E_INVALIDARG;
            st->active_query = NULL;
        }
        if (!st->query_changed[i]) {
            memcpy(types + heap->w, types, heap->w);
            st->query_changed[i] = 1;
            st->dirty_queries = 1;
        }
        types[heap->w + first] = type;
    }
    return S_OK;
}
