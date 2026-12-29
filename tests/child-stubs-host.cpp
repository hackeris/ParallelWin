// Verify entry discovery against the guest VM without executing guest code.
#include "child_stubs.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

namespace pn {
// The host test links vm.cpp without the ARM64 runtime.
bool g_ec = false, g_wow_up = false;
int g_verbose = 0;
bool log_details() { return false; }
void logf(const char*, ...) {}
[[noreturn]] void fatal(const char*, ...) { std::abort(); }
void pieces_unmapped(u64) {}
void ec_mark(u64, u64, bool) {}
StackGrowth grow_stack(u64) { std::abort(); }  // Discovery must not touch a guard page.
}  // namespace pn

namespace {
using namespace pn;
using Entries = std::vector<std::pair<u64, u32>>;
constexpr std::array<u32, 2> entry{0xD4000021, 0xD65F03C0};
auto& vm = AddressSpace::get();

void check(bool ok, const char* step) {
    if (!ok) {
        std::fprintf(stderr, "Failed: %s\n", step);
        std::exit(1);
    }
}

void protect(u64 page, u32 protection) {
    u64 size = kPage;
    u32 old = 0;
    check(nt_success(vm.protect(page, size, protection, old)), "protect");
}

Entries collect(const ChildStubWrites& writes) {
    Entries entries;
    writes.visit(vm, [&](u64 address, u32 number) { entries.emplace_back(address, number); });
    return entries;
}
}  // namespace

int main() {
    u64 base = 0, size = 2 * kPage;
    check(nt_success(vm.allocate(base, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)), "allocate");
    const u64 second = base + kPage;
    const u64 site = second - 4;
    const Entries expected{{site, 1}};
    std::memcpy(gp<void>(site), entry.data(), sizeof entry);

    ChildStubWrites writes;
    writes.note(site, 8);
    check(collect(writes).empty(), "non-executable data");
    protect(base, PAGE_EXECUTE_READ);
    check(collect(writes).empty(), "non-executable second instruction");
    protect(second, PAGE_EXECUTE_READ);
    check(collect(writes) == expected, "page boundary");

    for (u64 split = 1; split < 8; ++split) {
        ChildStubWrites forward, reverse;
        forward.note(site, split);
        forward.note(site + split, 8 - split);
        reverse.note(site + split, 8 - split);
        reverse.note(site, split);
        check(collect(forward) == expected, "split write");
        check(collect(reverse) == expected, "reverse order");
    }

    ChildStubWrites partial;
    partial.note(site - 3, 6);
    partial.note(site + 4, 5);
    check(collect(partial).empty(), "unwritten gap");
    partial.note(site + 2, 4);
    partial.note(site, 8);
    check(collect(partial) == expected, "overlaps must not duplicate entries");

    protect(second, PAGE_EXECUTE_READ | PAGE_GUARD);
    check(collect(writes).empty(), "guarded page");
    MemInfo info{};
    check(vm.query(second, info) && (info.Protect & PAGE_GUARD), "preserve guard");
    protect(second, PAGE_READWRITE);
    *gp<u32>(second) = 0;
    protect(second, PAGE_EXECUTE_READ);
    check(collect(writes).empty(), "overwritten return");

    protect(base, PAGE_READWRITE);
    std::memcpy(gp<void>(base + 8), entry.data(), sizeof entry);
    std::memcpy(gp<void>(base + 23), entry.data(), sizeof entry);
    protect(base, PAGE_EXECUTE_READ);
    writes.note(base + 1, 40);
    check(collect(writes) == Entries{{base + 8, 1}}, "same page, aligned entries only");
    size = 0;
    check(nt_success(vm.free(base, size, MEM_RELEASE)), "release");
    check(collect(writes).empty(), "released pages");
    std::puts("CHILD_STUBS_OK");
}
