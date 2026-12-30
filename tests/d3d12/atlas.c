/* Host-only checks. The guest tests exercise actual image copies, point
 * samples and alternating pipeline layouts on the target device. */
#include <assert.h>
#include <stdio.h>
#include "host/atlas-spirv.h"

static void layout(void) {
    const unsigned caps = PW12_FOLDED_ATLAS | PW12_ATLAS_8K;
    assert(!pw12_atlas_axis(512, 14272, PW12_ATLAS_8K));
    assert(!pw12_atlas_axis(512, 14272, caps | PW12_ATLAS_16K));
    assert(!pw12_atlas_axis(8192, 32, caps));
    assert(!pw12_atlas_axis(8193, 32, caps));
    assert(!pw12_atlas_axis(1025, 16384, caps));
    assert(!pw12_atlas_axis(32, 16386, caps));
    assert(!pw12_atlas_axis(UINT64_MAX, 16, caps));
    assert(pw12_atlas_axis(16384, 1024, caps) == PW12_FOLD_X);
    assert(pw12_atlas_axis(512, 14272, caps) == PW12_FOLD_Y);
    const struct pw12_tile wide = {16384, 32, PW12_FOLD_X}, tall = {512, 14272, PW12_FOLD_Y};
    unsigned w = 32, h = 32;
    struct pw12_point a = pw12_tile_region(wide, 8179, 0, &w, &h);
    struct pw12_point b = pw12_tile_region(tall, 240, 7119, &w, &h);
    assert(w == 13 && h == 17 && a.x == 8179 && !a.y && b.x == 240 && b.y == 7119);
    w = 19;
    h = 15;
    a = pw12_tile_region(wide, 8192, 17, &w, &h);
    b = pw12_tile_region(tall, 253, 7136, &w, &h);
    assert(w == 19 && h == 15 && !a.x && a.y == 49 && b.x == 765 && !b.y);
}

int main(int argc, char **argv) {
    layout();
    if (argc == 1) {
        puts("D3D12_ATLAS_LAYOUT_OK");
        return 0;
    }
    assert(argc == 2 || argc == 4);
    FILE *input = fopen(argv[1], "rb");
    assert(input);
    uint32_t src[4096];
    size_t n = fread(src, 4, 4096, input);
    assert(n > 5 && n < 4096 && feof(input) && !ferror(input));
    fclose(input);
    for (unsigned axis = PW12_FOLD_X; axis <= PW12_FOLD_Y; ++axis) {
        uint32_t *dst = NULL;
        size_t words = 0;
        assert(pw12_atlas_shader(src, 5, axis, &dst, &words) == -1);
        int rc = pw12_atlas_shader(src, n, axis, &dst, &words);
        if (argc == 2) {
            assert(rc == -1 && !dst && !words);
            continue;
        }
        assert(rc == 1 && dst && words > n && dst[3] > src[3]);
        FILE *f = fopen(argv[1 + axis], "wb");
        assert(f && fwrite(dst, 4, words, f) == words);
        assert(!fclose(f));
        free(dst);
    }
    return 0;
}
