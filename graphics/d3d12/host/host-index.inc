/* vkCmdBindIndexBuffer in the selected backend takes a buffer and offset
 * without the view length. Check both the byte window and the vertex range
 * before recording the native draw. A signed base may legally be negative. */
enum { INDEX_CACHE_SIZE = 16 };
struct index_bounds {
    unsigned begin, count, step, minimum, maximum;
};
struct index_job {
    struct slot *buffer;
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
            j->bytes = start <= j->begin && end <= start + size ? bytes + (j->begin - start) : NULL;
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
static HRESULT validate_indices(const struct index_job *j) {
    struct slot *s = j->buffer;
    if (!s->index_cache) {
        s->index_cache = calloc(INDEX_CACHE_SIZE, sizeof(*s->index_cache));
        if (!s->index_cache)
            return E_OUTOFMEMORY;
    }
    unsigned key = ((j->begin >> 1) ^ j->count ^ j->step) % INDEX_CACHE_SIZE;
    struct index_bounds *bounds = s->index_cache + key;
    if (bounds->begin != j->begin || bounds->count != j->count || bounds->step != j->step) {
        struct index_bounds fresh = {.begin = j->begin, .count = j->count, .step = j->step};
        if (j->bytes) {
            scan_indices(&fresh, j->bytes);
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
    return S_OK;
}
