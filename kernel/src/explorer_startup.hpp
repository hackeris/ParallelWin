// Opt-in timings for the first normal Explorer window in each session.
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <ctime>
#include <optional>
#include <string_view>
#include <sys/resource.h>
#include <unistd.h>

#include "log.hpp"
#include "nt.hpp"

namespace pn {

inline bool startup_trace_enabled() {
    static const bool enabled = std::getenv("POCKETNT_EXPLORER_STARTUP") != nullptr;
    return enabled;
}

inline bool startup_image_is(std::u16string_view path, std::u16string_view name) {
    if (!startup_trace_enabled()) return false;
    path.remove_prefix(path.find_last_of(u"\\/") + 1);
    return std::equal(path.begin(), path.end(), name.begin(), name.end(), [](char16_t a, char16_t b) {
        return (a >= u'A' && a <= u'Z' ? a + (u'a' - u'A') : a) == b;
    });
}

inline bool startup_explorer(std::u16string_view path) { return startup_image_is(path, u"explorer.exe"); }

inline const char* startup_program(std::u16string_view path, std::u16string_view cmdline) {
    if (startup_explorer(path)) return "explorer.exe";
    if (startup_image_is(path, u"rundll32.exe") && cmdline.find(u"SHCreateLocalServerRunDll") != cmdline.npos)
        return "rundll32.exe";
    if (startup_image_is(path, u"sc.exe") && cmdline.find(u"LanmanWorkstation") != cmdline.npos)
        return "sc.exe";
    return nullptr;
}

inline u64 startup_clock(clockid_t clock) {
    timespec time{};
    return clock_gettime(clock, &time) ? 0 : u64(time.tv_sec) * 1000000000 + time.tv_nsec;
}

class StartupSpan {
public:
    StartupSpan(const char* phase, bool enabled, std::string_view detail = {})
        : phase_(phase), detail_(detail), real_(enabled ? startup_clock(CLOCK_REALTIME) : 0),
          wall_(enabled ? startup_clock(CLOCK_MONOTONIC) : 0),
          cpu_(enabled ? startup_clock(CLOCK_THREAD_CPUTIME_ID) : 0) {}
    ~StartupSpan() { finish(); }
    StartupSpan(const StartupSpan&) = delete;
    void finish(u64 minimum = 0) {
        if (!real_) return;
        const u64 wall = startup_clock(CLOCK_MONOTONIC) - wall_;
        if (wall < minimum) {
            real_ = 0;
            return;
        }
        const u64 cpu_end = startup_clock(CLOCK_THREAD_CPUTIME_ID);
        logf("[explorer-phase] %s %d %d %d %llu %llu %llu %.*s", phase_, getpid(), gettid(), child_,
             static_cast<unsigned long long>(real_), static_cast<unsigned long long>(wall),
             static_cast<unsigned long long>(cpu_ && cpu_end >= cpu_ ? cpu_end - cpu_ : 0),
             static_cast<int>(detail_.size()), detail_.empty() ? "" : detail_.data());
        real_ = 0;
    }
    u64 start_time() const { return real_; }
    void child(int pid) { child_ = pid; }
private:
    const char* phase_;
    std::string_view detail_;
    int child_ = 0;
    u64 real_, wall_, cpu_;
};

inline bool startup_services_enabled() {
    static const bool enabled = std::getenv("POCKETNT_EXPLORER_STARTUP_SERVICES") != nullptr;
    return enabled && startup_trace_enabled();
}

inline thread_local std::optional<StartupSpan> startup_initial_loader;

inline void startup_usage_checkpoint(const char* label) {
    const u64 stamp = startup_clock(CLOCK_REALTIME);
    const u64 wall = startup_clock(CLOCK_MONOTONIC);
    rusage process{}, thread{};
    const bool have_process = getrusage(RUSAGE_SELF, &process) == 0;
    const bool have_thread = getrusage(RUSAGE_THREAD, &thread) == 0;
    const auto ns = [](bool valid, timeval time) {
        return valid ? 1000000000ll * time.tv_sec + 1000ll * time.tv_usec : -1ll;
    };
    logf("[explorer-usage] %s %d %d %llu %llu %lld %lld %lld %lld %ld %ld %ld %ld",
         label, getpid(), gettid(), static_cast<unsigned long long>(stamp), static_cast<unsigned long long>(wall),
         ns(have_process, process.ru_utime), ns(have_process, process.ru_stime),
         ns(have_thread, thread.ru_utime), ns(have_thread, thread.ru_stime),
         have_process ? process.ru_minflt : -1L, have_process ? process.ru_majflt : -1L,
         have_thread ? thread.ru_nvcsw : -1L, have_thread ? thread.ru_nivcsw : -1L);
}

constexpr u32 kStartupServices = 0x2000;
struct StartupCounters {
    struct Entry {
        std::atomic<u64> calls{}, samples{}, elapsed{};
    };
    Entry entry[2][kStartupServices];
};
inline std::atomic<StartupCounters*> startup_counters{nullptr};
inline bool startup_counting() { return startup_counters.load(std::memory_order_relaxed) != nullptr; }

inline void startup_count_begin() {
    startup_counters.store(new StartupCounters, std::memory_order_release);
}

class StartupSyscall {
public:
    StartupSyscall(u32 number, bool direct) : direct_(direct) {
        auto* counters = startup_counters.load(std::memory_order_acquire);
        if (!counters || number >= kStartupServices) return;
        entry_ = &counters->entry[direct][number];
        if (!direct) entry_->calls.fetch_add(1, std::memory_order_relaxed);
        static thread_local u32 sequence = 0;
        if (++sequence % 67 == 0) begin_ = startup_clock(CLOCK_MONOTONIC);
    }
    void complete() {
        if (!entry_) return;
        if (direct_) entry_->calls.fetch_add(1, std::memory_order_relaxed);
        if (begin_) {
            entry_->elapsed.fetch_add(startup_clock(CLOCK_MONOTONIC) - begin_, std::memory_order_relaxed);
            entry_->samples.fetch_add(1, std::memory_order_relaxed);
        }
    }
private:
    StartupCounters::Entry* entry_ = nullptr;
    u64 begin_ = 0;
    bool direct_;
};

inline void startup_count_report(const char* (*name)(u32)) {
    // Readers inside an in-progress system call can still hold this process-lifetime buffer.
    auto* counters = startup_counters.exchange(nullptr);
    if (!counters) return;
    for (size_t path = 0; path < 2; ++path) {
        for (u32 number = 0; number < kStartupServices; ++number) {
            auto& entry = counters->entry[path][number];
            const u64 calls = entry.calls.load(std::memory_order_relaxed);
            if (!calls) continue;
            logf("[explorer-call] %d %s %s %llu %llu %llu", getpid(), path ? "direct" : "trap", name(number),
                 static_cast<unsigned long long>(calls),
                 static_cast<unsigned long long>(entry.samples.load()),
                 static_cast<unsigned long long>(entry.elapsed.load()));
        }
    }
}

}  // namespace pn
