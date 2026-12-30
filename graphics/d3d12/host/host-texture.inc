/* Root signatures may reach us precompiled or through either public
 * serializer. Validate the same supported profile after deserialization. */
static int root_param(unsigned kind) {
    return kind == D3D12_ROOT_PARAMETER_TYPE_SRV || kind == D3D12_ROOT_PARAMETER_TYPE_UAV;
}
static int valid_sampler(const D3D12_STATIC_SAMPLER_DESC *s) {
    return s && /* Point and linear are independent at minification, magnification and mip selection. */
           !((unsigned)s->Filter & ~(unsigned)D3D12_FILTER_MIN_MAG_MIP_LINEAR) &&
           s->AddressU >= D3D12_TEXTURE_ADDRESS_MODE_WRAP && s->AddressU <= D3D12_TEXTURE_ADDRESS_MODE_BORDER &&
           s->AddressV >= D3D12_TEXTURE_ADDRESS_MODE_WRAP && s->AddressV <= D3D12_TEXTURE_ADDRESS_MODE_BORDER &&
           s->AddressW >= D3D12_TEXTURE_ADDRESS_MODE_WRAP && s->AddressW <= D3D12_TEXTURE_ADDRESS_MODE_BORDER &&
           /* NONE (0) is valid for non-comparison filters. */
           (unsigned)s->ComparisonFunc <= D3D12_COMPARISON_FUNC_ALWAYS &&
           s->BorderColor >= D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK &&
           s->BorderColor <= D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE && isfinite(s->MinLOD) &&
           isfinite(s->MaxLOD) && s->MinLOD <= s->MaxLOD && isfinite(s->MipLODBias) &&
           fabsf(s->MipLODBias) <= 15.99f && s->MaxAnisotropy <= 16 && s->ShaderRegister <= 15 &&
           !s->RegisterSpace &&
           (s->ShaderVisibility == D3D12_SHADER_VISIBILITY_PIXEL ||
            s->ShaderVisibility == D3D12_SHADER_VISIBILITY_ALL);
}
static int valid_flags(uint32_t flags, int table) {
    uint32_t data = flags;
    if (table)
        data &= ~D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;
    return data == 0 || data == D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE ||
           data == D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC ||
           data == D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
}
/* Disjoint stages may reuse one b register, including across table,
 * direct and inline bindings. The low half tracks VS, the high half PS. */
