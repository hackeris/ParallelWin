/* Private Vulkan dispatch for the opt-in D3D12 backend. Every process owns
 * one instance and device. Only intercept unsupported copy regions and
 * descriptor writes. Preserve physical-device capabilities and limits. */
#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>
#ifdef PW12_USE_GP
#include "descriptor-spirv.h"
#endif
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <spirv/unified1/spirv.h>
#include "protocol.h"
static FILE *sink;
static PFN_vkGetInstanceProcAddr gpa;
static PFN_vkGetDeviceProcAddr dpa;
static VkDevice gpu;
static VkInstance instance;
static atomic_uint unsupported, null_writes, copies, sets;
#define MSG(...)                                                                                               \
    do {                                                                                                       \
        fprintf(sink, "[pw-local] " __VA_ARGS__);                                                              \
        fputc('\n', sink);                                                                                     \
        fflush(sink);                                                                                          \
    } while (0)
static void reject(const char *why) {
    if (!atomic_fetch_add(&unsupported, 1))
        MSG("REJECT %s", why);
}
#define I(fn) ((PFN_##fn)gpa(instance, #fn))
#define D(fn) ((PFN_##fn)dpa(gpu, #fn))
static bool native_copy, native_null, conditional, address, indirect_count;
static VkPhysicalDeviceFeatures enabled;
int pw12_first_instance(void) {
    return enabled.drawIndirectFirstInstance;
}
unsigned pw12_multi_draw(void) {
    return enabled.multiDrawIndirect;
}
int pw12_draw_count(void) {
    return indirect_count;
}
uint32_t pw12_query_features(void) {
    uint32_t features = PW12_OCCLUSION_QUERIES;
    if (enabled.occlusionQueryPrecise)
        features |= PW12_PRECISE_OCCLUSION;
    /* vkd3d needs device addresses for its complete 64-bit predicate
     * snapshot. The copy-only fallback examines just the low word. */
    if (conditional && address)
        features |= PW12_DRAW_PREDICATION;
    return features;
}
int pw_independent_blend(void) {
    return enabled.independentBlend;
}
static VkResult VKAPI_CALL p_vkCreateDevice(VkPhysicalDevice pd, const VkDeviceCreateInfo *ci,
                                            const VkAllocationCallbacks *alloc, VkDevice *out) {
    VkResult r = I(vkCreateDevice)(pd, ci, alloc, out);
    if (r != VK_SUCCESS)
        return r;
    gpu = *out;
    native_null = conditional = address = false;
    enabled = ci->pEnabledFeatures ? *ci->pEnabledFeatures : (VkPhysicalDeviceFeatures){0};
    for (const VkBaseInStructure *p = ci->pNext; p; p = p->pNext) {
        if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT)
            conditional = ((const VkPhysicalDeviceConditionalRenderingFeaturesEXT *)p)->conditionalRendering;
        if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES)
            address = ((const VkPhysicalDeviceBufferDeviceAddressFeatures *)p)->bufferDeviceAddress;
        if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES)
            address = ((const VkPhysicalDeviceVulkan12Features *)p)->bufferDeviceAddress;
        if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2)
            enabled = ((const VkPhysicalDeviceFeatures2 *)p)->features;
        if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT)
            native_null = ((const VkPhysicalDeviceRobustness2FeaturesEXT *)p)->nullDescriptor;
    }
    native_copy = indirect_count = false;
    for (uint32_t i = 0; i < ci->enabledExtensionCount; ++i) {
        if (!strcmp(ci->ppEnabledExtensionNames[i], VK_KHR_COPY_COMMANDS_2_EXTENSION_NAME))
            native_copy = true;
        if (!strcmp(ci->ppEnabledExtensionNames[i], VK_KHR_DRAW_INDIRECT_COUNT_EXTENSION_NAME))
            indirect_count = true;
    }
    return r;
}
static VkResult VKAPI_CALL p_vkAllocateDescriptorSets(VkDevice dev, const VkDescriptorSetAllocateInfo *ai,
                                                      VkDescriptorSet *out) {
    for (const VkBaseInStructure *p = ai->pNext; p; p = p->pNext)
        if (p->sType == VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO) {
            const VkDescriptorSetVariableDescriptorCountAllocateInfo *counts = (const void *)p;
            for (unsigned i = 0; i < counts->descriptorSetCount; ++i)
                if (counts->pDescriptorCounts[i] > PW12_MAX_HEAP) {
                    reject("descriptor allocation exceeds the heap budget");
                    return VK_ERROR_OUT_OF_POOL_MEMORY;
                }
        }
    atomic_fetch_add(&sets, ai->descriptorSetCount);
    return D(vkAllocateDescriptorSets)(dev, ai, out);
}
static int null_update(const VkWriteDescriptorSet *w, unsigned i) {
    switch (w->descriptorType) {
    case VK_DESCRIPTOR_TYPE_SAMPLER:
        return !w->pImageInfo[i].sampler;
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
    case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
    case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
    case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
        return !w->pImageInfo[i].imageView;
    case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
        return !w->pTexelBufferView[i];
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
        return !w->pBufferInfo[i].buffer;
    default:
        return 0;
    }
}
static void VKAPI_CALL p_vkUpdateDescriptorSets(VkDevice dev, uint32_t nw, const VkWriteDescriptorSet *writes,
                                                uint32_t nc, const VkCopyDescriptorSet *cp) {
    for (unsigned j = 0; j < nw; ++j)
        for (unsigned i = 0; i < writes[j].descriptorCount; ++i)
            if (null_update(&writes[j], i)) {
                atomic_fetch_add(&null_writes, 1);
                reject("null descriptor write outside the closed profile");
                return;
            }
    D(vkUpdateDescriptorSets)(dev, nw, writes, nc, cp);
}
/* 2.6 only emits plain Copy2 regions. Preserve all rows in one legacy call.
 * Extension chains with additional semantics are not accepted. */
