/* vkCmdBindIndexBuffer in the selected backend takes a buffer and offset
 * without the view length. Check both the byte window and the vertex range
 * before recording the native draw. A signed base may legally be negative. */
enum { INDEX_CACHE_SIZE = 16 };
struct index_bounds {
    unsigned begin, count, step, minimum, maximum;
};
struct index_job {
    const command *draw;
    struct slot *buffer, *vertex;
    unsigned vertex_start, stride, element_end;
    unsigned begin, count, step, vertices;
    int32_t base;
    const uint8_t *bytes;
};
static void invalidate_indices(struct slot *s, unsigned start, unsigned size) {
    if (!s->index_cache)
        return;
    for (unsigned i = 0; i < INDEX_CACHE_SIZE; ++i) {
        struct index_bounds *b = s->index_cache + i;
        if (start < b->begin + b->count * b->step && start + size > b->begin)
            b->count = 0;
    }
}
/* For persistently mapped indices, prefer the incoming CPU bytes to a
 * second access to GPU upload memory. A later partial write invalidates
 * this shortcut. The packet is borrowed only during this submission. */
static void locate_indices(struct index_job *jobs, unsigned count, struct slot *s, unsigned start,
                           unsigned size, const uint8_t *bytes) {
    for (unsigned i = 0; i < count; ++i) {
        struct index_job *j = jobs + i;
        unsigned end = j->begin + j->count * j->step;
        if (j->buffer == s && start < end && start + size > j->begin)
            j->bytes = bytes && start <= j->begin && end <= start + size ? bytes + (j->begin - start) : NULL;
    }
}
static void scan_indices(struct index_bounds *bounds, const uint8_t *bytes) {
    uint32_t lo = UINT32_MAX, hi = 0;
    if (bounds->step == 2) {
        for (unsigned i = 0; i < bounds->count; ++i) {
            uint16_t value;
            memcpy(&value, bytes + i * 2, sizeof(value));
            if (value < lo)
                lo = value;
            if (value > hi)
                hi = value;
        }
    } else {
        for (unsigned i = 0; i < bounds->count; ++i) {
            uint32_t value;
            memcpy(&value, bytes + i * 4, sizeof(value));
            if (value < lo)
                lo = value;
            if (value > hi)
                hi = value;
        }
    }
    bounds->minimum = lo;
    bounds->maximum = hi;
}
/* The GPU only reads initialized bytes from DEFAULT resources. A draw
 * may consume an index split across more than one CopyBufferRegion. */
static HRESULT geometry_indices(struct index_bounds *bounds, const struct ranges *map) {
    unsigned end = bounds->begin + bounds->count * bounds->step;
    unsigned position = bounds->begin;
    if (!covers(map, position, end))
        return E_INVALIDARG;
    for (unsigned i = 0; i < map->count; ++i) {
        const struct span *span = map->spans + i;
        if (span->end <= position)
            continue;
        if (span->end >= end) {
            const uint8_t *direct;
            TRY(access_span(span, position, end, &direct));
            scan_indices(bounds, direct);
            close_span(span);
            return S_OK;
        }
        break;
    }
    uint8_t *bytes = malloc(end - position);
    if (!bytes)
        return E_OUTOFMEMORY;
    HRESULT hr = S_OK;
    for (unsigned i = 0; i < map->count && position < end; ++i) {
        const struct span *span = map->spans + i;
        if (span->end <= position)
            continue;
        unsigned stop = span->end < end ? span->end : end;
        hr = read_span(span, position, stop, bytes + (position - bounds->begin));
        if (FAILED(hr))
            break;
        position = stop;
    }
    if (SUCCEEDED(hr))
        scan_indices(bounds, bytes);
    free(bytes);
    return hr;
}
static HRESULT vertex_coverage(const struct index_job *j, unsigned first, unsigned last) {
    if (!j->element_end || j->vertex->kind != PW12_GEOMETRY)
        return S_OK;
    return covers(j->vertex->ranges, j->vertex_start + first * j->stride,
                  j->vertex_start + last * j->stride + j->element_end)
               ? S_OK
               : E_INVALIDARG;
}
static HRESULT validate_indices(const struct index_job *j, unsigned *scanned) {
    if (!j->buffer)
        return vertex_coverage(j, j->draw->a[2], j->draw->a[2] + j->draw->a[0] - 1);
    if (!j->element_end)
        return covers(j->buffer->ranges, j->begin, j->begin + j->count * j->step) ? S_OK : E_INVALIDARG;

    struct slot *s = j->buffer;
    if (!s->index_cache) {
        s->index_cache = calloc(INDEX_CACHE_SIZE, sizeof(*s->index_cache));
        if (!s->index_cache)
            return E_OUTOFMEMORY;
    }
    unsigned key = ((j->begin >> 1) ^ j->count ^ j->step) % INDEX_CACHE_SIZE;
    struct index_bounds *bounds = s->index_cache + key;
    if (bounds->begin != j->begin || bounds->count != j->count || bounds->step != j->step) {
        /* Keep CPU work bounded even for many disjoint index windows.
         * A draw reusing a cached window still checks its base and range. */
        *scanned += j->count;
        if (*scanned > (1u << 20))
            return OUT_OF_SCOPE;
        struct index_bounds fresh = {.begin = j->begin, .count = j->count, .step = j->step};
        if (j->bytes) {
            scan_indices(&fresh, j->bytes);
        } else if (s->kind == PW12_GEOMETRY) {
            TRY(geometry_indices(&fresh, s->ranges));
        } else {
            D3D12_RANGE read = {j->begin, j->begin + j->count * j->step}, empty = {0, 0};
            uint8_t *mapped = NULL;
            TRY(ID3D12Resource_Map(s->as.resource, 0, &read, (void **)&mapped));
            scan_indices(&fresh, mapped + j->begin);
            ID3D12Resource_Unmap(s->as.resource, 0, &empty);
        }
        *bounds = fresh;
    }
    if ((int64_t)bounds->minimum + j->base < 0 || (int64_t)bounds->maximum + j->base >= j->vertices)
        return E_INVALIDARG;
    return vertex_coverage(j, bounds->minimum + j->base, bounds->maximum + j->base);
}

