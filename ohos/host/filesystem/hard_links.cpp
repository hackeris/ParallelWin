#include "hard_links.hpp"

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <limits.h>
#include <sys/file.h>
#include <sys/random.h>
#include <sys/xattr.h>
#include <unistd.h>
#include <utility>

namespace parallelwin {
namespace {

// A name is an empty file with a key. Its contents, attributes, locks and
// mappings belong to the original inode, reached through this volume's store.
using Key = uint64_t;
constexpr char key_attr[] = "user.nt.file-key";
constexpr char count_attr[] = "user.nt.link-count";
constexpr char pending_attr[] = "user.nt.link-change";
constexpr char store_attr[] = "user.nt.hard-links";
constexpr uint32_t format = 1;
constexpr uint32_t max_links = 1024;

struct File {
    int fd;
    explicit File(int fd = -1) : fd(fd) {}
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    ~File()
    {
        int saved = errno;
        if (fd >= 0) ::close(fd);
        errno = saved;
    }
};

int fail(int error)
{
    errno = error;
    return -1;
}

bool absent(int error)
{
    return error == ENODATA || error == EOPNOTSUPP;
}

std::string hex(Key key)
{
    char id[17];
    std::snprintf(id, sizeof id, "%016llx", static_cast<unsigned long long>(key));
    return id;
}

int new_key(Key& key)
{
    for (;;) {
        const auto n = getrandom(&key, sizeof key, 0);
        if (n == sizeof key && key) return 0;
        if (n < 0 && errno != EINTR) return -1;
        if (n == 0) return fail(EIO);
    }
}

int entry_key(const std::string& name, Key& key)
{
    const auto n = lgetxattr(name.c_str(), key_attr, &key, sizeof key);
    if (n < 0) return absent(errno) || errno == ENOENT ? 0 : -1;
    return n == sizeof key && key ? 1 : fail(EIO);
}

int read_count(const std::string& data, uint32_t& count)
{
    const auto n = lgetxattr(data.c_str(), count_attr, &count, sizeof count);
    if (n < 0) return -1;
    return n == sizeof count && count && count <= max_links ? 0 : fail(EIO);
}

int set_count(const std::string& path, uint32_t count)
{
    if (!count) return ::unlink(path.c_str()) == 0 || errno == ENOENT ? 0 : -1;
    return lsetxattr(path.c_str(), count_attr, &count, sizeof count, 0);
}

bool valid_entry(std::string_view relative)
{
    if (relative.empty() || relative.front() == '/' || relative.find('\0') != relative.npos ||
        relative.substr(0, relative.find('/')) == HardLinks::directory) return false;
    while (!relative.empty()) {
        const auto end = relative.find('/');
        const auto component = relative.substr(0, end);
        if (component.empty() || component == "." || component == "..") return false;
        if (end == relative.npos) return true;
        relative.remove_prefix(end + 1);
    }
    return false;
}

// At most two objects change when a name is published or removed. Store the
// counts before the operation, so a second recovery does not apply a delta twice.
struct Change {
    Key added, removed;
    uint32_t version, before_add, before_remove;
    char target[PATH_MAX];
};

class Mutation {
public:
    Mutation(const std::string& root, const std::string& store) : root(root), store(store) {}

