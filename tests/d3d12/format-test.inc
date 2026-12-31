/* D3D applications enumerate levels in both orders and may ask only for
 * newer versions. Never substitute an unrequested feature level. */
static int capability_test(ID3D12Device *dev) {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_11_1,
                                        D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1};
    D3D12_FEATURE_DATA_FEATURE_LEVELS fl = {ARRAYSIZE(levels), levels, 0};
    OK(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_FEATURE_LEVELS, &fl, sizeof(fl)));
    if (fl.MaxSupportedFeatureLevel != D3D_FEATURE_LEVEL_11_0)
        return 2;
    fl.NumFeatureLevels = 3;
    OK(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_FEATURE_LEVELS, &fl, sizeof(fl)));
    if (fl.MaxSupportedFeatureLevel != 0)
        return 2;
    fl.NumFeatureLevels = 0;
    if (ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_FEATURE_LEVELS, &fl, sizeof(fl)) != E_INVALIDARG)
        return 2;
    fl.NumFeatureLevels = 1;
    fl.pFeatureLevelsRequested = NULL;
    if (ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_FEATURE_LEVELS, &fl, sizeof(fl)) != E_INVALIDARG)
        return 2;
    D3D12_FEATURE_DATA_SHADER_MODEL bad = {(D3D_SHADER_MODEL)0x70};
    if (ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_SHADER_MODEL, &bad, sizeof(bad)) != E_INVALIDARG ||
        ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_SHADER_MODEL, &bad, 0) != E_INVALIDARG)
        return 2;
    D3D12_FEATURE_DATA_SHADER_MODEL sm = {D3D_SHADER_MODEL_6_6}, old = {D3D_SHADER_MODEL_5_1};
    OK(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm)));
    OK(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_SHADER_MODEL, &old, sizeof(old)));
    if ((sm.HighestShaderModel != D3D_SHADER_MODEL_5_1 && sm.HighestShaderModel != D3D_SHADER_MODEL_6_0) ||
        old.HighestShaderModel != D3D_SHADER_MODEL_5_1)
        return 2;
    D3D12_FEATURE_DATA_D3D12_OPTIONS opts;
    D3D12_FEATURE_DATA_D3D12_OPTIONS1 wave;
    memset(&opts, 0xff, sizeof(opts));
    memset(&wave, 0xff, sizeof(wave));
    OK(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_D3D12_OPTIONS, &opts, sizeof(opts)));
    OK(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_D3D12_OPTIONS1, &wave, sizeof(wave)));
    if (opts.ResourceBindingTier != D3D12_RESOURCE_BINDING_TIER_1 || opts.ResourceHeapTier != D3D12_RESOURCE_HEAP_TIER_1 ||
        (wave.WaveOps && (sm.HighestShaderModel < D3D_SHADER_MODEL_6_0 || !wave.WaveLaneCountMin ||
                          wave.WaveLaneCountMin > wave.WaveLaneCountMax)) ||
        (!wave.WaveOps && (wave.WaveLaneCountMin || wave.WaveLaneCountMax || wave.TotalLaneCount)))
        return 2;
    TRACE("caps FL=11_0 SM=%x waves=%u-%u typedUAV=%u", (unsigned)sm.HighestShaderModel,
          wave.WaveLaneCountMin, wave.WaveLaneCountMax, opts.TypedUAVLoadAdditionalFormats);
    return 0;
}

/* Public queries must identify the same typed uses exercised by the
 * draw tests. The old protocol supports no typed UAV images. */
