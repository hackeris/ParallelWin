/* Root signatures are portable data. Serializing, reflecting or changing
 * their version must also work before D3D12CreateDevice. The renderer
 * independently checks its binding limits at CreateRootSignature. */
HRESULT vkd3d_serialize_versioned_root_signature(const D3D12_VERSIONED_ROOT_SIGNATURE_DESC *, ID3DBlob **,
                                                 ID3DBlob **);
HRESULT vkd3d_create_root_signature_deserializer(const void *, SIZE_T, REFIID, void **);
HRESULT vkd3d_create_versioned_root_signature_deserializer(const void *, SIZE_T, REFIID, void **);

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
static BOOL distinct_bindings(struct root_binding *bindings, unsigned n) {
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
            return FALSE;
        ends[b->stage] = end;
        if (end > any)
            any = end;
    }
    return TRUE;
}
static HRESULT validate_root_layout(const D3D12_VERSIONED_ROOT_SIGNATURE_DESC *d) {
    if (!d || (d->Version != D3D_ROOT_SIGNATURE_VERSION_1_0 && d->Version != D3D_ROOT_SIGNATURE_VERSION_1_1))
        return E_INVALIDARG;
    BOOL old = d->Version == D3D_ROOT_SIGNATURE_VERSION_1_0;
    unsigned count = old ? d->Desc_1_0.NumParameters : d->Desc_1_1.NumParameters;
    unsigned ns = old ? d->Desc_1_0.NumStaticSamplers : d->Desc_1_1.NumStaticSamplers;
    const D3D12_STATIC_SAMPLER_DESC *samplers =
        old ? d->Desc_1_0.pStaticSamplers : d->Desc_1_1.pStaticSamplers;
    if (count > D3D12_MAX_ROOT_COST || ns > D3D12_MAX_LIVE_STATIC_SAMPLERS || (ns && !samplers) ||
        (count && (old ? !d->Desc_1_0.pParameters : !d->Desc_1_1.pParameters)))
        return E_INVALIDARG;

    /* The table entry size changed in 1.1. Read it using its real type. */
    unsigned cost = 0, capacity = ns;
    for (unsigned i = 0; i < count; ++i) {
        const D3D12_ROOT_PARAMETER *p = old ? d->Desc_1_0.pParameters + i : NULL;
        const D3D12_ROOT_PARAMETER1 *q = old ? NULL : d->Desc_1_1.pParameters + i;
        D3D12_ROOT_PARAMETER_TYPE type = old ? p->ParameterType : q->ParameterType;
        unsigned words = 2, slots = 1;
        if (type == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
            words = 1;
            slots = old ? p->DescriptorTable.NumDescriptorRanges : q->DescriptorTable.NumDescriptorRanges;
            if (!slots || slots > D3D12_MAX_SHADER_VISIBLE_DESCRIPTOR_HEAP_SIZE_TIER_2 ||
                (old ? !p->DescriptorTable.pDescriptorRanges : !q->DescriptorTable.pDescriptorRanges))
                return E_INVALIDARG;
        } else if (type == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS)
            words = old ? p->Constants.Num32BitValues : q->Constants.Num32BitValues;
        else if (type != D3D12_ROOT_PARAMETER_TYPE_SRV && type != D3D12_ROOT_PARAMETER_TYPE_CBV &&
                 type != D3D12_ROOT_PARAMETER_TYPE_UAV)
            return E_INVALIDARG;
        if (!words || words > D3D12_MAX_ROOT_COST - cost)
            return E_INVALIDARG;
        cost += words;
        capacity += slots;
    }
    struct root_binding local[64];
    struct root_binding *ranges = capacity <= 64 ? local : alloc_bytes(capacity * sizeof(*ranges));
    if (!ranges)
        return E_OUTOFMEMORY;
    unsigned n = 0;
    for (unsigned i = 0; i < count; ++i) {
        const D3D12_ROOT_PARAMETER *p = old ? d->Desc_1_0.pParameters + i : NULL;
        const D3D12_ROOT_PARAMETER1 *q = old ? NULL : d->Desc_1_1.pParameters + i;
        D3D12_ROOT_PARAMETER_TYPE type = old ? p->ParameterType : q->ParameterType;
        unsigned stage = old ? p->ShaderVisibility : q->ShaderVisibility;
        if (type == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
            unsigned size =
                old ? p->DescriptorTable.NumDescriptorRanges : q->DescriptorTable.NumDescriptorRanges;
            for (unsigned j = 0; j < size; ++j) {
                if (old) {
                    const D3D12_DESCRIPTOR_RANGE *r = p->DescriptorTable.pDescriptorRanges + j;
                    ranges[n++] = (struct root_binding){r->RangeType, r->RegisterSpace, stage,
                                                        r->BaseShaderRegister, r->NumDescriptors};
                } else {
                    const D3D12_DESCRIPTOR_RANGE1 *r = q->DescriptorTable.pDescriptorRanges + j;
                    ranges[n++] = (struct root_binding){r->RangeType, r->RegisterSpace, stage,
                                                        r->BaseShaderRegister, r->NumDescriptors};
                }
            }
        } else if (type == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
            D3D12_ROOT_CONSTANTS c = old ? p->Constants : q->Constants;
            ranges[n++] = (struct root_binding){D3D12_DESCRIPTOR_RANGE_TYPE_CBV, c.RegisterSpace, stage,
                                                c.ShaderRegister, 1};
        } else {
            unsigned range = type == D3D12_ROOT_PARAMETER_TYPE_SRV   ? D3D12_DESCRIPTOR_RANGE_TYPE_SRV
                             : type == D3D12_ROOT_PARAMETER_TYPE_UAV ? D3D12_DESCRIPTOR_RANGE_TYPE_UAV
                                                                     : D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
            unsigned space = old ? p->Descriptor.RegisterSpace : q->Descriptor.RegisterSpace;
            unsigned first = old ? p->Descriptor.ShaderRegister : q->Descriptor.ShaderRegister;
            ranges[n++] = (struct root_binding){range, space, stage, first, 1};
        }
    }
    for (unsigned i = 0; i < ns; ++i) {
        const D3D12_STATIC_SAMPLER_DESC *s = samplers + i;
        ranges[n++] = (struct root_binding){D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, s->RegisterSpace,
                                            s->ShaderVisibility, s->ShaderRegister, 1};
    }
    BOOL valid = distinct_bindings(ranges, n);
    if (ranges != local)
        free_bytes(ranges);
    return valid ? S_OK : E_INVALIDARG;
}
HRESULT WINAPI D3D12SerializeVersionedRootSignature(const D3D12_VERSIONED_ROOT_SIGNATURE_DESC *d,
                                                    ID3DBlob **out, ID3DBlob **error) {
    if (error)
        *error = NULL;
    if (!out)
        return E_POINTER;
    *out = NULL;
    TRY(validate_root_layout(d));
    return vkd3d_serialize_versioned_root_signature(d, out, error);
}
HRESULT WINAPI D3D12SerializeRootSignature(const D3D12_ROOT_SIGNATURE_DESC *d,
                                           D3D_ROOT_SIGNATURE_VERSION version, ID3DBlob **out,
                                           ID3DBlob **error) {
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC v = {.Version = version};
    if (d && version == D3D_ROOT_SIGNATURE_VERSION_1_0)
        v.Desc_1_0 = *d;
    else
        v.Version = 0;
    return D3D12SerializeVersionedRootSignature(&v, out, error);
}
static HRESULT deserialize_root(const void *data, SIZE_T size, REFIID iid, void **out, BOOL versioned) {
    if (!out)
        return E_POINTER;
    *out = NULL;
    if (!data || !iid || size < 32 || size > UINT32_MAX)
        return E_INVALIDARG;
    return versioned ? vkd3d_create_versioned_root_signature_deserializer(data, size, iid, out)
                     : vkd3d_create_root_signature_deserializer(data, size, iid, out);
}
HRESULT WINAPI D3D12CreateRootSignatureDeserializer(const void *data, SIZE_T size, REFIID iid, void **out) {
    return deserialize_root(data, size, iid, out, FALSE);
}
HRESULT WINAPI D3D12CreateVersionedRootSignatureDeserializer(const void *data, SIZE_T size, REFIID iid,
                                                             void **out) {
    return deserialize_root(data, size, iid, out, TRUE);
}
