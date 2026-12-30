/* Non-overlapping sampled 2D images in a native DEFAULT heap. Sharing
 * physical bytes among live images requires explicit alias tracking and
 * initialization rules beyond this subset. Retired placements can be reused. */
static HRESULT create_memory_heap(const request *r, struct slot *s) {
    if (!r->x)
        return E_INVALIDARG;
    if (r->x > MAX_LIVE_BYTES)
        return E_OUTOFMEMORY;
    const uint64_t alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    uint64_t charge = (r->x + alignment - 1) & ~(alignment - 1);
    if (charge > MAX_LIVE_BYTES - allocated)
        return E_OUTOFMEMORY;
    D3D12_HEAP_DESC desc = {
        .SizeInBytes = r->x,
        .Properties = {.Type = D3D12_HEAP_TYPE_DEFAULT, .CreationNodeMask = 1, .VisibleNodeMask = 1},
        .Alignment = alignment,
        .Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES};
    TRY(ID3D12Device_CreateHeap(device, &desc, &IID_ID3D12Heap, (void **)&s->as.memory_heap));
    s->w = (uint32_t)r->x;
    s->bytes = charge;
    allocated += charge;
    return S_OK;
}
static HRESULT place_texture(const request *r, struct slot *s, const D3D12_RESOURCE_DESC *desc) {
    struct slot *heap = get(r->a[5], PW12_MEMORY_HEAP);
    if (!heap || r->y >= heap->w)
        return E_INVALIDARG;
    /* Independently query the image's native tiling requirements. The PE
     * may skip GetResourceAllocationInfo or send a different description. */
    D3D12_RESOURCE_ALLOCATION_INFO info = ID3D12Device_GetResourceAllocationInfo(device, 0, 1, desc);
    if (!info.SizeInBytes || info.SizeInBytes > heap->w - r->y || !info.Alignment || r->y % info.Alignment ||
        (desc->Alignment && desc->Alignment != info.Alignment))
        return E_INVALIDARG;
    uint32_t end = (uint32_t)(r->y + info.SizeInBytes);
    for (unsigned i = 0; i < slot_count; ++i) {
        const struct slot *other = &slots[i];
        if (other->backing_id == r->a[5] && other->placed_start < end && r->y < other->placed_end)
            return OUT_OF_SCOPE;
    }
    TRY(ID3D12Device_CreatePlacedResource(device, heap->as.memory_heap, r->y, desc,
                                          (D3D12_RESOURCE_STATES)s->state, NULL, &IID_ID3D12Resource,
                                          (void **)&s->as.resource));
    heap->inflight++;
    s->backing_id = r->a[5];
    s->placed_start = (uint32_t)r->y;
    s->placed_end = end;
    return S_OK;
}
