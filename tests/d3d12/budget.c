/* Exercise the memory types and admission limits without allocating a heap. */
#include <assert.h>
#include <stdio.h>
#include "host/budget.h"

#define MIB (1ull << 20)
int main(void) {
    const VkMemoryPropertyFlags local = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    const VkMemoryPropertyFlags mapped = local | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    VkPhysicalDeviceMemoryProperties p = {
        .memoryHeapCount = 2,
        .memoryHeaps = {{31559 * MIB, VK_MEMORY_HEAP_DEVICE_LOCAL_BIT},
                        {640 * MIB, VK_MEMORY_HEAP_DEVICE_LOCAL_BIT}},
        .memoryTypeCount = 5,
        .memoryTypes = {{mapped | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0},
                        {mapped | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0},
                        {mapped | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0},
                        {local | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT, 0},
                        {local | VK_MEMORY_PROPERTY_PROTECTED_BIT, 1}},
    };
    assert(pw12_local_heap(&p) == 0);
    p.memoryTypes[4].propertyFlags = local | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT;
    assert(pw12_local_heap(&p) == 0);
    p.memoryTypes[4].propertyFlags = local;
    assert(pw12_local_heap(&p) == UINT32_MAX);
    p.memoryTypes[0].heapIndex = p.memoryTypes[1].heapIndex = p.memoryTypes[2].heapIndex = 1;
    assert(pw12_local_heap(&p) == 1);
    p.memoryTypes[4].heapIndex = 2;
    assert(pw12_local_heap(&p) == UINT32_MAX);
    p.memoryTypeCount = 0;
    assert(pw12_local_heap(&p) == UINT32_MAX);

    const uint64_t base = PW12_BASE_BYTES;
    struct pw12_memory m = {.total = 31913 * MIB, .available = 15009 * MIB, .heap = 31559 * MIB};
    assert(pw12_headroom(&m, base) == PW12_HARD_BYTES - base);
    assert(!pw12_headroom(&m, PW12_HARD_BYTES));
    m.available = 2078 * MIB;
    assert(pw12_headroom(&m, base) == 10 * MIB);
    m.available = 2048 * MIB;
    assert(!pw12_headroom(&m, base));
    m.available = m.total + 1;
    assert(!pw12_headroom(&m, base));
    m.available = 4096 * MIB;
    m.heap = 640 * MIB;
    assert(pw12_headroom(&m, base) == 320 * MIB - base);
    m.has_budget = 1;
    m.budget = 400 * MIB;
    m.usage = 380 * MIB;
    assert(pw12_headroom(&m, base) == 10 * MIB);
    m.usage = m.budget;
    assert(!pw12_headroom(&m, base));
    m.budget = m.heap + 1;
    assert(!pw12_headroom(&m, base));
    m.has_budget = 0;
    m.heap = 0;
    assert(!pw12_headroom(&m, base));
    puts("D3D12_BUDGET_OK");
    return 0;
}
