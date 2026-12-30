extern VkShaderStageFlags pw12_constant_buffer_stages(ID3D12PipelineState *iface);
/* Guest command batches and shader blobs are copied before validation.
 * Preflight checks IDs, resource states and descriptor slots before recording. */
static uint32_t read_le32(const uint8_t *p) {
    uint32_t x;
    memcpy(&x, p, sizeof(x));
    return x;
}
static int dxbc(const uint8_t *data, unsigned n, int signature) {
    if (n < 36 || n > PW12_MAX_READ || memcmp(data, "DXBC", 4) || read_le32(data + 24) != n)
        return 0;
    unsigned count = read_le32(data + 28);
    if (!count || count > 64 || count > (n - 32) / 4)
        return 0;
    unsigned found = 0;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t offset = read_le32(data + 32 + i * 4);
        if (offset < 32 + count * 4 || offset > n - 8 || read_le32(data + offset + 4) > n - offset - 8)
            return 0;
        const uint8_t *p = data + offset;
        if (!signature && !memcmp(p, "SFI0", 4)) {
            /* DXC includes the shader requirements even with reflection
             * stripped. Reject unsupported optional instructions before
             * translation so one bad PSO cannot poison a working device. */
            enum { requires_wave_ops = 0x4000, requires_int64_ops = 0x8000 };
            if (read_le32(p + 4) != 8)
                return 0;
            uint32_t flags = read_le32(p + 8);
            if (((flags & requires_wave_ops) && !shader_ops.WaveOps) ||
                ((flags & requires_int64_ops) && !shader_ops.Int64ShaderOps))
                return 0;
        }
        int selected = signature ? !memcmp(p, "RTS0", 4)
                                 : (!memcmp(p, "SHDR", 4) || !memcmp(p, "SHEX", 4) || !memcmp(p, "DXIL", 4));
        found += selected;
    }
    return found == 1;
}
static HRESULT root_create(const request *r, struct slot *s, const uint8_t *payload, unsigned bytes) {
    if (!dxbc(payload, bytes, 1) || r->a[0] > 1)
        return E_INVALIDARG;
    ID3D12VersionedRootSignatureDeserializer *ds = NULL;
    TRY(vkd3d_create_versioned_root_signature_deserializer(
        payload, bytes, &IID_ID3D12VersionedRootSignatureDeserializer, (void **)&ds));
    const D3D12_VERSIONED_ROOT_SIGNATURE_DESC *d = NULL;
    HRESULT hr = ID3D12VersionedRootSignatureDeserializer_GetRootSignatureDescAtVersion(
        ds, D3D_ROOT_SIGNATURE_VERSION_1_1, &d);
    if (SUCCEEDED(hr))
        hr = d ? validate_signature(s, &d->Desc_1_1) : E_INVALIDARG;
    ID3D12VersionedRootSignatureDeserializer_Release(ds);
    if (FAILED(hr))
        return hr;
    /* Older guests only publish the first mapped constant buffer. Reject
     * signatures that would read stale data with such a guest. */
    if (!(r->a[1] & PW12_TABLE_CBVS))
        for (unsigned i = 0; i < s->param_count; ++i)
            if (s->layout.cbvs[i] & ~1u)
                return OUT_OF_SCOPE;
    return ID3D12Device_CreateRootSignature(device, r->a[0], payload, bytes, &IID_ID3D12RootSignature,
                                            (void **)&s->as.root);
}
static unsigned vertex_size(uint32_t format) {
    switch (format) {
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
        return 4;
    case DXGI_FORMAT_R32G32_FLOAT:
        return 8;
    case DXGI_FORMAT_R32G32B32_FLOAT:
        return 12;
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
        return 16;
    default:
        return 0;
    }
}
static int valid_blend_factor(unsigned factor, int alpha) {
    /* Dual-source blending requires another pixel output and a separate
     * hardware feature. Color factors are invalid for the alpha equation. */
    switch (factor) {
    case D3D12_BLEND_SRC_COLOR:
    case D3D12_BLEND_INV_SRC_COLOR:
    case D3D12_BLEND_DEST_COLOR:
    case D3D12_BLEND_INV_DEST_COLOR:
        return !alpha;
    case D3D12_BLEND_ZERO:
    case D3D12_BLEND_ONE:
    case D3D12_BLEND_SRC_ALPHA:
    case D3D12_BLEND_INV_SRC_ALPHA:
    case D3D12_BLEND_DEST_ALPHA:
    case D3D12_BLEND_INV_DEST_ALPHA:
    case D3D12_BLEND_SRC_ALPHA_SAT:
    case D3D12_BLEND_BLEND_FACTOR:
    case D3D12_BLEND_INV_BLEND_FACTOR:
        return 1;
    default:
        return 0;
    }
}
static HRESULT decode_blend(const uint8_t *bytes, D3D12_RENDER_TARGET_BLEND_DESC *rt) {
    struct pw12_blend b;
    memcpy(&b, bytes, sizeof(b));
    if (!valid_blend_factor(b.source, 0) || !valid_blend_factor(b.destination, 0) ||
        !valid_blend_factor(b.source_alpha, 1) || !valid_blend_factor(b.destination_alpha, 1) ||
        b.operation < D3D12_BLEND_OP_ADD || b.operation > D3D12_BLEND_OP_MAX ||
        b.operation_alpha < D3D12_BLEND_OP_ADD || b.operation_alpha > D3D12_BLEND_OP_MAX)
        return OUT_OF_SCOPE;
    rt->BlendEnable = TRUE;
    rt->SrcBlend = (D3D12_BLEND)b.source;
    rt->DestBlend = (D3D12_BLEND)b.destination;
    rt->BlendOp = (D3D12_BLEND_OP)b.operation;
    rt->SrcBlendAlpha = (D3D12_BLEND)b.source_alpha;
    rt->DestBlendAlpha = (D3D12_BLEND)b.destination_alpha;
    rt->BlendOpAlpha = (D3D12_BLEND_OP)b.operation_alpha;
    return S_OK;
}
/* D3D supplies 1 for an absent destination alpha. vkd3d swizzles
 * sampled BGRX to (r,g,b,1), but Vulkan stores the unused byte of an
 * attachment as ordinary A. Never depend on it in a color equation. */
static D3D12_BLEND opaque_blend(D3D12_BLEND factor) {
    if (factor == D3D12_BLEND_DEST_ALPHA)
        return D3D12_BLEND_ONE;
    if (factor == D3D12_BLEND_INV_DEST_ALPHA || factor == D3D12_BLEND_SRC_ALPHA_SAT)
        return D3D12_BLEND_ZERO;
    return factor;
}
typedef int (*pw12_shader_filter)(const uint32_t *, size_t, unsigned, uint32_t **, size_t *);
extern HRESULT pw12_create_graphics_variant(ID3D12Device *, const D3D12_GRAPHICS_PIPELINE_STATE_DESC *,
                                            pw12_shader_filter, unsigned, ID3D12PipelineState **);
