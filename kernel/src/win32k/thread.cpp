// GUI threads: what a thread gets on its first win32k call, and thread state queries.
#include <mutex>
#include <utility>

#include "../log.hpp"
#include "../syscall.hpp"
#include "internal.hpp"
#include "keyboard.hpp"
#include "win32k.hpp"
#include "window.hpp"

namespace pn::win32k {

void show_composition(bool on) {
    static thread_local bool hidden = false;
    if (on != hidden || !t_self || !t_self->win32) return;
    hidden = !on;
    *gp<u64>(t_self->teb + ci::Teb + ci::pDeskInfo) = desktop_info(on);
}

// This belongs to user32's automatic IME window. Text committed by the
// host is delivered through the normal keyboard path, like other characters.
static bool disable_process_ime = false;  // protected by the user lock
static void disable_ime(Thread& th) {
    constexpr u32 kDisableIme = 0x04000000;  // TIF_DISABLEIME
    __atomic_fetch_or(gp<u32>(th.teb + ci::Teb + ci::dwTIFlags), kDisableIme, __ATOMIC_RELAXED);
}

NTSYS(NtUserDisableThreadIme) {
    const u32 tid = c.arg32(0);
    if (tid == 0xffffffff) {
        disable_process_ime = true;
        for (auto& th : live_threads())
            if (!th->remote && th->teb) disable_ime(*th);
    } else if (!tid || (c.th && tid == c.th->tid)) {
        if (!c.th || !c.th->teb) return 0;
        disable_ime(*c.th);
    } else {
        auto th = find_thread(tid);
        if (!th || th->remote || !th->teb) {
            set_last_error(c, 1444);  // ERROR_INVALID_THREAD_ID
            return 0;
        }
        disable_ime(*th);
    }
    return 1;
}

void thread_attach(Call& c) {
    Thread* th = c.th;
    if (!th || th->win32) return;
    auto* t = new W32Thread;
    t->tid = static_cast<u32>(th->tid);
    t->teb = th->teb;
    th->win32 = t;
    // TEB->Win32ThreadInfo: user32 tests it to know the thread is a GUI thread and compares
    // it with the owner of handle entries, which here is the thread id.
    *gp<u64>(th->teb + 0x78) = t->tid;
    u64 cinfo = th->teb + ci::Teb;
    *gp<u64>(cinfo + ci::ulClientDelta) = 0;
    const u32 version = program_version();
    *gp<u32>(cinfo + ci::dwExpWinVer) = version;
    if (version < 0x600) *gp<u32>(cinfo + ci::dwCompatFlags2) |= 1u << 29;
    PN_INFO("[win32k] thread %u is a GUI thread", t->tid);
    {
        // Before the service that made this a GUI thread takes the lock: all threads of all processes share these.
        UserGuard g;
        if (disable_process_ime) disable_ime(*th);
        static bool found = false;
        if (g_wow && !std::exchange(found, true)) find_narrow_procedures();
        *gp<u64>(cinfo + ci::pDeskInfo) = desktop_info();
        queue_of(t->tid);
        desktop();  // user32 reads GetDesktopWindow from the desktop information
    }
    // user32 finishes its side of the conversion (ClientThreadSetup).
    u64 peb = *gp<u64>(th->teb + 0x60);
    // A program with windows finds the visual style in place, as after a logon.
    static std::once_flag once;
    if (*gp<u32>(peb + 0x128) == 2 /*IMAGE_SUBSYSTEM_WINDOWS_GUI*/) std::call_once(once, want_theme);
    const u64 callbacks = __atomic_load_n(gp<u64>(peb + kUserSharedInfoSlot), __ATOMIC_ACQUIRE);
    if (callbacks && !(callbacks & kUserSharedInfoTag)) {
        NTSTATUS s = user_callback(c, CB_ClientThreadSetup, nullptr, 0);
        if (!nt_success(s)) PN_INFO("[win32k] ClientThreadSetup failed: 0x%x", s);
    }
}

W32Thread& w32(Call& c) {
    if (!c.th->win32) thread_attach(c);
    auto& t = *static_cast<W32Thread*>(c.th->win32);
    update_hooks(t);
    return t;
}

// NtUserGetThreadState(Routine)
NTSYS(NtUserGetThreadState) { return thread_state(c, c.arg32(0)); }

}  // namespace pn::win32k
