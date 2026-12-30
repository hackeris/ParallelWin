/* DXGI window presentation for a vkd3d device. The queue and resource
 * never leave the daemon. Only a format-checked, tightly packed frame is
 * handed to the existing win32k surface transport. */
#define _GNU_SOURCE 1
#define COBJMACROS
#define WIDL_C_INLINE_WRAPPERS
#define VK_NO_PROTOTYPES
#include "vkd3d.h"
#include <stdint.h>
#include <string.h>

extern HRESULT pw12_present_objects(uint32_t, uint32_t, ID3D12Device **, ID3D12CommandQueue **,
                                    ID3D12Resource **);

extern void pw12_record_present_copy(ID3D12GraphicsCommandList *, ID3D12Resource *, VkBuffer);

#define DEVICE_REMOVED ((HRESULT)0x887a0005u)
#define CHECK(call)                                                                                            \
    do {                                                                                                       \
        HRESULT status = (call);                                                                               \
        if (FAILED(status))                                                                                    \
            return status;                                                                                     \
    } while (0)

/* The daemon services one query at a time. All swap chains on the same
 * device share this workspace, with one completed copy per Present. */
static struct {
    ID3D12CommandAllocator *allocator;
    ID3D12GraphicsCommandList *list;
    ID3D12Fence *fence;
    ID3D12Resource *readback;
    uint64_t capacity;
    uint64_t next;
    int lost;
} workspace;

void pw12_present_shutdown(void);
void pw12_present_shutdown(void) {
    /* Do not retire resources on behalf of a lost in-flight submission. */
    if (workspace.lost)
        return;
    if (workspace.list)
        ID3D12GraphicsCommandList_Release(workspace.list);
    if (workspace.allocator)
        ID3D12CommandAllocator_Release(workspace.allocator);
    if (workspace.fence)
        ID3D12Fence_Release(workspace.fence);
    if (workspace.readback)
        ID3D12Resource_Release(workspace.readback);
    memset(&workspace, 0, sizeof(workspace));
}

