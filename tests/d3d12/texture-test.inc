/* Odd dimensions avoid texel-boundary ties. A padded 257 x 131 image must
 * span several transport messages while preserving every upload row. */
enum { TEX_WIDTH = 257, TEX_HEIGHT = 131, HEAP_COUNT = 1024 };
typedef HRESULT(WINAPI *serialize_versioned_fn)(const D3D12_VERSIONED_ROOT_SIGNATURE_DESC *, ID3DBlob **,
                                                ID3DBlob **);
static serialize_versioned_fn serialize_versioned;
static int test_typeless;
struct sample_texture {
    ID3D12Resource *image, *upload;
    ID3D12DescriptorHeap *heap;
    D3D12_GPU_DESCRIPTOR_HANDLE handle;
    int persistent;
};
static uint32_t texel(DXGI_FORMAT format, unsigned x, unsigned y) {
    if (format == DXGI_FORMAT_R8_UNORM || format == DXGI_FORMAT_R8_TYPELESS)
        return 0xff000000u | (x & 255u);
    if (format == DXGI_FORMAT_R32_TYPELESS)
        return 0xff000000u | (x & 1 ? 255u : 0u);
    if (format == DXGI_FORMAT_R32G32B32A32_TYPELESS)
        return 0xff0000ffu | (x & 1 ? 0xff00u : 0) | (y & 1 ? 0xff0000u : 0);
    if (format == DXGI_FORMAT_R8G8B8A8_TYPELESS || format == DXGI_FORMAT_B8G8R8A8_TYPELESS)
        return 0xff008000u | (x & 1 ? 255u : 0u) | (y & 1 ? 0xff0000u : 0u);
    return 0xff000000u | ((x ^ y) & 255u) << 16 | (y & 255u) << 8 | (x & 255u);
}
static int bind_sample_view(ID3D12Device *dev, ID3D12GraphicsCommandList *list, struct sample_texture *t,
                            DXGI_FORMAT format, unsigned slot, int srgb) {
    if (format == DXGI_FORMAT_R8G8B8A8_TYPELESS)
        format = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
    if (format == DXGI_FORMAT_B8G8R8A8_TYPELESS)
        format = srgb ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM;
    if (format == DXGI_FORMAT_R8_TYPELESS)
        format = DXGI_FORMAT_R8_UNORM;
    if (format == DXGI_FORMAT_R32_TYPELESS)
        format = DXGI_FORMAT_R32_FLOAT;
    if (format == DXGI_FORMAT_R32G32B32A32_TYPELESS)
        format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(t->heap);
    t->handle = ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(t->heap);
    unsigned stride = ID3D12Device_GetDescriptorHandleIncrementSize(dev, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    if (!cpu.ptr || !t->handle.ptr || !stride)
        return 2;
    cpu.ptr += stride * slot;
    t->handle.ptr += stride * slot;
    D3D12_SHADER_RESOURCE_VIEW_DESC view = {.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
                                            .Format = format,
                                            .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                                            .Texture2D = {.MipLevels = 1}};
    ID3D12Device_CreateShaderResourceView(dev, t->image, &view, cpu);
    OK(ID3D12Device_GetDeviceRemovedReason(dev));
    ID3D12GraphicsCommandList_SetDescriptorHeaps(list, 1, &t->heap);
    ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(list, 0, t->handle);
    return 0;
}
static HRESULT texture_signature(ID3DBlob **blob, int version) {
    D3D12_STATIC_SAMPLER_DESC sampler = {.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT,
                                         .AddressU = D3D12_TEXTURE_ADDRESS_MODE_BORDER,
                                         .AddressV = D3D12_TEXTURE_ADDRESS_MODE_BORDER,
                                         .AddressW = D3D12_TEXTURE_ADDRESS_MODE_BORDER,
                                         .ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER,
                                         .MaxLOD = D3D12_FLOAT32_MAX,
                                         .ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL};
    if (version == 1) {
        D3D12_DESCRIPTOR_RANGE range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0,
                                        D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND};
        D3D12_ROOT_PARAMETER p = {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                                  .DescriptorTable = {1, &range},
                                  .ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL};
        D3D12_ROOT_SIGNATURE_DESC desc = {1, &p, 1, &sampler,
                                          D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
        return serialize(&desc, D3D_ROOT_SIGNATURE_VERSION_1_0, blob, NULL);
    }
    D3D12_DESCRIPTOR_RANGE1 range = {
        D3D12_DESCRIPTOR_RANGE_TYPE_SRV,     1, 0, 0, D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC,
        D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND};
    D3D12_ROOT_PARAMETER1 p = {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
                               .DescriptorTable = {1, &range},
                               .ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL};
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC d = {
        .Version = D3D_ROOT_SIGNATURE_VERSION_1_1,
        .Desc_1_1 = {1, &p, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT}};
    return serialize_versioned(&d, blob, NULL);
}
static int prepare_texture(ID3D12Device *dev, ID3D12GraphicsCommandList *list, struct sample_texture *t,
                           int version, DXGI_FORMAT format) {
    D3D12_FEATURE_DATA_ROOT_SIGNATURE support = {D3D_ROOT_SIGNATURE_VERSION_1_1};
    OK(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_ROOT_SIGNATURE, &support, sizeof(support)));
    if (support.HighestVersion != D3D_ROOT_SIGNATURE_VERSION_1_1)
        return 2;
    D3D12_DESCRIPTOR_HEAP_DESC hd = {.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                     .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
                                     .NumDescriptors = version == 1 ? 1 : HEAP_COUNT};
    OK(ID3D12Device_CreateDescriptorHeap(dev, &hd, &IID_ID3D12DescriptorHeap, (void **)&t->heap));
    D3D12_HEAP_PROPERTIES hp = {.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1};
    D3D12_RESOURCE_DESC d = {.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                             .Width = TEX_WIDTH,
                             .Height = TEX_HEIGHT,
                             .Format = format ? format : DXGI_FORMAT_R8G8B8A8_UNORM,
                             .MipLevels = 1,
                             .DepthOrArraySize = 1,
                             .SampleDesc = {1, 0}};
    OK(ID3D12Device_CreateCommittedResource(dev, &hp, 0, &d, D3D12_RESOURCE_STATE_COPY_DEST, NULL,
                                            &IID_ID3D12Resource, (void **)&t->image));
    if (ID3D12Resource_GetDesc(t->image).Format != d.Format)
        return 2;
    D3D12_TEXTURE_COPY_LOCATION source = {.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    UINT64 bytes = 0;
    ID3D12Device_GetCopyableFootprints(dev, &d, 0, 1, 0, &source.PlacedFootprint, NULL, NULL, &bytes);
    if (bytes < 65536 || bytes > 1024 * 1024)
        return 2;
    hp.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC buf = {.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                               .Width = bytes,
                               .Height = 1,
                               .DepthOrArraySize = 1,
                               .MipLevels = 1,
                               .SampleDesc = {1, 0},
                               .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    OK(ID3D12Device_CreateCommittedResource(dev, &hp, 0, &buf, D3D12_RESOURCE_STATE_GENERIC_READ, NULL,
                                            &IID_ID3D12Resource, (void **)&t->upload));
    source.pResource = t->upload;
    D3D12_RANGE none = {0, 0};
    void *buffer = NULL;
    OK(ID3D12Resource_Map(t->upload, 0, &none, &buffer));
    unsigned pitch = source.PlacedFootprint.Footprint.RowPitch;
    for (unsigned y = 0; y < TEX_HEIGHT; y++)
        for (unsigned x = 0; x < TEX_WIDTH; x++) {
            uint32_t pixel = texel(format, x, y);
            if (format == DXGI_FORMAT_R8_UNORM || format == DXGI_FORMAT_R8_TYPELESS)
                ((uint8_t *)buffer)[y * pitch + x] = (uint8_t)pixel;
            else if (format == DXGI_FORMAT_R32_TYPELESS)
                ((float *)buffer)[y * (pitch / 4) + x] = (float)(x & 1);
            else if (format == DXGI_FORMAT_R32G32B32A32_TYPELESS) {
                float *v = (float *)buffer + y * (pitch / 4) + 4 * x;
                for (unsigned k = 0; k < 4; ++k)
                    v[k] = (float)((pixel >> (8 * k)) & 255u) / 255.0f;
            } else {
                /* Force the unused X byte to zero. Sampling must return A = 1. */
                if (format == DXGI_FORMAT_B8G8R8X8_UNORM)
                    pixel = (pixel & 255u) << 16 | (pixel & 0xff00u) | ((pixel >> 16) & 255u);
                if (format == DXGI_FORMAT_B8G8R8A8_TYPELESS)
                    pixel = (pixel & 255u) << 16 | (pixel & 0xff00ff00u) | ((pixel >> 16) & 255u);
                ((uint32_t *)buffer)[y * (pitch / 4) + x] = pixel;
            }
        }
    t->persistent = version == 2;
    if (!t->persistent)
        ID3D12Resource_Unmap(t->upload, 0, NULL);
    D3D12_TEXTURE_COPY_LOCATION dest = {.pResource = t->image,
                                        .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    ID3D12GraphicsCommandList_CopyTextureRegion(list, &dest, 0, 0, 0, &source, NULL);
    D3D12_RESOURCE_BARRIER transition = {
        .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {.pResource = t->image,
                       .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                       .StateBefore = D3D12_RESOURCE_STATE_COPY_DEST,
                       .StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE}};
    ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &transition);
    if (bind_sample_view(dev, list, t, d.Format, hd.NumDescriptors - 1, 0))
        return 2;
    TRACE("texture bytes=%llu pitch=%u slot=%u persistent=%d", (unsigned long long)bytes, pitch,
          hd.NumDescriptors - 1, t->persistent);
    return 0;
}
static void release_texture(struct sample_texture *t) {
    D3D12_RANGE none = {0, 0};
    if (t->persistent)
        ID3D12Resource_Unmap(t->upload, 0, &none);
    ID3D12DescriptorHeap_Release(t->heap);
    ID3D12Resource_Release(t->image);
    ID3D12Resource_Release(t->upload);
}
