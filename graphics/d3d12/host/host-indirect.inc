/* Keep D3D12 command signatures as native COM objects. Only a single
 * draw/dispatch is accepted. Root arguments would also need reset and
 * inheritance tracking after the indirect action. */
static HRESULT create_signature(const request *r, struct slot *s) {
    if (!pw12_valid_signature(r->a[0], r->a[1]) || r->a[2] > 1)
        return E_INVALIDARG;
    s->indirect_op = r->a[0];
    s->indirect_stride = r->a[1];
    D3D12_INDIRECT_ARGUMENT_DESC arg = {.Type = r->a[0] == PW12_DRAW ? D3D12_INDIRECT_ARGUMENT_TYPE_DRAW
                                                : r->a[0] == PW12_DRAW_INDEXED
                                                    ? D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED
                                                    : D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH};
    D3D12_COMMAND_SIGNATURE_DESC d = {r->a[1], 1, &arg, r->a[2]};
    return ID3D12Device_CreateCommandSignature(device, &d, NULL, &IID_ID3D12CommandSignature,
                                               (void **)&s->as.signature);
}
static int indirect_buffer(struct slot *s, uint64_t offset, unsigned stride, unsigned count,
                           struct command_state *st, struct batch *b, uint32_t *states) {
    /* Shader-written argument buffers cannot be preflighted from their
     * upload history. Avoid a synchronous readback or stale estimates. */
    if (!s || (s->kind != PW12_UPLOAD && s->kind != PW12_GEOMETRY) ||
        !pw12_argument_range(s->w, offset, stride, count) ||
        !implicit_use(s, states, st->promoted, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT))
        return 0;
    b->pinned[s - slots] = 1;
    return 1;
}
static HRESULT check_indirect(const command *c, struct slot *args, struct slot *sig, struct command_state *st,
                              struct batch *b, uint32_t *states) {
    if (!sig || sig->kind != PW12_SIGNATURE || sig->indirect_op != c->aux ||
        sig->indirect_stride != c->a[1] || !c->a[0] || c->a[0] > PW12_MAX_INDIRECT - st->indirect ||
        !indirect_buffer(args, c->offset, c->a[1], c->a[0], st, b, states))
        return E_INVALIDARG;
    if (c->a[2]) {
        if (!pw12_draw_count() || c->aux == PW12_DISPATCH || c->a[0] > max_draw_count)
            return OUT_OF_SCOPE;
        if (!indirect_buffer(get(c->a[2], 0), c->a[3], 4, 1, st, b, states))
            return E_INVALIDARG;
    } else if (c->a[3])
        return E_INVALIDARG;
    b->pinned[sig - slots] = 1;
    st->indirect += c->a[0];
    return S_OK;
}
/* A command may read arguments from a persistently mapped upload or
 * from several ordered copies to a DEFAULT buffer. Inspect at most five
 * words per record and skip padding. Never map the GPU-local buffer. */
