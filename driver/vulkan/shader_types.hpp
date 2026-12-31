// Core promotions on the native driver back individual Vulkan 1.0 KHR
// extensions. A capability of one storage class implies nothing about
// arithmetic, push constants, or stage inputs and outputs.
struct NativeShaderTypes {
    VkPhysicalDeviceVariablePointersFeatures variable{};
    VkPhysicalDevice16BitStorageFeatures wide{};
    VkPhysicalDevice8BitStorageFeatures narrow{};
    VkPhysicalDeviceShaderFloat16Int8Features math{};

    NativeShaderTypes() {
        variable.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VARIABLE_POINTERS_FEATURES;
        wide.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES;
        narrow.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES;
        math.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES;
    }

    void query(VkPhysicalDeviceShaderDrawParametersFeatures& head, u32 api) {
        head.pNext = &variable;
        variable.pNext = &wide;
        if (api >= VK_API_VERSION_1_2) {
            wide.pNext = &narrow;
            narrow.pNext = &math;
        }
    }

    u32 collect(u32& extensions) const {
        using namespace shader_types;
        u32 flags = 0;
        if (variable.variablePointersStorageBuffer) {
            extensions |= kVariablePointers;
            flags |= storage_pointer;
            if (variable.variablePointers) flags |= variable_pointer;
        }
        // Both KHR storage extensions require their base buffer access.
        if (wide.storageBuffer16BitAccess) {
            extensions |= kStorage16;
            flags |= buffer16;
            if (wide.uniformAndStorageBuffer16BitAccess) flags |= uniform16;
            if (wide.storagePushConstant16) flags |= push16;
            if (wide.storageInputOutput16) flags |= io16;
        }
        if (narrow.storageBuffer8BitAccess) {
            extensions |= kStorage8;
            flags |= buffer8;
            if (narrow.uniformAndStorageBuffer8BitAccess) flags |= uniform8;
            if (narrow.storagePushConstant8) flags |= push8;
        }
        if (math.shaderFloat16) flags |= float16;
        if (math.shaderInt8) flags |= int8;
        if (flags & arithmetic) extensions |= kFloat16Int8;
        return flags;
    }

    void enable(u32 flags, VkDeviceCreateInfo& info) {
        using namespace shader_types;
        auto prepend = [&](auto& record) {
            record.pNext = const_cast<void*>(info.pNext);
            info.pNext = &record;
        };
        if (flags & pointers) {
            variable.variablePointersStorageBuffer = (flags & storage_pointer) != 0;
            variable.variablePointers = (flags & variable_pointer) != 0;
            prepend(variable);
        }
        if (flags & storage16) {
            wide.storageBuffer16BitAccess = (flags & buffer16) != 0;
            wide.uniformAndStorageBuffer16BitAccess = (flags & uniform16) != 0;
            wide.storagePushConstant16 = (flags & push16) != 0;
            wide.storageInputOutput16 = (flags & io16) != 0;
            prepend(wide);
        }
        if (flags & storage8) {
            narrow.storageBuffer8BitAccess = (flags & buffer8) != 0;
            narrow.uniformAndStorageBuffer8BitAccess = (flags & uniform8) != 0;
            narrow.storagePushConstant8 = (flags & push8) != 0;
            prepend(narrow);
        }
        if (flags & arithmetic) {
            math.shaderFloat16 = (flags & float16) != 0;
            math.shaderInt8 = (flags & int8) != 0;
            prepend(math);
        }
    }
};

// Restrict the host's SPIR-V 1.3 operations to stages the bridge can
// execute. Do not infer support from API version or from another GPU.
inline SubgroupLimits subgroup_limits(const VkPhysicalDeviceSubgroupProperties& host, bool compute) {
    constexpr u32 core_ops = VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_VOTE_BIT |
        VK_SUBGROUP_FEATURE_ARITHMETIC_BIT | VK_SUBGROUP_FEATURE_BALLOT_BIT |
        VK_SUBGROUP_FEATURE_SHUFFLE_BIT | VK_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT |
        VK_SUBGROUP_FEATURE_CLUSTERED_BIT | VK_SUBGROUP_FEATURE_QUAD_BIT;
    const u32 stages = host.supportedStages & (VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT |
                                               (compute ? VK_SHADER_STAGE_COMPUTE_BIT : 0u));
    const auto size = host.subgroupSize, ops = host.supportedOperations & core_ops;
    if (!size || size > 128 || (size & (size - 1)) || !stages || !(ops & VK_SUBGROUP_FEATURE_BASIC_BIT) ||
        (compute && !(stages & VK_SHADER_STAGE_COMPUTE_BIT)) || ((ops & VK_SUBGROUP_FEATURE_QUAD_BIT) && size < 4))
        return {};
    return {size, stages, ops, (ops & VK_SUBGROUP_FEATURE_QUAD_BIT) && host.quadOperationsInAllStages};
}