static uint32_t cbv_register(unsigned index, D3D12_SHADER_VISIBILITY visibility) {
    uint32_t mask = 1u << index;
    if (visibility == D3D12_SHADER_VISIBILITY_VERTEX)
        return mask;
    if (visibility == D3D12_SHADER_VISIBILITY_PIXEL)
        return mask << 16;
    return mask | (mask << 16);
}
static bool atlas_sampler(unsigned filter, unsigned u, unsigned v) {
    return filter == D3D12_FILTER_MIN_MAG_MIP_POINT &&
           u == D3D12_TEXTURE_ADDRESS_MODE_CLAMP && v == D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
}
static HRESULT validate_signature(struct slot *s, const D3D12_ROOT_SIGNATURE_DESC1 *d) {
    if (d->NumParameters > PW12_MAX_PARAMETERS || (d->NumParameters && !d->pParameters) ||
        d->NumStaticSamplers > PW12_MAX_SAMPLERS || (d->NumStaticSamplers && !d->pStaticSamplers) ||
        (d->Flags & ~PW12_ROOT_FLAGS))
        return OUT_OF_SCOPE;
    uint32_t cbvs = 0, samplers = 0, uavs = 0;
    uint8_t textures[PW12_MAX_TEXTURES] = {0};
    unsigned srvs = 0, sampler_table = 0;
    unsigned binding_words = 0;
    for (unsigned i = 0; i < d->NumStaticSamplers; ++i) {
        const D3D12_STATIC_SAMPLER_DESC *sampler = d->pStaticSamplers + i;
        if (!valid_sampler(sampler))
            return OUT_OF_SCOPE;
        if (samplers & (1u << sampler->ShaderRegister))
            return E_INVALIDARG;
        samplers |= 1u << sampler->ShaderRegister;
        if (sampler->ShaderVisibility != D3D12_SHADER_VISIBILITY_ALL)
            s->graphics_only = 1;
    }
    unsigned raw = 0;
    s->param_count = d->NumParameters;
    for (unsigned i = 0; i < d->NumParameters; ++i) {
        const D3D12_ROOT_PARAMETER1 *p = d->pParameters + i;
        s->param_type[i] = p->ParameterType;
        if (p->ShaderVisibility != D3D12_SHADER_VISIBILITY_ALL)
            s->graphics_only = 1;
        if (p->ParameterType == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
            const D3D12_DESCRIPTOR_RANGE1 *ranges = p->DescriptorTable.pDescriptorRanges;
            unsigned n = p->DescriptorTable.NumDescriptorRanges;
            if (!ranges || !n || n > 2)
                return OUT_OF_SCOPE;
            /* Keep the optional CBV in the first slot so upload tracking
             * needs just the base descriptor of each table. */
            if (n == 2 && (ranges[0].RangeType != D3D12_DESCRIPTOR_RANGE_TYPE_CBV ||
                           ranges[1].RangeType != D3D12_DESCRIPTOR_RANGE_TYPE_SRV))
                return OUT_OF_SCOPE;
            for (unsigned j = 0; j < n; ++j) {
                const D3D12_DESCRIPTOR_RANGE1 *range = ranges + j;
                int sampler = range->RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
                int texture = range->RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
                int cbv = range->RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
                int uav = range->RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
                int unbounded = texture && range->NumDescriptors == UINT32_MAX;
                unsigned limit = uav ? PW12_MAX_UAVS : texture && !unbounded ? PW12_MAX_TEXTURES : 16;
                if ((!sampler && !texture && !cbv && !uav) ||
                    (p->ShaderVisibility != D3D12_SHADER_VISIBILITY_ALL &&
                     p->ShaderVisibility != D3D12_SHADER_VISIBILITY_PIXEL &&
                     (!cbv || p->ShaderVisibility != D3D12_SHADER_VISIBILITY_VERTEX)) ||
                    range->RegisterSpace || !range->NumDescriptors || range->BaseShaderRegister >= limit ||
                    (!unbounded && (range->NumDescriptors > (sampler ? PW12_MAX_SAMPLERS
                                                             : cbv   ? 1u
                                                                     : PW12_MAX_TEXTURES) ||
                                    range->NumDescriptors > limit - range->BaseShaderRegister)) ||
                    !valid_flags(range->Flags, 1) ||
                    (range->OffsetInDescriptorsFromTableStart != j &&
                     range->OffsetInDescriptorsFromTableStart != D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND))
                    return OUT_OF_SCOPE;
                if (texture) {
                    /* A bounded array owns its whole register interval. The
                     * sparse unbounded case still requires a single SRV range
                     * and a proof of its actual indices at pipeline creation. */
                    if (s->registers.table || (unbounded && srvs))
                        return OUT_OF_SCOPE;
                    if (unbounded) {
                        s->registers.table = 1u << i;
                        s->registers.first = range->BaseShaderRegister;
                    } else {
                        for (unsigned k = 0; k < range->NumDescriptors; ++k) {
                            unsigned reg = range->BaseShaderRegister + k;
                            if (textures[reg])
                                return E_INVALIDARG;
                            textures[reg] = 1;
                        }
                    }
                    srvs += range->NumDescriptors;
                    continue;
                }
                if (sampler)
                    sampler_table = i + 1;
                uint32_t mask = cbv ? cbv_register(range->BaseShaderRegister, p->ShaderVisibility)
                                    : ((1u << range->NumDescriptors) - 1u) << range->BaseShaderRegister;
                uint32_t *used = sampler ? &samplers : uav ? &uavs : &cbvs;
                if (*used & mask)
                    return E_INVALIDARG;
                *used |= mask;
            }
            s->table_mask |= 1u << i;
            if (p->ShaderVisibility == D3D12_SHADER_VISIBILITY_PIXEL)
                s->pixel_tables |= 1u << i;
            if (n == 2)
                s->table_prefix |= 1u << i;
            s->table_kind[i] = ranges[n - 1].RangeType;
            s->table_count[i] =
                (n - 1) + (ranges[n - 1].NumDescriptors == UINT32_MAX ? 0 : ranges[n - 1].NumDescriptors);
            ++binding_words;
        } else if (p->ParameterType == D3D12_ROOT_PARAMETER_TYPE_CBV) {
            if (p->Descriptor.RegisterSpace || p->Descriptor.ShaderRegister > 15 ||
                !valid_flags(p->Descriptor.Flags, 0) ||
                (p->ShaderVisibility != D3D12_SHADER_VISIBILITY_ALL &&
                 p->ShaderVisibility != D3D12_SHADER_VISIBILITY_VERTEX &&
                 p->ShaderVisibility != D3D12_SHADER_VISIBILITY_PIXEL))
                return OUT_OF_SCOPE;
            unsigned mask = cbv_register(p->Descriptor.ShaderRegister, p->ShaderVisibility);
            if (cbvs & mask)
                return E_INVALIDARG;
            cbvs |= mask;
            s->cbv_mask |= 1u << i;
            if (p->ShaderVisibility != D3D12_SHADER_VISIBILITY_PIXEL)
                s->cbv_stages[i] |= VK_SHADER_STAGE_VERTEX_BIT;
            if (p->ShaderVisibility != D3D12_SHADER_VISIBILITY_VERTEX)
                s->cbv_stages[i] |= VK_SHADER_STAGE_FRAGMENT_BIT;
            binding_words += 2;
        } else if (p->ParameterType == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
            if ((p->ShaderVisibility != D3D12_SHADER_VISIBILITY_VERTEX &&
                 p->ShaderVisibility != D3D12_SHADER_VISIBILITY_PIXEL &&
                 p->ShaderVisibility != D3D12_SHADER_VISIBILITY_ALL) ||
                p->Constants.RegisterSpace || p->Constants.ShaderRegister > 15 ||
                !p->Constants.Num32BitValues ||
                p->Constants.Num32BitValues > PW12_MAX_ROOT_WORDS - s->constant_words)
                return OUT_OF_SCOPE;
            unsigned mask = cbv_register(p->Constants.ShaderRegister, p->ShaderVisibility);
            if (cbvs & mask)
                return E_INVALIDARG;
            cbvs |= mask;
            if (p->ShaderVisibility != D3D12_SHADER_VISIBILITY_VERTEX) {
                unsigned reg = p->Constants.ShaderRegister;
                s->registers.constants[reg].start = s->constant_words;
                s->registers.constants[reg].count = p->Constants.Num32BitValues;
            }
            s->constant_start[i] = s->constant_words;
            s->constant_size[i] = p->Constants.Num32BitValues;
            s->constant_words += p->Constants.Num32BitValues;
        } else {
            if (!root_param(p->ParameterType) || p->Descriptor.RegisterSpace ||
                p->Descriptor.ShaderRegister > 15 || !valid_flags(p->Descriptor.Flags, 0) ||
                p->ShaderVisibility != D3D12_SHADER_VISIBILITY_ALL)
                return OUT_OF_SCOPE;
            unsigned reg = p->Descriptor.ShaderRegister;
            if (p->ParameterType == D3D12_ROOT_PARAMETER_TYPE_UAV) {
                if (uavs & (1u << reg))
                    return E_INVALIDARG;
                uavs |= 1u << reg;
            } else {
                if (textures[reg])
                    return E_INVALIDARG;
                textures[reg] = 1;
            }
            ++raw;
            binding_words += 2;
        }
    }
    if ((samplers && !srvs) || (raw && (s->registers.table || s->constant_words || s->graphics_only)) ||
        s->constant_words + binding_words > (s->kind == PW12_ROOT ? root_word_limit : PW12_MAX_ROOT_WORDS))
        return OUT_OF_SCOPE;
    /* Only a single texture/sampler pair is unambiguous without
     * recovering descriptor indexing from the shader. */
    if (srvs == 1 && __builtin_popcount(samplers) == 1) {
        if (d->NumStaticSamplers) {
            const D3D12_STATIC_SAMPLER_DESC *a = d->pStaticSamplers;
            if (atlas_sampler(a->Filter, a->AddressU, a->AddressV))
                s->atlas_sampler = UINT32_MAX;
        } else {
            s->atlas_sampler = sampler_table;
        }
    }
    return S_OK;
}
static HRESULT serialize_root(const request *r, const uint8_t *payload, unsigned bytes, response *out,
                              uint32_t *length) {
    const unsigned count = r->a[0], flags = r->a[1], samplers = r->a[7];
    unsigned second = r->a[6] >> PW12_SECOND_RANGE_SHIFT;
    D3D_ROOT_SIGNATURE_VERSION version =
        r->a[6] ? (D3D_ROOT_SIGNATURE_VERSION)(r->a[6] & 0xff) : D3D_ROOT_SIGNATURE_VERSION_1_0;
    if (count > PW12_MAX_PARAMETERS || flags & ~PW12_ROOT_FLAGS || samplers > PW12_MAX_SAMPLERS ||
        (samplers && !count) ||
        (version != D3D_ROOT_SIGNATURE_VERSION_1_0 && version != D3D_ROOT_SIGNATURE_VERSION_1_1))
        return OUT_OF_SCOPE;
    if (second >> count)
        return E_INVALIDARG;
    unsigned tail_bytes = __builtin_popcount(second) * sizeof(struct pw12_texture_range);
    if (bytes < tail_bytes)
        return E_INVALIDARG;
    bytes -= tail_bytes;
    const uint8_t *tail = payload + bytes;
    struct pw12_tables tables = {0};
    struct pw12_visibility visibility = {0};
    unsigned sampler_bytes = samplers * sizeof(struct pw12_sampler);
    struct pw12_parameter extra[PW12_MAX_PARAMETERS - 2] = {0};
    unsigned extra_size = count > 2 ? (count - 2) * sizeof(*extra) : 0;
    int extended = bytes != sampler_bytes;
    if (second && !extended)
        return E_INVALIDARG;
    if (extra_size) {
        if (bytes != sampler_bytes + sizeof(tables) + sizeof(visibility) + extra_size)
            return E_INVALIDARG;
        memcpy(extra, payload + bytes - extra_size, extra_size);
        bytes -= extra_size;
    }
    if (extended) {
        if (bytes == sampler_bytes + sizeof(tables) + sizeof(visibility)) {
            memcpy(&visibility, payload + sampler_bytes + sizeof(tables), sizeof(visibility));
            if ((visibility.all_tables | visibility.pixel_cbv_tables) >> count ||
                (visibility.all_tables & visibility.pixel_cbv_tables) || visibility.all_samplers >> samplers)
                return E_INVALIDARG;
        } else if (bytes != sampler_bytes + sizeof(tables))
            return E_INVALIDARG;
        memcpy(&tables, payload + sampler_bytes, sizeof(tables));
    }
    D3D12_ROOT_PARAMETER p[PW12_MAX_PARAMETERS] = {0};
    D3D12_ROOT_PARAMETER1 p1[PW12_MAX_PARAMETERS] = {0};
    D3D12_DESCRIPTOR_RANGE range[PW12_MAX_PARAMETERS][2] = {0};
    D3D12_DESCRIPTOR_RANGE1 range1[PW12_MAX_PARAMETERS][2] = {0};
    D3D12_STATIC_SAMPLER_DESC sampler[PW12_MAX_SAMPLERS] = {0};
    for (unsigned i = 0; i < samplers; ++i) {
        struct pw12_sampler value;
        memcpy(&value, payload + i * sizeof(value), sizeof(value));
        sampler[i] = (D3D12_STATIC_SAMPLER_DESC){
            value.filter,
            value.address_u,
            value.address_v,
            value.address_w,
            value.mip_bias,
            value.anisotropy,
            value.comparison,
            value.border,
            value.min_lod,
            value.max_lod,
            value.shader_register,
            0,
            visibility.all_samplers & (1u << i) ? D3D12_SHADER_VISIBILITY_ALL : D3D12_SHADER_VISIBILITY_PIXEL};
    }
    for (unsigned i = 0; i < count; ++i) {
        struct pw12_parameter arg = i < 2 ? (struct pw12_parameter){.parameter = r->a[2 + 2 * i],
                                                                    .reg = r->a[3 + 2 * i],
                                                                    .value = (uint32_t)(r->x >> (32 * i)),
                                                                    .offset = (uint32_t)(r->y >> (32 * i)),
                                                                    .type = tables.type[i],
                                                                    .count = tables.count[i]}
                                          : extra[i - 2];
        uint32_t value = arg.value, offset = arg.offset, reg = arg.reg;
        D3D12_ROOT_PARAMETER_TYPE type = (D3D12_ROOT_PARAMETER_TYPE)arg.parameter;
        if (((visibility.all_tables | visibility.pixel_cbv_tables | second) & (1u << i)) &&
            type != D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE)
            return E_INVALIDARG;
        p[i].ParameterType = p1[i].ParameterType = type;
        if (type == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
            D3D12_DESCRIPTOR_RANGE_TYPE kind = extended   ? (D3D12_DESCRIPTOR_RANGE_TYPE)arg.type
                                               : samplers ? D3D12_DESCRIPTOR_RANGE_TYPE_SRV
                                                          : D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
            int pixel_cbv = visibility.pixel_cbv_tables & (1u << i);
            if (pixel_cbv && kind != D3D12_DESCRIPTOR_RANGE_TYPE_CBV)
                return E_INVALIDARG;
            unsigned n = extended ? arg.count : 1;
            range[i][0] = (D3D12_DESCRIPTOR_RANGE){kind, n, reg, 0, offset};
            range1[i][0] = (D3D12_DESCRIPTOR_RANGE1){kind, n, reg, 0, value, offset};
            unsigned ranges = 1;
            if (second & (1u << i)) {
                struct pw12_texture_range srv;
                memcpy(&srv, tail, sizeof(srv));
                tail += sizeof(srv);
                range[i][1] = (D3D12_DESCRIPTOR_RANGE){D3D12_DESCRIPTOR_RANGE_TYPE_SRV, srv.count, srv.reg, 0,
                                                       srv.offset};
                range1[i][1] = (D3D12_DESCRIPTOR_RANGE1){
                    D3D12_DESCRIPTOR_RANGE_TYPE_SRV, srv.count, srv.reg, 0, srv.flags, srv.offset};
                ++ranges;
            }
            p[i].ShaderVisibility = p1[i].ShaderVisibility =
                visibility.all_tables & (1u << i)                      ? D3D12_SHADER_VISIBILITY_ALL
                : pixel_cbv || kind != D3D12_DESCRIPTOR_RANGE_TYPE_CBV ? D3D12_SHADER_VISIBILITY_PIXEL
                                                                       : D3D12_SHADER_VISIBILITY_VERTEX;
            p[i].DescriptorTable = (D3D12_ROOT_DESCRIPTOR_TABLE){ranges, range[i]};
            p1[i].DescriptorTable = (D3D12_ROOT_DESCRIPTOR_TABLE1){ranges, range1[i]};
        } else if (type == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
            p[i].ShaderVisibility = p1[i].ShaderVisibility =
                offset ? (D3D12_SHADER_VISIBILITY)(offset - 1) : D3D12_SHADER_VISIBILITY_VERTEX;
            p[i].Constants = p1[i].Constants = (D3D12_ROOT_CONSTANTS){reg, 0, value};
        } else {
            p[i].Descriptor.ShaderRegister = p1[i].Descriptor.ShaderRegister = reg;
            p1[i].Descriptor.Flags = (D3D12_ROOT_DESCRIPTOR_FLAGS)value;
            p[i].ShaderVisibility = p1[i].ShaderVisibility = type == D3D12_ROOT_PARAMETER_TYPE_CBV
                                                                 ? (D3D12_SHADER_VISIBILITY)offset
                                                                 : D3D12_SHADER_VISIBILITY_ALL;
        }
    }
    D3D12_ROOT_SIGNATURE_DESC1 decoded = {count, p1, samplers, samplers ? sampler : NULL, flags};
    struct slot check = {0};
    TRY(validate_signature(&check, &decoded));
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC d = {.Version = version};
    if (version == D3D_ROOT_SIGNATURE_VERSION_1_0)
        d.Desc_1_0 = (D3D12_ROOT_SIGNATURE_DESC){count, p, samplers, samplers ? sampler : NULL, flags};
    else
        d.Desc_1_1 = decoded;
    ID3DBlob *blob = NULL, *error = NULL;
    HRESULT hr = vkd3d_serialize_versioned_root_signature(&d, &blob, &error);
    if (SUCCEEDED(hr)) {
        SIZE_T n = blob ? ID3D10Blob_GetBufferSize(blob) : 0;
        if (n && n <= PW12_MAX_READ) {
            memcpy(out + 1, ID3D10Blob_GetBufferPointer(blob), n);
            *length += (uint32_t)n;
        } else
            hr = E_FAIL;
    }
    if (error)
        ID3D10Blob_Release(error);
    if (blob)
        ID3D10Blob_Release(blob);
    return hr;
}
static HRESULT can_change_descriptor(struct slot *heap, unsigned index) {
    for (unsigned i = 0; i < PW12_QUEUE_LIMIT; i++) {
        struct batch *b = &batches[i];
        if (!b->retire)
            continue;
        for (unsigned j = 0; j < b->view_count; j++) {
            if (b->views[j].heap == (unsigned)(heap - slots) && index >= b->views[j].index &&
                index - b->views[j].index < b->views[j].count)
                return STILL_DRAWING;
        }
    }
    return S_OK;
}
/* Validate the entire copy before updating any sampler. All addresses in
 * the stream are heap IDs and slot indices, never GPU descriptor handles. */
