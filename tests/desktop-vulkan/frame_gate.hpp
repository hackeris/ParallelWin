#pragma once

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

namespace desktop_probe {
// The first page is CPU-only. The shader descriptor starts at byte 4096.
constexpr size_t reader_offset = 3584;

inline uint32_t* reader(void* frame)
{
    return reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(frame) + reader_offset);
}

inline void end_read(void* frame)
{
    auto* flag = reader(frame);
    __atomic_store_n(flag, 0, __ATOMIC_SEQ_CST);
    syscall(SYS_futex, flag, FUTEX_WAKE, 1, nullptr, nullptr, 0);
}

// A single queue reads the frame. The compositor and direct writers
// serialize on USER. Claim the frame before re-checking its sequence.
inline bool begin_read(void* frame, uint64_t sequence, bool (*stable)(uint64_t))
{
    if (__atomic_exchange_n(reader(frame), 1, __ATOMIC_SEQ_CST)) return false;
    if (stable(sequence)) return true;
    end_read(frame);
    return false;
}

inline void begin_write(void* frame, uint64_t* epoch)
{
    __atomic_fetch_or(epoch, 1, __ATOMIC_SEQ_CST);
    auto* flag = reader(frame);
    const timespec retry{0, 5000000};
    while (__atomic_load_n(flag, __ATOMIC_SEQ_CST)) {
        // A timeout only means "check again". Never reuse memory while a
        // submitted GPU read still owns it, even if the frame is very late.
        if (syscall(SYS_futex, flag, FUTEX_WAIT, 1, &retry, nullptr, 0) < 0 &&
            errno != EAGAIN && errno != EINTR && errno != ETIMEDOUT) {
            const timespec pause{0, 50000};
            nanosleep(&pause, nullptr);
        }
    }
}
}  // namespace desktop_probe
