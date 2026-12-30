// Compare instance and device layout queries through the Windows Vulkan loader.
// Cover ordinary resources and the optional cube-array shadow layout.
#define WIN32_LEAN_AND_MEAN
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <vulkan/vulkan_core.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <algorithm>

#define EXPECT(test) do { if (!(test)) { std::printf("FAIL %d %s\n", __LINE__, #test); return 1; } } while (0)
#define OK(call) do { auto ec = (call); if (ec != VK_SUCCESS) { std::printf("FAIL %d %s => %d\n", __LINE__, #call, int(ec)); return 1; } } while (0)
#define LOAD(fn) auto fn = reinterpret_cast<PFN_##fn>(proc(instance, #fn)); EXPECT(fn)
#define DEVICE(fn) auto fn = reinterpret_cast<PFN_##fn>(vkGetDeviceProcAddr(device, #fn)); EXPECT(fn)

int main() {
    std::setbuf(stdout,nullptr);
#ifdef _WIN32
    const auto dll=LoadLibraryW(L"vulkan-1.dll");
    EXPECT(dll);
#else
    EXPECT(!setenv("VK_DRIVER_FILES", std::getenv("PNT_TEST_MANIFEST"), 1));
    HMODULE dll=RTLD_DEFAULT;
#endif
    const auto proc=reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(dll,"vkGetInstanceProcAddr"));
    EXPECT(proc);
    VkInstance instance{};
    LOAD(vkCreateInstance);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion=VK_API_VERSION_1_0;
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo=&app;
    const char* properties2=VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
    ci.enabledExtensionCount=1;ci.ppEnabledExtensionNames=&properties2;
    OK(vkCreateInstance(&ci,nullptr,&instance));
    LOAD(vkGetDeviceProcAddr);LOAD(vkCreateDevice);LOAD(vkDestroyInstance);LOAD(vkEnumeratePhysicalDevices);
    LOAD(vkGetPhysicalDeviceFeatures);
    LOAD(vkGetPhysicalDeviceProperties);
    uint32_t n=1;
    VkPhysicalDevice pd{};
    auto rc=vkEnumeratePhysicalDevices(instance,&n,&pd);
    EXPECT((rc==VK_INCOMPLETE||rc==VK_SUCCESS)&&n==1&&pd);
    VkPhysicalDeviceProperties gpu{};
    vkGetPhysicalDeviceProperties(pd,&gpu);
    LOAD(vkGetPhysicalDeviceProperties2KHR);LOAD(vkEnumerateDeviceExtensionProperties);
    const char* ext=VK_KHR_MAINTENANCE_3_EXTENSION_NAME;
    OK(vkEnumerateDeviceExtensionProperties(pd,nullptr,&n,nullptr));
    std::vector<VkExtensionProperties> extensions(n);
    OK(vkEnumerateDeviceExtensionProperties(pd,nullptr,&n,extensions.data()));
    auto has=[&](const char* name) {
        for(const auto& e:extensions) if(!std::strcmp(e.extensionName,name)) return true;
        return false;
    };
    if (!has(ext)) {
        std::printf("Maintenance3 unavailable on %s\n",gpu.deviceName);
        vkDestroyInstance(instance,nullptr);
        return 0;
    }
    struct Guard {
        uint64_t before=1234;
        VkPhysicalDeviceMaintenance3Properties value{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES};
        uint64_t after=4567;
    } limits;
    VkPhysicalDevicePointClippingProperties clip{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_POINT_CLIPPING_PROPERTIES};
    if(has(VK_KHR_MAINTENANCE_2_EXTENSION_NAME)) limits.value.pNext=&clip;
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    props.pNext=&limits.value;
    vkGetPhysicalDeviceProperties2KHR(pd,&props);
    EXPECT(props.pNext==&limits.value && props.properties.vendorID==gpu.vendorID);
    EXPECT(limits.before==1234 && limits.after==4567);
    EXPECT(limits.value.sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES);
    EXPECT(limits.value.pNext==(has(VK_KHR_MAINTENANCE_2_EXTENSION_NAME)?&clip:nullptr));
    const auto slots=limits.value.maxPerSetDescriptors;
    const auto bytes=limits.value.maxMemoryAllocationSize;
    std::printf("Maintenance3 GPU %s guaranteed %u allocation %llu\n",
                gpu.deviceName,slots,static_cast<unsigned long long>(bytes));
    EXPECT(slots>=1024 && slots<=2048 && bytes>=(1ull<<30) && bytes<=(4ull<<30));
    LOAD(vkGetDescriptorSetLayoutSupportKHR);
    VkPhysicalDeviceFeatures features{};
    vkGetPhysicalDeviceFeatures(pd,&features);
    for (uint32_t mode=0;mode<=features.imageCubeArray;++mode) {
        VkPhysicalDeviceFeatures use{};
        use.imageCubeArray=mode;
        const float priority=1;
        VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        qi.queueCount=1;qi.pQueuePriorities=&priority;
        VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        di.queueCreateInfoCount=1;di.pQueueCreateInfos=&qi;di.pEnabledFeatures=&use;
        di.enabledExtensionCount=1;di.ppEnabledExtensionNames=&ext;
        VkDevice device{};
        OK(vkCreateDevice(pd,&di,nullptr,&device));
        DEVICE(vkDestroyDevice);DEVICE(vkCreateSampler);DEVICE(vkDestroySampler);
        DEVICE(vkCreateDescriptorSetLayout);DEVICE(vkDestroyDescriptorSetLayout);
        const auto query=reinterpret_cast<PFN_vkGetDescriptorSetLayoutSupportKHR>(
            vkGetDeviceProcAddr(device,"vkGetDescriptorSetLayoutSupportKHR"));
        EXPECT(query);
        VkSamplerCreateInfo samplerInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        VkSampler sampler{};
        OK(vkCreateSampler(device,&samplerInfo,nullptr,&sampler));
        struct Support {
            uint64_t before=6789;
            VkDescriptorSetLayoutSupport result{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT};
            uint64_t after=9876;
        };
        uint32_t tests=0;
        // Compare instance and device lookups, then actually create every
        // accepted layout. No pipeline is created, so per-stage resource
        // limits must not be applied by the support query.
        auto check=[&](const std::vector<VkDescriptorSetLayoutBinding>& bindings,int expected) {
            VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            ci.bindingCount=uint32_t(bindings.size());ci.pBindings=bindings.data();
            Support a,b;
            a.result.supported=b.result.supported=~0u;
            query(device,&ci,&a.result);
            vkGetDescriptorSetLayoutSupportKHR(device,&ci,&b.result);
            const auto value=a.result.supported;
            if(a.before!=6789 || b.before!=6789 || a.after!=9876 || b.after!=9876 ||
               a.result.pNext || b.result.pNext || a.result.sType!=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT ||
               a.result.sType!=b.result.sType || value>1 || b.result.supported!=value ||
               (expected>=0 && value!=uint32_t(expected))) {
                std::printf("Layout %u supported %u/%u expected %d\n",tests,value,b.result.supported,expected);
                return false;
            }
            if(value) {
                VkDescriptorSetLayout layout{};
                const auto result=vkCreateDescriptorSetLayout(device,&ci,nullptr,&layout);
                if(result!=VK_SUCCESS || !layout) {
                    std::printf("Layout %u create failed %d\n",tests,int(result));
                    return false;
                }
                vkDestroyDescriptorSetLayout(device,layout,nullptr);
            }
            ++tests;
            return true;
        };
        EXPECT(check({},1));
        const auto type=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        const auto frag=VK_SHADER_STAGE_FRAGMENT_BIT;
        EXPECT(check({{7,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC,1,VK_SHADER_STAGE_VERTEX_BIT,nullptr},
                      {2,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,frag,&sampler},
                      {4,type,3,frag,nullptr}},1));
        EXPECT(check({{0,type,slots,frag,nullptr}},1));
        EXPECT(check({{1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,slots,frag,nullptr}},1));
        EXPECT(check({{1,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,2049,frag,nullptr}},0));
        EXPECT(check({{3,type,2048,frag,nullptr}},slots==2048?1:-1));
        // An explicit zero-count binding is a reserved hole. Neither it nor
        // the handles of immutable samplers may overflow the control packet.
        std::vector<VkDescriptorSetLayoutBinding> bindings(4097);
        for(uint32_t i=0;i<bindings.size();++i) {
            const bool used=(i&1) && i/2<slots;
            bindings[i]={i,VK_DESCRIPTOR_TYPE_SAMPLER,used?1u:0u,frag,used?&sampler:nullptr};
        }
        EXPECT(check(bindings,1));
        std::printf("Maintenance3 cube %u layouts %u OK\n",mode,tests);
        vkDestroySampler(device,sampler,nullptr);
        vkDestroyDevice(device,nullptr);
    }
    vkDestroyInstance(instance,nullptr);
    std::printf("Maintenance3 descriptor limits and layout queries OK\n");
    return 0;
}
