/* Test versioned vtables, one-shot ANY/ALL registrations and reuse of
 * completed slots while a previous wait's other fence remains unsignalled. */
static int interface_test(create_fn create, ID3D12Device *base, ID3D12CommandQueue *queue,
                          ID3D12GraphicsCommandList *list) {
    ID3D12Device1 *device = NULL;
    ID3D12GraphicsCommandList2 *list2 = NULL;
    ID3D12GraphicsCommandList1 *list1 = NULL;
    ID3D12Device *owner = NULL;
    OK(create(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device1, (void **)&device));
    OK(ID3D12GraphicsCommandList_QueryInterface(list, &IID_ID3D12GraphicsCommandList2, (void **)&list2));
    OK(ID3D12GraphicsCommandList2_QueryInterface(list2, &IID_ID3D12GraphicsCommandList1, (void **)&list1));
    OK(ID3D12GraphicsCommandList1_GetDevice(list1, &IID_ID3D12Device, (void **)&owner));
    D3D12_COMMAND_QUEUE_DESC desc = ID3D12CommandQueue_GetDesc(queue);
    if (owner != base || desc.Type != D3D12_COMMAND_LIST_TYPE_DIRECT ||
        ID3D12GraphicsCommandList2_GetType(list2) != desc.Type || ID3D12Device1_GetNodeCount(device) != 1)
        return 2;
    ID3D12Device_Release(owner);
    ID3D12GraphicsCommandList1_Release(list1);
    ID3D12GraphicsCommandList2_Release(list2);

    ID3D12Fence *f[2] = {0};
    for (unsigned i = 0; i < 2; ++i)
        OK(ID3D12Device1_CreateFence(device, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&f[i]));
    HANDLE event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!event)
        return 2;
    UINT64 values[] = {7, 9};
    const D3D12_MULTIPLE_FENCE_WAIT_FLAGS any = D3D12_MULTIPLE_FENCE_WAIT_FLAG_ANY,
                                          all = D3D12_MULTIPLE_FENCE_WAIT_FLAG_ALL;
    OK(ID3D12Device1_SetEventOnMultipleFenceCompletion(device, f, values, 2, all, event));
    OK(ID3D12Fence_Signal(f[0], 7));
    OK(ID3D12Fence_Signal(f[0], 0));
    if (WaitForSingleObject(event, 0) != WAIT_TIMEOUT)
        return 2;
    OK(ID3D12CommandQueue_Signal(queue, f[1], 9));
    if (WaitForSingleObject(event, 5000) != WAIT_OBJECT_0)
        return 2;
    /* A reached value can satisfy the whole ANY operation at registration.
     * Repeated calls cannot exhaust the fixed pool of pending groups. */
    for (unsigned round = 0; round < 80; ++round) {
        OK(ID3D12Device1_SetEventOnMultipleFenceCompletion(device, f, values, 2, any, event));
        if (WaitForSingleObject(event, 0) != WAIT_OBJECT_0)
            return 2;
    }
    values[1] = 11;
    OK(ID3D12Device1_SetEventOnMultipleFenceCompletion(device, f, values, 2, any, event));
    OK(ID3D12Fence_Signal(f[1], 11));
    if (WaitForSingleObject(event, 5000) != WAIT_OBJECT_0)
        return 2;
    values[0] = 10;
    values[1] = 12;
    OK(ID3D12Device1_SetEventOnMultipleFenceCompletion(device, f, values, 2, any, event));
    OK(ID3D12Fence_Signal(f[0], 7));
    if (WaitForSingleObject(event, 10) != WAIT_TIMEOUT)
        return 2;
    OK(ID3D12Fence_Signal(f[0], 10));
    if (WaitForSingleObject(event, 5000) != WAIT_OBJECT_0)
        return 2;
    OK(ID3D12CommandQueue_Signal(queue, f[1], 12));
    OK(ID3D12Device1_SetEventOnMultipleFenceCompletion(device, f, values, 2, all, NULL));
    if (ID3D12Fence_GetCompletedValue(f[1]) != 12)
        return 2;
    if (ID3D12Device1_SetEventOnMultipleFenceCompletion(
            device, f, values, 2, (D3D12_MULTIPLE_FENCE_WAIT_FLAGS)2, event) != E_INVALIDARG)
        return 2;
    CloseHandle(event);
    for (unsigned i = 0; i < 2; ++i)
        ID3D12Fence_Release(f[i]);
    ID3D12Device1_Release(device);
    TRACE("Device1 List2 PASS grouped ANY ALL latched rewind reuse=80");
    return 0;
}