/* A packet may copy and draw repeatedly in any order. Stage metadata in
 * command order; publish it only if the complete list is accepted. */
struct geometry_transaction {
    struct ranges *prior[PW12_MAX_OBJECTS];
    uint8_t changed[PW12_MAX_OBJECTS];
};
static HRESULT stage_copy(struct geometry_transaction *tx, const command *c) {
    struct slot *src = get(c->id, 0), *dst = get(c->other, 0);
    int resolve = c->op == PW12_RESOLVE_QUERY;
    unsigned start = (unsigned)c->offset, end = start + c->a[0];
    int from_geometry = src->kind == PW12_GEOMETRY;
    if (from_geometry && !covers(src->ranges, start, end))
        return E_INVALIDARG;
    if (dst->kind != PW12_GEOMETRY)
        return S_OK;
    struct ranges *next;
    unsigned offset = c->a[1], size = c->a[0];
    if (resolve) {
        /* Preserve unrelated initialized spans. These GPU-written bytes
         * remain usable for predication and copies, never as CPU indices. */
        offset = (unsigned)c->offset;
        size = c->a[1] * sizeof(uint64_t);
        struct span result = {offset, offset + size, 0, NULL};
        TRY(replace_range(dst->ranges, result, &next));
    } else if (from_geometry) {
        TRY(splice_ranges(dst->ranges, c->a[1], src->ranges->spans, src->ranges->count, start, end, &next));
    } else {
        if (!upload_known(src, start, end))
            return E_INVALIDARG;
        if (!src->origin) {
            src->origin = calloc(1, sizeof(*src->origin));
            if (!src->origin)
                return E_OUTOFMEMORY;
            src->origin->resource = src->as.resource;
            ID3D12Resource_AddRef(src->as.resource);
            src->origin->refs = 1;
        }
        struct span add = {c->a[1], c->a[1] + c->a[0], start, src->origin};
        TRY(replace_range(dst->ranges, add, &next));
    }
    unsigned i = dst - slots;
    if (tx->changed[i])
        release_ranges(dst->ranges);
    else {
        tx->prior[i] = dst->ranges;
        tx->changed[i] = 1;
    }
    dst->ranges = next;
    invalidate_indices(dst, offset, size);
    return S_OK;
}
static void finish_copies(struct geometry_transaction *tx, int accept) {
    for (unsigned i = 0; i < slot_count; ++i)
        if (tx->changed[i]) {
            if (accept)
                release_ranges(tx->prior[i]);
            else {
                release_ranges(slots[i].ranges);
                slots[i].ranges = tx->prior[i];
                invalidate_indices(slots + i, 0, slots[i].w);
            }
        }
}
