/* Exercise the renderer's metadata cache. No Vulkan objects are needed
 * to test collisions, invalidation and memory charging. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "protocol.h"
typedef struct pw12_cmd command;
struct slot {
    unsigned kind, index_capacity;
    struct index_bounds *index_cache;
};
static uint64_t allocated;
#define MAX_LIVE_BYTES (4ull << 20)
static int can_charge(uint64_t bytes) { return bytes <= MAX_LIVE_BYTES - allocated; }
#include "host/host-index-cache.inc"

static struct index_bounds *lookup(struct slot *s, unsigned start, unsigned count, unsigned step) {
    return index_entry(s, &(struct index_job){.begin = start, .count = count, .step = step});
}
static void fill(struct slot *s, unsigned count) {
    for (unsigned i = 0; i < count; ++i) {
        struct index_bounds *b = lookup(s, i * 16, 3, 4);
        assert(b);
        *b = (struct index_bounds){.begin = i * 16, .count = 3, .step = 4, .minimum = i, .maximum = i + 2};
    }
}
int main(void) {
    struct slot mesh = {.kind = PW12_GEOMETRY}, stream = {.kind = PW12_UPLOAD};
    fill(&mesh, 512);
    assert(mesh.index_capacity > INDEX_INITIAL && mesh.index_capacity <= INDEX_LIMIT);
    unsigned hits = 0;
    for (unsigned i = 0; i < 512; ++i) {
        struct index_bounds *b = lookup(&mesh, i * 16, 3, 4);
        if (b->count == 3 && b->begin == i * 16 && b->step == 4) {
            assert(b->minimum == i && b->maximum == i + 2);
            ++hits;
        }
    }
    assert(hits > 500);
    /* An update crossing an index boundary invalidates only overlapping
     * windows. A 16-bit view is distinct from a 32-bit view. */
    struct index_bounds *narrow = lookup(&mesh, 0, 3, 2);
    *narrow = (struct index_bounds){.count = 3, .step = 2, .maximum = 42};
    invalidate_indices(&mesh, 7, 2);
    assert(lookup(&mesh, 0, 3, 2)->maximum == 42);
    struct index_bounds *wide = lookup(&mesh, 0, 3, 4);
    assert(!wide->count || wide->begin || wide->step != 4);
    assert(lookup(&mesh, 16, 3, 4)->minimum == 1);
    invalidate_indices(&mesh, 0, 8192);
    for (unsigned i = 0; i < mesh.index_capacity; ++i)
        assert(!mesh.index_cache[i].count);
    fill(&stream, 512);
    assert(stream.index_capacity == INDEX_INITIAL);
    assert(allocated == index_bytes && allocated <= INDEX_BUDGET);
    release_index_cache(&stream);
    release_index_cache(&mesh);
    assert(!allocated && !index_bytes);
    allocated = MAX_LIVE_BYTES;
    struct slot limited = {.kind = PW12_GEOMETRY};
    assert(!lookup(&limited, 0, 3, 4));
    assert(allocated == MAX_LIVE_BYTES && !index_bytes);
    printf("D3D12_INDEX_CACHE_OK hits=%u/512\n", hits);
    return 0;
}
