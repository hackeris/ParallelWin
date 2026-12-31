VkResult fence_array(VkInstance device, uint32_t count, const uint64_t* fences, uint32_t mode, uint64_t timeout) {
    using namespace pntvk;
    if (!device || !count || !fences) return VK_ERROR_INITIALIZATION_FAILED;
    FenceArrayReq req{handle_of(device), 0, count, mode};
    ObjectQuery query;
    query.append(req);
    query.append_bytes(fences, uint64_t(count) * sizeof(uint64_t));
    if (query.status != VK_SUCCESS) return query.status;
    // The control channel is also used by the thread submitting work.
    // Release it between short waits instead of blocking that submission.
    using Clock = std::chrono::steady_clock;
    constexpr uint64_t slice = 2'000'000;
    const auto start = Clock::now();
    uint64_t remaining = timeout;
    for (;;) {
        req.timeout = std::min(remaining, slice);
        std::memcpy(query.bytes.data(), &req, sizeof(req));
        VkResult result = VK_ERROR_DEVICE_LOST;
        const auto rc = query.send(Op::FenceArray, &result, sizeof(result));
        if (rc != VK_SUCCESS || result != VK_TIMEOUT || req.timeout == remaining)
            return rc == VK_SUCCESS ? result : rc;
        if (timeout == UINT64_MAX) continue;
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
        if (uint64_t(elapsed) >= timeout) return VK_TIMEOUT;
        remaining = timeout - elapsed;
    }
}

VkResult VKAPI_CALL pnt_vkWaitForFences(VkInstance device, uint32_t count, const uint64_t* fences,
                                        VkBool32 all, uint64_t timeout) {
    return fence_array(device, count, fences, all ? pntvk::kWaitAll : pntvk::kWaitAny, timeout);
}

VkResult VKAPI_CALL pnt_vkResetFences(VkInstance device, uint32_t count, const uint64_t* fences) {
    return fence_array(device, count, fences, pntvk::kResetFences, 0);
}
