#include "image_template.hpp"

#ifdef __OHOS__

#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <vector>

#include "image.hpp"
#include "vm.hpp"

namespace pn {

namespace {

struct FileStamp {
    dev_t device;
    ino_t inode;
    off_t size;
    time_t ctime_seconds;
    long ctime_nanos;
    bool operator==(const FileStamp&) const = default;
};

bool file_stamp(int fd, FileStamp& stamp) {
    struct stat info{};
    if (fstat(fd, &info) < 0 || !S_ISREG(info.st_mode) || info.st_size < 0) return false;
    stamp = {info.st_dev, info.st_ino, info.st_size, info.st_ctim.tv_sec, info.st_ctim.tv_nsec};
    return true;
}

bool source_settled(const FileStamp& stamp) {
    timespec cutoff;
    if (clock_gettime(CLOCK_REALTIME, &cutoff) != 0) return false;
    // Rewrites within the same filesystem clock tick can carry the same ctime.
    constexpr long kSettleNanos = 50'000'000;
    cutoff.tv_nsec -= kSettleNanos;
    if (cutoff.tv_nsec < 0) {
        --cutoff.tv_sec;
        cutoff.tv_nsec += 1'000'000'000;
    }
    return stamp.ctime_seconds < cutoff.tv_sec ||
           (stamp.ctime_seconds == cutoff.tv_sec && stamp.ctime_nanos <= cutoff.tv_nsec);
}

struct ImageTemplate {
    FileStamp stamp;
    u32 bytes;
    u8* reservation;
    std::vector<ImageCopyRange> ranges;
    int fd = -1;
    size_t range = 0;
    u32 copied = 0;
    bool adopted = false;

