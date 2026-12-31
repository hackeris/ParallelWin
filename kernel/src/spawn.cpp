#include "spawn.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstring>
#include <mutex>
#include <thread>

#include "console.hpp"
#include "image_template.hpp"
#include "log.hpp"
#include "oldlinux.hpp"
#include "vm.hpp"
#include "win32k/session.hpp"

#ifdef __OHOS__
#include "renderer_command.hpp"
int pocketnt_main(int argc, char** argv, bool worker);
#endif

namespace pn {

// ---- BootSpec encoding: little-endian fields, length-prefixed strings ----

namespace {

struct Writer {
    std::string out;
    void raw(const void* p, size_t n) { out.append(static_cast<const char*>(p), n); }
    template <typename T>
    void num(T v) {
        raw(&v, sizeof(v));
    }
    void bytes(const std::string& s) {
        num<u32>(static_cast<u32>(s.size()));
        out += s;
    }
    void str(const std::u16string& s) {
        num<u32>(static_cast<u32>(s.size()));
        raw(s.data(), s.size() * 2);
    }
};

struct Reader {
    const std::string& in;
    size_t at = 0;
    bool ok = true;
    void raw(void* p, size_t n) {
        if (at + n > in.size()) {
            ok = false;
            std::memset(p, 0, n);
            return;
        }
        std::memcpy(p, in.data() + at, n);
        at += n;
    }
    template <typename T>
    T num() {
        T v;
        raw(&v, sizeof(v));
        return v;
    }
    std::string bytes() {
        u32 n = num<u32>();
        if (!ok || at + n > in.size()) {
            ok = false;
            return {};
        }
        std::string s = in.substr(at, n);
        at += n;
        return s;
    }
    std::u16string str() {
        u32 n = num<u32>();
        if (!ok || at + 2ull * n > in.size()) {
            ok = false;
            return {};
        }
        std::u16string s(n, u'\0');
        raw(s.data(), 2ull * n);
        return s;
    }
};

constexpr u32 kSpecMagic = 0x43455053;  // "SPEC"

}  // namespace

std::string encode_handle(const SpecHandle& h) {
    Writer w;
    w.num(h.value);
    w.num(h.access);
    w.num(h.attributes);
    w.num(h.kind);
    w.num(h.con);
    w.num(h.dev);
    w.num<u8>(h.directory);
    w.num<int32_t>(h.fd);
    w.num(h.options);
    w.num(h.cell);
    w.num(h.size);
    w.num(h.prot);
    w.num(h.sec);
    w.num(h.grantable);
    w.str(h.nt_path);
    w.bytes(h.host_path);
    return w.out;
}

bool decode_handle(const std::string& data, size_t& at, SpecHandle& h) {
    Reader r{data};
    r.at = at;
    h.value = r.num<u64>();
    h.access = r.num<u32>();
    h.attributes = r.num<u32>();
    h.kind = r.num<u8>();
    h.con = r.num<u8>();
    h.dev = r.num<u8>();
    h.directory = r.num<u8>();
    h.fd = r.num<int32_t>();
    h.options = r.num<u32>();
    h.cell = r.num<u64>();
    h.size = r.num<u64>();
    h.prot = r.num<u32>();
    h.sec = r.num<u32>();
    h.grantable = r.num<u32>();
    h.nt_path = r.str();
    h.host_path = r.bytes();
    at = r.at;
    return r.ok;
}

std::string encode_spec(const BootSpec& s) {
    Writer w;
    w.num(kSpecMagic);
    for (auto* v : {&s.image, &s.cmdline, &s.cwd, &s.dll_path, &s.title, &s.desktop, &s.shell_info, &s.environment,
                    &s.con_title})
        w.str(*v);
    w.bytes(s.runtime_data);
    w.bytes(s.window);
    w.num(s.process_flags);
    w.num(s.error_mode);
    w.num(s.machine);
    for (u64 v : {s.std_in, s.std_out, s.std_err, s.console, s.parent_pid, s.token, s.protection}) w.num(v);
    w.num<u32>(s.handles.size());
    for (auto& h : s.handles) w.out += encode_handle(h);
    w.num<u8>(s.child);
    w.num<int32_t>(s.cursor_x);
    w.num<int32_t>(s.cursor_y);
    w.num(s.attr);
    for (u32 v : {s.in_cp, s.out_cp, s.in_mode, s.out_mode}) w.num(v);
    w.num<u8>(s.console_windows);
    w.num<u32>(s.console_flags);
    return w.out;
}

bool decode_spec(const std::string& data, BootSpec& s) {
    Reader r{data};
    if (r.num<u32>() != kSpecMagic) return false;
    for (auto* v : {&s.image, &s.cmdline, &s.cwd, &s.dll_path, &s.title, &s.desktop, &s.shell_info, &s.environment,
                    &s.con_title})
        *v = r.str();
    s.runtime_data = r.bytes();
    s.window = r.bytes();
    s.process_flags = r.num<u32>();
    s.error_mode = r.num<u32>();
    s.machine = r.num<u16>();
    for (u64* v : {&s.std_in, &s.std_out, &s.std_err, &s.console, &s.parent_pid, &s.token, &s.protection}) *v = r.num<u64>();
    u32 n = r.num<u32>();
    if (n > 4096) return false;
    for (u32 i = 0; i < n && r.ok; ++i) {
        SpecHandle h;
        if (!decode_handle(data, r.at, h)) return false;
        s.handles.push_back(std::move(h));
    }
    s.child = r.num<u8>();
    s.cursor_x = r.num<int32_t>();
    s.cursor_y = r.num<int32_t>();
    s.attr = r.num<u16>();
    for (u32* v : {&s.in_cp, &s.out_cp, &s.in_mode, &s.out_mode}) *v = r.num<u32>();
    s.console_windows = r.num<u8>();
    s.console_flags = r.num<u32>();
    return r.ok;
}

constexpr int kMaxFds = 160;  // fewer than win32k::kSessionFd

bool send_fds(int sock, const void* data, size_t len, const std::vector<int>& fds, int flags) {
    msghdr m{};
    iovec io{const_cast<void*>(data), len};
    m.msg_iov = &io;
    m.msg_iovlen = 1;
    std::vector<char> ctl(CMSG_SPACE(sizeof(int) * fds.size()));
    if (!fds.empty()) {
        m.msg_control = ctl.data();
        m.msg_controllen = ctl.size();
        cmsghdr* c = CMSG_FIRSTHDR(&m);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int) * fds.size());
        std::memcpy(CMSG_DATA(c), fds.data(), sizeof(int) * fds.size());
    }
    ssize_t n;
    do n = sendmsg(sock, &m, MSG_NOSIGNAL | flags);
    while (n < 0 && errno == EINTR);
    return n == static_cast<ssize_t>(len);
}