#define CONVERT(dst_type, field)                                                                               \
    dst_type local[8];                                                                                         \
    if (!c->regionCount || c->regionCount > 8192 || c->pNext) {                                                \
        reject("unsupported Copy2 operation");                                                                 \
        return;                                                                                                \
    }                                                                                                          \
    dst_type *r = c->regionCount <= 8 ? local : malloc(sizeof(*r) * c->regionCount);                           \
    if (!r) {                                                                                                  \
        reject("Copy2 OOM");                                                                                   \
        return;                                                                                                \
    }                                                                                                          \
    for (unsigned i = 0; i < c->regionCount; ++i) {                                                            \
        if (c->pRegions[i].pNext) {                                                                            \
            reject("unsupported Copy2 region pNext");                                                          \
            if (r != local)                                                                                    \
                free(r);                                                                                       \
            return;                                                                                            \
        }                                                                                                      \
        _Static_assert(sizeof(*r) <= sizeof(*c->pRegions) - offsetof(__typeof__(*c->pRegions), field),         \
                       "copy ABI");                                                                            \
        memcpy(&r[i], &c->pRegions[i].field, sizeof(*r));                                                      \
    }
#define FINISH()                                                                                               \
    do {                                                                                                       \
        if (r != local)                                                                                        \
            free(r);                                                                                           \
        atomic_fetch_add(&copies, 1);                                                                          \
    } while (0)
#include <stddef.h>
static void VKAPI_CALL p_vkCmdCopyBuffer2KHR(VkCommandBuffer cb, const VkCopyBufferInfo2KHR *c) {
    CONVERT(VkBufferCopy, srcOffset);
    D(vkCmdCopyBuffer)(cb, c->srcBuffer, c->dstBuffer, c->regionCount, r);
    FINISH();
}
static void VKAPI_CALL p_vkCmdCopyImage2KHR(VkCommandBuffer cb, const VkCopyImageInfo2KHR *c) {
    CONVERT(VkImageCopy, srcSubresource);
    D(vkCmdCopyImage)(cb, c->srcImage, c->srcImageLayout, c->dstImage, c->dstImageLayout, c->regionCount, r);
    FINISH();
}
static void VKAPI_CALL p_vkCmdCopyBufferToImage2KHR(VkCommandBuffer cb, const VkCopyBufferToImageInfo2KHR *c) {
    CONVERT(VkBufferImageCopy, bufferOffset);
    D(vkCmdCopyBufferToImage)(cb, c->srcBuffer, c->dstImage, c->dstImageLayout, c->regionCount, r);
    FINISH();
}
static void VKAPI_CALL p_vkCmdCopyImageToBuffer2KHR(VkCommandBuffer cb, const VkCopyImageToBufferInfo2KHR *c) {
    CONVERT(VkBufferImageCopy, bufferOffset);
    D(vkCmdCopyImageToBuffer)(cb, c->srcImage, c->srcImageLayout, c->dstBuffer, c->regionCount, r);
    FINISH();
}
static void VKAPI_CALL p_vkCmdBlitImage2KHR(VkCommandBuffer cb, const VkBlitImageInfo2KHR *c) {
    CONVERT(VkImageBlit, srcSubresource);
    D(vkCmdBlitImage)(cb, c->srcImage, c->srcImageLayout, c->dstImage, c->dstImageLayout, c->regionCount, r,
                      c->filter);
    FINISH();
}
static void VKAPI_CALL p_vkCmdResolveImage2KHR(VkCommandBuffer cb, const VkResolveImageInfo2KHR *c) {
    CONVERT(VkImageResolve, srcSubresource);
    D(vkCmdResolveImage)(cb, c->srcImage, c->srcImageLayout, c->dstImage, c->dstImageLayout, c->regionCount, r);
    FINISH();
}
/* The descriptor count limit and indexing features are independent.
 * Check the capabilities emitted by the translator against what was
 * actually enabled, including on devices with large descriptor heaps. */
