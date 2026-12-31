/* The daemon is single-threaded at the dispatch boundary. Keep the
 * usual small allocations free of OS queries. Extra capacity expires
 * quickly and is never a permanent per-process increase. */
#include "budget.h"
#include <sys/sysinfo.h>
static struct {
    PFN_vkGetPhysicalDeviceMemoryProperties2 properties;
    VkPhysicalDevice physical;
    uint64_t ceiling, expires;
    int has_budget, reported;
} quota;
static void budget_init(PFN_vkGetInstanceProcAddr gpa, VkInstance instance, VkPhysicalDevice physical) {
    quota.physical = physical;
    quota.properties =
        (PFN_vkGetPhysicalDeviceMemoryProperties2)gpa(instance, "vkGetPhysicalDeviceMemoryProperties2");
    PFN_vkEnumerateDeviceExtensionProperties extensions =
        (PFN_vkEnumerateDeviceExtensionProperties)gpa(instance, "vkEnumerateDeviceExtensionProperties");
    if (!quota.properties || !extensions)
        return;
    uint32_t count = 0;
    if (extensions(physical, NULL, &count, NULL) != VK_SUCCESS || !count || count > 1024)
        return;
    VkExtensionProperties *props = calloc(count, sizeof(*props));
    if (!props)
        return;
    if (extensions(physical, NULL, &count, props) == VK_SUCCESS)
        for (uint32_t i = 0; i < count; ++i)
            if (!strcmp(props[i].extensionName, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME))
                quota.has_budget = 1;
    free(props);
}
static void system_memory(struct pw12_memory *m) {
    /* App-domain meminfo may contain only the three headline numbers.
     * When unavailable, freeram is a conservative lower bound. */
    FILE *f = fopen("/proc/meminfo", "re");
    if (f) {
        char line[160];
        while (fgets(line, sizeof(line), f)) {
            unsigned long long kb;
            if (sscanf(line, "MemTotal: %llu kB", &kb) == 1 && kb <= UINT64_MAX / 1024)
                m->total = kb * 1024;
            if (sscanf(line, "MemAvailable: %llu kB", &kb) == 1 && kb <= UINT64_MAX / 1024) {
                m->available = kb * 1024;
                if (m->total) {
                    fclose(f);
                    return;
                }
            }
        }
        fclose(f);
    }
    struct sysinfo si;
    if (!sysinfo(&si) && si.mem_unit && si.totalram <= UINT64_MAX / si.mem_unit && si.freeram <= si.totalram) {
        m->total = (uint64_t)si.totalram * si.mem_unit;
        m->available = (uint64_t)si.freeram * si.mem_unit;
    }
}
static struct pw12_memory memory_snapshot(void) {
    struct pw12_memory m = {.has_budget = quota.has_budget};
    if (!quota.properties)
        return m;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT ext = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 props = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2,
                                               .pNext = quota.has_budget ? &ext : NULL};
    quota.properties(quota.physical, &props);
    system_memory(&m);
    const VkPhysicalDeviceMemoryProperties *memory = &props.memoryProperties;
    uint32_t i = pw12_local_heap(memory);
    if (i != UINT32_MAX) {
        m.heap = memory->memoryHeaps[i].size;
        m.budget = ext.heapBudget[i];
        m.usage = ext.heapUsage[i];
    }
    return m;
}
static int can_charge(uint64_t bytes) {
    if (allocated > PW12_HARD_BYTES || bytes > PW12_HARD_BYTES - allocated)
        return 0;
    uint64_t live = allocated + bytes;
    if (live <= PW12_BASE_BYTES || !bytes)
        return 1;
    struct timespec ts;
    uint64_t now =
        clock_gettime(CLOCK_MONOTONIC, &ts) == 0 ? (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000 : 0;
    if (now && now < quota.expires && live <= quota.ceiling)
        return 1;
    struct pw12_memory m = memory_snapshot();
    uint64_t growth = pw12_headroom(&m, allocated);
    if (!quota.reported) {
        fprintf(stderr,
                "[pw12] growth atlas=%u total=%llu avail=%llu heap=%llu ext=%u budget=%llu usage=%llu MiB\n",
                image_features & PW12_ATLAS_16K  ? 16384u
                : image_features & PW12_ATLAS_8K ? 8192u
                                                 : 4096u,
                (unsigned long long)m.total >> 20, (unsigned long long)m.available >> 20,
                (unsigned long long)m.heap >> 20, m.has_budget, (unsigned long long)m.budget >> 20,
                (unsigned long long)m.usage >> 20);
        quota.reported = 1;
    }
    quota.expires = now ? now + 100 : 0;
    quota.ceiling = allocated + pw12_min_bytes(growth, bytes + (16ull << 20));
    return bytes <= growth;
}