static int format_test(ID3D12Device *dev) {
    D3D12_FEATURE_DATA_D3D12_OPTIONS options;
    OK(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options)));
    const unsigned sample = D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_SHADER_LOAD |
                            D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE;
    const unsigned color = sample | D3D12_FORMAT_SUPPORT1_RENDER_TARGET | D3D12_FORMAT_SUPPORT1_BLENDABLE;
    const unsigned vertex = D3D12_FORMAT_SUPPORT1_BUFFER | D3D12_FORMAT_SUPPORT1_IA_VERTEX_BUFFER;
    const unsigned index = D3D12_FORMAT_SUPPORT1_BUFFER | D3D12_FORMAT_SUPPORT1_IA_INDEX_BUFFER;
    const struct {
        DXGI_FORMAT format;
        unsigned expected;
    } cases[] = {{DXGI_FORMAT_R8G8B8A8_UNORM, color | vertex},
                 {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, color},
                 {DXGI_FORMAT_B8G8R8A8_UNORM, color},
                 {DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, color},
                 {DXGI_FORMAT_B8G8R8X8_UNORM, color},
                 {DXGI_FORMAT_B8G8R8X8_UNORM_SRGB, color},
                 {DXGI_FORMAT_R8_UNORM, color},
                 {DXGI_FORMAT_D32_FLOAT, D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL},
                 {DXGI_FORMAT_R32G32B32_FLOAT, vertex},
                 {DXGI_FORMAT_R32G32B32A32_FLOAT, vertex},
                 {DXGI_FORMAT_R16_UINT, index},
                 {DXGI_FORMAT_R32_UINT, index},
                 {DXGI_FORMAT_R16G16B16A16_FLOAT, 0}};
    unsigned n = sizeof(cases) / sizeof(*cases);
    for (unsigned i = 0; i < n; ++i) {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT fmt = {cases[i].format, ~0u, ~0u};
        OK(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_FORMAT_SUPPORT, &fmt, sizeof(fmt)));
        unsigned expected = cases[i].expected, extra = 0;
        if (options.TypedUAVLoadAdditionalFormats || cases[i].format == DXGI_FORMAT_R32_UINT) {
            switch (cases[i].format) {
            case DXGI_FORMAT_R32_UINT:
                if (!options.TypedUAVLoadAdditionalFormats &&
                    !(fmt.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW))
                    break;
                /* fall through */
            case DXGI_FORMAT_R16_UINT:
            case DXGI_FORMAT_R8G8B8A8_UNORM:
            case DXGI_FORMAT_R8_UNORM:
            case DXGI_FORMAT_R16G16B16A16_FLOAT:
            case DXGI_FORMAT_R32G32B32A32_FLOAT:
                expected |= D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_SHADER_LOAD |
                            D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW;
                if (fmt.Format == DXGI_FORMAT_R16G16B16A16_FLOAT || fmt.Format == DXGI_FORMAT_R32G32B32A32_FLOAT)
                    expected |= fmt.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE;
                extra = D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD | D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE;
                break;
            default:
                break;
            }
        }
        if (fmt.Format != cases[i].format || fmt.Support1 != expected || fmt.Support2 != extra) {
            TRACE("format mismatch %u got=%x/%x expected=%x/%x", fmt.Format, fmt.Support1, fmt.Support2,
                  expected, extra);
            return 2;
        }
        if (fmt.Support1) {
            D3D12_FEATURE_DATA_FORMAT_INFO info = {.Format = fmt.Format};
            OK(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_FORMAT_INFO, &info, sizeof(info)));
            if (info.Format != fmt.Format || info.PlaneCount != 1)
                return 2;
        }
        for (UINT count = 1; count <= 8; count *= 2) {
            D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS q = {
                .Format = fmt.Format, .SampleCount = count, .NumQualityLevels = ~0u};
            OK(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &q, sizeof(q)));
            if (q.NumQualityLevels != (count == 1 && !!(fmt.Support1 & D3D12_FORMAT_SUPPORT1_TEXTURE2D)))
                return 2;
        }
    }
    D3D12_FEATURE_DATA_FORMAT_SUPPORT invalid = {.Format = DXGI_FORMAT_FORCE_UINT};
    if (ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_FORMAT_SUPPORT, &invalid, sizeof(invalid)) !=
        E_INVALIDARG)
        return 2;
    invalid.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    if (ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_FORMAT_SUPPORT, &invalid, sizeof(invalid) - 1) !=
        E_INVALIDARG)
        return 2;
    D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS q = {.Format = invalid.Format, .NumQualityLevels = ~0u};
    if (SUCCEEDED(
            ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &q, sizeof(q))) ||
        q.NumQualityLevels)
        return 2;
    TRACE("format queries PASS typed=%u sample_counts=%u planes=1", n, n * 4);
    return 0;
}
