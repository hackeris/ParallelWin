struct VkPipelineCacheCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    size_t initialDataSize;
    const void* pInitialData;
};

namespace cache {
using namespace pntvk;

VkResult request(const PipelineReq& req, PipelineReply& reply, const void* data = nullptr) {
    ObjectQuery query;
    query.append(req);
    if (data) query.append_bytes(data, req.size);
    auto rc = query.send(Op::PipelineObjects, &reply, sizeof(reply));
    return rc == VK_SUCCESS ? reply.result : rc;
}

void cancel(u64 device, u32 token) {
    PipelineReply ignored{};
    request({device, 0, 0, PipelineOp::Cancel, token}, ignored);
}

void* map_blob(u64 device, u32 token, u64 size) {
    auto* client = get_client();
    const u64 bytes = blob_size(size);
    const u32 flags = token | (sizeof(uintptr_t) == 4 ? kMappedLowAddress : 0);
    u64 address = 0;
    u32 id = 0;
    if (!client || !bytes || bytes > SIZE_MAX || !client->map_memory(flags, bytes, id, address) ||
        id != token || address > UINTPTR_MAX || bytes - 1 > UINTPTR_MAX - address) {
        cancel(device, token);
        return nullptr;
    }
    return reinterpret_cast<void*>(static_cast<uintptr_t>(address));
}

VkResult upload(PipelineReq req, const void* data, uint64_t* out) {
    if (out) *out = 0;
    if (!req.device || (req.size && !data)) return VK_ERROR_INITIALIZATION_FAILED;
    PipelineReply reply{};
    if (req.size > kInlineInput) {
        if (req.size > SIZE_MAX || !blob_size(req.size)) return VK_ERROR_OUT_OF_HOST_MEMORY;
        const VkResult rc = request({req.device, 0, req.size, PipelineOp::Stage, 0}, reply);
        if (rc != VK_SUCCESS) return rc;
        req.token = reply.token;
        void* mapped = map_blob(req.device, req.token, req.size);
        if (!mapped) return VK_ERROR_OUT_OF_HOST_MEMORY;
        std::memcpy(mapped, data, static_cast<size_t>(req.size));
        UnmapViewOfFile(mapped);
        data = nullptr;
    }
    const VkResult result = request(req, reply, data);
    if (req.token && result != VK_SUCCESS) cancel(req.device, req.token);
    if (out && result == VK_SUCCESS) *out = reply.value;
    return result;
}
}  // namespace cache

VkResult VKAPI_CALL pnt_vkCreateShaderModule(VkInstance device, const VkShaderModuleCreateInfoAbi* ci,
                                             const void*, uint64_t* out) {
    if (!device || !ci || !out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = 0;
    if (ci->flags) return VK_ERROR_FEATURE_NOT_PRESENT;
    if (!ci->pCode || ci->codeSize < 20 || (ci->codeSize & 3)) return VK_ERROR_INITIALIZATION_FAILED;
    // SPIR-V 1.3 is a device API 1.1 capability. No extension in the
    // 1.0 path upgrades its module version.
    const uint32_t max_version = static_cast<DeviceObject*>(device)->core11 ? 0x00010300u : 0x00010000u;
    if (ci->pCode[1] > max_version) return VK_ERROR_FEATURE_NOT_PRESENT;
    return cache::upload({handle_of(device), 0, ci->codeSize, pntvk::PipelineOp::CreateShader, 0}, ci->pCode, out);
}

VkResult VKAPI_CALL pnt_vkCreatePipelineCache(VkInstance device, const VkPipelineCacheCreateInfoAbi* ci,
                                             const void*, uint64_t* out) {
    if (!device || !ci || !out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = 0;
    if (ci->flags) return VK_ERROR_FEATURE_NOT_PRESENT;
    return cache::upload({handle_of(device), 0, ci->initialDataSize, pntvk::PipelineOp::CreateCache, 0},
                         ci->initialDataSize ? ci->pInitialData : nullptr, out);
}

void VKAPI_CALL pnt_vkDestroyPipelineCache(VkInstance device, uint64_t object, const void*) {
    if (!device || !object) return;
    pntvk::PipelineReply ignored{};
    cache::request({handle_of(device), object, 0, pntvk::PipelineOp::DestroyCache, 0}, ignored);
}

VkResult VKAPI_CALL pnt_vkMergePipelineCaches(VkInstance device, uint64_t dst, uint32_t count, const uint64_t* src) {
    if (!device || !dst || !count || !src) return VK_ERROR_INITIALIZATION_FAILED;
    return cache::upload({handle_of(device), dst, uint64_t(count) * sizeof(*src), pntvk::PipelineOp::MergeCaches, 0},
                         src, nullptr);
}

VkResult VKAPI_CALL pnt_vkGetPipelineCacheData(VkInstance device, uint64_t object, size_t* size, void* data) {
    using namespace pntvk;
    if (!device || !object || !size) return VK_ERROR_INITIALIZATION_FAILED;
    const size_t capacity = data ? *size : 0;
    *size = 0;
    const PipelineReq req{handle_of(device), object, capacity, data ? PipelineOp::CacheData : PipelineOp::CacheSize, 0};
    auto* client = get_client();
    if (!client || client->is_lost()) return VK_ERROR_DEVICE_LOST;
    PipelineReply reply{};
    std::vector<u8> buffer(sizeof(reply) + std::min<size_t>(capacity, kInlineOutput));
    u32 written = 0;
    if (!client->query(Op::PipelineObjects, &req, sizeof(req), buffer.data(), u32(buffer.size()), &written) ||
        written < sizeof(reply)) return VK_ERROR_DEVICE_LOST;
    std::memcpy(&reply, buffer.data(), sizeof(reply));
    if (reply.result != VK_SUCCESS && reply.result != VK_INCOMPLETE) return reply.result;
    if (reply.value > SIZE_MAX || (data && reply.value > capacity)) {
        if (reply.token) cache::cancel(req.device, reply.token);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    const size_t count = static_cast<size_t>(reply.value);
    if (data && reply.token) {
        void* ptr = cache::map_blob(req.device, reply.token, count);
        if (!ptr) return VK_ERROR_OUT_OF_HOST_MEMORY;
        std::memcpy(data, ptr, count);
        UnmapViewOfFile(ptr);
    } else if (data && count) {
        if (written - sizeof(reply) != count) return VK_ERROR_DEVICE_LOST;
        std::memcpy(data, buffer.data() + sizeof(reply), count);
    }
    *size = count;
    return reply.result;
}
