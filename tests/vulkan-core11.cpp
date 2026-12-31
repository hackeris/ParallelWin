// Resolve and call Vulkan 1.1 core commands through the system loader
// without requesting any KHR extension. Older devices use Vulkan 1.0.
#define WIN32_LEAN_AND_MEAN
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <vulkan/vulkan_core.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define EXPECT(test) do { if (!(test)) { std::printf("FAIL %d %s\n", __LINE__, #test); return 1; } } while (0)
#define OK(call) do { auto rc = (call); if (rc != VK_SUCCESS) { std::printf("FAIL %d %s => %d\n", __LINE__, #call, int(rc)); return 1; } } while (0)
#define LOAD(fn) auto fn = reinterpret_cast<PFN_##fn>(proc(instance, #fn)); EXPECT(fn)
#define DEVICE(fn) auto fn = reinterpret_cast<PFN_##fn>(vkGetDeviceProcAddr(device, #fn)); EXPECT(fn)

struct Entry { const char *core,*alias;bool device; };
static const Entry entries[]={
    {"vkBindBufferMemory2","vkBindBufferMemory2KHR",1},
    {"vkBindImageMemory2","vkBindImageMemory2KHR",1},
    {"vkCmdDispatchBase","vkCmdDispatchBaseKHR",1},
    {"vkCmdSetDeviceMask","vkCmdSetDeviceMaskKHR",1},
    {"vkCreateDescriptorUpdateTemplate","vkCreateDescriptorUpdateTemplateKHR",1},
    {"vkCreateSamplerYcbcrConversion","vkCreateSamplerYcbcrConversionKHR",1},
    {"vkDestroyDescriptorUpdateTemplate","vkDestroyDescriptorUpdateTemplateKHR",1},
    {"vkDestroySamplerYcbcrConversion","vkDestroySamplerYcbcrConversionKHR",1},
    {"vkEnumerateInstanceVersion","",0},
    {"vkEnumeratePhysicalDeviceGroups","vkEnumeratePhysicalDeviceGroupsKHR",0},
    {"vkGetBufferMemoryRequirements2","vkGetBufferMemoryRequirements2KHR",1},
    {"vkGetDescriptorSetLayoutSupport","vkGetDescriptorSetLayoutSupportKHR",1},
    {"vkGetDeviceGroupPeerMemoryFeatures","vkGetDeviceGroupPeerMemoryFeaturesKHR",1},
    {"vkGetDeviceQueue2","",1},
    {"vkGetImageMemoryRequirements2","vkGetImageMemoryRequirements2KHR",1},
    {"vkGetImageSparseMemoryRequirements2","vkGetImageSparseMemoryRequirements2KHR",1},
    {"vkGetPhysicalDeviceExternalBufferProperties","vkGetPhysicalDeviceExternalBufferPropertiesKHR",0},
    {"vkGetPhysicalDeviceExternalFenceProperties","vkGetPhysicalDeviceExternalFencePropertiesKHR",0},
    {"vkGetPhysicalDeviceExternalSemaphoreProperties","vkGetPhysicalDeviceExternalSemaphorePropertiesKHR",0},
    {"vkGetPhysicalDeviceFeatures2","vkGetPhysicalDeviceFeatures2KHR",0},
    {"vkGetPhysicalDeviceFormatProperties2","vkGetPhysicalDeviceFormatProperties2KHR",0},
    {"vkGetPhysicalDeviceImageFormatProperties2","vkGetPhysicalDeviceImageFormatProperties2KHR",0},
    {"vkGetPhysicalDeviceMemoryProperties2","vkGetPhysicalDeviceMemoryProperties2KHR",0},
    {"vkGetPhysicalDeviceProperties2","vkGetPhysicalDeviceProperties2KHR",0},
    {"vkGetPhysicalDeviceQueueFamilyProperties2","vkGetPhysicalDeviceQueueFamilyProperties2KHR",0},
    {"vkGetPhysicalDeviceSparseImageFormatProperties2","vkGetPhysicalDeviceSparseImageFormatProperties2KHR",0},
    {"vkTrimCommandPool","vkTrimCommandPoolKHR",1},
    {"vkUpdateDescriptorSetWithTemplate","vkUpdateDescriptorSetWithTemplateKHR",1},
};
int main() {
#ifdef _WIN32
    const auto dll = LoadLibraryW(L"vulkan-1.dll");
    EXPECT(dll);
#else
    const char* manifest = std::getenv("PNT_TEST_MANIFEST");
    EXPECT(manifest && *manifest && !setenv("VK_DRIVER_FILES", manifest, 1));
    HMODULE dll = RTLD_DEFAULT;
#endif
    const auto proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(dll, "vkGetInstanceProcAddr"));
    EXPECT(proc);
    uint32_t version=VK_API_VERSION_1_0;
    auto enumerate=reinterpret_cast<PFN_vkEnumerateInstanceVersion>(proc(nullptr,"vkEnumerateInstanceVersion"));
    if(enumerate) OK(enumerate(&version));
    if(version<VK_API_VERSION_1_1){
        std::puts("Core 1.1 OK (loader limited to 1.0)");
        return 0;
    }
    VkInstance instance{};
    LOAD(vkCreateInstance);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion=VK_API_VERSION_1_1;
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo=&app;
    OK(vkCreateInstance(&ci,nullptr,&instance));
    LOAD(vkDestroyInstance);
    LOAD(vkGetDeviceProcAddr);
    LOAD(vkEnumeratePhysicalDevices);
    LOAD(vkEnumeratePhysicalDeviceGroups);
    LOAD(vkGetPhysicalDeviceProperties);
    LOAD(vkGetPhysicalDeviceFeatures);
    LOAD(vkCreateDevice);
    uint32_t count=1;
    VkPhysicalDevice pd{};
    const auto enumeration=vkEnumeratePhysicalDevices(instance,&count,&pd);
    EXPECT((enumeration==VK_SUCCESS||enumeration==VK_INCOMPLETE) && count==1 && pd);
    VkPhysicalDeviceProperties base{};
    vkGetPhysicalDeviceProperties(pd,&base);
    EXPECT(base.apiVersion==VK_API_VERSION_1_0 || base.apiVersion==VK_API_VERSION_1_1);
    VkPhysicalDeviceGroupProperties group{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES};
    const auto groupResult=vkEnumeratePhysicalDeviceGroups(instance,&count,&group);
    EXPECT((groupResult==VK_SUCCESS||groupResult==VK_INCOMPLETE) && count==1 && group.physicalDeviceCount==1);
    EXPECT(group.physicalDevices[0]==pd && !group.subsetAllocation);
    float priority=1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount=1;
    qi.pQueuePriorities=&priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount=1;
    di.pQueueCreateInfos=&qi;
    VkDevice device{};
    if(base.apiVersion<VK_API_VERSION_1_1) {
        OK(vkCreateDevice(pd,&di,nullptr,&device));
        DEVICE(vkGetDeviceQueue);
        DEVICE(vkDestroyDevice);
        DEVICE(vkQueueWaitIdle);
        VkQueue queue{};
        vkGetDeviceQueue(device,0,0,&queue);
        EXPECT(queue);
        OK(vkQueueWaitIdle(queue));
        vkDestroyDevice(device,nullptr);
        vkDestroyInstance(instance,nullptr);
        std::puts("Core 1.1 OK (device limited to 1.0)");
        return 0;
    }
    LOAD(vkGetPhysicalDeviceProperties2);
    LOAD(vkGetPhysicalDeviceFeatures2);
    LOAD(vkGetPhysicalDeviceFormatProperties2);
    LOAD(vkGetPhysicalDeviceImageFormatProperties2);
    LOAD(vkGetPhysicalDeviceMemoryProperties2);
    LOAD(vkGetPhysicalDeviceQueueFamilyProperties2);
    VkPhysicalDeviceIDProperties ids{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceSubgroupProperties sg{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES,&ids};
    VkPhysicalDeviceMultiviewProperties mv{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_PROPERTIES,&sg};
    VkPhysicalDevicePointClippingProperties clip{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_POINT_CLIPPING_PROPERTIES,&mv};
    VkPhysicalDeviceProtectedMemoryProperties prot{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_PROPERTIES,&clip};
    VkPhysicalDeviceMaintenance3Properties slots{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES,&prot};
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&slots};
    prot.protectedNoFault=~0u;
    ids.deviceLUIDValid=~0u;
    clip.pointClippingBehavior=VK_POINT_CLIPPING_BEHAVIOR_MAX_ENUM;
    vkGetPhysicalDeviceProperties2(pd,&props);
    EXPECT(props.properties.apiVersion==base.apiVersion && props.properties.deviceID==base.deviceID);
    const uint8_t zero[VK_UUID_SIZE]{};
    EXPECT(!ids.deviceLUIDValid && std::memcmp(ids.deviceUUID,zero,sizeof(zero)) && std::memcmp(ids.driverUUID,zero,sizeof(zero)));
    EXPECT(!prot.protectedNoFault && slots.maxMemoryAllocationSize>=(1ull<<30) && slots.maxPerSetDescriptors>=1024);
    EXPECT(sg.subgroupSize>=1 && sg.subgroupSize<=128 && !(sg.subgroupSize&(sg.subgroupSize-1)));
    EXPECT((sg.supportedStages&VK_SHADER_STAGE_COMPUTE_BIT) && (sg.supportedOperations&VK_SUBGROUP_FEATURE_BASIC_BIT));
    EXPECT(mv.maxMultiviewViewCount>=6 && mv.maxMultiviewInstanceIndex>=(1u<<27)-1);
    EXPECT(clip.pointClippingBehavior==VK_POINT_CLIPPING_BEHAVIOR_ALL_CLIP_PLANES ||
           clip.pointClippingBehavior==VK_POINT_CLIPPING_BEHAVIOR_USER_CLIP_PLANES_ONLY);
    VkPhysicalDeviceSamplerYcbcrConversionFeatures yuv{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES};
    VkPhysicalDeviceProtectedMemoryFeatures secure{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES,&yuv};
    VkPhysicalDeviceVariablePointersFeatures ptr{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VARIABLE_POINTERS_FEATURES,&secure};
    VkPhysicalDevice16BitStorageFeatures types{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES,&ptr};
    VkPhysicalDeviceMultiviewFeatures views{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES,&types};
    VkPhysicalDeviceShaderDrawParametersFeatures draw{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES,&views};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,&draw};
    yuv.samplerYcbcrConversion=secure.protectedMemory=draw.shaderDrawParameters=~0u;
    vkGetPhysicalDeviceFeatures2(pd,&features);
    VkPhysicalDeviceFeatures basic{};
    vkGetPhysicalDeviceFeatures(pd,&basic);
    EXPECT(!std::memcmp(&features.features,&basic,sizeof(basic)));
    EXPECT(!secure.protectedMemory && !yuv.samplerYcbcrConversion && draw.shaderDrawParameters<=VK_TRUE);
    EXPECT(views.multiview && !views.multiviewGeometryShader && !views.multiviewTessellationShader);
    EXPECT(ptr.variablePointers<=ptr.variablePointersStorageBuffer);
    VkPhysicalDeviceMemoryProperties2 memory{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
    vkGetPhysicalDeviceMemoryProperties2(pd,&memory);
    EXPECT(memory.memoryProperties.memoryTypeCount);
    VkQueueFamilyProperties2 queueCaps{VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2};
    vkGetPhysicalDeviceQueueFamilyProperties2(pd,&count,&queueCaps);
    EXPECT(count==1 && queueCaps.queueFamilyProperties.queueCount==1);
    VkFormatProperties2 format{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2};
    vkGetPhysicalDeviceFormatProperties2(pd,VK_FORMAT_R8G8B8A8_UNORM,&format);
    EXPECT(format.formatProperties.optimalTilingFeatures&VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
    VkPhysicalDeviceImageFormatInfo2 image{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
    image.type=VK_IMAGE_TYPE_2D;
    image.format=VK_FORMAT_R8G8B8A8_UNORM;
    image.usage=VK_IMAGE_USAGE_SAMPLED_BIT;
    VkSamplerYcbcrConversionImageFormatProperties planes{VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_IMAGE_FORMAT_PROPERTIES};
    VkImageFormatProperties2 supported{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,&planes};
    OK(vkGetPhysicalDeviceImageFormatProperties2(pd,&image,&supported));
    EXPECT(planes.combinedImageSamplerDescriptorCount==1 && supported.imageFormatProperties.maxArrayLayers>=256);

    VkDeviceGroupDeviceCreateInfo selected{VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO,&features};
    selected.physicalDeviceCount=1;
    selected.pPhysicalDevices=&pd;
    di.pNext=&selected;
    OK(vkCreateDevice(pd,&di,nullptr,&device));
    unsigned core=0,deviceCore=0;
    for(const auto& e:entries) {
        const auto* name=e.core;
        const auto pointer=proc(std::strcmp(name,"vkEnumerateInstanceVersion")?instance:nullptr,name);
        if(!pointer) std::printf("No GIPA %s\n",name);
        EXPECT(pointer);
        ++core;
        if(e.device) {
            const auto fn=vkGetDeviceProcAddr(device,name);
            if(!fn) std::printf("No GDPA %s\n",name);
            EXPECT(fn);
            ++deviceCore;
            if(*e.alias) {
                const auto alias=vkGetDeviceProcAddr(device,e.alias);
                if(alias) std::printf("Unrequested alias %s\n",e.alias);
                EXPECT(!alias);
            }
        }
    }
    EXPECT(core==28 && deviceCore==16);
    DEVICE(vkGetDeviceQueue);
    DEVICE(vkGetDeviceQueue2);
    DEVICE(vkGetDescriptorSetLayoutSupport);
    DEVICE(vkDestroySamplerYcbcrConversion);
    DEVICE(vkQueueSubmit);
    DEVICE(vkQueueWaitIdle);
    DEVICE(vkDestroyDevice);
    VkQueue q{},q2{};
    vkGetDeviceQueue(device,0,0,&q);
    VkDeviceQueueInfo2 request{VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2};
    vkGetDeviceQueue2(device,&request,&q2);
    EXPECT(q && q2==q);
    VkDescriptorSetLayoutCreateInfo layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    VkDescriptorSetLayoutSupport support{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT};
    vkGetDescriptorSetLayoutSupport(device,&layout,&support);
    EXPECT(support.supported);
    vkDestroySamplerYcbcrConversion(device,VK_NULL_HANDLE,nullptr);
    VkDeviceGroupSubmitInfo groupSubmit{VK_STRUCTURE_TYPE_DEVICE_GROUP_SUBMIT_INFO};
    VkProtectedSubmitInfo protectedSubmit{VK_STRUCTURE_TYPE_PROTECTED_SUBMIT_INFO};
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO,&protectedSubmit};
    OK(vkQueueSubmit(q2,1,&submit,VK_NULL_HANDLE));
    protectedSubmit.pNext=&groupSubmit;
    OK(vkQueueSubmit(q2,1,&submit,VK_NULL_HANDLE));
    protectedSubmit.pNext=nullptr;
    groupSubmit.pNext=&protectedSubmit;
    submit.pNext=&groupSubmit;
    OK(vkQueueSubmit(q,1,&submit,VK_NULL_HANDLE));
    OK(vkQueueWaitIdle(q2));
    vkDestroyDevice(device,nullptr);
    vkDestroyInstance(instance,nullptr);
    std::printf("Core 1.1 OK GIPA %u GDPA %u, group queue, single plane, subgroup %u stages %x ops %x, draw %u\n",
        core,deviceCore,sg.subgroupSize,sg.supportedStages,sg.supportedOperations,draw.shaderDrawParameters);
    return 0;
}