    // The lock is process-shared and released by the host on process exit.
    // A volume with no managed links needs no store for deletes or renames.
    int lock(bool create)
    {
        volume.fd = ::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        if (volume.fd < 0) return -1;
        while (flock(volume.fd, LOCK_EX) < 0)
            if (errno != EINTR) return -1;
        bool made = false;
        if (create) {
            made = mkdir(store.c_str(), 0700) == 0;
            if (!made && errno != EEXIST) return -1;
        }
        directory.fd = ::open(store.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        if (directory.fd < 0) return !create && errno == ENOENT ? 0 : -1;
        if (made) {
            if (fsetxattr(directory.fd, store_attr, &format, sizeof format, XATTR_CREATE) == 0) return 0;
            const int error = errno;
            rmdir(store.c_str());
            return fail(error);
        }
        uint32_t version = 0;
        if (fgetxattr(directory.fd, store_attr, &version, sizeof version) != sizeof version || version != format)
            return fail(EIO);
        return recover();
    }

    int begin(const std::string& target, Key added, bool first)
    {
        Key removed = 0;
        if (entry_key(target, removed) < 0) return -1;
        if (!added && !removed) return 0;
        if (directory.fd < 0 || (added && added == removed)) return fail(EIO);
        Change change{};
        change.version = format;
        change.added = added;
        change.removed = removed;
        if (added) {
            change.before_add = 1;
            if (!first && read_count(path(added), change.before_add) < 0) return -1;
            if (change.before_add >= max_links) return fail(EMLINK);
        }
        if (removed && read_count(path(removed), change.before_remove) < 0) return -1;
        const auto relative = std::string_view(target).substr(root.size() + 1);
        if (!valid_entry(relative)) return fail(EINVAL);
        if (relative.size() >= sizeof change.target) return fail(ENAMETOOLONG);
        std::memcpy(change.target, relative.data(), relative.size());
        const size_t size = offsetof(Change, target) + relative.size() + 1;
        if (fsetxattr(directory.fd, pending_attr, &change, size, XATTR_CREATE) < 0) return -1;
        pending = true;
        return 0;
    }

    int finish(int result)
    {
        int saved = errno;
        if (pending && recover() < 0) return -1;
        errno = saved;
        return result;
    }

    int fresh_key(Key& key)
    {
        struct stat info{};
        for (;;) {
            if (new_key(key) < 0) return -1;
            if (lstat(path(key).c_str(), &info) < 0) return errno == ENOENT ? 0 : -1;
        }
    }

    int publish(const std::string& from, const std::string& to, Key key, bool first, bool replace)
    {
        if (first) {
            // Reserve the xattr before exchanging the original file. A host
            // failure here must leave its name and data available.
            if (set_count(from, 1) < 0 || stage(key) < 0) return -1;
            const std::string data = path(key);
            if (renameat2(directory.fd, "entry", AT_FDCWD, data.c_str(), RENAME_NOREPLACE) < 0 ||
                renameat2(AT_FDCWD, from.c_str(), AT_FDCWD, data.c_str(), RENAME_EXCHANGE) < 0) return -1;
        }
        if (stage(key) < 0) return -1;
        return renameat2(directory.fd, "entry", AT_FDCWD, to.c_str(), replace ? 0 : RENAME_NOREPLACE);
    }

private:
    const std::string& root;
    const std::string& store;
    File volume, directory;
    bool pending = false;

    std::string path(Key key) const { return store + '/' + hex(key); }

    int stage(Key key) const
    {
        File entry(openat(directory.fd, "entry", O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
        if (entry.fd < 0) return -1;
        return fsetxattr(entry.fd, key_attr, &key, sizeof key, XATTR_CREATE);
    }

    int recover() const
    {
        Change c{};
        auto n = fgetxattr(directory.fd, pending_attr, &c, sizeof c);
        if (n < 0) return errno == ENODATA ? 0 : -1;
        const auto prefix = offsetof(Change, target);
        if (size_t(n) <= prefix || c.version != format || c.added == c.removed ||
            c.before_add >= max_links || c.before_remove > max_links ||
            bool(c.added) != bool(c.before_add) || bool(c.removed) != bool(c.before_remove) ||
            c.target[size_t(n) - prefix - 1] || !valid_entry({c.target, size_t(n) - prefix - 1})) return fail(EIO);
        Key current = 0;
        if (entry_key(root + '/' + c.target, current) < 0) return -1;
        if (c.added) {
            auto data = path(c.added);
            Key staged = 0;
            struct stat info{};
            if (lstat(data.c_str(), &info) != 0) {
                if (errno != ENOENT || current == c.added || c.before_add != 1) return fail(EIO);
            } else {
                if (!S_ISREG(info.st_mode) || entry_key(data, staged) < 0) return fail(EIO);
                if (staged) {
                    // The source exchange did not happen. Only a marker is here.
                    if (staged != c.added || current == staged || ::unlink(data.c_str()) < 0) return fail(EIO);
                } else if (set_count(data, c.before_add + (current == c.added)) < 0) return -1;
            }
        }
        if (c.removed && set_count(path(c.removed), c.before_remove - (current != c.removed)) < 0) return -1;
        if (unlinkat(directory.fd, "entry", 0) < 0 && errno != ENOENT) return -1;
        return fremovexattr(directory.fd, pending_attr);
    }
};

}

HardLinks::HardLinks(std::string root) : root_(std::move(root)), store_(root_ + '/' + std::string(directory)) {}

bool HardLinks::owns(const std::string& name) const
{
    return !root_.empty() && name.size() > root_.size() && name.starts_with(root_) &&
           name[root_.size()] == '/' && valid_entry(std::string_view(name).substr(root_.size() + 1));
}

int HardLinks::recover() const
{
    Mutation op(root_, store_);
    return op.lock(false);
}

int HardLinks::resolve(const std::string& name, struct stat& info, std::string& data) const
{
    if (!S_ISREG(info.st_mode) || info.st_size != 0 || !owns(name)) return 0;
    Key key = 0;
    int rc = entry_key(name, key);
    if (rc <= 0) return rc;
    std::string backing = store_ + '/' + hex(key);
    if (lstat(backing.c_str(), &info) < 0) return -1;
    if (!S_ISREG(info.st_mode)) return fail(EIO);
    uint32_t count;
    if (read_count(backing, count) < 0) return -1;
    info.st_nlink = count;
    data = std::move(backing);
    return 1;
}

int HardLinks::stat(const std::string& name, struct stat& info) const
{
    if (lstat(name.c_str(), &info) < 0) return -1;
    std::string data;
    return resolve(name, info, data) < 0 ? -1 : 0;
}

int HardLinks::count(int fd, struct stat& info)
{
    if (!S_ISREG(info.st_mode) || info.st_nlink != 1) return 0;
    uint32_t count = 0;
    const auto n = fgetxattr(fd, count_attr, &count, sizeof count);
    if (n < 0) return absent(errno) ? 0 : -1;
    if (n != sizeof count || !count || count > max_links) return fail(EIO);
    info.st_nlink = count;
    return 0;
}

// A first link can be created between name resolution and open(). Inspect the
// descriptor we actually received. An old descriptor already names the data.
int HardLinks::open(const std::string& name, int flags) const
{
    if (flags & (O_CREAT | O_TRUNC | O_PATH)) return fail(EINVAL);
    int fd = ::open(name.c_str(), flags);
    if (fd < 0 || !owns(name)) return fd;
    struct stat info{};
    if (fstat(fd, &info) < 0) {
        File cleanup(fd);
        return -1;
    }
    if (!S_ISREG(info.st_mode) || info.st_size) return fd;
    Key key = 0;
    auto n = fgetxattr(fd, key_attr, &key, sizeof key);
    if (n < 0 && absent(errno)) return fd;
    File cleanup(fd);
    if (n < 0) return -1;
    if (n != sizeof key || !key) return fail(EIO);
    return ::open((store_ + '/' + hex(key)).c_str(), flags | O_NOFOLLOW);
}

int HardLinks::link(const std::string& source, const std::string& target, bool replace) const
{
    const bool managed = owns(source);
    if (managed != owns(target)) return fail(EXDEV);
    Mutation op(root_, store_);
    if (managed && op.lock(true) < 0) return -1;
    struct stat from{}, to{};
    if (lstat(source.c_str(), &from) < 0) return -1;
    if (S_ISDIR(from.st_mode)) return fail(EISDIR);
    if (!S_ISREG(from.st_mode)) return fail(EOPNOTSUPP);
    bool exists = lstat(target.c_str(), &to) == 0;
    if (!exists && errno != ENOENT) return -1;
    if (exists) {
        if (!replace) return fail(EEXIST);
        if (S_ISDIR(to.st_mode)) return fail(EISDIR);
        if (from.st_dev == to.st_dev && from.st_ino == to.st_ino) return 0;
    }

    Key added = 0, previous = 0;
    if (managed && (entry_key(source, added) < 0 || entry_key(target, previous) < 0)) return -1;
    if (added && added == previous) return 0;
    if (!added && !previous) {
        if (!exists) {
            if (::link(source.c_str(), target.c_str()) == 0) return 0;
        } else {
            // Never reserve a fixed sibling name or remove another file to make room.
            Key suffix{};
            if (new_key(suffix) < 0) return -1;
            const auto tmp = target.substr(0, target.rfind('/') + 1) + ".nt-" + hex(suffix);
            if (::link(source.c_str(), tmp.c_str()) == 0) {
                if (::rename(tmp.c_str(), target.c_str()) == 0) return 0;
                const auto error = errno;
                ::unlink(tmp.c_str());
                return fail(error);
            }
        }
        if (!managed || (errno != EACCES && errno != EPERM && errno != ENOSYS && errno != EOPNOTSUPP)) return -1;
    }
    const bool first = !added;
    if (first) {
        if (from.st_nlink != 1) return fail(EOPNOTSUPP);
        if (op.fresh_key(added) < 0) return -1;
    }
    if (op.begin(target, added, first) < 0) return -1;
    return op.finish(op.publish(source, target, added, first, replace));
}

int HardLinks::rename(const std::string& source, const std::string& target, bool replace) const
{
    const bool managed = owns(source);
    if (managed != owns(target)) return fail(EXDEV);
    if (!managed || !replace)
        return renameat2(AT_FDCWD, source.c_str(), AT_FDCWD, target.c_str(), replace ? 0 : RENAME_NOREPLACE);
    Mutation op(root_, store_);
    if (op.lock(false) < 0) return -1;
    Key added = 0, previous = 0;
    if (entry_key(source, added) < 0 || entry_key(target, previous) < 0) return -1;
    if (added && added == previous) return 0;
    if (previous && op.begin(target, 0, false) < 0) return -1;
    return op.finish(::rename(source.c_str(), target.c_str()));
}

int HardLinks::remove(const std::string& name) const
{
    if (!owns(name)) return ::remove(name.c_str());
    Mutation op(root_, store_);
    if (op.lock(false) < 0 || op.begin(name, 0, false) < 0) return -1;
    return op.finish(::remove(name.c_str()));
}
}
