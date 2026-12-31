// Security descriptors. Nothing here is enforced. An object is the user's and Everyone may do anything
// with it, but for the folders of Windows and of its programs, which programs look at before they trust what is there; until a program gives a file or directory a descriptor: that one is kept beside the file, in
// an extended attribute of the host's, because programs look at what they wrote (the Recycle Bin does).
#include <strings.h>
#include <sys/stat.h>
#include <sys/xattr.h>

#include <cstring>
#include <initializer_list>
#include <string>

#include "../file.hpp"
#include "../fs.hpp"
#include "../log.hpp"
#include "../registry.hpp"
#include "../syscall.hpp"
#include "../thread.hpp"
#include "../vm.hpp"
#include "../win32k/session.hpp"
#include "token.hpp"

namespace pn {

namespace {

constexpr char kSecurity[] = "user.nt.security";
constexpr u32 kOwner = 1, kGroup = 2, kDacl = 4, kLabel = 0x10;
constexpr u32 kProtectDacl = 0x80000000, kUnprotectDacl = 0x20000000;
constexpr u16 kSaclPresent = 0x10, kDaclPresent = 0x4, kDaclBits = 0x4 | 0x8 | 0x100 | 0x400 | 0x1000, kDaclProtected = 0x1000, kSelfRelative = 0x8000;
constexpr size_t kMax = 3000;  // what the host keeps with the file at most

struct Descriptor {
    u16 control = 0;  // of the DACL only
    std::string owner, group, dacl, label;
};

u32 sid_size(u64 sid) { return 8 + 4u * gp<u8>(sid)[1]; }

// Either form: absolute (pointers) or self-relative (offsets).
Descriptor read_descriptor(u64 sd) {
    Descriptor d;
    u16 control = *gp<u16>(sd + 2);
    bool relative = control & kSelfRelative;
    auto part = [&](int i) -> u64 {
        if (!relative) return *gp<u64>(sd + 8 + 8 * i);
        u32 off = *gp<u32>(sd + 4 + 4 * i);
        return off ? sd + off : 0;
    };
    d.control = control & kDaclBits;
    if (u64 p = part(0)) d.owner.assign(gp<char>(p), sid_size(p));
    if (u64 p = part(1)) d.group.assign(gp<char>(p), sid_size(p));
    if (u64 p = part(3); p && (control & kDaclPresent)) d.dacl.assign(gp<char>(p), *gp<u16>(p + 2));
    return d;
}

std::string write_descriptor(const Descriptor& d, u32 what) {
    std::string out(20, '\0');
    u16 control = kSelfRelative;
    auto part = [&](int at, const std::string& bytes) {
        if (bytes.empty()) return;
        u32 off = static_cast<u32>(out.size());
        std::memcpy(&out[at], &off, 4);
        out += bytes;
        out.resize(align_up(out.size(), 4));
    };
    out[0] = 1;  // SECURITY_DESCRIPTOR_REVISION
    if (what & kOwner) part(4, d.owner);
    if (what & kGroup) part(8, d.group);
    if (what & kDacl) {
        control |= d.control;
        part(16, d.dacl);
    }
    if ((what & kLabel) && !d.label.empty()) {
        control |= kSaclPresent;
        part(12, d.label);
    }
    std::memcpy(&out[2], &control, 2);
    return out;
}

struct Ace {
    u32 mask;
    u8 authority;
    std::initializer_list<u32> sid;
};

std::string make_dacl(std::initializer_list<Ace> aces, u8 flags) {
    std::string out(8, '\0');
    u16 count = 0;
    for (const Ace& a : aces) {
        alignas(4) u8 b[48] = {};
        const u16 size = static_cast<u16>(8 + write_sid(reinterpret_cast<u64>(b) + 8, a.authority, a.sid));
        b[1] = flags;
        std::memcpy(b + 2, &size, 2);
        std::memcpy(b + 4, &a.mask, 4);
        out.append(reinterpret_cast<char*>(b), size);
        ++count;
    }
    const u16 size = static_cast<u16>(out.size());
    out[0] = 2;  // ACL_REVISION
    std::memcpy(&out[2], &size, 2);
    std::memcpy(&out[4], &count, 2);
    return out;
}

constexpr u32 kAll = 0x1F01FF, kReadAndRun = 0x1200A9;
constexpr u8 kInherit = 3;  // OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE

Descriptor default_descriptor(Account owner = Account::User) {
    Descriptor d;
    alignas(4) u8 b[64] = {};
    d.owner.assign(reinterpret_cast<char*>(b), write_account_sid(reinterpret_cast<u64>(b), owner));
    d.group = d.owner;
    d.dacl = make_dacl({{kAll, 1, {0}}}, kInherit);  // Everyone
    d.control = kDaclPresent;
    return d;
}

// 0: neither, 1: the drive with Windows or a folder that Windows' setup makes there, 2: what is in such a folder.
int system_place(const std::string& path) {
    const std::string& c = volumes().front().host;
    if (path.compare(0, c.size(), c) != 0) return 0;
    if (path.size() <= c.size() + 1) return 1;
    if (path[c.size()] != '/') return 0;
    const size_t from = c.size() + 1, end = path.find('/', from);
    const std::string top = path.substr(from, end == std::string::npos ? end : end - from);
    bool ours = false;
    for (const char* name : {"Windows", "Program Files", "Program Files (x86)"}) ours |= !strcasecmp(top.c_str(), name);
    if (!ours) return 0;
    if (end == std::string::npos) return 1;
    // Everyone may put something there.
    return !strncasecmp(path.c_str() + from, "Windows/Temp", 12) && (path.size() == from + 12 || path[from + 12] == '/') ? 0 : 2;
}

Descriptor system_descriptor(int place, bool directory) {
    Descriptor d;
    alignas(4) u8 b[64] = {};
    const u64 at = reinterpret_cast<u64>(b);
    // TrustedInstaller, and Administrators for what was installed
    const u32 n = place == 1 ? write_sid(at, 5, {80, 956008885, 3418522649, 1831038044, 1853292631, 2271478464}) : write_sid(at, 5, {32, 544});
    d.owner.assign(reinterpret_cast<char*>(b), n);
    d.group = d.owner;
    // SYSTEM, Administrators, Users
    d.dacl = make_dacl({{kAll, 5, {18}}, {kAll, 5, {32, 544}}, {kReadAndRun, 5, {32, 545}}}, directory ? kInherit : 0);
    d.control = kDaclPresent;
    return d;
}

Descriptor descriptor_of(const std::string& path, int fd = -1) {
    if (path.empty() && fd < 0) return default_descriptor();
    char b[kMax];
    const ssize_t n = fd >= 0 ? fgetxattr(fd, kSecurity, b, sizeof b)
                              : getxattr(path.c_str(), kSecurity, b, sizeof b);
    if (n >= 20) return read_descriptor(reinterpret_cast<u64>(b));
    const int place = system_place(path);
    if (!place) return default_descriptor();
    struct stat sb;
    const int result = fd >= 0 ? fstat(fd, &sb) : stat(path.c_str(), &sb);
    return system_descriptor(place, result == 0 && S_ISDIR(sb.st_mode));
}

int security_fd(const File& file) {
    // Regular files and directories keep the same identity across a rename.
    // An O_PATH handle for a link itself cannot be used with fgetxattr.
    return file.dev == Device::Disk && !file.link ? file.fd : -1;
}

std::string path_of(const File& file) {
    const auto& name = file.host_path;
    struct stat sb{};
    std::string data;
    if (!name.empty() && lstat(name.c_str(), &sb) == 0 && hard_links().resolve(name, sb, data) > 0) return data;
    return name;
}

// Desktops and window stations are no handles of the kernel's: there is one of each (win32k/misc.cpp).
bool has_descriptor(u64 handle) {
    return handles().get(handle) || handle == kCurrentProcess || handle == kCurrentThread || win32k::desktop_or_station(handle);
}

// Tokens, processes and threads always have a mandatory label, and programs count on it: the sandbox of Chromium takes the
// first ACE without looking whether there is one. Files have one only if somebody gave it to them.
std::string label_of(u64 handle) {
    u32 mask = 3;  // SYSTEM_MANDATORY_LABEL_NO_WRITE_UP, NO_READ_UP
    std::shared_ptr<Token> token;
    if (handle != kCurrentProcess && handle != kCurrentThread) {
        auto o = handles().get(handle);
        if (!o) return {};
        if (o->type == ObjType::Token) token = std::static_pointer_cast<Token>(o), mask = 1;
        else if (o->type != ObjType::Process && o->type != ObjType::Thread) return {};
    }
    if (!token) token = process_token();
    u8 b[40] = {};
    const u32 sid = write_sid(reinterpret_cast<u64>(b) + 16, 16, {integrity(*token)});
    const u16 ace = static_cast<u16>(8 + sid), acl = static_cast<u16>(8 + ace), count = 1;
    b[0] = 2;  // ACL_REVISION
    std::memcpy(b + 2, &acl, 2);
    std::memcpy(b + 4, &count, 2);
    b[8] = 0x11;  // SYSTEM_MANDATORY_LABEL_ACE_TYPE
    std::memcpy(b + 10, &ace, 2);
    std::memcpy(b + 12, &mask, 4);
    return std::string(reinterpret_cast<char*>(b), acl);
}

}  // namespace

Account pipe_creator_account(u64 sd) {
    const Account creator = effective_token()->account;
    if (!sd) return creator;
    auto& memory = AddressSpace::get();
    if (!memory.readable(sd, 4) || *gp<u8>(sd) != 1) return Account::User;
    u64 owner;
    if (*gp<u16>(sd + 2) & kSelfRelative) {
        if (!memory.readable(sd + 4, sizeof(u32))) return Account::User;
        const u32 offset = *gp<u32>(sd + 4);
        owner = offset ? sd + offset : 0;
    } else {
        if (!memory.readable(sd + 8, sizeof(u64))) return Account::User;
        owner = *gp<u64>(sd + 8);
    }
    // An ACL without an owner still gets the creator's default owner.
    if (!owner) return creator;
    alignas(4) u8 sid[64]{};
    const auto size = write_account_sid(reinterpret_cast<u64>(sid), creator);
    if (memory.readable(owner, size) && !std::memcmp(gp<void>(owner), sid, size)) return creator;
    // Setting an owner different from the creator needs the security API's
    // explicit owner support. Keep the existing default for that case.
    return Account::User;
}

static void change_descriptor(Descriptor& d, const Descriptor& given, u32 what) {
    if ((what & kOwner) && !given.owner.empty()) d.owner = given.owner;
    if ((what & kGroup) && !given.group.empty()) d.group = given.group;
    if ((what & kDacl) && (given.control & kDaclPresent)) {
        d.dacl = given.dacl;
        d.control = given.control;
        if (what & kProtectDacl) d.control |= kDaclProtected;
        if (what & kUnprotectDacl) d.control &= ~kDaclProtected;
    }
}

static void set_security(const std::string& path, int fd, u64 sd, u32 what) {
    Descriptor d = descriptor_of(path, fd);
    change_descriptor(d, read_descriptor(sd), what);
    std::string all = write_descriptor(d, kOwner | kGroup | kDacl);
    if (all.size() <= kMax) {
        const int result = fd >= 0 ? fsetxattr(fd, kSecurity, all.data(), all.size(), 0)
                                   : setxattr(path.c_str(), kSecurity, all.data(), all.size(), 0);
        if (!result) return;
    }
    PN_INFO("[file] the security descriptor of %s is not kept (%zu bytes)", path.c_str(), all.size());
}

void set_file_security(const std::string& path, u64 sd, u32 what) {
    set_security(path, -1, sd, what);
}

// Capture only a key's requested fields. Input pointers may be absolute or
// relative. The journal always contains a self-relative descriptor.
template<class Readable>
static bool read_key_descriptor(u64 address, u32 what, const Readable& readable, Descriptor& d) {
    if (!readable(address, 4) || *gp<u8>(address) != 1) return false;
    const u16 control = *gp<u16>(address + 2);
    const bool relative = control & kSelfRelative;
    if (!readable(address, relative ? 20 : 40)) return false;
    const u32 fields[] = {kOwner, kGroup, kLabel, kDacl};
    std::string* parts[] = {&d.owner, &d.group, &d.label, &d.dacl};
    d.control = control & kDaclBits;
    for (u32 i = 0; i < 4; ++i) {
        if (!(what & fields[i]) || (i == 2 && !(control & kSaclPresent)) || (i == 3 && !(control & kDaclPresent))) continue;
        const u64 offset = relative ? *gp<u32>(address + 4 + 4 * i) : 0;
        const u64 part = relative ? (offset ? address + offset : 0) : *gp<u64>(address + 8 + 8 * i);
        if (!part) continue;
        if ((relative && (offset < 20 || part < address)) || !readable(part, 8)) return false;
        const size_t length = i < 2 ? sid_size(part) : *gp<u16>(part + 2);
        if (length < 8 || !readable(part, length)) return false;
        if (i < 2) {
            if (*gp<u8>(part) != 1 || *gp<u8>(part + 1) > 15) return false;
            parts[i]->assign(gp<char>(part), length);
            continue;
        }
        if (*gp<u8>(part) < 2 || *gp<u8>(part) > 4) return false;
        const u16 entries = *gp<u16>(part + 4);
        u16 labels = 0;
        std::string label;
        if (i == 2) label.assign(gp<char>(part), 8);
        for (size_t n = 0, pos = 8; n < entries; ++n) {
            if (length - pos < 4) return false;
            const u16 size = *gp<u16>(part + pos + 2);
            if (size < 4 || size % 4 || size > length - pos) return false;
            if (i == 2 && *gp<u8>(part + pos) == 0x11) {  // SYSTEM_MANDATORY_LABEL_ACE_TYPE
                label.append(gp<char>(part + pos), size);
                ++labels;
            }
            pos += size;
        }
        if (i == 3) {
            d.dacl.assign(gp<char>(part), length);
        } else if (labels) {
            const auto size = static_cast<u16>(label.size());
            std::memcpy(label.data() + 2, &size, sizeof size);
            std::memcpy(label.data() + 4, &labels, sizeof labels);
            d.label = std::move(label);
        }
    }
    return true;
}

static bool key_descriptor(RegNode& key, Descriptor& d) {
    reg_load(key);
    const auto saved = reg_key_security(key);
    if (!saved) return false;
    if (saved->empty()) {
        d = default_descriptor();
        return true;
    }
    const u64 begin = reinterpret_cast<u64>(saved->data());
    return read_key_descriptor(begin, kOwner | kGroup | kDacl | kLabel, [&](u64 at, size_t count) {
        return at >= begin && at - begin <= saved->size() && count <= saved->size() - (at - begin);
    }, d);
}

// NtQuerySecurityObject(Handle, SecurityInformation, Descriptor, Length, LengthNeeded)
NTSYS(NtQuerySecurityObject) {
    if (!has_descriptor(c.arg(0))) return st::INVALID_HANDLE;
    const auto object = handles().get(c.arg(0));
    const auto* file = object && object->type == ObjType::File ? static_cast<File*>(object.get()) : nullptr;
    Descriptor d;
    const bool key = object && object->type == ObjType::Key;
    if (key) {
        HandleEntry entry;
        if (!handles().entry(c.arg(0), entry) || entry.obj != object) return st::INVALID_HANDLE;
        if ((c.arg32(1) & (kOwner | kGroup | kDacl)) && !(entry.access & 0x02020000u))
            return st::ACCESS_DENIED;  // READ_CONTROL or MAXIMUM_ALLOWED
        RegistryLock lock;
        const auto node = key_node(object.get());
        if (node->deleted) return reg::KEY_DELETED;
        if (!key_descriptor(*node, d)) return st::INVALID_PARAMETER;
    } else if (!file) {
        d = default_descriptor();
    } else if (file->dev == Device::Pipe && !file->pipe_dir) {
        d = default_descriptor(file->pipe_owner);
    } else {
        const int fd = security_fd(*file);
        d = fd >= 0 ? descriptor_of(file->host_path, fd) : descriptor_of(path_of(*file));
    }
    if (!key && (c.arg32(1) & kLabel)) d.label = label_of(c.arg(0));
    std::string sd = write_descriptor(d, c.arg32(1));
    if (c.arg(4)) *gp<u32>(c.arg(4)) = static_cast<u32>(sd.size());
    if (c.arg32(3) < sd.size()) return st::BUFFER_TOO_SMALL;
    std::memcpy(gp<void>(c.arg(2)), sd.data(), sd.size());
    return st::SUCCESS;
}

// NtSetSecurityObject(Handle, SecurityInformation, Descriptor)
NTSYS(NtSetSecurityObject) {
    if (!has_descriptor(c.arg(0))) return st::INVALID_HANDLE;
    if (!c.arg(2)) return st::ACCESS_VIOLATION;
    const auto object = handles().get(c.arg(0));
    if (object && object->type == ObjType::Key) {
        HandleEntry entry;
        if (!handles().entry(c.arg(0), entry) || entry.obj != object) return st::INVALID_HANDLE;
        const u32 what = c.arg32(1);
        if (!(what & (kOwner | kGroup | kDacl | kLabel))) return st::SUCCESS;
        u32 access = 0;
        if (what & (kDacl | kProtectDacl | kUnprotectDacl)) access |= 0x40000;  // WRITE_DAC
        if (what & (kOwner | kGroup | kLabel)) access |= 0x80000;  // WRITE_OWNER
        if (!(entry.access & 0x02000000u) && (entry.access & access) != access) return st::ACCESS_DENIED;
        Descriptor given;
        auto& memory = AddressSpace::get();
        if (!read_key_descriptor(c.arg(2), what, [&](u64 at, size_t size) { return memory.readable(at, size); }, given))
            return st::INVALID_PARAMETER;
        RegistryLock lock;
        const auto node = key_node(object.get());
        if (node->deleted) return reg::KEY_DELETED;
        Descriptor d;
        if (!key_descriptor(*node, d)) return st::INVALID_PARAMETER;
        change_descriptor(d, given, what);
        if (what & kLabel) d.label = std::move(given.label);
        return reg_set_security(*node, write_descriptor(d, kOwner | kGroup | kDacl | kLabel));
    }
    if (object && object->type == ObjType::File) {
        const auto& file = static_cast<const File&>(*object);
        const int fd = security_fd(file);
        if (fd >= 0) set_security(file.host_path, fd, c.arg(2), c.arg32(1));
        else if (std::string path = path_of(file); !path.empty()) set_file_security(path, c.arg(2), c.arg32(1));
    }
    return st::SUCCESS;
}

}  // namespace pn
