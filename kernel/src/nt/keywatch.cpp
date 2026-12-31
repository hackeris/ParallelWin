// NtNotifyChangeKey. Every change of the registry is in its journal, whichever process made it: there we look for those that
// somebody waits for. One thread of the process does that, and only while a request waits; what changes between two requests of
// a handle is found when the next one comes, as on Windows.
//
// Lock order: watch_mutex(), then wait_mutex().
#include "keywatch.hpp"

#include <pthread.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>

#include "../ke.hpp"
#include "../registry.hpp"
#include "../thread.hpp"
#include "../vm.hpp"
#include "token.hpp"

namespace pn {

namespace {

constexpr NTSTATUS S_PENDING = 0x103, S_CLEANUP = 0x10B, S_ENUM_DIR = 0x10C;

struct Request {
    std::weak_ptr<Thread> thread;
    std::shared_ptr<Event> event;
    u64 apc = 0, context = 0;
    LateStatus iosb;
    bool* key_signal = nullptr;
    u64 owner = 0;
    NTSTATUS status = S_PENDING;
};

std::mutex& watch_mutex() {
    static std::mutex m;
    return m;
}

std::vector<std::weak_ptr<KeyWatch>>& watches() {
    static auto& all = *new std::vector<std::weak_ptr<KeyWatch>>;
    return all;
}

u64 g_looked = 0;     // how far we have looked through the journal
bool g_waits = false;  // a request waits
std::condition_variable g_wanted;
std::atomic<unsigned> bound{0};  // don't lock for thread exit when no one is listening

void finish(Request& r, NTSTATUS s) {  // wait_mutex not held
    if (r.owner) --bound;
#ifdef __OHOS__
    // Completion can be on a worker, after the guest released its original pages.
    // Never let a late status write fault the host worker.
    if (r.iosb.at) {
        auto& vm = AddressSpace::get();
        const u64 offset = r.iosb.narrow ? 4 : 8;
        u64 info = 0;
        if (vm.copy_guest(r.iosb.at + offset, &info, offset, true) == offset) {
            std::atomic_thread_fence(std::memory_order_release);
            vm.copy_guest(r.iosb.at, &s, sizeof s, true);
        }
    }
#else
    r.iosb.put(s, 0);
#endif
    std::lock_guard lk(wait_mutex());
    if (r.key_signal) *r.key_signal = true;
    if (r.event) r.event->set(true);
    if (r.apc)
        if (auto th = r.thread.lock()) th->apcs.push_back(Apc{r.apc, r.context, r.iosb.at, 0});
    r.status = s;
    wake_waiters();
}

}  // namespace

struct KeyWatch {
    std::vector<RegWatch> keys;
    std::deque<std::shared_ptr<Request>> requests;
    bool changed() const { return std::any_of(keys.begin(), keys.end(), [](const RegWatch& k) { return k.changed; }); }
};

namespace {

// Looks through what is new in the journal, and ends the requests it is for. watch_mutex() held.
void look() {
    std::vector<std::shared_ptr<KeyWatch>> all;
    std::vector<RegWatch*> keys;
    std::erase_if(watches(), [&](auto& weak) {
        auto w = weak.lock();
        if (!w) return true;
        for (RegWatch& k : w->keys) keys.push_back(&k);
        all.push_back(std::move(w));
        return false;
    });
    g_looked = reg_find_changes(g_looked, keys);
    g_waits = false;
    for (auto& w : all) {
        if (w->requests.empty()) continue;
        if (!w->changed()) {
            g_waits = true;
            continue;
        }
        for (RegWatch& k : w->keys) k.changed = false;
        for (auto& r : w->requests) finish(*r, S_ENUM_DIR);
        w->requests.clear();
    }
}

void* watch_main(void*) {
    for (;;) {
        u64 looked;
        {
            std::unique_lock lk(watch_mutex());
            g_wanted.wait(lk, [] { return g_waits; });
            look();
            if (!g_waits) continue;
            looked = g_looked;
        }
        reg_wait_change(looked);
        usleep(2000);  // an installer writes thousands of values: not one wakeup for each
    }
}

bool start_thread() {
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) return false;
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t t;
    const int error = pthread_create(&t, &attr, watch_main, nullptr);
    pthread_attr_destroy(&attr);
    return error == 0;
}

}  // namespace