ssize_t recv_fds(int sock, void* data, size_t len, std::vector<int>& fds) {
    msghdr m{};
    iovec io{data, len};
    m.msg_iov = &io;
    m.msg_iovlen = 1;
    char ctl[CMSG_SPACE(sizeof(int) * kMaxFds)];
    m.msg_control = ctl;
    m.msg_controllen = sizeof(ctl);
    ssize_t n;
    do n = recvmsg(sock, &m, MSG_CMSG_CLOEXEC);
    while (n < 0 && errno == EINTR);
    // An error leaves msg_controllen as it was, and ctl with what the stack had before: with a length of 0 there, the loop
    // would never end. It happens when the other process ends before it has answered.
    if (n < 0) return n;
    for (cmsghdr* c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c)) {
        if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) continue;
        size_t k = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
        for (size_t i = 0; i < k; ++i) {
            int fd;
            std::memcpy(&fd, CMSG_DATA(c) + i * sizeof(int), sizeof(int));
            fds.push_back(fd);
        }
    }
    return n;
}

// ---- the zygote ----

namespace {

std::vector<std::string> g_child_args;  // argv for a child kernel
std::string g_self;                    // this kernel's executable
int g_ctl = -1;                        // in a child: the control socket to the parent
#ifdef __OHOS__
bool g_gpu_launcher = false;
#endif

[[noreturn]] void exec_child(std::vector<int>& fds, const std::vector<std::string>& args) {
    // Move the descriptors to 0..n-1, above everything first so none is overwritten early.
    int n = static_cast<int>(fds.size());
#ifndef __OHOS__
    for (int& fd : fds) fd = fcntl(fd, F_DUPFD_CLOEXEC, 300);
#endif
    for (int k = 0; k < n; ++k)
        if (dup2(fds[k], k) < 0) _exit(127);
    close_from(n, win32k::kSessionFd, win32k::kSessionFdEnd);
    for (int sig : {SIGINT, SIGQUIT, SIGCHLD, SIGPIPE, SIGTTOU, SIGTTIN}) signal(sig, SIG_DFL);
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, nullptr);
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
#ifdef __OHOS__
    _exit(pocketnt_main(static_cast<int>(args.size()), argv.data(), true));
#else
    execv(g_self.c_str(), argv.data());
    _exit(127);
#endif
}

