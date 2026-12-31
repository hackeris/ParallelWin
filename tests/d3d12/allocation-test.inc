/* Exercise the driver's batch padding for mixed descriptions and the
 * invalid-result sentinel. These queries do not create resources. */
static int allocation_test(ID3D12Device *dev) {
    const UINT64 align = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    D3D12_RESOURCE_DESC buffer = {.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                  .Width = align + 1,
                                  .Height = 1,
                                  .DepthOrArraySize = 1,
                                  .MipLevels = 1,
                                  .SampleDesc = {1, 0},
                                  .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    D3D12_RESOURCE_DESC color = {.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                 .Width = 257,
                                 .Height = 127,
                                 .DepthOrArraySize = 1,
                                 .MipLevels = 1,
                                 .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
                                 .SampleDesc = {1, 0},
                                 .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
    D3D12_RESOURCE_DESC depth = color;
    depth.Format = DXGI_FORMAT_D32_FLOAT;
    depth.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL | D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
    depth.MipLevels = 0;
    D3D12_RESOURCE_DESC items[21];
    D3D12_RESOURCE_DESC types[] = {buffer, color, depth};
    D3D12_RESOURCE_ALLOCATION_INFO info[3];
    for (UINT i = 0; i < 3; i++) {
        info[i] = ID3D12Device_GetResourceAllocationInfo(dev, 0, 1, &types[i]);
        UINT64 a = info[i].Alignment, n = info[i].SizeInBytes;
        if (a < align || (a & (a - 1)) || n == UINT64_MAX || n % a || n < (i ? 257 * 127 * 4 : 2 * align))
            return 2;
    }
    if (info[0].Alignment != align || info[0].SizeInBytes != 2 * align)
        return 2;
    UINT64 total = 0, maximum = 0;
    for (UINT i = 0; i < 21; i++) {
        UINT type = i % 3;
        items[i] = types[type];
        UINT64 a = info[type].Alignment;
        total = ((total + a - 1) & ~(a - 1)) + info[type].SizeInBytes;
        if (a > maximum)
            maximum = a;
    }
    D3D12_RESOURCE_ALLOCATION_INFO all = ID3D12Device_GetResourceAllocationInfo(dev, 1, 21, items);
    if (all.Alignment != maximum || all.SizeInBytes != total)
        return 2;
    D3D12_RESOURCE_DESC invalid = buffer;
    invalid.Width = UINT64_MAX;
    D3D12_RESOURCE_ALLOCATION_INFO no = ID3D12Device_GetResourceAllocationInfo(dev, 0, 1, &invalid);
    if (no.SizeInBytes != UINT64_MAX || no.Alignment != align)
        return 2;
    invalid = color;
    invalid.SampleDesc.Count = 4;
    no = ID3D12Device_GetResourceAllocationInfo(dev, 0, 1, &invalid);
    if (no.SizeInBytes != UINT64_MAX || no.Alignment != D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT)
        return 2;
    invalid = color;
    invalid.Format = DXGI_FORMAT_UNKNOWN;
    no = ID3D12Device_GetResourceAllocationInfo(dev, 0, 1, &invalid);
    if (no.SizeInBytes != UINT64_MAX)
        return 2;
    TRACE("allocation queries PASS resources=21 bytes=%llu align=%llu", (unsigned long long)all.SizeInBytes,
          (unsigned long long)all.Alignment);
    return 0;
}
