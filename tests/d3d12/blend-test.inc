/* Mix a yellow triangle with the opaque blue clear. Quantized factors are
 * chosen to give exact 8-bit results across fixed-point UNORM backends. */
enum blend_test { BLEND_NONE, BLEND_ALPHA, BLEND_ADD_MASK, BLEND_DYNAMIC, BLEND_MIN_MAX };
static void set_blend(D3D12_BLEND_DESC *blend, enum blend_test test) {
    D3D12_RENDER_TARGET_BLEND_DESC *rt = blend->RenderTarget;
    rt->BlendEnable = TRUE;
    rt->SrcBlend = D3D12_BLEND_SRC_ALPHA;
    rt->DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    rt->BlendOp = D3D12_BLEND_OP_ADD;
    rt->SrcBlendAlpha = D3D12_BLEND_ONE;
    rt->DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    rt->BlendOpAlpha = D3D12_BLEND_OP_ADD;
    if (test == BLEND_ADD_MASK) {
        blend->IndependentBlendEnable = TRUE;
        rt->SrcBlend = rt->DestBlend = D3D12_BLEND_ONE;
        rt->DestBlendAlpha = D3D12_BLEND_ONE;
        rt->BlendOpAlpha = D3D12_BLEND_OP_REV_SUBTRACT;
        rt->RenderTargetWriteMask =
            D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_BLUE | D3D12_COLOR_WRITE_ENABLE_ALPHA;
    } else if (test == BLEND_DYNAMIC) {
        rt->SrcBlend = rt->SrcBlendAlpha = D3D12_BLEND_BLEND_FACTOR;
        rt->DestBlend = rt->DestBlendAlpha = D3D12_BLEND_INV_BLEND_FACTOR;
    } else if (test == BLEND_MIN_MAX) {
        rt->SrcBlend = rt->DestBlend = rt->DestBlendAlpha = D3D12_BLEND_ONE;
        rt->BlendOp = D3D12_BLEND_OP_MAX;
        rt->BlendOpAlpha = D3D12_BLEND_OP_MIN;
    }
}
static void draw_dynamic_blend(ID3D12GraphicsCommandList *list, const D3D12_RECT *scissor) {
    const FLOAT factor[4] = {51.0f / 255, 153.0f / 255, 204.0f / 255, 64.0f / 255};
    D3D12_RECT left = *scissor, right = *scissor;
    left.right = right.left = (left.right + 1) / 2;
    ID3D12GraphicsCommandList_OMSetBlendFactor(list, factor);
    ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &left);
    ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
    ID3D12GraphicsCommandList_OMSetBlendFactor(list, NULL);
    ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &right);
    ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
}
static uint32_t blend_color(enum blend_test test, unsigned x, unsigned width) {
    switch (test) {
    case BLEND_ALPHA:
        return 0xffbf4040u;
    case BLEND_ADD_MASK:
        return 0xbfff00ffu;
    case BLEND_DYNAMIC:
        return x < width / 2 ? 0xbf339933u : 0x0000ffffu;
    case BLEND_MIN_MAX:
        return 0x40ffffffu;
    default:
        return 0;
    }
}