// The program that has the phone's Vulkan driver (driver/gpu). It is next to the kernel: under its
// own name, or the one files need to be unpacked from an app.
#ifndef __OHOS__
std::string gpu_program() {
    std::string dir = g_self.substr(0, g_self.rfind('/') + 1);
    for (const char* name : {"pntgpu", "libpntgpu.so"})
        if (access((dir + name).c_str(), X_OK) == 0) return dir + name;
    return {};
}

std::string vulkan_program() {
    std::string dir = g_self.substr(0, g_self.rfind('/') + 1);
    for (const char* name : {"pntvk", "libpntvk.so"})
        if (access((dir + name).c_str(), X_OK) == 0) return dir + name;
    return {};
}

// The socket, the ring and the log become descriptors 3, 4 and 2 (kSocketFd and kRingFd of the protocols). The usual three
// stay what they are for everybody: some phones' Vulkan drivers print to standard output, which must not be the ring.
[[noreturn]] void exec_daemon(std::vector<int>& fds, const std::string& path, const char* argv0) {
    if (fds.size() != 3) _exit(127);
    for (int& fd : fds) fd = fcntl(fd, F_DUPFD_CLOEXEC, 200);
    int null = fcntl(::open("/dev/null", O_RDWR | O_CLOEXEC), F_DUPFD_CLOEXEC, 200);
    const int as[] = {null, fds[2], fds[2], fds[0], fds[1]};
    for (int k = 0; k < 5; ++k) dup2(as[k], k);
    close_from(5);
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, nullptr);
    execl(path.c_str(), argv0, nullptr);
    _exit(127);
}

[[noreturn]] void exec_gpu(std::vector<int>& fds) {
    exec_daemon(fds, gpu_program(), "pntgpu");
}

[[noreturn]] void exec_gpu_info(std::vector<int>& fds) {
    const std::string path = gpu_program();
    int n = static_cast<int>(fds.size());
    for (int& fd : fds) fd = fcntl(fd, F_DUPFD_CLOEXEC, 200);
    for (int k = 0; k < n; ++k) dup2(fds[k], k);
    close_from(n);
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, nullptr);
    execl(path.c_str(), "pntgpu", "--info", static_cast<char*>(nullptr));
    _exit(127);
}

[[noreturn]] void exec_vulkan(std::vector<int>& fds) {
    exec_daemon(fds, vulkan_program(), "pntvk");
}
#endif

// What comes with a request, before the child's own descriptors.
struct Request {
    enum : u32 { Child, Gpu, Vulkan, GpuInfo, Program, ImageTemplate } what = Child;
    u32 alive = 0;   // the session's liveness descriptor comes too
    int32_t sid = 0;  // the session (of the host) the one who asks is in
#ifdef __OHOS__
    u32 theme = 0;
    u64 session_base = 0;
#endif
};

#ifdef __OHOS__
static bool receive_image_template(const char* data, size_t size, int fd) {
    if (size < sizeof(u32) || (size - sizeof(u32)) % sizeof(ImageCopyRange)) return false;
    const size_t count = (size - sizeof(u32)) / sizeof(ImageCopyRange);
    if (!count || count > kImageTemplateMaxRanges) return false;
    u32 bytes;
    std::array<ImageCopyRange, kImageTemplateMaxRanges> ranges;
    std::memcpy(&bytes, data, sizeof bytes);
    std::memcpy(ranges.data(), data + sizeof bytes, count * sizeof(ImageCopyRange));
    return queue_image_template(fd, bytes, {ranges.data(), count});
}

// In a cold worker, restore only the descriptors belonging to the NT session.
constexpr int kSharedFds[] = {win32k::kSessionFd, win32k::kFrameFd, win32k::kSoundFd, win32k::kTimeFd};
constexpr size_t kRequestFds = 2 + std::size(kSharedFds);

static void restore_session_fds(const Request& request, const std::vector<int>& descriptors) {
    for (size_t i = 0; i < std::size(kSharedFds); ++i)
        if (dup2(descriptors[2 + i], kSharedFds[i]) < 0) _exit(127);
    if (dup2(descriptors[1], win32k::kZygoteFd) < 0) _exit(127);
    if (request.alive) {
        if (dup2(descriptors[kRequestFds], win32k::kLivenessFd) < 0) _exit(127);
    } else {
        ::close(win32k::kLivenessFd);
    }
    char at[24];
    snprintf(at, sizeof(at), "%llx", static_cast<unsigned long long>(request.session_base));
    setenv("POCKETNT_SESSION", at, 1);
    if (request.theme) setenv("POCKETNT_THEME_LOADER", "1", 1);
}
#endif

