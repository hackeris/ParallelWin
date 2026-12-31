/* No device exists here. Exercise independent reflection, including
 * register spaces, ranges that exceed renderer limits and version conversion. */
typedef HRESULT(WINAPI *deserialize_fn)(const void *, SIZE_T, REFIID, void **);
static int root_codec_test(HMODULE dll) {
    deserialize_fn legacy =
        (deserialize_fn)(uintptr_t)GetProcAddress(dll, "D3D12CreateRootSignatureDeserializer");
    deserialize_fn versioned =
        (deserialize_fn)(uintptr_t)GetProcAddress(dll, "D3D12CreateVersionedRootSignatureDeserializer");
    if (!legacy || !versioned)
        return 2;
    enum { size = 80 };
    D3D12_DESCRIPTOR_RANGE1 ranges[size];
    for (unsigned i = 0; i < size; ++i)
        ranges[i] = (D3D12_DESCRIPTOR_RANGE1){D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                                              2,
                                              2 * (i % 10),
                                              i / 10,
                                              D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE,
                                              3 * i};
    D3D12_ROOT_PARAMETER1 params[2] = {
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, .DescriptorTable = {size, ranges}},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS, .Constants = {2, 3, 24}}};
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc = {.Version = D3D_ROOT_SIGNATURE_VERSION_1_1,
                                                .Desc_1_1 = {.NumParameters = 2, .pParameters = params}};
    ID3DBlob *blob = NULL;
    ranges[0].BaseShaderRegister = 1;
    if (SUCCEEDED(serialize_versioned(&desc, &blob, NULL)) || blob)
        return 2;
    ranges[0].BaseShaderRegister = 0;
    params[1].Constants.Num32BitValues = 64;
    if (SUCCEEDED(serialize_versioned(&desc, &blob, NULL)) || blob)
        return 2;
    params[1].Constants.Num32BitValues = 24;
    OK(serialize_versioned(&desc, &blob, NULL));
    ID3D12VersionedRootSignatureDeserializer *v = NULL;
    ID3D12RootSignatureDeserializer *plain = NULL;
    const void *data = ID3D10Blob_GetBufferPointer(blob);
    SIZE_T bytes = ID3D10Blob_GetBufferSize(blob);
    if (SUCCEEDED(legacy(data, bytes - 1, &IID_ID3D12RootSignatureDeserializer, (void **)&plain)) || plain)
        return 2;
    OK(versioned(data, bytes, &IID_ID3D12VersionedRootSignatureDeserializer, (void **)&v));
    OK(legacy(data, bytes, &IID_ID3D12RootSignatureDeserializer, (void **)&plain));
    ID3D10Blob_Release(blob);
    const D3D12_VERSIONED_ROOT_SIGNATURE_DESC *original =
        ID3D12VersionedRootSignatureDeserializer_GetUnconvertedRootSignatureDesc(v);
    if (original->Version != desc.Version || original->Desc_1_1.NumParameters != 2 ||
        original->Desc_1_1.pParameters[0].DescriptorTable.NumDescriptorRanges != size ||
        memcmp(original->Desc_1_1.pParameters[0].DescriptorTable.pDescriptorRanges, ranges, sizeof(ranges)))
        return 2;
    const D3D12_VERSIONED_ROOT_SIGNATURE_DESC *converted = NULL;
    OK(ID3D12VersionedRootSignatureDeserializer_GetRootSignatureDescAtVersion(
        v, D3D_ROOT_SIGNATURE_VERSION_1_0, &converted));
    if (converted->Version != D3D_ROOT_SIGNATURE_VERSION_1_0)
        return 2;
    for (unsigned i = 0; i < 2; ++i) {
        const D3D12_ROOT_SIGNATURE_DESC *d =
            i ? &converted->Desc_1_0 : ID3D12RootSignatureDeserializer_GetRootSignatureDesc(plain);
        if (d->NumParameters != 2 || d->pParameters[1].Constants.Num32BitValues != 24 ||
            d->pParameters[0].DescriptorTable.NumDescriptorRanges != size)
            return 2;
        const D3D12_DESCRIPTOR_RANGE *last = d->pParameters[0].DescriptorTable.pDescriptorRanges + size - 1;
        if (last->RegisterSpace != 7 || last->BaseShaderRegister != 18 ||
            last->OffsetInDescriptorsFromTableStart != 237)
            return 2;
    }
    blob = NULL;
    OK(serialize(&converted->Desc_1_0, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, NULL));
    if (ID3D12VersionedRootSignatureDeserializer_Release(v) || ID3D12RootSignatureDeserializer_Release(plain))
        return 2;
    v = NULL;
    OK(versioned(ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob),
                 &IID_ID3D12VersionedRootSignatureDeserializer, (void **)&v));
    ID3D10Blob_Release(blob);
    OK(ID3D12VersionedRootSignatureDeserializer_GetRootSignatureDescAtVersion(
        v, D3D_ROOT_SIGNATURE_VERSION_1_1, &converted));
    if (converted->Version != D3D_ROOT_SIGNATURE_VERSION_1_1 ||
        converted->Desc_1_1.pParameters[0].DescriptorTable.NumDescriptorRanges != size ||
        converted->Desc_1_1.pParameters[1].Constants.RegisterSpace != 3)
        return 2;
    ID3D12VersionedRootSignatureDeserializer_Release(v);
    TRACE("D3D12_ROOT_CODEC_OK ranges=%u spaces=8 1.1->1.0->1.1", size);
    return 0;
}
