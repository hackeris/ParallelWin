/* A staging allocation can later feed DEFAULT geometry as well as a
 * texture. Pitched writes leave gaps, so marking the entire bounding range
 * initialized would let a subsequent buffer copy read unwritten bytes.
 * Keep ordinary writes in the compact interval representation. Switch to a
 * budgeted byte mask only when sparse writes require it. */
static void mark_known(uint8_t *mask, unsigned begin, unsigned end) {
    while (begin < end && (begin & 7u)) {
        mask[begin >> 3] |= 1u << (begin & 7);
        ++begin;
    }
    unsigned whole = (end - begin) / 8;
    if (whole)
        memset(mask + (begin >> 3), 0xff, whole);
    begin += whole * 8;
    while (begin < end) {
        mask[begin >> 3] |= 1u << (begin & 7);
        ++begin;
    }
}
static int upload_known(const struct slot *s, unsigned begin, unsigned end) {
    if (!s->initialized)
        return covers(s->ranges, begin, end);
    for (unsigned i = begin; i < end;) {
        if (!(i & 7u) && end - i >= 8) {
            if (s->initialized[i >> 3] != 0xff)
                return 0;
            i += 8;
        } else {
            if (!(s->initialized[i >> 3] & (1u << (i & 7))))
                return 0;
            ++i;
        }
    }
    return 1;
}
static HRESULT sparse_upload(struct slot *s) {
    unsigned size = (s->w + 7u) / 8u;
    if (size > MAX_LIVE_BYTES - allocated)
        return E_OUTOFMEMORY;
    s->initialized = calloc(size, 1);
    if (!s->initialized)
        return E_OUTOFMEMORY;
    allocated += size;
    if (s->ranges) {
        for (unsigned i = 0; i < s->ranges->count; ++i) {
            struct span *span = s->ranges->spans + i;
            mark_known(s->initialized, span->begin, span->end);
        }
        release_ranges(s->ranges);
        s->ranges = NULL;
    }
    return S_OK;
}
#include "host-index.inc"
static unsigned update_span(unsigned size, struct pw12_rows rows) {
    return rows.pitch ? (size / rows.width - 1) * rows.pitch + rows.width : size;
}
static int valid_update(const struct slot *s, uint64_t offset, unsigned size, struct pw12_rows rows) {
    if (!s || s->kind != PW12_UPLOAD || !size || offset > s->w)
        return 0;
    if (!rows.pitch)
        return !rows.width && size <= s->w - offset;
    /* The placed footprint is aligned separately. A selected rectangle
     * inside an R8 texture can start and end at any byte within its row. */
    if ((rows.pitch & 255) || !rows.width || rows.width >= rows.pitch || rows.width > PW12_MAX_DIMENSION * 4 ||
        size % rows.width || size / rows.width > PW12_MAX_DIMENSION)
        return 0;
    return (uint64_t)(size / rows.width - 1) * rows.pitch + rows.width <= s->w - offset;
}
static HRESULT publish_upload(struct slot *s, uint64_t offset, const uint8_t *bytes, unsigned n,
                              struct pw12_rows rows) {
    if (!valid_update(s, offset, n, rows))
        return E_INVALIDARG;
    unsigned count = rows.pitch ? n / rows.width : 1;
    unsigned span = update_span(n, rows);
    D3D12_RANGE empty = {0, 0}, written = {(SIZE_T)offset, (SIZE_T)offset + span};
    if (!rows.pitch)
        rows.pitch = rows.width = n;
    if (s->origin)
        for (unsigned i = 0; i < count; ++i) {
            unsigned at = written.Begin + i * rows.pitch;
            TRY(preserve_upload(s, at, at + rows.width));
        }
    struct ranges *updated = NULL;
    if (!s->initialized && !covers(s->ranges, written.Begin, written.End)) {
        if (count > 1 || (s->ranges && s->ranges->count >= PW12_MAX_GEOMETRY_RANGES))
            TRY(sparse_upload(s));
        else {
            struct span add = {(unsigned)written.Begin, (unsigned)written.End, 0, NULL};
            TRY(replace_range(s->ranges, add, &updated));
        }
    }
    uint8_t *dst = NULL;
    HRESULT hr = ID3D12Resource_Map(s->as.resource, 0, &empty, (void **)&dst);
    if (FAILED(hr)) {
        release_ranges(updated);
        return hr;
    }
    for (unsigned i = 0; i < count; ++i) {
        unsigned at = written.Begin + i * rows.pitch;
        memcpy(dst + at, bytes + i * rows.width, rows.width);
        if (s->initialized)
            mark_known(s->initialized, at, at + rows.width);
    }
    ID3D12Resource_Unmap(s->as.resource, 0, &written);
    if (updated) {
        release_ranges(s->ranges);
        s->ranges = updated;
    }
    invalidate_indices(s, (uint32_t)offset, span);
    return S_OK;
}