// One for the whole session: phones let an app have few processes. It ends when nobody is left who could ask.
[[noreturn]] void zygote_main(int sock) {
    const int32_t sid = getsid(0);
    prctl(PR_SET_NAME, "zygote");
    for (int sig : {SIGINT, SIGQUIT, SIGHUP, SIGTSTP}) signal(sig, SIG_IGN);  // for the Windows processes
    signal(SIGCHLD, SIG_IGN);  // children are reaped automatically
    for (;;) {
#ifdef __OHOS__
        if (image_templates_pending()) {
            pollfd incoming{sock, POLLIN, 0};
            if (poll(&incoming, 1, 0) == 0) {
                load_image_template_chunk();
                continue;
            }
        }
#endif
        std::string buf(64 << 10, '\0');
        std::vector<int> fds;
        ssize_t n = recv_fds(sock, buf.data(), buf.size(), fds);
        if (n == 0) _exit(0);
        if (n < 0) {
            for (int fd : fds) ::close(fd);
            _exit(1);
        }
        Request r;
        if (static_cast<size_t>(n) < sizeof r) {
            for (int fd : fds) ::close(fd);
            continue;
        }
        std::memcpy(&r, buf.data(), sizeof r);
#ifdef __OHOS__
        if (r.what == Request::ImageTemplate) {
            if (fds.size() != 1 || !receive_image_template(buf.data() + sizeof r, n - sizeof r, fds.front()))
                for (int fd : fds) ::close(fd);
            continue;
        }
#endif
        if (fds.size() < 2u) {
            for (int fd : fds) ::close(fd);
            continue;
        }
#ifdef __OHOS__
        const size_t first = kRequestFds + bool(r.alive);
        if (fds.size() < first + 3 || fds.size() > kMaxFds || buf[n - 1] != '\0' ||
            (r.what != Request::Child && r.what != Request::Program)) {
            int32_t failure = -1;
            send(fds[0], &failure, sizeof failure, MSG_NOSIGNAL);
            for (int fd : fds) ::close(fd);
            continue;
        }
        // The host's libc atfork hooks can close low-numbered descriptors. Rehome
        // the SCM_RIGHTS copies before fork, then install guest numbers in the child.
        bool copied = true;
        for (size_t i = 1; i < fds.size(); ++i) {
            int copy = fcntl(fds[i], F_DUPFD_CLOEXEC, 300);
            if (copy < 0) { copied = false; break; }
            ::close(fds[i]);
            fds[i] = copy;
        }
        pid_t parent = getpid();
        pid_t pid = copied ? fork() : -1;
#else
        pid_t pid = fork();
#endif
        if (pid == 0) {
            ::close(sock);
            signal(SIGHUP, SIG_DFL);
            signal(SIGTSTP, SIG_DFL);
            if (r.sid != sid) setsid();  // a service's: not the terminal's
#ifdef __OHOS__
            if (prctl(PR_SET_PDEATHSIG, SIGKILL) != 0 || getppid() != parent) _exit(127);
            discard_pending_image_templates();
            restore_session_fds(r, fds);
            std::vector<int> own(fds.begin() + first, fds.end());
#else
            std::vector<int> own(fds.begin() + 2 + (r.alive ? 1 : 0), fds.end());
            if (r.what == Request::Gpu) exec_gpu(own);
            if (r.what == Request::GpuInfo) exec_gpu_info(own);
            if (r.what == Request::Vulkan) exec_vulkan(own);
            // Above what is moved around next.
            int ask = fcntl(fds[1], F_DUPFD, 300), alive = r.alive ? fcntl(fds[2], F_DUPFD, 300) : -1;
            for (int& fd : own) fd = fcntl(fd, F_DUPFD_CLOEXEC, 300);
            dup2(ask, win32k::kZygoteFd);
            if (r.alive) dup2(alive, win32k::kLivenessFd);
#endif
            std::vector<std::string> args;
            for (size_t at = sizeof r; at < static_cast<size_t>(n);) {
                args.emplace_back(buf.c_str() + at);
                at += args.back().size() + 1;
            }
            exec_child(own, args);
        }
        int32_t reply = pid;
        send(fds[0], &reply, sizeof reply, MSG_NOSIGNAL);
        for (int fd : fds) ::close(fd);
    }
}

