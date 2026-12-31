// In the HarmonyOS app sandbox, symlink() can fail with EACCES.
// Keep the Windows reparse buffer on the empty file or directory. It moves with the
// inode. Targets are always NT paths and go back through the guest path resolver.
#include "fs.hpp"

#ifdef __OHOS__
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/xattr.h>
#include <unistd.h>

#include "file.hpp"

namespace pn {
namespace {

struct ReparseHeader {
    u32 tag;
    u16 length, reserved;
    u16 offset, size, display_offset, display_size;
};
static_assert(sizeof(ReparseHeader) == 16);

bool private_path(const std::string& host) {
    const auto& root = fs_root();
    return !root.empty() && host.size() > root.size() && host.starts_with(root) && host[root.size()] == '/';
}

// Accept aliases of the same Windows volume, including the target form used by junctions.
bool private_target(std::u16string& to) {
    if (to.starts_with(u"\\??\\")) to.erase(0, 4);
    if (to.size() >= 3 && (to[0] == u'C' || to[0] == u'c') && to[1] == u':' && to[2] == u'\\') return true;
    const auto& volume = volumes().front();
    for (const auto& prefix : {volume.device(), volume.name()}) {
        if (to.size() <= prefix.size() || to[prefix.size()] != u'\\' ||
            upcase(to.substr(0, prefix.size())) != upcase(prefix)) continue;
        to.replace(0, prefix.size(), volume.drive());
        return true;
    }
    return false;
}

NTSTATUS decode_link(const std::string& host, const struct stat& sb, const std::vector<u8>& data, Link& link) {
    constexpr NTSTATUS invalid = 0xC0000278;  // STATUS_IO_REPARSE_DATA_INVALID
    if (!private_path(host)) return st::ACCESS_DENIED;
    if (data.size() < sizeof(ReparseHeader) || data.size() > kReparseMax) return invalid;
    ReparseHeader h;
    std::memcpy(&h, data.data(), sizeof h);
    if (h.tag != kJunction && h.tag != kSymbolicLink) return st::INVALID_DEVICE_REQUEST;
    const size_t text = h.tag == kJunction ? 16 : 20;
    if (data.size() != 8u + h.length || text + h.offset + h.size > data.size() ||
        text + h.display_offset + h.display_size > data.size() || !h.size ||
        ((h.offset | h.size | h.display_offset | h.display_size) & 1)) return invalid;
    if (h.tag == kJunction && !S_ISDIR(sb.st_mode)) return st::NOT_A_DIRECTORY;
    if (!S_ISDIR(sb.st_mode) && (!S_ISREG(sb.st_mode) || sb.st_size)) return invalid;
    u32 flags = 0;
    if (h.tag == kSymbolicLink) std::memcpy(&flags, data.data() + sizeof h, sizeof flags);
    if (flags & ~1u) return invalid;
    std::u16string to(h.size / 2, 0);
    std::memcpy(to.data(), data.data() + text + h.offset, h.size);
    if (to.find(u'\0') != to.npos) return invalid;
    for (auto& ch : to)
        if (ch == u'/') ch = u'\\';
    if (flags & 1) {
        if (to.starts_with(u"\\\\") || to.find(u':') != to.npos) return invalid;
        const auto parent = host_to_dos(host.substr(0, host.rfind('/')));
        to = to.front() == u'\\' ? parent.substr(0, 2) + to : parent + u"\\" + to;
    }
    if (!private_target(to)) return st::ACCESS_DENIED;
    link.tag = h.tag;
    link.directory = S_ISDIR(sb.st_mode);
    link.relative = flags & 1;
    link.substitute = dos_to_nt(to);
    return st::SUCCESS;
}

}  // namespace

int create_relative_file_link(const std::string& host, const std::string& target) {
    auto name = widen(target);
    if (name.empty() || name.front() == u'/' || name.front() == u'\\' || name.find(u':') != name.npos ||
        name.find(u'\0') != name.npos || !private_path(host)) return EINVAL;
    if (name.size() > (kReparseMax - 20) / 4) return ENAMETOOLONG;
    for (auto& ch : name)
        if (ch == u'/') ch = u'\\';

    // Use the same relative IO_REPARSE_TAG_SYMLINK buffer as FSCTL_SET_REPARSE_POINT.
    const auto bytes = static_cast<u16>(name.size() * sizeof(char16_t));
    ReparseHeader h{kSymbolicLink, static_cast<u16>(12 + 2 * bytes), 0, 0, bytes, bytes, bytes};
    const u32 flags = 1;
    std::vector<u8> data(8 + h.length);
    std::memcpy(data.data(), &h, sizeof h);
    std::memcpy(data.data() + sizeof h, &flags, sizeof flags);
    std::memcpy(data.data() + 20, name.data(), bytes);
    std::memcpy(data.data() + 20 + bytes, name.data(), bytes);

    int fd = open(host.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0644);
    if (fd < 0) return errno;
    const int error = fsetxattr(fd, kReparseAttribute, data.data(), data.size(), XATTR_CREATE) ? errno : 0;
    close(fd);
    if (error) unlink(host.c_str());
    return error;
}

NTSTATUS write_reparse(const std::string& host, const struct stat& sb, const std::vector<u8>& data) {
    Link link;
    const NTSTATUS status = decode_link(host, sb, data, link);
    if (!nt_success(status)) return status;
    Link previous;
    if (guest_link(host, sb, previous) && link.tag != previous.tag) return 0xC0000277;  // STATUS_IO_REPARSE_TAG_MISMATCH
    return lsetxattr(host.c_str(), kReparseAttribute, data.data(), data.size(), 0) == 0 ? st::SUCCESS : errno_status(errno);
}

bool guest_link(const std::string& host, const struct stat& sb, Link& out, std::vector<u8>* raw) {
    if ((!S_ISDIR(sb.st_mode) && !(S_ISREG(sb.st_mode) && sb.st_size == 0)) || !private_path(host)) return false;
    const auto n = lgetxattr(host.c_str(), kReparseAttribute, nullptr, 0);
    if (n < static_cast<ssize_t>(sizeof(ReparseHeader)) || n > kReparseMax) return false;
    std::vector<u8> data(static_cast<size_t>(n));
    if (lgetxattr(host.c_str(), kReparseAttribute, data.data(), data.size()) != n ||
        !nt_success(decode_link(host, sb, data, out))) return false;
    if (raw) *raw = std::move(data);
    return true;
}

}  // namespace pn
#endif
