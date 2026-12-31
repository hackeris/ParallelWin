// ARM64 NT entries copied into a suspended guest before its first thread runs.
#pragma once

#include <algorithm>
#include <array>
#include <iterator>
#include <map>

#include "vm.hpp"

namespace pn {

// A write can be split at either the source or the destination page boundary.
// Keep the union of successful byte ranges. Gaps must not contribute bytes from
// an unrelated instruction, even if both writes touched the same page.
class ChildStubWrites {
    std::map<u64, u64> ranges_;  // start -> exclusive end

public:
    void note(u64 start, u64 size) {
        if (!size || start > AddressSpace::kHighestUserAddress ||
            size - 1 > AddressSpace::kHighestUserAddress - start) return;
        auto it = ranges_.upper_bound(start);
        if (it != ranges_.begin() && std::prev(it)->second >= start) --it;
        else it = ranges_.emplace_hint(it, start, start);
        it->second = std::max(it->second, start + size);
        auto next = std::next(it);
        while (next != ranges_.end() && next->first <= it->second) {
            it->second = std::max(it->second, next->second);
            next = ranges_.erase(next);
        }
    }

    // Read the final bytes once, after the launcher has finished changing
    // them and their protection. Never read a guard page or join allocations.
    template<class Visitor>
    void visit(AddressSpace& vm, Visitor emit) const {
        std::array<u32, kPage / sizeof(u32)> words;
        for (auto [start, end] : ranges_) {
            u32 previous = 0;
            u64 allocation = 0;
            for (u64 at = align_up(start, 4), limit = align_down(end, 4); at < limit;) {
                const u64 n = std::min(limit - at, kPage - at % kPage);
                MemInfo info{};
                if (!vm.query(at, info) || info.State != MEM_COMMIT || info.Type != MEM_PRIVATE ||
                    !(info.Protect & 0xF0) || (info.Protect & PAGE_GUARD) ||
                    vm.copy_guest(at, words.data(), n, false) != n) {
                    previous = 0;
                } else {
                    if (allocation != info.AllocationBase) previous = 0;
                    allocation = info.AllocationBase;
                    for (u64 i = 0; i < n / 4; ++i) {
                        if ((previous & 0xFFE0001F) == 0xD4000001 && words[i] == 0xD65F03C0)  // SVC, RET
                            emit(at + i * 4 - 4, (previous >> 5) & 0xFFFF);
                        previous = words[i];
                    }
                }
                at += n;
            }
        }
    }
};

}  // namespace pn
