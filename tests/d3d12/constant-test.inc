/* A single lifetime mapping changes after the preceding frame retires.
 * Version 1.0 replays a closed list. Version 1.1 records DATA_STATIC
 * bindings afresh and also moves the view within the same upload buffer. */
struct constant_test {
    ID3D12Resource *upload, *local;
    UINT offset;
    D3D12_GPU_VIRTUAL_ADDRESS address;
    ID3D12DescriptorHeap *heap;
    uint8_t *mapped;
    D3D12_GPU_DESCRIPTOR_HANDLE handle;
    D3D12_CPU_DESCRIPTOR_HANDLE descriptor;
};
static HRESULT constant_signature(ID3DBlob **blob, int version, int direct) {
    D3D12_ROOT_SIGNATURE_FLAGS flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT |
                                       D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS |
                                       D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS |
                                       D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS |
                                       D3D12_ROOT_SIGNATURE_FLAG_DENY_PIXEL_SHADER_ROOT_ACCESS;
    if (version == 1) {
        D3D12_DESCRIPTOR_RANGE range = {D3D12_DESCRIPTOR_RANGE_TYPE_CBV, 1, 0, 0,
                                        D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND};
        D3D12_ROOT_PARAMETER p = {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                                  .DescriptorTable = {1, &range},
                                  .ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX};
        if (direct)
            p = (D3D12_ROOT_PARAMETER){.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV,
                                       .ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL};
        D3D12_ROOT_SIGNATURE_DESC desc = {1, &p, 0, NULL, flags};
        return serialize(&desc, D3D_ROOT_SIGNATURE_VERSION_1_0, blob, NULL);
    }
    D3D12_DESCRIPTOR_RANGE1 range = {
        D3D12_DESCRIPTOR_RANGE_TYPE_CBV,     1, 0, 0, D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC,
        D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND};
    D3D12_ROOT_PARAMETER1 p = {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                               .DescriptorTable = {1, &range},
                               .ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX};
    if (direct)
        p = (D3D12_ROOT_PARAMETER1){.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV,
                                    .Descriptor = {0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC},
                                    .ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX};
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc = {.Version = D3D_ROOT_SIGNATURE_VERSION_1_1,
                                                .Desc_1_1 = {1, &p, 0, NULL, flags}};
    return serialize_versioned(&desc, blob, NULL);
}
static int create_constant(ID3D12Device *dev, struct constant_test *t, int version, int direct,
                           int default_cbv) {
    if (!direct) {
        D3D12_DESCRIPTOR_HEAP_DESC hd = {.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                         .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
                                         .NumDescriptors = version == 1 ? 1 : HEAP_COUNT};
        OK(ID3D12Device_CreateDescriptorHeap(dev, &hd, &IID_ID3D12DescriptorHeap, (void **)&t->heap));
        t->handle = ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(t->heap);
        t->descriptor = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(t->heap);
        UINT stride = ID3D12Device_GetDescriptorHandleIncrementSize(dev, hd.Type);
        t->handle.ptr += (hd.NumDescriptors - 1) * stride;
        t->descriptor.ptr += (hd.NumDescriptors - 1) * stride;
    }
    D3D12_HEAP_PROPERTIES hp = {.Type = D3D12_HEAP_TYPE_UPLOAD, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    D3D12_RESOURCE_DESC buffer = {.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                  .Width = version == 1 ? 256 : 131072,
                                  .Height = 1,
                                  .DepthOrArraySize = 1,
                                  .MipLevels = 1,
                                  .SampleDesc = {1, 0},
                                  .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    OK(ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &buffer,
                                            D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource,
                                            (void **)&t->upload));
    if (default_cbv) {
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        OK(ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &buffer,
                                                D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                                (void **)&t->local));
    }
    D3D12_RANGE none = {0, 0};
    OK(ID3D12Resource_Map(t->upload, 0, &none, (void **)&t->mapped));
    return 0;
}
static void update_constant(ID3D12Device *dev, struct constant_test *t, int version, unsigned frame) {
    const unsigned offset = version == 1 ? 0 : frame == 2 ? 131072 - 256 : 256;
    t->offset = offset;
    D3D12_GPU_VIRTUAL_ADDRESS address =
        ID3D12Resource_GetGPUVirtualAddress(t->local ? t->local : t->upload) + offset;
    if (!t->heap)
        t->address = address;
    else if (!frame || (version == 2 && frame == 2)) {
        D3D12_CONSTANT_BUFFER_VIEW_DESC desc = {address, 256};
        ID3D12Device_CreateConstantBufferView(dev, &desc, t->descriptor);
    }
    const float values[8] = {frame * 0.5f, 0, 0, 0, frame != 2, frame != 0, 0, 1};
    memcpy(t->mapped + offset, values, sizeof(values));
}
static uint32_t constant_color(unsigned frame, unsigned x, unsigned width) {
    const uint32_t colors[3] = {0xff0000ffu, 0xff00ffffu, 0xff00ff00u};
    return 2 * (2 * x + 1) < frame * width ? 0xffff0000u : colors[frame];
}
static void release_constant(struct constant_test *t) {
    D3D12_RANGE none = {0, 0};
    ID3D12Resource_Unmap(t->upload, 0, &none);
    ID3D12Resource_Release(t->upload);
    if (t->local)
        ID3D12Resource_Release(t->local);
    if (t->heap)
        ID3D12DescriptorHeap_Release(t->heap);
}

/* Each graphics stage can use its own b0. Replacing either visibility by
 * ALL during serialization would introduce a register collision. */
static int check_cbv_visibility(ID3D12Device *device, unsigned version) {
    ID3DBlob *blob = NULL;
    ID3D12RootSignature *root = NULL;
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        D3D12_SHADER_VISIBILITY second = attempt ? D3D12_SHADER_VISIBILITY_ALL : D3D12_SHADER_VISIBILITY_PIXEL;
        HRESULT hr;
        if (version == 1) {
            D3D12_ROOT_PARAMETER p[2] = {
                {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV,
                 .ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX},
                {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV, .ShaderVisibility = second}};
            D3D12_ROOT_SIGNATURE_DESC desc = {2, p};
            hr = serialize(&desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, NULL);
        } else {
            D3D12_ROOT_PARAMETER1 p[2] = {
                {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV,
                 .ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX},
                {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV, .ShaderVisibility = second}};
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc = {.Version = D3D_ROOT_SIGNATURE_VERSION_1_1,
                                                        .Desc_1_1 = {2, p}};
            hr = serialize_versioned(&desc, &blob, NULL);
        }
        if (attempt) {
            if (SUCCEEDED(hr) || blob) {
                TRACE("FAIL overlapping root CBV stages");
                return 2;
            }
            break;
        }
        OK(hr);
        OK(ID3D12Device_CreateRootSignature(device, 0, ID3D10Blob_GetBufferPointer(blob),
                                            ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature,
                                            (void **)&root));
        ID3D12RootSignature_Release(root);
        ID3D10Blob_Release(blob);
        blob = NULL;
    }
    TRACE("root CBV 1.%u visibility PASS", version - 1);
    return 0;
}
