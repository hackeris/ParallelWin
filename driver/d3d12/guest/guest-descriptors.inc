/* CopyDescriptors runs on the CPU timeline. The source and destination
 * range boundaries may differ. Snapshot the source descriptors before
 * overwriting a slot, even if both ranges use the same non-visible heap. */
struct descriptor_ranges {
    UINT count;
    const D3D12_CPU_DESCRIPTOR_HANDLE *handles;
    const UINT *sizes;
};
static HRESULT descriptor_count(struct descriptor_ranges ranges, UINT *total) {
    if (ranges.count > PW12_MAX_VIEWS || (ranges.count && !ranges.handles))
        return E_INVALIDARG;
    *total = 0;
    for (UINT i = 0; i < ranges.count; ++i) {
        UINT n = ranges.sizes ? ranges.sizes[i] : 1;
        if (n > PW12_MAX_VIEWS - *total)
            return E_INVALIDARG;
        *total += n;
    }
    return S_OK;
}
static HRESULT descriptor_layout(struct descriptor_ranges ranges, D3D12_DESCRIPTOR_HEAP_TYPE type, BOOL source,
                                 struct pw12_view_write *writes, UINT total) {
    UINT at = 0;
    for (UINT i = 0; i < ranges.count; ++i) {
        UINT n = ranges.sizes ? ranges.sizes[i] : 1;
        if (!n)
            continue;
        uint32_t first;
        obj *heap = lookup_descriptor(ranges.handles[i].ptr, CPU_BASE, type, &first);
        if (!heap || n > heap->heap.desc.NumDescriptors - first || n > total - at ||
            (source && heap->heap.desc.Flags))
            return E_INVALIDARG;
        for (UINT j = 0; j < n; ++j) {
            unsigned index = first + j;
            struct pw12_view_write *w = writes + at++;
            if (source) {
                if (heap->heap.samplers) {
                    if (!heap->heap.samplers[index].address_u)
                        return E_INVALIDARG;
                    w->binding = (struct pw12_range){heap->id, index, 0};
                } else if (heap->heap.bindings)
                    w->binding = heap->heap.bindings[index];
                else
                    w->binding = (struct pw12_range){heap->heap.attachments[index].target,
                                                     heap->heap.attachments[index].read_only,
                                                     heap->heap.attachments[index].color_format};
                if (!w->binding.resource && !(heap->heap.bindings && null_texture_view(w->binding)))
                    return E_INVALIDARG;
            } else {
                w->heap = heap->id;
                w->index = index;
            }
        }
    }
    return at == total ? S_OK : E_INVALIDARG;
}
/* Samplers have no backing resource. Snapshot their full description from
 * the source CPU heap before changing any destination descriptor. */
