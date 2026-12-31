#include <algorithm>
#include <array>
#include <atomic>
#include <unistd.h>


#include "syscall.hpp"
#include "explorer_startup.hpp"
#include <unistd.h>


#include "win32k/session.hpp"
#include "win32k/win32k.hpp"
#include "registry.hpp"
#include "vm.hpp"

#include <cstdlib>
#include <chrono>
#include <cstring>
#include <exception>
#include <utility>
#include <ctime>
#include <memory>
#include <mutex>
#include <new>
#ifdef __OHOS__
#include "child_stubs.hpp"
#include <fcntl.h>
#include <sys/mman.h>
#endif
#include <string>
#include <utility>
#include <unordered_map>
#include <deque>
#include <mutex>
#include <vector>

#include "boot.hpp"
#include "image.hpp"
#include "log.hpp"

namespace pn {

extern std::atomic<u32> g_faults[3];  // trap.cpp

namespace {
struct Slot {
    const char* name = nullptr;
    Handler fn = nullptr;
};

std::unordered_map<std::string, Handler>& registry() {
    static std::unordered_map<std::string, Handler> r;
    return r;
}

Slot g_table[0x10000];
std::deque<std::string> g_names;  // owns the names of unimplemented services (never moves them)

#ifdef __OHOS__
using Stub = std::pair<u64, u32>;
using Stubs = std::vector<Stub>;
constexpr u64 kVeneerSize = 32, kVeneerFault = 16;
enum class DirectNt : u8 { None, Poll, FramedPoll, QueryKey, QueryValue, Native, CallbackReturn, Win32kLeaf };

struct DirectService {
    u32 number;
    DirectNt kind;
};

struct BoundStubs {
    Stubs traps;
    u64 veneer_base = 0;
    std::vector<DirectService> direct;
};

// Separate tables for ntdll, win32u and the WOW64 Win32k thunks. Signal
// handlers can read a table after its guest instructions have been replaced.
std::atomic<const BoundStubs*> g_patched[3];

// A launcher can inspect the original ntdll entries and move some of them
// while its child is suspended. Resolve the service numbers from the image
// up front, but wait until resume to install the host dispatch instructions.
std::mutex child_stubs_mu;
Stubs child_exports;
ChildStubWrites child_writes;
#endif
}  // namespace

#ifdef __OHOS__
static bool undefined_syscall_trap() {
    // Reserve breakpoint delivery for guest debugging and the explicit comparison mode.
    static const bool enabled = std::getenv("POCKETNT_BREAKPOINT_SYSCALL_TRAP") == nullptr;
    return enabled;
}

int syscall_trap_signal() { return undefined_syscall_trap() ? SIGILL : SIGTRAP; }

static u32 syscall_trap_instruction() {
    return undefined_syscall_trap() ? 0x0000471e : kNtStubBreak;  // UDF #0x471e or BRK
}

int patched_syscall(u64 pc) {
    for (const auto& table : g_patched) {
        const auto* sites = table.load(std::memory_order_acquire);
        if (!sites) continue;
        auto it = std::lower_bound(sites->traps.begin(), sites->traps.end(), Stub{pc, 0});
        if (it != sites->traps.end() && it->first == pc && *gp<u32>(pc) == syscall_trap_instruction())
            return static_cast<int>(it->second);
    }
    return -1;
}
#endif

#ifdef __OHOS__
namespace {
constexpr u64 kLeafStackBytes = 512 * 1024;
constexpr unsigned kLeafSlots = 1024;

// Keep this ABI in sync with win32k_leaf.S.
struct LeafSlot {
    std::atomic<u64> teb{0};
    u64 tp, stack_top, host_scs;
};
static_assert(sizeof(LeafSlot) == 32 && offsetof(LeafSlot, tp) == 8 &&
              offsetof(LeafSlot, stack_top) == 16 && offsetof(LeafSlot, host_scs) == 24);

thread_local LeafSlot* t_leaf_slot = nullptr;
thread_local void* t_leaf_stack = nullptr;
thread_local bool t_leaf_registration = false;
thread_local std::vector<void*> t_nested_service_stacks;
thread_local size_t t_native_depth = 0;
std::atomic<bool> leaf_stubs_ready{false};

bool leaf_enabled(size_t index) {
    // These diagnostics run in the ordinary dispatcher.
    static const bool measured = std::getenv("HONDOWS_EXPLORER_TRACE_DIR") || std::getenv("POCKETNT_SLOW") ||
        std::getenv("POCKETNT_COUNT") || std::getenv("POCKETNT_WATCH");
    static const bool nt = std::getenv("POCKETNT_NT_DIRECT");
    static const bool win32k = std::getenv("POCKETNT_WIN32K_DIRECT");
    return (index == 0 ? nt : index == 1 && win32k) && !measured && (!g_ec || index == 0) && !g_wow && g_verbose < 2;
}

bool native_dispatch_enabled() {
    static const bool enabled = std::getenv("POCKETNT_NATIVE_DIRECT");
    return enabled;
}

bool native_service(const char* name) {
    if (!native_dispatch_enabled()) return false;
    // Win32k already dispatches outside the host signal frame so it can call guest
    // window procedures. The native entry runs the same dispatcher on a guarded stack.
    const std::string_view service(name);
    if (service.starts_with("NtUser") || service.starts_with("NtGdi")) return true;
    // Keep NT waits, process/thread creation and explicit context changes on their
    // signal entry. The ordinary synchronous services below use the same handlers.
    constexpr std::string_view names[] = {
        "NtAllocateVirtualMemory", "NtAllocateVirtualMemoryEx", "NtClose", "NtOpenKey", "NtOpenKeyEx",
        "NtOpenProcessToken", "NtOpenProcessTokenEx", "NtOpenSection", "NtOpenThreadToken", "NtOpenThreadTokenEx",
        "NtProtectVirtualMemory", "NtQueryAttributesFile", "NtQueryFullAttributesFile", "NtQueryInformationProcess",
        "NtQueryInformationToken", "NtQuerySection", "NtQueryVirtualMemory", "NtSetInformationVirtualMemory",
        "NtTraceControl",
    };
    return std::find(std::begin(names), std::end(names), service) != std::end(names);
}

DirectNt classify_direct_service(u32 number) {
    const auto& [name, fn] = g_table[number];
    if (!name || !fn) return DirectNt::None;
    if (std::strcmp(name, "NtWaitForSingleObject") == 0) return DirectNt::Poll;
    if (std::strcmp(name, "NtQueryKey") == 0) return DirectNt::QueryKey;
    if (std::strcmp(name, "NtQueryValueKey") == 0) return DirectNt::QueryValue;
    if (native_dispatch_enabled() && std::strcmp(name, "NtCallbackReturn") == 0) return DirectNt::CallbackReturn;
    if (std::strcmp(name, "NtUserGetProp") == 0 || std::strcmp(name, "NtUserGetAncestor") == 0 ||
        std::strcmp(name, "NtGdiSelectBitmap") == 0 || std::strcmp(name, "NtGdiSelectFont") == 0 ||
        std::strcmp(name, "NtGdiGetDCObject") == 0) return DirectNt::Win32kLeaf;
    if (native_service(name)) return DirectNt::Native;
    return DirectNt::None;
}

DirectService find_direct_service(u64 fallback) {
    for (const auto& table : g_patched) {
        const auto* sites = table.load(std::memory_order_acquire);
        if (!sites) continue;
        const u64 offset = fallback - sites->veneer_base - kVeneerFault;
        if (offset % kVeneerSize || offset / kVeneerSize >= sites->direct.size()) continue;
        const auto service = sites->direct[offset / kVeneerSize];
        if (service.kind != DirectNt::None && *gp<u32>(fallback) == syscall_trap_instruction()) return service;
    }
    return {};
}

bool try_poll(Thread& thread, u64 handle, u64 alertable, u64 timeout, u64& result) {
    u64 deadline;
    if (static_cast<u8>(alertable) || !AddressSpace::get().try_read_private_word(timeout, deadline) || deadline)
        return false;
    std::unique_lock lk(wait_mutex(), std::try_to_lock);
    if (!lk.owns_lock() || thread.control.load()) return false;
    NTSTATUS status;
    if (!handles().try_poll_event(handle, status)) return false;
    result = status;
    return true;
}
}

extern "C" {
__attribute__((visibility("hidden"))) LeafSlot pn_win32k_leaf_slots[kLeafSlots];
void pn_win32k_leaf_entry();
}

static void* allocate_leaf_stack() {
    void* stack = mmap(nullptr, kLeafStackBytes + kPage, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (stack == MAP_FAILED) return nullptr;
    if (mprotect(static_cast<u8*>(stack) + kPage, kLeafStackBytes, PROT_READ | PROT_WRITE) == 0) return stack;
    munmap(stack, kLeafStackBytes + kPage);
    return nullptr;
}

void register_win32k_leaf_stack(Thread& th) {
    if (!leaf_stubs_ready.load(std::memory_order_acquire) || t_leaf_registration) return;
    t_leaf_registration = true;
    auto& slot = pn_win32k_leaf_slots[(th.teb >> 16) & (kLeafSlots - 1)];
    u64 vacant = 0;
    if (!slot.teb.compare_exchange_strong(vacant, 1, std::memory_order_acquire)) return;
    void* stack = allocate_leaf_stack();
    if (!stack) {
        slot.teb.store(0, std::memory_order_release);
        return;
    }
    asm volatile("mrs %0, tpidr_el0" : "=r"(slot.tp));
    slot.stack_top = reinterpret_cast<u64>(stack) + kLeafStackBytes + kPage;
    slot.host_scs = reinterpret_cast<u64>(th.host_scs);
    t_leaf_stack = stack;
    t_leaf_slot = &slot;
    slot.teb.store(th.teb, std::memory_order_release);
}

NativeServiceStack::NativeServiceStack() : previous_(t_leaf_slot->stack_top) {
    const size_t depth = t_native_depth++;
    // Callbacks must not re-enter the stack that is still running their caller.
    // A zero top tells the veneer to use its existing signal fallback.
    if (depth == t_nested_service_stacks.size() && depth < 16) {
        if (void* stack = allocate_leaf_stack()) t_nested_service_stacks.push_back(stack);
    }
    t_leaf_slot->stack_top = depth < t_nested_service_stacks.size()
        ? reinterpret_cast<u64>(t_nested_service_stacks[depth]) + kLeafStackBytes + kPage : 0;
}

NativeServiceStack::~NativeServiceStack() {
    t_leaf_slot->stack_top = previous_;
    --t_native_depth;
}

void unregister_win32k_leaf_stack() {
    auto* slot = std::exchange(t_leaf_slot, nullptr);
    if (!slot) return;
    slot->teb.store(0, std::memory_order_release);
    munmap(std::exchange(t_leaf_stack, nullptr), kLeafStackBytes + kPage);
    for (void* stack : t_nested_service_stacks) munmap(stack, kLeafStackBytes + kPage);
    t_nested_service_stacks.clear();
}

extern "C" __attribute__((visibility("hidden")))
u64 pn_win32k_try_leaf(ucontext_t* context, u64 fallback) {
    Thread* th = t_self;
    if (!th || th->control.load() ||
        th->in_call.load() || process().exiting.load()) return 0;
    const auto [number, nt] = find_direct_service(fallback);
    if (nt == DirectNt::None) return 0;
    u64* args = context->uc_mcontext.regs;
    StartupSyscall startup(number, true);
    if (nt == DirectNt::CallbackReturn) {
        if (th->callouts.empty()) return 0;
        startup.complete();
        return finish_native_callback(args[0], static_cast<u32>(args[1]), static_cast<NTSTATUS>(args[2]));
    }
    if (nt == DirectNt::Native) {
        if ((number & 0x1000) && !th->win32) return 0;
        dispatch_native_service(number, context);
        return 1;
    }
    if (nt == DirectNt::Poll || nt == DirectNt::FramedPoll) {
        if (!try_poll(*th, args[0], args[1], args[2], args[0])) return 0;
        startup.complete();
        static std::atomic<bool> announced{false};
        if (!announced.load(std::memory_order_relaxed) && !announced.exchange(true))
            PN_INFO("[nt] direct event polling active");
        // A framed EC stub must run its transition epilogue, even on a hit.
        return nt == DirectNt::FramedPoll ? 2 : 1;
    }
    if (nt != DirectNt::Win32kLeaf) {
        if (!try_query_registry(args, nt == DirectNt::QueryValue, args[0])) return 0;
        startup.complete();
        static std::atomic<bool> announced{false};
        if (!announced.load(std::memory_order_relaxed) && !announced.exchange(true))
            PN_INFO("[nt] direct ARM64 registry queries active");
        return 1;
    }
    if (!th->win32) return 0;
    if (!win32k::user_try_lock_for(number)) {
        if (!native_dispatch_enabled()) return 0;
        dispatch_native_service(number, context);
        return 1;
    }
    // The audited handlers use only these arguments and never replace the context.
    Call c{context, th};
    win32k::show_composition(true);
    args[0] = g_table[number].fn(c);
    win32k::user_unlock();
    startup.complete();
    static std::atomic<bool> announced[2]{};
    const bool callback = !th->callouts.empty();
    auto& reported = announced[callback];
    if (!reported.load(std::memory_order_relaxed) && !reported.exchange(true))
        PN_INFO("[win32k] direct ARM64 leaf dispatch active%s", callback ? " in a window callback" : "");
    return 1;
}
#endif

SyscallRegistration::SyscallRegistration(const char* name, Handler h) { registry()[name] = h; }

#ifdef __OHOS__
// Each direct veneer retains a fault/RET pair for a busy user lock or an
// unregistered thread. Only patch native exports whose SVC is followed by RET.
struct DirectLeafPatch {
    u64 site, fallback;
    u32 number, branch;
};

static std::vector<DirectLeafPatch> install_direct_leaves(BoundStubs& bindings, const Stubs& sites) {
    std::vector<std::pair<u64, DirectService>> leaves;
    for (const auto& site : sites) {
        const DirectNt kind = classify_direct_service(site.second);
        if (kind == DirectNt::None || (g_ec && kind != DirectNt::Poll)) continue;
        if (!AddressSpace::get().readable(site.first + 4, 4)) continue;
        const u32 next = *gp<u32>(site.first + 4);
        if (next == 0xD65F03C0)
            leaves.emplace_back(site.first, DirectService{site.second, kind});
        else if (g_ec && next == 0xF94003E9)
            // bind_ec_stubs already checked the corresponding transition prologue.
            leaves.emplace_back(site.first, DirectService{site.second, DirectNt::FramedPoll});
    }
    if (leaves.empty()) return {};

    constexpr u64 half_reach = 64ull << 20;
    const u64 first = leaves.front().first;
    const VmPlacement near{0, first > half_reach ? first - half_reach : 0, first + half_reach - 1};
    auto& vm = AddressSpace::get();
    u64 code = 0, bytes = align_up(leaves.size() * kVeneerSize, kPage);
    if (!nt_success(vm.allocate(code, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE, near))) return {};

    std::vector<DirectLeafPatch> branches;
    std::vector<DirectService> direct(leaves.size());
    for (size_t i = 0; i < leaves.size(); ++i) {
        const auto [site, service] = leaves[i];
        const u64 veneer = code + i * kVeneerSize;
        const i64 offset = static_cast<i64>(veneer) - static_cast<i64>(site);
        if (offset < -(1ll << 27) || offset >= (1ll << 27)) continue;
        // The instruction after the fallback trap is also the continuation
        // for a successful framed poll. Resume at the original PC + 4 so the
        // Windows stub restores its own stack and checks its transition state.
        const i64 resume = static_cast<i64>(site + 4) - static_cast<i64>(veneer + kVeneerFault + 4);
        if (resume < -(1ll << 27) || resume >= (1ll << 27)) continue;
        const u32 insns[] = {
            0x580000d0,  // ldr x16, address at +24
            0x10000071,  // adr x17, fault at +16
            0xd61f0200,  // br x16
            0xd503201f,  // nop
            syscall_trap_instruction(),
            service.kind == DirectNt::FramedPoll ? 0x14000000u | (static_cast<u32>(resume / 4) & 0x03ffffff) : 0xd65f03c0u,
        };
        std::memcpy(gp<void>(veneer), insns, sizeof(insns));
        *gp<u64>(veneer + 24) = reinterpret_cast<u64>(pn_win32k_leaf_entry);
        direct[i] = service;
        branches.push_back({site, veneer + kVeneerFault, service.number,
                            0x14000000 | (static_cast<u32>(offset / 4) & 0x03ffffff)});
    }
    __builtin___clear_cache(gp<char>(code), gp<char>(code + bytes));
    u32 old = 0;
    if (!nt_success(vm.protect(code, bytes, PAGE_EXECUTE_READ, old)) || branches.empty()) {
        u64 released = 0;
        vm.free(code, released, MEM_RELEASE);
        return {};
    }
    // A suspended EC syscall can resume (including after an APC) at the
    // instruction following the trap. The emulator must see native code.
    if (g_ec) ec_mark(code, bytes, true);
    bindings.veneer_base = code;
    bindings.direct = std::move(direct);
    return branches;
}

static void publish_stubs(size_t index, Stubs sites, const char* image_name) {
    if (sites.empty()) fatal("no compatible Windows NT service stubs in %s", image_name);
    std::sort(sites.begin(), sites.end());
    sites.erase(std::unique(sites.begin(), sites.end()), sites.end());
    auto& vm = AddressSpace::get();
    auto bindings = std::make_unique<BoundStubs>();
    const auto direct = leaf_enabled(index) ? install_direct_leaves(*bindings, sites) : std::vector<DirectLeafPatch>{};
    auto branch = direct.begin();
    for (auto i = sites.begin(); i != sites.end();) {
        u64 page = align_down(i->first, kPage), size = kPage;
        u32 original = 0, unused = 0;
        if (!nt_success(vm.protect(page, size, PAGE_READWRITE, original)))
            fatal("cannot prepare Windows NT stubs in %s", image_name);
        do {
            u32 instruction = syscall_trap_instruction();
            if (branch != direct.end() && branch->site == i->first)
                instruction = (branch++)->branch;
            *gp<u32>(i->first) = instruction;
            ++i;
        } while (i != sites.end() && i->first < page + kPage);
        auto* code = gp<char>(page);
        __builtin___clear_cache(code, code + kPage);
        if (!nt_success(vm.protect(page, size, original, unused)))
            fatal("cannot restore Windows NT stub protection in %s", image_name);
    }
    PN_INFO("[syscall] %s: %zu guest stubs prepared", image_name, sites.size());
    if (!direct.empty()) {
        for (const auto& leaf : direct) sites.emplace_back(leaf.fallback, leaf.number);
        std::sort(sites.begin(), sites.end());
        PN_INFO("[%s] prepared %zu direct ARM64 leaf stubs", index == 0 ? "nt" : "win32k", direct.size());
    }
    bindings->traps = std::move(sites);
    g_patched[index].store(bindings.release(), std::memory_order_release);
    if (!direct.empty()) leaf_stubs_ready.store(true, std::memory_order_release);
}

void note_child_write(u64 address, u64 size) {
    if (g_patched[0].load(std::memory_order_acquire)) return;
    std::lock_guard lk(child_stubs_mu);
    if (!child_exports.empty()) child_writes.note(address, size);
}

void finish_child_syscalls() {
    std::lock_guard lk(child_stubs_mu);
    if (child_exports.empty()) return;
    auto& vm = AddressSpace::get();
    auto unchanged = [&](const Stub& site) {
        return vm.readable(site.first, 4) && *gp<u32>(site.first) == (0xD4000001 | (site.second << 5));
    };
    // Keep the launcher's replacements intact. A copy can have been changed,
    // decommitted or freed before the first thread was allowed to run.
    std::erase_if(child_exports, [&](const Stub& site) { return !unchanged(site); });
    child_writes.visit(vm, [](u64 address, u32 number) {
        if (g_table[number].name) child_exports.emplace_back(address, number);
    });
    child_writes = {};
    publish_stubs(0, std::move(child_exports), "ntdll.dll");
}

void bind_wow64win_syscalls(u64 base, const ImageInfo& image) {
    constexpr size_t wow64win = 2;
    if (image.machine != IMAGE_FILE_MACHINE_ARM64 || g_patched[wow64win].load(std::memory_order_acquire)) return;

    // wow64win has its own ARM64 SVC/RET thunks rather than calling win32u
    // exports. Their service numbers are bound from the matching win32u.dll.
    Stubs sites;
    for (const auto& section : image.sections) {
        if (!(section.chars & 0x20000000) || (section.va & 3) || section.va >= image.size_of_image) continue;
        const u64 first = base + section.va;
        const u64 last = first + std::min({section.raw_size, section.vsize, image.size_of_image - section.va});
        for (u64 at = first; at + 8 <= last; at += 4) {
            const u32 insn = *gp<u32>(at);
            if ((insn & 0xFFE0001F) != 0xD4000001 || *gp<u32>(at + 4) != 0xD65F03C0) continue;
            const u32 number = insn >> 5 & 0xFFFF;
            if (number & 0x1000) sites.emplace_back(at, number);
        }
    }
    if (!sites.empty()) publish_stubs(wow64win, std::move(sites), "wow64win.dll");
}

static void bind_ec_stubs(u64 base, size_t index, const char* image_name) {
    Stubs sites;
    for (const auto& [start, end] : ec_code_ranges(base)) {
        for (u64 at = start; at + 8 <= end; at += 4) {
            const u32 insn = *gp<u32>(at);
            if ((insn & 0xFFE0001F) != 0xD4000001) continue;
            const u32 number = (insn >> 5) & 0xFFFF;
            if (!g_table[number].name) continue;
            const u32 next = *gp<u32>(at + 4);
            // ARM64EC can use a leaf SVC/RET stub or save a transition
            // frame before dispatching the service.
            const bool leaf = next == 0xD65F03C0;
            const bool framed = at >= start + 16 && next == 0xF94003E9 &&
                *gp<u32>(at - 4) == 0xF90003F0 && *gp<u32>(at - 16) == 0xD10043FF;
            if (leaf || framed) sites.emplace_back(at, number);
        }
    }
    publish_stubs(index, std::move(sites), image_name);
}

#endif

static void bind_arm64_view(u64 base, const char* image_name, [[maybe_unused]] bool patch, [[maybe_unused]] bool defer = false) {
#ifdef __OHOS__
    Stubs sites;
#endif
    int bound = 0, total = 0;
    pe_exports(base, [&](const char* name, u64 va) {
        const bool nt = name[0] == 'N' && name[1] == 't';
#ifdef __OHOS__
        const bool zw = name[0] == 'Z' && name[1] == 'w';
        if (!nt && !zw) return;
#else
        if (!nt) return;
#endif
        if (!AddressSpace::get().readable(va, sizeof(u32))) return;
        const u32 insn = *gp<u32>(va);
        if (!is_service_call(insn)) return;
        const u32 ssn = (insn >> 5) & 0xFFFF;
#ifdef __OHOS__
        if (patch) sites.emplace_back(va, ssn);
        if (!nt) return;
#endif
        ++total;
        auto it = registry().find(name);
        Slot& s = g_table[ssn];
        if (it != registry().end()) {
            s.name = it->first.c_str();
            s.fn = it->second;
            ++bound;
        } else if (!s.name) {
            g_names.emplace_back(name);
            s.name = g_names.back().c_str();
        }
    });
#ifdef __OHOS__
    if (!total) fatal("no ARM64 NT service stubs in %s", image_name);
    if (defer) child_exports = std::move(sites);  // before the session RPC thread starts
    else if (patch) publish_stubs(std::strcmp(image_name, "ntdll.dll") == 0 ? 0 : 1, std::move(sites), image_name);
#endif
    PN_INFO("[syscall] %s: %d services, %d implemented", image_name, total, bound);
}

void bind_syscalls(u64 base, const char* image_name, bool child) {
    static std::mutex bind_mu;
    std::lock_guard lk(bind_mu);
#ifdef __OHOS__
    const size_t index = std::strcmp(image_name, "ntdll.dll") == 0 ? 0 : 1;
    if (g_patched[index].load(std::memory_order_acquire)) return;
#endif
    if (!g_ec) {
        bind_arm64_view(base, image_name, true, child && !g_wow);
        return;
    }
    // The native view supplies the service numbers. Other threads must keep
    // their ARM64EC view while the temporary native image is inspected.
    {
        struct NativeImageView {
            const bool previous = std::exchange(t_arm64_view, true);
            ~NativeImageView() { t_arm64_view = previous; }
        } native_view;
        NTSTATUS status;
        const std::string name = image_name;
        auto sec = open_image_section(u"\\??\\C:\\Windows\\System32\\" + std::u16string(name.begin(), name.end()), status);
        u64 arm64 = 0;
        if (sec && nt_success(map_image(sec, arm64))) bind_arm64_view(arm64, image_name, false);
    }
#ifdef __OHOS__
    bind_ec_stubs(base, index, image_name);
#endif
}

u32 syscall_number(std::string_view name) {
    for (u32 n = 0; n < 0x10000; ++n)
        if (g_table[n].name && name == g_table[n].name) return n;
    fatal("ntdll.dll has no %s", std::string(name).c_str());
}

const char* syscall_name(u32 ssn) { return ssn < 0x10000 && g_table[ssn].name ? g_table[ssn].name : "?"; }

// ---- the last services called, for a report of what went wrong ----
namespace {
struct Recent {
    u32 ssn, tid, result;
    u64 a[4];
};
constexpr u32 kRecent = 1024;
Recent g_recent[kRecent];
std::atomic<u32> g_recent_at{0};
}  // namespace

void log_recent_syscalls(u32 count) {
    u32 end = g_recent_at.load();
    for (u32 i = end > count ? end - count : 0; i != end; ++i) {
        const Recent& r = g_recent[i % kRecent];
        logf("  %6u %s(%llx, %llx, %llx, %llx) -> %x", r.tid, syscall_name(r.ssn), (unsigned long long)r.a[0], (unsigned long long)r.a[1],
             (unsigned long long)r.a[2], (unsigned long long)r.a[3], r.result);
    }
}

// POCKETNT_COUNT=10 logs every that many seconds which services this process called most, and for how long.
static void count_call(u32 ssn, u64 ns) {
    struct Count { std::atomic<u32> calls; std::atomic<u64> ns; };
    static auto* all = new Count[0x10000]();
    static const u64 every = [] {
        const u64 s = std::strtoull(std::getenv("POCKETNT_COUNT"), nullptr, 10);
        return (s ? s : 10) * 1000000000ull;
    }();
    static std::atomic<u64> since{0};
    auto& n = all[ssn & 0xFFFF];
    n.calls.fetch_add(1, std::memory_order_relaxed);
    n.ns.fetch_add(ns, std::memory_order_relaxed);
    const u64 now = std::chrono::steady_clock::now().time_since_epoch().count();
    u64 from = since.load();
    if (!from) since.compare_exchange_strong(from, now);
    if (!from || now - from < every || !since.compare_exchange_strong(from, now)) return;
    std::vector<std::array<u64, 3>> top;
    u64 calls = 0;
    for (u32 i = 0; i < 0x10000; ++i)
        if (u32 k = all[i].calls.exchange(0)) top.push_back({k, all[i].ns.exchange(0), i}), calls += k;
    std::sort(top.rbegin(), top.rend());
    const double s = (now - from) / 1e9;
    std::string line;
    char b[96];
    for (size_t i = 0; i < top.size() && i < 16; ++i) {
        std::snprintf(b, sizeof(b), " %s %.0f/s %.1f us,", syscall_name(u32(top[i][2])), top[i][0] / s, top[i][1] / 1e3 / top[i][0]);
        line += b;
    }
    logf("[count] %.0f calls a second:%s faults: %.0f/s unaligned, %.0f/s memory, %.0f/s instructions", calls / s, line.c_str(),
         g_faults[0].exchange(0) / s, g_faults[1].exchange(0) / s, g_faults[2].exchange(0) / s);
}

#ifdef __OHOS__
struct ExplorerEvent {
    u64 began;
    u64 finished;
    u32 tid;
    u32 number;
    char name[48];
    u64 trapped;
    u64 dispatched;
    u64 resuming;
    u64 restored;
    ExplorerMessage message;
};

namespace {
constexpr u32 kTraceCapacity = 131072;
struct ExplorerTrace {
    char magic[8];
    u64 realtime;
    u64 monotonic;
    u32 claimed;
    u32 capacity;
    ExplorerEvent events[kTraceCapacity];
};

static_assert(offsetof(ExplorerTrace, events) == 32 && sizeof(ExplorerEvent) == 136);

std::atomic<ExplorerTrace*> active_explorer_trace{nullptr};

u64 timestamp(clockid_t clock) {
    timespec stamp{};
    clock_gettime(clock, &stamp);
    return u64(stamp.tv_sec) * 1000000000 + u64(stamp.tv_nsec);
}

ExplorerTrace* open_explorer_trace(const char* directory) {
    const std::string path = std::string(directory) + "/explorer-" + std::to_string(getpid()) + ".trace";
    const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return nullptr;
    void* mapping = MAP_FAILED;
    if (ftruncate(fd, sizeof(ExplorerTrace)) == 0)
        mapping = mmap(nullptr, sizeof(ExplorerTrace), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (mapping == MAP_FAILED) return nullptr;

    auto* trace = new (mapping) ExplorerTrace;
    std::memcpy(trace->magic, "PNTEXPL3", sizeof(trace->magic));
    trace->realtime = timestamp(CLOCK_REALTIME);
    trace->monotonic = timestamp(CLOCK_MONOTONIC);
    trace->claimed = 0;
    trace->capacity = kTraceCapacity;
    logf("[profile] Explorer system calls are recorded in explorer-%d.trace", getpid());
    return trace;
}

ExplorerTrace* armed_explorer_trace(const char* directory) {
    static const bool explorer = [] {
        const auto& image = process().image_path;
        const size_t slash = image.find_last_of(u'\\');
        return slash != std::u16string::npos && upcase(image.substr(slash + 1)) == u"EXPLORER.EXE";
    }();
    if (!explorer) return nullptr;

    if (auto* trace = active_explorer_trace.load(std::memory_order_acquire)) return trace;

    static std::atomic<u64> next_check{0};
    u64 check = next_check.load(std::memory_order_relaxed);
    const u64 now = timestamp(CLOCK_MONOTONIC);
    if (now < check || !next_check.compare_exchange_strong(check, now + 50000000, std::memory_order_relaxed))
        return nullptr;

    static const std::string marker = std::string(directory) + "/trace.explorer";
    const int fd = open(marker.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return nullptr;
    char mode = 0;
    const ssize_t count = read(fd, &mode, 1);
    close(fd);
    if (count != 1 || mode != '2') return nullptr;

    static ExplorerTrace* trace = open_explorer_trace(directory);
    active_explorer_trace.store(trace, std::memory_order_release);
    return trace;
}

class ExplorerCall {
public:
    ExplorerCall(u32 ssn, const char* name, Call& c) {
        static const char* directory = std::getenv("HONDOWS_EXPLORER_TRACE_DIR");
        if (!directory || !c.th || process().image_path.empty()) return;
        ExplorerTrace* trace = armed_explorer_trace(directory);
        if (!trace) return;
        const u32 index = __atomic_fetch_add(&trace->claimed, 1u, __ATOMIC_RELAXED);
        if (index >= trace->capacity) return;
        event = &trace->events[index];
        event->tid = static_cast<u32>(c.th->tid);
        event->number = ssn;
        if (name) std::strncpy(event->name, name, sizeof(event->name) - 1);
        if (name && std::strcmp(name, "NtUserMessageCall") == 0) {
            event->message = {c.arg32(1), c.arg32(5), 0, 0, 0};
            c.explorer_message = &event->message;
        }
        __atomic_store_n(&event->began, timestamp(CLOCK_MONOTONIC), __ATOMIC_RELEASE);
    }

    ExplorerEvent* sample() const { return event; }

    ~ExplorerCall() {
        if (event)
            __atomic_store_n(&event->finished, timestamp(CLOCK_MONOTONIC), __ATOMIC_RELEASE);
    }

private:
    ExplorerEvent* event = nullptr;
};
}

u64 explorer_trace_time() {
    return active_explorer_trace.load(std::memory_order_relaxed) ? timestamp(CLOCK_MONOTONIC) : 0;
}

void trace_explorer_bridge(ExplorerEvent* event, u64 trapped, u64 dispatched, u64 resuming) {
    if (!event || !trapped || !resuming) return;
    event->trapped = trapped;
    event->dispatched = dispatched;
    event->resuming = resuming;
    __atomic_store_n(&event->restored, timestamp(CLOCK_MONOTONIC), __ATOMIC_RELEASE);
}
#endif

// The entry and return can be separated by other threads or nested callbacks.
// Keep arguments out of this stream. A return value is not always an NTSTATUS.
enum class NtTrace { Off, Errors, All };

static NtTrace nt_trace_mode() {
    const char* mode = std::getenv("POCKETNT_NTTRACE");
    if (mode && !std::strcmp(mode, "all")) return NtTrace::All;
    if (mode && !std::strcmp(mode, "errors")) return NtTrace::Errors;
    return NtTrace::Off;
}

void dispatch_syscall(u32 ssn, Call& c, [[maybe_unused]] ExplorerEvent** sample, bool direct) {
    StartupSyscall startup(ssn, direct);
    const Slot& s = g_table[ssn & 0xFFFF];
    static const NtTrace mode = nt_trace_mode();
    const bool trace_nt = mode != NtTrace::Off && !(ssn & 0x1000) && log_details();
    static std::atomic<u64> sequence{0};
    unsigned long long id = 0, tid = 0;
    if (trace_nt) {
        id = sequence.fetch_add(1, std::memory_order_relaxed) + 1;
        tid = c.th ? c.th->tid : 0;
        if (mode == NtTrace::All)
            logf("[nt1] %d %llu %llu %04x %s enter", getpid(), tid, id, ssn, syscall_name(ssn));
    }
#ifdef __OHOS__
    ExplorerCall trace(ssn, s.name, c);
    if (sample) *sample = trace.sample();
#endif
    u64 r;
    // A thread becomes a GUI thread on its first win32k call.
    // One lock guards win32k's state, for the length of a service (graphics kernel calls apart).
    bool user = (ssn & 0x1000) && !(s.name && std::strncmp(s.name, "NtGdiDdDDI", 10) == 0);
    // Windows code never runs with the user lock held; if it did, the desktop would soon stop.
    if (win32k::user_lock_held()) {
        logf("[session] thread %d came into %s with the user lock", gettid(), syscall_name(ssn));
        win32k::user_unlock_all();
    }
    if (ssn & 0x1000) win32k::show_composition(true);
    if (user) {
        if (c.th && !c.th->win32) win32k::thread_attach(c);
#ifdef __OHOS__
        ExplorerMessageTimer lock_time(c, &ExplorerMessage::user_lock);
#endif
        win32k::user_lock_for(ssn);
        // What a service draws on a window comes after a frame that was presented to it before and that the GPU still draws.
        if (win32k::frame_coming(c, s.name)) win32k::user_unlock(), win32k::frames_shown(), win32k::user_lock_for(ssn);
    }
    if (s.fn) {
        if (g_verbose >= 2) {
            logf("[%llu] %s(%llx, %llx, %llx, %llx, %llx, %llx)", static_cast<unsigned long long>(c.th ? c.th->tid : 0),
                 s.name, (unsigned long long)c.arg(0), (unsigned long long)c.arg(1), (unsigned long long)c.arg(2),
                 (unsigned long long)c.arg(3), (unsigned long long)c.arg(4), (unsigned long long)c.arg(5));
            // POCKETNT_STACK=NtSomething logs who calls that service.
            static const char* stack = std::getenv("POCKETNT_STACK");
            if (stack && std::strcmp(stack, s.name) == 0) dump_state(c.uc, 0);
        }
        Recent* recent = nullptr;
        if (g_verbose >= 1) {
            recent = &g_recent[g_recent_at.fetch_add(1) % kRecent];
            *recent = {ssn, static_cast<u32>(c.th ? c.th->tid : 0), 0x103, {c.arg(0), c.arg(1), c.arg(2), c.arg(3)}};
        }
        // POCKETNT_SLOW=300 logs the services that take that many milliseconds, and who called them.
        static const u64 slow = std::getenv("POCKETNT_SLOW") ? std::strtoull(std::getenv("POCKETNT_SLOW"), nullptr, 10) : 0;
        static const bool count = std::getenv("POCKETNT_COUNT") != nullptr;
        u64 args[4]{};
        std::chrono::steady_clock::time_point began;
        if (slow || count) {
            for (int i = 0; i < 4; ++i) args[i] = c.arg(i);
            began = std::chrono::steady_clock::now();
        }
        static const bool trace_startup_process = startup_services_enabled() &&
            (startup_program(process().image_path, process().command_line) ||
             startup_image_is(process().image_path, u"pntshell.exe"));
        const bool initial_loader = startup_initial_loader.has_value();
        StartupSpan startup_service(initial_loader ? "loader-service" : "slow-service", trace_startup_process, s.name);
        const u32 bad_before = c.th ? std::exchange(c.th->bad_pointer, 0) : 0;  // of the service that called back to here
        try {
            r = s.fn(c);
        } catch (const std::exception& e) {  // a length that cannot be
            PN_INFO("[syscall] %s: %s", s.name, e.what());
            r = (ssn & 0x1000) ? 0 : st::ACCESS_VIOLATION;
        }
        if (c.th && std::exchange(c.th->bad_pointer, bad_before) && !c.replaced) {
            PN_INFO("[syscall] %s: access violation", s.name);
            r = (ssn & 0x1000) ? 0 : st::ACCESS_VIOLATION;
        }
        startup_service.finish(initial_loader ? 0 : 5000000);
        if (count) count_call(ssn, (std::chrono::steady_clock::now() - began).count());
        if (slow) {
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
            if (u64(ms) >= slow)
                logf("[slow] %llu: %s(%llx, %llx, %llx, %llx) took %lld ms -> %x from%s", (unsigned long long)(c.th ? c.th->tid : 0), s.name, (unsigned long long)args[0],
                     (unsigned long long)args[1], (unsigned long long)args[2], (unsigned long long)args[3], static_cast<long long>(ms), static_cast<u32>(r), cpu_callers(c.uc, 16).c_str());
        }
        if (user && win32k::watched_pixel_changed()) {
            logf("[watch] %s(%llx, %llx, %llx, %llx, %llx) by %llu", s.name, (unsigned long long)c.arg(0), (unsigned long long)c.arg(1),
                 (unsigned long long)c.arg(2), (unsigned long long)c.arg(3), (unsigned long long)c.arg(4), (unsigned long long)c.th->tid);
            dump_state(c.uc, 0);
        }
        if (recent) recent->result = static_cast<u32>(r);
        if (static_cast<NTSTATUS>(r) == st::ACCESS_DENIED && !(ssn & 0x1000)) PN_INFO("[syscall] %s: access denied", s.name);
        if (g_verbose >= 2 && !c.replaced) logf("    -> %08llx", (unsigned long long)r);
        if (g_verbose >= 3 && !(ssn & 0x1000) && !nt_success(static_cast<NTSTATUS>(r))) {
            logf("    from%s", cpu_callers(c.uc, 16).c_str());
        }
    } else {
        // A program may ask many times a second: a few lines of each say it all.
        static std::atomic<u8> said[0x2000];
        if (g_verbose >= 2 || said[ssn & 0x1FFF].load(std::memory_order_relaxed) < 3) {
            said[ssn & 0x1FFF].fetch_add(1, std::memory_order_relaxed);
            PN_INFO("[syscall] %s (0x%x) is not implemented (%llx, %llx, %llx, %llx)", s.name ? s.name : "unknown service",
                    ssn, (unsigned long long)c.arg(0), (unsigned long long)c.arg(1), (unsigned long long)c.arg(2),
                    (unsigned long long)c.arg(3));
        }
        // win32k services return BOOLs, handles and counts: 0 is their failure.
        r = (ssn & 0x1000) ? 0 : st::NOT_IMPLEMENTED;
    }
    if (user) win32k::user_unlock();
    if (trace_nt && (mode == NtTrace::All || (!c.replaced && (!s.fn || (u32(r) >> 30) == 3)))) {
        if (c.replaced)
            logf("[nt1] %d %llu %llu %04x %s replaced", getpid(), tid, id, ssn, syscall_name(ssn));
        else
            logf("[nt1] %d %llu %llu %04x %s %s %08x", getpid(), tid, id, ssn, syscall_name(ssn),
                 s.fn ? "return" : "missing", u32(r));
    }
    if (!c.replaced) c.x(0) = r;
    startup.complete();
}

}  // namespace pn
