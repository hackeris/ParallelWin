// RPC endpoint service triggers. See nt/triggers.cpp.
#pragma once
#include <memory>

#include "../nt.hpp"

namespace pn {

void register_trigger_provider(u64 data, u64 handle, const std::shared_ptr<struct Object>& provider);
void service_trigger_event(u64 handle, u64 fields, u32 size);
void trigger_key_changed(const struct RegNode& key);  // under RegistryLock, including journal replay
void prepare_trigger_lookup(const std::u16string& path);

}  // namespace pn
