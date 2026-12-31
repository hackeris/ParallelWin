#define WIN32_LEAN_AND_MEAN
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <vulkan/vulkan_core.h>
#include <cstdio>
#include <cstring>
#include <array>
#include <iterator>
#include <vector>

#define EXPECT(test) do { if (!(test)) { std::printf("FAIL %d %s\n", __LINE__, #test); return 1; } } while (0)
#define OK(call) do { auto ec = (call); if (ec != VK_SUCCESS) { std::printf("FAIL %d %s => %d\n", __LINE__, #call, int(ec)); return 1; } } while (0)
#define LOAD(fn) auto fn = reinterpret_cast<PFN_##fn>(proc(instance, #fn)); EXPECT(fn)
#define DEVICE(fn) auto fn = reinterpret_cast<PFN_##fn>(vkGetDeviceProcAddr(device, #fn)); EXPECT(fn)
template<class T>struct Checked {
    uint8_t prefix[16];
    T value;
    uint8_t suffix[16];
    Checked() { std::memset(this,0xa5,sizeof(*this)); }
    bool intact() const {
        for(auto b:prefix)if(b!=0xa5)return false;
        for(auto b:suffix)if(b!=0xa5)return false;
        return true;
    }
};

static int test(PFN_vkGetInstanceProcAddr proc,const char* path,bool extension,bool direct) {
    EXPECT(proc);
    VkInstance instance{};
    LOAD(vkCreateInstance);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion=extension?VK_API_VERSION_1_0:VK_API_VERSION_1_2;
    const char* exts[]={VK_KHR_SURFACE_EXTENSION_NAME,"VK_KHR_win32_surface",
                        VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME};
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo=&app;ci.enabledExtensionCount=extension?3:2;ci.ppEnabledExtensionNames=exts;
    OK(vkCreateInstance(&ci,nullptr,&instance));
    LOAD(vkDestroyInstance);LOAD(vkCreateDevice);LOAD(vkEnumeratePhysicalDevices);LOAD(vkGetDeviceProcAddr);
    LOAD(vkGetPhysicalDeviceProperties);LOAD(vkGetPhysicalDeviceFeatures);
    VkPhysicalDevice pd{};
    uint32_t n=1;
    auto status=vkEnumeratePhysicalDevices(instance,&n,&pd);
    EXPECT(n==1&&pd&&(status==VK_SUCCESS||status==VK_INCOMPLETE));
    VkPhysicalDeviceFeatures core{};
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceFeatures(pd,&core);
    vkGetPhysicalDeviceProperties(pd,&props);
    EXPECT((props.apiVersion==VK_API_VERSION_1_0 || props.apiVersion==VK_API_VERSION_1_1));
    LOAD(vkEnumerateDeviceExtensionProperties);
    OK(vkEnumerateDeviceExtensionProperties(pd,nullptr,&n,nullptr));
    std::vector<VkExtensionProperties> advertised(n);
    OK(vkEnumerateDeviceExtensionProperties(pd,nullptr,&n,advertised.data()));
    bool hasDraw=false;
    for(const auto& e:advertised)
        if(!std::strcmp(e.extensionName,VK_KHR_SHADER_DRAW_PARAMETERS_EXTENSION_NAME)) hasDraw=true;
    Checked<VkPhysicalDeviceDescriptorIndexingFeatures> indexing;
    Checked<VkPhysicalDeviceShaderDrawParametersFeatures> draw;
    draw.value={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES};
    Checked<VkPhysicalDeviceShaderFloat16Int8Features> arithmetic;
    arithmetic.value={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES,&draw.value};
    Checked<VkPhysicalDevice16BitStorageFeatures> storage;
    storage.value={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES,&arithmetic.value};
    indexing.value={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES,&storage.value};
    Checked<VkPhysicalDeviceFeatures2> f;
    f.value={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,&indexing.value};
    if(extension) {
        LOAD(vkGetPhysicalDeviceFeatures2KHR);LOAD(vkGetPhysicalDeviceProperties2KHR);
        LOAD(vkGetPhysicalDeviceFormatProperties2KHR);LOAD(vkGetPhysicalDeviceImageFormatProperties2KHR);
        LOAD(vkGetPhysicalDeviceQueueFamilyProperties2KHR);LOAD(vkGetPhysicalDeviceMemoryProperties2KHR);
        LOAD(vkGetPhysicalDeviceSparseImageFormatProperties2KHR);
        indexing.value.shaderSampledImageArrayNonUniformIndexing=VK_TRUE;
        indexing.value.descriptorBindingPartiallyBound=VK_TRUE;
        indexing.value.runtimeDescriptorArray=VK_TRUE;
        storage.value.storageBuffer16BitAccess=storage.value.storageInputOutput16=VK_TRUE;
        arithmetic.value.shaderFloat16=arithmetic.value.shaderInt8=VK_TRUE;
        draw.value.shaderDrawParameters=!hasDraw;
        vkGetPhysicalDeviceFeatures2KHR(pd,&f.value);
        EXPECT(f.intact()&&indexing.intact()&&draw.intact());
        EXPECT(f.value.sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2&&f.value.pNext==&indexing.value);
        EXPECT(indexing.value.pNext==&storage.value && storage.intact() && arithmetic.intact());
        EXPECT(storage.value.pNext==&arithmetic.value && arithmetic.value.pNext==&draw.value && !draw.value.pNext);
        auto available=[&](const char* name) {
            for(const auto& e:advertised)if(!std::strcmp(e.extensionName,name))return true;
            return false;
        };
        EXPECT(bool(storage.value.storageBuffer16BitAccess)==available(VK_KHR_16BIT_STORAGE_EXTENSION_NAME));
        EXPECT(bool(arithmetic.value.shaderFloat16 || arithmetic.value.shaderInt8)==
               available(VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME));
        // The next device opts out of both extensions, while still passing
        // their disabled records in a longer application feature chain.
        arithmetic.value={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES,&draw.value};
        storage.value={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES,&arithmetic.value};
        EXPECT(!std::memcmp(&f.value.features,&core,sizeof(core)));
        EXPECT(!indexing.value.shaderSampledImageArrayNonUniformIndexing&&!indexing.value.descriptorBindingPartiallyBound&&
               !indexing.value.runtimeDescriptorArray&&draw.value.shaderDrawParameters==hasDraw);
        Checked<VkPhysicalDeviceProperties2> details;
        details.value={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        vkGetPhysicalDeviceProperties2KHR(pd,&details.value);
        EXPECT(details.intact()&&details.value.sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2);
        EXPECT(details.value.properties.apiVersion==props.apiVersion&&details.value.properties.deviceID==props.deviceID);
        EXPECT(details.value.properties.limits.maxDrawIndirectCount==props.limits.maxDrawIndirectCount);
        EXPECT(details.value.properties.limits.maxColorAttachments==props.limits.maxColorAttachments);
        Checked<VkPhysicalDeviceMemoryProperties2> memory;
        memory.value={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
        vkGetPhysicalDeviceMemoryProperties2KHR(pd,&memory.value);
        EXPECT(memory.intact()&&memory.value.memoryProperties.memoryTypeCount>0);
        Checked<VkFormatProperties2> fmt;
        fmt.value={VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2};
        vkGetPhysicalDeviceFormatProperties2KHR(pd,VK_FORMAT_R8G8B8A8_UNORM,&fmt.value);
        EXPECT(fmt.intact()&&(fmt.value.formatProperties.optimalTilingFeatures&VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT));
        Checked<VkQueueFamilyProperties2> family;
        family.value={VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2};
        n=0;vkGetPhysicalDeviceQueueFamilyProperties2KHR(pd,&n,nullptr);
        EXPECT(n==1);
        vkGetPhysicalDeviceQueueFamilyProperties2KHR(pd,&n,&family.value);
        EXPECT(family.intact()&&n==1&&family.value.sType==VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2);
        EXPECT(family.value.queueFamilyProperties.queueFlags&VK_QUEUE_GRAPHICS_BIT);
        Checked<VkImageFormatProperties2> image;
        image.value={VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
        VkPhysicalDeviceImageFormatInfo2 imageInfo{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
        imageInfo.format=VK_FORMAT_R8G8B8A8_UNORM;imageInfo.type=VK_IMAGE_TYPE_2D;
        imageInfo.usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        OK(vkGetPhysicalDeviceImageFormatProperties2KHR(pd,&imageInfo,&image.value));
        EXPECT(image.intact()&&image.value.imageFormatProperties.maxExtent.width>=64);
        VkPhysicalDeviceSparseImageFormatInfo2 sparse{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SPARSE_IMAGE_FORMAT_INFO_2};
        sparse.format=imageInfo.format;sparse.type=imageInfo.type;
        sparse.samples=VK_SAMPLE_COUNT_1_BIT;sparse.usage=imageInfo.usage;
        Checked<VkSparseImageFormatProperties2> sparseOut;
        sparseOut.value={VK_STRUCTURE_TYPE_SPARSE_IMAGE_FORMAT_PROPERTIES_2};
        n=1;vkGetPhysicalDeviceSparseImageFormatProperties2KHR(pd,&sparse,&n,&sparseOut.value);
        EXPECT(!n&&sparseOut.intact()&&sparseOut.value.sType==VK_STRUCTURE_TYPE_SPARSE_IMAGE_FORMAT_PROPERTIES_2);
    }
    const float priority=1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount=1;qi.pQueuePriorities=&priority;
    const char* enabledExts[]={VK_KHR_SWAPCHAIN_EXTENSION_NAME,VK_KHR_SHADER_DRAW_PARAMETERS_EXTENSION_NAME};
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount=1;di.pQueueCreateInfos=&qi;di.enabledExtensionCount=1;di.ppEnabledExtensionNames=enabledExts;
    VkPhysicalDeviceFeatures enabled{};
    enabled.samplerAnisotropy=core.samplerAnisotropy;
    enabled.multiDrawIndirect=enabled.drawIndirectFirstInstance=core.multiDrawIndirect&&core.drawIndirectFirstInstance;
    di.pEnabledFeatures=&enabled;di.pNext=&indexing.value;
    VkDevice device{};
    if(direct) {
        indexing.value.runtimeDescriptorArray=VK_TRUE;
        EXPECT(vkCreateDevice(pd,&di,nullptr,&device)==VK_ERROR_FEATURE_NOT_PRESENT&&!device);
        indexing.value.runtimeDescriptorArray=VK_FALSE;
        draw.value.shaderDrawParameters=VK_TRUE;
        EXPECT(vkCreateDevice(pd,&di,nullptr,&device)==VK_ERROR_FEATURE_NOT_PRESENT&&!device);
        draw.value.shaderDrawParameters=VK_FALSE;
        // A true bit requires explicit enablement of its extension.
        for(auto* bit:{&arithmetic.value.shaderFloat16,&arithmetic.value.shaderInt8,
                       &storage.value.storageBuffer16BitAccess,&storage.value.uniformAndStorageBuffer16BitAccess,
                       &storage.value.storagePushConstant16,&storage.value.storageInputOutput16}) {
            *bit=VK_TRUE;
            EXPECT(vkCreateDevice(pd,&di,nullptr,&device)==VK_ERROR_FEATURE_NOT_PRESENT&&!device);
            *bit=VK_FALSE;
        }
    }
    di.enabledExtensionCount=hasDraw?2:1;
    draw.value.shaderDrawParameters=hasDraw&&extension;
    for(unsigned pass=0;pass<(extension?2u:1u);++pass) {
        if(pass) {
            f.value.features=enabled;
            di.pEnabledFeatures=nullptr;
            di.pNext=&f.value;
        }
        OK(vkCreateDevice(pd,&di,nullptr,&device));
        DEVICE(vkGetDeviceQueue);DEVICE(vkDestroyDevice);
        VkQueue queue{};
        vkGetDeviceQueue(device,0,0,&queue);
        EXPECT(queue);
        vkDestroyDevice(device,nullptr);
    }
    vkDestroyInstance(instance,nullptr);
    std::printf("Properties %s Vulkan 1.%u request, %u queries, draw parameters %d, %u device paths OK\n",
                path,extension?0:2,extension?7:0,int(hasDraw),extension?2:1);
    return 0;
}

int main() {
    std::setbuf(stdout,nullptr);
    auto loader=LoadLibraryW(L"vulkan-1.dll");
#ifdef __x86_64__
    auto icd=LoadLibraryW(L"pntvk64.dll");
#else
    auto icd=LoadLibraryW(L"pntvk.dll");
#endif
    EXPECT(loader&&icd);
    auto proc=reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(loader,"vkGetInstanceProcAddr"));
    auto direct=reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(icd,"vk_icdGetInstanceProcAddr"));
    EXPECT(proc&&direct);
    EXPECT(!test(direct,"direct",true,true));
    EXPECT(!test(proc,"loader",true,false));
    auto version=reinterpret_cast<PFN_vkEnumerateInstanceVersion>(proc(nullptr,"vkEnumerateInstanceVersion"));
    uint32_t api=0;
    if(version&&version(&api)==VK_SUCCESS&&api>=VK_API_VERSION_1_2)
        EXPECT(!test(proc,"loader",false,false));
    return 0;
}
