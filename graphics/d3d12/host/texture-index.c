/* Keep the vkd3d-proton DXBC parser dependency in this translation unit.
 * Only PSOs with an unbounded table need this analysis. Reject expressions
 * we cannot resolve before a draw, instead of binding unwritten descriptors. */
#define VKD3D_DBG_CHANNEL VKD3D_DBG_CHANNEL_SHADER
#include "vkd3d_shader_private.h"
#include "texture-index.h"

static int direct(const struct vkd3d_shader_register *r) {
    return !r->modifier && !r->idx[0].rel_addr && !r->idx[1].rel_addr && !r->idx[2].rel_addr;
}
static int index_word(const struct vkd3d_shader_src_param *src, unsigned component,
                      const struct pw12_registers *bindings, const uint8_t cb[16], int words[32][4]) {
    const struct vkd3d_shader_register *r = &src->reg;
    unsigned id = r->idx[0].offset;
    unsigned lane = (src->swizzle >> (component * 2)) & 3;
    if (src->modifiers || !direct(r))
        return -1;
    if (r->type == VKD3DSPR_TEMP && id < 32)
        return words[id][lane];
    if (r->type != VKD3DSPR_CONSTBUFFER || id >= 16 || cb[id] >= 16 || r->idx[1].offset != cb[id] ||
        r->idx[2].offset >= 16)
        return -1;
    unsigned reg = cb[id], word = r->idx[2].offset * 4 + lane;
    return word < bindings->constants[reg].count ? bindings->constants[reg].start + (int)word : -1;
}
static int collect(void *parser, const struct pw12_registers *bindings, int vertex,
                   struct pw12_samples *reads) {
    struct vkd3d_shader_version version;
    const DWORD *ptr;
    shader_sm4_read_header(parser, &ptr, &version);
    if (version.major != 5 || version.minor != 1 ||
        version.type != (vertex ? VKD3D_SHADER_TYPE_VERTEX : VKD3D_SHADER_TYPE_PIXEL))
        return 0;
    int words[32][4];
    uint8_t cb[16];
    unsigned resource = UINT32_MAX;
    memset(words, -1, sizeof(words));
    memset(cb, -1, sizeof(cb));
    while (!shader_sm4_is_end(parser, &ptr)) {
        struct vkd3d_shader_instruction op;
        shader_sm4_read_instruction(parser, &ptr, &op);
        if (op.handler_idx == VKD3DSIH_INVALID)
            return 0;
        if (op.handler_idx == VKD3DSIH_DCL) {
            const struct vkd3d_shader_semantic *d = &op.declaration.semantic;
            if (vertex || resource != UINT32_MAX || d->register_space || d->register_index != bindings->first ||
                d->resource_type != VKD3D_SHADER_RESOURCE_TEXTURE_2D || d->reg.reg.type != VKD3DSPR_RESOURCE ||
                !direct(&d->reg.reg) || d->reg.reg.idx[1].offset != bindings->first ||
                d->reg.reg.idx[2].offset != UINT32_MAX)
                return 0;
            resource = d->reg.reg.idx[0].offset;
            continue;
        }
        if (op.handler_idx == VKD3DSIH_DCL_CONSTANT_BUFFER) {
            const struct vkd3d_shader_constant_buffer *d = &op.declaration.cb;
            unsigned id = d->src.reg.idx[0].offset;
            if (d->register_space || id >= 16 || d->register_index >= 16 || cb[id] != UINT8_MAX ||
                !direct(&d->src.reg) || d->src.reg.idx[1].offset != d->register_index ||
                d->src.reg.idx[2].offset != d->register_index)
                return 0;
            cb[id] = d->register_index;
            continue;
        }
        /* Conservative straight-line dataflow. No branch, loop, or indirect
         * temporary writes can preserve an old root-constant association. */
        switch (op.handler_idx) {
        case VKD3DSIH_DCL_RESOURCE_RAW:
        case VKD3DSIH_DCL_RESOURCE_STRUCTURED:
        case VKD3DSIH_CALL:
        case VKD3DSIH_CALLNZ:
        case VKD3DSIH_IF:
        case VKD3DSIH_IFC:
        case VKD3DSIH_LOOP:
        case VKD3DSIH_SWITCH:
        case VKD3DSIH_LABEL:
        case VKD3DSIH_RETP:
            return 0;
        default:
            break;
        }
        for (unsigned i = 0; i < op.src_count; ++i) {
            const struct vkd3d_shader_register *r = &op.src[i].reg;
            if (r->type != VKD3DSPR_RESOURCE)
                continue;
            if (vertex || resource == UINT32_MAX || r->idx[0].offset != resource || r->idx[0].rel_addr ||
                r->idx[1].offset < bindings->first || r->idx[2].rel_addr ||
                reads->count == sizeof(reads->index) / sizeof(reads->index[0]))
                return 0;
            int word = -1;
            if (r->idx[1].rel_addr) {
                word = index_word(r->idx[1].rel_addr, 0, bindings, cb, words);
                if (word < 0)
                    return 0;
            }
            reads->index[reads->count].offset = r->idx[1].offset - bindings->first;
            reads->index[reads->count++].word = word;
        }
        for (unsigned i = 0; i < op.dst_count; ++i) {
            const struct vkd3d_shader_dst_param *dst = &op.dst[i];
            if (dst->reg.type != VKD3DSPR_TEMP)
                continue;
            unsigned id = dst->reg.idx[0].offset;
            if (!direct(&dst->reg) || id >= 32)
                return 0;
            int next[4];
            for (unsigned lane = 0; lane < 4; ++lane) {
                next[lane] = words[id][lane];
                if (dst->write_mask & (1u << lane))
                    next[lane] = op.handler_idx == VKD3DSIH_MOV && !dst->modifiers && op.src_count == 1
                                     ? index_word(&op.src[0], lane, bindings, cb, words)
                                     : -1;
            }
            memcpy(words[id], next, sizeof(next));
        }
    }
    return 1;
}
int pw12_texture_indices(const void *code, size_t bytes, int vertex, const struct pw12_registers *bindings,
                         struct pw12_samples *reads) {
    struct vkd3d_shader_desc shader;
    if (shader_extract_from_dxbc(code, bytes, &shader) < 0)
        return 0;
    void *parser = shader_sm4_init(shader.byte_code, shader.byte_code_size, &shader.output_signature);
    int ok = parser && collect(parser, bindings, vertex, reads);
    if (parser)
        shader_sm4_free(parser);
    free_shader_desc(&shader);
    return ok;
}
