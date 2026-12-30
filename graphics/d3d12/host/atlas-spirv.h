/* Specialize only the single-image, point-clamped pixel pipeline. Keep
 * the original pipeline for ordinary textures, even in the same list.
 * No changes to descriptor sets, constants or the Vulkan feature list. */
#pragma once
#include "atlas.h"
#include <spirv/unified1/spirv.h>
#include <stdlib.h>
#include <string.h>

/* The input is compiler output, before the native shader module is created.
 * Return 0 for a texture-free vertex stage, 1 for a rewritten fragment
 * stage and -1 for an unsupported access pattern. */
static inline int pw12_atlas_shader(const uint32_t *src, size_t words, unsigned axis, uint32_t **out,
                                    size_t *length) {
    if (!src || words <= 5 || words > (SIZE_MAX / 4) - 96 || src[0] != SpvMagicNumber || !src[3] ||
        src[3] > 0x3fffff - 20 || (axis != PW12_FOLD_X && axis != PW12_FOLD_Y))
        return -1;
    uint32_t fp = 0, vec = 0, flag = 0, image = 0;
    uint32_t stage = UINT32_MAX;
    size_t function = 0, sample = 0;
    for (size_t i = 5; i < words;) {
        const uint32_t *p = src + i;
        unsigned n = p[0] >> 16, op = p[0] & SpvOpCodeMask;
        if (!n || n > words - i)
            return -1;
        if (op == SpvOpEntryPoint) {
            if (n < 4 || stage != UINT32_MAX)
                return -1;
            stage = p[1];
        } else if (op == SpvOpTypeBool && n == 2) {
            flag = p[1];
        } else if (op == SpvOpTypeFloat && n == 3 && p[2] == 32) {
            fp = p[1];
        } else if (op == SpvOpTypeVector && n == 4 && p[2] == fp && p[3] == 2) {
            vec = p[1];
        } else if (op == SpvOpTypeImage) {
            if (image || n != 9 || !fp || p[2] != fp || p[3] != SpvDim2D || p[4] || p[5] || p[6] || p[7] != 1)
                return -1;
            image = p[1];
        } else if (op == SpvOpFunction && !function) {
            function = i;
        } else if (op == SpvOpImageSampleImplicitLod) {
            if (sample || !(n == 5 || (n == 6 && !p[5])) || !function)
                return -1;
            sample = i;
        } else if ((op > SpvOpImageSampleImplicitLod && op <= SpvOpImageQuerySamples) ||
                   (op >= SpvOpImageSparseSampleImplicitLod && op <= SpvOpImageSparseTexelsResident) ||
                   op == SpvOpImageSparseRead || op == SpvOpImageTexelPointer) {
            return -1;
        }
        i += n;
    }
    if (stage == SpvExecutionModelVertex && !image && !sample)
        return 0;
    if (stage != SpvExecutionModelFragment || !sample || !image || !fp || !vec)
        return -1;

    /* In (short,long) coordinates:
     *   side = long >= .5 ? .5 : 0
     *   mapped = (.5 * clamp(short, 0, last) + side, 2 * (long - side))
     * At most 2047 texels fit on the short axis. 1 - 1/4096 is in its
     * last texel and prevents a clamped sample from leaking into the
     * second tile. The sampler still clamps both ends of the long axis. */
    uint32_t *dst = malloc((words + 96) * sizeof(uint32_t));
    if (!dst)
        return -1;
    memcpy(dst, src, function * 4);
    uint32_t *q = dst + function;
    uint32_t id = src[3], uv = src[sample + 4];
    unsigned along = axis == PW12_FOLD_Y;
#define EMIT(op, ...)                                                                                          \
    do {                                                                                                       \
        const uint32_t data[] = {__VA_ARGS__};                                                                 \
        *q++ = (uint32_t)(1 + sizeof(data) / 4) << 16 | SpvOp##op;                                             \
        memcpy(q, data, sizeof(data));                                                                         \
        q += sizeof(data) / 4;                                                                                 \
    } while (0)
    if (!flag) {
        flag = id++;
        EMIT(TypeBool, flag);
    }
    uint32_t zero = id++, half = id++, last = id++;
    EMIT(Constant, fp, zero, 0);
    EMIT(Constant, fp, half, 0x3f000000);
    EMIT(Constant, fp, last, 0x3f7ff000);
    memcpy(q, src + function, (sample - function) * 4);
    q += sample - function;
    uint32_t a = id++, b = id++, high = id++, side = id++, lower = id++, positive = id++;
    uint32_t upper = id++, clamped = id++, scaled = id++, x = id++, offset = id++, y = id++, mapped = id++;
    EMIT(CompositeExtract, fp, a, uv, 1 - along);
    EMIT(CompositeExtract, fp, b, uv, along);
    EMIT(FOrdGreaterThanEqual, flag, high, b, half);
    EMIT(Select, fp, side, high, half, zero);
    EMIT(FOrdLessThan, flag, lower, a, zero);
    EMIT(Select, fp, positive, lower, zero, a);
    EMIT(FOrdGreaterThan, flag, upper, a, last);
    EMIT(Select, fp, clamped, upper, last, positive);
    EMIT(FMul, fp, scaled, clamped, half);
    EMIT(FAdd, fp, x, scaled, side);
    EMIT(FSub, fp, offset, b, side);
    EMIT(FAdd, fp, y, offset, offset);
    EMIT(CompositeConstruct, vec, mapped, along ? x : y, along ? y : x);
#undef EMIT
    memcpy(q, src + sample, (words - sample) * 4);
    q[4] = mapped;
    dst[3] = id;
    *out = dst;
    *length = (size_t)(q - dst) + (words - sample);
    return 1;
}
