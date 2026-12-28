#include "windows_root.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace {
constexpr std::string_view root_prefix = "rootfs-";
constexpr size_t root_name_size = root_prefix.size() + 6;
constexpr char active_root[] = "/active-root";
}

std::string windows_root(const std::string& home)
{
    const int fd = open((home + active_root).c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd >= 0) {
        char name[root_name_size + 1];
        const auto size = read(fd, name, sizeof(name));
        close(fd);
        if (size == root_name_size) {
            const std::string_view id(name, root_name_size);
            if (id.starts_with(root_prefix) && id.substr(root_prefix.size()).find_first_not_of(
                    "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") == std::string_view::npos) {
                return home + '/' + std::string(id);
            }
        }
    }
    return home + "/rootfs";
}

bool activate_windows_root(const std::string& home, const std::string& staged)
{
    std::string marker = home + active_root + ".XXXXXX";
    const int fd = mkstemp(marker.data());
    if (fd < 0) return false;

    std::string root = home + '/' + std::string(root_prefix) + "XXXXXX";
    const bool allocated = mkdtemp(root.data()) != nullptr;
    const std::string_view id(root.data() + home.size() + 1, root_name_size);
    const bool written = allocated && write(fd, id.data(), id.size()) == static_cast<ssize_t>(id.size()) && fsync(fd) == 0;
    const int closed = close(fd);
    if (written && closed == 0 && rename(staged.c_str(), root.c_str()) == 0) {
        if (rename(marker.c_str(), (home + active_root).c_str()) == 0) return true;
        rename(root.c_str(), staged.c_str());
    }
    if (allocated) rmdir(root.c_str());
    unlink(marker.c_str());
    return false;
}
