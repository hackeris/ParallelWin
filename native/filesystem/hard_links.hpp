#pragma once

#include <string>
#include <string_view>
#include <sys/stat.h>

namespace parallelwin {

// Multiple Windows names can refer to one file even when the host denies link().
// Only the private Windows volume owns a store. All paths are absolute, normalized
// host paths from the NT resolver. Name operations never follow a final symlink.
// This covers named regular files. A shared directory uses its own link support.
// Existing copies made by older releases have no identity record to reconnect.
// Recovery covers an interrupted guest process, not host power loss between
// writes. Moving the volume outside the app must preserve its extended attributes.
class HardLinks {
public:
    static constexpr std::string_view directory = ".nt-hardlinks";

    explicit HardLinks(std::string root);

    // POSIX conventions throughout. recover() completes a pending name operation
    // after an interrupted session. Readers never treat a malformed entry as data.
    int recover() const;
    int link(const std::string& source, const std::string& target, bool replace) const;
    int rename(const std::string& source, const std::string& target, bool replace) const;
    int remove(const std::string& name) const;

    // Resolve an existing directory entry given its lstat result. A return value
    // of 1 supplies the physical path and stat of a managed file. 0 leaves a
    // normal entry unchanged. The caller keeps the original name for NT queries.
    int resolve(const std::string& name, struct stat& info, std::string& data) const;
    int stat(const std::string& name, struct stat& info) const;
    static int count(int fd, struct stat& info);
    int open(const std::string& name, int flags) const;

private:
    bool owns(const std::string& name) const;
    std::string root_;
    std::string store_;
};

}
