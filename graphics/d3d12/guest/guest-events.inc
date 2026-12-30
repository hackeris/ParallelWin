/* A single completion pump per Windows process is enough for this test
 * backend. The host registers a real vkd3d fence callback. Polling a
 * completion bitmap avoids losing a reached value if a fence is rewound. */
static SRWLOCK event_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE event_wake = CONDITION_VARIABLE_INIT;
static HANDLE event_handles[PW12_MAX_EVENT_SLOTS];
static BOOL pump_running;
static DWORD WINAPI event_pump(void *module) {
    BOOL timed_out = FALSE;
    AcquireSRWLockExclusive(&event_lock);
    for (;;) {
        unsigned pending = 0;
        for (unsigned i = 0; i < PW12_MAX_EVENT_SLOTS; ++i)
            pending += !!event_handles[i];
        if (!pending) {
            if (timed_out) {
                pump_running = FALSE;
                ReleaseSRWLockExclusive(&event_lock);
                FreeLibraryAndExitThread((HMODULE)module, 0);
            }
            /* Idle between frames. New registrations wake the worker immediately,
             * while the bounded lifetime permits DLL unloading after inactivity. */
            timed_out = !SleepConditionVariableSRW(&event_wake, &event_lock, 64, 0);
            continue;
        }
        timed_out = FALSE;
        reply result;
        HRESULT hr = rpc(MAKE(PW12_FENCE_EVENTS, 1), &result);
        uint64_t mask = SUCCEEDED(hr) ? result.x : UINT64_MAX;
        if (FAILED(hr))
            pw_fault = 1;
        for (unsigned i = 0; i < PW12_MAX_EVENT_SLOTS; ++i)
            if (event_handles[i] && (mask & (1ull << i))) {
                SetEvent(event_handles[i]);
                CloseHandle(event_handles[i]);
                event_handles[i] = NULL;
            }
        /* A signal may have queued asynchronous GPU work. Check eventual
         * completion even if no further Windows calls arrive. */
        if (!mask)
            SleepConditionVariableSRW(&event_wake, &event_lock, 1, 0);
    }
}
static HRESULT register_event(req r, const struct pw12_fence_point *points, UINT bytes, HANDLE handle) {
    HANDLE copy = NULL;
    if (!DuplicateHandle(GetCurrentProcess(), handle, GetCurrentProcess(), &copy, 0, FALSE,
                         DUPLICATE_SAME_ACCESS))
        return HRESULT_FROM_WIN32(GetLastError());
    HRESULT hr = E_OUTOFMEMORY;
    AcquireSRWLockExclusive(&event_lock);
    unsigned i = 0;
    while (i < PW12_MAX_EVENT_SLOTS && event_handles[i])
        ++i;
    if (i >= PW12_MAX_EVENT_SLOTS)
        goto done;
    if (!pump_running) {
        HMODULE mod = NULL;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)(uintptr_t)event_pump, &mod)) {
            hr = HRESULT_FROM_WIN32(GetLastError());
            goto done;
        }
        HANDLE worker = CreateThread(NULL, 0, event_pump, mod, 0, NULL);
        if (!worker) {
            hr = HRESULT_FROM_WIN32(GetLastError());
            FreeLibrary(mod);
            goto done;
        }
        CloseHandle(worker);
        pump_running = TRUE;
    }
    r.a[0] = i;
    reply out;
    hr = send_bytes(r, points, bytes, &out, NULL);
    if (SUCCEEDED(hr)) {
        if (out.a[0]) {
            if (!SetEvent(copy))
                hr = HRESULT_FROM_WIN32(GetLastError());
        } else {
            event_handles[i] = copy;
            copy = NULL;
            WakeConditionVariable(&event_wake);
        }
    }
done:
    ReleaseSRWLockExclusive(&event_lock);
    if (copy)
        CloseHandle(copy);
    return hr;
}
static HRESULT wait_or_register(req r, const struct pw12_fence_point *points, UINT bytes, HANDLE event) {
    if (event)
        return register_event(r, points, bytes, event);
    HANDLE signal = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!signal)
        return HRESULT_FROM_WIN32(GetLastError());
    HRESULT hr = register_event(r, points, bytes, signal);
    if (SUCCEEDED(hr)) {
        if (WaitForSingleObject(signal, INFINITE) != WAIT_OBJECT_0)
            hr = HRESULT_FROM_WIN32(GetLastError());
        else if (pw_fault)
            hr = LOST;
    }
    CloseHandle(signal);
    return hr;
}

static HRESULT STDMETHODCALLTYPE Fence_SetEventOnCompletion(ID3D12Fence *This, UINT64 value, HANDLE event) {
    req r = MAKE(PW12_FENCE_ARM, O->id);
    r.x = value;
    return wait_or_register(r, NULL, 0, event);
}
static HRESULT STDMETHODCALLTYPE
Device1_SetEventOnMultipleFenceCompletion(ID3D12Device1 *This, ID3D12Fence *const *fences, const UINT64 *values,
                                          UINT count, D3D12_MULTIPLE_FENCE_WAIT_FLAGS flags, HANDLE event) {
    if (!fences || !values || !count ||
        (flags != D3D12_MULTIPLE_FENCE_WAIT_FLAG_ALL && flags != D3D12_MULTIPLE_FENCE_WAIT_FLAG_ANY))
        return E_INVALIDARG;
    if (!(O->dev.features & PW12_FENCE_GROUPS))
        return UNSUPPORTED;
    if (count > PW12_MAX_OBJECTS)
        return E_OUTOFMEMORY;
    struct pw12_fence_point points[PW12_MAX_OBJECTS];
    for (UINT i = 0; i < count; ++i) {
        obj *fence = (obj *)fences[i];
        if (!kind_of(fence, PW12_FENCE) || fence->owner != O)
            return E_INVALIDARG;
        points[i] = (struct pw12_fence_point){.id = fence->id, .value = values[i]};
    }
    req r = MAKE(PW12_FENCE_GROUP, O->id);
    r.a[1] = count;
    r.a[2] = flags;
    return wait_or_register(r, points, count * sizeof(*points), event);
}