static bool allowed_capability(uint32_t capability) {
    switch (capability) {
    case SpvCapabilityInt64:
        return false;
    case SpvCapabilitySampledImageArrayDynamicIndexing:
        return enabled.shaderSampledImageArrayDynamicIndexing;
    case SpvCapabilityUniformBufferArrayDynamicIndexing:
        return enabled.shaderUniformBufferArrayDynamicIndexing;
    case SpvCapabilityStorageBufferArrayDynamicIndexing:
        return enabled.shaderStorageBufferArrayDynamicIndexing;
    case SpvCapabilityStorageImageArrayDynamicIndexing:
        return enabled.shaderStorageImageArrayDynamicIndexing;
    default:
        return true;
    }
}
/* The optional lowering handles supported scalar uint64 operations.
 * The standalone build instead compiles a 32-bit query resolve helper.
 * Reject any remaining Int64 capability before calling the driver. */
static unsigned lowered;
static VkResult VKAPI_CALL p_vkCreateShaderModule(VkDevice dev, const VkShaderModuleCreateInfo *ci,
                                                  const VkAllocationCallbacks *allocator, VkShaderModule *out) {
    VkShaderModuleCreateInfo c = *ci;
    uint32_t *converted = NULL;
#ifdef PW12_USE_GP
    size_t words = 0;
    enum gp_spirv_result status = gp_spirv_lower_uint64(ci->pCode, ci->codeSize / 4, &converted, &words);
    if (status == GP_SPIRV_REWRITTEN) {
        ++lowered;
        c.pCode = converted;
        c.codeSize = words * 4;
    } else if (status != GP_SPIRV_UNCHANGED) {
        free(converted);
        reject("unsupported shader");
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
#endif
    for (size_t off = 5; off < c.codeSize / 4;) {
        size_t len = c.pCode[off] >> 16;
        if (!len || len > c.codeSize / 4 - off ||
            ((c.pCode[off] & SpvOpCodeMask) == SpvOpCapability &&
             (len != 2 || !allowed_capability(c.pCode[off + 1])))) {
            free(converted);
            reject("invalid or unsupported shader");
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        off += len;
    }
    VkResult r = D(vkCreateShaderModule)(dev, &c, allocator, out);
    free(converted);
    return r;
}
int pw_supported(void) {
    return !unsupported;
}
#define ROUTE(fn)                                                                                              \
    if (!strcmp(name, #fn))                                                                                    \
    return (PFN_vkVoidFunction)p_##fn
static PFN_vkVoidFunction VKAPI_CALL p_vkGetDeviceProcAddr(VkDevice device, const char *name) {
    ROUTE(vkCreateShaderModule);
    ROUTE(vkAllocateDescriptorSets);
    if (!native_null) {
        ROUTE(vkUpdateDescriptorSets);
    }
    if (!native_copy) {
        ROUTE(vkCmdCopyBuffer2KHR);
        ROUTE(vkCmdCopyImage2KHR);
        ROUTE(vkCmdCopyBufferToImage2KHR);
        ROUTE(vkCmdCopyImageToBuffer2KHR);
        ROUTE(vkCmdBlitImage2KHR);
        ROUTE(vkCmdResolveImage2KHR);
    }
    return dpa(device, name);
}
static PFN_vkVoidFunction VKAPI_CALL inject(VkInstance in, const char *name) {
    if (in) {
        instance = in;
        dpa = (PFN_vkGetDeviceProcAddr)gpa(in, "vkGetDeviceProcAddr");
        ROUTE(vkGetDeviceProcAddr);
        ROUTE(vkCreateDevice);
    }
    return gpa(in, name);
}
PFN_vkGetInstanceProcAddr pw_begin(FILE *log, PFN_vkGetInstanceProcAddr loader) {
    sink = log;
    gpa = loader;
    unsupported = null_writes = copies = sets = 0;
    lowered = 0;
    return inject;
}
int pw_finish(void) {
    MSG("sets=%u coreCopies=%u nullWrites=%u rejected=%u", sets, copies, null_writes, unsupported);
    MSG("internal uint64 lowered=%u", lowered);
    return !!unsupported;
}
