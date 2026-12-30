/* The public root-signature structures contain host-sized pointers. Flatten
 * the supported ranges and the immutable samplers into one message.
 * vkd3d-proton serializes the actual versioned DXBC on the renderer side. */
static HRESULT serialize_signature(const D3D12_ROOT_SIGNATURE_DESC1 *desc, D3D_ROOT_SIGNATURE_VERSION version,
                                   ID3DBlob **out) {
    if (!desc || desc->NumParameters > PW12_MAX_PARAMETERS || desc->NumStaticSamplers > PW12_MAX_SAMPLERS ||
        (desc->NumParameters && !desc->pParameters) || (desc->NumStaticSamplers && !desc->pStaticSamplers) ||
        (desc->Flags & ~PW12_ROOT_FLAGS))
        return E_INVALIDARG;
    req r = MAKE(PW12_SERIALIZE, 0);
    r.a[0] = desc->NumParameters;
    r.a[1] = desc->Flags;
    r.a[6] = version;
    r.a[7] = desc->NumStaticSamplers;
    uint8_t payload[PW12_MAX_ROOT_PAYLOAD];
    struct pw12_texture_range tail[PW12_MAX_PARAMETERS];
    unsigned bytes = 0, appended = 0;
    struct pw12_tables tables = {0};
    struct pw12_visibility visibility = {0};
    int extended = desc->NumParameters > 2;
    struct pw12_parameter extra[PW12_MAX_PARAMETERS - 2] = {0};
    for (unsigned i = 0; i < desc->NumStaticSamplers; ++i) {
        if (!desc->NumParameters)
            return E_INVALIDARG;
        const D3D12_STATIC_SAMPLER_DESC *s = desc->pStaticSamplers + i;
        if (s->RegisterSpace || (s->ShaderVisibility != D3D12_SHADER_VISIBILITY_PIXEL &&
                                 s->ShaderVisibility != D3D12_SHADER_VISIBILITY_ALL))
            return UNSUPPORTED;
        if (s->ShaderVisibility == D3D12_SHADER_VISIBILITY_ALL)
            visibility.all_samplers |= 1u << i;
        struct pw12_sampler value = {s->Filter,     s->AddressU,      s->AddressV,       s->AddressW,
                                     s->MipLODBias, s->MaxAnisotropy, s->ComparisonFunc, s->BorderColor,
                                     s->MinLOD,     s->MaxLOD,        s->ShaderRegister};
        memcpy(payload + bytes, &value, sizeof(value));
        bytes += sizeof(value);
    }
    for (unsigned i = 0; i < desc->NumParameters; i++) {
        const D3D12_ROOT_PARAMETER1 *p = desc->pParameters + i;
        struct pw12_parameter arg = {.parameter = p->ParameterType};
        if (p->ParameterType == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
            if (!p->DescriptorTable.NumDescriptorRanges || p->DescriptorTable.NumDescriptorRanges > 2 ||
                !p->DescriptorTable.pDescriptorRanges)
                return UNSUPPORTED;
            const D3D12_DESCRIPTOR_RANGE1 *d = p->DescriptorTable.pDescriptorRanges;
            if (p->DescriptorTable.NumDescriptorRanges == 2) {
                if (d->RangeType != D3D12_DESCRIPTOR_RANGE_TYPE_CBV ||
                    d[1].RangeType != D3D12_DESCRIPTOR_RANGE_TYPE_SRV || d[1].RegisterSpace)
                    return UNSUPPORTED;
                r.a[6] |= 1u << (PW12_SECOND_RANGE_SHIFT + i);
                tail[appended++] =
                    (struct pw12_texture_range){d[1].NumDescriptors, d[1].BaseShaderRegister, d[1].Flags,
                                                d[1].OffsetInDescriptorsFromTableStart};
                extended = 1;
            }
            int texture = d->RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SRV ||
                          d->RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
            int uav = d->RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
            if ((!texture && !uav && d->RangeType != D3D12_DESCRIPTOR_RANGE_TYPE_CBV) || d->RegisterSpace ||
                (p->ShaderVisibility != D3D12_SHADER_VISIBILITY_ALL &&
                 p->ShaderVisibility != D3D12_SHADER_VISIBILITY_PIXEL &&
                 (texture || uav || p->ShaderVisibility != D3D12_SHADER_VISIBILITY_VERTEX)) ||
                !d->NumDescriptors ||
                (d->NumDescriptors > (d->RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SRV ? PW12_MAX_TEXTURES
                                      : uav                                           ? PW12_MAX_UAVS
                                      : texture                                       ? PW12_MAX_SAMPLERS
                                                                                      : 1u) &&
                 !(d->RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SRV && d->NumDescriptors == UINT32_MAX)))
                return UNSUPPORTED;
            if (p->ShaderVisibility == D3D12_SHADER_VISIBILITY_ALL)
                visibility.all_tables |= 1u << i;
            else if (!texture && !uav && p->ShaderVisibility == D3D12_SHADER_VISIBILITY_PIXEL)
                visibility.pixel_cbv_tables |= 1u << i;
            arg.type = d->RangeType;
            arg.count = d->NumDescriptors;
            extended |= uav || d->RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
            extended |= d->NumDescriptors != 1 || texture != (desc->NumStaticSamplers != 0);
            arg.reg = d->BaseShaderRegister;
            arg.value = d->Flags;
            arg.offset = d->OffsetInDescriptorsFromTableStart;
        } else if (p->ParameterType == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
            if (p->Constants.RegisterSpace || (p->ShaderVisibility != D3D12_SHADER_VISIBILITY_VERTEX &&
                                               p->ShaderVisibility != D3D12_SHADER_VISIBILITY_PIXEL &&
                                               p->ShaderVisibility != D3D12_SHADER_VISIBILITY_ALL))
                return UNSUPPORTED;
            if (p->ShaderVisibility != D3D12_SHADER_VISIBILITY_VERTEX)
                arg.offset = 1u + p->ShaderVisibility;
            arg.reg = p->Constants.ShaderRegister;
            arg.value = p->Constants.Num32BitValues;
        } else {
            if (p->Descriptor.RegisterSpace)
                return UNSUPPORTED;
            if (p->ParameterType == D3D12_ROOT_PARAMETER_TYPE_CBV)
                arg.offset = p->ShaderVisibility;
            else if ((p->ParameterType != D3D12_ROOT_PARAMETER_TYPE_SRV &&
                      p->ParameterType != D3D12_ROOT_PARAMETER_TYPE_UAV) ||
                     p->ShaderVisibility != D3D12_SHADER_VISIBILITY_ALL)
                return UNSUPPORTED;
            arg.reg = p->Descriptor.ShaderRegister;
            arg.value = p->Descriptor.Flags;
        }
        if (i < 2) {
            r.a[2 + 2 * i] = arg.parameter;
            r.a[3 + 2 * i] = arg.reg;
            r.x |= (uint64_t)arg.value << (32 * i);
            r.y |= (uint64_t)arg.offset << (32 * i);
            tables.type[i] = arg.type;
            tables.count[i] = arg.count;
        } else
            extra[i - 2] = arg;
    }
    pw12_blob *blob = alloc_bytes(sizeof(*blob) + PW12_MAX_READ);
    if (!blob)
        return E_OUTOFMEMORY;
    reply result;
    int overrides = visibility.all_tables || visibility.all_samplers || visibility.pixel_cbv_tables;
    if (extended || overrides) {
        memcpy(payload + bytes, &tables, sizeof(tables));
        bytes += sizeof(tables);
        if (overrides || desc->NumParameters > 2) {
            memcpy(payload + bytes, &visibility, sizeof(visibility));
            bytes += sizeof(visibility);
            if (desc->NumParameters > 2) {
                unsigned n = (desc->NumParameters - 2) * sizeof(*extra);
                memcpy(payload + bytes, extra, n);
                bytes += n;
            }
        }
    }
    if (appended) {
        memcpy(payload + bytes, tail, appended * sizeof(*tail));
        bytes += appended * sizeof(*tail);
    }
    HRESULT hr = send_bytes(r, bytes ? payload : NULL, bytes, &result, blob->data);
    if (FAILED(hr)) {
        free_bytes(blob);
        return hr;
    }
    blob->table = &blob_vtbl;
    blob->refs = 1;
    blob->size = result.a[0];
    *out = (ID3DBlob *)blob;
    return S_OK;
}
HRESULT WINAPI D3D12SerializeRootSignature(const D3D12_ROOT_SIGNATURE_DESC *d,
                                           D3D_ROOT_SIGNATURE_VERSION version, ID3DBlob **out,
                                           ID3DBlob **error) {
    if (error)
        *error = NULL;
    if (!out)
        return E_POINTER;
    *out = NULL;
    if (!d || version != D3D_ROOT_SIGNATURE_VERSION_1 || d->NumParameters > PW12_MAX_PARAMETERS ||
        (d->NumParameters && !d->pParameters))
        return E_INVALIDARG;
    D3D12_ROOT_PARAMETER1 params[PW12_MAX_PARAMETERS] = {0};
    D3D12_DESCRIPTOR_RANGE1 range[PW12_MAX_PARAMETERS][2] = {0};
    D3D12_ROOT_SIGNATURE_DESC1 v = {.Flags = d->Flags,
                                    .NumParameters = d->NumParameters,
                                    .pParameters = params,
                                    .NumStaticSamplers = d->NumStaticSamplers,
                                    .pStaticSamplers = d->pStaticSamplers};
    for (unsigned i = 0; i < d->NumParameters; i++) {
        const D3D12_ROOT_PARAMETER *p = d->pParameters + i;
        params[i].ParameterType = p->ParameterType;
        params[i].ShaderVisibility = p->ShaderVisibility;
        if (p->ParameterType == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
            if (!p->DescriptorTable.NumDescriptorRanges || p->DescriptorTable.NumDescriptorRanges > 2 ||
                !p->DescriptorTable.pDescriptorRanges)
                return UNSUPPORTED;
            const D3D12_DESCRIPTOR_RANGE *src = p->DescriptorTable.pDescriptorRanges;
            for (unsigned j = 0; j < p->DescriptorTable.NumDescriptorRanges; ++j)
                range[i][j] = (D3D12_DESCRIPTOR_RANGE1){src[j].RangeType,
                                                        src[j].NumDescriptors,
                                                        src[j].BaseShaderRegister,
                                                        src[j].RegisterSpace,
                                                        D3D12_DESCRIPTOR_RANGE_FLAG_NONE,
                                                        src[j].OffsetInDescriptorsFromTableStart};
            params[i].DescriptorTable =
                (D3D12_ROOT_DESCRIPTOR_TABLE1){p->DescriptorTable.NumDescriptorRanges, range[i]};
        } else if (p->ParameterType == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
            params[i].Constants = p->Constants;
        } else if (p->ParameterType == D3D12_ROOT_PARAMETER_TYPE_UAV ||
                   p->ParameterType == D3D12_ROOT_PARAMETER_TYPE_CBV ||
                   p->ParameterType == D3D12_ROOT_PARAMETER_TYPE_SRV) {
            params[i].Descriptor.ShaderRegister = p->Descriptor.ShaderRegister;
            params[i].Descriptor.RegisterSpace = p->Descriptor.RegisterSpace;
        } else
            return UNSUPPORTED;
    }
    return serialize_signature(&v, version, out);
}
HRESULT WINAPI D3D12SerializeVersionedRootSignature(const D3D12_VERSIONED_ROOT_SIGNATURE_DESC *d,
                                                    ID3DBlob **out, ID3DBlob **error) {
    if (error)
        *error = NULL;
    if (!out)
        return E_POINTER;
    *out = NULL;
    if (!d)
        return E_INVALIDARG;
    if (d->Version == D3D_ROOT_SIGNATURE_VERSION_1_0)
        return D3D12SerializeRootSignature(&d->Desc_1_0, d->Version, out, error);
    if (d->Version != D3D_ROOT_SIGNATURE_VERSION_1_1)
        return E_INVALIDARG;
    return serialize_signature(&d->Desc_1_1, d->Version, out);
}
/* Match only operations accepted by both ends of the bridge. The
 * immutable table in the device reply also avoids an RPC per query. */