bool read_full(int fd, void* p, size_t n) {
    auto* b = static_cast<char*>(p);
    while (n) {
        ssize_t k = ::read(fd, b, n);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return false;
        b += k;
        n -= static_cast<size_t>(k);
    }
    return true;
}

bool write_full(int fd, const void* p, size_t n) {
    auto* b = static_cast<const char*>(p);
    while (n) {
        ssize_t k = ::send(fd, b, n, MSG_NOSIGNAL);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return false;
        b += k;
        n -= static_cast<size_t>(k);
    }
    return true;
}

}  // namespace

#ifdef __OHOS__
void offer_image_template(int fd, u32 bytes, std::span<const ImageCopyRange> ranges) {
    Request request{};
    request.what = Request::ImageTemplate;
    std::string packet(reinterpret_cast<const char*>(&request), sizeof request);
    packet.append(reinterpret_cast<const char*>(&bytes), sizeof bytes);
    packet.append(reinterpret_cast<const char*>(ranges.data()), ranges.size_bytes());
    send_fds(win32k::kZygoteFd, packet.data(), packet.size(), {fd}, MSG_DONTWAIT);
}
#endif

static void find_self() {
    char buf[4096];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) g_self.assign(buf, static_cast<size_t>(n));
}

void zygote_start() {
#ifdef __OHOS__
    const pid_t owner = getpid();
#else
    find_self();
#endif
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) != 0) {
#ifdef __OHOS__
        fatal("zygote socketpair: %s", strerror(errno));
#else
        return;
#endif
    }
#ifdef __OHOS__
    const int channel = fcntl(sv[1], F_DUPFD_CLOEXEC, 200);
    if (channel < 0) fatal("zygote descriptor: %s", strerror(errno));
    ::close(sv[1]);
    sv[1] = channel;
#endif
    int size = 256 << 10;
    setsockopt(sv[0], SOL_SOCKET, SO_SNDBUF, &size, sizeof size);
    pid_t pid = fork();
    if (pid == 0) {
#ifdef __OHOS__
        if (prctl(PR_SET_PDEATHSIG, SIGKILL) != 0 || getppid() != owner) _exit(127);
        ::close(sv[0]);
        zygote_main(sv[1]);
#else
        // The request socket; and what the session's processes share, but for what tells that one is alive.
        dup2(sv[1], 3);
        ::close(win32k::kLivenessFd);
        close_from(4, win32k::kSessionFd, win32k::kSessionFdEnd);
        int null = ::open("/dev/null", O_RDWR | O_CLOEXEC);  // the terminal, or a pipe, may end before the session does
        for (int k = 0; k < 3; ++k) dup2(null, k);
        ::close(null);
        zygote_main(3);
#endif
    }
    ::close(sv[1]);
#ifdef __OHOS__
    if (pid < 0 || dup2(sv[0], win32k::kZygoteFd) < 0) fatal("zygote startup: %s", strerror(errno));
#else
    if (pid > 0) dup2(sv[0], win32k::kZygoteFd);
#endif
    ::close(sv[0]);
}

void spawn_init(const std::vector<std::string>& kernel_args) {
    find_self();
    g_child_args = {"pocketnt"};
    g_child_args.insert(g_child_args.end(), kernel_args.begin(), kernel_args.end());
    g_child_args.push_back("--child");
}

bool gpu_available() {
#ifdef __OHOS__
    return g_gpu_launcher && fcntl(win32k::kGpuLauncherFd, F_GETFD) >= 0;
#else
    static const bool yes = !gpu_program().empty();
    return yes;
#endif
}

#ifdef __OHOS__
bool set_gpu_launcher(int fd) {
    g_gpu_launcher = fd >= 0 && dup2(fd, win32k::kGpuLauncherFd) >= 0;
    return g_gpu_launcher;
}
#endif

static int request(decltype(Request::what) what, const std::vector<int>& fds,
                   const std::vector<std::string>& args, bool service = false) {
#ifdef __OHOS__
    if (fds.size() + kRequestFds + 1 > kMaxFds || what == Request::Gpu) return -1;
#else
    if (fds.size() + 3 > kMaxFds) return -1;
#endif
    Request r;
    r.what = what;
    r.alive = !service && fcntl(win32k::kLivenessFd, F_GETFD) >= 0;
#ifdef __OHOS__
    r.theme = std::getenv("POCKETNT_THEME_LOADER") != nullptr;
    r.session_base = win32k::g_session_base;
#endif
    r.sid = getsid(0);
    std::string data(reinterpret_cast<char*>(&r), sizeof r);
    for (const auto& a : args) data.append(a.c_str(), a.size() + 1);
    if (data.size() > (64u << 10)) return -1;
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) != 0) return -1;
    std::vector<int> all{sv[1], win32k::kZygoteFd};