static HRESULT pipeline_create(const request *r, struct slot *s, const uint8_t *payload, unsigned bytes,
                               enum pw12_axis axis) {
    struct slot *root = get(r->a[0], PW12_ROOT);
    if (!root || r->x > 1)
        return E_INVALIDARG;
    s->root = r->a[0];
    if (s->kind == PW12_COMPUTE) {
        if (root->registers.table || root->graphics_only || !dxbc(payload, bytes, 0))
            return E_INVALIDARG;
        D3D12_COMPUTE_PIPELINE_STATE_DESC p = {
            .pRootSignature = root->as.root, .CS = {payload, bytes}, .NodeMask = (UINT)r->x};
        return ID3D12Device_CreateComputePipelineState(device, &p, &IID_ID3D12PipelineState,
                                                       (void **)&s->as.pso);
    }
    unsigned extra = (r->a[5] & PW12_PSO_DEPTH) ? sizeof(struct pw12_depth) : 0;
    if (r->a[5] & PW12_PSO_BLEND)
        extra += sizeof(struct pw12_blend);
    if (r->a[5] & PW12_PSO_MRT)
        extra += sizeof(struct pw12_second_color);
    for (unsigned i = 0; i < root->param_count; ++i)
        if (root_param(root->param_type[i]))
            return OUT_OF_SCOPE;
    int depth_only = !r->a[1];
    if (depth_only &&
        (!(image_features & PW12_DEPTH_ONLY) || r->a[3] || r->a[7] || !(r->a[5] & PW12_PSO_DEPTH) ||
         (r->a[5] & (PW12_PSO_BLEND | PW12_PSO_INDEPENDENT_BLEND | PW12_PSO_MRT))))
        return E_INVALIDARG;
    if ((!depth_only && !valid_color(r->a[1])) || r->a[2] > bytes || r->a[3] > bytes - r->a[2] ||
        r->y > PW12_MAX_INPUT || r->y * sizeof(struct pw12_element) + extra != bytes - r->a[2] - r->a[3] ||
        !dxbc(payload, r->a[2], 0) || (!depth_only && !dxbc(payload + r->a[2], r->a[3], 0)) ||
        r->a[4] < D3D12_CULL_MODE_NONE || r->a[4] > D3D12_CULL_MODE_BACK ||
        (r->a[5] & ~(3u | PW12_PSO_DEPTH | PW12_PSO_BLEND | PW12_PSO_INDEPENDENT_BLEND | PW12_PSO_MRT |
                     PW12_PSO_POINT | PW12_PSO_LINE)) ||
        ((r->a[5] & PW12_PSO_POINT) && (r->a[5] & PW12_PSO_LINE)) || r->a[7] > 15)
        return E_INVALIDARG;
    /* Without native nullDescriptor an unchecked, dynamically indexed
     * array could read an uninitialized slot. Resolve the index expressions
     * once here and validate only those entries at each draw. */
    if (root->registers.table &&
        (!pw12_texture_indices(payload, r->a[2], 1, &root->registers, &s->samples) ||
         (!depth_only && !pw12_texture_indices(payload + r->a[2], r->a[3], 0, &root->registers, &s->samples))))
        return OUT_OF_SCOPE;
    s->format = r->a[1];
    D3D12_GRAPHICS_PIPELINE_STATE_DESC p = {.pRootSignature = root->as.root, .NodeMask = (UINT)r->x};
    const uint8_t *output_state = payload + bytes - extra;
    if (r->a[5] & PW12_PSO_DEPTH) {
        struct pw12_depth z;
        memcpy(&z, output_state, sizeof(z));
        if ((depth_only && !z.enabled) || z.format != DXGI_FORMAT_D32_FLOAT || z.enabled > 1 ||
            z.write_mask > D3D12_DEPTH_WRITE_MASK_ALL || z.comparison < D3D12_COMPARISON_FUNC_NEVER ||
            z.comparison > D3D12_COMPARISON_FUNC_ALWAYS)
            return E_INVALIDARG;
        s->depth_format = z.format;
        s->depth_writes = z.enabled && z.write_mask == D3D12_DEPTH_WRITE_MASK_ALL;
        p.DSVFormat = (DXGI_FORMAT)z.format;
        p.DepthStencilState.DepthEnable = z.enabled;
        p.DepthStencilState.DepthWriteMask = (D3D12_DEPTH_WRITE_MASK)z.write_mask;
        p.DepthStencilState.DepthFunc = (D3D12_COMPARISON_FUNC)z.comparison;
        output_state += sizeof(z);
    }
    p.BlendState.RenderTarget[0].RenderTargetWriteMask = (UINT8)r->a[7];
    if (r->a[5] & PW12_PSO_BLEND) {
        TRY(decode_blend(output_state, p.BlendState.RenderTarget));
        output_state += sizeof(struct pw12_blend);
    }
    p.BlendState.IndependentBlendEnable = (r->a[5] & PW12_PSO_INDEPENDENT_BLEND) != 0;
    if (r->a[5] & PW12_PSO_MRT) {
        struct pw12_second_color target;
        memcpy(&target, output_state, sizeof(target));
        if (!valid_color(target.format) || target.write_mask > 15 || target.enabled > 1)
            return E_INVALIDARG;
        s->second_format = target.format;
        p.RTVFormats[1] = (DXGI_FORMAT)target.format;
        D3D12_RENDER_TARGET_BLEND_DESC *rt = p.BlendState.RenderTarget + 1;
        if (p.BlendState.IndependentBlendEnable) {
            if (!pw_independent_blend())
                return OUT_OF_SCOPE;
            rt->RenderTargetWriteMask = (UINT8)target.write_mask;
            if (target.enabled)
                TRY(decode_blend((const uint8_t *)&target.blend, rt));
        } else
            *rt = p.BlendState.RenderTarget[0];
    }
    struct pw12_element elements[PW12_MAX_INPUT];
    D3D12_INPUT_ELEMENT_DESC inputs[PW12_MAX_INPUT] = {0};
    if (r->y) {
        memcpy(elements, payload + r->a[2] + r->a[3], (size_t)r->y * sizeof(*elements));
        unsigned cursor = 0;
        for (unsigned i = 0; i < r->y; ++i) {
            struct pw12_element *e = elements + i;
            unsigned n = vertex_size(e->format);
            if (n && !(format_caps(typed_caps, e->format) & PW12_CAP_VERTEX))
                return OUT_OF_SCOPE;
            if (!n || !e->semantic[0] || !memchr(e->semantic, 0, sizeof(e->semantic)) || e->slot || e->step ||
                e->classification != D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA || e->index > 31)
                return OUT_OF_SCOPE;
            unsigned offset = e->offset == D3D12_APPEND_ALIGNED_ELEMENT ? cursor : e->offset;
            if ((offset & 3) || offset > 2048 - n)
                return E_INVALIDARG;
            cursor = offset + n;
            if (cursor > s->element_end)
                s->element_end = cursor;
            inputs[i] =
                (D3D12_INPUT_ELEMENT_DESC){.SemanticName = e->semantic,
                                           .SemanticIndex = e->index,
                                           .Format = (DXGI_FORMAT)e->format,
                                           .AlignedByteOffset = offset,
                                           .InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA};
        }
        p.InputLayout = (D3D12_INPUT_LAYOUT_DESC){inputs, (UINT)r->y};
    }
    p.VS = (D3D12_SHADER_BYTECODE){payload, r->a[2]};
    if (!depth_only)
        p.PS = (D3D12_SHADER_BYTECODE){payload + r->a[2], r->a[3]};
    p.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    p.RasterizerState.CullMode = (D3D12_CULL_MODE)r->a[4];
    p.RasterizerState.FrontCounterClockwise = (r->a[5] & 1) != 0;
    p.RasterizerState.DepthClipEnable = (r->a[5] & 2) != 0;
    p.SampleMask = r->a[6];
    p.PrimitiveTopologyType = (r->a[5] & PW12_PSO_LINE)    ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE
                              : (r->a[5] & PW12_PSO_POINT) ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT
                                                           : D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    s->topology = p.PrimitiveTopologyType;
    p.NumRenderTargets = depth_only ? 0 : s->second_format ? 2 : 1;
    p.RTVFormats[0] = (DXGI_FORMAT)s->format;
    for (unsigned i = 0; i < p.NumRenderTargets; ++i) {
        unsigned required = PW12_CAP_RTV;
        D3D12_RENDER_TARGET_BLEND_DESC *rt = p.BlendState.RenderTarget + i;
        if (rt->BlendEnable) {
            required |= PW12_CAP_BLEND;
            if (opaque_color(p.RTVFormats[i])) {
                rt->SrcBlend = opaque_blend(rt->SrcBlend);
                rt->DestBlend = opaque_blend(rt->DestBlend);
            }
        }
        if ((format_caps(typed_caps, p.RTVFormats[i]) & required) != required)
            return OUT_OF_SCOPE;
    }
    if (p.NumRenderTargets == 2 && !p.BlendState.IndependentBlendEnable &&
        (p.BlendState.RenderTarget[0].SrcBlend != p.BlendState.RenderTarget[1].SrcBlend ||
         p.BlendState.RenderTarget[0].DestBlend != p.BlendState.RenderTarget[1].DestBlend)) {
        if (!pw_independent_blend())
            return OUT_OF_SCOPE;
        p.BlendState.IndependentBlendEnable = TRUE;
    }
    if (p.DSVFormat && !(format_caps(typed_caps, p.DSVFormat) & PW12_CAP_DEPTH))
        return OUT_OF_SCOPE;
    p.SampleDesc.Count = 1;
    if (axis) {
        HRESULT hr = pw12_create_graphics_variant(device, &p, pw12_atlas_shader, axis, &s->as.pso);
        return hr == E_NOTIMPL ? OUT_OF_SCOPE : hr;
    }
    TRY(ID3D12Device_CreateGraphicsPipelineState(device, &p, &IID_ID3D12PipelineState, (void **)&s->as.pso));
    /* Preserve only eligible pipeline descriptions. Compile a variant
     * on its first use, never once per texture or per draw. */
    if ((image_features & PW12_FOLDED_ATLAS) && root->atlas_sampler && !depth_only) {
        size_t charge = sizeof(struct atlas_pipelines) + bytes;
        if (can_charge(charge) && (s->atlases = calloc(1, charge))) {
            s->atlases->desc = *r;
            s->atlases->size = bytes;
            memcpy(s->atlases->payload, payload, bytes);
            s->bytes += charge;
            allocated += charge;
        }
    }
    /* A shared signature may declare b0 even when a particular pipeline
     * never reads a constant buffer in that stage. Keep every declared
     * binding for stages with CBV access or unavailable metadata. */
    VkShaderStageFlags required = pw12_constant_buffer_stages(s->as.pso);
    for (unsigned i = 0; i < root->param_count; ++i)
        if (root->cbv_stages[i] & required)
            s->cbv_mask |= 1u << i;
    return S_OK;
}
#include "host-upload.inc"
struct command_state {
    struct slot *pso, *graphics, *compute, *rtv, *second, *view_heap, *sampler_heap;
    struct table_state {
        unsigned index, last, image_serial;
        enum pw12_axis axis;
        int bound, pinned;
    } tables[PW12_MAX_PARAMETERS], compute_tables[PW12_MAX_PARAMETERS];
    enum pw12_axis draw_axis;
    unsigned image_serial;
    uint32_t constants[PW12_MAX_ROOT_WORDS];
    struct slot *graphics_cbv[PW12_MAX_PARAMETERS], *compute_buffers[PW12_MAX_PARAMETERS];
    struct slot *dsv;
    unsigned depth_read_only, rtv_format, second_format;
    struct slot *index_buffer, *vertex_buffer;
    unsigned vertex_offset, index_offset, index_size, index_step;
    unsigned viewport, scissor, topology, addresses, cbv_mask, vertex_size, vertex_stride;
    int predicated;
    const command *active_query;
    uint64_t constant_mask, compute_constant_mask;
    /* From promoted onward state belongs to the whole ExecuteCommandLists
     * call. Earlier fields describe bindings local to one direct list. */
    uint8_t promoted[PW12_MAX_OBJECTS];
    int geometry_copies;
    unsigned copy_bytes, dirty_queries, resolved;
    uint8_t query_changed[PW12_MAX_OBJECTS];
    unsigned job_count;
    struct index_job *jobs;
    unsigned scanned, indirect;
    uint64_t vertices, work;
};
static HRESULT prepare_atlas_draw(struct command_state *st) {
    struct atlas_pipelines *a = st->pso->atlases;
    unsigned sampler = st->graphics->atlas_sampler;
    if (!a || !sampler)
        return OUT_OF_SCOPE;
    if (sampler != UINT32_MAX) {
        /* use_table has validated the entire signature for this draw. */
        const struct pw12_sampler *s = st->sampler_heap->samplers + st->tables[sampler - 1].index;
        if (!atlas_sampler(s->filter, s->address_u, s->address_v))
            return OUT_OF_SCOPE;
    }
    ID3D12PipelineState **pso = &a->variants[st->draw_axis - 1];
    if (!*pso) {
        struct slot alternate = {.kind = PW12_GRAPHICS};
        TRY(pipeline_create(&a->desc, &alternate, a->payload, a->size, st->draw_axis));
        *pso = alternate.as.pso;
    }
    return S_OK;
}
/* A volatile constant buffer can be copied and transitioned after binding.
 * Check its read state on each draw/dispatch, including implicitly promoted
 * COMMON buffers and multiple uses of the same root argument. */