static HRESULT format_support(const obj *dev, DXGI_FORMAT format, unsigned *support) {
    unsigned f = format;
    if (f > DXGI_FORMAT_B4G4R4A4_UNORM && (f < DXGI_FORMAT_P208 || f > DXGI_FORMAT_V408))
        return E_INVALIDARG;
    unsigned block = compressed_bit(f);
    if (!block && !(dev->dev.features & PW12_FORMAT_CAPS))
        return E_NOTIMPL;
    unsigned caps = format_caps(dev->dev.typed_caps, f);
    unsigned flags = 0;
    if (dev->dev.features & PW12_SAMPLED_DEPTH) {
        if (f == DXGI_FORMAT_R32_TYPELESS)
            flags |= D3D12_FORMAT_SUPPORT1_TEXTURE2D;
        if (f == DXGI_FORMAT_R32_FLOAT)
            flags |= D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE | D3D12_FORMAT_SUPPORT1_SHADER_LOAD;
    }
    if ((dev->dev.sampled_blocks & block) || (caps & PW12_CAP_SAMPLE))
        flags |= D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE |
                 D3D12_FORMAT_SUPPORT1_SHADER_LOAD;
    if (caps & PW12_CAP_RTV)
        flags |= D3D12_FORMAT_SUPPORT1_RENDER_TARGET;
    if (caps & PW12_CAP_BLEND)
        flags |= D3D12_FORMAT_SUPPORT1_BLENDABLE;
    if (caps & PW12_CAP_DEPTH)
        flags |= D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL;
    if (caps & PW12_CAP_VERTEX)
        flags |= D3D12_FORMAT_SUPPORT1_BUFFER | D3D12_FORMAT_SUPPORT1_IA_VERTEX_BUFFER;
    if (f == DXGI_FORMAT_R16_UINT || f == DXGI_FORMAT_R32_UINT)
        flags |= D3D12_FORMAT_SUPPORT1_BUFFER | D3D12_FORMAT_SUPPORT1_IA_INDEX_BUFFER;
    unsigned bit = storage_bit(f);
    if (dev->dev.storage_formats & bit) {
        flags |= D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_SHADER_LOAD |
                 D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW;
        if (dev->dev.filterable_storage & bit)
            flags |= D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE;
    }
    *support = flags;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE Device_CheckFeatureSupport(ID3D12Device *This, D3D12_FEATURE feature,
                                                            void *data, UINT size) {
    if (feature == D3D12_FEATURE_FEATURE_LEVELS) {
        if (!data || size != sizeof(D3D12_FEATURE_DATA_FEATURE_LEVELS))
            return E_INVALIDARG;
        D3D12_FEATURE_DATA_FEATURE_LEVELS *fl = data;
        if (!fl->NumFeatureLevels || !fl->pFeatureLevelsRequested)
            return E_INVALIDARG;
        D3D_FEATURE_LEVEL best = 0;
        for (UINT i = 0; i < fl->NumFeatureLevels; ++i) {
            D3D_FEATURE_LEVEL level = fl->pFeatureLevelsRequested[i];
            if (level > best && level <= D3D_FEATURE_LEVEL_11_0)
                best = level;
        }
        fl->MaxSupportedFeatureLevel = best;
        return S_OK;
    }
    if (feature == D3D12_FEATURE_SHADER_MODEL) {
        if (!data || size != sizeof(D3D12_FEATURE_DATA_SHADER_MODEL))
            return E_INVALIDARG;
        D3D12_FEATURE_DATA_SHADER_MODEL *sm = data;
        D3D_SHADER_MODEL requested = sm->HighestShaderModel;
        if (requested != D3D_SHADER_MODEL_5_1 &&
            (requested < D3D_SHADER_MODEL_6_0 || requested > D3D_HIGHEST_SHADER_MODEL))
            return E_INVALIDARG;
        if (requested > O->dev.shader_model)
            sm->HighestShaderModel = O->dev.shader_model;
        return S_OK;
    }
    if (feature == D3D12_FEATURE_D3D12_OPTIONS) {
        if (!data || size != sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS))
            return E_INVALIDARG;
        /* Use the lowest binding and heap tiers. Resource kinds, formats
         * and table sizes still go through the bridge's individual checks. */
        *(D3D12_FEATURE_DATA_D3D12_OPTIONS *)data = (D3D12_FEATURE_DATA_D3D12_OPTIONS){
            .ResourceBindingTier = D3D12_RESOURCE_BINDING_TIER_1,
            .TypedUAVLoadAdditionalFormats = O->dev.storage_formats == PW12_STORAGE_ALL,
            .ResourceHeapTier = D3D12_RESOURCE_HEAP_TIER_1};
        return S_OK;
    }
    if (feature == D3D12_FEATURE_D3D12_OPTIONS1) {
        if (!data || size != sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS1))
            return E_INVALIDARG;
        *(D3D12_FEATURE_DATA_D3D12_OPTIONS1 *)data = O->dev.wave;
        return S_OK;
    }
    if (feature == D3D12_FEATURE_SHADER_CACHE) {
        if (!data || size != sizeof(D3D12_FEATURE_DATA_SHADER_CACHE))
            return E_INVALIDARG;
        ((D3D12_FEATURE_DATA_SHADER_CACHE *)data)->SupportFlags = D3D12_SHADER_CACHE_SUPPORT_NONE;
        return S_OK;
    }
    if (feature == D3D12_FEATURE_D3D12_OPTIONS2) {
        if (!data || size != sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS2))
            return E_INVALIDARG;
        *(D3D12_FEATURE_DATA_D3D12_OPTIONS2 *)data = (D3D12_FEATURE_DATA_D3D12_OPTIONS2){
            .ProgrammableSamplePositionsTier = D3D12_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_NOT_SUPPORTED};
        return S_OK;
    }
    if (feature == D3D12_FEATURE_D3D12_OPTIONS3) {
        if (!data || size != sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS3))
            return E_INVALIDARG;
        *(D3D12_FEATURE_DATA_D3D12_OPTIONS3 *)data = (D3D12_FEATURE_DATA_D3D12_OPTIONS3){
            .WriteBufferImmediateSupportFlags = D3D12_COMMAND_LIST_SUPPORT_FLAG_NONE};
        return S_OK;
    }
    if (feature == D3D12_FEATURE_FORMAT_SUPPORT) {
        if (!data || size != sizeof(D3D12_FEATURE_DATA_FORMAT_SUPPORT))
            return E_INVALIDARG;
        D3D12_FEATURE_DATA_FORMAT_SUPPORT *f = data;
        unsigned support;
        TRY(format_support(O, f->Format, &support));
        f->Support1 = (D3D12_FORMAT_SUPPORT1)support;
        f->Support2 = support & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW
                          ? D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD | D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE
                          : D3D12_FORMAT_SUPPORT2_NONE;
        return S_OK;
    }
    if (feature == D3D12_FEATURE_FORMAT_INFO) {
        if (!data || size != sizeof(D3D12_FEATURE_DATA_FORMAT_INFO))
            return E_INVALIDARG;
        D3D12_FEATURE_DATA_FORMAT_INFO *info = data;
        unsigned support;
        TRY(format_support(O, info->Format, &support));
        if (info->Format != DXGI_FORMAT_UNKNOWN && !support)
            return E_INVALIDARG;
        info->PlaneCount = 1;
        return S_OK;
    }
    if (feature == D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS) {
        if (!data || size != sizeof(D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS))
            return E_INVALIDARG;
        D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS *levels = data;
        levels->NumQualityLevels = 0;
        if (!levels->SampleCount)
            return E_FAIL;
        if (levels->Flags & ~D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_TILED_RESOURCE)
            return E_INVALIDARG;
        unsigned support;
        TRY(format_support(O, levels->Format, &support));
        if (levels->SampleCount == 1 && !levels->Flags &&
            (levels->Format == DXGI_FORMAT_UNKNOWN || (support & D3D12_FORMAT_SUPPORT1_TEXTURE2D)))
            levels->NumQualityLevels = 1;
        return S_OK;
    }
    if (feature != D3D12_FEATURE_ROOT_SIGNATURE)
        return E_NOTIMPL;
    if (!data || size != sizeof(D3D12_FEATURE_DATA_ROOT_SIGNATURE))
        return E_INVALIDARG;
    D3D12_FEATURE_DATA_ROOT_SIGNATURE *version = data;
    if (!version->HighestVersion || version->HighestVersion > D3D_ROOT_SIGNATURE_VERSION_1_1)
        version->HighestVersion = D3D_ROOT_SIGNATURE_VERSION_1_1;
    return S_OK;
}
/* CPU-only descriptors never reach a shader. Keep their contents locally
 * until copied to a visible heap. A direct visible write changes the
 * guest's binding only after the renderer accepts it. */
