/* A DEFAULT buffer can be bound as an index buffer at any later draw. Keep
 * only interval metadata for its initialized bytes and retain the staging
 * resource read-only. Snapshot a range only if its upload source is reused.
 * This avoids CPU copies on the usual immutable geometry path. */
struct upload_source {
    ID3D12Resource *resource;
    unsigned refs;
    uint64_t charge;
    uint8_t data[];
};
struct span {
    unsigned begin, end, offset;
    struct upload_source *source;
};
struct ranges {
    unsigned count;
    struct span spans[];
};
static void release_source(struct upload_source *src) {
    if (src && !--src->refs) {
        if (src->resource)
            ID3D12Resource_Release(src->resource);
        allocated -= src->charge;
        free(src);
    }
}
static void release_ranges(struct ranges *map) {
    if (!map)
        return;
    for (unsigned i = 0; i < map->count; ++i)
        release_source(map->spans[i].source);
    free(map);
}
static int covers(const struct ranges *map, unsigned start, unsigned end) {
    for (unsigned i = 0; map && i < map->count && start < end; ++i) {
        const struct span *span = map->spans + i;
        if (span->begin > start)
            break;
        if (span->end > start)
            start = span->end;
    }
    return start >= end;
}
static void append_span(struct ranges *map, struct span next) {
    if (map->count) {
        struct span *prior = map->spans + map->count - 1;
        if (prior->end == next.begin && prior->source == next.source &&
            (!next.source || prior->offset + prior->end - prior->begin == next.offset)) {
            prior->end = next.end;
            return;
        }
    }
    if (next.source)
        ++next.source->refs;
    map->spans[map->count++] = next;
}
/* Splice only the copied byte interval. A GPU-to-GPU transfer refers
 * directly to the original upload spans, so no readback or chains of
 * intermediate DEFAULT resources are needed, even after repeated copies.
 * The caller checks coverage and bounds before translating offsets. */
static HRESULT splice_ranges(const struct ranges *old, unsigned dst, const struct span *spans, unsigned count,
                             unsigned begin, unsigned end, struct ranges **result) {
    unsigned n = old ? old->count : 0;
    /* At most one existing span is split into two. */
    struct ranges *map = malloc(sizeof(*map) + (n + count + 1) * sizeof(struct span));
    if (!map)
        return E_OUTOFMEMORY;
    map->count = 0;
    for (unsigned i = 0; i < n; ++i) {
        struct span span = old->spans[i];
        if (span.begin >= dst)
            break;
        if (span.end > dst)
            span.end = dst;
        append_span(map, span);
    }
    for (unsigned i = 0; i < count; ++i) {
        struct span span = spans[i];
        if (span.begin >= end)
            break;
        if (span.end <= begin)
            continue;
        if (span.begin < begin) {
            span.offset += begin - span.begin;
            span.begin = begin;
        }
        if (span.end > end)
            span.end = end;
        span.begin = dst + (span.begin - begin);
        span.end = dst + (span.end - begin);
        append_span(map, span);
    }
    unsigned last = dst + (end - begin);
    for (unsigned i = 0; i < n; ++i) {
        struct span span = old->spans[i];
        if (span.end <= last)
            continue;
        if (span.begin < last) {
            span.offset += last - span.begin;
            span.begin = last;
        }
        append_span(map, span);
    }
    if (map->count > PW12_MAX_GEOMETRY_RANGES) {
        release_ranges(map);
        return OUT_OF_SCOPE;
    }
    *result = map;
    return S_OK;
}
static HRESULT replace_range(const struct ranges *old, struct span add, struct ranges **result) {
    return splice_ranges(old, add.begin, &add, 1, add.begin, add.end, result);
}
static HRESULT access_span(const struct span *span, unsigned start, unsigned end, const uint8_t **out) {
    struct upload_source *src = span->source;
    /* Query results have GPU-defined contents, no retained upload copy.
     * Never infer an index bound from stale CPU data after a resolve. */
    if (!src)
        return OUT_OF_SCOPE;
    unsigned offset = span->offset + (start - span->begin);
    if (src->resource) {
        D3D12_RANGE read = {offset, offset + (end - start)};
        uint8_t *mapped = NULL;
        TRY(ID3D12Resource_Map(src->resource, 0, &read, (void **)&mapped));
        *out = mapped + offset;
    } else
        *out = src->data + offset;
    return S_OK;
}
static void close_span(const struct span *span) {
    if (span->source->resource) {
        D3D12_RANGE empty = {0, 0};
        ID3D12Resource_Unmap(span->source->resource, 0, &empty);
    }
}
static HRESULT read_span(const struct span *span, unsigned start, unsigned end, uint8_t *out) {
    const uint8_t *bytes;
    TRY(access_span(span, start, end, &bytes));
    memcpy(out, bytes, end - start);
    close_span(span);
    return S_OK;
}
/* The bytes used for CPU validation must match the pending GPU transfer.
 * Lists stay pinned until the queue's private retirement fence completes. */
