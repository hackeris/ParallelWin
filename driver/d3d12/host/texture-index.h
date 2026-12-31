/* Data local to the renderer. No guest addresses or shader bytecode are
 * retained by a command list. */
#ifndef PW12_TEXTURE_INDEX_H
#define PW12_TEXTURE_INDEX_H
#include <stddef.h>
#include <stdint.h>
struct pw12_registers {
    uint32_t table;
    uint8_t first;
    struct {
        uint8_t start, count;
    } constants[16];
};
struct pw12_samples {
    unsigned count;
    struct {
        uint32_t offset;
        int word;
    } index[8];
};
int pw12_texture_indices(const void *code, size_t bytes, int vertex, const struct pw12_registers *bindings,
                         struct pw12_samples *reads);
#endif