NTSTATUS watch_keys(Call& c, std::shared_ptr<KeyWatch>& at, std::vector<std::u16string> paths, const KeyRequest& q) {
    constexpr u32 kNotify = 0x10, kThreadAgnostic = 0x10000000;
    NTSTATUS s;
    auto r = std::make_shared<Request>();
    if (q.async) {
        if (q.event && !(r->event = ref_as<Event>(q.event, ObjType::Event, s))) return s;
        if (!q.event) r->key_signal = q.signaled;
        if (c.th) {
            r->thread = std::static_pointer_cast<Thread>(c.th->shared_from_this());
            if (!(q.filter & kThreadAgnostic)) r->owner = c.th->tid;
        }
        r->apc = q.apc >= 0x10000 ? q.apc : 0;
        r->context = q.context;
    }
    // WOW64 registry calls may pass the program's 8-byte block directly.
    // Only an actual thunk on the native stack contains a pointer in field 0.
    r->iosb.at = q.iosb;
    r->iosb.narrow = programs_own(q.iosb);
    if (q.iosb && !AddressSpace::get().writable(q.iosb, r->iosb.narrow ? 8 : 16)) return st::ACCESS_VIOLATION;
    if (q.async && !r->iosb.narrow) r->iosb.pend();
    {
        std::lock_guard lk(watch_mutex());
        // The last close may have raced the registry lookup. Recheck under
        // the same lock used to drain the final requests.
        HandleEntry entry;
        if (!handles().entry(c.arg(0), entry) || entry.obj.get() != q.key) return st::INVALID_HANDLE;
        if (!(key_rights(entry.access) & kNotify)) return st::ACCESS_DENIED;
        if (!at && (q.filter & ~(0xfu | kThreadAgnostic))) return st::INVALID_PARAMETER;
        static bool started = false;
        if (!started && !(started = start_thread())) return st::INSUFFICIENT_RESOURCES;
        if (watches().empty()) g_looked = reg_journal_end();
        else look();
        if (!at) {
            // What a handle listens for is what its first request says.
            at = std::make_shared<KeyWatch>();
            for (auto& path : paths) at->keys.push_back({std::move(path), q.filter, q.tree, false});
            watches().push_back(at);
        }
        if (q.async) {
            std::lock_guard lk2(wait_mutex());
            if (r->event) r->event->set(false);
            if (r->key_signal) *r->key_signal = false;
        }
        at->requests.push_back(r);
        if (r->owner) ++bound;
        look();
        if (g_waits) g_wanted.notify_one();
    }
    std::unique_lock lk(wait_mutex());
    if (!q.async) {
        Waiter waiter;
        while (r->status == S_PENDING) waiter.wait(lk, nullptr);
    }
    return r->status;
}

void end_key_watch(const std::shared_ptr<KeyWatch>& at) {
    std::lock_guard lk(watch_mutex());
    if (!at) return;
    for (auto& r : at->requests) finish(*r, S_CLEANUP);
    at->requests.clear();
}

void key_watch_thread_ended(u64 tid) {
    if (!tid || !bound.load()) return;
    std::lock_guard lk(watch_mutex());
    for (auto& weak : watches()) {
        auto w = weak.lock();
        if (!w) continue;
        std::erase_if(w->requests, [tid](const auto& r) {
            if (r->owner != tid) return false;
            // The issuer no longer has an APC queue or a usable stack.
            r->apc = r->iosb.at = 0;
            finish(*r, S_CLEANUP);
            return true;
        });
    }
}

}  // namespace pn