static int pending_transfer(const struct slot *s, unsigned begin, unsigned end) {
    if (!s->inflight)
        return 0;
    unsigned slot = s - slots;
    for (unsigned i = 0; i < PW12_QUEUE_LIMIT; ++i) {
        const struct batch *b = batches + i;
        if (!b->retire || !b->pinned[slot])
            continue;
        for (unsigned k = 0; k < b->list_count; ++k) {
            const struct slot *l = slots + b->lists[k];
            for (unsigned j = 0; j < l->saved_count; ++j) {
                const command *cmd = l->saved + j;
                if (cmd->op == PW12_COPY_BUFFER && cmd->id % PW12_OBJECT_SLOTS == slot &&
                    slots[cmd->other % PW12_OBJECT_SLOTS].kind == PW12_GEOMETRY && cmd->offset < end &&
                    cmd->offset + cmd->a[0] > begin)
                    return 1;
            }
        }
    }
    return 0;
}
/* Only writes through publish_upload can change a staging resource. Freeze
 * the old contents before touching an interval referenced by DEFAULT data. */
static HRESULT preserve_upload(struct slot *s, unsigned begin, unsigned end) {
    if (pending_transfer(s, begin, end))
        return STILL_DRAWING;
    if (!s->origin || s->origin->refs == 1)
        return S_OK;
    for (unsigned i = 0; i < slot_count; ++i) {
        struct ranges *map = slots[i].ranges;
        if (slots[i].kind != PW12_GEOMETRY || !map)
            continue;
        for (unsigned j = 0; j < map->count; ++j) {
            struct span *span = map->spans + j;
            unsigned size = span->end - span->begin;
            if (span->source != s->origin || span->offset >= end || span->offset + size <= begin)
                continue;
            /* A single changed index should not duplicate an entire mesh.
             * Keep both untouched pieces linked to the original staging bytes.
             * At the metadata limit retain one contiguous snapshot instead. */
            unsigned first = span->begin, last = span->end;
            if (map->count <= PW12_MAX_GEOMETRY_RANGES - 2) {
                if (begin > span->offset)
                    first += begin - span->offset;
                if (end < span->offset + size)
                    last -= span->offset + size - end;
            }
            size = last - first;
            if (!can_charge(size))
                return E_OUTOFMEMORY;
            struct upload_source *copy = malloc(sizeof(*copy) + size);
            if (!copy)
                return E_OUTOFMEMORY;
            HRESULT hr = read_span(span, first, last, copy->data);
            if (FAILED(hr)) {
                free(copy);
                return hr;
            }
            copy->charge = size;
            copy->refs = 1;
            copy->resource = NULL;
            allocated += size;
            if (first == span->begin && last == span->end) {
                release_source(span->source);
                span->source = copy;
                span->offset = 0;
            } else {
                struct ranges *next;
                hr = replace_range(map, (struct span){first, last, 0, copy}, &next);
                release_source(copy);
                if (FAILED(hr))
                    return hr;
                release_ranges(map);
                slots[i].ranges = map = next;
            }
        }
    }
    return S_OK;
}
static int valid_geometry_state(const struct slot *s, uint32_t state) {
    if (s->deny_srv && (state & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) &&
        state != D3D12_RESOURCE_STATE_GENERIC_READ)
        return 0;
    const uint32_t reads = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_INDEX_BUFFER |
                           D3D12_RESOURCE_STATE_COPY_SOURCE | D3D12_RESOURCE_STATE_PREDICATION |
                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    return state == D3D12_RESOURCE_STATE_COPY_DEST || state == D3D12_RESOURCE_STATE_GENERIC_READ ||
           !(state & ~reads);
}
/* Implicitly promoted reads can accumulate more read-only uses until an
 * explicit transition. Neither a copy destination nor a UAV is read-only. */
static int implicit_use(struct slot *s, uint32_t *states, uint8_t *promoted, uint32_t access) {
    unsigned id = s - slots;
    const uint32_t writes = D3D12_RESOURCE_STATE_COPY_DEST | D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    if (states[id] == D3D12_RESOURCE_STATE_COMMON) {
        states[id] = access;
        promoted[id] = 1;
    } else if (promoted[id] && !((states[id] | access) & writes))
        states[id] |= access;
    return (states[id] & access) == access;
}
