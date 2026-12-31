// Windows Vulkan ICD discovery, queue translation and unsupported-feature checks.
// Include vulkan_core.h and vk_video from the SDK. These probes load pntvk directly.
#define WIN32_LEAN_AND_MEAN
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <vulkan/vulkan_core.h>
#include <cstdio>
#include <cstring>
#include <vector>

#define EXPECT(test) do { if (!(test)) { std::printf("FAIL %d %s\n", __LINE__, #test); return 1; } } while (0)
#define LOAD(fn) auto fn = reinterpret_cast<PFN_##fn>(proc(instance, #fn)); EXPECT(fn)

int main() {
#ifdef __x86_64__
    HMODULE dll = LoadLibraryW(L"pntvk64.dll");
#else
    HMODULE dll = LoadLibraryW(L"pntvk.dll");
#endif
    EXPECT(dll);
    const auto proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(dll, "vk_icdGetInstanceProcAddr"));
    const auto physical = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(dll, "vk_icdGetPhysicalDeviceProcAddr"));
    EXPECT(proc && physical);
    VkInstance instance{};
    LOAD(vkEnumerateInstanceVersion);
    LOAD(vkEnumerateInstanceLayerProperties);
    LOAD(vkEnumerateInstanceExtensionProperties);
    LOAD(vkCreateInstance);
    uint32_t version = 0, count = 1;
    EXPECT(vkEnumerateInstanceVersion(&version) == VK_SUCCESS && version == VK_API_VERSION_1_1);
    EXPECT(vkEnumerateInstanceLayerProperties(&count, nullptr) == VK_SUCCESS && !count);
    EXPECT(vkEnumerateInstanceExtensionProperties("not-a-layer", &count, nullptr) == VK_ERROR_LAYER_NOT_PRESENT);
    EXPECT(vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> exts(count);
    EXPECT(vkEnumerateInstanceExtensionProperties(nullptr, &count, exts.data()) == VK_SUCCESS);
    bool surface = false, win = false, properties2 = false, groups = false;
    const char* externalNames[]{VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME,
                                VK_KHR_EXTERNAL_SEMAPHORE_CAPABILITIES_EXTENSION_NAME,
                                VK_KHR_EXTERNAL_FENCE_CAPABILITIES_EXTENSION_NAME};
    const char* externalCommands[]{"vkGetPhysicalDeviceExternalBufferPropertiesKHR",
                                   "vkGetPhysicalDeviceExternalSemaphorePropertiesKHR",
                                   "vkGetPhysicalDeviceExternalFencePropertiesKHR"};
    uint32_t externalMask = 0;
    for (auto& e : exts) {
        if (!std::strcmp(e.extensionName, VK_KHR_SURFACE_EXTENSION_NAME)) surface = true;
        else if (!std::strcmp(e.extensionName, "VK_KHR_win32_surface")) win = true;
        else if (!std::strcmp(e.extensionName, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME)) {
            EXPECT(e.specVersion == 2);
            properties2 = true;
        } else if (!std::strcmp(e.extensionName, VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME)) {
            EXPECT(e.specVersion == 1);
            groups = true;
        } else {
            uint32_t i = 0;
            while (i < 3 && std::strcmp(e.extensionName, externalNames[i])) ++i;
            EXPECT(i < 3 && e.specVersion == 1);
            externalMask |= 1u << i;
        }
    }
    EXPECT(externalMask == 0 || externalMask == 7);
    EXPECT(surface == win && properties2 && groups && count == 2u + (surface ? 2u : 0u) + (externalMask ? 3u : 0u));
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_0;
    const char* unsupported = "VK_OHOS_surface";
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &app;
    ci.enabledExtensionCount = 1;
    ci.ppEnabledExtensionNames = &unsupported;
    EXPECT(vkCreateInstance(&ci, nullptr, &instance) == VK_ERROR_EXTENSION_NOT_PRESENT);
    ci.enabledExtensionCount = 0;
    ci.enabledLayerCount = 1;
    ci.ppEnabledLayerNames = &unsupported;
    EXPECT(vkCreateInstance(&ci, nullptr, &instance) == VK_ERROR_LAYER_NOT_PRESENT);
    ci.enabledLayerCount = 0;
    EXPECT(vkCreateInstance(&ci, nullptr, &instance) == VK_SUCCESS && instance);
    EXPECT(!physical(instance, "vkCreateInstance") && !physical(instance, "vkCreateBuffer"));
    EXPECT(physical(instance, "vkGetPhysicalDeviceProperties") && !physical(instance, "vkUnknown"));
    EXPECT(!physical(instance, "vkGetPhysicalDeviceFeatures2KHR"));
    EXPECT(!proc(instance, "vkGetPhysicalDeviceProperties2KHR"));
    EXPECT(!proc(instance, "vkEnumeratePhysicalDeviceGroupsKHR"));
    const char* groupCommands[]{"vkGetDeviceGroupPeerMemoryFeaturesKHR", "vkCmdSetDeviceMaskKHR", "vkCmdDispatchBaseKHR"};
    const char* groupPresentation[]{"vkGetDeviceGroupSurfacePresentModesKHR", "vkGetDeviceGroupPresentCapabilitiesKHR"};
    for (auto name : groupCommands) EXPECT(!proc(instance, name));
    for (auto name : groupPresentation) EXPECT(!proc(instance, name));
    EXPECT(!proc(instance, "vkAcquireNextImage2KHR"));
    EXPECT(!proc(instance, "vkGetPhysicalDevicePresentRectanglesKHR"));
    for (auto name : externalCommands) EXPECT(!proc(instance, name) && !physical(instance, name));
    EXPECT(proc(instance, "vkEnumeratePhysicalDeviceGroups"));
    EXPECT(!proc(instance, "vkCmdPushDescriptorSetKHR"));
    const char* passCommands[]{"vkCreateRenderPass2KHR", "vkCmdBeginRenderPass2KHR",
                               "vkCmdNextSubpass2KHR", "vkCmdEndRenderPass2KHR"};
    for (auto name : passCommands) EXPECT(!proc(instance, name));
    EXPECT(!proc(instance, "vkCmdPushDescriptorSetWithTemplateKHR"));
    {
        // Extensions with disabled instance dependencies must stay hidden.
        EXPECT(!proc(instance, "vkGetDescriptorSetLayoutSupportKHR"));
        EXPECT(!proc(instance, "vkCreateSwapchainKHR"));
        LOAD(vkDestroyInstance);
        LOAD(vkEnumeratePhysicalDevices);
        LOAD(vkEnumerateDeviceExtensionProperties);
        VkPhysicalDevice gpu{};
        count = 1;
        VkResult rc = vkEnumeratePhysicalDevices(instance, &count, &gpu);
        EXPECT((rc == VK_SUCCESS || rc == VK_INCOMPLETE) && count == 1 && gpu);
        EXPECT(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, nullptr) == VK_SUCCESS);
        std::vector<VkExtensionProperties> available(count);
        EXPECT(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, available.data()) == VK_SUCCESS);
        for (const auto& e : available) {
            EXPECT(std::strcmp(e.extensionName, VK_KHR_MAINTENANCE_3_EXTENSION_NAME));
            EXPECT(std::strcmp(e.extensionName, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME));
            EXPECT(std::strcmp(e.extensionName, VK_KHR_MULTIVIEW_EXTENSION_NAME));
            EXPECT(std::strcmp(e.extensionName, VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME));
            EXPECT(std::strcmp(e.extensionName, VK_KHR_16BIT_STORAGE_EXTENSION_NAME));
            EXPECT(std::strcmp(e.extensionName, VK_KHR_8BIT_STORAGE_EXTENSION_NAME));
            EXPECT(std::strcmp(e.extensionName, VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME));
            EXPECT(std::strcmp(e.extensionName, VK_KHR_VARIABLE_POINTERS_EXTENSION_NAME));
            EXPECT(std::strcmp(e.extensionName, VK_KHR_DEVICE_GROUP_EXTENSION_NAME));
            EXPECT(std::strcmp(e.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME));
            EXPECT(std::strcmp(e.extensionName, VK_KHR_SWAPCHAIN_MUTABLE_FORMAT_EXTENSION_NAME));
        }
        vkDestroyInstance(instance, nullptr);
    }
    for (uint32_t i = 0; i < 3; ++i) {
        const char* names[]{externalNames[i], VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME};
        ci.ppEnabledExtensionNames = names;
        ci.enabledExtensionCount = 2;
        if (!externalMask) {
            EXPECT(vkCreateInstance(&ci, nullptr, &instance) == VK_ERROR_EXTENSION_NOT_PRESENT && !instance);
            continue;
        }
        EXPECT(vkCreateInstance(&ci, nullptr, &instance) == VK_SUCCESS && instance);
        LOAD(vkDestroyInstance);
        for (uint32_t j = 0; j < 3; ++j) {
            EXPECT(bool(proc(instance, externalCommands[j])) == (j == i));
            EXPECT(bool(physical(instance, externalCommands[j])) == (j == i));
        }
        for (auto name : {"vkGetPhysicalDeviceExternalBufferProperties",
                          "vkGetPhysicalDeviceExternalSemaphoreProperties",
                          "vkGetPhysicalDeviceExternalFenceProperties"})
            EXPECT(proc(instance, name) && physical(instance, name));
        vkDestroyInstance(instance, nullptr);
    }
    std::printf("Device ID capability queries %u\n", unsigned(externalMask != 0));
    const char* dependencies[] = {VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
                                  VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME, VK_KHR_SURFACE_EXTENSION_NAME};
    ci.enabledExtensionCount = surface ? 3 : 2;
    ci.ppEnabledExtensionNames = dependencies;
    EXPECT(vkCreateInstance(&ci, nullptr, &instance) == VK_SUCCESS && instance);
    LOAD(vkDestroyInstance);
    LOAD(vkEnumeratePhysicalDevices);
    LOAD(vkGetPhysicalDeviceProperties);
    LOAD(vkGetPhysicalDeviceFeatures);
    LOAD(vkGetPhysicalDeviceQueueFamilyProperties);
    LOAD(vkEnumerateDeviceExtensionProperties);
    LOAD(vkCreateDevice);
    LOAD(vkGetDeviceProcAddr);
    VkPhysicalDevice gpu{};
    count = 1;
    VkResult rc = vkEnumeratePhysicalDevices(instance, &count, &gpu);
    EXPECT((rc == VK_SUCCESS || rc == VK_INCOMPLETE) && count == 1 && gpu);
    LOAD(vkEnumeratePhysicalDeviceGroupsKHR);
    EXPECT(proc(instance, "vkEnumeratePhysicalDeviceGroups"));
    EXPECT(!physical(instance, "vkEnumeratePhysicalDeviceGroupsKHR"));
    EXPECT(proc(instance, "vkCmdDispatchBase"));
    EXPECT(vkEnumeratePhysicalDeviceGroupsKHR(instance, &count, nullptr) == VK_SUCCESS && count);
    struct GuardedGroup {
        VkPhysicalDeviceGroupProperties value;
        unsigned char guard[16];
    } groupStorage;
    std::memset(&groupStorage, 0xa5, sizeof(groupStorage));
    auto& group = groupStorage.value;
    group.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES;
    group.pNext = nullptr;
    count = 0;
    EXPECT(vkEnumeratePhysicalDeviceGroupsKHR(instance, &count, &group) == VK_INCOMPLETE && !count);
    EXPECT(group.physicalDeviceCount == 0xa5a5a5a5u);
    count = 1;
    rc = vkEnumeratePhysicalDeviceGroupsKHR(instance, &count, &group);
    EXPECT((rc == VK_SUCCESS || rc == VK_INCOMPLETE) && count == 1);
    EXPECT(group.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES && !group.pNext);
    EXPECT(group.physicalDeviceCount == 1 && !group.subsetAllocation && group.physicalDevices[0] == gpu);
    for (unsigned i = 1; i < VK_MAX_DEVICE_GROUP_SIZE; ++i) EXPECT(!group.physicalDevices[i]);
    for (auto byte : groupStorage.guard) EXPECT(byte == 0xa5);
    // On Win32 the size_t member in VkPhysicalDeviceLimits shifts the tail
    // by eight bytes. Check the caller's boundary as well as the fields.
    struct Properties {
        VkPhysicalDeviceProperties value;
        unsigned char guard[16];
    } storage{};
    static_assert(sizeof(VkPhysicalDeviceProperties) == (sizeof(size_t) == 4 ? 816 : 824));
    std::memset(storage.guard, 0xa5, sizeof(storage.guard));
    auto& props = storage.value;
    vkGetPhysicalDeviceProperties(gpu, &props);
    for (auto byte : storage.guard) EXPECT(byte == 0xa5);
    EXPECT((props.apiVersion == VK_API_VERSION_1_0 || props.apiVersion == version) && props.deviceName[0]);
    std::printf("Framebuffer layers %u\n", props.limits.maxFramebufferLayers);
    VkPhysicalDeviceFeatures features{};
    std::memset(&features, 0xff, sizeof(features));
    vkGetPhysicalDeviceFeatures(gpu, &features);
    // Native support varies. Every unbridged feature must be zero.
    auto other = features;
    EXPECT(features.fullDrawIndexUint32 <= VK_TRUE);
    other.fullDrawIndexUint32 = VK_FALSE;
    EXPECT(features.imageCubeArray <= VK_TRUE);
    other.imageCubeArray = VK_FALSE;
    EXPECT(features.independentBlend <= VK_TRUE);
    other.independentBlend = VK_FALSE;
    EXPECT(features.multiDrawIndirect <= VK_TRUE && features.drawIndirectFirstInstance <= VK_TRUE);
    EXPECT(features.multiDrawIndirect ? props.limits.maxDrawIndirectCount > 1 : props.limits.maxDrawIndirectCount == 1);
    other.multiDrawIndirect = other.drawIndirectFirstInstance = VK_FALSE;
    EXPECT(features.sampleRateShading <= VK_TRUE);
    other.sampleRateShading = VK_FALSE;
    EXPECT(features.depthClamp <= VK_TRUE);
    other.depthClamp = VK_FALSE;
    EXPECT(features.depthBiasClamp <= VK_TRUE);
    other.depthBiasClamp = VK_FALSE;
    EXPECT(features.fillModeNonSolid <= VK_TRUE);
    other.fillModeNonSolid = VK_FALSE;
    EXPECT(features.depthBounds <= VK_TRUE);
    other.depthBounds = VK_FALSE;
    EXPECT(features.alphaToOne <= VK_TRUE);
    other.alphaToOne = VK_FALSE;
    EXPECT(features.samplerAnisotropy <= VK_TRUE);
    other.samplerAnisotropy = VK_FALSE;
    EXPECT(features.textureCompressionBC <= VK_TRUE && features.textureCompressionETC2 <= VK_TRUE);
    EXPECT(features.textureCompressionASTC_LDR <= VK_TRUE);
    other.textureCompressionBC = other.textureCompressionETC2 = other.textureCompressionASTC_LDR = VK_FALSE;
    EXPECT(features.robustBufferAccess <= VK_TRUE);
    EXPECT(features.shaderUniformBufferArrayDynamicIndexing <= VK_TRUE);
    EXPECT(features.shaderSampledImageArrayDynamicIndexing <= VK_TRUE);
    EXPECT(features.shaderStorageBufferArrayDynamicIndexing <= VK_TRUE);
    EXPECT(features.shaderStorageImageArrayDynamicIndexing <= VK_TRUE);
    other.robustBufferAccess = VK_FALSE;
    other.shaderUniformBufferArrayDynamicIndexing = other.shaderSampledImageArrayDynamicIndexing = VK_FALSE;
    other.shaderStorageBufferArrayDynamicIndexing = other.shaderStorageImageArrayDynamicIndexing = VK_FALSE;
    EXPECT(features.occlusionQueryPrecise <= VK_TRUE);
    other.occlusionQueryPrecise = VK_FALSE;
    EXPECT(features.shaderClipDistance <= VK_TRUE);
    EXPECT(features.shaderClipDistance ? props.limits.maxClipDistances >= 8 : !props.limits.maxClipDistances);
    EXPECT(!props.limits.maxCullDistances && props.limits.maxCombinedClipAndCullDistances == props.limits.maxClipDistances);
    other.shaderClipDistance = VK_FALSE;
    EXPECT(features.fragmentStoresAndAtomics <= VK_TRUE && features.vertexPipelineStoresAndAtomics <= VK_TRUE);
    if (features.fragmentStoresAndAtomics || features.vertexPipelineStoresAndAtomics) {
        EXPECT(props.limits.maxPerStageDescriptorStorageImages && props.limits.maxPerStageDescriptorStorageBuffers);
        EXPECT(props.limits.maxFragmentCombinedOutputResources);
    }
    other.vertexPipelineStoresAndAtomics = other.fragmentStoresAndAtomics = VK_FALSE;
    EXPECT(features.shaderStorageImageExtendedFormats <= VK_TRUE);
    if (features.shaderStorageImageExtendedFormats) EXPECT(props.limits.maxPerStageDescriptorStorageImages > 0);
    other.shaderStorageImageExtendedFormats = VK_FALSE;
    EXPECT(features.shaderInt16 <= VK_TRUE);
    other.shaderInt16 = VK_FALSE;
    const VkPhysicalDeviceFeatures zero{};
    EXPECT(!std::memcmp(&other, &zero, sizeof(zero)));
    VkQueueFamilyProperties q{};
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, nullptr);
    EXPECT(count == 1);
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, &q);
    const bool compute = props.limits.maxComputeWorkGroupInvocations != 0;
    VkQueueFlags expected = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_TRANSFER_BIT;
    if (compute) expected |= VK_QUEUE_COMPUTE_BIT;
    EXPECT(q.queueCount == 1 && q.queueFlags == expected);
    if (q.timestampValidBits) {
        EXPECT(q.timestampValidBits >= 36 && q.timestampValidBits <= 64 && props.limits.timestampPeriod > 0);
    } else {
        EXPECT(!props.limits.timestampComputeAndGraphics);
    }
    EXPECT(vkEnumerateDeviceExtensionProperties(gpu, "not-a-layer", &count, nullptr) == VK_ERROR_LAYER_NOT_PRESENT);
    EXPECT(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, nullptr) == VK_SUCCESS);
    bool maintenance1 = false, maintenance2 = false, storageClass = false, countDraws = false;
    bool requirements = false, dedicated = false, bind2 = false;
    bool groupDevice = false, swap = false, relaxed = false, pointers = false;
    bool storage16 = false, storage8 = false, arithmetic = false, multiview = false, pass2 = false;
    bool list = false, mutableSwap = false, maintenance3 = false, templates = false, push = false;
    if (count) {
        std::vector<VkExtensionProperties> extensions(count);
        uint32_t partial = count - 1;
        EXPECT(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &partial, extensions.data()) == VK_INCOMPLETE);
        EXPECT(partial + 1 == count);
        EXPECT(vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, extensions.data()) == VK_SUCCESS);
        bool draw = false;
        for (uint32_t i = 0; i < count; ++i) {
            const auto& e = extensions[i];
            if (!std::strcmp(e.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
                EXPECT(!swap && surface);
                swap = true;
            } else if (!std::strcmp(e.extensionName, VK_KHR_DEVICE_GROUP_EXTENSION_NAME)) {
                EXPECT(!groupDevice && e.specVersion == VK_KHR_DEVICE_GROUP_SPEC_VERSION);
                groupDevice = true;
            } else if (!std::strcmp(e.extensionName, VK_KHR_RELAXED_BLOCK_LAYOUT_EXTENSION_NAME)) {
                EXPECT(!relaxed && e.specVersion == VK_KHR_RELAXED_BLOCK_LAYOUT_SPEC_VERSION);
                relaxed = true;
            } else if (!std::strcmp(e.extensionName, VK_KHR_VARIABLE_POINTERS_EXTENSION_NAME)) {
                EXPECT(!pointers && e.specVersion == VK_KHR_VARIABLE_POINTERS_SPEC_VERSION);
                pointers = true;
            } else if (!std::strcmp(e.extensionName, VK_KHR_SHADER_DRAW_PARAMETERS_EXTENSION_NAME)) {
                EXPECT(!draw && e.specVersion == VK_KHR_SHADER_DRAW_PARAMETERS_SPEC_VERSION);
                draw = true;
            } else if (!std::strcmp(e.extensionName, VK_KHR_MAINTENANCE1_EXTENSION_NAME)) {
                EXPECT(!maintenance1 && e.specVersion == VK_KHR_MAINTENANCE1_SPEC_VERSION);
                maintenance1 = true;
            } else if (!std::strcmp(e.extensionName, VK_KHR_STORAGE_BUFFER_STORAGE_CLASS_EXTENSION_NAME)) {
                EXPECT(!storageClass && e.specVersion == VK_KHR_STORAGE_BUFFER_STORAGE_CLASS_SPEC_VERSION);
                storageClass = true;
            } else if (!std::strcmp(e.extensionName, VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME)) {
                EXPECT(!requirements && e.specVersion == VK_KHR_GET_MEMORY_REQUIREMENTS_2_SPEC_VERSION);
                requirements = true;
            } else if (!std::strcmp(e.extensionName, VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME)) {
                EXPECT(!dedicated && e.specVersion == VK_KHR_DEDICATED_ALLOCATION_SPEC_VERSION);
                dedicated = true;
            } else if (!std::strcmp(e.extensionName, VK_KHR_BIND_MEMORY_2_EXTENSION_NAME)) {
                EXPECT(!bind2 && e.specVersion == VK_KHR_BIND_MEMORY_2_SPEC_VERSION);
                bind2 = true;
            } else if (!std::strcmp(e.extensionName, VK_KHR_MAINTENANCE_2_EXTENSION_NAME)) {
                EXPECT(!maintenance2 && e.specVersion == VK_KHR_MAINTENANCE_2_SPEC_VERSION);
                maintenance2 = true;
            } else if (!std::strcmp(e.extensionName, VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME)) {
                EXPECT(!list && e.specVersion == VK_KHR_IMAGE_FORMAT_LIST_SPEC_VERSION);
                list = true;
            } else if (!std::strcmp(e.extensionName, VK_KHR_SWAPCHAIN_MUTABLE_FORMAT_EXTENSION_NAME)) {
                EXPECT(!mutableSwap && e.specVersion == VK_KHR_SWAPCHAIN_MUTABLE_FORMAT_SPEC_VERSION);
                mutableSwap = true;
            } else if (!std::strcmp(e.extensionName, VK_KHR_MAINTENANCE_3_EXTENSION_NAME)) {
                EXPECT(!maintenance3 && e.specVersion == VK_KHR_MAINTENANCE_3_SPEC_VERSION);
                maintenance3 = true;
            } else if (!std::strcmp(e.extensionName, VK_KHR_DESCRIPTOR_UPDATE_TEMPLATE_EXTENSION_NAME)) {
                EXPECT(!templates && e.specVersion == VK_KHR_DESCRIPTOR_UPDATE_TEMPLATE_SPEC_VERSION);
                templates = true;
            } else if (!std::strcmp(e.extensionName, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME)) {
                EXPECT(!push && e.specVersion == VK_KHR_PUSH_DESCRIPTOR_SPEC_VERSION);
                push = true;
            } else if (!std::strcmp(e.extensionName, VK_KHR_DRAW_INDIRECT_COUNT_EXTENSION_NAME)) {
                EXPECT(!countDraws && e.specVersion == VK_KHR_DRAW_INDIRECT_COUNT_SPEC_VERSION);
                countDraws = true;
            } else if (!std::strcmp(e.extensionName, VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME)) {
                EXPECT(!pass2 && e.specVersion == VK_KHR_CREATE_RENDERPASS_2_SPEC_VERSION);
                pass2 = true;
            } else if (!std::strcmp(e.extensionName, VK_KHR_MULTIVIEW_EXTENSION_NAME)) {
                EXPECT(!multiview && e.specVersion == VK_KHR_MULTIVIEW_SPEC_VERSION);
                multiview = true;
            } else if (!std::strcmp(e.extensionName, VK_KHR_16BIT_STORAGE_EXTENSION_NAME)) {
                EXPECT(!storage16 && e.specVersion == VK_KHR_16BIT_STORAGE_SPEC_VERSION);
                storage16 = true;
            } else if (!std::strcmp(e.extensionName, VK_KHR_8BIT_STORAGE_EXTENSION_NAME)) {
                EXPECT(!storage8 && e.specVersion == VK_KHR_8BIT_STORAGE_SPEC_VERSION);
                storage8 = true;
            } else if (!std::strcmp(e.extensionName, VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME)) {
                EXPECT(!arithmetic && e.specVersion == VK_KHR_SHADER_FLOAT16_INT8_SPEC_VERSION);
                arithmetic = true;
            } else EXPECT(false);
        }
    }
    const float priority = 1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount = 1;
    qi.pQueuePriorities = &priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    di.enabledExtensionCount = 1;
    di.ppEnabledExtensionNames = &unsupported;
    VkDevice dev{};
    EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_EXTENSION_NOT_PRESENT);
    di.enabledExtensionCount = 0;
    {
        // Direct ICD only. Check rejection before forwarding the device request.
        VkPhysicalDevice members[] = {gpu, gpu};
        VkDeviceGroupDeviceCreateInfo groupInfo{VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO};
        groupInfo.physicalDeviceCount = 2;
        groupInfo.pPhysicalDevices = members;
        di.pNext = &groupInfo;
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_FEATURE_NOT_PRESENT && !dev);
        groupInfo.physicalDeviceCount = 1;
        members[0] = VK_NULL_HANDLE;
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_FEATURE_NOT_PRESENT && !dev);
        groupInfo.physicalDeviceCount = 0;
        groupInfo.pPhysicalDevices = nullptr;
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_SUCCESS && dev);
        auto drop = reinterpret_cast<PFN_vkDestroyDevice>(vkGetDeviceProcAddr(dev, "vkDestroyDevice"));
        EXPECT(drop);
        drop(dev, nullptr);
        dev = VK_NULL_HANDLE;
        di.pNext = nullptr;
    }
    di.pEnabledFeatures = &features;
    features.geometryShader = VK_TRUE;
    EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_FEATURE_NOT_PRESENT);
    features.geometryShader = VK_FALSE;
    for (auto* bit : {&features.vertexPipelineStoresAndAtomics, &features.fragmentStoresAndAtomics,
                      &features.shaderStorageImageExtendedFormats, &features.shaderInt16,
                      &features.robustBufferAccess, &features.shaderUniformBufferArrayDynamicIndexing,
                      &features.shaderSampledImageArrayDynamicIndexing, &features.shaderStorageBufferArrayDynamicIndexing,
                      &features.shaderStorageImageArrayDynamicIndexing}) {
        if (*bit) continue;
        *bit = VK_TRUE;
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_FEATURE_NOT_PRESENT);
        *bit = VK_FALSE;
    }
    std::printf("Storage image extended formats %u\n", features.shaderStorageImageExtendedFormats);
    std::printf("Graphics storage vertex %u fragment %u\n",
                features.vertexPipelineStoresAndAtomics, features.fragmentStoresAndAtomics);
    EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_SUCCESS && dev);
    EXPECT(!vkGetDeviceProcAddr(dev, "vkCreateDevice"));
    EXPECT(!vkGetDeviceProcAddr(dev, "vkEnumeratePhysicalDeviceGroupsKHR"));
    for (auto name : {"vkGetBufferMemoryRequirements2", "vkGetImageMemoryRequirements2",
                      "vkBindBufferMemory2", "vkBindImageMemory2", "vkCmdDispatchBase", "vkGetDeviceQueue2"})
        EXPECT(!vkGetDeviceProcAddr(dev, name));
    EXPECT(templates && push);
    for (const char* name : {"vkCmdPushDescriptorSetKHR", "vkCmdPushDescriptorSetWithTemplateKHR"}) {
        EXPECT(proc(instance, name));
        EXPECT(!vkGetDeviceProcAddr(dev, name));
    }
    for (const char* name : {"vkCreateDescriptorUpdateTemplateKHR", "vkDestroyDescriptorUpdateTemplateKHR",
                             "vkUpdateDescriptorSetWithTemplateKHR"}) {
        EXPECT(proc(instance, name));
        EXPECT(!vkGetDeviceProcAddr(dev, name));
    }
    EXPECT(!vkGetDeviceProcAddr(dev, "vkCreateInstance"));
    EXPECT(!vkGetDeviceProcAddr(dev, "vkCreateSwapchainKHR"));
    EXPECT(!vkGetDeviceProcAddr(dev, "vkUnknown"));
    EXPECT(bool(proc(instance, "vkGetDescriptorSetLayoutSupportKHR")) == maintenance3);
    EXPECT(!vkGetDeviceProcAddr(dev, "vkGetDescriptorSetLayoutSupportKHR"));
    for (auto name : groupCommands) {
        EXPECT(bool(proc(instance, name)) == groupDevice);
        EXPECT(!vkGetDeviceProcAddr(dev, name));
    }
    for (auto name : groupPresentation) {
        EXPECT(bool(proc(instance, name)) == (groupDevice && surface));
        EXPECT(!vkGetDeviceProcAddr(dev, name));
    }
    EXPECT(bool(proc(instance, "vkAcquireNextImage2KHR")) == (groupDevice && swap));
    EXPECT(!vkGetDeviceProcAddr(dev, "vkAcquireNextImage2KHR"));
    EXPECT(bool(proc(instance, "vkGetPhysicalDevicePresentRectanglesKHR")) == (groupDevice && surface));
    EXPECT(bool(physical(instance, "vkGetPhysicalDevicePresentRectanglesKHR")) == (groupDevice && surface));
    const char* countCommands[]{"vkCmdDrawIndirectCountKHR", "vkCmdDrawIndexedIndirectCountKHR"};
    for (auto name : countCommands) {
        EXPECT(bool(proc(instance, name)) == countDraws);
        EXPECT(!vkGetDeviceProcAddr(dev, name));
    }
    EXPECT(pass2 == (maintenance2 && multiview));
    for (auto name : passCommands) {
        EXPECT(bool(proc(instance, name)) == pass2);
        EXPECT(!vkGetDeviceProcAddr(dev, name));
    }
    EXPECT(bool(proc(instance, "vkTrimCommandPoolKHR")) == maintenance1);
    EXPECT(!vkGetDeviceProcAddr(dev, "vkTrimCommandPoolKHR"));
    EXPECT(!vkGetDeviceProcAddr(dev, "vkTrimCommandPool"));
    EXPECT(!vkGetDeviceProcAddr(dev, "vkGetBufferMemoryRequirements2KHR"));
    EXPECT(!vkGetDeviceProcAddr(dev, "vkGetImageMemoryRequirements2KHR"));
    EXPECT(!vkGetDeviceProcAddr(dev, "vkGetImageSparseMemoryRequirements2KHR"));
    EXPECT(!vkGetDeviceProcAddr(dev, "vkBindBufferMemory2KHR"));
    EXPECT(!vkGetDeviceProcAddr(dev, "vkBindImageMemory2KHR"));
    const auto queue = reinterpret_cast<PFN_vkGetDeviceQueue>(vkGetDeviceProcAddr(dev, "vkGetDeviceQueue"));
    const auto destroy = reinterpret_cast<PFN_vkDestroyDevice>(vkGetDeviceProcAddr(dev, "vkDestroyDevice"));
    EXPECT(queue && destroy);
    VkQueue first{}, again{};
    queue(dev, 0, 0, &first);
    queue(dev, 0, 0, &again);
    EXPECT(first && first == again);
    destroy(dev, nullptr);
    const char* groupExtensions[]{VK_KHR_DEVICE_GROUP_EXTENSION_NAME, VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    di.ppEnabledExtensionNames = groupExtensions;
    di.enabledExtensionCount = 1;
    if (groupDevice) {
        EXPECT(bind2);
        for (; di.enabledExtensionCount <= (swap ? 2u : 1u); ++di.enabledExtensionCount) {
            EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_SUCCESS && dev);
            for (auto name : groupCommands) EXPECT(vkGetDeviceProcAddr(dev, name));
            for (auto name : groupPresentation) EXPECT(bool(vkGetDeviceProcAddr(dev, name)) == surface);
            EXPECT(bool(vkGetDeviceProcAddr(dev, "vkAcquireNextImage2KHR")) == (di.enabledExtensionCount == 2));
            for (auto name : {"vkGetDeviceGroupPeerMemoryFeatures", "vkCmdSetDeviceMask", "vkCmdDispatchBase",
                              "vkGetPhysicalDevicePresentRectanglesKHR", "vkBindImageMemory2KHR"})
                EXPECT(!vkGetDeviceProcAddr(dev, name));
            destroy(dev, nullptr);
        }
    } else EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_EXTENSION_NOT_PRESENT);
    std::printf("Device group commands %u, WSI %u\n", unsigned(groupDevice), unsigned(groupDevice && swap));
    const char* countExt = VK_KHR_DRAW_INDIRECT_COUNT_EXTENSION_NAME;
    di.ppEnabledExtensionNames = &countExt;
    di.enabledExtensionCount = 1;
    if (countDraws) {
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_SUCCESS && dev);
        for (auto name : countCommands) EXPECT(vkGetDeviceProcAddr(dev, name));
        for (auto name : {"vkCmdDrawIndirectCount", "vkCmdDrawIndexedIndirectCount",
                          "vkCmdDrawIndirectCountAMD", "vkCmdDrawIndexedIndirectCountAMD"})
            EXPECT(!vkGetDeviceProcAddr(dev, name));
        destroy(dev, nullptr);
    } else EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_EXTENSION_NOT_PRESENT);
    std::printf("Draw indirect count %u\n", unsigned(countDraws));
    const char* trimExt = VK_KHR_MAINTENANCE1_EXTENSION_NAME;
    di.ppEnabledExtensionNames = &trimExt;
    di.enabledExtensionCount = 1;
    if (maintenance1) {
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_SUCCESS && dev);
        EXPECT(vkGetDeviceProcAddr(dev, "vkTrimCommandPoolKHR"));
        EXPECT(!vkGetDeviceProcAddr(dev, "vkTrimCommandPool"));
        destroy(dev, nullptr);
    } else {
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_EXTENSION_NOT_PRESENT);
    }
    const char* storageExt = VK_KHR_STORAGE_BUFFER_STORAGE_CLASS_EXTENSION_NAME;
    di.ppEnabledExtensionNames = &storageExt;
    if (storageClass) {
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_SUCCESS && dev);
        destroy(dev, nullptr);
    } else {
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_EXTENSION_NOT_PRESENT);
    }
    EXPECT(!dedicated || requirements);
    const char* memoryExts[] = {VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME, VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME};
    di.ppEnabledExtensionNames = memoryExts;
    di.enabledExtensionCount = 1;
    EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_EXTENSION_NOT_PRESENT);
    for (const auto* name : {"vkGetBufferMemoryRequirements2KHR", "vkGetImageMemoryRequirements2KHR",
                             "vkGetImageSparseMemoryRequirements2KHR"})
        EXPECT(bool(proc(instance, name)) == requirements);
    if (requirements) {
        di.ppEnabledExtensionNames = memoryExts + 1;
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_SUCCESS && dev);
        EXPECT(vkGetDeviceProcAddr(dev, "vkGetBufferMemoryRequirements2KHR"));
        EXPECT(vkGetDeviceProcAddr(dev, "vkGetImageMemoryRequirements2KHR"));
        EXPECT(vkGetDeviceProcAddr(dev, "vkGetImageSparseMemoryRequirements2KHR"));
        EXPECT(!vkGetDeviceProcAddr(dev, "vkGetBufferMemoryRequirements2"));
        destroy(dev, nullptr);
    }
    if (dedicated) {
        di.ppEnabledExtensionNames = memoryExts;
        di.enabledExtensionCount = 2;
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_SUCCESS && dev);
        destroy(dev, nullptr);
    }
    const char* bindExt = VK_KHR_BIND_MEMORY_2_EXTENSION_NAME;
    EXPECT(bool(proc(instance, "vkBindBufferMemory2KHR")) == bind2);
    EXPECT(bool(proc(instance, "vkBindImageMemory2KHR")) == bind2);
    di.ppEnabledExtensionNames = &bindExt;
    di.enabledExtensionCount = 1;
    if (bind2) {
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_SUCCESS && dev);
        EXPECT(vkGetDeviceProcAddr(dev, "vkBindBufferMemory2KHR"));
        EXPECT(vkGetDeviceProcAddr(dev, "vkBindImageMemory2KHR"));
        EXPECT(!vkGetDeviceProcAddr(dev, "vkBindBufferMemory2"));
        EXPECT(!vkGetDeviceProcAddr(dev, "vkBindImageMemory2"));
        EXPECT(!vkGetDeviceProcAddr(dev, "vkGetImageMemoryRequirements2KHR"));
        destroy(dev, nullptr);
    } else {
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_EXTENSION_NOT_PRESENT);
    }
    const char* usageExt = VK_KHR_MAINTENANCE_2_EXTENSION_NAME;
    di.ppEnabledExtensionNames = &usageExt;
    if (maintenance2) {
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_SUCCESS && dev);
        destroy(dev, nullptr);
    } else {
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_EXTENSION_NOT_PRESENT);
    }
    const char* formats = VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME;
    di.ppEnabledExtensionNames = &formats;
    if (list) {
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_SUCCESS && dev);
        destroy(dev, nullptr);
    } else {
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_EXTENSION_NOT_PRESENT);
    }
    const char* update = VK_KHR_DESCRIPTOR_UPDATE_TEMPLATE_EXTENSION_NAME;
    di.enabledExtensionCount = 1;
    di.ppEnabledExtensionNames = &update;
    EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_SUCCESS && dev);
    EXPECT(vkGetDeviceProcAddr(dev, "vkCreateDescriptorUpdateTemplateKHR"));
    EXPECT(vkGetDeviceProcAddr(dev, "vkUpdateDescriptorSetWithTemplateKHR"));
    EXPECT(vkGetDeviceProcAddr(dev, "vkDestroyDescriptorUpdateTemplateKHR"));
    EXPECT(!vkGetDeviceProcAddr(dev, "vkUpdateDescriptorSetWithTemplate"));
    EXPECT(!vkGetDeviceProcAddr(dev, "vkCmdPushDescriptorSetWithTemplateKHR"));
    destroy(dev, nullptr);
    const char* pushExts[]{VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, update};
    di.ppEnabledExtensionNames = pushExts;
    for (uint32_t count : {1u, 2u}) {
        di.enabledExtensionCount = count;
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_SUCCESS && dev);
        EXPECT(vkGetDeviceProcAddr(dev, "vkCmdPushDescriptorSetKHR"));
        EXPECT(bool(vkGetDeviceProcAddr(dev, "vkCmdPushDescriptorSetWithTemplateKHR")) == (count == 2));
        destroy(dev, nullptr);
    }
    di.enabledExtensionCount = 1;
    const char* layoutExt = VK_KHR_MAINTENANCE_3_EXTENSION_NAME;
    di.ppEnabledExtensionNames = &layoutExt;
    if (maintenance3) {
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_SUCCESS && dev);
        EXPECT(vkGetDeviceProcAddr(dev, "vkGetDescriptorSetLayoutSupportKHR"));
        EXPECT(!vkGetDeviceProcAddr(dev, "vkGetDescriptorSetLayoutSupport"));
        destroy(dev, nullptr);
    } else {
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_EXTENSION_NOT_PRESENT);
    }
    std::printf("Maintenance3 %u\n", unsigned(maintenance3));
    EXPECT(!(storage8 || storage16) || storageClass);
    const char* small[] = {VK_KHR_16BIT_STORAGE_EXTENSION_NAME, VK_KHR_8BIT_STORAGE_EXTENSION_NAME,
                           VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME};
    for (uint32_t i = 0; i < 2; ++i) {
        di.ppEnabledExtensionNames = small + i;
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_EXTENSION_NOT_PRESENT);
    }
    LOAD(vkGetPhysicalDeviceFeatures2KHR);
    LOAD(vkGetPhysicalDeviceProperties2KHR);
    // The application requested 1.0. The KHR query does not enable core 1.1 subgroups.
    // Output structures unknown to this version must remain untouched.
    VkPhysicalDeviceSubgroupProperties subgroup{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
    subgroup.subgroupSize = subgroup.supportedStages = subgroup.supportedOperations = subgroup.quadOperationsInAllStages = ~0u;
    VkPhysicalDeviceProperties2 propertiesQuery{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &subgroup};
    vkGetPhysicalDeviceProperties2KHR(gpu, &propertiesQuery);
    EXPECT(propertiesQuery.pNext == &subgroup && !subgroup.pNext && subgroup.subgroupSize == ~0u);
    EXPECT(subgroup.supportedStages == ~0u && subgroup.supportedOperations == ~0u && subgroup.quadOperationsInAllStages == ~0u);
    VkPhysicalDeviceVariablePointersFeatures variable{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VARIABLE_POINTERS_FEATURES};
    variable.variablePointersStorageBuffer = variable.variablePointers = ~0u;
    VkPhysicalDeviceFeatures2 pointerQuery{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &variable};
    vkGetPhysicalDeviceFeatures2KHR(gpu, &pointerQuery);
    EXPECT(pointerQuery.pNext == &variable && !variable.pNext && variable.variablePointersStorageBuffer == pointers);
    EXPECT(variable.variablePointers <= variable.variablePointersStorageBuffer && (!pointers || storageClass));
    std::printf("Relaxed layout %u, variable pointers %u%u\n", unsigned(relaxed),
                variable.variablePointersStorageBuffer, variable.variablePointers);
    const char* pointerNames[]{VK_KHR_VARIABLE_POINTERS_EXTENSION_NAME, VK_KHR_STORAGE_BUFFER_STORAGE_CLASS_EXTENSION_NAME};
    di.ppEnabledExtensionNames = pointerNames;
    di.enabledExtensionCount = 1;
    EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_EXTENSION_NOT_PRESENT);
    di.pNext = &variable;
    const auto full = variable.variablePointers;
    variable.variablePointersStorageBuffer = 1;
    di.enabledExtensionCount = 0;
    EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_FEATURE_NOT_PRESENT);
    if (pointers) {
        di.enabledExtensionCount = 2;
        for (unsigned i = 0; i < 4; ++i) {
            variable.variablePointersStorageBuffer = i & 1;
            variable.variablePointers = i >> 1;
            const bool valid = !variable.variablePointers || (full && variable.variablePointersStorageBuffer);
            auto status = vkCreateDevice(gpu, &di, nullptr, &dev);
            EXPECT(status == (valid ? VK_SUCCESS : VK_ERROR_FEATURE_NOT_PRESENT));
            if (status == VK_SUCCESS) destroy(dev, nullptr);
        }
    }
    di.pNext = nullptr;
    const char* relaxedExt = VK_KHR_RELAXED_BLOCK_LAYOUT_EXTENSION_NAME;
    di.enabledExtensionCount = 1;
    di.ppEnabledExtensionNames = &relaxedExt;
    if (relaxed) {
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_SUCCESS && dev);
        destroy(dev, nullptr);
    } else EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_EXTENSION_NOT_PRESENT);
    struct FeatureGuard {
        VkPhysicalDeviceMultiviewFeatures f;
        uint32_t guard;
    } fg{{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES, nullptr, 7, 7, 7}, 0xdeadbeef};
    auto& mv = fg.f;
    VkPhysicalDeviceFeatures2 fv{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &mv};
    vkGetPhysicalDeviceFeatures2KHR(gpu, &fv);
    EXPECT(fv.pNext == &mv && !mv.pNext && mv.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES);
    EXPECT(mv.multiview == multiview && !mv.multiviewGeometryShader && !mv.multiviewTessellationShader);
    EXPECT(fg.guard == 0xdeadbeef && !std::memcmp(&fv.features, &features, sizeof(features)));
    struct LimitsGuard {
        VkPhysicalDeviceMultiviewProperties p;
        uint32_t guard;
    } lg{{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_PROPERTIES}, 0xdeadbeef};
    VkPhysicalDeviceProperties2 pv{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &lg.p};
    vkGetPhysicalDeviceProperties2KHR(gpu, &pv);
    EXPECT(pv.pNext == &lg.p && !lg.p.pNext && lg.p.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_PROPERTIES);
    EXPECT(lg.guard == 0xdeadbeef);
    if (multiview) EXPECT(lg.p.maxMultiviewViewCount >= 6 && lg.p.maxMultiviewInstanceIndex >= (1u << 27) - 1);
    else EXPECT(!lg.p.maxMultiviewViewCount && !lg.p.maxMultiviewInstanceIndex);
    std::printf("Multiview %u, views %u maxInstance %u\n", mv.multiview, lg.p.maxMultiviewViewCount,
                lg.p.maxMultiviewInstanceIndex);
    di.pNext = &mv;
    di.enabledExtensionCount = 0;
    mv.multiview = VK_TRUE;
    EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_FEATURE_NOT_PRESENT);
    mv.multiview = VK_FALSE;
    EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_SUCCESS && dev);
    destroy(dev, nullptr);
    const char* viewExt = VK_KHR_MULTIVIEW_EXTENSION_NAME;
    di.enabledExtensionCount = 1;
    di.ppEnabledExtensionNames = &viewExt;
    if (multiview) {
        mv.multiview = VK_TRUE;
        for (auto* field : {&mv.multiviewGeometryShader, &mv.multiviewTessellationShader}) {
            *field = VK_TRUE;
            EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_FEATURE_NOT_PRESENT);
            *field = VK_FALSE;
        }
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_SUCCESS && dev);
        destroy(dev, nullptr);
    } else EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_EXTENSION_NOT_PRESENT);
    di.pNext = nullptr;
    const char* renderExts[]{VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME, viewExt, usageExt};
    di.ppEnabledExtensionNames = renderExts;
    EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_EXTENSION_NOT_PRESENT);
    if (pass2) {
        di.enabledExtensionCount = 2;
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_EXTENSION_NOT_PRESENT);
        renderExts[1] = usageExt;
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_EXTENSION_NOT_PRESENT);
        renderExts[1] = viewExt;
        di.enabledExtensionCount = 3;
        // Ordinary passes require no multiview feature even with the KHR dependency enabled.
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_SUCCESS && dev);
        for (auto name : passCommands) EXPECT(vkGetDeviceProcAddr(dev, name));
        for (auto name : {"vkCreateRenderPass2", "vkCmdBeginRenderPass2", "vkCmdNextSubpass2", "vkCmdEndRenderPass2"})
            EXPECT(!vkGetDeviceProcAddr(dev, name));
        auto createPass = reinterpret_cast<PFN_vkCreateRenderPass2KHR>(vkGetDeviceProcAddr(dev, passCommands[0]));
        auto destroyPass = reinterpret_cast<PFN_vkDestroyRenderPass>(vkGetDeviceProcAddr(dev, "vkDestroyRenderPass"));
        EXPECT(createPass && destroyPass);
        VkSubpassDescription2 subpass{VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2};
        VkRenderPassCreateInfo2 passInfo{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2};
        passInfo.subpassCount = 1;
        passInfo.pSubpasses = &subpass;
        VkRenderPass pass{};
        EXPECT(createPass(dev, &passInfo, nullptr, &pass) == VK_SUCCESS && pass);
        destroyPass(dev, pass, nullptr);
        subpass.viewMask = 1;
        EXPECT(createPass(dev, &passInfo, nullptr, &pass) == VK_ERROR_FEATURE_NOT_PRESENT);
        destroy(dev, nullptr);
        di.enabledExtensionCount = 1;
    }
    std::printf("Render pass 2 %u\n", unsigned(pass2));
    VkPhysicalDeviceShaderFloat16Int8Features math{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES};
    VkPhysicalDevice8BitStorageFeatures narrow{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES, &math};
    VkPhysicalDevice16BitStorageFeatures wide{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES, &narrow};
    VkPhysicalDeviceFeatures2 combined{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &wide};
    VkBool32* fields[] = {&wide.storageBuffer16BitAccess, &wide.uniformAndStorageBuffer16BitAccess,
                          &wide.storagePushConstant16, &wide.storageInputOutput16, &narrow.storageBuffer8BitAccess,
                          &narrow.uniformAndStorageBuffer8BitAccess, &narrow.storagePushConstant8,
                          &math.shaderFloat16, &math.shaderInt8};
    for (auto* field : fields) *field = ~0u;
    vkGetPhysicalDeviceFeatures2KHR(gpu, &combined);
    EXPECT(combined.pNext == &wide && wide.pNext == &narrow && narrow.pNext == &math && !math.pNext);
    EXPECT(storage16 == bool(wide.storageBuffer16BitAccess) && storage8 == bool(narrow.storageBuffer8BitAccess));
    EXPECT(arithmetic == bool(math.shaderFloat16 || math.shaderInt8));
    std::printf("Types int16=%u storage16=%u%u%u%u storage8=%u%u%u float16/int8=%u%u\n", features.shaderInt16,
                *fields[0], *fields[1], *fields[2], *fields[3], *fields[4], *fields[5], *fields[6], *fields[7], *fields[8]);
    VkBool32 advertised[9]{};
    for (unsigned i = 0; i < 9; ++i) {
        EXPECT(*fields[i] <= VK_TRUE);
        advertised[i] = *fields[i];
        *fields[i] = VK_FALSE;
    }
    std::vector<const char*> names;
    if (storage8 || storage16) names.push_back(VK_KHR_STORAGE_BUFFER_STORAGE_CLASS_EXTENSION_NAME);
    if (storage16) names.push_back(small[0]);
    if (storage8) names.push_back(small[1]);
    if (arithmetic) names.push_back(small[2]);
    di.pNext = &wide;
    for (unsigned i = 0; i < 9; ++i) {
        *fields[i] = VK_TRUE;
        di.enabledExtensionCount = 0;
        EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_FEATURE_NOT_PRESENT);
        di.ppEnabledExtensionNames = names.data();
        di.enabledExtensionCount = uint32_t(names.size());
        auto rc = vkCreateDevice(gpu, &di, nullptr, &dev);
        EXPECT(rc == (advertised[i] ? VK_SUCCESS : VK_ERROR_FEATURE_NOT_PRESENT));
        if (rc == VK_SUCCESS) destroy(dev, nullptr);
        *fields[i] = VK_FALSE;
    }
    di.pNext = nullptr;
    di.enabledExtensionCount = 1;
    EXPECT(!mutableSwap || (maintenance2 && list));
    const char* mutableName = VK_KHR_SWAPCHAIN_MUTABLE_FORMAT_EXTENSION_NAME;
    di.ppEnabledExtensionNames = &mutableName;
    EXPECT(vkCreateDevice(gpu, &di, nullptr, &dev) == VK_ERROR_EXTENSION_NOT_PRESENT);
    std::printf("Image format list %u mutable swapchain %u\n", unsigned(list), unsigned(mutableSwap));
    vkDestroyInstance(instance, nullptr);
    std::printf("ICD capabilities OK, win32 surface %d\n", int(surface));
    return 0;
}
