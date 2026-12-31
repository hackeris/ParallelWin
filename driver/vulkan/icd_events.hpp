struct VkEventCreateInfoAbi {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
};

VkResult event_control(VkInstance device, uint64_t event, pntvk::EventAction action, uint64_t* created = nullptr) {
    if (!device || (!event && !created)) return VK_ERROR_INITIALIZATION_FAILED;
    ObjectQuery query;
    query.append(pntvk::EventReq{handle_of(device), event, action, 0});
    pntvk::EventReply reply{};
    const auto rc = query.send(pntvk::Op::Event, &reply, sizeof(reply));
    if (rc != VK_SUCCESS) return rc;
    if (created) *created = reply.handle;
    return reply.result;
}

VkResult VKAPI_CALL pnt_vkCreateEvent(VkInstance device, const VkEventCreateInfoAbi* ci,
                                      const void*, uint64_t* event) {
    if (!event || !ci) return VK_ERROR_INITIALIZATION_FAILED;
    *event = 0;
    if (ci->flags) return VK_ERROR_FEATURE_NOT_PRESENT;
    return event_control(device, 0, pntvk::EventAction::Create, event);
}

void VKAPI_CALL pnt_vkDestroyEvent(VkInstance device, uint64_t event, const void*) {
    if (event) event_control(device, event, pntvk::EventAction::Destroy);
}

VkResult VKAPI_CALL pnt_vkGetEventStatus(VkInstance device, uint64_t event) {
    return event_control(device, event, pntvk::EventAction::Status);
}

VkResult VKAPI_CALL pnt_vkSetEvent(VkInstance device, uint64_t event) {
    return event_control(device, event, pntvk::EventAction::Set);
}

VkResult VKAPI_CALL pnt_vkResetEvent(VkInstance device, uint64_t event) {
    return event_control(device, event, pntvk::EventAction::Reset);
}

void VKAPI_CALL pnt_vkCmdSetEvent(VkInstance cmd, uint64_t event, VkFlags stages) {
    if (cmd) static_cast<CommandObject*>(cmd)->append(pntvk::RecordOp::SetEvent, pntvk::EventRecord{event, stages, 0});
}

void VKAPI_CALL pnt_vkCmdResetEvent(VkInstance cmd, uint64_t event, VkFlags stages) {
    if (cmd) static_cast<CommandObject*>(cmd)->append(pntvk::RecordOp::ResetEvent, pntvk::EventRecord{event, stages, 0});
}