static HRESULT begin_copy(ID3D12Device *device, uint64_t bytes) {
    if (!workspace.fence) {
        CHECK(ID3D12Device_CreateFence(device, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence,
                                       (void **)&workspace.fence));
    }
    if (!workspace.allocator) {
        CHECK(ID3D12Device_CreateCommandAllocator(device, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                  &IID_ID3D12CommandAllocator, (void **)&workspace.allocator));
    }
    if (bytes > workspace.capacity) {
        D3D12_HEAP_PROPERTIES heap = {
            .Type = D3D12_HEAP_TYPE_READBACK, .CreationNodeMask = 1, .VisibleNodeMask = 1};
        D3D12_RESOURCE_DESC desc = {.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                    .Width = bytes,
                                    .Height = 1,
                                    .DepthOrArraySize = 1,
                                    .MipLevels = 1,
                                    .SampleDesc = {1, 0},
                                    .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
        ID3D12Resource *larger = NULL;
        CHECK(ID3D12Device_CreateCommittedResource(device, &heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                   D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                                   (void **)&larger));
        if (workspace.readback)
            ID3D12Resource_Release(workspace.readback);
        workspace.readback = larger;
        workspace.capacity = bytes;
    }
    if (!workspace.list) {
        return ID3D12Device_CreateCommandList(device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, workspace.allocator,
                                              NULL, &IID_ID3D12GraphicsCommandList, (void **)&workspace.list);
    }
    CHECK(ID3D12CommandAllocator_Reset(workspace.allocator));
    return ID3D12GraphicsCommandList_Reset(workspace.list, workspace.allocator, NULL);
}

static HRESULT copy_pixels(ID3D12CommandQueue *queue, ID3D12Resource *image,
                           const D3D12_PLACED_SUBRESOURCE_FOOTPRINT *layout, VkBuffer native) {
    D3D12_RESOURCE_BARRIER barrier = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                      .Transition = {.pResource = image,
                                                     .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                                     .StateBefore = D3D12_RESOURCE_STATE_PRESENT,
                                                     .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
    ID3D12GraphicsCommandList_ResourceBarrier(workspace.list, 1, &barrier);
    if (native) {
        pw12_record_present_copy(workspace.list, image, native);
    } else {
        D3D12_TEXTURE_COPY_LOCATION src = {.pResource = image, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        D3D12_TEXTURE_COPY_LOCATION dst = {.pResource = workspace.readback,
                                          .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
                                          .PlacedFootprint = *layout};
        ID3D12GraphicsCommandList_CopyTextureRegion(workspace.list, &dst, 0, 0, 0, &src, NULL);
    }
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    ID3D12GraphicsCommandList_ResourceBarrier(workspace.list, 1, &barrier);
    CHECK(ID3D12GraphicsCommandList_Close(workspace.list));

    /* Waiting for this copy orders it after preceding rendering without
     * waiting for unrelated work on other queues or recreating the pool. */
    ID3D12CommandList *commands = (ID3D12CommandList *)workspace.list;
    workspace.lost = 1;
    ID3D12CommandQueue_ExecuteCommandLists(queue, 1, &commands);
    ++workspace.next;
    CHECK(ID3D12CommandQueue_Signal(queue, workspace.fence, workspace.next));
    CHECK(ID3D12Fence_SetEventOnCompletion(workspace.fence, workspace.next, NULL));
    if (ID3D12Fence_GetCompletedValue(workspace.fence) != workspace.next)
        return DEVICE_REMOVED;
    workspace.lost = 0;
    return S_OK;
}

static HRESULT present(uint32_t qid, uint32_t imageid, uint32_t w, uint32_t h, uint32_t format,
                       void *pixels, VkBuffer native, uint32_t size) {
    ID3D12Device *device;
    ID3D12CommandQueue *queue;
    ID3D12Resource *image;
    D3D12_RESOURCE_DESC desc;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout = {0};
    UINT rows = 0;
    UINT64 row_bytes = 0, bytes = 0;
    const DXGI_FORMAT expected = format == 37   ? DXGI_FORMAT_R8G8B8A8_UNORM
                                 : format == 44 ? DXGI_FORMAT_B8G8R8A8_UNORM
                                                : DXGI_FORMAT_UNKNOWN;
    if (workspace.lost)
        return DEVICE_REMOVED;
    if (!w || !h || w > 4096 || h > 4096 || (!pixels && !native) || size != w * h * 4 || expected == DXGI_FORMAT_UNKNOWN)
        return E_INVALIDARG;
    CHECK(pw12_present_objects(qid, imageid, &device, &queue, &image));
    image->lpVtbl->GetDesc(image, &desc);
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.Format != expected ||
        desc.SampleDesc.Count != 1 || desc.DepthOrArraySize != 1 || desc.MipLevels != 1 || desc.Width != w ||
        desc.Height != h)
        return E_INVALIDARG;
    if (native) {
        /* The daemon supplied a private, tightly packed transfer target, so
         * do not allocate, map or unpad a D3D12 readback heap. */
        CHECK(begin_copy(device, 0));
        HRESULT hr = copy_pixels(queue, image, NULL, native);
        return workspace.lost ? DEVICE_REMOVED : hr;
    }
    ID3D12Device_GetCopyableFootprints(device, &desc, 0, 1, 0, &layout, &rows, &row_bytes, &bytes);
    const uint32_t pitch = layout.Footprint.RowPitch;
    if (rows != h || row_bytes != 4 * w || pitch < row_bytes || layout.Offset ||
        bytes < (uint64_t)pitch * (h - 1) + row_bytes || bytes > (64ull << 20))
        return E_INVALIDARG;
    CHECK(begin_copy(device, bytes));
    CHECK(copy_pixels(queue, image, &layout, VK_NULL_HANDLE));
    void *mapped = NULL;
    const D3D12_RANGE read = {0, (SIZE_T)bytes}, written = {0, 0};
    CHECK(ID3D12Resource_Map(workspace.readback, 0, &read, &mapped));
    if (row_bytes == pitch)
        memcpy(pixels, mapped, size);
    else
        for (uint32_t y = 0; y < h; ++y)
            memcpy((uint8_t *)pixels + y * row_bytes, (const uint8_t *)mapped + y * pitch, row_bytes);
    ID3D12Resource_Unmap(workspace.readback, 0, &written);
    return S_OK;
}

__attribute__((visibility("default"))) HRESULT ParallelWinD3D12PresentV1(
    uint32_t qid, uint32_t imageid, uint32_t w, uint32_t h, uint32_t format, void *pixels, uint32_t size) {
    return present(qid, imageid, w, h, format, pixels, VK_NULL_HANDLE, size);
}

__attribute__((visibility("default"))) HRESULT ParallelWinD3D12PresentSharedV1(
    uint32_t qid, uint32_t imageid, uint32_t w, uint32_t h, uint32_t format, VkBuffer buffer, uint32_t size) {
    return present(qid, imageid, w, h, format, NULL, buffer, size);
}