static int use_constants(struct slot *const *buffers, uint32_t mask, struct command_state *st,
                         uint32_t *states) {
    while (mask) {
        struct slot *buffer = buffers[__builtin_ctz(mask)];
        if (!buffer ||
            !implicit_use(buffer, states, st->promoted, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER))
            return 0;
        mask &= mask - 1;
    }
    return 1;
}
static HRESULT use_table(struct command_state *st, struct batch *b, uint32_t *states, unsigned param,
                         bool compute) {
    const struct slot *root = compute ? st->compute : st->graphics;
    /* The pipeline has no pixel stage. A table visible only to that
     * stage cannot be read, even if it contains explicit nulls. Verify
     * it normally after a switch to a pipeline with a pixel stage. */
    if (!compute && !st->pso->format && (root->pixel_tables & (1u << param)))
        return S_OK;
    struct table_state *table = compute ? &st->compute_tables[param] : &st->tables[param];
    unsigned count = root->table_count[param];
    int sampler = !!(root->sampler_tables & (1u << param));
    struct slot *heap = sampler ? st->sampler_heap : st->view_heap;
    if (!table->bound || !heap)
        return E_INVALIDARG;
    if (table->axis && compute)
        return OUT_OF_SCOPE;
    if (table->axis)
        st->draw_axis = table->axis;
    unsigned cbvs = root->layout.cbvs[param], uavs = root->table_uavs[param];
    for (unsigned bits = cbvs; bits; bits &= bits - 1) {
        struct slot *buffer = view_resource(heap->views[table->index + __builtin_ctz(bits)]);
        if (!buffer || !implicit_use(buffer, states, st->promoted, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER))
            return E_INVALIDARG;
    }
    /* No descriptor writes can interleave a serialized recording. Check
     * every bounded image at first use and again after image barriers.
     * Changing just a material index or CBV never rescans the SRV array. */
    if (!sampler && (!table->pinned || table->image_serial != st->image_serial)) {
        for (unsigned i = 0; i < count; ++i) {
            unsigned bit = i < PW12_MASK_SLOTS ? 1u << i : 0;
            if (cbvs & bit)
                continue;
            uint32_t access = (uavs & bit) ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS
                              : compute   ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
                                          : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            struct slot *view = view_resource(heap->views[table->index + i]);
            if (!view || view->kind != PW12_IMAGE || !image_use(view, states, st->promoted, access))
                return E_INVALIDARG;
        }
        table->image_serial = st->image_serial;
    }
    if (count && !table->pinned) {
        if (b->view_count >= PW12_MAX_COMMANDS)
            return OUT_OF_SCOPE;
        b->views[b->view_count].heap = heap - slots;
        b->views[b->view_count].index = table->index;
        b->views[b->view_count++].count = count;
        table->pinned = 1;
    }
    if (!(root->registers.table & (1u << param)))
        return S_OK;
    /* Dynamic accesses use the current root constants. Avoid scanning
     * or locking unused portions of a potentially large descriptor heap. */
    const struct pw12_samples *samples = &st->pso->samples;
    for (unsigned i = 0; i < samples->count; ++i) {
        int word = samples->index[i].word;
        uint64_t address = (uint64_t)table->index + count + samples->index[i].offset;
        if (word >= 0)
            address += st->constants[word];
        if (address >= heap->w)
            return E_INVALIDARG;
        struct slot *view = view_resource(heap->views[address]);
        if (!view || view->kind != PW12_IMAGE || pw12_is_uav(heap->views[address]) ||
            !image_use(view, states, st->promoted, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE))
            return E_INVALIDARG;
        if (view->axis)
            return OUT_OF_SCOPE;
        b->pinned[view - slots] = 1;
        if (table->last == address)
            continue;
        if (b->view_count >= PW12_MAX_COMMANDS)
            return OUT_OF_SCOPE;
        b->views[b->view_count].heap = heap - slots;
        b->views[b->view_count].index = table->last = address;
        b->views[b->view_count++].count = 1;
    }
    return S_OK;
}
#include "host-query.inc"
#include "host-indirect.inc"
static HRESULT validate_command(const command *c, struct command_state *st, struct batch *b, uint32_t *states) {
    struct slot *s = get(c->id, 0);
    struct slot *other = get(c->other, 0);
    bool indirect = c->op == PW12_EXECUTE_INDIRECT;
    if (indirect)
        TRY(check_indirect(c, s, other, st, b, states));
    unsigned action = indirect ? c->aux : c->op;
    switch (action) {
    case PW12_UAV_BARRIER:
        if (!c->id)
            return S_OK;
        if (!s || (s->kind != PW12_BUFFER && !(s->kind == PW12_IMAGE && pw12_is_storage(s->image_kind))))
            return E_INVALIDARG;
        break;
    case PW12_ALIAS_BARRIER:
        if ((c->id && (!s || !s->backing_id)) || (c->other && (!other || !other->backing_id)))
            return E_INVALIDARG;
        if (s)
            b->pinned[s - slots] = 1;
        if (other)
            b->pinned[other - slots] = 1;
        return S_OK;
    case PW12_SET_PREDICATION:
        return check_predicate(c, s, st, b, states);
    case PW12_BEGIN_QUERY:
    case PW12_END_QUERY:
    case PW12_RESOLVE_QUERY:
        return check_query(c, s, other, st, b, states);
    case PW12_PSO:
        if (!s || (s->kind != PW12_GRAPHICS && s->kind != PW12_COMPUTE))
            return E_INVALIDARG;
        st->pso = s;
        break;
    case PW12_ROOT_GFX:
    case PW12_ROOT_CS:
        if (!s || s->kind != PW12_ROOT)
            return E_INVALIDARG;
        if (c->op == PW12_ROOT_GFX) {
            if (st->graphics != s) {
                memset(st->tables, 0, sizeof(st->tables));
                st->constant_mask = 0;
                st->cbv_mask = 0;
            }
            st->graphics = s;
        } else {
            if (st->compute != s) {
                st->addresses = 0;
                st->compute_constant_mask = 0;
                memset(st->compute_tables, 0, sizeof(st->compute_tables));
            }
            st->compute = s;
        }
        break;
    case PW12_VIEWPORT: {
        float depths[2];
        memcpy(depths, c->a, sizeof(depths));
        for (unsigned i = 0; i < 4; ++i)
            if (!isfinite(c->rgba[i]) || fabsf(c->rgba[i]) > 16384)
                return E_INVALIDARG;
        if (c->rgba[2] <= 0 || c->rgba[3] <= 0 ||
            !(depths[0] >= 0 && depths[0] <= 1 && depths[1] >= 0 && depths[1] <= 1))
            return E_INVALIDARG;
        st->viewport = 1;
        return S_OK;
    }
    case PW12_SCISSOR:
        if ((LONG)c->a[0] > (LONG)c->a[2] || (LONG)c->a[1] > (LONG)c->a[3])
            return E_INVALIDARG;
        st->scissor = 1;
        return S_OK;
    case PW12_TOPOLOGY:
        switch (c->a[0]) {
        case D3D_PRIMITIVE_TOPOLOGY_POINTLIST:
            st->topology = D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
            break;
        case D3D_PRIMITIVE_TOPOLOGY_LINELIST:
        case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP:
            st->topology = D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
            break;
        case D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST:
        case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP:
            st->topology = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            break;
        default:
            return OUT_OF_SCOPE;
        }
        return S_OK;
    case PW12_SET_HEAP:
        if ((c->id && (!s || s->kind != PW12_HEAP || !s->views)) ||
            (c->other && (!other || other->kind != PW12_HEAP || !other->samplers)))
            return E_INVALIDARG;
        if (st->view_heap != s || st->sampler_heap != other) {
            memset(st->tables, 0, sizeof(st->tables));
            memset(st->compute_tables, 0, sizeof(st->compute_tables));
        }
        st->view_heap = s;
        st->sampler_heap = other;
        if (s)
            b->pinned[s - slots] = 1;
        if (other)
            b->pinned[other - slots] = 1;
        return S_OK;
    case PW12_ROOT_CONSTANTS:
    case PW12_COMPUTE_CONSTANTS: {
        bool compute = c->op == PW12_COMPUTE_CONSTANTS;
        const struct slot *root = compute ? st->compute : st->graphics;
        if (!root || c->id >= root->param_count || !c->aux || c->aux > sizeof(c->a) / sizeof(*c->a) ||
            c->other > root->constant_size[c->id] || c->aux > root->constant_size[c->id] - c->other)
            return E_INVALIDARG;
        unsigned start = root->constant_start[c->id] + c->other;
        if (!compute && root->registers.table)
            memcpy(st->constants + start, c->a, c->aux * sizeof(*c->a));
        uint64_t *mask = compute ? &st->compute_constant_mask : &st->constant_mask;
        *mask |= ((1ull << c->aux) - 1) << start;
        return S_OK;
    }
    case PW12_SET_TABLE:
    case PW12_SET_COMPUTE_TABLE: {
        bool compute = c->op == PW12_SET_COMPUTE_TABLE;
        const struct slot *root = compute ? st->compute : st->graphics;
        unsigned param = c->a[0];
        if (!s || !root || param >= root->param_count || !(root->table_mask & (1u << param)) ||
            c->aux >= s->w || root->table_count[param] > s->w - c->aux)
            return E_INVALIDARG;
        int sampler = !!(root->sampler_tables & (1u << param));
        if (s != (sampler ? st->sampler_heap : st->view_heap))
            return E_INVALIDARG;
        struct table_state *table = compute ? &st->compute_tables[param] : &st->tables[param];
        *table = (struct table_state){.index = c->aux, .last = UINT32_MAX, .bound = 1};
        for (unsigned i = 0; i < root->table_count[param]; ++i) {
            if (sampler) {
                if (!s->samplers[c->aux + i].address_u)
                    return E_INVALIDARG;
                continue;
            }
            struct pw12_range binding = s->views[c->aux + i];
            struct slot *view = view_resource(binding);
            unsigned bit = i < PW12_MASK_SLOTS ? 1u << i : 0;
            int cbv = !!(root->layout.cbvs[param] & bit);
            int uav = !!(root->table_uavs[param] & bit);
            if (!cbv && !uav && null_texture_view(binding))
                continue;
            if (!view || cbv != constant_resource(view) || uav != pw12_is_uav(binding) ||
                (view->kind == PW12_IMAGE && view->format == DXGI_FORMAT_D32_FLOAT))
                return E_INVALIDARG;
            if (!cbv && view->axis)
                table->axis = view->axis;
            b->pinned[view - slots] = 1;
        }
        break;
    }
    case PW12_STENCIL_REF:
        return c->id || c->other ? E_INVALIDARG : S_OK;
    case PW12_BLEND_FACTOR:
        for (unsigned i = 0; i < 4; ++i)
            if (!isfinite(c->rgba[i]))
                return E_INVALIDARG;
        return S_OK;
    case PW12_CLEAR_DEPTH:
        if (!s || s->kind != PW12_IMAGE || s->image_kind != PW12_DEPTH || !other || other->kind != PW12_HEAP ||
            other->heap_type != D3D12_DESCRIPTOR_HEAP_TYPE_DSV || c->aux >= other->w ||
            states[s - slots] != D3D12_RESOURCE_STATE_DEPTH_WRITE || !isfinite(c->rgba[0]) || c->rgba[0] < 0 ||
            c->rgba[0] > 1)
            return E_INVALIDARG;
        b->pinned[other - slots] = 1;
        break;
    case PW12_RTV_PAIR:
    case PW12_RTV:
        st->second = NULL;
        st->second_format = DXGI_FORMAT_UNKNOWN;
        st->dsv = NULL;
        st->depth_read_only = 0;
        if (!c->id) {
            if (c->op != PW12_RTV || c->other || c->aux || c->a[4])
                return E_INVALIDARG;
        } else if (!s || s->kind != PW12_IMAGE || !color_view(s->format, c->a[4]) ||
                   !pw12_is_target(s->image_kind) || !other ||
                   other->kind != PW12_HEAP || other->heap_type != D3D12_DESCRIPTOR_HEAP_TYPE_RTV ||
                   c->aux >= other->w)
            return E_INVALIDARG;
        if (c->op == PW12_RTV_PAIR) {
            struct slot *t = get(c->second.image, PW12_IMAGE), *h = get(c->second.heap, PW12_HEAP);
            if (!t || !color_view(t->format, c->a[5]) || !pw12_is_target(t->image_kind) ||
                t == s || t->w != s->w || t->h != s->h ||
                !h || h->heap_type != D3D12_DESCRIPTOR_HEAP_TYPE_RTV || c->second.index >= h->w ||
                (h == other && c->second.index == c->aux))
                return E_INVALIDARG;
            st->second = t;
            st->second_format = color_view(t->format, c->a[5]);
            b->pinned[t - slots] = b->pinned[h - slots] = 1;
        }
        if (c->a[0]) {
            struct slot *d = get(c->a[0], PW12_IMAGE), *h = get(c->a[1], PW12_HEAP);
            if (!d || d->image_kind != PW12_DEPTH || (s && (d->w != s->w || d->h != s->h)) || !h ||
                h->heap_type != D3D12_DESCRIPTOR_HEAP_TYPE_DSV || c->a[2] >= h->w || c->a[3] > 1)
                return E_INVALIDARG;
            st->dsv = d;
            st->depth_read_only = c->a[3];
            b->pinned[d - slots] = b->pinned[h - slots] = 1;
        }
        st->rtv = s;
        st->rtv_format = s ? color_view(s->format, c->a[4]) : DXGI_FORMAT_UNKNOWN;
        if (!s)
            return S_OK;
        b->pinned[other - slots] = 1;
        break;
    case PW12_VERTEX_BUFFER:
        if (!s || (s->kind != PW12_UPLOAD && s->kind != PW12_GEOMETRY) || c->offset > s->w ||
            c->a[0] > s->w - c->offset || !c->a[1] || c->a[1] > 2048)
            return E_INVALIDARG;
        st->vertex_buffer = s;
        st->vertex_offset = (unsigned)c->offset;
        st->vertex_size = c->a[0];
        st->vertex_stride = c->a[1];
        break;
    case PW12_INDEX_BUFFER: {
        if (!c->id) {
            st->index_buffer = NULL;
            return c->offset || c->a[0] || c->a[1] ? E_INVALIDARG : S_OK;
        }
        unsigned step = c->a[1] == DXGI_FORMAT_R16_UINT ? 2 : c->a[1] == DXGI_FORMAT_R32_UINT ? 4 : 0;
        if (!s || (s->kind != PW12_UPLOAD && s->kind != PW12_GEOMETRY) || !step || c->offset >= s->w ||
            c->offset % step || c->a[0] > s->w - c->offset)
            return E_INVALIDARG;
        st->index_buffer = s;
        st->index_offset = (unsigned)c->offset;
        st->index_size = c->a[0];
        st->index_step = step;
        break;
    }
    case PW12_DRAW_INDEXED:
    case PW12_DRAW:
        if (!st->pso || st->pso->kind != PW12_GRAPHICS || !st->graphics ||
            get(st->pso->root, PW12_ROOT) != st->graphics || st->rtv_format != st->pso->format ||
            (st->rtv && states[st->rtv - slots] != D3D12_RESOURCE_STATE_RENDER_TARGET) || !st->viewport ||
            !st->scissor || st->topology != st->pso->topology)
            return E_INVALIDARG;
        if (st->second_format != st->pso->second_format ||
            (st->second && states[st->second - slots] != D3D12_RESOURCE_STATE_RENDER_TARGET))
            return E_INVALIDARG;
        if ((st->dsv ? DXGI_FORMAT_D32_FLOAT : DXGI_FORMAT_UNKNOWN) != st->pso->depth_format)
            return E_INVALIDARG;
        if (st->dsv) {
            unsigned expected =
                st->depth_read_only ? D3D12_RESOURCE_STATE_DEPTH_READ : D3D12_RESOURCE_STATE_DEPTH_WRITE;
            if (states[st->dsv - slots] != expected || (st->depth_read_only && st->pso->depth_writes))
                return E_INVALIDARG;
        }
        if ((st->cbv_mask & st->pso->cbv_mask) != st->pso->cbv_mask ||
            !use_constants(st->graphics_cbv, st->pso->cbv_mask, st, states) ||
            st->constant_mask !=
                (st->graphics->constant_words ? UINT64_MAX >> (64 - st->graphics->constant_words) : 0))
            return E_INVALIDARG;
        st->draw_axis = PW12_LINEAR;
        for (uint32_t mask = st->graphics->table_mask; mask; mask &= mask - 1)
            TRY(use_table(st, b, states, __builtin_ctz(mask), false));
        if (st->draw_axis)
            TRY(prepare_atlas_draw(st));
        struct index_job job = {.draw = c,
                                .vertex = st->vertex_buffer,
                                .vertex_start = st->vertex_offset,
                                .stride = st->vertex_stride,
                                .element_end = st->pso->element_end};
        if (job.element_end) {
            if (!job.stride || job.element_end > st->vertex_size ||
                !implicit_use(job.vertex, states, st->promoted,
                              D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER))
                return E_INVALIDARG;
            job.vertices = 1 + (st->vertex_size - job.element_end) / job.stride;
        }
        if (action == PW12_DRAW_INDEXED) {
            if (!st->index_buffer ||
                !implicit_use(st->index_buffer, states, st->promoted, D3D12_RESOURCE_STATE_INDEX_BUFFER))
                return E_INVALIDARG;
            job.buffer = st->index_buffer;
            job.begin = st->index_offset;
            job.step = st->index_step;
            job.count = st->index_size / job.step;
        }
        if (indirect) {
            st->jobs[st->job_count++] = job;
            return S_OK;
        }
        TRY(charge_draw(st, c->a));
        if (job.buffer) {
            if (!c->a[0] || !c->a[1] || (uint64_t)c->a[2] + c->a[0] > job.count)
                return E_INVALIDARG;
            job.begin += c->a[2] * job.step;
            job.count = c->a[0];
            job.base = (int32_t)c->a[3];
            if (job.element_end || job.buffer->kind == PW12_GEOMETRY)
                st->jobs[st->job_count++] = job;
        } else if (job.element_end && c->a[0]) {
            if ((uint64_t)c->a[0] + c->a[2] > job.vertices)
                return E_INVALIDARG;
            if (job.vertex->kind == PW12_GEOMETRY)
                st->jobs[st->job_count++] = job;
        }
        return S_OK;
    case PW12_ROOT_CBV: {
        unsigned index = c->a[0];
        struct slot *root = c->a[1] ? st->compute : st->graphics;
        if (c->a[1] > 1 || !root || index >= root->param_count || !(root->cbv_mask & (1u << index)) || !s ||
            c->offset >= s->w || c->offset % PW12_CBV_ALIGNMENT)
            return E_INVALIDARG;
        if (!constant_resource(s))
            return OUT_OF_SCOPE;
        if (c->a[1]) {
            st->compute_buffers[index] = s;
            st->addresses |= 1u << index;
        } else {
            st->graphics_cbv[index] = s;
            st->cbv_mask |= 1u << index;
        }
        break;
    }
    case PW12_ADDRESS: {
        unsigned index = c->a[0], kind = c->a[1];
        if (!st->compute || !root_param(kind) || index >= st->compute->param_count ||
            kind != st->compute->param_type[index] || !s || c->offset >= s->w || (c->offset & 3u))
            return E_INVALIDARG;
        if (kind == D3D12_ROOT_PARAMETER_TYPE_SRV &&
            (s->deny_srv || (s->kind != PW12_UPLOAD && s->kind != PW12_GEOMETRY && s->kind != PW12_BUFFER)))
            return OUT_OF_SCOPE;
        if (kind == D3D12_ROOT_PARAMETER_TYPE_UAV && s->kind != PW12_BUFFER)
            return OUT_OF_SCOPE;
        st->compute_buffers[index] = s;
        st->addresses |= 1u << index;
        break;
    }
    case PW12_DISPATCH:
        if (!st->pso || st->pso->kind != PW12_COMPUTE || !st->compute ||
            get(st->pso->root, PW12_ROOT) != st->compute ||
            (st->addresses | st->compute->table_mask | st->compute->constant_params) !=
                (1u << st->compute->param_count) - 1u ||
            st->compute_constant_mask !=
                (st->compute->constant_words ? UINT64_MAX >> (64 - st->compute->constant_words) : 0) ||
            !use_constants(st->compute_buffers, st->compute->cbv_mask, st, states))
            return E_INVALIDARG;
        /* A root descriptor can be bound before a transition. Validate its
         * live access at each dispatch, including an intervening barrier. */
        for (unsigned i = 0; i < st->compute->param_count; ++i) {
            if (st->compute->constant_params & (1u << i))
                continue;
            if (st->compute->table_mask & (1u << i)) {
                TRY(use_table(st, b, states, i, true));
                continue;
            }
            struct slot *buf = st->compute_buffers[i];
            if (!buf)
                return E_INVALIDARG;
            if ((st->compute->cbv_mask & (1u << i)) || buf->kind == PW12_UPLOAD)
                continue;
            uint32_t access = st->compute->param_type[i] == D3D12_ROOT_PARAMETER_TYPE_SRV
                                  ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
                                  : D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            if (!implicit_use(buf, states, st->promoted, access))
                return E_INVALIDARG;
        }
        if (indirect) {
            st->jobs[st->job_count++] = (struct index_job){.draw = c};
            return S_OK;
        }
        return charge_dispatch(st, c->a);
    case PW12_COPY_BUFFER:
        if (!s || !other || !c->a[0] || c->offset > s->w || c->a[0] > s->w - c->offset || c->a[1] > other->w ||
            c->a[0] > other->w - c->a[1])
            return E_INVALIDARG;
        if (other->kind == PW12_GEOMETRY) {
            if (s == other ||
                (s->kind != PW12_UPLOAD &&
                 (s->kind != PW12_GEOMETRY ||
                  !implicit_use(s, states, st->promoted, D3D12_RESOURCE_STATE_COPY_SOURCE))) ||
                !implicit_use(other, states, st->promoted, D3D12_RESOURCE_STATE_COPY_DEST))
                return E_INVALIDARG;
            if (c->a[0] > PW12_MAX_UPLOAD - st->copy_bytes)
                return OUT_OF_SCOPE;
            st->copy_bytes += c->a[0];
            st->geometry_copies = 1;
        } else if (other->kind == PW12_BUFFER) {
            if (s == other || !implicit_use(other, states, st->promoted, D3D12_RESOURCE_STATE_COPY_DEST) ||
                (s->kind != PW12_UPLOAD &&
                 ((s->kind != PW12_GEOMETRY && s->kind != PW12_BUFFER) ||
                  !implicit_use(s, states, st->promoted, D3D12_RESOURCE_STATE_COPY_SOURCE))))
                return E_INVALIDARG;
            if (s->kind == PW12_GEOMETRY)
                st->geometry_copies = 1;
            if (c->a[0] > PW12_MAX_UPLOAD - st->copy_bytes)
                return OUT_OF_SCOPE;
            st->copy_bytes += c->a[0];
        } else if (other->kind != PW12_READBACK)
            return E_INVALIDARG;
        else if (s->kind == PW12_GEOMETRY) {
            if (!implicit_use(s, states, st->promoted, D3D12_RESOURCE_STATE_COPY_SOURCE))
                return E_INVALIDARG;
            st->geometry_copies = 1;
        } else if (s->kind != PW12_UPLOAD &&
                   (s->kind != PW12_BUFFER ||
                    !implicit_use(s, states, st->promoted, D3D12_RESOURCE_STATE_COPY_SOURCE)))
            return E_INVALIDARG;
        b->pinned[other - slots] = 1;
        break;
    default:
        return E_INVALIDARG;
    }
    b->pinned[s - slots] = 1;
    return S_OK;
}
/* RTV and DSV descriptors are consumed during recording. The packet keeps
 * the resource and view selected at recording time, so subsequent rewrites
 * of the same CPU descriptor do not change an already closed list. */