struct argument_view {
    struct slot *buffer;
    const uint8_t *mapped;
    unsigned span;
};
static HRESULT open_arguments(struct argument_view *v, struct slot *s, unsigned offset, unsigned bytes) {
    *v = (struct argument_view){.buffer = s};
    if (s->kind == PW12_UPLOAD) {
        D3D12_RANGE range = {offset, offset + bytes};
        void *p;
        TRY(ID3D12Resource_Map(s->as.resource, 0, &range, &p));
        v->mapped = p;
    }
    return S_OK;
}
static void close_arguments(const struct argument_view *v) {
    if (v->mapped) {
        D3D12_RANGE empty = {0, 0};
        ID3D12Resource_Unmap(v->buffer->as.resource, 0, &empty);
    }
}
static HRESULT read_arguments(struct argument_view *v, unsigned at, unsigned bytes, void *data) {
    if (v->mapped) {
        memcpy(data, v->mapped + at, bytes);
        return S_OK;
    }
    const struct ranges *map = v->buffer->ranges;
    unsigned end = at + bytes;
    uint8_t *out = data;
    while (map && v->span < map->count) {
        const struct span *p = map->spans + v->span;
        if (at < p->begin)
            break;
        if (at < p->end) {
            unsigned stop = end < p->end ? end : p->end;
            TRY(read_span(p, at, stop, out));
            if (stop == end)
                return S_OK;
            out += stop - at;
            at = stop;
        }
        ++v->span;
    }
    return E_INVALIDARG;
}
static HRESULT charge_dispatch(struct command_state *st, const uint32_t *a) {
    if (a[0] > 512 || a[1] > 512 || a[2] > 512)
        return OUT_OF_SCOPE;
    st->work += (uint64_t)a[0] * a[1] * a[2] * 1024u;
    return st->work <= 1048576 ? S_OK : OUT_OF_SCOPE;
}
static HRESULT charge_draw(struct command_state *st, const uint32_t *a) {
    if (a[0] > 65536 || a[1] > 1024)
        return OUT_OF_SCOPE;
    st->vertices += (uint64_t)a[0] * a[1];
    return st->vertices <= (1u << 22) ? S_OK : OUT_OF_SCOPE;
}
static HRESULT check_arguments(const struct index_job *job, struct command_state *st,
                               struct argument_view *args, unsigned n) {
    const command *c = job->draw;
    unsigned size = pw12_argument_size(c->aux);
    for (unsigned i = 0; i < n; ++i) {
        uint32_t a[5];
        TRY(read_arguments(args, (unsigned)c->offset + i * c->a[1], size, a));
        if (c->aux == PW12_DISPATCH) {
            TRY(charge_dispatch(st, a));
            continue;
        }
        TRY(charge_draw(st, a));
        if (!pw12_first_instance() && a[size / 4 - 1])
            return OUT_OF_SCOPE;
        if (!a[0] || !a[1])
            continue;
        if (c->aux == PW12_DRAW_INDEXED) {
            if ((uint64_t)a[2] + a[0] > job->count)
                return E_INVALIDARG;
            struct index_job j = *job;
            j.begin += a[2] * j.step;
            j.count = a[0];
            j.base = (int32_t)a[3];
            if (j.bytes)
                j.bytes += a[2] * j.step;
            if (j.element_end || j.buffer->kind == PW12_GEOMETRY)
                TRY(validate_indices(&j, &st->scanned));
        } else if (job->element_end) {
            if ((uint64_t)a[2] + a[0] > job->vertices)
                return E_INVALIDARG;
            TRY(vertex_coverage(job, a[2], a[2] + a[0] - 1));
        }
    }
    return S_OK;
}
/* Run after publishing uploads, in copy order, on every submission.
 * Validation never substitutes the values into the command recording. */
static HRESULT validate_job(const struct index_job *job, struct command_state *st) {
    const command *c = job->draw;
    if (c->op != PW12_EXECUTE_INDIRECT)
        return validate_indices(job, &st->scanned);
    unsigned n = c->a[0];
    struct argument_view v;
    if (c->a[2]) {
        uint32_t limit;
        TRY(open_arguments(&v, get(c->a[2], 0), c->a[3], 4));
        HRESULT hr = read_arguments(&v, c->a[3], 4, &limit);
        close_arguments(&v);
        if (FAILED(hr) || !limit)
            return hr;
        if (limit < n)
            n = limit;
    }
    TRY(open_arguments(&v, get(c->id, 0), (unsigned)c->offset, n * c->a[1]));
    HRESULT hr = check_arguments(job, st, &v, n);
    close_arguments(&v);
    return hr;
}
static void emit_indirect(ID3D12GraphicsCommandList *list, const command *c, struct slot *args) {
    struct slot *sig = get(c->other, PW12_SIGNATURE);
    ID3D12Resource *count = c->a[2] ? get(c->a[2], 0)->as.resource : NULL;
    /* vkd3d 2.6 consumes a single dispatch record per call. Likewise
     * preserve draw ordering on devices without multiDrawIndirect. */
    unsigned batch = c->aux == PW12_DISPATCH ? 1u : max_draw_count;
    for (unsigned first = 0; first < c->a[0];) {
        unsigned n = c->a[0] - first;
        if (n > batch)
            n = batch;
        ID3D12GraphicsCommandList_ExecuteIndirect(list, sig->as.signature, n, args->as.resource,
                                                  c->offset + first * c->a[1], count, c->a[3]);
        first += n;
    }
}