#ifdef __OHOS__
    all.insert(all.end(), std::begin(kSharedFds), std::end(kSharedFds));
#endif
    if (r.alive) all.push_back(win32k::kLivenessFd);
    all.insert(all.end(), fds.begin(), fds.end());
    const bool sent = send_fds(win32k::kZygoteFd, data.data(), data.size(), all);
    ::close(sv[1]);
    int32_t pid = -1;
    ssize_t n = 0;
    if (sent) {
        do n = recv(sv[0], &pid, sizeof(pid), 0);
        while (n < 0 && errno == EINTR);
    }
    ::close(sv[0]);
    return n == sizeof(pid) ? pid : -1;
}
int spawn_child(const std::vector<int>& fds) { return request(Request::Child, fds, g_child_args); }
#ifdef __OHOS__
static int launch_graphics(const std::vector<int>& fds, RendererCommand command) {
    if (!gpu_available() || fds.size() != 3) return -1;
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) != 0) return -1;
    const bool sent = send_fds(win32k::kGpuLauncherFd, &command, sizeof(command), {pair[1], fds[0], fds[1], fds[2]});
    ::close(pair[1]);
    int32_t pid = -1;
    pollfd reply{pair[0], POLLIN, 0};
    if (sent && poll(&reply, 1, 12000) > 0 && (reply.revents & POLLIN)) {
        if (recv(pair[0], &pid, sizeof(pid), 0) != sizeof(pid)) pid = -1;
    }
    ::close(pair[0]);
    return pid;
}
#endif

int spawn_gpu(const std::vector<int>& fds, bool opengl) {
#ifdef __OHOS__
    return launch_graphics(fds, opengl ? RendererCommand::OpenGL : RendererCommand::Direct3D);
#else
    if (opengl) return -1;
    return request(Request::Gpu, fds, g_child_args);
#endif
}

#ifdef __OHOS__
int spawn_program(const std::vector<std::string>& args, bool service) {
    const int input = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (input < 0) return -1;
    const int pid = request(Request::Program, {input, log_fd(), log_fd()}, args, service);
    ::close(input);
    return pid;
}
#endif

bool vulkan_available() {
#ifdef __OHOS__
    return gpu_available();
#else
    return !vulkan_program().empty();
#endif
}

int spawn_vulkan(const std::vector<int>& fds) {
#ifdef __OHOS__
    return launch_graphics(fds, RendererCommand::Vulkan);
#else
    return request(Request::Vulkan, fds, g_child_args);
#endif
}

int spawn_gpu_info(const std::vector<int>& fds) {
#ifdef __OHOS__
    return launch_graphics(fds, RendererCommand::DeviceInfo);
#else
    return request(Request::GpuInfo, fds, g_child_args);
#endif
}

// ---- in a child ----

bool child_read_spec(BootSpec& s) {
    g_ctl = kChildCtlFd;
    u32 len = 0;
    if (!read_full(g_ctl, &len, sizeof(len)) || len > (64u << 20)) return false;
    std::string data(len, '\0');
    if (!read_full(g_ctl, data.data(), len)) return false;
    fcntl(g_ctl, F_SETFD, FD_CLOEXEC);
    return decode_spec(data, s);
}

bool is_child() { return g_ctl >= 0; }

void child_report_ready(u64 peb, u64 params, u64 tid) {
    if (g_ctl < 0) return;
    ReadyMsg m;
    m.peb = peb;
    m.params = params;
    m.tid = tid;
    write_full(g_ctl, &m, sizeof(m));
}

void child_wait_resume() {
    if (g_ctl < 0) return;
    char b;
    if (!read_full(g_ctl, &b, 1)) _exit(0xFF);  // the parent went away before starting us
}

void child_report_exit(u32 status) {
    if (g_ctl < 0) return;
    ExitMsg m;
    m.status = status;
    if (console_enabled()) {
        ConsoleState cs = console_state();
        m.cursor_x = cs.cx;
        m.cursor_y = cs.cy;
    }
    write_full(g_ctl, &m, sizeof(m));
}

}  // namespace pn