static void write_view(obj *device, obj *heap, uint32_t index, unsigned op, struct pw12_range range) {
    if (!heap->heap.desc.Flags) {
        heap->heap.bindings[index] = range;
        return;
    }
    req r = MAKE(op, heap->id);
    r.a[0] = index;
    r.a[1] = range.resource;
    r.a[2] = range.offset;
    r.a[3] = range.size;
    HRESULT hr = rpc(r, NULL);
    if (FAILED(hr))
        device->fault = hr;
    else
        heap->heap.bindings[index] = range;
}
static void STDMETHODCALLTYPE Device_CreateConstantBufferView(ID3D12Device *This,
                                                              const D3D12_CONSTANT_BUFFER_VIEW_DESC *desc,
                                                              D3D12_CPU_DESCRIPTOR_HANDLE descriptor) {
    uint32_t index;
    obj *heap = lookup_descriptor(descriptor.ptr, CPU_BASE, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, &index);
    if (!heap || !desc || !desc->BufferLocation ||
        !pw12_cbv_range((uint32_t)desc->BufferLocation, desc->SizeInBytes)) {
        O->fault = E_INVALIDARG;
        return;
    }
    struct pw12_range range = {(uint32_t)(desc->BufferLocation >> 32), (uint32_t)desc->BufferLocation,
                               desc->SizeInBytes};
    write_view(O, heap, index, PW12_WRITE_CBV, range);
}
static void STDMETHODCALLTYPE Device_CreateShaderResourceView(ID3D12Device *This, ID3D12Resource *resource,
                                                              const D3D12_SHADER_RESOURCE_VIEW_DESC *desc,
                                                              D3D12_CPU_DESCRIPTOR_HANDLE descriptor) {
    uint32_t index;
    obj *heap = lookup_descriptor(descriptor.ptr, CPU_BASE, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, &index);
    if (!heap || (resource && !kind_of(resource, PW12_IMAGE))) {
        O->fault = E_INVALIDARG;
        return;
    }
    DXGI_FORMAT format = resource ? ((obj *)resource)->resource.desc.Format
                         : desc   ? desc->Format
                                  : DXGI_FORMAT_UNKNOWN;
    struct pw12_range view = resource ? (struct pw12_range){.resource = ((obj *)resource)->id}
                                      : (struct pw12_range){.offset = format};
    if (!resource && (!(O->dev.features & PW12_DEPTH_ONLY) || !null_texture_view(view))) {
        O->fault = UNSUPPORTED;
        return;
    }
    BOOL shadow = format == DXGI_FORMAT_R32_TYPELESS;
    if (format == DXGI_FORMAT_D32_FLOAT || (shadow && !desc) ||
        (desc && (desc->Format != (shadow ? DXGI_FORMAT_R32_FLOAT : format) ||
                  desc->ViewDimension != D3D12_SRV_DIMENSION_TEXTURE2D ||
                  desc->Shader4ComponentMapping != D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING ||
                  desc->Texture2D.MostDetailedMip || desc->Texture2D.PlaneSlice ||
                  desc->Texture2D.ResourceMinLODClamp != 0 ||
                  (desc->Texture2D.MipLevels != 1 && desc->Texture2D.MipLevels != UINT32_MAX)))) {
        O->fault = E_INVALIDARG;
        return;
    }
    write_view(O, heap, index, PW12_WRITE_SRV, view);
}
static void STDMETHODCALLTYPE Device_CreateUnorderedAccessView(ID3D12Device *This, ID3D12Resource *resource,
                                                               ID3D12Resource *counter_resource,
                                                               const D3D12_UNORDERED_ACCESS_VIEW_DESC *desc,
                                                               D3D12_CPU_DESCRIPTOR_HANDLE descriptor) {
    uint32_t index;
    obj *heap = lookup_descriptor(descriptor.ptr, CPU_BASE, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, &index);
    obj *img = (obj *)resource;
    if (counter_resource || !heap || !kind_of(img, PW12_IMAGE) ||
        img->resource.desc.Flags != D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS ||
        (desc && (desc->ViewDimension != D3D12_UAV_DIMENSION_TEXTURE2D ||
                  (desc->Format && desc->Format != img->resource.desc.Format) ||
                  desc->Texture2D.MipSlice || desc->Texture2D.PlaneSlice))) {
        O->fault = E_INVALIDARG;
        return;
    }
    write_view(O, heap, index, PW12_WRITE_UAV, (struct pw12_range){img->id, PW12_UAV_OFFSET, 0});
}
static BOOL encode_sampler(struct pw12_sampler *value, const D3D12_SAMPLER_DESC *desc) {
    if (!desc || ((unsigned)desc->Filter & ~(unsigned)D3D12_FILTER_MIN_MAG_MIP_LINEAR) ||
        desc->AddressU < D3D12_TEXTURE_ADDRESS_MODE_WRAP ||
        desc->AddressU > D3D12_TEXTURE_ADDRESS_MODE_BORDER ||
        desc->AddressV < D3D12_TEXTURE_ADDRESS_MODE_WRAP ||
        desc->AddressV > D3D12_TEXTURE_ADDRESS_MODE_BORDER ||
        desc->AddressW < D3D12_TEXTURE_ADDRESS_MODE_WRAP ||
        desc->AddressW > D3D12_TEXTURE_ADDRESS_MODE_BORDER ||
        /* Newer SDKs name zero COMPARISON_FUNC_NONE. This path accepts
         * only non-comparison filters, so the comparison is disabled. */
        (unsigned)desc->ComparisonFunc > D3D12_COMPARISON_FUNC_ALWAYS || !isfinite(desc->MinLOD) ||
        !isfinite(desc->MaxLOD) || desc->MinLOD > desc->MaxLOD || !isfinite(desc->MipLODBias) ||
        fabsf(desc->MipLODBias) > 15.99f || desc->MaxAnisotropy > 16)
        return FALSE;
    D3D12_STATIC_BORDER_COLOR color = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
    if (desc->AddressU == D3D12_TEXTURE_ADDRESS_MODE_BORDER ||
        desc->AddressV == D3D12_TEXTURE_ADDRESS_MODE_BORDER ||
        desc->AddressW == D3D12_TEXTURE_ADDRESS_MODE_BORDER) {
        const float *c = desc->BorderColor;
        if (c[0] == 0 && c[1] == 0 && c[2] == 0 && (c[3] == 0 || c[3] == 1)) {
            if (c[3])
                color = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
        } else if (c[0] == 1 && c[1] == 1 && c[2] == 1 && c[3] == 1)
            color = D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE;
        else
            return FALSE;
    }
    *value = (struct pw12_sampler){desc->Filter,
                                   desc->AddressU,
                                   desc->AddressV,
                                   desc->AddressW,
                                   desc->MipLODBias,
                                   desc->MaxAnisotropy,
                                   desc->ComparisonFunc,
                                   color,
                                   desc->MinLOD,
                                   desc->MaxLOD,
                                   0};
    return TRUE;
}
static void STDMETHODCALLTYPE Device_CreateSampler(ID3D12Device *This, const D3D12_SAMPLER_DESC *desc,
                                                   D3D12_CPU_DESCRIPTOR_HANDLE descriptor) {
    uint32_t index;
    obj *heap = lookup_descriptor(descriptor.ptr, CPU_BASE, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, &index);
    if (!heap) {
        O->fault = E_INVALIDARG;
        return;
    }
    struct pw12_sampler_write w = {.heap = heap->id, .index = index};
    if (!encode_sampler(&w.sampler, desc)) {
        O->fault = UNSUPPORTED;
        return;
    }
    if (!memcmp(heap->heap.samplers + index, &w.sampler, sizeof(w.sampler)))
        return;
    if (heap->heap.desc.Flags) {
        req r = MAKE(PW12_WRITE_SAMPLERS, O->id);
        r.a[0] = 1;
        HRESULT hr = send_bytes(r, &w, sizeof(w), NULL, NULL);
        if (FAILED(hr)) {
            O->fault = hr;
            return;
        }
    }
    heap->heap.samplers[index] = w.sampler;
}
static void STDMETHODCALLTYPE GraphicsCommandList_SetDescriptorHeaps(ID3D12GraphicsCommandList *This,
                                                                     UINT count,
                                                                     ID3D12DescriptorHeap *const *heaps) {
    uint32_t resource = 0, sampler = 0;
    if (count > 2 || (count && !heaps)) {
        O->fault = E_INVALIDARG;
        return;
    }
    for (UINT i = 0; i < count; ++i) {
        obj *h = (obj *)heaps[i];
        if (!kind_of(h, PW12_HEAP) || h->heap.desc.Flags != D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) {
            O->fault = E_INVALIDARG;
            return;
        }
        if (h->heap.bindings && !resource)
            resource = h->id;
        else if (h->heap.samplers && !sampler)
            sampler = h->id;
        else {
            O->fault = E_INVALIDARG;
            return;
        }
    }
    if (O->list.type == D3D12_COMMAND_LIST_TYPE_BUNDLE && O->list.heaps_set &&
        (O->list.heap != resource || O->list.sampler_heap != sampler)) {
        O->fault = E_INVALIDARG;
        return;
    }
    cmd *c = record(O, PW12_SET_HEAP);
    if (c) {
        c->id = O->list.heap = resource;
        c->other = O->list.sampler_heap = sampler;
        O->list.heaps_set = TRUE;
    }
}
static void set_root_table(ID3D12GraphicsCommandList *This, UINT root_parameter_index,
                           D3D12_GPU_DESCRIPTOR_HANDLE base, unsigned op) {
    uint32_t index;
    obj *heap = lookup_descriptor(base.ptr, GPU_BASE, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, &index);
    if (!heap)
        heap = lookup_descriptor(base.ptr, GPU_BASE, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, &index);
    if (!heap || root_parameter_index >= PW12_MAX_PARAMETERS) {
        O->fault = E_INVALIDARG;
        return;
    }
    cmd *c = record(O, op);
    if (c) {
        c->id = heap->id;
        c->aux = index;
        c->a[0] = root_parameter_index;
    }
}
static void STDMETHODCALLTYPE GraphicsCommandList_SetGraphicsRootDescriptorTable(
    ID3D12GraphicsCommandList *This, UINT root_parameter_index, D3D12_GPU_DESCRIPTOR_HANDLE base) {
    set_root_table(This, root_parameter_index, base, PW12_SET_TABLE);
}
static void STDMETHODCALLTYPE GraphicsCommandList_SetComputeRootDescriptorTable(
    ID3D12GraphicsCommandList *This, UINT root_parameter_index, D3D12_GPU_DESCRIPTOR_HANDLE base) {
    set_root_table(This, root_parameter_index, base, PW12_SET_COMPUTE_TABLE);
}

