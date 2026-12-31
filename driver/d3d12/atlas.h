/* A long one-mip texture fits in an 8K image by placing its two
 * equal halves side by side on the short axis. The byte count, row
 * pitch seen by the application and logical coordinates do not change. */
#pragma once
#include "protocol.h"
enum pw12_axis { PW12_LINEAR, PW12_FOLD_X, PW12_FOLD_Y };

static inline enum pw12_axis pw12_atlas_axis(uint64_t w, unsigned h, unsigned features) {
    if (!(features & PW12_FOLDED_ATLAS) || !(features & PW12_ATLAS_8K) || (features & PW12_ATLAS_16K) || !w ||
        !h || w > PW12_MAX_ATLAS_EDGE || h > PW12_MAX_ATLAS_EDGE ||
        w * h > PW12_MAX_DIMENSION * PW12_MAX_DIMENSION)
        return PW12_LINEAR;
    if (w > 8192 && !(w & 1))
        return PW12_FOLD_X;
    if (h > 8192 && !(h & 1))
        return PW12_FOLD_Y;
    return PW12_LINEAR;
}

struct pw12_tile {
    unsigned w, h;
    enum pw12_axis axis;
};
struct pw12_point {
    unsigned x, y;
};
/* Clip at the next seam before mapping the origin. Calling this for
 * both endpoints clips to the intersection, including copies between
 * differently shaped textures. A buffer always has a linear layout. */
static inline struct pw12_point pw12_tile_region(struct pw12_tile t, unsigned x, unsigned y, unsigned *w,
                                                 unsigned *h) {
    if (t.axis == PW12_FOLD_X) {
        unsigned half = t.w / 2;
        if (x >= half) {
            x -= half;
            y += t.h;
        } else if (*w > half - x) {
            *w = half - x;
        }
    } else if (t.axis == PW12_FOLD_Y) {
        unsigned half = t.h / 2;
        if (y >= half) {
            y -= half;
            x += t.w;
        } else if (*h > half - y) {
            *h = half - y;
        }
    }
    return (struct pw12_point){x, y};
}
