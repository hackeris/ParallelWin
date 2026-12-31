// Based on PocketNT a4116e092899abe8189bde36d00d2f7e12ea940a.
// The endpoint mapper consults a volatile list of RPC interfaces and writes an
// ETW event before waiting for the service to register. Our trace sessions don't
// transport events. Route only the mapper's subscription to the session host.
#include "triggers.hpp"

#include <array>
#include <atomic>
#include <map>
#include <mutex>
#include <vector>

#include "../log.hpp"
#include "../object.hpp"
#include "../registry.hpp"
#include "../vm.hpp"
#include "../win32k/session.hpp"

namespace pn {
namespace {

// Microsoft-Windows-EndpointTriggerProvider and RPC_INTERFACE_EVENT_GUID, in memory order.
constexpr std::array<u32, 4> kProvider = {0x92aab24d, 0x4a60d9a9, 0x1f20949f, 0x883e3eed};
constexpr std::array<u32, 4> kRpc = {0xbc90d167, 0x41399470, 0x0bbebaa9, 0x4db7f5bb};
constexpr auto kType = u"bc90d167-9470-4139-a9ba-be0bbbf5b74d";
const std::u16string kNetwork = u"\\Registry\\Machine\\Software\\Microsoft\\Windows\\CurrentVersion\\NetworkServiceTriggers";
const std::u16string kBase = kNetwork + u"\\Triggers";
const std::u16string kDirectory = kBase + u"\\" + kType;
const auto kDirectoryUpper = upcase(kDirectory);

std::atomic<u64> subscription{0};
std::mutex provider_lock;
std::weak_ptr<Object> provider;

// Only the mapper owns this index. RegistryLock serializes reads, edits and replay.
using Index = std::map<std::u16string, std::vector<std::u16string>>;
std::shared_ptr<RegNode> services, directory;
Index active;
bool dirty = true;

u32 number(RegNode& n, const std::u16string& name) {
    const auto* v = reg_value(n, name);
    u32 x = 0;
    if (v && v->type == reg::REG_DWORD && v->data.size() == sizeof x) std::memcpy(&x, v->data.data(), sizeof x);
    return x;
}

bool interface_name(const std::u16string& text) {
    if (text.size() != 36) return false;
    for (size_t i = 0; i < text.size(); ++i) {
        const char16_t c = text[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (c != u'-') return false;
        } else if (!(c >= u'0' && c <= u'9') && !(c >= u'A' && c <= u'F') && !(c >= u'a' && c <= u'f')) return false;
    }
    return true;
}

// Trigger data and ETW strings may include the trailing UTF-16 zero.
std::u16string identifier(const void* data, size_t bytes) {
    if (bytes != 72 && bytes != 74) return {};
    char16_t text[37]{};
    std::memcpy(text, data, bytes);
    return text[36] ? std::u16string() : upcase(std::u16string(text, 36));
}

void collect(RegNode& service, Index& next) {
    if (number(service, u"Start") == 4 || !(number(service, u"Type") & 0x30)) return;
    RegNode* info = reg_child(service, u"TriggerInfo");
    if (!info) return;
    reg_load(*info);
    for (const auto& t : reg_kids(*info)) {
        // SERVICE_TRIGGER_TYPE_NETWORK_ENDPOINT, SERVICE_TRIGGER_ACTION_SERVICE_START.
        if (number(*t, u"Type") != 6 || number(*t, u"Action") != 1 || number(*t, u"DataType0") != 2) continue;
        const auto* kind = reg_value(*t, u"Guid");
        const auto* data = reg_value(*t, u"Data0");
        if (!kind || !data || kind->data.size() != sizeof kRpc || std::memcmp(kind->data.data(), kRpc.data(), sizeof kRpc)) continue;
        const auto id = identifier(data->data.data(), data->data.size());
        if (!interface_name(id)) continue;
        auto& names = next[id];
        if (names.empty() || names.back() != service.name) names.push_back(service.name);
    }
}

bool refresh() {
    if (!dirty && directory && !directory->deleted) return true;
    if (!services && !nt_success(reg_open(u"\\Registry\\Machine\\System\\CurrentControlSet\\Services", false, services))) return false;
    Index next;
    reg_load(*services);
    for (const auto& service : reg_kids(*services)) collect(*service, next);
    // SystemEventsBroker clears the list when it starts, even if other services
    // are already waiting. Rebuild the volatile entries on the next mapper lookup.
    bool made;
    std::shared_ptr<RegNode> key;
    if (!nt_success(reg_create(kNetwork, reg::OPTION_VOLATILE, u"", key, made)) ||
        !nt_success(reg_create(kBase, reg::OPTION_VOLATILE, u"", key, made)) ||
        !nt_success(reg_create(kDirectory, reg::OPTION_VOLATILE, u"", directory, made))) return false;
    for (const auto& [id, names] : active)
        if (!next.count(id) && nt_success(reg_open(kDirectory + u"\\" + id, false, key)) && key->is_volatile) reg_delete(*key);
    for (const auto& [id, names] : next)
        if (!nt_success(reg_create(kDirectory + u"\\" + id, reg::OPTION_VOLATILE, u"", key, made))) return false;
    active.swap(next);
    dirty = false;
    return true;
}

}  // namespace

void register_trigger_provider(u64 data, u64 handle, const std::shared_ptr<Object>& event) {
    if (!handle || std::memcmp(gp<u8>(data), kProvider.data(), sizeof kProvider)) return;
    {
        std::lock_guard lock(provider_lock);
        provider = event;
        subscription = handle;
    }
    // TRACE_ENABLE_INFO, all levels and keywords, including unkeyworded events.
    const u32 enable[] = {1, 0xff, 0x40, 0, ~0u, ~0u, 0, 0};
    std::memcpy(gp<void>(data + 0x70), enable, sizeof enable);
    RegistryLock lock;
    refresh();
}

void trigger_key_changed(const RegNode& key) {
    if (dirty || !services) return;
    // Start, service removal, and changes to TriggerInfo and its numbered children.
    const RegNode* n = &key;
    for (int i = 0; n && i < 3; ++i, n = n->parent) {
        if (n->parent == services.get()) {
            dirty = true;
            return;
        }
    }
    if (&key == directory.get() || key.parent == directory.get()) dirty = true;
}

void prepare_trigger_lookup(const std::u16string& path) {
    if (!subscription || path.size() != kDirectory.size() + 37 || path[kDirectory.size()] != u'\\') return;
    if (upcase(path.substr(0, kDirectory.size())) != kDirectoryUpper) return;
    RegistryLock lock;
    refresh();
}

void service_trigger_event(u64 handle, u64 fields, u32 size) {
    if (!handle || handle != subscription) return;
    {
        std::lock_guard lock(provider_lock);
        auto owner = provider.lock();
        if (!owner || owner != handles().get(handle)) return;  // a closed handle can be reused
    }
    // NtTraceEvent fields contain an array of EVENT_DATA_DESCRIPTORs at +0x58.
    auto& memory = AddressSpace::get();
    if (!fields || size < 0x60 || !memory.readable(fields, 0x60)) return;
    const u32 count = *gp<u32>(fields + 0x54);
    const u64 all = *gp<u64>(fields + 0x58);
    if (!all || count < 2 || count > 128 || !memory.readable(all, count * 16)) return;
    std::u16string text[2];
    u32 n = 0;
    for (u32 i = 0; i < count && n < 2; ++i) {
        const u64 at = all + 16 * i;
        const u32 len = *gp<u32>(at + 8);
        if (*gp<u8>(at + 12) || !len) continue;  // skip metadata
        const u64 p = *gp<u64>(at);
        if (!p || len > 74 || !memory.readable(p, len)) return;
        text[n++] = identifier(gp<void>(p), len);
    }
    if (n != 2 || text[0] != upcase(kType)) return;
    std::vector<std::u16string> wanted;
    {
        RegistryLock lock;
        if (!refresh()) return;
        auto it = active.find(text[1]);
        if (it != active.end()) wanted = it->second;
    }
    for (const auto& service : wanted) {
        PN_INFO("[services] RPC trigger for %s", narrow(service).c_str());
        win32k::want_service(service);
    }
}

}  // namespace pn
