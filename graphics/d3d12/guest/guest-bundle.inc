/* A bundle stores a reusable CPU recording. ExecuteBundle inserts those
 * commands into the parent before submission. This keeps binding changes
 * visible to subsequent draws and lets every replay use the normal upload,
 * descriptor and resource lifetime checks without another RPC. */
struct bundle_use {
    struct bundle_use *next;
    obj *bundle, *allocator;
    uint64_t epoch;
};
static HRESULT local_child(obj *dev, void *table, const IID *exact, uint32_t kind, REFIID wanted, void **out) {
    if (out)
        *out = NULL;
    if (!supports(kind, exact, wanted))
        return E_NOINTERFACE;
    if (!out)
        return S_FALSE;
    obj *child = alloc_bytes(sizeof(*child));
    if (!child)
        return E_OUTOFMEMORY;
    init_child(child, dev, table, exact, kind, 0);
    *out = child;
    return S_OK;
}
/* The runtime drops clears, copies, barriers and attachment/raster
 * region changes recorded inside a bundle. Nested bundles are also illegal. */
static BOOL bundle_permits(unsigned op) {
    switch (op) {
    case PW12_CLEAR:
    case PW12_CLEAR_DEPTH:
    case PW12_COPY_TEXTURE:
    case PW12_COPY_BUFFER:
    case PW12_TRANSITION:
    case PW12_UAV_BARRIER:
    case PW12_ALIAS_BARRIER:
    case PW12_VIEWPORT:
    case PW12_SCISSOR:
    case PW12_RTV:
    case PW12_RTV_PAIR:
        return FALSE;
    default:
        return TRUE;
    }
}
static HRESULT validate_bundle(const obj *bundle) {
    /* Root arguments, vertex buffers and descriptor tables can be inherited
     * from the parent. The PSO and primitive topology cannot. A bundle
     * changing a root argument must first specify the corresponding root. */
    BOOL topology = FALSE, pso = bundle->list.initial_pso != 0, graphics = FALSE, compute = FALSE;
    uint32_t heap = 0, sampler_heap = 0;
    for (unsigned i = 0; i < bundle->list.count; ++i) {
        const cmd *c = bundle->list.commands + i;
        switch (c->op) {
        case PW12_TOPOLOGY:
            topology = TRUE;
            break;
        case PW12_PSO:
            pso = TRUE;
            break;
        case PW12_ROOT_GFX:
            graphics = TRUE;
            break;
        case PW12_ROOT_CS:
            compute = TRUE;
            break;
        case PW12_SET_HEAP:
            heap = c->id;
            sampler_heap = c->other;
            break;
        case PW12_SET_TABLE:
        case PW12_SET_COMPUTE_TABLE:
            if (!(c->op == PW12_SET_TABLE ? graphics : compute) || !c->id ||
                (c->id != heap && c->id != sampler_heap))
                return E_INVALIDARG;
            break;
        case PW12_ROOT_CBV:
            if (!(c->a[1] ? compute : graphics))
                return E_INVALIDARG;
            break;
        case PW12_ROOT_CONSTANTS:
        case PW12_COMPUTE_CONSTANTS:
            if (!(c->op == PW12_ROOT_CONSTANTS ? graphics : compute))
                return E_INVALIDARG;
            break;
        case PW12_ADDRESS:
            if (!compute)
                return E_INVALIDARG;
            break;
        case PW12_DRAW_INDEXED:
        case PW12_DRAW:
            if (!topology || !pso)
                return E_INVALIDARG;
            break;
        case PW12_DISPATCH:
            if (!pso)
                return E_INVALIDARG;
            break;
        case PW12_EXECUTE_INDIRECT:
            if (!pso || c->a[2] || (pw12_draw_command(c) && !topology))
                return E_INVALIDARG;
            break;
        default:
            break;
        }
    }
    return S_OK;
}
static BOOL bundle_uses_valid(const obj *parent) {
    for (const struct bundle_use *u = parent->list.uses; u; u = u->next)
        if (u->epoch != u->allocator->allocator.epoch)
            return FALSE;
    return TRUE;
}
/* Until the first submit, Reset must fail for every referenced bundle.
 * After submission the parent owns a snapshot, but its replay is still
 * invalidated by resetting the allocator that supplied the recording. */
static void release_bundle_uses(obj *parent, BOOL discard) {
    struct bundle_use *next;
    for (struct bundle_use *u = parent->list.uses; u; u = next) {
        next = u->next;
        if (u->bundle) {
            InterlockedDecrement(&u->bundle->list.pending);
            release(u->bundle);
            u->bundle = NULL;
        }
        if (discard) {
            release(u->allocator);
            free_bytes(u);
        }
    }
    if (discard)
        parent->list.uses = NULL;
}
static void STDMETHODCALLTYPE GraphicsCommandList_ExecuteBundle(ID3D12GraphicsCommandList *This,
                                                                ID3D12GraphicsCommandList *command_list) {
    if (O->list.type == D3D12_COMMAND_LIST_TYPE_BUNDLE)
        return;
    obj *bundle = (obj *)command_list;
    if (O->list.type != D3D12_COMMAND_LIST_TYPE_DIRECT || O->list.closed || !kind_of(bundle, PW12_LIST) ||
        bundle->list.type != D3D12_COMMAND_LIST_TYPE_BUNDLE || FAILED(bundle->fault) || !bundle->list.closed ||
        !bundle->list.bundle_allocator ||
        bundle->list.bundle_allocator->allocator.epoch != bundle->list.epoch ||
        (bundle->list.heaps_set &&
         (bundle->list.heap != O->list.heap || bundle->list.sampler_heap != O->list.sampler_heap))) {
        O->fault = E_INVALIDARG;
        return;
    }
    unsigned n = bundle->list.count;
    uint32_t pso = bundle->list.initial_pso;
    if (FAILED(O->fault) || FAILED(O->fault = reserve_commands(O, n + (pso != 0))))
        return;
    struct bundle_use *use = O->list.uses;
    while (use && use->bundle != bundle)
        use = use->next;
    if (!use) {
        use = alloc_bytes(sizeof(*use));
        if (!use) {
            O->fault = E_OUTOFMEMORY;
            return;
        }
        retain(bundle);
        InterlockedIncrement(&bundle->list.pending);
        retain(bundle->list.bundle_allocator);
        *use = (struct bundle_use){O->list.uses, bundle, bundle->list.bundle_allocator, bundle->list.epoch};
        O->list.uses = use;
    }
    if (pso)
        O->list.commands[O->list.count++] = (cmd){.op = PW12_PSO, .id = pso};
    memcpy(O->list.commands + O->list.count, bundle->list.commands, n * sizeof(cmd));
    O->list.count += n;
}
