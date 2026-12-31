#include "image.hpp"
#include "image_template.hpp"
#include "vm.hpp"

#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace pn {
// Link the VM and template code without booting the ARM64 guest runtime.
bool g_ec = false, g_wow_up = false;
int g_verbose = 0;
bool log_details() { return false; }
void logf(const char*, ...) {}
[[noreturn]] void fatal(const char*, ...) { std::abort(); }
void pieces_unmapped(u64) {}
void ec_mark(u64, u64, bool) {}
bool read_image_bytes(int fd, void* dest, size_t len, u64 offset)
{
    return pread(fd, dest, len, offset) == static_cast<ssize_t>(len);
}
int code_template_offers = 0;
void offer_image_template(int, u32, std::span<const ImageCopyRange>) { ++code_template_offers; }
Object::~Object() = default;
Section::~Section() { if (fd >= 0) close(fd); }
} // namespace pn

int main()
{
    using namespace pn;
    constexpr u32 image_size = 1024 * 1024;
    constexpr u32 file_offset = 33;
    constexpr u32 image_offset = 4096;
    constexpr u32 code_offset = 2 * kPage;
    constexpr u32 code_file_offset = 97;
    constexpr std::array<u32, 2> instructions{0x528008a0, 0xd65f03c0};  // mov w0, #69 followed by ret
    constexpr unsigned char original = 23;
    constexpr unsigned char modified = 97;
    const std::array ranges{ImageCopyRange{image_offset, file_offset, 1},
                            ImageCopyRange{code_offset, code_file_offset, sizeof instructions, 1}};
    auto different_plan = ranges;
    different_plan.front().target_offset += 2;
    auto different_protection = ranges;
    different_protection.back().executable = 0;

    const int source = memfd_create("image-template-fixture", MFD_CLOEXEC);
    if (source < 0 || pwrite(source, &original, 1, file_offset) != 1 ||
        pwrite(source, instructions.data(), sizeof instructions, code_file_offset) != sizeof instructions) return 1;
    setenv("POCKETNT_INHERITED_IMAGES", "1", 1);
    setenv("POCKETNT_SYNC_IMAGE_TEMPLATES", "1", 1);
    setenv("POCKETNT_INPLACE_IMAGE_TEMPLATES", "1", 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (!queue_image_template(dup(source), image_size, ranges)) return 2;
    while (image_templates_pending()) load_image_template_chunk();

    const auto worker = [&](int file, bool expect_hit, std::span<const ImageCopyRange> plan, bool inplace = false) {
        const pid_t pid = fork();
        if (pid < 0) return false;
        if (pid == 0) {
            AddressSpace::get().init();
            u64 address = 0;
            if (inplace) {
                auto section = std::make_shared<Section>();
                section->fd = dup(file);
                section->img.image_base = 0x180000000;
                u64 preferred = section->img.image_base;
                if (adopt_image_template(section, image_size, plan, address)) _exit(29);
                auto& space = AddressSpace::get();
                if (!nt_success(space.map_view(preferred, kPage, MEM_PRIVATE, PAGE_READWRITE,
                                               -1, 0, false, {}))) _exit(30);
                if (!adopt_image_template(section, image_size, plan, address) || address == preferred ||
                    address % kAllocationGranularity || space.section_at(address) != section) _exit(31);
                MemInfo mapped{};
                if (!space.query(address, mapped) || mapped.Type != MEM_IMAGE ||
                    mapped.RegionSize != image_size || mapped.Protect != PAGE_READWRITE) _exit(32);
            } else {
                if (!nt_success(AddressSpace::get().map_view(address, image_size, MEM_IMAGE, PAGE_READWRITE,
                                                             -1, 0, false, {}))) _exit(3);
                bool moved = false;
                if (!nt_success(use_image_template(file, address, image_size, plan, moved)) || moved != expect_hit)
                    _exit(4);
            }
            auto* memory = reinterpret_cast<volatile unsigned char*>(address);
            if (memory[image_offset] != (expect_hit ? original : 0) || memory[image_offset + 1] != 0) _exit(5);
            memory[image_offset] = modified;
            if (memory[image_offset] != modified) _exit(6);
#if defined(__aarch64__)
            if (expect_hit && image_template_code_synchronized()) {
                u64 code = address + code_offset;
                u64 bytes = kPage;
                u32 old;
                if (!nt_success(AddressSpace::get().protect(code, bytes, PAGE_EXECUTE_READ, old))) _exit(11);
                const auto call = reinterpret_cast<unsigned(*)()>(code);
                if (call() != 69) _exit(12);
            }
#endif
            _exit(nt_success(AddressSpace::get().unmap_view(address)) ? 0 : 7);
        }
        int status;
        if (waitpid(pid, &status, 0) != pid) return false;
        if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return true;
        std::fprintf(stderr, "Image template worker failed with wait status %#x\n", status);
        return false;
    };

    if (!worker(source, true, ranges) || !worker(source, true, ranges) ||
        !worker(source, false, different_plan) || !worker(source, false, different_protection) ||
        !worker(source, true, ranges, true) || !worker(source, true, ranges, true))
        return 8;
    const int replacement = memfd_create("image-template-replacement", MFD_CLOEXEC);
    if (replacement < 0 || pwrite(replacement, &modified, 1, file_offset) != 1 ||
        !worker(replacement, false, ranges)) return 9;
    close(replacement);
    if (pwrite(source, &modified, 1, file_offset) != 1 || !worker(source, false, ranges)) return 10;
    close(source);

    auto& memory = AddressSpace::get();
    memory.init();
    const int backing = memfd_create("image-template-truncation", MFD_CLOEXEC);
    if (backing < 0 || ftruncate(backing, kPage) != 0 || pwrite(backing, &original, 1, 0) != 1) return 13;
    u64 address = 0;
    if (!nt_success(memory.map_view(address, kPage, MEM_IMAGE, PAGE_READONLY, backing, 0, false, {}))) return 14;
    unsigned char read = 0;
    if (!memory.try_read_guest(address, &read, 1) || read != original) return 15;
    if (ftruncate(backing, 0) != 0 || memory.try_read_guest(address, &read, 1)) return 16;
    if (!nt_success(memory.unmap_view(address))) return 17;
    close(backing);

    constexpr u32 cached_code_offset = 64 * 1024;
    constexpr u32 cached_code_size = 512 * 1024;
    const int layout = memfd_create("image-template-cached-layout", MFD_CLOEXEC);
    if (layout < 0 || ftruncate(layout, image_size) != 0 || pwrite(layout, &original, 1, 0) != 1 ||
        pwrite(layout, instructions.data(), sizeof instructions, cached_code_offset) != sizeof instructions) return 18;
    const std::array code_plan{ImageCopyRange{0, cached_code_offset, cached_code_size, 1}};
    const std::array code_parts{AddressSpace::ImagePart{cached_code_offset, cached_code_offset + cached_code_size}};
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (!queue_image_template(dup(layout), cached_code_size, code_plan)) return 19;
    while (image_templates_pending()) load_image_template_chunk();

    const auto cached_worker = [&](bool expect_hit, unsigned char expected) {
        const pid_t pid = fork();
        if (pid < 0) return false;
        if (pid == 0) {
            u64 mapped = 0;
            if (!nt_success(memory.map_cached_image(mapped, image_size, layout, {}, 0, code_parts))) _exit(20);
            const auto* data = reinterpret_cast<const unsigned char*>(mapped);
            if (data[0] != expected || code_template_offers != (expect_hit ? 0 : 1)) _exit(21);
            u64 code = mapped + cached_code_offset, code_bytes = cached_code_size;
            u32 old;
            if (!nt_success(memory.protect(code, code_bytes, PAGE_EXECUTE_READ, old))) _exit(22);
#if defined(__aarch64__)
            if (reinterpret_cast<unsigned(*)()>(code)() != 69) _exit(23);
#endif
            u64 header = mapped, header_bytes = kPage;
            if (!nt_success(memory.protect(header, header_bytes, PAGE_WRITECOPY, old))) _exit(24);
            *reinterpret_cast<unsigned char*>(header) = 0;
            unsigned char stored = 0;
            if (pread(layout, &stored, 1, 0) != 1 || stored != expected) _exit(25);
            _exit(nt_success(memory.unmap_view(mapped)) ? 0 : 26);
        }
        int status;
        if (waitpid(pid, &status, 0) != pid) return false;
        if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return true;
        std::fprintf(stderr, "Cached image worker failed with wait status %#x\n", status);
        return false;
    };
    if (!cached_worker(true, original) || !cached_worker(true, original)) return 27;
    if (pwrite(layout, &modified, 1, 0) != 1 || !cached_worker(false, modified)) return 28;
    close(layout);

    std::puts("Template reuse, private writes, layout mismatch, and source changes passed");
    std::puts("In-place templates preserved a free preferred base, private writes and guest memory metadata");
    if (image_template_code_synchronized()) std::puts("Synchronized executable template code passed");
    std::puts("Truncated file-backed images remained protected against guest read faults");
    std::puts("Cached layouts reused executable ranges while preserving private data and source invalidation");
    return 0;
}