static D3D12_CPU_DESCRIPTOR_HANDLE attachment_handle(uint32_t heap_id, unsigned index) {
    struct slot *heap = get(heap_id, PW12_HEAP);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu;
    heap->as.heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(heap->as.heap, &cpu);
    cpu.ptr += index * ID3D12Device_GetDescriptorHandleIncrementSize(device, heap->heap_type);
    return cpu;
}
static D3D12_CPU_DESCRIPTOR_HANDLE color_handle(struct slot *image, uint32_t heap_id, unsigned index,
                                                unsigned format) {
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = attachment_handle(heap_id, index);
    D3D12_RENDER_TARGET_VIEW_DESC desc = {.Format = (DXGI_FORMAT)format,
                                          .ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D};
    ID3D12Device_CreateRenderTargetView(device, image->as.resource, format ? &desc : NULL, cpu);
    return cpu;
}
static D3D12_CPU_DESCRIPTOR_HANDLE depth_handle(struct slot *image, uint32_t heap_id, unsigned index,
                                                unsigned read_only) {
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = attachment_handle(heap_id, index);
    D3D12_DEPTH_STENCIL_VIEW_DESC desc = {.Format = DXGI_FORMAT_D32_FLOAT,
                                          .ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D,
                                          .Flags =
                                              read_only ? D3D12_DSV_FLAG_READ_ONLY_DEPTH : D3D12_DSV_FLAG_NONE};
    ID3D12Device_CreateDepthStencilView(device, image->as.resource, &desc, cpu);
    return cpu;
}
static void emit_command(ID3D12GraphicsCommandList *list, const command *c) {
    struct slot *s = get(c->id, 0);
    switch (c->op) {
    case PW12_EXECUTE_INDIRECT:
        emit_indirect(list, c, s);
        break;
    case PW12_UAV_BARRIER: {
        D3D12_RESOURCE_BARRIER barrier = {.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV,
                                          .UAV = {.pResource = s ? s->as.resource : NULL}};
        ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &barrier);
        break;
    }
    case PW12_ALIAS_BARRIER: {
        struct slot *before = get(c->other, PW12_IMAGE);
        D3D12_RESOURCE_BARRIER barrier = {.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING,
                                          .Aliasing = {.pResourceBefore = before ? before->as.resource : NULL,
                                                       .pResourceAfter = s ? s->as.resource : NULL}};
        ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &barrier);
        break;
    }
    case PW12_SET_PREDICATION:
        ID3D12GraphicsCommandList_SetPredication(list, s ? s->as.resource : NULL, c->offset, c->aux);
        break;
    case PW12_BEGIN_QUERY:
        ID3D12GraphicsCommandList_BeginQuery(list, s->as.queries, c->aux, c->a[0]);
        break;
    case PW12_END_QUERY:
        ID3D12GraphicsCommandList_EndQuery(list, s->as.queries, c->aux, c->a[0]);
        break;
    case PW12_RESOLVE_QUERY:
        ID3D12GraphicsCommandList_ResolveQueryData(list, s->as.queries, c->aux, c->a[0], c->a[1],
                                                   get(c->other, 0)->as.resource, c->offset);
        break;
    case PW12_PSO:
        ID3D12GraphicsCommandList_SetPipelineState(list, s->as.pso);
        break;
    case PW12_ROOT_GFX:
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(list, s->as.root);
        break;
    case PW12_ROOT_CS:
        ID3D12GraphicsCommandList_SetComputeRootSignature(list, s->as.root);
        break;
    case PW12_VIEWPORT: {
        D3D12_VIEWPORT vp = {c->rgba[0], c->rgba[1], c->rgba[2], c->rgba[3]};
        memcpy(&vp.MinDepth, c->a, 2 * sizeof(float));
        ID3D12GraphicsCommandList_RSSetViewports(list, 1, &vp);
        break;
    }
    case PW12_SCISSOR: {
        /* D3D12 rectangles use signed coordinates. Vulkan requires
         * nonnegative offsets and signed-safe offset + extent. Intersect
         * with the largest target before subtracting, including empty clips. */
        LONG edge[4];
        for (unsigned i = 0; i < 4; ++i) {
            LONG x = (LONG)c->a[i];
            edge[i] = x<0 ? 0 : x>(LONG) PW12_MAX_DIMENSION ? (LONG)PW12_MAX_DIMENSION : x;
        }
        D3D12_RECT sc = {edge[0], edge[1], edge[2], edge[3]};
        ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &sc);
        break;
    }
    case PW12_TOPOLOGY:
        ID3D12GraphicsCommandList_IASetPrimitiveTopology(list, (D3D12_PRIMITIVE_TOPOLOGY)c->a[0]);
        break;
    case PW12_SET_HEAP: {
        ID3D12DescriptorHeap *heaps[2];
        unsigned n = 0;
        if (s)
            heaps[n++] = s->as.heap;
        if (c->other)
            heaps[n++] = get(c->other, PW12_HEAP)->as.heap;
        ID3D12GraphicsCommandList_SetDescriptorHeaps(list, n, heaps);
        break;
    }
    case PW12_ROOT_CONSTANTS:
        ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(list, c->id, c->aux, c->a, c->other);
        break;
    case PW12_COMPUTE_CONSTANTS:
        ID3D12GraphicsCommandList_SetComputeRoot32BitConstants(list, c->id, c->aux, c->a, c->other);
        break;
    case PW12_SET_TABLE:
    case PW12_SET_COMPUTE_TABLE: {
        D3D12_GPU_DESCRIPTOR_HANDLE gpu;
        s->as.heap->lpVtbl->GetGPUDescriptorHandleForHeapStart(s->as.heap, &gpu);
        gpu.ptr += (uint64_t)c->aux * ID3D12Device_GetDescriptorHandleIncrementSize(device, s->heap_type);
        if (c->op == PW12_SET_COMPUTE_TABLE)
            ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(list, c->a[0], gpu);
        else
            ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(list, c->a[0], gpu);
        break;
    }
    case PW12_STENCIL_REF:
        ID3D12GraphicsCommandList_OMSetStencilRef(list, c->a[0]);
        break;
    case PW12_BLEND_FACTOR:
        ID3D12GraphicsCommandList_OMSetBlendFactor(list, c->rgba);
        break;
    case PW12_CLEAR_DEPTH: {
        D3D12_CPU_DESCRIPTOR_HANDLE dsv = depth_handle(s, c->other, c->aux, 0);
        ID3D12GraphicsCommandList_ClearDepthStencilView(list, dsv, D3D12_CLEAR_FLAG_DEPTH, c->rgba[0], 0, 0,
                                                        NULL);
        break;
    }
    case PW12_RTV_PAIR:
    case PW12_RTV: {
        D3D12_CPU_DESCRIPTOR_HANDLE rtv[2], dsv;
        unsigned count = c->op == PW12_RTV_PAIR ? 2 : s ? 1 : 0;
        if (s)
            rtv[0] = color_handle(s, c->other, c->aux, c->a[4]);
        if (c->op == PW12_RTV_PAIR)
            rtv[1] = color_handle(get(c->second.image, PW12_IMAGE), c->second.heap, c->second.index, c->a[5]);
        if (c->a[0])
            dsv = depth_handle(get(c->a[0], PW12_IMAGE), c->a[1], c->a[2], c->a[3]);
        ID3D12GraphicsCommandList_OMSetRenderTargets(list, count, count ? rtv : NULL, FALSE,
                                                     c->a[0] ? &dsv : NULL);
        break;
    }
    case PW12_VERTEX_BUFFER: {
        D3D12_VERTEX_BUFFER_VIEW view = {ID3D12Resource_GetGPUVirtualAddress(s->as.resource) + c->offset,
                                         c->a[0], c->a[1]};
        ID3D12GraphicsCommandList_IASetVertexBuffers(list, 0, 1, &view);
        break;
    }
    case PW12_INDEX_BUFFER: {
        if (!s) {
            ID3D12GraphicsCommandList_IASetIndexBuffer(list, NULL);
            break;
        }
        D3D12_INDEX_BUFFER_VIEW view = {ID3D12Resource_GetGPUVirtualAddress(s->as.resource) + c->offset,
                                        c->a[0], (DXGI_FORMAT)c->a[1]};
        ID3D12GraphicsCommandList_IASetIndexBuffer(list, &view);
        break;
    }
    case PW12_DRAW_INDEXED:
        ID3D12GraphicsCommandList_DrawIndexedInstanced(list, c->a[0], c->a[1], c->a[2], (int32_t)c->a[3],
                                                       c->a[4]);
        break;
    case PW12_DRAW:
        ID3D12GraphicsCommandList_DrawInstanced(list, c->a[0], c->a[1], c->a[2], c->a[3]);
        break;
    case PW12_ROOT_CBV: {
        D3D12_GPU_VIRTUAL_ADDRESS address = ID3D12Resource_GetGPUVirtualAddress(s->as.resource) + c->offset;
        if (c->a[1])
            ID3D12GraphicsCommandList_SetComputeRootConstantBufferView(list, c->a[0], address);
        else
            ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(list, c->a[0], address);
        break;
    }
    case PW12_ADDRESS: {
        D3D12_GPU_VIRTUAL_ADDRESS address = ID3D12Resource_GetGPUVirtualAddress(s->as.resource) + c->offset;
        if (c->a[1] == D3D12_ROOT_PARAMETER_TYPE_SRV)
            ID3D12GraphicsCommandList_SetComputeRootShaderResourceView(list, c->a[0], address);
        else
            ID3D12GraphicsCommandList_SetComputeRootUnorderedAccessView(list, c->a[0], address);
        break;
    }
    case PW12_DISPATCH:
        ID3D12GraphicsCommandList_Dispatch(list, c->a[0], c->a[1], c->a[2]);
        break;
    case PW12_COPY_BUFFER:
        ID3D12GraphicsCommandList_CopyBufferRegion(list, get(c->other, 0)->as.resource, c->a[1], s->as.resource,
                                                   c->offset, c->a[0]);
        break;
    }
}
