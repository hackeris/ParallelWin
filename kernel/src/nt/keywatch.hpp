#pragma once
// NtNotifyChangeKey: hearing of what changes in the registry (keywatch.cpp).
#include <memory>
#include <string>
#include <vector>

#include "../syscall.hpp"

namespace pn {

struct KeyWatch;  // what a key's handle keeps from its first request on
void end_key_watch(const std::shared_ptr<KeyWatch>& at);
void key_watch_thread_ended(u64 tid);

struct KeyRequest {
    u64 event, apc, context, iosb;
    u32 filter;
    bool tree, async;
    Object* key;
    bool* signaled;  // owned by the key until end_key_watch drains the requests
};
// `paths`: the key's, and that of the second key of NtNotifyChangeMultipleKeys if there is one.
NTSTATUS watch_keys(Call& c, std::shared_ptr<KeyWatch>& at, std::vector<std::u16string> paths, const KeyRequest& r);

}  // namespace pn
