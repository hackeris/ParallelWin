#include "image_template.hpp"
#include "vm.hpp"

#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cstdio>
#include <cstdlib>

namespace pn {
// Link the VM and template code without booting the ARM64 guest runtime.
bool g_ec = false, g_wow_up = false;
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
    constexpr unsigned char original = 23;
    constexpr unsigned char modified = 97;
    const std::array ranges{ImageCopyRange{image_offset, file_offset, 1}};
    const std::array different_plan{ImageCopyRange{image_offset + 2, file_offset, 1}};

    const int source = memfd_create("image-template-fixture", MFD_CLOEXEC);
    if (source < 0 || pwrite(source, &original, 1, file_offset) != 1) return 1;
    setenv("POCKETNT_INHERITED_IMAGES", "1", 1);
    if (!queue_image_template(dup(source), image_size, ranges)) return 2;
    while (image_templates_pending()) load_image_template_chunk();

    const auto worker = [&](int file, bool expect_hit, std::span<const ImageCopyRange> plan) {
        const pid_t pid = fork();
        if (pid < 0) return false;
        if (pid == 0) {
            u64 address = 0x1000000;
            if (!nt_success(AddressSpace::get().map_view(address, image_size, MEM_IMAGE, PAGE_READWRITE,
                                                         -1, 0, false, {}))) _exit(3);
            bool moved = false;
            if (!nt_success(use_image_template(file, address, image_size, plan, moved)) || moved != expect_hit)
                _exit(4);
            auto* memory = reinterpret_cast<volatile unsigned char*>(address);
            if (memory[image_offset] != (expect_hit ? original : 0) || memory[image_offset + 1] != 0) _exit(5);
            memory[image_offset] = modified;
            if (memory[image_offset] != modified) _exit(6);
            _exit(nt_success(AddressSpace::get().unmap_view(address)) ? 0 : 7);
        }
        int status;
        return waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
    };

    if (!worker(source, true, ranges) || !worker(source, true, ranges) || !worker(source, false, different_plan))
        return 8;
    const int replacement = memfd_create("image-template-replacement", MFD_CLOEXEC);
    if (replacement < 0 || pwrite(replacement, &modified, 1, file_offset) != 1 ||
        !worker(replacement, false, ranges)) return 9;
    close(replacement);
    if (pwrite(source, &modified, 1, file_offset) != 1 || !worker(source, false, ranges)) return 10;
    close(source);
    std::puts("Template reuse, private writes, layout mismatch, and source changes passed");
    return 0;
}
