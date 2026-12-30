/* One host process owns its device and its live resource charges. No
 * process reserves this much memory in advance. Count the shared heap
 * only once on UMA and keep headroom for guest copies, driver arenas
 * and other processes, even if a driver reports the entire RAM size. */
#pragma once
#include <stdint.h>
#include <vulkan/vulkan_core.h>
#define PW12_BASE_BYTES (192ull << 20)
#define PW12_HARD_BYTES (1024ull << 20)
struct pw12_memory {
    uint64_t total, available, heap, budget, usage;
    int has_budget;
};
/* A dedicated protected or transient-only heap cannot back an ordinary
 * texture. Count each usable local heap once, even on UMA devices with
 * several host cache policies. Separate usable heaps need per-allocation
 * accounting before we can safely grow beyond the base allowance. */
static inline uint32_t pw12_local_heap(const VkPhysicalDeviceMemoryProperties *memory) {
    uint32_t selected = UINT32_MAX;
    const VkMemoryPropertyFlags excluded =
        VK_MEMORY_PROPERTY_PROTECTED_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT;
    for (uint32_t i = 0; i < memory->memoryTypeCount; ++i) {
        const VkMemoryType *type = &memory->memoryTypes[i];
        if ((type->propertyFlags & excluded) || !(type->propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
            continue;
        uint32_t heap = type->heapIndex;
        if (heap >= memory->memoryHeapCount || !(memory->memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT))
            return UINT32_MAX;
        if (selected != UINT32_MAX && selected != heap)
            return UINT32_MAX;
        selected = heap;
    }
    return selected;
}
static inline uint64_t pw12_min_bytes(uint64_t a, uint64_t b) {
    return a < b ? a : b;
}
/* Beyond the base, use at most one eighth of RAM, half the device
 * heap, a third of available memory above the reserve, and half the
 * driver's remaining budget. Missing inputs disable expansion. */
static inline uint64_t pw12_headroom(const struct pw12_memory *m, uint64_t live) {
    if (!m->total || m->available > m->total || !m->heap)
        return 0;
    uint64_t reserve = pw12_min_bytes(2ull << 30, m->total / 8u);
    if (reserve < (1ull << 30))
        reserve = 1ull << 30;
    uint64_t limit = pw12_min_bytes(PW12_HARD_BYTES, pw12_min_bytes(m->total / 8u, m->heap / 2u));
    if (live >= limit || m->available <= reserve)
        return 0;
    uint64_t growth = pw12_min_bytes(limit - live, (m->available - reserve) / 3u);
    if (m->has_budget) {
        if (m->usage >= m->budget || m->budget > m->heap)
            return 0;
        growth = pw12_min_bytes(growth, (m->budget - m->usage) / 2u);
    }
    return growth;
}