static HRESULT copy_samplers(obj *device, const struct pw12_view_write *layout, UINT count) {
    struct pw12_sampler_write local[16];
    struct pw12_sampler_write *batch = count <= 16 ? local : alloc_bytes(count * sizeof(*batch));
    if (!batch)
        return E_OUTOFMEMORY;
    UINT visible = 0;
    BOOL changed = FALSE;
    for (UINT i = 0; i < count; ++i) {
        const struct pw12_view_write *entry = layout + i;
        obj *src = descriptor_heaps[entry->binding.resource % object_slots];
        obj *dst = descriptor_heaps[entry->heap % object_slots];
        struct pw12_sampler_write w = {entry->heap, entry->index, src->heap.samplers[entry->binding.offset]};
        if (dst->heap.desc.Flags) {
            if (memcmp(dst->heap.samplers + w.index, &w.sampler, sizeof(w.sampler)))
                changed = TRUE;
            if (i != visible)
                batch[i] = batch[visible];
            batch[visible++] = w;
        } else
            batch[i] = w;
    }
    HRESULT hr = S_OK;
    if (changed) {
        req r = MAKE(PW12_WRITE_SAMPLERS, device->id);
        r.a[0] = visible;
        hr = send_bytes(r, batch, visible * sizeof(*batch), NULL, NULL);
    }
    if (SUCCEEDED(hr)) {
        for (UINT i = 0; i < count; ++i) {
            const struct pw12_sampler_write *w = batch + i;
            obj *heap = descriptor_heaps[w->heap % object_slots];
            heap->heap.samplers[w->index] = w->sampler;
        }
    }
    if (batch != local)
        free_bytes(batch);
    return hr;
}
static HRESULT copy_descriptors(obj *device, struct descriptor_ranges dst, struct descriptor_ranges src,
                                D3D12_DESCRIPTOR_HEAP_TYPE type, struct pw12_view_write *writes, UINT count) {
    TRY(descriptor_layout(src, type, TRUE, writes, count));
    TRY(descriptor_layout(dst, type, FALSE, writes, count));
    if (type == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER)
        return copy_samplers(device, writes, count);
    /* Put the shader-visible updates first. CPU-to-CPU copies and repeated
     * copies of unchanged descriptors need no renderer round trip. */
    unsigned visible = 0;
    BOOL changed = FALSE;
    for (UINT i = 0; i < count; ++i) {
        struct pw12_view_write w = writes[i];
        obj *heap = descriptor_heaps[w.heap % object_slots];
        if (!heap->heap.desc.Flags)
            continue;
        if (memcmp(heap->heap.bindings + w.index, &w.binding, sizeof(w.binding)))
            changed = TRUE;
        writes[i] = writes[visible];
        writes[visible++] = w;
    }
    if (changed) {
        req r = MAKE(PW12_WRITE_VIEWS, device->id);
        r.a[0] = visible;
        TRY(send_bytes(r, writes, visible * sizeof(*writes), NULL, NULL));
    }
    for (UINT i = 0; i < count; ++i) {
        const struct pw12_view_write *w = writes + i;
        obj *heap = descriptor_heaps[w->heap % object_slots];
        if (heap->heap.bindings)
            heap->heap.bindings[w->index] = w->binding;
        else {
            heap->heap.attachments[w->index].target = w->binding.resource;
            heap->heap.attachments[w->index].read_only = (uint8_t)w->binding.offset;
            heap->heap.attachments[w->index].color_format = (uint8_t)w->binding.size;
        }
    }
    return S_OK;
}
static void STDMETHODCALLTYPE Device_CopyDescriptors(ID3D12Device *This, UINT dst_count,
                                                     const D3D12_CPU_DESCRIPTOR_HANDLE *dst_handles,
                                                     const UINT *dst_sizes, UINT src_count,
                                                     const D3D12_CPU_DESCRIPTOR_HANDLE *src_handles,
                                                     const UINT *src_sizes, D3D12_DESCRIPTOR_HEAP_TYPE type) {
    if (type != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV && type != D3D12_DESCRIPTOR_HEAP_TYPE_RTV &&
        type != D3D12_DESCRIPTOR_HEAP_TYPE_DSV && type != D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER) {
        O->fault = UNSUPPORTED;
        return;
    }
    struct descriptor_ranges dst = {dst_count, dst_handles, dst_sizes},
                             src = {src_count, src_handles, src_sizes};
    UINT n, m;
    if (FAILED(descriptor_count(dst, &n)) || FAILED(descriptor_count(src, &m)) || n != m) {
        O->fault = E_INVALIDARG;
        return;
    }
    if (!n)
        return;
    struct pw12_view_write local[16];
    struct pw12_view_write *writes = n <= 16 ? local : alloc_bytes(n * sizeof(*writes));
    if (!writes) {
        O->fault = E_OUTOFMEMORY;
        return;
    }
    HRESULT hr = copy_descriptors(O, dst, src, type, writes, n);
    if (writes != local)
        free_bytes(writes);
    if (FAILED(hr))
        O->fault = hr;
}
static void STDMETHODCALLTYPE Device_CopyDescriptorsSimple(ID3D12Device *This, UINT count,
                                                           const D3D12_CPU_DESCRIPTOR_HANDLE dst,
                                                           const D3D12_CPU_DESCRIPTOR_HANDLE src,
                                                           D3D12_DESCRIPTOR_HEAP_TYPE type) {
    Device_CopyDescriptors(This, 1, &dst, &count, 1, &src, &count, type);
}
