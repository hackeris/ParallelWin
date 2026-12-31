// A single staging frame for the synchronous PNVK transport. win32k owns the
// size of the memfd, and holds the query lock from reserve to the final blit.
// Its mapping of the guest command ring does not include this extra region.
#pragma once

#include <sys/mman.h>
#include <unistd.h>

#include "vk_protocol.hpp"

namespace pntvk {

class FrameMap {
    // Keep the offset aligned even on hosts with large pages.
    static constexpr off_t offset = (kHeaderBytes + kRingSize + 65535u) & ~65535u;
    size_t capacity_ = 0;

public:
    int fd = -1;  // borrowed from the control channel's owner
    void* data = nullptr;

    FrameMap() = default;
    FrameMap(const FrameMap&) = delete;
    FrameMap& operator=(const FrameMap&) = delete;
    ~FrameMap() { reset(); }

    void reset(bool trim = false) {
        if (data) munmap(data, capacity_);
        capacity_ = 0;
        data = nullptr;
        if (trim && fd >= 0) {
            // The file can safely stay at its high-water mark if trimming fails.
            [[maybe_unused]] int rc = ftruncate(fd, kHeaderBytes + kRingSize);
        }
    }

    bool reserve(const PresentFrameReq& frame, bool producer) {
        const size_t bytes = frame.bytes();
        if (!bytes || fd < 0) return false;
        if (bytes <= capacity_) return true;
        if (!producer && ftruncate(fd, offset + bytes)) return false;
        void* map = mmap(nullptr, bytes, producer ? PROT_READ | PROT_WRITE : PROT_READ, MAP_SHARED, fd, offset);
        if (map == MAP_FAILED) return false;
        reset();
        data = map;
        capacity_ = bytes;
        return true;
    }
};

}  // namespace pntvk
