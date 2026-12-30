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
           s->ComparisonFunc >= D3D12_COMPARISON_FUNC_NEVER &&
           s->ComparisonFunc <= D3D12_COMPARISON_FUNC_ALWAYS &&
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
static HRESULT validate_signature(struct slot *s, const D3D12_ROOT_SIGNATURE_DESC1 *d) {
    if (d->NumParameters > 2 || (d->NumParameters && !d->pParameters) ||
        d->NumStaticSamplers > PW12_MAX_SAMPLERS || (d->NumStaticSamplers && !d->pStaticSamplers) ||
        (d->Flags & ~PW12_ROOT_FLAGS))
        return OUT_OF_SCOPE;
    uint32_t srvs = 0, cbvs = 0, samplers = 0;
    unsigned binding_words = 0;
    for (unsigned i = 0; i < d->NumStaticSamplers; ++i) {
        const D3D12_STATIC_SAMPLER_DESC *sampler = d->pStaticSamplers + i;
        if (!valid_sampler(sampler))
            return OUT_OF_SCOPE;
        if (samplers & (1u << sampler->ShaderRegister))
            return E_INVALIDARG;
        samplers |= 1u << sampler->ShaderRegister;
    }
    unsigned raw = 0;
    s->param_count = d->NumParameters;
    for (unsigned i = 0; i < d->NumParameters; ++i) {
        const D3D12_ROOT_PARAMETER1 *p = d->pParameters + i;
        s->param_type[i] = p->ParameterType;
        if (p->ParameterType == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
            if (p->DescriptorTable.NumDescriptorRanges != 1 || !p->DescriptorTable.pDescriptorRanges)
                return OUT_OF_SCOPE;
            const D3D12_DESCRIPTOR_RANGE1 *range = p->DescriptorTable.pDescriptorRanges;
            int texture = range->RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            if ((!texture && range->RangeType != D3D12_DESCRIPTOR_RANGE_TYPE_CBV) ||
                (p->ShaderVisibility != D3D12_SHADER_VISIBILITY_ALL &&
                 p->ShaderVisibility !=
                     (texture ? D3D12_SHADER_VISIBILITY_PIXEL : D3D12_SHADER_VISIBILITY_VERTEX)) ||
                range->RegisterSpace || !range->NumDescriptors ||
                range->NumDescriptors > (texture ? PW12_MAX_TEXTURES : 1u) ||
                range->BaseShaderRegister > 16 - range->NumDescriptors || !valid_flags(range->Flags, 1) ||
                (range->OffsetInDescriptorsFromTableStart &&
                 range->OffsetInDescriptorsFromTableStart != D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND))
                return OUT_OF_SCOPE;
            uint32_t mask = ((1u << range->NumDescriptors) - 1u) << range->BaseShaderRegister;
            if (!texture && p->ShaderVisibility == D3D12_SHADER_VISIBILITY_ALL)
                mask |= mask << 16;
            uint32_t *used = texture ? &srvs : &cbvs;
            if (*used & mask)
                return E_INVALIDARG;
            *used |= mask;
            s->table_mask |= 1u << i;
            s->table_resource[i] = texture ? PW12_IMAGE : PW12_UPLOAD;
            s->table_count[i] = range->NumDescriptors;
            ++binding_words;
        } else if (p->ParameterType == D3D12_ROOT_PARAMETER_TYPE_CBV) {
            if (p->Descriptor.RegisterSpace || p->Descriptor.ShaderRegister > 15 ||
                !valid_flags(p->Descriptor.Flags, 0) ||
                (p->ShaderVisibility != D3D12_SHADER_VISIBILITY_ALL &&
                 p->ShaderVisibility != D3D12_SHADER_VISIBILITY_VERTEX &&
                 p->ShaderVisibility != D3D12_SHADER_VISIBILITY_PIXEL))
                return OUT_OF_SCOPE;
            /* Visibility-limited b registers may be reused by the other
             * shader stage. The low half tracks vertex registers, the high half pixel registers. */
            unsigned reg = 1u << p->Descriptor.ShaderRegister;
            unsigned mask = p->ShaderVisibility == D3D12_SHADER_VISIBILITY_VERTEX  ? reg
                            : p->ShaderVisibility == D3D12_SHADER_VISIBILITY_PIXEL ? reg << 16
                                                                                   : reg | (reg << 16);
            if (cbvs & mask)
                return E_INVALIDARG;
            cbvs |= mask;
            s->cbv_mask |= 1u << i;
            if (p->ShaderVisibility != D3D12_SHADER_VISIBILITY_PIXEL)
                s->cbv_stages[i] |= VK_SHADER_STAGE_VERTEX_BIT;
            if (p->ShaderVisibility != D3D12_SHADER_VISIBILITY_VERTEX)
                s->cbv_stages[i] |= VK_SHADER_STAGE_FRAGMENT_BIT;
            if (p->ShaderVisibility != D3D12_SHADER_VISIBILITY_ALL)
                s->graphics_only_cbv = 1;
            binding_words += 2;
        } else if (p->ParameterType == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
            if (s->constant_words || p->ShaderVisibility != D3D12_SHADER_VISIBILITY_VERTEX ||
                p->Constants.RegisterSpace || p->Constants.ShaderRegister > 15 ||
                !p->Constants.Num32BitValues || p->Constants.Num32BitValues > PW12_MAX_ROOT_WORDS)
                return OUT_OF_SCOPE;
            if (cbvs & (1u << p->Constants.ShaderRegister))
                return E_INVALIDARG;
            cbvs |= 1u << p->Constants.ShaderRegister;
            s->constant_words = p->Constants.Num32BitValues;
            s->constant_index = i;
        } else {
            if (!root_param(p->ParameterType) || p->Descriptor.RegisterSpace ||
                p->Descriptor.ShaderRegister > 15 || !valid_flags(p->Descriptor.Flags, 0) ||
                p->ShaderVisibility != D3D12_SHADER_VISIBILITY_ALL)
                return OUT_OF_SCOPE;
            ++raw;
        }
    }
    if ((samplers && !srvs) || (raw && (s->table_mask || s->constant_words || s->graphics_only_cbv)) ||
        s->constant_words + binding_words > PW12_MAX_ROOT_WORDS)
        return OUT_OF_SCOPE;
    return S_OK;
}
static HRESULT serialize_root(const request *r, const uint8_t *payload, unsigned bytes, response *out,
                              uint32_t *length) {
    const unsigned count = r->a[0], flags = r->a[1], samplers = r->a[7];
    D3D_ROOT_SIGNATURE_VERSION version =
        r->a[6] ? (D3D_ROOT_SIGNATURE_VERSION)r->a[6] : D3D_ROOT_SIGNATURE_VERSION_1_0;
    if (count > 2 || flags & ~PW12_ROOT_FLAGS || samplers > PW12_MAX_SAMPLERS || (samplers && !count) ||
        (version != D3D_ROOT_SIGNATURE_VERSION_1_0 && version != D3D_ROOT_SIGNATURE_VERSION_1_1))
        return OUT_OF_SCOPE;
    struct pw12_tables tables = {0};
    struct pw12_visibility visibility = {0};
    unsigned sampler_bytes = samplers * sizeof(struct pw12_sampler);
    int extended = bytes != sampler_bytes;
    if (extended) {
        if (bytes == sampler_bytes + sizeof(tables) + sizeof(visibility)) {
            memcpy(&visibility, payload + sampler_bytes + sizeof(tables), sizeof(visibility));
            if (visibility.all_tables >> count || visibility.all_samplers >> samplers)
                return E_INVALIDARG;
        } else if (bytes != sampler_bytes + sizeof(tables))
            return E_INVALIDARG;
        memcpy(&tables, payload + sampler_bytes, sizeof(tables));
    }
    D3D12_ROOT_PARAMETER p[2] = {0};
    D3D12_ROOT_PARAMETER1 p1[2] = {0};
    D3D12_DESCRIPTOR_RANGE range[2] = {0};
    D3D12_DESCRIPTOR_RANGE1 range1[2] = {0};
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
        uint32_t value = (uint32_t)(r->x >> (32 * i)), offset = (uint32_t)(r->y >> (32 * i));
        uint32_t reg = r->a[3 + 2 * i];
        D3D12_ROOT_PARAMETER_TYPE type = (D3D12_ROOT_PARAMETER_TYPE)r->a[2 + 2 * i];
        if ((visibility.all_tables & (1u << i)) && type != D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE)
            return E_INVALIDARG;
        p[i].ParameterType = p1[i].ParameterType = type;
        if (type == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
            D3D12_DESCRIPTOR_RANGE_TYPE kind = extended   ? (D3D12_DESCRIPTOR_RANGE_TYPE)tables.type[i]
                                               : samplers ? D3D12_DESCRIPTOR_RANGE_TYPE_SRV
                                                          : D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
            unsigned n = extended ? tables.count[i] : 1;
            range[i] = (D3D12_DESCRIPTOR_RANGE){kind, n, reg, 0, offset};
            range1[i] = (D3D12_DESCRIPTOR_RANGE1){kind, n, reg, 0, value, offset};
            p[i].ShaderVisibility = p1[i].ShaderVisibility =
                visibility.all_tables & (1u << i)         ? D3D12_SHADER_VISIBILITY_ALL
                : kind == D3D12_DESCRIPTOR_RANGE_TYPE_SRV ? D3D12_SHADER_VISIBILITY_PIXEL
                                                          : D3D12_SHADER_VISIBILITY_VERTEX;
            p[i].DescriptorTable = (D3D12_ROOT_DESCRIPTOR_TABLE){1, range + i};
            p1[i].DescriptorTable = (D3D12_ROOT_DESCRIPTOR_TABLE1){1, range1 + i};
        } else if (type == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
            p[i].ShaderVisibility = p1[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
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
/* Each descriptor references a generation-checked resource ID. Delay
 * resolution until ExecuteCommandLists so updates before submission are
 * visible. A live batch may use a different slot of the same heap. */
static HRESULT validate_view(struct slot *heap, unsigned index, struct pw12_range binding) {
    const int cbv = binding.size != 0;
    struct slot *resource = get(binding.resource, cbv ? PW12_UPLOAD : PW12_IMAGE);
    if (!heap || heap->kind != PW12_HEAP || !heap->views || index >= heap->w || !resource)
        return E_INVALIDARG;
    if (cbv) {
        if (!pw12_cbv_range(binding.offset, binding.size) || binding.offset > resource->w ||
            binding.size > resource->w - binding.offset)
            return E_INVALIDARG;
    } else if (!resource->sampled || binding.offset || binding.size)
        return E_INVALIDARG;
    if (!heap->inflight || !memcmp(heap->views + index, &binding, sizeof(binding)))
        return S_OK;
    for (unsigned i = 0; i < PW12_QUEUE_LIMIT; i++) {
        struct batch *b = &batches[i];
        if (!b->queue)
            continue;
        for (unsigned j = 0; j < b->view_count; j++) {
            if (b->views[j].heap == heap && index >= b->views[j].index &&
                index - b->views[j].index < b->views[j].count)
                return STILL_DRAWING;
        }
    }
    return S_OK;
}
static HRESULT apply_view(struct slot *heap, unsigned index, struct pw12_range binding) {
    if (!memcmp(heap->views + index, &binding, sizeof(binding)))
        return S_OK;
    const int cbv = binding.size != 0;
    struct slot *resource = get(binding.resource, cbv ? PW12_UPLOAD : PW12_IMAGE);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu;
    heap->as.heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(heap->as.heap, &cpu);
    cpu.ptr +=
        index * ID3D12Device_GetDescriptorHandleIncrementSize(device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    if (cbv) {
        D3D12_CONSTANT_BUFFER_VIEW_DESC desc = {
            .BufferLocation = ID3D12Resource_GetGPUVirtualAddress(resource->as.resource) + binding.offset,
            .SizeInBytes = binding.size};
        ID3D12Device_CreateConstantBufferView(device, &desc, cpu);
    } else {
        D3D12_SHADER_RESOURCE_VIEW_DESC desc = {.Format = (DXGI_FORMAT)resource->format,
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
    if ((r->op == PW12_WRITE_CBV) != (binding.size != 0))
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
static HRESULT validate_texture_copy(const command *c, struct slot *img, struct batch *batch,
                                     const uint32_t *states) {
    unsigned flags = c->a[1];
    bool destination = flags & (PW12_COPY_UPLOAD | PW12_COPY_IMAGE);
    struct slot *other = get(c->other, (flags & PW12_COPY_IMAGE) ? PW12_IMAGE
                                       : destination             ? PW12_UPLOAD
                                                                 : PW12_READBACK);
    if (!other || !valid_color(img->format) ||
        states[img - slots] !=
            (destination ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COPY_SOURCE) ||
        ((flags & PW12_COPY_IMAGE) &&
         (other->format != img->format || states[other - slots] != D3D12_RESOURCE_STATE_COPY_SOURCE)) ||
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
    D3D12_TEXTURE_COPY_LOCATION other = {.pResource = get(c->other, 0)->as.resource,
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
    ID3D12GraphicsCommandList_CopyTextureRegion(list, destination ? &image : &other, c->a[4], c->a[5], 0,
                                                destination ? &other : &image,
                                                (flags & PW12_COPY_REGION) ? &box : NULL);
}
