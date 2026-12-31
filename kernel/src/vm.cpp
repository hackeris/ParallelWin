#include "vm.hpp"

#include "explorer_startup.hpp"

#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>

#include "file.hpp"
#include "image.hpp"
#include "image_template.hpp"
#include "log.hpp"
#include "oldcpu.hpp"
#include "oldlinux.hpp"

namespace pn {

AddressSpace& AddressSpace::get() {
    static AddressSpace as;
    return as;
}

bool valid_protection(u32 prot) {
    u32 base = prot & 0xFF;
    // Exactly one base protection bit.
    return base && !(base & (base - 1)) && !(prot & ~0x7FFu);
}

// PAGE_TARGETS_INVALID and PAGE_TARGETS_NO_UPDATE, one bit: which addresses of code indirect calls may go to. Programs
// that write code pass it (V8 does); no process here has that guard. 0x20000000 comes with it in 32-bit programs (#610).
static u32 without_targets(u32 prot) { return prot & 0xF0 ? prot & ~0x60000000u : prot; }

int host_prot(u32 p) {
    if (p & PAGE_GUARD) return PROT_NONE;
    switch (p & 0xFF) {
        case PAGE_NOACCESS: return PROT_NONE;
        case PAGE_READONLY: return PROT_READ;
        case PAGE_READWRITE:
        case PAGE_WRITECOPY: return PROT_READ | PROT_WRITE;
        case PAGE_EXECUTE: return PROT_EXEC | PROT_READ;
        case PAGE_EXECUTE_READ: return PROT_EXEC | PROT_READ;
        case PAGE_EXECUTE_READWRITE:
        case PAGE_EXECUTE_WRITECOPY: return PROT_EXEC | PROT_READ | PROT_WRITE;
    }
    return PROT_NONE;
}

std::vector<std::pair<u64, u64>> AddressSpace::init() {
    // Phones often give user space 39 bits (512 GB); desktops and boards give 47 or 48.
    // The stack is in the upper half of it, whether or not the last page is free.
    const u64 stack = reinterpret_cast<u64>(__builtin_frame_address(0));
    for (int bits = 47; bits >= 36; --bits) {
        limit_ = 1ull << bits;
        if (stack >> (bits - 1)) break;
        void* p = map_at(limit_ - 2 * kPage, kPage, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS);
        if (p != MAP_FAILED) {
            munmap(p, kPage);
            break;
        }
    }
    std::vector<std::pair<u64, u64>> executable;
    reload_host_ranges(&executable);
    PN_INFO("[vm] user address space limit 0x%llx", static_cast<unsigned long long>(limit_));
    return executable;
}

void AddressSpace::reload_host_ranges(std::vector<std::pair<u64, u64>>* executable) {
    host_.clear();
    search_hints_.fill({});
    FILE* f = std::fopen("/proc/self/maps", "re");
    if (!f) {
        if (executable) fatal("cannot read /proc/self/maps");
        return;
    }
    char line[512];
    while (std::fgets(line, sizeof(line), f)) {
        const char* end = line + std::strlen(line);
        u64 start, stop;
        const auto [dash, first] = std::from_chars(static_cast<const char*>(line), end, start, 16);
        if (first != std::errc{} || dash == end || *dash != '-') continue;
        const auto [after, second] = std::from_chars(dash + 1, end, stop, 16);
        if (second != std::errc{} || stop <= start) continue;
        host_.emplace_back(start, stop);
        if (!executable) continue;
        const char* permissions = after;
        while (permissions < end && (*permissions == ' ' || *permissions == '\t')) ++permissions;
        if (end - permissions >= 4 && permissions[2] == 'x')
            executable->emplace_back(start, stop);
    }
    std::fclose(f);
    std::sort(host_.begin(), host_.end());
}

auto AddressSpace::host_after(u64 base) const {
    return std::upper_bound(host_.begin(), host_.end(), base,
                            [](u64 address, const auto& range) { return address < range.second; });
}

// The host said no to a place that looked free: something came there since, or it is next to a stack.
void AddressSpace::avoid(u64 base, u64 size) {
    reload_host_ranges();
    auto next = host_after(base);
    if (next == host_.end() || next->first >= base + size) host_.emplace(next, base, base + size);
}

bool AddressSpace::range_free(u64 base, u64 size) const {
    auto it = regions_.upper_bound(base);
    if (it != regions_.begin()) {
        auto prev = std::prev(it);
        if (prev->second.end > base) return false;
    }
    return it == regions_.end() || it->first >= base + size;
}

void AddressSpace::release_search_hints(u64 base) {
    for (auto& hint : search_hints_) {
        if (hint.address && base < hint.address + hint.size) {
            // Any newly viable candidate must extend into the released range.
            const u64 first = base >= hint.size ? base - hint.size + 1 : 1;
            hint.address = std::min(hint.address, align_up(first, kAllocationGranularity));
        }
    }
}

u64 AddressSpace::find_free(u64 size, u64 lowest, u64 limit, u64 align, bool top_down) {
    if (align < kAllocationGranularity) align = kAllocationGranularity;
    lowest = std::max(align_up(lowest, align), kAllocationGranularity);
    // Finds the start of an occupied range intersecting [cand, cand+size).
    auto conflict = [&](u64 cand, u64& lo) -> bool {
        auto it = regions_.upper_bound(cand);
        if (it != regions_.begin()) {
            auto prev = std::prev(it);
            if (prev->second.end > cand) {
                lo = prev->second.alloc_base;
                return true;
            }
        }
        if (it != regions_.end() && it->first < cand + size) {
            lo = it->first;
            return true;
        }
        auto host = host_after(cand);
        if (host == host_.end() || host->first >= cand + size) return false;
        lo = host->first;
        return true;
    };
    if (!top_down) {
        u64 cand = lowest;
        SearchHint* hint = nullptr;
        if (lowest == kAllocationGranularity && align == kAllocationGranularity) {
            hint = &search_hints_[size / kPage % search_hints_.size()];
            if (hint->size == size) cand = std::max(cand, hint->address);
        }
        for (int attempts = 0; attempts < 100000; ++attempts) {
            cand = align_up(cand, align);
            const u64 end = cand + size;
            if (end > limit || end < cand) return 0;
            // In either ordered set of non-overlapping ranges, the last range
            // starting before end is enough to reject or accept this candidate.
            // Its end also tells us where to resume the bottom-up search.
            u64 next = cand;
            auto it = regions_.lower_bound(end);
            if (it != regions_.begin()) next = std::max(next, std::prev(it)->second.end);
            auto host = std::lower_bound(host_.begin(), host_.end(), end,
                                         [](const auto& range, u64 address) { return range.first < address; });
            if (host != host_.begin()) next = std::max(next, std::prev(host)->second);
            if (next == cand) {
                if (hint) *hint = {size, cand};
                return cand;
            }
            cand = next;
        }
        return 0;
    }
    if (limit < size) return 0;
    u64 cand = align_down(limit - size, align);
    for (int attempts = 0; attempts < 100000; ++attempts) {
        if (cand < lowest) return 0;
        u64 lo;
        if (!conflict(cand, lo)) return cand;
        if (lo < size) return 0;
        u64 next = align_down(lo - size, align);
        cand = next < cand ? next : cand - align;
    }
    return 0;
}

void AddressSpace::split_at(u64 addr) {
    auto it = regions_.upper_bound(addr);
    if (it == regions_.begin()) return;
    --it;
    if (it->first == addr || it->second.end <= addr) return;
    Region tail = it->second;
    it->second.end = addr;
    regions_.emplace(addr, tail);
}

void AddressSpace::apply(u64 start, u64 end, u32 state, u32 prot) {
    split_at(start);
    split_at(end);
    for (auto it = regions_.lower_bound(start); it != regions_.end() && it->first < end; ++it) {
        it->second.extendible = false;
        it->second.state = state;
        it->second.prot = prot;
        it->second.reset_hint = false;
        it->second.marked = false;
    }
    if (cleans_) {
        clean_.erase(clean_.lower_bound(start), clean_.lower_bound(end));
        cleans_ = clean_.size();
    }
}

// A process can have 65,530 mappings (vm.max_map_count), and a piece of memory that is open takes two of them, with the closed gap
// behind it. Browsers have tens of thousands of such pieces at a time, 40 KB in every 48 KB. Linux 6.13, and Android's 6.12, can
// close single pages without a mapping of their own; what comes to them is stopped as before. So where a program has many regions,
// small gaps stay in the mapping around them. On other phones the limit is as it was.
static constexpr int kMark = 102, kUnmark = 103;  // MADV_GUARD_INSTALL, MADV_GUARD_REMOVE
static constexpr u64 kSmallGap = 64 << 10;
static constexpr size_t kManyRegions = 4096;

static bool has_marks() {
    static const bool has = [] {
        if (pretend_old_linux()) return false;
        void* p = mmap(nullptr, kPage, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) return false;
        const bool done = madvise(p, kPage, kMark) == 0;
        munmap(p, kPage);
        return done;
    }();
    return has;
}

static bool plain(u32 state, u32 prot) { return state == MEM_COMMIT && host_prot(prot) == (PROT_READ | PROT_WRITE); }

AddressSpace::Region* AddressSpace::region_at(u64 addr, u64 alloc_base) {
    auto it = regions_.upper_bound(addr);
    if (it == regions_.begin()) return nullptr;
    --it;
    return it->second.end > addr && it->second.alloc_base == alloc_base ? &it->second : nullptr;
}

// What was in the pages is gone, and they are closed.
static bool mark_pages(u64 start, u64 end) { return madvise(reinterpret_cast<void*>(start), end - start, kMark) == 0; }

void AddressSpace::set_marked(u64 start, u64 end) {
    split_at(start);
    split_at(end);
    for (auto it = regions_.lower_bound(start); it != regions_.end() && it->first < end; ++it) it->second.marked = true;
}

// Linux' part of a commit in a reservation. The caller has seen that all of it is in one.
bool AddressSpace::open_pages(u64 start, u64 end, u32 prot) {
    auto it = std::prev(regions_.upper_bound(start));
    const u64 ab = it->second.alloc_base;
    bool marked = false;
    for (; it != regions_.end() && it->first < end; ++it) marked |= it->second.marked;
    u64 from = start, to = end;
    if (plain(MEM_COMMIT, prot) && regions_.size() > kManyRegions && allocs_.at(ab).type == MEM_PRIVATE && has_marks()) {
        for (u64 at = start; start - at <= kSmallGap;) {
            const Region* r = region_at(at - 1, ab);
            if (r && plain(r->state, r->prot)) from = at;
            if (!r || r->state != MEM_RESERVE) break;
            at = std::prev(regions_.upper_bound(at - 1))->first;
        }
        for (u64 at = end; at - end <= kSmallGap;) {
            const Region* r = region_at(at, ab);
            if (r && plain(r->state, r->prot)) to = at;
            if (!r || r->state != MEM_RESERVE) break;
            at = r->end;
        }
        if (from < start && mark_pages(from, start)) set_marked(from, start);
        else from = start;
        if (to > end && mark_pages(end, to)) set_marked(end, to);
        else to = end;
    }
    if (mprotect(reinterpret_cast<void*>(from), to - from, host_prot(prot)) == 0 &&
        (!marked || madvise(reinterpret_cast<void*>(start), end - start, kUnmark) == 0))
        return true;
    static bool said = false;
    if (!said) logf("[vm] %llx bytes cannot be committed, with %zu regions: %s", (unsigned long long)(end - start), regions_.size(), strerror(errno));
    said = true;
    return false;
}

// Gives back a small piece between others, and leaves the mapping whole.
bool AddressSpace::close_in_place(u64 start, u64 end) {
    if (end - start > kSmallGap || regions_.size() <= kManyRegions || !has_marks()) return false;
    const Region* here = region_at(start, std::prev(regions_.upper_bound(start))->second.alloc_base);
    const auto joined = [](const Region* r) { return r && (r->marked || plain(r->state, r->prot)); };
    return here && joined(here) && joined(region_at(start - 1, here->alloc_base)) && joined(region_at(end, here->alloc_base)) && mark_pages(start, end);
}

// Hints to Linux/Android that committed private anonymous pages may be reclaimed under memory pressure.
// Uses MADV_FREE (lazy reclaim with no extra page fault unless RAM is actually needed) and falls back
// to MADV_DONTNEED on older kernels that return EINVAL.
static bool reclaim_pages(void* p, u64 len) {
    if (!p || !len) return false;
#ifdef MADV_FREE
    if (madvise(p, static_cast<size_t>(len), MADV_FREE) == 0) return true;
    if (errno != EINVAL) return false;
#endif
    return madvise(p, static_cast<size_t>(len), MADV_DONTNEED) == 0;
}

u64 AddressSpace::discard_range(u64 start, u64 end) {
    if (start >= end) return 0;
    split_at(start);
    split_at(end);
    u64 advised = 0;
    for (auto it = regions_.lower_bound(start); it != regions_.end() && it->first < end; ++it) {
        Region& r = it->second;
        if (r.type != MEM_PRIVATE || r.state != MEM_COMMIT) continue;
        if ((r.prot & PAGE_GUARD) || (r.prot & 0xFF) == PAGE_NOACCESS) continue;
        const u64 seg_start = std::max(it->first, start);
        const u64 seg_end = std::min(r.end, end);
        if (seg_end <= seg_start) continue;
        if (reclaim_pages(reinterpret_cast<void*>(seg_start), seg_end - seg_start)) {
            r.reset_hint = true;
            advised += seg_end - seg_start;
        }
    }
    return advised;
}

bool AddressSpace::undo_reset_range(u64 start, u64 end) {
    if (start >= end) return true;
    auto it = regions_.upper_bound(start);
    if (it != regions_.begin() && std::prev(it)->second.end > start) --it;
    bool preserved = true;
    for (; it != regions_.end() && it->first < end; ++it) {
        if (it->second.reset_hint) {
            it->second.reset_hint = false;
            preserved = false;
        }
    }
    return preserved;
}

static u64 zero_bits_limit(u64 zero_bits, u64 limit) {
    if (!zero_bits) return limit;
    if (zero_bits < 32) return std::min<u64>(limit, (~0ull >> (zero_bits + 32)) + 1);
    // A mask of the bits that may be set.
    u64 l = 1;
    while (l <= zero_bits && l) l <<= 1;
    return std::min<u64>(limit, l);
}

static void* host_reserve(u64 base, u64 size, int protection) {
    return map_at(base, size, protection, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE);
}

// The placeholder that is exactly there.
AddressSpace::Alloc* AddressSpace::placeholder_at(u64 base, u64 size) {
    auto a = allocs_.find(base);
    return a != allocs_.end() && a->second.placeholder && a->second.size == size ? &a->second : nullptr;
}

// Whatever is there becomes one, without the address space ever being free.
void AddressSpace::to_placeholder(u64 start, u64 size) {
    mmap(reinterpret_cast<void*>(start), size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
    regions_.erase(regions_.lower_bound(start), regions_.lower_bound(start + size));
    regions_[start] = Region{start + size, start, PAGE_NOACCESS, MEM_RESERVE, 0, MEM_PRIVATE};
    allocs_[start] = Alloc{size, MEM_PRIVATE, nullptr, 0, true};
}

// [start, start + size) of an allocation becomes a placeholder; what is before and after it stays what it was.
NTSTATUS AddressSpace::cut_placeholder(u64 start, u64 size) {
    auto it = allocs_.upper_bound(start);
    if (it == allocs_.begin()) return st::MEMORY_NOT_ALLOCATED;
    --it;
    u64 ab = it->first, end = ab + it->second.size;
    if (start >= end) return st::MEMORY_NOT_ALLOCATED;
    if (!size && start == ab) size = end - ab;
    if (it->second.type != MEM_PRIVATE || !size || ((start | size) & (kPage - 1)) || start + size > end)
        return st::UNABLE_TO_FREE_VM;
    if (it->second.placeholder && start == ab && size == end - ab) return st::CONFLICTING_ADDRESSES;  // nothing to do
    split_at(start);
    split_at(start + size);
    if (start + size < end) {
        Alloc rest = it->second;
        rest.size = end - start - size;
        allocs_[start + size] = rest;
        for (auto r = regions_.lower_bound(start + size); r != regions_.end() && r->first < end; ++r)
            r->second.alloc_base = start + size;
    }
    if (start > ab) it->second.size = start - ab;
    to_placeholder(start, size);
    return st::SUCCESS;
}

NTSTATUS AddressSpace::join_placeholders(u64 start, u64 size) {
    u64 end = start + size;
    int n = 0;
    for (u64 at = start; at < end; ++n) {
        auto a = allocs_.find(at);
        if (a == allocs_.end() || !a->second.placeholder || at + a->second.size > end) return st::CONFLICTING_ADDRESSES;
        at += a->second.size;
    }
    if (n < 2) return st::CONFLICTING_ADDRESSES;
    allocs_.erase(allocs_.lower_bound(start), allocs_.lower_bound(end));
    to_placeholder(start, size);
    return st::SUCCESS;
}

NTSTATUS AddressSpace::allocate(u64& base, u64& size, u32 type, u32 prot, const VmPlacement& where) {
    if (!size) return invalid_param(4);
    if (!(type & (MEM_COMMIT | MEM_RESERVE | MEM_RESET | MEM_RESET_UNDO))) return invalid_param(5);
    prot = without_targets(prot);
    if (!valid_protection(prot)) return st::INVALID_PAGE_PROTECTION;
    if (type & (MEM_RESET | MEM_RESET_UNDO)) {
        if (!base) return invalid_param(2);
        const u64 end = base + size;
        if (end < base) return st::INVALID_PARAMETER;
        // On Windows, MEM_RESET / MEM_RESET_UNDO only affect fully covered interior pages;
        // partial leading or trailing pages are left untouched so neighboring data stays safe.
        const u64 inner_start = align_up(base, kPage);
        const u64 inner_end = align_down(end, kPage);
        std::lock_guard lk(mu_);
        if (inner_start < inner_end) {
            if (type & MEM_RESET) {
                discard_range(inner_start, inner_end);
            } else if (!undo_reset_range(inner_start, inner_end)) {
                return st::NOT_COMMITTED;
            }
        }
        return st::SUCCESS;
    }
    std::lock_guard lk(mu_);
    // Committing with no address picks one, as if MEM_RESERVE were given too.
    if ((type & MEM_COMMIT) && !base) type |= MEM_RESERVE;

    if (type & MEM_REPLACE_PLACEHOLDER) {
        Alloc* there = placeholder_at(base, align_up(size, kPage));
        if (!(type & MEM_RESERVE) || !there) return st::CONFLICTING_ADDRESSES;
        size = there->size;
        if (type & MEM_COMMIT && mprotect(reinterpret_cast<void*>(base), size, host_prot(prot)) != 0) return st::NO_MEMORY;
        there->placeholder = false;
        bool commit = type & MEM_COMMIT;
        regions_[base] = Region{base + size, base, prot, commit ? MEM_COMMIT : MEM_RESERVE, commit ? prot : 0, MEM_PRIVATE};
        return st::SUCCESS;
    }
    if (type & MEM_RESERVE_PLACEHOLDER && (type & MEM_COMMIT || !(type & MEM_RESERVE) || prot != PAGE_NOACCESS))
        return invalid_param(5);

    if (type & MEM_RESERVE) {
        const bool committed = type & MEM_COMMIT;
        const int protection = committed ? host_prot(prot) : PROT_NONE;
        // Reserve and commit ordinary writable or read-only pages in one
        // host operation. Keep executable memory on its existing transition.
        const bool executable = protection & PROT_EXEC;
        const int initial = executable ? PROT_NONE : protection;
        u64 start, len;
        if (base) {
            start = align_down(base, kAllocationGranularity);
            len = align_up(base + size, kPage) - start;
            if (start + len > limit_) return st::INVALID_PARAMETER;
            if (!range_free(start, len)) return st::CONFLICTING_ADDRESSES;
            if (host_reserve(start, len, initial) == MAP_FAILED) return st::CONFLICTING_ADDRESSES;
        } else {
            len = align_up(size, kPage);
            // Browsers keep room for a sandbox, half as much each time that there is not enough. With 39 bits the first that
            // fits is a quarter of everything, and what comes later, such as Edge's PDF viewer with 64 GB, finds none.
            // A garbage collector's memory is another matter: .NET's for servers, with which its compiler runs, wants 256 GB and
            // ends the program without it. That is not reserved as memory without access.
            if (limit_ <= 1ull << 39 && len >= limit_ / 4 && prot == PAGE_NOACCESS) return st::NO_MEMORY;
            u64 lim = zero_bits_limit(where.zero_bits, limit_ - kAllocationGranularity);
            // The translator takes addresses of 32 bits for granted, also where it does not ask for them. What is not for the
            // program goes above the 2 GB that most 32-bit programs can use.
            u64 lowest = where.lowest;
            if (g_wow_up && !where.zero_bits && !where.highest && !lowest) lowest = 1ull << 31, lim = std::min<u64>(lim, 1ull << 32);
            if (where.highest) lim = std::min(lim, where.highest + 1);
            for (int tries = 0;; ++tries) {
                start = find_free(len, lowest, lim, where.alignment, type & MEM_TOP_DOWN);
                if (!start && lowest == 1ull << 31) start = find_free(len, lowest = 1ull << 32, lim = limit_ - kAllocationGranularity, where.alignment, false);
                if (!start) return st::NO_MEMORY;
                if (host_reserve(start, len, initial) != MAP_FAILED) break;
                if (tries > 8) return st::NO_MEMORY;
                avoid(start, len);
            }
        }
        if (executable && mprotect(reinterpret_cast<void*>(start), len, protection) != 0) {
            munmap(reinterpret_cast<void*>(start), len);
            return st::NO_MEMORY;
        }
        regions_[start] = Region{start + len, start, prot, committed ? MEM_COMMIT : MEM_RESERVE,
                                 committed ? prot : 0, MEM_PRIVATE};
        allocs_[start] = Alloc{len, MEM_PRIVATE, nullptr, 0, (type & MEM_RESERVE_PLACEHOLDER) != 0};
        base = start;
        size = len;
        return st::SUCCESS;
    }

    // Commit inside an existing reservation.
    if (!base) return invalid_param(2);
    u64 start = align_down(base, kPage);
    u64 end = align_up(base + size, kPage);
    auto it = regions_.upper_bound(start);
    if (it == regions_.begin()) return st::CONFLICTING_ADDRESSES;
    --it;
    if (it->second.end <= start) return st::CONFLICTING_ADDRESSES;
    u64 ab = it->second.alloc_base;
    for (auto j = it; j != regions_.end() && j->first < end; ++j) {
        if (j->second.alloc_base != ab) return st::CONFLICTING_ADDRESSES;
        if (std::next(j) == regions_.end() || std::next(j)->first < end) {
            if (j->second.end < end && (std::next(j) == regions_.end() || std::next(j)->first != j->second.end))
                return st::CONFLICTING_ADDRESSES;
        }
    }
    if (allocs_.at(ab).placeholder) return st::CONFLICTING_ADDRESSES;
    if (auto& view = allocs_.at(ab); view.section && !view.section->host_path.empty() && !view.section->image) {
        struct stat sb;
        u64 file_end = view.offset + (end - ab);
        if (fstat(view.section->fd, &sb) == 0 && file_end > static_cast<u64>(sb.st_size)) {
            if (ftruncate(view.section->fd, file_end) != 0) return st::SECTION_NOT_EXTENDED;
            view.section->size = std::max(view.section->size, file_end);
        }
    }
    if (!open_pages(start, end, prot)) return st::NO_MEMORY;
    apply(start, end, MEM_COMMIT, prot);
    base = start;
    size = end - start;
    return st::SUCCESS;
}

NTSTATUS AddressSpace::free(u64& base, u64& size, u32 type) {
    std::lock_guard lk(mu_);
    if (type == (MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) return cut_placeholder(base, size);
    if (type == (MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS)) return join_placeholders(base, size);
    auto it = regions_.upper_bound(base);
    if (it == regions_.begin()) return st::MEMORY_NOT_ALLOCATED;
    --it;
    if (it->second.end <= base) return st::MEMORY_NOT_ALLOCATED;
    u64 ab = it->second.alloc_base;
    auto& alloc = allocs_.at(ab);

    if (type & MEM_RELEASE) {
        if (alloc.type != MEM_PRIVATE) return st::UNABLE_TO_FREE_VM;
        if (base != ab && !size) return st::FREE_VM_NOT_AT_BASE;
        if (const u64 start = align_down(base, kPage), end = align_up(base + size, kPage); size && end - start != alloc.size) {
            // A part of it, as 32-bit heaps do to have an aligned one: what is before and after stays.
            if (end > ab + alloc.size) return st::UNABLE_TO_FREE_VM;
            if (NTSTATUS s = cut_placeholder(start, end - start); !nt_success(s)) return s;
            base = start;
            size = 0;
            return free(base, size, MEM_RELEASE);
        }
        munmap(reinterpret_cast<void*>(ab), alloc.size);
        size = alloc.size;
        regions_.erase(regions_.lower_bound(ab), regions_.lower_bound(ab + alloc.size));
        release_search_hints(ab);
        ec_mark(ab, alloc.size, false);
        allocs_.erase(ab);
        return st::SUCCESS;
    }
    if (type & MEM_DECOMMIT) {
        u64 start = align_down(base, kPage);
        u64 end = size ? align_up(base + size, kPage) : ab + alloc.size;
        if (end > ab + alloc.size) return st::UNABLE_TO_FREE_VM;
        void* p = reinterpret_cast<void*>(start);
        // As it was before the commit, and not only without access: Linux never joins pages that were written to with the
        // reserved ones around them again. Each piece would leave mappings behind, and a process can have 65,530 of them.
        const bool marked = alloc.type == MEM_PRIVATE && close_in_place(start, end);
        if (!marked && (alloc.type != MEM_PRIVATE || mmap(p, end - start, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) == MAP_FAILED)) {
            madvise(p, end - start, MADV_DONTNEED);
            mprotect(p, end - start, PROT_NONE);
            if (has_marks()) madvise(p, end - start, kUnmark);  // apply() forgets them
        }
        apply(start, end, MEM_RESERVE, 0);
        if (marked) set_marked(start, end);
        base = start;
        size = end - start;
        return st::SUCCESS;
    }
    return invalid_param(4);
}

// Android does not let an app run pages of a file that were changed. They become memory of no file then, in one
// step: other threads may be running there.
static bool detach_from_file(u64 start, u64 end, int prot) {
    char length[24]{};
    const u64 size = end - start;
    const bool trace = startup_trace_enabled();
    if (trace) std::snprintf(length, sizeof length, "%llu", static_cast<unsigned long long>(size));
    StartupSpan copy("image-executable-copy", trace, length);
    // With a page before and after, or it may become one with a thread's stack, which must not be run either.
    void* room = mmap(nullptr, size + 2 * kPage, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (room == MAP_FAILED) return false;
    void* p = static_cast<u8*>(room) + kPage;
    iovec to{p, size}, from{reinterpret_cast<void*>(start), size};
    const bool done = mprotect(p, size, PROT_READ | PROT_WRITE) == 0 &&
                      process_vm_readv(getpid(), &to, 1, &from, 1, 0) == static_cast<ssize_t>(size) &&
                      mprotect(p, size, prot) == 0 &&
                      mremap(p, size, size, MREMAP_MAYMOVE | MREMAP_FIXED, reinterpret_cast<void*>(start)) != MAP_FAILED;
    if (done) {
        munmap(room, kPage);
        munmap(static_cast<u8*>(p) + size, kPage);
    } else {
        logf("[vm] changed code at %llx (%llx bytes) cannot run: %s", (unsigned long long)start, (unsigned long long)size,
             strerror(errno));
        munmap(room, size + 2 * kPage);
    }
    return done;
}

// Pages of a view are to be copied when they are written to. Windows' database engine changes its files in memory like this, and
// only after its log does it write to them.
bool AddressSpace::make_private(u64 start, u64 end) {
    auto it = std::prev(regions_.upper_bound(start));
    if (it->second.type != MEM_MAPPED) return true;
    const auto a = allocs_.find(it->second.alloc_base);
    if (a == allocs_.end() || !a->second.section || a->second.section->fd < 0) return true;
    split_at(start);
    split_at(end);
    for (it = regions_.lower_bound(start); it != regions_.end() && it->first < end; ++it) {
        if (!it->second.shared) continue;
        if (mmap(reinterpret_cast<void*>(it->first), it->second.end - it->first, host_prot(it->second.prot), MAP_PRIVATE | MAP_FIXED,
                 a->second.section->fd, static_cast<off_t>(a->second.offset + it->first - a->first)) == MAP_FAILED)
            return false;
        it->second.shared = false;
    }
    return true;
}

NTSTATUS AddressSpace::protect(u64& base, u64& size, u32 prot, u32& old_prot) {
    prot = without_targets(prot);
    if (!valid_protection(prot)) return st::INVALID_PAGE_PROTECTION;
    std::lock_guard lk(mu_);
    u64 start = align_down(base, kPage);
    u64 end = align_up(base + size, kPage);
    auto it = regions_.upper_bound(start);
    if (it == regions_.begin()) return st::CONFLICTING_ADDRESSES;
    --it;
    if (it->second.end <= start) return st::CONFLICTING_ADDRESSES;
    u64 ab = it->second.alloc_base;
    old_prot = it->second.prot;
    for (auto j = it; j != regions_.end() && j->first < end; ++j) {
        if (j->second.alloc_base != ab || j->second.state != MEM_COMMIT) return st::NOT_COMMITTED;
    }
    if (prot & (PAGE_WRITECOPY | PAGE_EXECUTE_WRITECOPY) && !make_private(start, end)) return st::NO_MEMORY;
    const int host = host_prot(prot);
    if (mprotect(reinterpret_cast<void*>(start), end - start, host) != 0 &&
        !(errno == EACCES && host & PROT_EXEC && allocs_.at(ab).type == MEM_IMAGE && detach_from_file(start, end, host)))
        return st::INVALID_PAGE_PROTECTION;
    apply(start, end, MEM_COMMIT, prot);
    if (prot & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))
        for (auto j = regions_.lower_bound(start); j != regions_.end() && j->first < end; ++j) j->second.changed = true;
    base = start;
    size = end - start;
    return st::SUCCESS;
}

bool AddressSpace::query(u64 addr, MemInfo& out, bool* changed) {
    std::lock_guard lk(mu_);
    std::memset(&out, 0, sizeof(out));
    u64 page = align_down(addr, kPage);
    out.BaseAddress = page;
    auto it = regions_.upper_bound(page);
    if (it != regions_.begin() && std::prev(it)->second.end > page) {
        --it;
        const Region& r = it->second;
        out.AllocationBase = r.alloc_base;
        // Always the same for a program or library. Windows' translator goes by it: only where there may be code does it forget
        // what it translated when that is unmapped.
        out.AllocationProtect = r.type == MEM_IMAGE ? PAGE_EXECUTE_WRITECOPY : r.alloc_prot;
        out.State = r.state;
        out.Protect = r.state == MEM_COMMIT ? r.prot : 0;
        out.Type = r.type;
        if (changed) *changed = r.changed;
        u64 end = r.end;
        for (auto j = std::next(it); j != regions_.end() && j->first == end; ++j) {
            if (j->second.alloc_base != r.alloc_base || j->second.state != r.state ||
                (r.state == MEM_COMMIT && j->second.prot != r.prot))
                break;
            end = j->second.end;
        }
        out.RegionSize = end - page;
        return true;
    }
    if (page > kHighestUserAddress) return false;
    u64 last = limit_ - kAllocationGranularity;
    if (page >= last) {  // not free, or programs would try to have it
        out.AllocationBase = last;
        out.AllocationProtect = PAGE_NOACCESS;
        out.State = MEM_RESERVE;
        out.Type = MEM_PRIVATE;
        out.RegionSize = kHighestUserAddress + 1 - page;
        return true;
    }
    u64 next = it == regions_.end() ? last : it->first;
    out.State = MEM_FREE;
    out.Protect = PAGE_NOACCESS;
    out.RegionSize = next > page ? next - page : kPage;
    return true;
}

NTSTATUS AddressSpace::map_view(u64& base, u64 size, u32 type, u32 prot, int fd, u64 offset, bool shared,
                                std::shared_ptr<Section> section, u64 zero_bits, u64 committed, u64 behind) {
    std::lock_guard lk(mu_);
    u64 len = align_up(size, kPage) + behind;
    int flags = (shared ? MAP_SHARED : MAP_PRIVATE) | (fd < 0 ? MAP_ANONYMOUS : 0);
    u64 start = base;
    if (type & MEM_REPLACE_PLACEHOLDER) {
        type &= ~MEM_REPLACE_PLACEHOLDER;
        if (!placeholder_at(start, len)) return st::CONFLICTING_ADDRESSES;
        if (mmap(reinterpret_cast<void*>(start), len, host_prot(prot), flags | MAP_FIXED, fd, offset) == MAP_FAILED)
            return to_placeholder(start, len), st::NO_MEMORY;
    } else if (start) {
        if (start & (kAllocationGranularity - 1)) return st::MAPPED_ALIGNMENT;
        if (!range_free(start, len)) return st::CONFLICTING_ADDRESSES;
        if (map_at(start, len, host_prot(prot), flags, fd, offset) == MAP_FAILED)
            return st::CONFLICTING_ADDRESSES;
    } else {
        u64 lim = zero_bits_limit(zero_bits, limit_ - kAllocationGranularity);
        // An x64 program has its DLLs far from what it allocates, as on Windows. x64 compilers first try addresses of 32 bits
        // relative to the code. .NET's gives that up for good when it fails once, which is to be early: that it fails first
        // in a dynamic method, late, makes .NET crash when the method is freed.
        u64 low = ec_view() && type == MEM_IMAGE && !zero_bits ? 0x3000000000 : 0;
#ifdef __OHOS__
        // A 39-bit native child already has host mappings near the top.
        // Keeping relocatable x64 DLLs in the upper quarter leaves room
        // below for a contiguous 256 GiB reservation, e.g. snmalloc's
        // sparse page map. Explicit bases and ZeroBits still take priority.
        if (low && limit_ == (1ull << 39)) low = limit_ - limit_ / 4;
#endif
        if (g_wow_up && !zero_bits) {  // as in allocate(); the DLLs of ARM64 code are above
            low = type == MEM_IMAGE ? 1ull << 32 : 1ull << 31;
            if (type != MEM_IMAGE) lim = 1ull << 32;
        }
        for (int tries = 0;; ++tries) {
            start = find_free(len, low, lim, 0, section && section->last);
            if (!start && low) start = find_free(len, low = 0, lim = std::max(lim, zero_bits_limit(zero_bits, limit_ - kAllocationGranularity)), 0, false);
            if (!start) return st::NO_MEMORY;
            if (map_at(start, len, host_prot(prot), flags, fd, offset) != MAP_FAILED) break;
            if (tries > 8) return st::NO_MEMORY;
            avoid(start, len);
        }
    }
    len -= behind;
    regions_[start] = Region{start + len, start, prot, MEM_COMMIT, prot, type, shared && fd >= 0};
    allocs_[start] = Alloc{len, type, std::move(section), offset, false, fd >= 0, behind};
    if (behind) regions_[start + len] = Region{start + len + behind, start + len, PAGE_NOACCESS, MEM_RESERVE, 0, MEM_PRIVATE};
    if (committed && committed < len) {
        mprotect(reinterpret_cast<void*>(start + committed), len - committed, PROT_NONE);
        apply(start + committed, start + len, MEM_RESERVE, 0);
        regions_.at(start + committed).extendible = true;
    }
    base = start;
    return st::SUCCESS;
}

NTSTATUS AddressSpace::extend_section(Section& section, u64& size) {
    std::lock_guard lk(mu_);
    struct stat sb;
    if (fstat(section.fd, &sb) != 0) return errno_status(errno);
    if (size > static_cast<u64>(sb.st_size) && ftruncate(section.fd, size) != 0) return st::SECTION_NOT_EXTENDED;
    const u64 backed = std::max(static_cast<u64>(sb.st_size), size);
    section.size = std::max(section.size, size);
    size = section.size;

    // Growing the file alone leaves the reserved part of each view inaccessible on the host.
    // Only expose pages backed by the section, keeping the protection and sharing of each view.
    const u64 available = std::min(size, backed);
    for (const auto& [base, view] : allocs_) {
        if (view.section.get() != &section || view.offset >= available) continue;
        const u64 end = base + std::min(view.size, align_up(available - view.offset, kPage));
        for (auto it = regions_.lower_bound(base); it != regions_.end() && it->first < end; ++it) {
            const Region& r = it->second;
            if (!r.extendible) continue;
            const u64 first = it->first, last = std::min(r.end, end);
            if (mprotect(reinterpret_cast<void*>(first), last - first, host_prot(r.alloc_prot)) != 0) return st::SECTION_NOT_EXTENDED;
            apply(first, last, MEM_COMMIT, r.alloc_prot);
        }
    }
    return st::SUCCESS;
}

#ifdef __OHOS__
bool AddressSpace::adopt_image_layout(u64 at, u64 size, std::shared_ptr<Section> section) {
    std::lock_guard lk(mu_);
    const u64 high = std::min(limit_ - kAllocationGranularity, kHighestUserAddress + 1);
    if (!at || (at & (kAllocationGranularity - 1)) || !size || at >= high || size > high - at)
        return false;
    // Keep the usual preferred base when it is available in the guest.
    if (range_free(section->img.image_base, size) || !range_free(at, size)) return false;

    // The caller owns this anonymous mapping inherited from the fork server.
    if (mprotect(gp<void>(at), size, PROT_READ | PROT_WRITE) != 0) return false;
    regions_[at] = Region{at + size, at, PAGE_READWRITE, MEM_COMMIT, PAGE_READWRITE, MEM_IMAGE};
    allocs_[at] = Alloc{size, MEM_IMAGE, std::move(section)};
    return true;
}

NTSTATUS AddressSpace::replace_image_layout(u64 at, u64 len, void* source, bool& moved, bool cached_code) {
    std::lock_guard lk(mu_);
    auto view = allocs_.upper_bound(at);
    if (view == allocs_.begin()) return st::CONFLICTING_ADDRESSES;
    --view;
    const auto& alloc = view->second;
    const u64 offset = at - view->first;
    if (alloc.type != MEM_IMAGE || alloc.file_backed != cached_code || offset > alloc.size ||
        len > alloc.size - offset || (!cached_code && (offset || alloc.behind || alloc.size != len)))
        return st::CONFLICTING_ADDRESSES;

    if (mprotect(source, len, PROT_READ | PROT_WRITE) != 0) return st::SUCCESS;
    void* target = reinterpret_cast<void*>(at);
    moved = mremap(source, len, len, MREMAP_MAYMOVE | MREMAP_FIXED, target) == target;
    if (moved) return st::SUCCESS;
    if (startup_trace_enabled()) logf("[image-template] mremap failed: %d", errno);
    // A failed MREMAP_FIXED can already have unmapped its destination.
    return mmap(target, len, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) == target
               ? st::SUCCESS : st::NO_MEMORY;
}

NTSTATUS AddressSpace::map_cached_image(u64& base, u64 size, int fd, std::shared_ptr<Section> section,
                                       u64 behind, std::span<const ImagePart> code) {
    std::lock_guard lk(mu_);
    u64 at = base;
    NTSTATUS status = map_view(at, size, MEM_IMAGE, PAGE_READONLY, fd, 0, false, std::move(section), 0, 0, behind);
    if (!nt_success(status)) return status;

    const u64 image_size = align_up(size, kPage);
    const u64 layout_size = image_size + behind;
    std::optional<void*> source;
    const bool templates = image_templates_enabled();
    const bool trace = startup_trace_enabled();
    // Data stays backed by the relative layout file. Its relocated code can use
    // a copy-on-write anonymous range inherited from the session's fork server.
    for (const auto& part : code) {
        const u64 bytes = part.end - part.offset;
        char length[24]{};
        if (trace) std::snprintf(length, sizeof length, "%llu", static_cast<unsigned long long>(bytes));
        auto* start = gp<char>(at + part.offset);
        const bool eligible = templates && part.end <= image_size && part.offset <= UINT32_MAX &&
                              bytes >= kImageTemplateMinBytes && bytes <= kImageTemplateMaxBytes;
        const ImageCopyRange range{0, static_cast<u32>(part.offset), static_cast<u32>(bytes), 1};
        bool moved = false;
        if (eligible) {
            StartupSpan lookup("image-shared-code-lookup", trace);
            status = use_image_template(fd, at + part.offset, range.length, {&range, 1}, moved, true);
            if (!nt_success(status)) break;
        }
        if (moved) {
            StartupSpan use("image-shared-code-inherited", trace, length);
            if (!image_template_code_synchronized()) __builtin___clear_cache(start, start + bytes);
        } else {
            StartupSpan load("image-private-code", trace, length);
            if (mmap(start, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED) {
                status = st::NO_MEMORY;
                break;
            }
            if (!source) source = mmap(nullptr, layout_size, PROT_READ, MAP_PRIVATE, fd, 0);
            if (*source != MAP_FAILED) {
                std::memcpy(start, static_cast<const char*>(*source) + part.offset, bytes);
            } else if (!read_image_bytes(fd, start, bytes, part.offset)) {
                status = st::INVALID_IMAGE_FORMAT;
                break;
            }
            __builtin___clear_cache(start, start + bytes);
            if (eligible) offer_image_template(fd, range.length, {&range, 1});
        }
        if (mprotect(start, bytes, PROT_READ) != 0) {
            status = st::INVALID_PAGE_PROTECTION;
            break;
        }
    }
    if (source && *source != MAP_FAILED) munmap(*source, layout_size);
    if (nt_success(status)) base = at;
    else unmap_view(at);
    return status;
}
#endif

void AddressSpace::drop_behind(u64 end, u64 size) {
    pieces_unmapped(end);
    munmap(reinterpret_cast<void*>(end), size);
    regions_.erase(regions_.lower_bound(end), regions_.lower_bound(end + size));
    release_search_hints(end);
}

NTSTATUS AddressSpace::unmap_view(u64 base, bool leave_placeholder) {
    std::lock_guard lk(mu_);
    auto it = regions_.upper_bound(base);
    if (it == regions_.begin()) return st::NOT_MAPPED_VIEW;
    --it;
    if (it->second.end <= base) return st::NOT_MAPPED_VIEW;
    u64 ab = it->second.alloc_base;
    auto a = allocs_.find(ab);
    if (a == allocs_.end() || a->second.type == MEM_PRIVATE) return st::NOT_MAPPED_VIEW;
    if (a->second.behind) drop_behind(ab + a->second.size, a->second.behind);
    if (leave_placeholder) return to_placeholder(ab, a->second.size), st::SUCCESS;
    munmap(reinterpret_cast<void*>(ab), a->second.size);
    regions_.erase(regions_.lower_bound(ab), regions_.lower_bound(ab + a->second.size));
    release_search_hints(ab);
    ec_mark(ab, a->second.size, false);
    allocs_.erase(a);
    return st::SUCCESS;
}

std::shared_ptr<Section> AddressSpace::section_at(u64 addr) {
    std::lock_guard lk(mu_);
    auto it = regions_.upper_bound(addr);
    if (it == regions_.begin()) return nullptr;
    --it;
    if (it->second.end <= addr) return nullptr;
    auto a = allocs_.find(it->second.alloc_base);
    return a == allocs_.end() ? nullptr : a->second.section;
}

std::vector<std::shared_ptr<Section>> AddressSpace::sections() {
    std::lock_guard lk(mu_);
    std::vector<std::shared_ptr<Section>> out;
    for (auto& [base, a] : allocs_)
        if (a.section) out.push_back(a.section);
    return out;
}

static bool access_ok(u32 prot, bool write) {
    switch (prot & 0xFF) {
        case PAGE_READONLY:
        case PAGE_EXECUTE:
        case PAGE_EXECUTE_READ: return !write;
        case PAGE_READWRITE:
        case PAGE_WRITECOPY:
        case PAGE_EXECUTE_READWRITE:
        case PAGE_EXECUTE_WRITECOPY: return true;
    }
    return false;
}


bool AddressSpace::accessible(u64 addr, u64 len, bool write) {
    const u64 end = addr + (len ? len : 1);
    if (end < addr) return false;
    u64 guard = 0;
    {
        std::lock_guard lk(mu_);
        auto it = regions_.upper_bound(addr);
        if (it == regions_.begin()) return false;
        --it;
        for (u64 cur = addr; cur < end && !guard;) {
            if (it == regions_.end() || it->first > cur || it->second.end <= cur) return false;
            if (it->second.state != MEM_COMMIT) return false;
            if (it->second.prot & PAGE_GUARD) guard = cur;
            else if (!access_ok(it->second.prot, write)) return false;
            cur = it->second.end;
            ++it;
        }
    }
    // What a program gives to the kernel can be on a part of its stack that it has not been to yet.
    return !guard || (grow_stack(guard) != StackGrowth::None && accessible(addr, len, write));
}

// A clean page is not writable, so that a write to it is stopped.
static bool protect_page(u64 page, int host, bool clean) {
    return mprotect(reinterpret_cast<void*>(page), kPage, clean ? host & ~PROT_WRITE : host) == 0;
}

void AddressSpace::mark(u64 start, u64 size, bool clean) {
    std::lock_guard lk(mu_);
    const u64 end = align_up(start + size, kPage);
    for (u64 page = align_down(start, kPage); page < end; page += kPage) {
        auto it = regions_.upper_bound(page);
        if (it == regions_.begin() || (--it)->second.end <= page || it->second.state != MEM_COMMIT) continue;
        const int host = host_prot(it->second.prot);
        if (!(host & PROT_WRITE) || !(host & PROT_EXEC)) continue;
        if (clean ? !clean_.insert(page).second : !clean_.erase(page)) continue;
        protect_page(page, host, clean);
    }
    cleans_ = clean_.size();
}

bool AddressSpace::clean(u64 addr) {
    if (!cleans_) return false;
    std::lock_guard lk(mu_);
    return clean_.count(align_down(addr, kPage)) != 0;
}

std::vector<u64> AddressSpace::open_clean(u64 addr, u64 len) {
    std::vector<u64> pages;
    if (!cleans_ || !len) return pages;
    std::lock_guard lk(mu_);
    for (auto it = clean_.lower_bound(align_down(addr, kPage)); it != clean_.end() && *it < addr + len; ++it) pages.push_back(*it);
    for (u64 p : pages) mark(p, kPage, false);
    return pages;
}

bool AddressSpace::allowed_since(u64 addr, int access) {
    std::lock_guard lk(mu_);
    const u64 page = align_down(addr, kPage);
    auto it = regions_.upper_bound(page);
    if (it == regions_.begin() || (--it)->second.end <= page || it->second.state != MEM_COMMIT) return false;
    const int host = host_prot(it->second.prot);
    // Set once more, so that it cannot be stopped here for ever.
    return host & access && protect_page(page, host, clean_.count(page));
}

#ifdef __OHOS__
const AddressSpace::Region* AddressSpace::accessible_region(u64 addr, size_t size, bool write) const {
    auto it = regions_.upper_bound(addr);
    if (it == regions_.begin()) return nullptr;
    const auto& region = std::prev(it)->second;
    if (addr >= region.end || region.end - addr < size ||
        region.state != MEM_COMMIT || !access_ok(region.prot, write)) return nullptr;
    return &region;
}

bool AddressSpace::try_read_private_word(u64 addr, u64& value) {
    if (!addr || addr % alignof(u64)) return false;
    std::unique_lock lk(mu_, std::try_to_lock);
    if (!lk.owns_lock()) return false;
    const Region* region = accessible_region(addr, sizeof(value), false);
    if (!region || region->type != MEM_PRIVATE) return false;
    std::memcpy(&value, gp<const void>(addr), sizeof(value));
    return true;
}

bool AddressSpace::try_read_guest(u64 addr, void* dest, size_t size) {
    if (!size) return true;
    std::unique_lock lk(mu_, std::try_to_lock);
    if (!lk.owns_lock()) return false;
    const Region* region = accessible_region(addr, size, false);
    if (!region) return false;
    static const bool compat = std::getenv("POCKETNT_COMPAT_IMAGE_READS") != nullptr;
    // The image section can refer to a file even when the view is backed by anonymous pages.
    const bool anonymous_image = region->type == MEM_IMAGE && !compat && !allocs_.at(region->alloc_base).file_backed;
    if (region->type == MEM_PRIVATE || anonymous_image) {
        std::memcpy(dest, gp<const void>(addr), size);
        return true;
    }
    // A backing file can be shortened by another process while we read it.
    iovec local{dest, size}, remote{gp<void>(addr), size};
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(size);
}

bool AddressSpace::try_write_private(std::span<const PrivateWrite> writes) {
    std::unique_lock lk(mu_, std::try_to_lock);
    if (!lk.owns_lock()) return false;
    for (const auto& write : writes) {
        if (!write.size) continue;
        const Region* region = accessible_region(write.addr, write.size, true);
        if (!region || region->type != MEM_PRIVATE) return false;
    }
    for (const auto& write : writes)
        if (write.size) std::memcpy(gp<void>(write.addr), write.data, write.size);
    return true;
}

bool AddressSpace::try_patch_private_code(u64 addr, u32 old_word, u32 new_word) {
    if (addr % alignof(u32)) return false;
    std::unique_lock lk(mu_, std::try_to_lock);
    if (!lk.owns_lock()) return false;
    const Region* region = accessible_region(addr, sizeof(u32), true);
    if (!region || region->type != MEM_PRIVATE || region->prot != PAGE_EXECUTE_READWRITE ||
        clean_.contains(align_down(addr, kPage))) return false;
    auto* instruction = gp<u32>(addr);
    if (!__atomic_compare_exchange_n(instruction, &old_word, new_word, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED))
        return false;
    auto* start = gp<char>(addr);
    __builtin___clear_cache(start, start + sizeof(u32));
    return true;
}

size_t AddressSpace::copy_guest(u64 addr, void* host, size_t size, bool write) {
    if (!size || !(write ? writable(addr, size) : readable(addr, size))) return 0;
    iovec storage{host, size};
    iovec guest{reinterpret_cast<void*>(addr), size};
    const ssize_t done = write ? process_vm_writev(getpid(), &storage, 1, &guest, 1, 0)
                               : process_vm_readv(getpid(), &storage, 1, &guest, 1, 0);
    return done > 0 ? static_cast<size_t>(done) : 0;
}
#endif

bool AddressSpace::clear_guard(u64 addr) {
    std::lock_guard lk(mu_);
    u64 page = align_down(addr, kPage);
    auto it = regions_.upper_bound(page);
    if (it == regions_.begin()) return false;
    --it;
    if (it->second.end <= page || it->second.state != MEM_COMMIT || !(it->second.prot & PAGE_GUARD)) return false;
    u32 prot = it->second.prot & ~PAGE_GUARD;
    mprotect(reinterpret_cast<void*>(page), kPage, host_prot(prot));
    apply(page, page + kPage, MEM_COMMIT, prot);
    return true;
}

}  // namespace pn
