/* Register numbers and spaces are identifiers, not allocation sizes.
 * Validate the same namespace on the PE and the native renderer, including
 * signatures supplied directly as DXBC. The input is scratch storage. */
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
struct root_binding {
    unsigned type, space, stage, first, count;
};
static int compare_binding(const void *left, const void *right) {
    const struct root_binding *a = left, *b = right;
    if (a->type != b->type)
        return a->type < b->type ? -1 : 1;
    if (a->space != b->space)
        return a->space < b->space ? -1 : 1;
    return (a->first > b->first) - (a->first < b->first);
}
static int distinct_bindings(struct root_binding *bindings, unsigned n) {
    /* An ALL stage overlaps every visibility. Two distinct stages can
     * share a register, as can different register spaces and range types. */
    uint64_t ends[D3D12_SHADER_VISIBILITY_MESH + 1] = {0}, any = 0;
    if (n > 1)
        qsort(bindings, n, sizeof(*bindings), compare_binding);
    for (unsigned i = 0; i < n; ++i) {
        struct root_binding *b = bindings + i;
        if (i && (b->type != b[-1].type || b->space != b[-1].space)) {
            memset(ends, 0, sizeof(ends));
            any = 0;
        }
        uint64_t end = b->count == UINT_MAX ? UINT64_C(1) << 32 : (uint64_t)b->first + b->count;
        if (!b->count || end > UINT64_C(1) << 32 || b->stage > D3D12_SHADER_VISIBILITY_MESH ||
            b->first < ends[D3D12_SHADER_VISIBILITY_ALL] || b->first < (b->stage ? ends[b->stage] : any))
            return 0;
        ends[b->stage] = end;
        if (end > any)
            any = end;
    }
    return 1;
}
