// Process, thread, context and token services.
#include <sched.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../boot.hpp"
#include "../image.hpp"
#include "../hostinfo.hpp"
#include "../file.hpp"
#include "../fs.hpp"
#include "../ke.hpp"
#include "../log.hpp"
#include "../spawn.hpp"
#include "../syscall.hpp"
#include "../vm.hpp"
#include "disc.hpp"
#include "token.hpp"

namespace pn {

static u64 affinity_mask() {
    const u32 n = g_config.cpus;
    return n >= 64 ? ~0ull : (1ull << n) - 1;
}

static bool is_self_process(u64 h) {
    if (h == kCurrentProcess) return true;
    auto o = handles().get(h);
    return o && o.get() == &process();
}

static std::shared_ptr<Thread> thread_of(Call& c, u64 h, NTSTATUS& s) {
    s = st::SUCCESS;
    if (h == kCurrentThread) return find_thread(c.th->tid);
    return ref_as<Thread>(h, ObjType::Thread, s);
}

static NTSTATUS put_ustring_info(u64 buf, u32 len, u32* ret, const std::u16string& v) {
    u32 need = sizeof(UnicodeString) + static_cast<u32>(v.size() * 2 + 2);
    if (ret) *ret = need;
    if (len < need) return st::INFO_LENGTH_MISMATCH;
    auto* us = gp<UnicodeString>(buf);
    us->Length = static_cast<u16>(v.size() * 2);
    us->MaximumLength = static_cast<u16>(v.size() * 2 + 2);
    us->Buffer = buf + sizeof(UnicodeString);
    std::memcpy(gp<void>(us->Buffer), v.data(), v.size() * 2);
    *gp<char16_t>(us->Buffer + v.size() * 2) = 0;
    return st::SUCCESS;
}

template <typename T>
static NTSTATUS put_fixed(u64 buf, u32 len, u32* ret, const T& v) {
    if (ret) *ret = sizeof(T);
    if (len < sizeof(T)) return st::INFO_LENGTH_MISMATCH;
    std::memcpy(gp<void>(buf), &v, sizeof(T));
    return st::SUCCESS;
}

// ---- process information --------------------------------------------------------------------

// What a parent can ask about a child process.
// What the phone accounts for a process: the same for this one and others.
static NTSTATUS query_usage(const Process& p, u32 cls, u64 buf, u32 len, u32* ret) {
    HostUsage h;
    u64 ended = 0;
    const u32 fields = cls == 2 ? HP_IO : cls == 3 ? (HP_STAT | HP_STATUS) : (cls == 4 || cls == 0x26) ? HP_STAT : 0;
    const int host_pid = &p == &process() ? getpid() : p.host_pid;
    if (!host_pid) h.created = ke::boot_time();  // a system process that only has a name, as in the list of processes
    else if (fields) h = host_usage(host_pid, fields);
    if (p.cell) {  // looked at last: it may have ended just now
        ke::Guard g;
        if ((ended = p.cell->ended)) h = p.cell->used;
    }
    switch (cls) {
        case 1: {  // ProcessQuotaLimits: no limits, and the working set every program starts with, which nothing enforces
            const struct {
                u64 paged, nonpaged, least, most, pagefile, time, reserved[4];
                u32 flags, rate;
            } q{~u64{0}, ~u64{0}, 50 * 4096, 345 * 4096, ~u64{0}, ~u64{0}, {}, 0xA /*neither is hard*/, 0};
            static_assert(sizeof q == 0x58);
            const u32 n = len >= sizeof q ? sizeof q : 0x30;  // QUOTA_LIMITS_EX, or without what came later
            if (ret) *ret = n;
            if (len < n) return st::INFO_LENGTH_MISMATCH;
            std::memcpy(gp<void>(buf), &q, n);
            return st::SUCCESS;
        }
        case 2: {  // ProcessIoCounters {read, write, other operations; the bytes of each}
            u64 v[6] = {h.read_ops, h.write_ops, 0, h.read_bytes, h.write_bytes, 0};
            return put_fixed(buf, len, ret, v);
        }
        case 3: {  // ProcessVmCounters, and with PrivateUsage and more (EX, EX2)
            u64 v[14] = {h.virtual_size, h.virtual_size, h.faults, h.working_set, h.working_set, 0, 0, 0, 0,
                         h.private_size, h.private_size, h.private_size, h.private_size, 0};
            u32 n = len >= 0x70 ? 0x70 : len >= 0x60 ? 0x60 : 0x58;
            if (ret) *ret = n;
            if (len < n) return st::INFO_LENGTH_MISMATCH;
            std::memcpy(gp<void>(buf), v, n);
            return st::SUCCESS;
        }
        case 4: {  // ProcessTimes {created, exited, kernel, user}
            u64 v[4] = {h.created, ended, h.kernel, h.user};
            return put_fixed(buf, len, ret, v);
        }
        case 0x13: return put_fixed<u32>(buf, len, ret, 0);  // ProcessWx86Information
        case 0x4D: {  // ProcessPowerThrottlingState {Version, ControlMask, StateMask}: the system decides
            const u32 v[3] = {1, 0, 0};
            return put_fixed(buf, len, ret, v);
        }
        case 0x26: {  // ProcessCycleTime {accumulated, current}
            u64 v[2] = {h.cpu * 200, interrupt_time_100ns() * 200};
            return put_fixed(buf, len, ret, v);
        }
    }
    return st::INVALID_INFO_CLASS;
}

static bool is_usage(u32 cls) { return cls == 1 || cls == 2 || cls == 3 || cls == 4 || cls == 0x13 || cls == 0x26 || cls == 0x4D; }

constexpr int kNiceIdle = 15, kNiceBelow = 7;  // what the priority classes are to Linux

u8 priority_class(int pid) {
    const int nice = getpriority(PRIO_PROCESS, static_cast<id_t>(pid));
    return nice >= kNiceIdle ? 1 : nice >= kNiceBelow ? 5 : 2;
}

// Programs may ask to stay behind the others: idle 1, below normal 5. Android does not let an app go ahead of them.
void set_priority_class(int pid, u8 cls) {
    for (int tid : host_thread_ids(pid)) setpriority(PRIO_PROCESS, static_cast<id_t>(tid), cls == 1 ? kNiceIdle : cls == 5 ? kNiceBelow : 0);
}

// The extended form of ProcessBasicInformation includes the same type
// and guest architecture as ProcessProtectionInformation and ProcessWow64Information.
static u32 process_basic_flags(u8 protection, bool wow64) {
    const u8 type = protection & 7;
    return (type == 1 || type == 2 ? 1u : 0u) | (wow64 ? 2u : 0u);
}

static NTSTATUS query_remote_process(Process& p, u32 cls, u64 buf, u32 len, u32* ret) {
    std::unique_lock lk(wait_mutex());
    u32 status = p.status();
    lk.unlock();
    if (is_usage(cls)) return query_usage(p, cls, buf, len, ret);
    switch (cls) {
        case 0: {  // ProcessBasicInformation / ProcessExtendedBasicInformation (0x40 bytes)
            struct {
                u32 ExitStatus, pad0;
                u64 PebBaseAddress, AffinityMask;
                int32_t BasePriority;
                u32 pad1;
                u64 UniqueProcessId, InheritedFromUniqueProcessId;
            } pbi{status, 0, p.peb, affinity_mask(), 8, 0, p.pid, p.cell ? p.cell->parent : process().pid};
            if (len == 0x40) {
                struct {
                    u64 Size;
                    decltype(pbi) BasicInfo;
                    u32 Flags, pad;
                } ext{0x40, pbi, process_basic_flags(p.cell ? p.cell->protection : 0, runs_x86(p.image)), 0};
                return put_fixed(buf, len, ret, ext);
            }
            return put_fixed(buf, len, ret, pbi);
        }
        case 0x1B: return put_ustring_info(buf, len, ret, device_path(p.image_path));
        case 0x2B: {
            std::u16string dos = p.image_path.rfind(u"\\??\\", 0) == 0 ? p.image_path.substr(4) : p.image_path;
            return put_ustring_info(buf, len, ret, dos);
        }
        case 0x2F:  // ProcessGroupInformation: the processor groups it runs in, u16 each. There is only group 0.
            if (ret) *ret = 2;
            if (len < 2) return st::BUFFER_TOO_SMALL;
            *gp<u16>(buf) = 0;
            return st::SUCCESS;
        case 0x25: return put_fixed(buf, len, ret, p.image);  // ProcessImageInformation
        case 0x3C: return put_ustring_info(buf, len, ret, p.command_line);  // ProcessCommandLineInformation
        case 0x1A: return put_fixed<u64>(buf, len, ret, runs_x86(p.image) && p.peb ? p.peb + kWowPeb : 0);  // ProcessWow64Information
        case 0x12: return put_fixed<u16>(buf, len, ret, u16(priority_class(p.host_pid) << 8));
        case 0x15: return put_fixed<u64>(buf, len, ret, affinity_mask());  // ProcessAffinityMask
        case 0x16: return put_fixed<u32>(buf, len, ret, 0);                // ProcessPriorityBoost (enabled)
        case 0x18: return put_fixed<u32>(buf, len, ret, p.session);  // ProcessSessionInformation
        case 0x0C: return put_fixed<u32>(buf, len, ret, 0);  // ProcessDefaultHardErrorMode
        case 0x14: return put_fixed<u32>(buf, len, ret, 32);
        case 0x1D: return put_fixed<u32>(buf, len, ret, 0);  // ProcessBreakOnTermination
        case 0x21: return put_fixed<u32>(buf, len, ret, 2);  // ProcessIoPriority: normal
        case 0x22: return put_fixed<u32>(buf, len, ret, 0x0A);  // ProcessExecuteFlags: NX enabled, permanent
        case 0x27: return put_fixed<u32>(buf, len, ret, 5);  // ProcessPagePriority: normal
        case 0x3D: return put_fixed<u8>(buf, len, ret, p.cell ? p.cell->protection : 0);
        case 0x34: {
            if (len < 8) return st::INFO_LENGTH_MISMATCH;
            *gp<u32>(buf + 4) = 0;
            if (ret) *ret = 8;
            return st::SUCCESS;
        }
    }
    PN_INFO("[process] NtQueryInformationProcess class 0x%x on a child not supported", cls);
    return st::INVALID_INFO_CLASS;
}

// Whether an answer of this size can be given. Windows looks at the addresses first, then at the length, and at the handle last.
// Programs that do not want to be debugged ask with wrong ones, too, and take any other answer for a debugger's.
static NTSTATUS check_answer(Call& c, u32 size) {
    const u64 buf = c.arg(2), ret = c.arg(4);
    const u32 len = c.arg32(3);
    auto& as = AddressSpace::get();
    if (len && size >= 4 && (buf & 3)) return st::DATATYPE_MISALIGNMENT;
    if ((len && !as.writable(buf, len)) || (ret && !as.writable(ret, 4))) return st::ACCESS_VIOLATION;
    return len == size ? st::SUCCESS : st::INFO_LENGTH_MISMATCH;
}

// ProcessDebugPort, ProcessDebugObjectHandle and ProcessDebugFlags, of this process or another: nobody is debugged here.
static NTSTATUS query_debugger(Call& c, u32 cls) {
    const bool flags = cls == 0x1F;
    const u32 size = flags ? 4 : 8;
    NTSTATUS s = check_answer(c, size);
    if (!nt_success(s)) return s;
    if (const u64 h = c.arg(0); h != kCurrentProcess && !ref_as<Process>(h, ObjType::Process, s)) return s;
    const u64 v = flags;  // they are 1 without a debugger
    std::memcpy(gp<void>(c.arg(2)), &v, size);
    if (u32* ret = out_ptr<u32>(c.arg(4))) *ret = size;  // last: some give one address for both, and expect the length there
    return cls == 0x1E ? st::PORT_NOT_SET : st::SUCCESS;
}

// ProcessImageFileMapping: whether the file whose handle is in the buffer is the one that the process runs, under this name or another.
// Programs make sure with it of who is at the other end of a pipe.
static NTSTATUS query_runs_file(Call& c) {
    static constexpr u32 kProcess[] = {0x20410, 0x20BEA, 0x121000, 0x1FFFFF};
    if (c.arg32(3) != 8) return st::INFO_LENGTH_MISMATCH;
    NTSTATUS s;
    HandleEntry e;
    auto p = process_ref();
    if (const u64 h = c.arg(0); h != kCurrentProcess) {
        p = ref_as<Process>(h, ObjType::Process, s);
        if (!p || !handles().entry(h, e)) return p ? st::INVALID_HANDLE : s;
        // PROCESS_QUERY_INFORMATION, for which the limited one does not do
        if (!(e.access & 0x02000000) && !(generic_rights(e.access, kProcess) & 0x400)) return st::ACCESS_DENIED;
    }
    const u64 file = *gp<u64>(c.arg(2));
    auto f = ref_as<File>(file, ObjType::File, s);
    if (!f || !handles().entry(file, e)) return f ? st::INVALID_HANDLE : s;
    if (!(file_rights(e.access) & 0x20)) return st::ACCESS_DENIED;  // FILE_EXECUTE
    {
        std::lock_guard lk(wait_mutex());
        if (p->status() != st::PENDING) return st::UNSUCCESSFUL;
    }
    struct stat sb;
    if (f->dev != Device::Disk || f->fd < 0 || fstat(f->fd, &sb) != 0 || !p->image_ino) return st::UNSUCCESSFUL;
    if (static_cast<u64>(sb.st_dev) != p->image_dev || static_cast<u64>(sb.st_ino) != p->image_ino) return st::UNSUCCESSFUL;
    if (u32* ret = out_ptr<u32>(c.arg(4))) *ret = 0;
    return st::SUCCESS;
}

// PROCESSINFOCLASS values are shared by the ARM64 and WoW64 entry points.
constexpr u32 ProcessWindowInformation = 50;
constexpr u32 ProcessTelemetryIdInformation = 64;
constexpr u32 ProcessUptimeInformation = 88;
constexpr u32 ProcessSequenceNumber = 92;

// ProcessTelemetryIdInformation, followed by a SID and NUL-terminated UTF-16
// strings. Offsets are relative to the header. The guest has no package
// identity for these desktop processes, so the two package offsets stay zero.
struct ProcessTelemetry {
    u32 size, pid;
    u64 key, created, interrupt, unbiased, sequence, session_created;
    u32 session, boot, checksum, stamp;
    u32 sid, path, package, app, command;
};
static_assert(sizeof(ProcessTelemetry) == 96);

// PROCESS_WINDOW_INFORMATION has an inline, counted title (not a pointer
// or a mutable HWND caption). The first WCHAR sits at byte six.
static NTSTATUS query_startup_window(const ke::ProcessStartup& startup, u64 buf, u32 len, u32* ret) {
    const u32 bytes = static_cast<u32>(std::min<size_t>(startup.title.size(), 0x7FFF) * sizeof(char16_t));
    if (ret) *ret = 6 + bytes;
    if (len < 6 + bytes) return st::INFO_LENGTH_MISMATCH;
    *gp<u32>(buf) = startup.flags;
    *gp<u16>(buf + 4) = static_cast<u16>(bytes);
    if (bytes) std::memcpy(gp<void>(buf + 6), startup.title.data(), bytes);
    return st::SUCCESS;
}

static NTSTATUS query_uptime(const ke::Cell& data, u64 buf, u32 len, u32* ret) {
    struct {
        u64 interrupt, unbiased, end, elapsed, running, suspended;
        u32 flags, reserved;
    } info{};
    static_assert(sizeof(info) == 56);
    const auto& startup = *data.startup;
    info.unbiased = unbiased_time_100ns();
    info.interrupt = interrupt_time_100ns();
    info.end = startup.ended;
    const u64 boot = ke::boot_time();
    const u64 created = data.created > boot ? data.created - boot : 0;
    const u64 end = info.end ? info.end : info.interrupt;
    const u64 awake = info.end ? startup.end_unbiased : info.unbiased;
    info.elapsed = end - std::min(end, created);
    const u64 active = std::min(info.elapsed, awake - std::min(awake, data.unbiased));
    // Before the initial resume the whole process waits. A later suspension
    // of an individual thread is not a suspension of the whole process.
    const u64 waiting = startup.wait_started ? awake - std::min(awake, startup.wait_started) : 0;
    info.suspended = std::min(active, startup.waited + waiting);
    info.running = active - info.suspended;
    if (info.end) info.flags = 1u << 9;  // Terminated. No hang or ghost monitor.
    return put_fixed(buf, len, ret, info);
}

static NTSTATUS query_process_identity(Call& c) {
    auto p = process_ref();
    if (const u64 h = c.arg(0); h != kCurrentProcess) {
        NTSTATUS s;
        p = ref_as<Process>(h, ObjType::Process, s);
        if (!p) return s;
        HandleEntry e;
        if (!handles().entry(h, e) || e.obj != p) return st::INVALID_HANDLE;
        static constexpr u32 mapping[] = {0x20410, 0x20BEA, 0x121000, 0x1FFFFF};
        // PROCESS_QUERY_INFORMATION or PROCESS_QUERY_LIMITED_INFORMATION
        if (!(e.access & 0x02000000) && !(generic_rights(e.access, mapping) & 0x1400)) return st::ACCESS_DENIED;
    }
    if (!p->cell) return st::NOT_SUPPORTED;
    const u64 buf = c.arg(2);
    const u32 len = c.arg32(3);
    auto& vm = AddressSpace::get();
    if ((len && !vm.writable(buf, len)) || (c.arg(4) && !vm.writable(c.arg(4), 4))) return st::ACCESS_VIOLATION;
    auto* ret = out_ptr<u32>(c.arg(4));
    if (c.arg32(1) == ProcessSequenceNumber) return put_fixed(buf, len, ret, p->cell->sequence);

    const auto& data = *p->cell;
    if (c.arg32(1) == ProcessWindowInformation || c.arg32(1) == ProcessUptimeInformation) {
        ke::Guard guard;
        if (!data.startup) return st::NOT_SUPPORTED;
        if (c.arg32(1) == ProcessWindowInformation) return query_startup_window(*data.startup, buf, len, ret);
        return query_uptime(data, buf, len, ret);
    }
    const u64 boot = ke::boot_time();
    ProcessTelemetry info{};
    info.size = sizeof(info);
    info.pid = static_cast<u32>(p->pid);
    // A new desktop session is a new guest boot, independent of host uptime.
    info.boot = static_cast<u32>(win32k::session_id());
    info.sequence = data.sequence;
    info.key = (u64(info.boot) << 48) | info.sequence;
    info.created = data.created;
    info.interrupt = data.created > boot ? data.created - boot : 0;
    info.unbiased = data.unbiased;
    info.session_created = data.session_created;
    info.session = p->session;
    info.checksum = p->image.CheckSum;
    info.stamp = data.timestamp;

    const auto path = device_path(p->image_path);
    const auto& command = p->command_line;
    const auto token = p.get() == &process() ? process_token() : make_token(data.token);
    alignas(4) u8 sid[kSecurityMaxSidSize]{};
    const u32 bytes = write_token_user_sid(reinterpret_cast<u64>(sid), *token);
    info.sid = sizeof(info);
    info.path = info.sid + bytes;
    info.command = info.path + static_cast<u32>((path.size() + 1) * 2);
    const u32 need = info.command + static_cast<u32>((command.size() + 1) * 2);
    if (len < need) {
        if (ret) *ret = need;
        return st::INFO_LENGTH_MISMATCH;
    }
    std::memcpy(gp<void>(buf), &info, sizeof info);
    std::memcpy(gp<void>(buf + info.sid), sid, bytes);
    std::memcpy(gp<void>(buf + info.path), path.c_str(), info.command - info.path);
    std::memcpy(gp<void>(buf + info.command), command.c_str(), need - info.command);
    if (ret) *ret = need;
    return st::SUCCESS;
}

NTSYS(NtQueryInformationProcess) {
    switch (c.arg32(1)) {
        case ProcessWindowInformation:
        case ProcessTelemetryIdInformation:
        case ProcessUptimeInformation:
        case ProcessSequenceNumber: return query_process_identity(c);
    }
    if (const u32 cls = c.arg32(1); cls == 7 || cls == 0x1E || cls == 0x1F) return query_debugger(c, cls);
    if (c.arg32(1) == 0x2C) return query_runs_file(c);
    if (auto rp = remote_process(c.arg(0))) return query_remote_process(*rp, c.arg32(1), c.arg(2), c.arg32(3), out_ptr<u32>(c.arg(4)));
    if (!is_self_process(c.arg(0))) return st::NOT_SUPPORTED;
    u32 cls = c.arg32(1);
    u64 buf = c.arg(2);
    u32 len = c.arg32(3);
    u32* ret = out_ptr<u32>(c.arg(4));
    auto& p = process();
    if (is_usage(cls)) return query_usage(p, cls, buf, len, ret);
    switch (cls) {
        case 0: {  // ProcessBasicInformation / ProcessExtendedBasicInformation (0x40 bytes)
            struct {
                u32 ExitStatus, pad0;
                u64 PebBaseAddress, AffinityMask;
                int32_t BasePriority;
                u32 pad1;
                u64 UniqueProcessId, InheritedFromUniqueProcessId;
            } pbi{p.exit_status, 0, p.peb, affinity_mask(), 8, 0, p.pid, p.cell ? p.cell->parent : 0};
            if (len == 0x40) {
                struct {
                    u64 Size;
                    decltype(pbi) BasicInfo;
                    u32 Flags, pad;
                } ext{0x40, pbi, process_basic_flags(p.protection, g_wow), 0};
                return put_fixed(buf, len, ret, ext);
            }
            return put_fixed(buf, len, ret, pbi);
        }
        case 0x17: {  // ProcessDeviceMap (query form): {DriveMap, DriveType[32]}
            struct {
                u32 DriveMap;
                u8 DriveType[32];
            } dm{};
            for (auto& v : volumes()) {
                if (!present(v)) continue;
                dm.DriveMap |= 1u << (v.letter - u'A');
                dm.DriveType[v.letter - u'A'] = v.optical ? 5 : v.removable ? 2 : 3;  // DRIVE_CDROM, DRIVE_REMOVABLE, DRIVE_FIXED
            }
            return put_fixed(buf, len, ret, dm);
        }
        case 0x0C: return put_fixed<u32>(buf, len, ret, process().error_mode);  // ProcessDefaultHardErrorMode
        case 0x14: return put_fixed<u32>(buf, len, ret, static_cast<u32>(handles().count()));  // ProcessHandleCount
        case 0x33: {  // ProcessHandleInformation
            auto all = handles().snapshot();
            u64 need = 16 + 40 * all.size();
            if (ret) *ret = static_cast<u32>(need);
            if (len < need) return st::INFO_LENGTH_MISMATCH;
            std::memset(gp<void>(buf), 0, need);
            *gp<u64>(buf) = all.size();
            u64 at = buf + 16;
            for (auto& [h, e] : all) {
                gp<u64>(at)[0] = h;
                gp<u64>(at)[1] = 1;
                gp<u64>(at)[2] = static_cast<u64>(e.obj.use_count());
                gp<u32>(at)[6] = e.access;
                gp<u32>(at)[7] = static_cast<u32>(e.obj->type) + 2;  // the index of its type
                gp<u32>(at)[8] = e.attributes;
                at += 40;
            }
            return st::SUCCESS;
        }
        case 0x3A: {  // ProcessHandleTable: their values
            auto all = handles().snapshot();
            u32 need = static_cast<u32>(4 * all.size());
            if (ret) *ret = need;
            if (len < need) return st::INFO_LENGTH_MISMATCH;
            for (size_t i = 0; i < all.size(); ++i) gp<u32>(buf)[i] = static_cast<u32>(all[i].first);
            return st::SUCCESS;
        }
        case 0x15: return put_fixed<u64>(buf, len, ret, affinity_mask());  // ProcessAffinityMask
        case 0x16: return put_fixed<u32>(buf, len, ret, 0);                // ProcessPriorityBoost (enabled)
        case 0x18: return put_fixed<u32>(buf, len, ret, p.session); // ProcessSessionInformation
        case 0x1A: return put_fixed<u64>(buf, len, ret, g_wow ? p.peb + kWowPeb : 0);  // ProcessWow64Information
        case 0x1B: return put_ustring_info(buf, len, ret, device_path(p.image_path));  // ProcessImageFileName
        case 0x1D: return put_fixed<u32>(buf, len, ret, 0);         // ProcessBreakOnTermination
        case 0x21: return put_fixed<u32>(buf, len, ret, 2);         // ProcessIoPriority: normal
        case 0x22: return put_fixed<u32>(buf, len, ret, 0x0A);      // ProcessExecuteFlags: NX enabled, permanent
        case 0x24: return put_fixed<u32>(buf, len, ret, static_cast<u32>(p.pid * 0x9E3779B1u));  // ProcessCookie
        case 0x25: {  // ProcessImageInformation
            auto sec = AddressSpace::get().section_at(p.image_base);
            if (!sec) return st::UNSUCCESSFUL;
            auto info = image_information(sec->img);
            info.TransferAddress = p.image_base + sec->img.entry_rva;
            return put_fixed(buf, len, ret, info);
        }
        case 0x27: return put_fixed<u32>(buf, len, ret, 5);         // ProcessPagePriority: normal
        case 0x2B: {  // ProcessImageFileNameWin32
            std::u16string dos = p.image_path.rfind(u"\\??\\", 0) == 0 ? p.image_path.substr(4) : p.image_path;
            return put_ustring_info(buf, len, ret, dos);
        }
        case 0x34: {  // ProcessMitigationPolicy: in/out {Policy, Flags}; everything off
            if (len < 8) return st::INFO_LENGTH_MISMATCH;
            *gp<u32>(buf + 4) = 0;
            if (ret) *ret = 8;
            return st::SUCCESS;
        }
        case 0x3D: return put_fixed<u8>(buf, len, ret, p.protection);  // ProcessProtectionInformation
        case 0x3C: {  // ProcessCommandLineInformation
            u64 pp = *gp<u64>(p.peb + 0x20);
            return put_ustring_info(buf, len, ret, read_ustr(pp + 0x70));
        }
        case 0x12: {  // ProcessPriorityClass {Foreground u8, PriorityClass u8}
            return put_fixed<u16>(buf, len, ret, u16(priority_class(getpid()) << 8));
        }
        case 0x2F:  // ProcessGroupInformation: the processor groups it runs in, u16 each. There is only group 0.
            if (ret) *ret = 2;
            if (len < 2) return st::BUFFER_TOO_SMALL;
            *gp<u16>(buf) = 0;
            return st::SUCCESS;
        case 0x31: return put_fixed<u64>(buf, len, ret, 0);         // ProcessConsoleHostProcess
        case 0x2D: return put_fixed<u32>(buf, len, ret, 0);         // ProcessAffinityUpdateMode
        case 0x4B: return put_fixed<u32>(buf, len, ret, 0);         // ProcessSubsystemInformation: SubsystemInformationTypeWin32
    }
    PN_INFO("[process] NtQueryInformationProcess class 0x%x not supported", cls);
    return st::INVALID_INFO_CLASS;
}

// ProcessTlsInformation: a DLL with implicit TLS was loaded, and the loader hands us a new
// TLS block (ReplaceIndex) or a longer TLS vector (ReplaceVector) for every thread.
// {Flags, OperationType, ThreadDataCount, TlsIndex or PreviousCount} and then one
// {Flags, TlsData, ThreadId} per thread. An entry that was used comes back with Flags 2 and the
// data the thread had before, which the loader then frees.
static NTSTATUS replace_tls(u64 buf, u32 len) {
    if (len < 16) return st::INFO_LENGTH_MISMATCH;
    u32 op = *gp<u32>(buf + 4);
    u32 count = std::min<u32>(*gp<u32>(buf + 8), (len - 16) / 24);
    u32 index = *gp<u32>(buf + 12);
    if (op > 1) return st::INVALID_PARAMETER;
    u32 used = 0;
    for (auto& th : live_threads()) {
        if (used == count) break;
        std::lock_guard lk(wait_mutex());  // for the TEB
        // ThreadLocalStoragePointer. With 32-bit programs it is their loader that asks: ARM64 code has no DLLs with TLS there.
        const u64 at = th->teb ? th->teb + (g_wow ? kWowTeb + 0x2C : 0x58) : 0, word = g_wow ? 4 : 8;
        u64 vec = !at ? 0 : g_wow ? *gp<u32>(at) : *gp<u64>(at);
        if (!vec) continue;  // this thread never had TLS: it builds its own when it starts
        u64 e = buf + 16 + 24ull * used++;
        u64 fresh = *gp<u64>(e + 8);
        if (op == 0) {
            u64 old = 0;
            std::memcpy(&old, gp<void>(vec + word * index), word);
            *gp<u64>(e + 8) = old;
            std::memcpy(gp<void>(vec + word * index), &fresh, word);
        } else {
            std::memcpy(gp<void>(fresh), gp<void>(vec), word * index);
            std::memcpy(gp<void>(at), &fresh, word);
            // A thread's first vector is empty and lies in its TEB: nothing for the loader to free.
            *gp<u64>(e + 8) = vec == at ? 0 : vec;
        }
        *gp<u64>(e + 16) = th->tid;
        *gp<u32>(e) = 2;
    }
    for (u32 i = used; i < count; ++i) *gp<u32>(buf + 16 + 24ull * i) = 0;  // the loader frees these
    PN_TRACE("    tls %s %u: %u of %u threads", op ? "vector" : "index", index, used, count);
    return st::SUCCESS;
}

// ProcessThreadStackAllocation. RtlCreateUserStack first reserves a distinct
// range, then commits the top and guard pages with NtAllocateVirtualMemory.
static NTSTATUS reserve_user_stack(u64 target, u64 info, u32 size) {
    if (!is_self_process(target)) return remote_process(target) ? st::NOT_SUPPORTED : st::INVALID_HANDLE;
    // PROCESS_STACK_ALLOCATION_INFORMATION[_EX]. The extended form has a
    // 16-byte NUMA prefix. This guest exposes a single memory node.
    const bool narrow = g_wow && (size == 12 || size == 28);
    const u32 word = narrow ? 4 : 8;
    if (size != 3 * word && size != 16 + 3 * word) return st::INFO_LENGTH_MISMATCH;
    auto& as = AddressSpace::get();
    if (!as.readable(info, size)) return st::ACCESS_VIOLATION;
    const u64 data = info + size - 3 * word, result = data + 2 * word;
    if (!as.writable(result, word)) return st::ACCESS_VIOLATION;
    u64 reserve = 0, base = 0;
    VmPlacement where;
    std::memcpy(&reserve, gp<void>(data), word);
    std::memcpy(&where.zero_bits, gp<void>(data + word), word);
    if (!reserve || reserve > as.limit()) return st::INVALID_PARAMETER;
    if (g_wow) where.highest = highest_x86_address(process().image);
    NTSTATUS status = as.allocate(base, reserve, MEM_RESERVE, PAGE_READWRITE, where);
    if (nt_success(status)) std::memcpy(gp<void>(result), &base, word);
    return status;
}

NTSYS(NtSetInformationProcess) {
    if (c.arg32(1) == 0x29) return reserve_user_stack(c.arg(0), c.arg(2), c.arg32(3));
    if (c.arg32(1) == 0x23 && is_self_process(c.arg(0))) return replace_tls(c.arg(2), c.arg32(3));
    // ProcessPriorityClass {Foreground u8, PriorityClass u8} and ProcessPriorityClassEx {valid u16: 2 the class,
    // PriorityClass u8, Foreground u8}
    if (const bool ex = c.arg32(1) == 0x6C; (ex && c.arg32(3) >= 4) || (c.arg32(1) == 0x12 && c.arg32(3) >= 2)) {
        if (ex && !(*gp<u16>(c.arg(2)) & 2)) return st::SUCCESS;
        auto rp = remote_process(c.arg(0));
        if (!rp && !is_self_process(c.arg(0))) return st::INVALID_HANDLE;
        set_priority_class(rp ? rp->host_pid : getpid(), gp<u8>(c.arg(2))[ex ? 2 : 1]);
        return st::SUCCESS;
    }
    if (c.arg32(1) == 0x0C) {  // ProcessDefaultHardErrorMode
        if (c.arg32(3) < 4) return st::INFO_LENGTH_MISMATCH;
        if (is_self_process(c.arg(0))) process().error_mode = *gp<u32>(c.arg(2));
        return st::SUCCESS;
    }
    // Routine classes accepted without log spam so .NET/Electron startups do not flood POCKETNT_LOG_LIMIT.
    switch (c.arg32(1)) {
        case 0x31:  // ProcessConsoleHostProcess
        case 0x70:  // ProcessPowerThrottlingState / ActivityThrottleState
            PN_TRACE("[process] NtSetInformationProcess class 0x%x accepted", c.arg32(1));
            return st::SUCCESS;
    }
    PN_INFO("[process] NtSetInformationProcess class 0x%x accepted", c.arg32(1));
    return st::SUCCESS;
}

// ---- thread information ---------------------------------------------------------------------

// What the phone accounts for a thread, also for one that has ended. Of another process there is only the first thread.
static HostThread thread_usage(Thread& th, u64& ended) {
    HostThread t;
    host_thread(th.remote ? th.remote->host_pid : getpid(), th.tid, t);
    if (ke::Cell* p = th.remote ? th.remote->cell : nullptr) {  // looked at last: it may have ended just now
        ke::Guard g;
        if ((ended = p->ended)) return p->main_used;
    } else {
        std::lock_guard lk(wait_mutex());
        if ((ended = th.ended)) return th.used;
    }
    return t;
}

NTSYS(NtQueryInformationThread) {
    NTSTATUS s;
    if (c.arg32(1) == 0x11 && !nt_success(s = check_answer(c, 1))) return s;  // ThreadHideFromDebugger
    auto th = thread_of(c, c.arg(0), s);
    if (!th) return s;
    u32 cls = c.arg32(1);
    u64 buf = c.arg(2);
    u32 len = c.arg32(3);
    u32* ret = out_ptr<u32>(c.arg(4));
    switch (cls) {
        case 0: {  // ThreadBasicInformation
            struct {
                u32 ExitStatus, pad0;
                u64 TebBaseAddress;
                u64 UniqueProcess, UniqueThread;
                u64 AffinityMask;
                int32_t Priority, BasePriority;
            } tbi{th->exit_status, 0, th->teb, th->remote ? th->remote->pid : process().pid, th->tid,
                  affinity_mask(), 8, 0};
            return put_fixed(buf, len, ret, tbi);
        }
        case 0x1D: {  // ThreadWow64Context: wow64.dll keeps what the 32-bit code had when it last called, behind a machine word
            constexpr u32 kSize = 0x2CC;  // WOW64_CONTEXT
            if (!g_wow || th->remote) return st::NOT_SUPPORTED;
            if (len != kSize) return st::INFO_LENGTH_MISMATCH;
            if (th.get() != t_self && AddressSpace::get().writable(buf, kSize) && cpu_x86_context(*th, gp<u8>(buf))) {
                if (ret) *ret = kSize;
                return st::SUCCESS;
            }
            std::lock_guard lk(wait_mutex());
            if (!th->teb) return st::THREAD_IS_TERMINATING;
            const u64 cpu = *gp<u64>(th->teb + 0x1488);  // TlsSlots[WOW64_TLS_CPURESERVED]
            if (!cpu || !AddressSpace::get().readable(cpu, 4 + kSize)) return st::NOT_SUPPORTED;
            const u32 flags = *gp<u32>(buf);
            std::memcpy(gp<void>(buf), gp<void>(cpu + 4), kSize);
            *gp<u32>(buf) = flags;
            if (ret) *ret = kSize;
            return st::SUCCESS;
        }
        case 1: {  // ThreadTimes {created, exited, kernel, user}
            u64 ended;
            const HostThread t = thread_usage(*th, ended);
            const u64 v[4] = {t.created, ended, t.kernel, t.user};
            return put_fixed(buf, len, ret, v);
        }
        case 0x17: {  // ThreadCycleTime {accumulated, the processor's counter now}: 2 GHz. By the second, time has passed.
            u64 ended;
            const u64 v[2] = {thread_usage(*th, ended).cpu * 200, interrupt_time_100ns() * 200};
            return put_fixed(buf, len, ret, v);
        }
        case 9: return put_fixed<u64>(buf, len, ret, th->start);  // ThreadQuerySetWin32StartAddress
        case 0xC: return put_fixed<u32>(buf, len, ret, live_thread_count() <= 1);  // ThreadAmILastThread
        case 0xE: return put_fixed<u32>(buf, len, ret, 0);   // ThreadPriorityBoost: 1 without it
        case 0x10: return put_fixed<u32>(buf, len, ret, 0);  // ThreadIsIoPending
        case 0x11: return put_fixed<u8>(buf, len, ret, th->hidden);  // ThreadHideFromDebugger
        case 0x12: return put_fixed<u32>(buf, len, ret, 0);  // ThreadBreakOnTermination
        case 0x16: return put_fixed<u32>(buf, len, ret, 2);  // ThreadIoPriority: normal
        case 0x18: return put_fixed<u32>(buf, len, ret, 5);  // ThreadPagePriority: normal
        case 0x1A:    // ThreadTebInformation
        case 0x3A: {  // ThreadTebInformationAtomic
            // THREAD_TEB_INFORMATION {destination, offset:32, bytes:32}. The
            // WOW64 TEB follows the native one in the same allocation.
            if (len != 16) return st::INFO_LENGTH_MISMATCH;
            const bool atomic = cls == 0x3A;
            if (atomic && c.arg(0) != kCurrentThread) {
                constexpr u32 context_rights = 0x8 | 0x10;  // THREAD_GET_CONTEXT | THREAD_SET_CONTEXT
                HandleEntry entry;
                if (!handles().entry(c.arg(0), entry) || entry.obj != th) return st::INVALID_HANDLE;
                if ((entry.access & context_rights) != context_rights) return st::ACCESS_DENIED;
            }
            if (th->remote) return st::INVALID_PARAMETER;
            if (!th->teb) return st::THREAD_IS_TERMINATING;
            const u64 to = *gp<u64>(buf), at = *gp<u32>(buf + 8), n = *gp<u32>(buf + 12);
            if (at + n > (g_wow ? 0x3000 : 0x2000)) return st::INVALID_PARAMETER;
            if (atomic && (!n || n > 8 || (n & (n - 1)) || (at & (n - 1)))) return st::INVALID_PARAMETER;
            const u64 from = th->teb + at;
            if (!AddressSpace::get().writable(to, n) || !AddressSpace::get().readable(from, n)) return st::ACCESS_VIOLATION;
            if (atomic) {
                // Load a single aligned value while the target is running.
                // The caller's result buffer need not share that alignment.
                const auto copy = [to](const auto* source) {
                    const auto value = __atomic_load_n(source, __ATOMIC_RELAXED);
                    std::memcpy(gp<void>(to), &value, sizeof(value));
                };
                switch (n) {
                    case 1: copy(gp<u8>(from)); break;
                    case 2: copy(gp<u16>(from)); break;
                    case 4: copy(gp<u32>(from)); break;
                    case 8: copy(gp<u64>(from)); break;
                }
            } else {
                std::memmove(gp<void>(to), gp<void>(from), n);
            }
            if (ret) *ret = 16;
            return st::SUCCESS;
        }
        case 0x19: return put_fixed<u32>(buf, len, ret, 8);  // ThreadActualBasePriority
        case 0x21: {  // ThreadIdealProcessorEx: PROCESSOR_NUMBER {Group, Number, Reserved}
            u32 pn = 0;
            return put_fixed(buf, len, ret, pn);
        }
        case 0x26: {  // ThreadNameInformation
            std::u16string name;
            {
                std::lock_guard lk(wait_mutex());
                name = th->name;
            }
            return put_ustring_info(buf, len, ret, name);
        }
        case 0x23: {  // ThreadSuspendCount
            u32 count;
            {
                std::lock_guard lk(wait_mutex());
                count = static_cast<u32>(th->suspend_count);
            }
            return put_fixed(buf, len, ret, count);
        }
        case 0x1E:    // ThreadGroupInformation
        case 0x29: {  // ThreadActualGroupAffinity: GROUP_AFFINITY {Mask, Group, Reserved[3]}
            struct {
                u64 Mask;
                u16 Group, Reserved[3];
            } ga{affinity_mask(), 0, {0, 0, 0}};
            return put_fixed(buf, len, ret, ga);
        }
        case 0x2A: return put_fixed<u32>(buf, len, ret, 0);  // ThreadDynamicCodePolicyInfo
        case 0x2D: return put_fixed<u32>(buf, len, ret, 0);  // ThreadSubsystemInformation: SubsystemInformationTypeWin32
    }
    PN_INFO("[thread] NtQueryInformationThread class 0x%x not supported", cls);
    return st::INVALID_INFO_CLASS;
}

void impersonate_as(Thread& th, std::shared_ptr<Object> token) {
    // Some look at TEB.IsImpersonating instead of asking for the token.
    if (std::lock_guard lk(wait_mutex()); th.teb && AddressSpace::get().readable(th.teb, 0x17A0)) {
        *gp<u32>(th.teb + 0x179C) = token != nullptr;
        if (g_wow) *gp<u32>(th.teb + kWowTeb + 0xF9C) = token != nullptr;
    }
    th.token = std::move(token);
}

NTSYS(NtSetInformationThread) {
    NTSTATUS s;
    auto th = thread_of(c, c.arg(0), s);
    if (!th) return s;
    // ThreadManageWritesToExecutableMemory {Version : 8, ProcessEnableWriteExceptions : 1, ThreadAllowWrites : 1}
    if (c.arg32(1) == 0x30 && c.arg32(3) >= 4) th->writes_code = *gp<u32>(c.arg(2)) >> 9 & 1;
    if (c.arg32(1) == 5) {  // ThreadImpersonationToken
        auto t = *gp<u64>(c.arg(2)) ? handles().get(*gp<u64>(c.arg(2))) : nullptr;
        if (t && t->type != ObjType::Token) return st::OBJECT_TYPE_MISMATCH;
        impersonate_as(*th, t);
    }
    if (c.arg32(1) == 10) {  // ThreadZeroTlsCell: a slot is given to somebody new, who expects 0 in every thread
        u32 i = *gp<u32>(c.arg(2));
        for (auto& t : live_threads()) {
            std::lock_guard lk(wait_mutex());
            if (!t->teb || !AddressSpace::get().readable(t->teb, 0x1788)) continue;
            if (g_wow) {
                const u64 w = t->teb + kWowTeb;
                u64 cells = i < 64 ? w + 0xE10 : *gp<u32>(w + 0xF94);
                if (cells) *gp<u32>(cells + 4ull * (i < 64 ? i : i - 64)) = 0;
                continue;
            }
            u64 cells = t->teb + 0x1480;  // TlsSlots; the rest in TlsExpansionSlots
            if (i >= 64) cells = *gp<u64>(t->teb + 0x1780), cells -= cells ? 64 * 8 : 0;
            if (cells) *gp<u64>(cells + u64(i) * 8) = 0;
        }
    }
    if (c.arg32(1) == 0x1D) {  // ThreadWow64Context: the registers its 32-bit code goes on with
        constexpr u32 kSize = 0x2CC;
        if (!g_wow || th->remote) return st::NOT_SUPPORTED;
        if (c.arg32(3) != kSize) return st::INFO_LENGTH_MISMATCH;
        if (th.get() != t_self && AddressSpace::get().readable(c.arg(2), kSize) && cpu_set_x86_context(*th, gp<u8>(c.arg(2)))) return st::SUCCESS;
        std::lock_guard lk(wait_mutex());
        if (!th->teb) return st::THREAD_IS_TERMINATING;
        const u64 cpu = *gp<u64>(th->teb + 0x1488), from = c.arg(2);
        if (!cpu || !AddressSpace::get().writable(cpu, 4 + kSize)) return st::NOT_SUPPORTED;
        static constexpr struct { u32 flag, at, end; } kParts[] = {
            {1, 0xB4, 0xCC}, {2, 0x9C, 0xB4}, {4, 0x8C, 0x9C}, {8, 0x1C, 0x8C}, {0x10, 0x04, 0x1C}, {0x20, 0xCC, kSize}};
        for (auto& part : kParts)
            if (*gp<u32>(from) & part.flag) std::memcpy(gp<void>(cpu + 4 + part.at), gp<void>(from + part.at), part.end - part.at);
        *gp<u16>(cpu) |= 1;  // WOW64_CPURESERVED_FLAG_RESET_STATE
        return st::SUCCESS;
    }
    if (c.arg32(1) == 0x11) {  // ThreadHideFromDebugger: there is nothing to give, and programs ask later whether it is set
        if (c.arg32(3) != 0) return st::INFO_LENGTH_MISMATCH;
        th->hidden = true;
        return st::SUCCESS;
    }
    if (c.arg32(1) == 0x26) {  // ThreadNameInformation (SetThreadDescription)
        if (c.arg32(3) < sizeof(UnicodeString)) return st::INFO_LENGTH_MISMATCH;
        std::u16string name = read_ustr(c.arg(2));
        std::lock_guard lk(wait_mutex());
        th->name = std::move(name);
        return st::SUCCESS;
    }
    return st::SUCCESS;  // priority, affinity, ...
}

// ---- contexts and exceptions ----------------------------------------------------------------

static void load_context(Call& c, const Context& ctx) {
    context_to_uc(ctx, c.uc);
    // x18 is the TEB and belongs to the kernel: no context a thread loads can change it.
    if (c.th) c.uc->uc_mcontext.regs[18] = c.th->teb;
    c.replaced = true;
}

NTSYS(NtContinue) {
    Context ctx;
    std::memcpy(&ctx, gp<void>(c.arg(0)), sizeof(ctx));
    bool test_alert = c.arg(1) & 1;
    load_context(c, ctx);
    if (test_alert) deliver_apc(c.uc, static_cast<u32>(ctx.X[0]));
    return st::SUCCESS;
}

NTSYS(NtContinueEx) {
    Context ctx;
    std::memcpy(&ctx, gp<void>(c.arg(0)), sizeof(ctx));
    u64 arg = c.arg(1);
    // A small value is a BOOLEAN TestAlert; otherwise a KCONTINUE_ARGUMENT {Type, Flags}.
    bool test_alert = arg < 0x10000 ? (arg & 1) : (*gp<u32>(arg + 4) & 1);
    load_context(c, ctx);
    if (test_alert) deliver_apc(c.uc, static_cast<u32>(ctx.X[0]));
    return st::SUCCESS;
}

NTSYS(NtRaiseException) {
    ExceptionRecord rec;
    std::memcpy(&rec, gp<void>(c.arg(0)), sizeof(rec));
    Context ctx;
    std::memcpy(&ctx, gp<void>(c.arg(1)), sizeof(ctx));
    bool first_chance = c.flag(2);
    // Prism can re-raise a translated fault with the application PC, SP
    // and registers but no selection mask. Dispatch from that context:
    // ntdll skips application handlers on the emulator's private stack.
    if (first_chance && g_ec && !ctx.ContextFlags && ctx.Pc && ctx.Sp && !ec_native(ctx.Pc))
        ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_FLOATING_POINT_X64;
    if (g_ec && rec.ExceptionCode == 0x40000038) rec.ExceptionCode = 0x80000003;  // STATUS_EMULATION_BREAKPOINT
    if (!first_chance) {
        const u64 pc = static_cast<u64>(rec.ExceptionAddress);
        MemInfo m{};
        const bool have_mod = pc != 0 && AddressSpace::get().query(pc & ~0xFFFull, m) && m.AllocationBase != 0;
        if (have_mod) {
            logf("[exception] unhandled exception %08x at %llx (base %llx +0x%llx), terminating",
                 rec.ExceptionCode, (unsigned long long)pc, (unsigned long long)m.AllocationBase,
                 (unsigned long long)(pc - m.AllocationBase));
        } else {
            logf("[exception] unhandled exception %08x at %llx, terminating", rec.ExceptionCode,
                 (unsigned long long)pc);
        }
        if (rec.ExceptionCode == st::ACCESS_VIOLATION && rec.NumberParameters >= 2) {
            const u64 kind = rec.ExceptionInformation[0];
            logf("[exception]   fault: %s %llx",
                 kind == 1 ? "write" : kind == 8 ? "execute" : "read",
                 (unsigned long long)rec.ExceptionInformation[1]);
        }
        load_context(c, ctx);
        dump_state(c.uc, 0);  // a user's log says where it was
        exit_process(rec.ExceptionCode);
    }
    load_context(c, ctx);
    if (g_verbose >= 1)
        logf("[exception] raised %08x at %llx", rec.ExceptionCode, (unsigned long long)rec.ExceptionAddress);
    raise_exception(c.uc, rec);
    return st::SUCCESS;
}

NTSYS(NtGetContextThread) {
    NTSTATUS s;
    auto th = thread_of(c, c.arg(0), s);
    if (!th) return s;
    if (th->remote) return st::NOT_SUPPORTED;
    auto* out = gp<Context>(c.arg(1));
    u32 flags = out->ContextFlags;
    Context cur;
    if (th.get() != c.th) {
        s = thread_context(*th, cur);
        if (!nt_success(s)) return s;
        cur.ContextFlags = flags;
        std::memcpy(out, &cur, sizeof(cur));
        return st::SUCCESS;
    }
    context_from_uc(c.uc, cur);
    cur.X[0] = st::SUCCESS;  // what the caller sees after the call returns
    cur.ContextFlags = flags;
    std::memcpy(out, &cur, sizeof(cur));
    return st::SUCCESS;
}

NTSYS(NtSetContextThread) {
    NTSTATUS s;
    auto th = thread_of(c, c.arg(0), s);
    if (!th) return s;
    if (th->remote) return st::NOT_SUPPORTED;
    Context ctx;
    std::memcpy(&ctx, gp<void>(c.arg(1)), sizeof(ctx));
    if (th.get() != c.th) return set_thread_context(*th, ctx);
    load_context(c, ctx);
    return st::SUCCESS;
}

// ---- termination ----------------------------------------------------------------------------

NTSYS(NtTerminateProcess) {
    u64 h = c.arg(0);
    u32 status = c.arg32(1);
    // ntdll ends a process with STATUS_THREAD_IS_TERMINATING if it needs a critical section on the way out
    // that belonged to one of the threads ended before. What counts is what the program ended with.
    static std::atomic<u32> ends_with{0};
    if (h == 0) ends_with = status;
    else if (status == 0xC000004B && h == ~0ull) status = ends_with;
    if (status >= 0xC0000000u) {
        // A process that ends on an error: where it decided to.
        logf("[process] terminating with 0x%x from%s", status, cpu_callers(c.uc, 16).c_str());
    }
    if (h == 0) {
        // Ends every other thread; the caller goes on to run DLL detach and exit.
        stop_other_threads();
        return st::SUCCESS;
    }
    if (auto rp = remote_process(h)) {
        if (rp->stand_in) return st::ACCESS_DENIED;
        win32k::UserGuard user;
        std::lock_guard lk(wait_mutex());
        if (rp->exit_status == st::PENDING) {
            rp->exit_status = status;  // the reaper sees the socket close and keeps this status
            ke::Guard g;
            if (rp->cell && rp->cell->exit_status == st::PENDING) rp->cell->exit_status = status;
            if (rp->cell) ke::keep_usage(rp->cell);
            win32k::kill_process(rp->host_pid);
        }
        return st::SUCCESS;
    }
    if (!is_self_process(h)) return st::NOT_SUPPORTED;
    exit_process(status);
}

NTSYS(NtTerminateThread) {
    u64 h = c.arg(0);
    u32 status = c.arg32(1);
    if (h == 0 || h == kCurrentThread || (handles().get(h) && handles().get(h).get() == c.th)) {
        if (live_thread_count() <= 1 && h != 0) exit_process(status);
        exit_current_thread(status);
    }
    NTSTATUS s;
    auto th = thread_of(c, h, s);
    if (!th) return s;
    if (th->remote) return st::NOT_SUPPORTED;
    // The translator of 32-bit programs waits forever for a thread that ended in translated code, or with its lock. SuspendThread gets the
    // thread out of there: what wow64.dll calls for that is called here first.
    if (!kX64 && g_wow && th->started && !th->exited) {
        static const u64 suspend = pe_export(g_ntdll.base, "RtlWow64SuspendThread");
        {
            // Not while that thread does the same here, nor when this one is about to be terminated: whoever is suspended before it has
            // terminated its thread leaves that one suspended.
            std::unique_lock lk(wait_mutex());
            wait_cv().wait_for(lk, std::chrono::seconds(1), [&] { return !th->terminates || c.th->ending; });
            if (c.th->ending || c.th->doomed) return st::THREAD_IS_TERMINATING;
            c.th->terminates = th->doomed = true;
        }
        const u64 own = handles().insert(th, 0x1FFFFF);  // with h it does nothing if that may only terminate
        guest_call(c, suspend, {own, 0});
        handles().close(own);
    }
    terminate_thread(th, status);
    if (c.th->terminates) {
        std::lock_guard lk(wait_mutex());
        c.th->terminates = false;
        wait_cv().notify_all();
    }
    return st::SUCCESS;
}

// ---- thread creation and APCs ---------------------------------------------------------------

NTSYS(NtCreateThreadEx) {
    if (!is_self_process(c.arg(3))) return st::NOT_SUPPORTED;
    u64 start = c.arg(4), param = c.arg(5);
    u32 flags = c.arg32(6);
    u64 reserve = c.arg(9);
    std::shared_ptr<Thread> th;
    NTSTATUS s = create_thread(start, param, flags, reserve, c.arg(8), th);
    if (!nt_success(s)) return s;
    put_word(c.arg(0), handles().insert(th, c.arg32(1) ? c.arg32(1) : 0x1FFFFF, handle_attributes(c.arg(2))));
    // PS_ATTRIBUTE_LIST: report the client id and TEB when asked.
    if (u64 al = c.arg(10)) {
        u64 total = *gp<u64>(al);
        for (u64 a = al + 8; a + 32 <= al + total; a += 32) {
            u64 attr = *gp<u64>(a), size = *gp<u64>(a + 8), val = *gp<u64>(a + 16);
            if ((attr & 0xFFFF) == 3 && size >= 16) {  // PsAttributeClientId
                *gp<u64>(val) = process().pid;
                *gp<u64>(val + 8) = th->tid;
            } else if ((attr & 0xFFFF) == 4 && size >= 8) {  // PsAttributeTebAddress
                *gp<u64>(val) = th->first_teb;  // it may have ended already
            }
        }
    }
    PN_INFO("[thread] created %llu at %llx", (unsigned long long)th->tid, (unsigned long long)start);
    return st::SUCCESS;
}

NTSYS(NtResumeThread) {
    NTSTATUS s;
    auto th = thread_of(c, c.arg(0), s);
    if (!th) return s;
    if (th->remote) {
        const bool woke = resume_remote(*th->remote);
        if (c.arg(1)) *gp<u32>(c.arg(1)) = woke ? 1 : 0;
        return st::SUCCESS;
    }
    u32 previous = 0;
    s = resume_thread(*th, previous);
    if (c.arg(1)) *gp<u32>(c.arg(1)) = previous;
    return s;
}

NTSYS(NtResumeProcess) {
    if (is_self_process(c.arg(0))) {
        for (auto& th : live_threads()) {
            u32 previous = 0;
            resume_thread(*th, previous);
        }
        return st::SUCCESS;
    }
    NTSTATUS s;
    auto p = ref_as<Process>(c.arg(0), ObjType::Process, s);
    if (!p) return s;
    if (p->remote) resume_remote(*p);
    return st::SUCCESS;
}

NTSYS(NtSuspendProcess) {
    if (is_self_process(c.arg(0))) {
        for (auto& th : live_threads()) {
            if (th.get() == c.th) continue;
            u32 previous = 0;
            suspend_thread(*th, previous);
        }
        return st::SUCCESS;
    }
    NTSTATUS s;
    auto p = ref_as<Process>(c.arg(0), ObjType::Process, s);
    if (!p) return s;
    return st::NOT_SUPPORTED;
}

NTSYS(NtAlertResumeThread) { return sys_NtResumeThread(c); }

NTSYS(NtSuspendThread) {
    NTSTATUS s;
    auto th = thread_of(c, c.arg(0), s);
    if (!th) return s;
    if (th->remote) return st::NOT_SUPPORTED;
    u32 previous = 0;
    s = suspend_thread(*th, previous);
    if (nt_success(s) && c.arg(1)) *gp<u32>(c.arg(1)) = previous;
    return s;
}

static NTSTATUS queue_apc(Call& c, u64 h, u64 routine, u64 a1, u64 a2, u64 a3) {
    NTSTATUS s;
    auto th = thread_of(c, h, s);
    if (!th) return s;
    std::lock_guard lk(wait_mutex());
    th->apcs.push_back(Apc{routine, a1, a2, a3});
    wake_waiters();
    return st::SUCCESS;
}

NTSYS(NtQueueApcThread) { return queue_apc(c, c.arg(0), c.arg(1), c.arg(2), c.arg(3), c.arg(4)); }
NTSYS(NtQueueApcThreadEx) { return queue_apc(c, c.arg(0), c.arg(2), c.arg(3), c.arg(4), c.arg(5)); }
NTSYS(NtQueueApcThreadEx2) {
    // Special ones interrupt the thread wherever it is, and some get its context. As with a Windows that does not know
    // them, .NET then suspends the thread instead.
    constexpr u32 kSpecial = 1, kContext = 0x10000;
    if (c.arg32(2) & (kSpecial | kContext)) return st::INVALID_PARAMETER;
    return queue_apc(c, c.arg(0), c.arg(3), c.arg(4), c.arg(5), c.arg(6));
}

NTSYS(NtTestAlert) {
    {
        std::lock_guard lk(wait_mutex());
        if (c.th->alerted) {
            c.th->alerted = false;
            return st::ALERTED;
        }
    }
    deliver_apc(c.uc, st::SUCCESS) && (c.replaced = true);
    return st::SUCCESS;
}

NTSYS(NtAlertThread) {
    NTSTATUS s;
    auto th = thread_of(c, c.arg(0), s);
    if (!th) return s;
    std::lock_guard lk(wait_mutex());
    th->alerted = true;
    wake_waiters();
    return st::SUCCESS;
}

NTSYS(NtGetCurrentProcessorNumber) { return static_cast<NTSTATUS>(std::max(0, sched_getcpu())); }
NTSYS(NtGetCurrentProcessorNumberEx) {
    int cpu = std::max(0, sched_getcpu());
    if (c.arg(0)) {
        *gp<u16>(c.arg(0)) = 0;
        gp<u8>(c.arg(0))[2] = static_cast<u8>(cpu);
        gp<u8>(c.arg(0))[3] = 0;
    }
    return static_cast<NTSTATUS>(cpu);
}

NTSYS(NtOpenProcess) {
    u64 cid = c.arg(3);
    if (cid && *gp<u64>(cid) == process().pid) {
        put_word(c.arg(0), handles().insert(process_ref(), c.arg32(1), handle_attributes(c.arg(2))));
        return st::SUCCESS;
    }
    if (!cid) return st::INVALID_PARAMETER;
    std::shared_ptr<Process> p;
    if (u64 pid = *gp<u64>(cid)) p = ke::open_process(pid, true);
    else if (auto t = open_thread(0, *gp<u64>(cid + 8))) p = t->remote ? t->remote : process_ref();
    if (!p) return st::INVALID_CID;
    put_word(c.arg(0), handles().insert(p, c.arg32(1), handle_attributes(c.arg(2))));
    return st::SUCCESS;
}

NTSYS(NtOpenThread) {
    u64 cid = c.arg(3);
    if (!cid) return st::INVALID_PARAMETER;
    auto th = open_thread(*gp<u64>(cid), *gp<u64>(cid + 8));
    if (!th) return st::INVALID_CID;
    put_word(c.arg(0), handles().insert(th, c.arg32(1), handle_attributes(c.arg(2))));
    return st::SUCCESS;
}

}  // namespace pn
