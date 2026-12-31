// The host and device operations always refer to the same native event.
// Vulkan requires a host signal before submission of a wait on that signal.
struct EventState {
    u64 owner_device = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkEvent event = VK_NULL_HANDLE;
    // State at the tail of the only virtual queue, not the current GPU
    // status. A pending device signal is a valid source for a later wait.
    u32 signal = 0;
};

// A malformed wait must never block the device and its control channel.
// Validate the whole batch before submitting. Publish the planned state
// only after a successful native submit, including multi-submit packets.
struct EventPlan {
    struct Change { std::shared_ptr<EventState> state; u32 signal; };
    std::unordered_map<u64, Change> changes;

    bool prepare(HandleTable<EventState>& objects, u64 device, const std::vector<EventUse>& events) {
        for (const auto& op : events) {
            auto [it, fresh] = changes.try_emplace(op.handle);
            auto& change = it->second;
            if (fresh) {
                change.state = objects.get(op.handle);
                if (!change.state || change.state->owner_device != device) return false;
                change.signal = change.state->signal;
            }
            if (!op.wait) {
                change.signal = op.stages;
            } else if (!change.signal || (op.stages & change.signal) != change.signal) {
                return false;
            }
        }
        return true;
    }

    void submitted() const {
        for (const auto& entry : changes) entry.second.state->signal = entry.second.signal;
    }
};

struct DeviceEvents {
    HandleTable<EventState> objects;

    VkEvent get(u64 device, u64 handle) {
        auto e = objects.get(handle);
        return e && e->owner_device == device ? e->event : VK_NULL_HANDLE;
    }

    void destroy_device(u64 device) {
        for (auto& e : objects.take_if([=](const auto& state) { return state.owner_device == device; }))
            vkDestroyEvent(e->device, e->event, nullptr);
    }

    template<class Host>
    int control(Host& host, RecordReader r, std::vector<u8>& out) {
        EventReq req{};
        if (!r.take(req) || r.left) return -1;
        auto dev = host.devices.get(req.device);
        if (!dev) return -1;
        EventReply reply{};
        if (req.action == EventAction::Create) {
            auto e = std::make_shared<EventState>();
            e->owner_device = req.device;
            e->device = dev->device;
            VkEventCreateInfo ci{};
            ci.sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO;
            reply.result = vkCreateEvent(e->device, &ci, nullptr, &e->event);
            if (reply.result == VK_SUCCESS && !(reply.handle = objects.insert(e))) {
                vkDestroyEvent(e->device, e->event, nullptr);
                reply.result = VK_ERROR_OUT_OF_HOST_MEMORY;
            }
        } else {
            auto state = objects.get(req.event);
            if (!state || state->owner_device != req.device) return -1;
            VkEvent event = state->event;
            switch (req.action) {
            case EventAction::Destroy:
                objects.erase(req.event);
                vkDestroyEvent(dev->device, event, nullptr);
                break;
            case EventAction::Status: reply.result = vkGetEventStatus(dev->device, event); break;
            case EventAction::Set:
                reply.result = vkSetEvent(dev->device, event);
                if (reply.result == VK_SUCCESS) state->signal = VK_PIPELINE_STAGE_HOST_BIT;
                break;
            case EventAction::Reset:
                reply.result = vkResetEvent(dev->device, event);
                if (reply.result == VK_SUCCESS) state->signal = 0;
                break;
            default: return -1;
            }
        }
        out.resize(sizeof(reply));
        std::memcpy(out.data(), &reply, sizeof(reply));
        return 0;
    }
};
