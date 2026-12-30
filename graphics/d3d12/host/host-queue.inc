/* Commands are submitted directly to the native queues. The shadow
 * metadata only proves whether a pending producer may safely be used
 * by another queue. No CPU polling or producer flush on Queue::Wait. */
static void signal_order(struct slot *f, const struct slot *q, uint64_t value) {
    if (f->order.value > f->order.previous)
        f->order.previous = f->order.value;
    f->order.value = value;
    if (q)
        memcpy(f->order.after, q->order.after, sizeof(f->order.after));
    else
        memset(f->order.after, 0, sizeof(f->order.after));
}
static HRESULT queue_wait(struct slot *q, struct slot *f, uint64_t value) {
    TRY(ID3D12CommandQueue_Wait(q->as.queue, f->as.fence, value));
    q->order.needs_drain = true;
    /* CPU signals, unsignalled future values and rewound fences can
     * satisfy a wait without proving completion of a particular GPU
     * submission. Only a new crossing inherits its producer's order. */
    if (value > f->order.previous && value <= f->order.value)
        for (unsigned i = 0; i < PW12_QUEUE_LIMIT; ++i)
            if (q->order.after[i] < f->order.after[i])
                q->order.after[i] = f->order.after[i];
    return S_OK;
}
static HRESULT validate_handoffs(const struct slot *q, const struct batch *b) {
    for (unsigned i = 0; i < slot_count; ++i) {
        if (!b->pinned[i])
            continue;
        const struct slot *s = slots + i;
        if ((s->kind != PW12_IMAGE && s->kind != PW12_GEOMETRY && s->kind != PW12_BUFFER) || !s->last_queue ||
            s->last_type == q->command_type)
            continue;
        /* DIRECT and COMPUTE share the same state class. Transfers
         * between either of them and a COPY engine require COMMON. */
        if ((q->command_type == D3D12_COMMAND_LIST_TYPE_COPY || s->last_type == D3D12_COMMAND_LIST_TYPE_COPY) &&
            s->state != D3D12_RESOURCE_STATE_COMMON)
            return E_INVALIDARG;
        if (s->inflight)
            for (unsigned j = 0; j < PW12_QUEUE_LIMIT; ++j) {
                const struct batch *prior = batches + j;
                if (prior->retire && prior->pinned[i] && q->order.after[j] < prior->serial)
                    return E_INVALIDARG;
            }
    }
    return S_OK;
}

/* A native queue's final Release joins its worker. A wait for a future
 * CPU/GPU signal must not stop the daemon from accepting that signal.
 * The next Execute normally retires prior waits. Only when no such
 * submission followed the wait do we need a private retirement signal. */
static HRESULT drain_queue(struct slot *q) {
    if (q->kind != PW12_QUEUE || !q->order.needs_drain)
        return S_OK;
    uint64_t value = ++next_submission;
    TRY(ID3D12CommandQueue_Signal(q->as.queue, q->retire, value));
    q->serial = value;
    q->order.needs_drain = false;
    q->order.draining = true;
    ++q->inflight;
    ++draining;
    return S_OK;
}
static void collect_drained_queues(void) {
    for (unsigned i = 0; i < slot_count && draining; ++i) {
        struct slot *q = slots + i;
        if (q->kind != PW12_QUEUE || !q->order.draining || ID3D12Fence_GetCompletedValue(q->retire) < q->serial)
            continue;
        q->order.draining = false;
        --draining;
        if (!--q->inflight && q->released)
            discard(q);
    }
}