static HRESULT write_samplers(const request *r, const uint8_t *payload, unsigned bytes) {
    unsigned count = r->a[0];
    if (r->id != 1 || !count || count > PW12_MAX_VIEWS || bytes != count * sizeof(struct pw12_sampler_write))
        return E_INVALIDARG;
    for (unsigned apply = 0; apply < 2; ++apply)
        for (unsigned i = 0; i < count; ++i) {
            struct pw12_sampler_write w;
            memcpy(&w, payload + i * sizeof(w), sizeof(w));
            struct slot *heap = get(w.heap, PW12_HEAP);
            if (!heap || !heap->samplers || w.index >= heap->w)
                return E_INVALIDARG;
            const struct pw12_sampler *value = &w.sampler;
            if (!apply) {
                D3D12_STATIC_SAMPLER_DESC probe = {value->filter,
                                                   value->address_u,
                                                   value->address_v,
                                                   value->address_w,
                                                   value->mip_bias,
                                                   value->anisotropy,
                                                   value->comparison,
                                                   value->border,
                                                   value->min_lod,
                                                   value->max_lod,
                                                   0,
                                                   0,
                                                   D3D12_SHADER_VISIBILITY_PIXEL};
                if (value->shader_register || !valid_sampler(&probe))
                    return OUT_OF_SCOPE;
            }
            if (!memcmp(heap->samplers + w.index, value, sizeof(*value)))
                continue;
            if (!apply) {
                if (heap->inflight)
                    TRY(can_change_descriptor(heap, w.index));
                continue;
            }
            D3D12_CPU_DESCRIPTOR_HANDLE cpu;
            heap->as.heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(heap->as.heap, &cpu);
            cpu.ptr += w.index * ID3D12Device_GetDescriptorHandleIncrementSize(
                                     device, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
            D3D12_SAMPLER_DESC desc = {.Filter = value->filter,
                                       .AddressU = value->address_u,
                                       .AddressV = value->address_v,
                                       .AddressW = value->address_w,
                                       .MipLODBias = value->mip_bias,
                                       .MaxAnisotropy = value->anisotropy,
                                       .ComparisonFunc = value->comparison,
                                       .MinLOD = value->min_lod,
                                       .MaxLOD = value->max_lod};
            if (value->border != D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK)
                desc.BorderColor[3] = 1.0f;
            if (value->border == D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE)
                desc.BorderColor[0] = desc.BorderColor[1] = desc.BorderColor[2] = 1.0f;
            ID3D12Device_CreateSampler(device, &desc, cpu);
            heap->samplers[w.index] = *value;
        }
    return pw_supported() ? S_OK : OUT_OF_SCOPE;
}
/* DEFAULT and UPLOAD buffers both have a GPU address. The native
 * committed resource clears the unwritten padding of a partial upload.
 * Only index validation ever needs CPU access to DEFAULT content. */
static int constant_resource(const struct slot *s) {
    return s && (s->kind == PW12_UPLOAD || s->kind == PW12_GEOMETRY);
}
static struct slot *view_resource(struct pw12_range binding) {
    if (!binding.size)
        return get(binding.resource, PW12_IMAGE);
    struct slot *buffer = get(binding.resource, 0);
    return constant_resource(buffer) ? buffer : NULL;
}
/* Each descriptor references a generation-checked resource ID. Delay
 * resolution until ExecuteCommandLists so updates before submission are
 * visible. A live batch may use a different slot of the same heap. */
static HRESULT validate_view(struct slot *heap, unsigned index, struct pw12_range binding) {
    const int cbv = binding.size != 0;
    struct slot *resource = view_resource(binding);
    if (!heap || heap->kind != PW12_HEAP || !heap->views || index >= heap->w)
        return E_INVALIDARG;
    if (!resource) {
        if (!null_texture_view(binding))
            return E_INVALIDARG;
        return heap->inflight ? can_change_descriptor(heap, index) : S_OK;
    }
    if (cbv) {
        if (!pw12_cbv_range(binding.offset, binding.size) || binding.offset > resource->w ||
            binding.size > resource->w - binding.offset)
            return E_INVALIDARG;
    } else if (pw12_is_uav(binding)) {
        if (resource->image_kind != PW12_STORAGE)
            return E_INVALIDARG;
    } else if (resource->format == DXGI_FORMAT_D32_FLOAT || binding.offset || binding.size)
        return E_INVALIDARG;
    if (!heap->inflight || !memcmp(heap->views + index, &binding, sizeof(binding)))
        return S_OK;
    return can_change_descriptor(heap, index);
}
static HRESULT apply_view(struct slot *heap, unsigned index, struct pw12_range binding) {
    if (!memcmp(heap->views + index, &binding, sizeof(binding)))
        return S_OK;
    const int cbv = binding.size != 0;
    struct slot *resource = view_resource(binding);
    if (!resource) {
        /* This profile cannot execute a shader reading a null descriptor.
         * Keep explicit nulls in metadata for inactive tables only.
         * use_table rejects a reachable null before recording to Vulkan. */
        if (!null_texture_view(binding))
            return E_INVALIDARG;
        heap->views[index] = binding;
        return S_OK;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE cpu;
    heap->as.heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(heap->as.heap, &cpu);
    cpu.ptr +=
        index * ID3D12Device_GetDescriptorHandleIncrementSize(device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    if (cbv) {
        D3D12_CONSTANT_BUFFER_VIEW_DESC desc = {
            .BufferLocation = ID3D12Resource_GetGPUVirtualAddress(resource->as.resource) + binding.offset,
            .SizeInBytes = binding.size};
        ID3D12Device_CreateConstantBufferView(device, &desc, cpu);
    } else if (pw12_is_uav(binding)) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC desc = {.Format = (DXGI_FORMAT)resource->format,
                                                 .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D};
        ID3D12Device_CreateUnorderedAccessView(device, resource->as.resource, NULL, &desc, cpu);
    } else {
        DXGI_FORMAT format = resource->format == DXGI_FORMAT_R32_TYPELESS ? DXGI_FORMAT_R32_FLOAT
                                                                          : (DXGI_FORMAT)resource->format;
        D3D12_SHADER_RESOURCE_VIEW_DESC desc = {.Format = format,
                                                .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
                                                .Shader4ComponentMapping =
                                                    D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                                                .Texture2D = {.MipLevels = 1}};
        ID3D12Device_CreateShaderResourceView(device, resource->as.resource, &desc, cpu);
    }
    if (!pw_supported())
        return OUT_OF_SCOPE;
    heap->views[index] = binding;
    return S_OK;
}

static HRESULT write_view(const request *r, struct slot *heap) {
    struct pw12_range binding = {r->a[1], r->a[2], r->a[3]};
    if ((r->op == PW12_WRITE_CBV) != (binding.size != 0) || (r->op == PW12_WRITE_UAV) != pw12_is_uav(binding))
        return E_INVALIDARG;
    TRY(validate_view(heap, r->a[0], binding));
    return apply_view(heap, r->a[0], binding);
}
/* The daemon processes each copy as one serialized operation. Check
 * every resource, slot and outstanding GPU use before updating any view.
 * No guest resource address or native descriptor crosses the channel. */
static HRESULT write_views(const request *r, const uint8_t *data, unsigned bytes) {
    struct pw12_view_write writes[PW12_MAX_VIEWS];
    unsigned n = r->a[0];
    if (r->id != 1 || !n || n > PW12_MAX_VIEWS || bytes != n * sizeof(*writes))
        return E_INVALIDARG;
    memcpy(writes, data, bytes);
    for (unsigned i = 0; i < n; ++i)
        TRY(validate_view(get(writes[i].heap, PW12_HEAP), writes[i].index, writes[i].binding));
    for (unsigned i = 0; i < n; ++i)
        TRY(apply_view(get(writes[i].heap, PW12_HEAP), writes[i].index, writes[i].binding));
    return S_OK;
}

/* Source and destination coordinates are in texels. The placed footprint
 * describes the caller's layout, which can differ from both the selected
 * rectangle and the image extent. No intermediate image is necessary. */
/* Single-plane color textures admit implicit COPY and shader reads,
 * but depth-stencil allocations always need explicit transitions. */
static int image_use(struct slot *img, uint32_t *states, uint8_t *promoted, uint32_t access) {
    if (depth_format(img->format) || access == D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
        return states[img - slots] == access;
    return implicit_use(img, states, promoted, access);
}
static HRESULT validate_texture_copy(const command *c, struct slot *img, struct batch *batch, uint32_t *states,
                                     uint8_t *promoted) {
    unsigned flags = c->a[1];
    bool destination = flags & (PW12_COPY_UPLOAD | PW12_COPY_IMAGE);
    struct slot *other = get(c->other, (flags & PW12_COPY_IMAGE) ? PW12_IMAGE
                                       : destination             ? PW12_UPLOAD
                                                                 : PW12_READBACK);
    if (!other || c->aux != copy_layout(img->format) || !copyable_format(img->format) ||
        !image_use(img, states, promoted,
                   destination ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COPY_SOURCE) ||
        ((flags & PW12_COPY_IMAGE) &&
         (other->format != img->format ||
          !image_use(other, states, promoted, D3D12_RESOURCE_STATE_COPY_SOURCE))) ||
        !pw12_valid_copy(c, img->w, img->h, other->w, other->h))
        return E_INVALIDARG;
    batch->pinned[other - slots] = 1;
    return S_OK;
}
static void emit_texture_copy(ID3D12GraphicsCommandList *list, const command *c, struct slot *img) {
    unsigned flags = c->a[1];
    bool destination = flags & (PW12_COPY_UPLOAD | PW12_COPY_IMAGE);
    D3D12_TEXTURE_COPY_LOCATION image = {.pResource = img->as.resource,
                                         .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    struct slot *peer = get(c->other, 0);
    D3D12_TEXTURE_COPY_LOCATION other = {.pResource = peer->as.resource,
                                         .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    if (!(flags & PW12_COPY_IMAGE)) {
        other.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        other.PlacedFootprint.Offset = c->offset;
        other.PlacedFootprint.Footprint =
            (D3D12_SUBRESOURCE_FOOTPRINT){.Format = (DXGI_FORMAT)img->format,
                                          .Width = (flags & PW12_COPY_REGION) ? c->a[3] : img->w,
                                          .Height = (flags & PW12_COPY_REGION) ? c->a[2] : img->h,
                                          .Depth = 1,
                                          .RowPitch = c->a[0]};
    }
    D3D12_BOX box = {c->box.left, c->box.top, 0, c->box.right, c->box.bottom, 1};
    if (img->axis || peer->axis) {
        struct pw12_tile a = {img->w, img->h, img->axis}, b = {peer->w, peer->h, peer->axis};
        if (!(flags & PW12_COPY_REGION))
            box = (D3D12_BOX){0, 0, 0, img->w, img->h, 1};
        for (unsigned y = 0; y < box.bottom - box.top;) {
            unsigned h = box.bottom - box.top - y;
            for (unsigned x = 0; x < box.right - box.left;) {
                unsigned w = box.right - box.left - x;
                struct pw12_point from =
                    pw12_tile_region(destination ? b : a, box.left + x, box.top + y, &w, &h);
                struct pw12_point to =
                    pw12_tile_region(destination ? a : b, c->a[4] + x, c->a[5] + y, &w, &h);
                D3D12_BOX piece = {from.x, from.y, 0, from.x + w, from.y + h, 1};
                ID3D12GraphicsCommandList_CopyTextureRegion(list, destination ? &image : &other,
                                                            to.x, to.y, 0, destination ? &other : &image, &piece);
                x += w;
            }
            y += h;
        }
        return;
    }
    ID3D12GraphicsCommandList_CopyTextureRegion(list, destination ? &image : &other, c->a[4], c->a[5], 0,
                                                destination ? &other : &image,
                                                (flags & PW12_COPY_REGION) ? &box : NULL);
}
