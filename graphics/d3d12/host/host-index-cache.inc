/* vkCmdBindIndexBuffer in the selected backend takes a buffer and offset
 * without the view length. Check both the byte window and the vertex range
 * before recording the native draw. A signed base may legally be negative. */
enum { INDEX_WAYS = 8, INDEX_INITIAL = 16, INDEX_LIMIT = 4096, INDEX_BUDGET = 1u << 20 };
static unsigned index_bytes;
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
static void release_index_cache(struct slot *s) {
    unsigned charge = s->index_capacity * sizeof(*s->index_cache);
    index_bytes -= charge;
    allocated -= charge;
    free(s->index_cache);
}
/* The common case is a mesh table shared between shadow and color
 * passes. Each power-of-two expansion splits a bucket in two, retaining
 * its validated entries. Never size this cache from the buffer length. */
static unsigned index_hash(unsigned start, unsigned count, unsigned step) {
    unsigned h = ((start >> 1) * 2654435761u) ^ (count * 16777619u) ^ step;
    return h ^ (h >> 16);
}
static unsigned bucket(unsigned hash, unsigned capacity) {
    return (hash & (capacity / INDEX_WAYS - 1u)) * INDEX_WAYS;
}
static int grow_index_cache(struct slot *s) {
    unsigned old = s->index_capacity;
    if (old && (s->kind != PW12_GEOMETRY || old == INDEX_LIMIT))
        return 0;
    unsigned capacity = old ? 2u * old : INDEX_INITIAL;
    unsigned growth = (capacity - old) * sizeof(*s->index_cache);
    if (growth > INDEX_BUDGET - index_bytes || growth > MAX_LIVE_BYTES - allocated)
        return 0;
    struct index_bounds *next = calloc(capacity, sizeof(*next));
    if (!next)
        return 0;
    for (unsigned i = 0; i < old; ++i) {
        const struct index_bounds *b = s->index_cache + i;
        if (b->count) {
            unsigned h = index_hash(b->begin, b->count, b->step);
            next[bucket(h, capacity) + i % INDEX_WAYS] = *b;
        }
    }
    free(s->index_cache);
    s->index_cache = next;
    s->index_capacity = capacity;
    allocated += growth;
    index_bytes += growth;
    return 1;
}
static struct index_bounds *index_entry(struct slot *s, const struct index_job *j) {
    if (!s->index_capacity && !grow_index_cache(s))
        return NULL;
    unsigned hash = index_hash(j->begin, j->count, j->step);
    for (;;) {
        struct index_bounds *set = s->index_cache + bucket(hash, s->index_capacity), *vacant = NULL;
        for (unsigned i = 0; i < INDEX_WAYS; ++i) {
            if (set[i].count == j->count && set[i].begin == j->begin && set[i].step == j->step)
                return set + i;
            if (!set[i].count)
                vacant = set + i;
        }
        if (vacant)
            return vacant;
        if (!grow_index_cache(s))
            return set + ((hash >> 16) % INDEX_WAYS);
    }
}
static void invalidate_indices(struct slot *s, unsigned start, unsigned size) {
    if (!s->index_cache)
        return;
    for (unsigned i = 0; i < s->index_capacity; ++i) {
        struct index_bounds *b = s->index_cache + i;
        if (start < b->begin + b->count * b->step && start + size > b->begin)
            b->count = 0;
    }
}