static void STDMETHODCALLTYPE GraphicsCommandList_SetGraphicsRoot32BitConstants(ID3D12GraphicsCommandList *This,
                                                                                UINT root_parameter_index,
                                                                                UINT constant_count,
                                                                                const void *data,
                                                                                UINT dst_offset) {
    if (root_parameter_index >= PW12_MAX_PARAMETERS || dst_offset > PW12_MAX_ROOT_WORDS ||
        constant_count > PW12_MAX_ROOT_WORDS - dst_offset || (constant_count && !data)) {
        O->fault = E_INVALIDARG;
        return;
    }
    const uint8_t *src = data;
    while (constant_count) {
        cmd *c = record(O, PW12_ROOT_CONSTANTS);
        if (!c)
            return;
        const unsigned words = sizeof(c->a) / sizeof(*c->a);
        unsigned n = constant_count > words ? words : constant_count;
        c->id = root_parameter_index;
        c->other = dst_offset;
        c->aux = n;
        memcpy(c->a, src, n * sizeof(uint32_t));
        src += n * sizeof(uint32_t);
        dst_offset += n;
        constant_count -= n;
    }
}
static void STDMETHODCALLTYPE GraphicsCommandList_SetGraphicsRoot32BitConstant(ID3D12GraphicsCommandList *This,
                                                                               UINT root_parameter_index,
                                                                               UINT data, UINT dst_offset) {
    GraphicsCommandList_SetGraphicsRoot32BitConstants(This, root_parameter_index, 1, &data, dst_offset);
}