    ImageTemplate(FileStamp file, u32 size, u8* memory, std::span<const ImageCopyRange> plan, int source)
        : stamp(file), bytes(size), reservation(memory), ranges(plan.begin(), plan.end()), fd(source) {}
    ImageTemplate(const ImageTemplate&) = delete;
    ~ImageTemplate() {
        if (fd >= 0) close(fd);
        if (adopted) {
            munmap(reservation, kPage);
            munmap(image() + bytes, kPage);
        } else {
            munmap(reservation, bytes + 2 * kPage);
        }
    }
    u8* image() const { return reservation + kPage; }
    bool matches(FileStamp file, u32 size, std::span<const ImageCopyRange> plan) const {
        return stamp == file && bytes == size && std::equal(ranges.begin(), ranges.end(), plan.begin(), plan.end());
    }
};

std::deque<std::unique_ptr<ImageTemplate>> pending;
std::vector<std::unique_ptr<ImageTemplate>> ready;
// Only the fork server adds images. A worker consumes its own inherited views.
std::mutex use_mu;
size_t reserved;

}  // namespace

bool image_templates_enabled() {
    static const bool enabled = [] {
        const char* flag = std::getenv("POCKETNT_INHERITED_IMAGES");
        return flag && *flag == '1';
    }();
    return enabled;
}

bool inplace_image_templates_enabled() {
    static const bool enabled = std::getenv("POCKETNT_INPLACE_IMAGE_TEMPLATES") != nullptr;
    return enabled;
}

bool image_template_code_synchronized() {
#ifdef __aarch64__
    static const bool enabled = [] {
        if (!std::getenv("POCKETNT_SYNC_IMAGE_TEMPLATES")) return false;
        u64 ctr;
        asm volatile("mrs %0, ctr_el0" : "=r"(ctr));
        // Only PIPT instruction caches can reuse the synchronization at a different virtual address.
        return ((ctr >> 14) & 3) == 3;
    }();
    return enabled;
#else
    return false;
#endif
}

bool queue_image_template(int fd, u32 bytes, std::span<const ImageCopyRange> ranges) {
    constexpr size_t kBudget = 128 << 20;
    if (!image_templates_enabled() || bytes < kImageTemplateMinBytes || bytes > kImageTemplateMaxBytes ||
        bytes % kPage || ranges.empty() || ranges.size() > kImageTemplateMaxRanges ||
        reserved + bytes > kBudget || pending.size() >= 8) return false;
    FileStamp stamp;
    if (!file_stamp(fd, stamp) || !source_settled(stamp)) return false;
    for (const auto& range : ranges) {
        if (!range.length || u64(range.target_offset) + range.length > bytes ||
            u64(range.file_offset) + range.length > u64(stamp.size)) return false;
    }
    const auto matches = [&](const auto& entry) { return entry->matches(stamp, bytes, ranges); };
    if (std::any_of(ready.begin(), ready.end(), matches) || std::any_of(pending.begin(), pending.end(), matches)) return false;

    // Guard pages keep the load area a distinct VMA. An in-place image
    // must also satisfy the Windows allocation granularity.
    const size_t len = bytes + 2 * kPage;
    const size_t extra = inplace_image_templates_enabled() ? kAllocationGranularity : 0;
    void* memory = mmap(nullptr, len + extra, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) return false;
    auto* const begin = static_cast<u8*>(memory);
    auto* reservation = begin;
    if (extra) {
        reservation = gp<u8>(align_up(reinterpret_cast<u64>(begin) + kPage, kAllocationGranularity) - kPage);
        if (reservation > begin) munmap(begin, reservation - begin);
        if (reservation + len < begin + len + extra)
            munmap(reservation + len, begin + len + extra - (reservation + len));
    }
    if (mprotect(reservation + kPage, bytes, PROT_READ | PROT_WRITE) != 0) {
        munmap(reservation, len);
        return false;
    }
    pending.push_back(std::make_unique<ImageTemplate>(stamp, bytes, reservation, ranges, fd));
    reserved += bytes;
    return true;
}

bool image_templates_pending() { return !pending.empty(); }

void load_image_template_chunk() {
    constexpr u32 kChunk = 256 << 10;
    auto& job = *pending.front();
    const auto& range = job.ranges[job.range];
    const u32 length = std::min(kChunk, range.length - job.copied);
    auto* target = job.image() + range.target_offset + job.copied;
    if (read_image_bytes(job.fd, target, length, u64(range.file_offset) + job.copied)) {
        if (range.executable && image_template_code_synchronized())
            __builtin___clear_cache(reinterpret_cast<char*>(target), reinterpret_cast<char*>(target) + length);
        job.copied += length;
        if (job.copied < range.length) return;
        job.copied = 0;
        if (++job.range < job.ranges.size()) return;
        FileStamp after;
        if (file_stamp(job.fd, after) && after == job.stamp && mprotect(job.image(), job.bytes, PROT_READ) == 0) {
            close(job.fd);
            job.fd = -1;
            ready.push_back(std::move(pending.front()));
            pending.pop_front();
            return;
        }
    }
    reserved -= job.bytes;
    pending.pop_front();
}

void discard_pending_image_templates() { pending.clear(); }

static std::unique_ptr<ImageTemplate> take_template(int fd, u32 bytes, std::span<const ImageCopyRange> ranges) {
    std::lock_guard lock(use_mu);
    if (ready.empty()) return {};
    FileStamp stamp;
    if (!file_stamp(fd, stamp)) return {};
    const auto entry = std::find_if(ready.begin(), ready.end(),
                                    [&](const auto& candidate) { return candidate->matches(stamp, bytes, ranges); });
    if (entry == ready.end()) return {};
    auto image = std::move(*entry);
    ready.erase(entry);
    return image;
}

bool adopt_image_template(const std::shared_ptr<Section>& section, u32 bytes,
                          std::span<const ImageCopyRange> ranges, u64& base) {
    auto image = take_template(section->fd, bytes, ranges);
    if (!image) return false;
    const u64 candidate = reinterpret_cast<u64>(image->image());
    if (!AddressSpace::get().adopt_image_layout(candidate, bytes, section)) {
        std::lock_guard lock(use_mu);
        ready.push_back(std::move(image));
        return false;
    }
    image->adopted = true;
    base = candidate;
    return true;
}

NTSTATUS use_image_template(int fd, u64 at, u32 bytes, std::span<const ImageCopyRange> ranges,
                            bool& moved, bool cached_code) {
    moved = false;
    auto image = take_template(fd, bytes, ranges);
    return image ? AddressSpace::get().replace_image_layout(at, bytes, image->image(), moved, cached_code)
                 : st::SUCCESS;
}

}  // namespace pn

#endif
