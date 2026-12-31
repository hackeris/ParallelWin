// The command buffer, not the calling thread, owns pending records. Never
// retain caller pointers after a vkCmd* call, including pData and barriers.
struct CommandObject : DispatchableObject {
    DeviceObject* device = nullptr;
    uint64_t pool = 0;
    bool secondary = false, depth_bias_clamp = false, precise = false, multi_draw = false;
    pntvk::IcdClient* client = nullptr;
    std::vector<uint8_t> packet;
    VkResult status = VK_SUCCESS;
    bool recording = false, executable = false;

    void reset(bool release) {
        if (release || packet.capacity() > pntvk::kMaxQueryBytes) std::vector<uint8_t>().swap(packet);
        else packet.clear();
        recording = executable = false;
        status = VK_SUCCESS;
    }

    void fail(VkResult result) {
        if (status == VK_SUCCESS) status = result;
    }

    void flush() {
        using namespace pntvk;
        if (packet.empty() || status != VK_SUCCESS) return;
        const u32 total = static_cast<u32>(packet.size() - sizeof(RecordBatchReq));
        for (u32 offset = 0; offset < total;) {
            const u32 chunk = std::min<u32>(total - offset, kRecordChunk);
            // The prefix for chunk N overwrites only bytes already sent by
            // chunk N-1. query returns after win32k has consumed the packet.
            const RecordBatchReq req{owner_device, remote_handle, offset, total};
            auto* start = packet.data() + offset;
            std::memcpy(start, &req, sizeof(req));
            if (!client->query(Op::RecordBatch, start, sizeof(req) + chunk, nullptr, 0)) {
                fail(client->is_lost() ? VK_ERROR_DEVICE_LOST : VK_ERROR_INITIALIZATION_FAILED);
                break;
            }
            offset += chunk;
        }
        packet.clear();
    }

    template<class T>
    uint8_t* append(pntvk::RecordOp op, const T& header, uint64_t extra = 0) {
        using namespace pntvk;
        static_assert(std::is_trivially_copyable_v<T>);
        if (!recording || status != VK_SUCCESS) return nullptr;
        if (extra > kMaxCommandBytes - sizeof(Record) - sizeof(T)) {
            fail(VK_ERROR_OUT_OF_HOST_MEMORY);
            return nullptr;
        }
        const auto bytes = static_cast<u32>(sizeof(T) + extra);
        const auto size = record_size(bytes);
        if (!packet.empty() && packet.size() + size > kMaxQueryBytes) flush();
        if (status != VK_SUCCESS) return nullptr;
        const auto at = packet.empty() ? sizeof(RecordBatchReq) : packet.size();
        packet.resize(at + size, 0);
        const Record record{op, bytes};
        auto* p = packet.data() + at;
        std::memcpy(p, &record, sizeof(record));
        std::memcpy(p + sizeof(record), &header, sizeof(T));
        return p + sizeof(record) + sizeof(T);
    }
};

// Command buffers are implicitly freed with their pool. A direct ICD caller
// (including PocketNT's lifetime probe) can still pass the former address to
// vkBeginCommandBuffer. Resolve it before reading any member. Vulkan requires
// external synchronization during recording, so individual vkCmd* calls do
// not need to take this registry lock.
class CommandRegistry {
    std::mutex mu;
    std::unordered_map<CommandObject*, std::shared_ptr<CommandObject>> live;
public:
    bool encode(uint64_t device, VkInstance const* commands, uint32_t count, uint8_t*& dst, bool secondary = false,
                const uint32_t* masks = nullptr) {
        std::lock_guard lk(mu);
        for (uint32_t i = 0; i < count; ++i) {
            auto it = live.find(static_cast<CommandObject*>(commands[i]));
            if (it == live.end()) return false;
            const auto& obj = *it->second;
            if (obj.owner_device != device || obj.secondary != secondary ||
                !obj.executable || obj.recording || obj.status != VK_SUCCESS) return false;
            if (masks && !masks[i]) continue;
            std::memcpy(dst, &obj.remote_handle, sizeof(obj.remote_handle));
            dst += sizeof(obj.remote_handle);
        }
        return true;
    }

    void add(const std::shared_ptr<CommandObject>& obj) {
        std::lock_guard lk(mu);
        live.emplace(obj.get(), obj);
    }

    std::shared_ptr<CommandObject> get(VkInstance handle) {
        std::lock_guard lk(mu);
        auto it = live.find(static_cast<CommandObject*>(handle));
        return it == live.end() ? nullptr : it->second;
    }

    std::shared_ptr<CommandObject> remove(VkInstance handle, uint64_t device, uint64_t pool) {
        std::lock_guard lk(mu);
        auto it = live.find(static_cast<CommandObject*>(handle));
        if (it == live.end() || it->second->owner_device != device || it->second->pool != pool) return {};
        auto result = std::move(it->second);
        live.erase(it);
        return result;
    }

    void destroy(uint64_t device, uint64_t pool = 0) {
        std::lock_guard lk(mu);
        std::erase_if(live, [=](const auto& e) {
            return e.second->owner_device == device && (!pool || e.second->pool == pool);
        });
    }

    // The native pool owns the executable commands. Reclaim just the
    // guest's unused transport storage, preserving pending recordings.
    void trim(uint64_t device, uint64_t pool) {
        std::lock_guard lk(mu);
        for (auto& [_, command] : live)
            if (command->owner_device == device && command->pool == pool && command->packet.empty())
                std::vector<uint8_t>().swap(command->packet);
    }

    void reset(uint64_t device, uint64_t pool, bool release) {
        std::lock_guard lk(mu);
        for (auto& e : live)
            if (e.second->owner_device == device && e.second->pool == pool) e.second->reset(release);
    }
};

CommandRegistry g_commands;
