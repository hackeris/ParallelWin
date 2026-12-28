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
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (!queue_image_template(dup(source), image_size, ranges)) return 2;
    while (image_templates_pending()) load_image_template_chunk();

    const auto worker = [&](int file, bool expect_hit, std::span<const ImageCopyRange> plan) {
        const pid_t pid = fork();
        if (pid < 0) return false;
        if (pid == 0) {
            AddressSpace::get().init();
            u64 address = 0;
            if (!nt_success(AddressSpace::get().map_view(address, image_size, MEM_IMAGE, PAGE_READWRITE,
                                                         -1, 0, false, {}))) _exit(3);
            bool moved = false;
            if (!nt_success(use_image_template(file, address, image_size, plan, moved)) || moved != expect_hit)
                _exit(4);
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
        !worker(source, false, different_plan) || !worker(source, false, different_protection))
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

    std::puts("Template reuse, private writes, layout mismatch, and source changes passed");
    if (image_template_code_synchronized()) std::puts("Synchronized executable template code passed");
    std::puts("Truncated file-backed images remained protected against guest read faults");
    return 0;
}
