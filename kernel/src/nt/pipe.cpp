// Named pipes, anonymous ones included (CreatePipe makes a named pipe with a made-up name).
//
// A pipe is a pair of connected Unix sockets, so an end handed to another process is just a
// descriptor. Names are the host's abstract socket names, which every process of the session sees and
// which go away with the process that holds them. The n-th instance of a pipe has two:
//   pocketnt-pipe.<session>.<hash of the name>.<n>    taken as long as the instance exists
//   the same with "+" at the end                      listened on while a client may connect
// Every copy of a named server handle holds the first address, including after its creator closes it.
// While an end listens, its descriptor is the listening socket. A process that gets it then, by inheritance or by DuplicateHandle, gets a
// channel to the one that it comes from: whoever takes the client sends the others its socket over that.
// A pipe whose type is "message" uses SOCK_SEQPACKET, which keeps messages apart.
//
// Pipe I/O takes the file mutex before the instance mutex. Acquire the
// pipe names and kernel object locks after the instance mutex.
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

#include "../file.hpp"
#include "../ke.hpp"
#include "../explorer_startup.hpp"
#include "../log.hpp"
#include "../spawn.hpp"
#include "../syscall.hpp"
#include "../thread.hpp"
#include "../vm.hpp"
#include "../win32k/session.hpp"
#include "afd.hpp"
#include "token.hpp"

namespace pn {

constexpr NTSTATUS PIPE_NOT_AVAILABLE = 0xC00000AC, PIPE_CONNECTED = 0xC00000B2,
                   PIPE_LISTENING = 0xC00000B3, PIPE_EMPTY = 0xC00000D9, PIPE_DISCONNECTED = 0xC00000B0, PIPE_CLOSING = 0xC00000B1,
                   PIPE_IS_BROKEN = 0xC000014B, INSTANCE_NOT_AVAILABLE = 0xC00000AB, WAIT_TIMED_OUT = 0xC00000B5,
                   BAD_IMPERSONATION_LEVEL = 0xC00000A5, CANNOT_IMPERSONATE = 0xC000010D,
                   MESSAGE_CUT = 0x80000005;

enum class PipeState : u8 { Disconnected = 1, Listening = 2, Connected = 3 };  // as FilePipeLocalInformation has them

// Poll the cancellation descriptor alongside the pipe, so a cancellation
// wakes just its reader or writer and never consumes a byte from the pipe.
// Reuse the descriptor across waits by the same thread.
struct PipeSignal {
    int fd = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    u64 iosb = 0;
    bool active = false, cancelled = false;
    ~PipeSignal() { if (fd >= 0) ::close(fd); }
};

bool pipe_cancel_sync(Thread& thread, u64 iosb) {
    std::lock_guard lock(wait_mutex());
    auto* signal = thread.pipe_signal.get();
    if (!signal || !signal->active || signal->cancelled || (iosb && iosb != signal->iosb)) return false;
    int rc;
    do {
        rc = ::eventfd_write(signal->fd, 1);
    } while (rc && errno == EINTR);
    if (rc) return false;
    signal->cancelled = true;
    return true;
}

struct PipeClientSecurity {
    u64 token = 0;
    u64 context = 0;
    u32 version = 1;
    u8 level = 2;  // SecurityImpersonation, the default for local pipes
    bool dynamic = false;
    bool effective_only = false;
    u8 reserved = 0;
};
static_assert(sizeof(PipeClientSecurity) == 24);

namespace ke {

struct PipeContext {
    struct Write {
        Cell* token;
        u64 remaining;
        u8 level;
    };
    win32k::sdeque<Write> writes;
    Cell* last = nullptr;
    u8 last_level = 0;

    // Transferred server handles refer to the same connection and read
    // state even before a process adopts the accepted socket.
    PipeClientSecurity security;
    Cell* connection = nullptr;
    bool data_read = false;
};

void destroy_pipe_context(PipeContext* context) {
    for (const auto& write : context->writes) unpin(write.token);
    if (context->last) unpin(context->last);
    if (context->connection) unpin(context->connection);
    win32k::shm_delete(context);
}

}  // namespace ke

struct PipeInstance {
    std::mutex mu;
    PipeState state = PipeState::Listening;
    Account owner = Account::User;
    std::string address;   // of the instance; empty for an anonymous pipe
    int marker = -1;       // holds that address
    int client_fd = -1;    // an anonymous pipe's other end, until it is opened
    bool messages = false;
    u32 max_instances = 0;
    u32 in_quota = 0, out_quota = 0;
    std::vector<int> peers;  // channels to the other processes that have it, while it listens
    PipeClientSecurity client_security;
    std::shared_ptr<Object> context;
    std::shared_ptr<Object> server_context;
    bool client_data_read = false;

    bool has_read_client() const {
        if (!server_context) return client_data_read;
        ke::Guard guard;
        return server_context->cell->pipe_context->data_read;
    }

    void set_client_read(bool value) {
        if (server_context) {
            ke::Guard guard;
            server_context->cell->pipe_context->data_read = value;
        }
        client_data_read = value;
    }

    void publish_security() {
        if (!server_context) return;
        ke::Guard guard;
        auto& shared = *server_context->cell->pipe_context;
        ke::Cell* cell = context ? context->cell : nullptr;
        if (shared.connection != cell) {
            if (cell) cell->in_flight++;
            if (shared.connection) ke::unpin(shared.connection);
            shared.connection = cell;
        }
        shared.security = client_security;
    }

    std::shared_ptr<Object> read_security(PipeClientSecurity& security) const {
        if (!server_context) {
            security = client_security;
            return context;
        }
        ke::Guard guard;
        const auto& shared = *server_context->cell->pipe_context;
        security = shared.security;
        return shared.connection ? ke::proxy(shared.connection) : nullptr;
    }

    ~PipeInstance() {
        for (int p : peers) ::close(p);
        if (client_fd >= 0) ::close(client_fd);
        if (marker >= 0) ::close(marker);
    }
};

namespace {

constexpr const char16_t* kRoot = u"\\Device\\NamedPipe\\";
constexpr u32 kMaxInstances = 254;
std::atomic<u32> g_serial{0};
// Anonymous pipes are opened by the process that made them, by the name we made up.
std::mutex g_anonymous_mu;
std::map<std::u16string, std::weak_ptr<PipeInstance>> g_anonymous;

u64 pipe_key(const std::u16string& name) {
    std::u16string upper = upcase(name);
    // Other names of the pipe of lsass, as the registry has them for the driver (Services\Npfs\Aliases).
    for (const char16_t* alias : {u"LSARPC", u"SAMR", u"NETLOGON"})
        if (upper == alias) upper = u"LSASS";
    u64 h = 0xCBF29CE484222325;
    for (char16_t ch : upper) h = (h ^ ch) * 0x100000001B3;
    return h;
}

std::string address_base(u64 key) {
    // Both ends use the shared session identity, including on hosts that deny fstat on the session descriptor.
    char buf[80];
    std::snprintf(buf, sizeof buf, "pocketnt-pipe.%llx.%016llx.", static_cast<unsigned long long>(win32k::session_id()),
                  static_cast<unsigned long long>(key));
    return buf;
}

socklen_t fill_address(sockaddr_un& a, const std::string& name) {
    std::memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    std::memcpy(a.sun_path + 1, name.data(), name.size());
    return static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + name.size());
}

// A socket with that address, or -1 with errno.
int bound_socket(int type, const std::string& name) {
    int s = ::socket(AF_UNIX, type | SOCK_CLOEXEC, 0);
    if (s < 0) return -1;
    sockaddr_un a;
    socklen_t n = fill_address(a, name);
    if (::bind(s, reinterpret_cast<sockaddr*>(&a), n) == 0) return s;
    int e = errno;
    ::close(s);
    errno = e;
    return -1;
}
bool address_taken(const std::string& name) {
    int s = bound_socket(SOCK_DGRAM, name);
    if (s >= 0) ::close(s);
    return s < 0 && errno == EADDRINUSE;
}

// One entry for each pipe name, preserved while any instance reserves an
// address. The key crosses the same case and alias boundaries as the socket.
struct PipeNames {
    struct Name {
        win32k::sstring text;
        Account owner;
        u32 slots;  // one past the highest reserved index, including gaps
    };
    win32k::ShmLock lock;
    using Address = std::basic_string<char, std::char_traits<char>, win32k::ShmAlloc<char>>;
    win32k::smap<u64, Name> names;
    // The socket has accepted the initial context record for delivery, but
    // the server has not taken it off the listener yet.
    win32k::smap<u64, Address> pending_contexts;
    size_t next_prune = 512, next_context_prune = 64;
};

PipeNames& pipe_names() { return win32k::shared_state<PipeNames>(win32k::SLOT_PIPES); }

// The marker reserves the name and instance slot while a listener exists.
// Drop queued references when that reservation has gone or the listener
// has been replaced. Call with the names lock.
void discard_pipe_contexts(PipeNames& all, std::string_view replaced = {}) {
    std::erase_if(all.pending_contexts, [&](const auto& entry) {
        const std::string_view address(entry.second.data(), entry.second.size());
        if (replaced.empty() ? address_taken(std::string(address)) : address != replaced) return false;
        ke::Guard guard;
        ke::unpin(reinterpret_cast<ke::Cell*>(entry.first));
        return true;
    });
}

u32 instances(u64 key, u32 slots) {
    const std::string base = address_base(key);
    u32 n = 0;
    for (u32 i = 0; i < slots; ++i)
        if (address_taken(base + std::to_string(i))) ++n;
    return n;
}

// The caller holds the names lock when reserving the marker. Publish the
// owner before the listener becomes reachable by clients in other processes.
void remember_name(PipeNames& all, u64 key, const std::u16string& name, Account owner, u32 slots) {
    all.names.insert_or_assign(key, PipeNames::Name{win32k::sstr(name), owner, slots});
    if (all.names.size() < all.next_prune) return;
    std::erase_if(all.names, [](const auto& entry) { return !instances(entry.first, entry.second.slots); });
    all.next_prune = all.names.size() + 512;
}

void size_buffers(int fd, bool messages) {
    if (!messages) return;  // a message has to fit
    int n = 1 << 20;
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &n, sizeof n);
}

int listener(const std::string& address, bool messages) {
    // A client that waits for the name may hold it for a moment.
    for (int i = 0; i < 200; ++i) {
        int s = bound_socket((messages ? SOCK_SEQPACKET : SOCK_STREAM) | SOCK_NONBLOCK, address + "+");
        if (s >= 0) {
            auto& all = pipe_names();
            std::lock_guard lock(all.lock);
            discard_pipe_contexts(all, address);
            if (::listen(s, 0) == 0) {
                win32k::pipe_listeners().notify_all();
                return s;
            }
            const int error = errno;
            ::close(s);
            errno = error;
            return -1;
        }
        if (errno != EADDRINUSE) return -1;
        ::usleep(500);
    }
    return -1;
}

bool listens(const std::string& address) {
    for (int i = 0; i < 20; ++i) {  // a client that waits for the name may hold it for a moment
        bool taken = false;
        for (int type : {SOCK_STREAM, SOCK_SEQPACKET}) {  // each type has names of its own
            int s = bound_socket(type, address + "+");
            if (s < 0) taken = true;
            else ::close(s);
        }
        if (!taken) return false;
        ::usleep(500);
    }
    return true;
}

// An instance from another process does not hold its address: a later one may have it by now. Clients look at all of them.
bool own_address(PipeInstance& p, const std::u16string& name) {
    if (p.marker >= 0) return true;
    const u64 key = pipe_key(name);
    const std::string base = address_base(key);
    for (u32 i = 0; i < kMaxInstances; ++i) {
        const std::string address = base + std::to_string(i);
        int s = bound_socket(SOCK_DGRAM, address);
        if (s < 0) continue;
        if (listens(address)) {
            ::close(s);
            continue;
        }
        p.marker = s;
        p.address = address;
        auto& all = pipe_names();
        std::lock_guard lk(all.lock);
        auto it = all.names.find(key);
        if (it != all.names.end()) it->second.slots = std::max(it->second.slots, i + 1);
        else remember_name(all, key, name, p.owner, i + 1);
        return true;
    }
    return false;
}

std::shared_ptr<File> pipe_file(int fd, const std::u16string& name, u32 options, bool messages) {
    auto f = make_fd_file(-1, false, Device::Pipe);
    attach_endpoint(*f, fd);
    f->nt_path = kRoot + name;
    f->options = options;
    f->messages = messages;
    return f;
}

std::shared_ptr<Object> create_pipe_context() {
    ke::Guard guard;
    return ke::proxy(ke::new_pipe_context(win32k::shm_new<ke::PipeContext>()));
}

std::shared_ptr<Object> receive_pipe_context(u64 address) {
    if (!address) return {};
    ke::Guard guard;
    auto* cell = reinterpret_cast<ke::Cell*>(address);
    auto object = ke::proxy(cell);
    ke::unpin(cell);
    return object;
}

bool send_client(int channel, int fd, PipeClientSecurity& security) {
    iovec v{&security, sizeof(security)};
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))] = {};
    msghdr m{};
    m.msg_iov = &v;
    m.msg_iovlen = 1;
    m.msg_control = control;
    m.msg_controllen = sizeof control;
    cmsghdr* h = CMSG_FIRSTHDR(&m);
    h->cmsg_level = SOL_SOCKET;
    h->cmsg_type = SCM_RIGHTS;
    h->cmsg_len = CMSG_LEN(sizeof(int));
    std::memcpy(CMSG_DATA(h), &fd, sizeof fd);
    ke::Guard guard(security.context != 0);
    if (::sendmsg(channel, &m, MSG_DONTWAIT | MSG_NOSIGNAL) != sizeof(security)) return false;
    if (security.context) reinterpret_cast<ke::Cell*>(security.context)->in_flight++;
    return true;
}

int receive_client(int channel, PipeClientSecurity& security) {
    iovec v{&security, sizeof(security)};
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))] = {};
    msghdr m{};
    m.msg_iov = &v;
    m.msg_iovlen = 1;
    m.msg_control = control;
    m.msg_controllen = sizeof control;
    if (::recvmsg(channel, &m, MSG_DONTWAIT | MSG_CMSG_CLOEXEC) != sizeof(security)) return -1;
    cmsghdr* h = CMSG_FIRSTHDR(&m);
    if (!h || h->cmsg_type != SCM_RIGHTS) return -1;
    int fd;
    std::memcpy(&fd, CMSG_DATA(h), sizeof fd);
    return fd;
}

// Both connect and accept hold the names lock until the connection's first
// record has been sent or consumed. Guest reads see only the following data.
int accept_pipe_socket(int listener, const std::string& address, PipeClientSecurity& security) {
    auto& all = pipe_names();
    std::lock_guard lk(all.lock);
    const int fd = ::accept4(listener, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
    if (fd < 0) return -1;
    ucred peer{};
    socklen_t len = sizeof(peer);
    ssize_t received = -1;
    if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &len) == 0 && peer.uid == getuid()) {
        do received = ::recv(fd, &security, sizeof(security), MSG_DONTWAIT);
        while (received < 0 && errno == EINTR);
    }
    if (received == sizeof(security) && security.version == 1 && security.level <= 3) {
        if (!security.dynamic && !security.context) return fd;
        const auto it = all.pending_contexts.find(security.context);
        if (security.dynamic && it != all.pending_contexts.end() &&
            std::string_view(it->second.data(), it->second.size()) == address) {
            all.pending_contexts.erase(it);  // accept_client takes ownership of the queued pin
            return fd;
        }
    }
    ::close(fd);
    errno = EAGAIN;
    return -1;
}

// Takes the client that waits at a listening server end, if there is one, or gets it from another process that has the same end.
bool accept_client(File& f) {
    if (!f.pipe) return true;
    std::lock_guard lk(f.pipe->mu);
    auto& peers = f.pipe->peers;
    if (f.pipe->state != PipeState::Listening) return f.pipe->state == PipeState::Connected;
    int s = -1, from = -1;
    PipeClientSecurity security;
    for (int tries = 0;; ++tries) {
        s = accept_pipe_socket(f.fd, f.pipe->address, security);
        if (s >= 0 || peers.empty()) break;
        const bool taken = errno == EINVAL;  // it was shut down: somebody has the client, and is about to send it
        for (int p : peers)
            if (s < 0 && (s = receive_client(p, security)) >= 0) from = p;
        if (s >= 0) break;
        if (tries >= (taken ? 1000 : 2)) {
            if (taken) f.pipe->state = PipeState::Disconnected;
            break;
        }
        ::usleep(taken ? 1000 : 100);
    }
    if (s < 0) return false;
    f.pipe->context = receive_pipe_context(security.context);
    // No other client may come to it, and whoever waits for this one wakes up.
    if (from < 0 && !peers.empty()) ::shutdown(f.fd, SHUT_RDWR);
    fcntl(s, F_SETFL, 0);
    size_buffers(s, f.messages);
    for (int p : peers) {
        if (p != from) send_client(p, s, security);
        ::close(p);
    }
    peers.clear();
    ::dup3(s, f.fd, O_CLOEXEC);  // which stops the listening
    ::close(s);
    f.pipe->client_security = security;
    f.pipe->publish_security();
    f.pipe->state = PipeState::Connected;
    return true;
}

NTSTATUS not_connected(File& f) {
    if (accept_client(f)) return st::SUCCESS;
    std::lock_guard lk(f.pipe->mu);
    return f.pipe->state == PipeState::Listening ? PIPE_LISTENING : PIPE_DISCONNECTED;
}

// The next record's length, or an upper bound when the caller only needs
// room for a read. Returns -1 for an empty queue and -2 for a broken pipe.
long next_message(int fd, bool exact = false) {
    char ch;
    iovec buffer{&ch, 1};
    for (;;) {
        msghdr message{};
        message.msg_iov = &buffer;
        message.msg_iovlen = 1;
        ssize_t n = ::recvmsg(fd, &message, MSG_PEEK | MSG_TRUNC | MSG_DONTWAIT);
        if (n == 1 && (message.msg_flags & MSG_TRUNC)) {
            // HarmonyOS reports only the copied byte. FIONREAD can include
            // more than one record, so use it only as a buffer size.
            int queued = 0;
            if (::ioctl(fd, FIONREAD, &queued) != 0) return -2;
            if (!queued) return -1;
            if (!exact) return queued;
            std::string record(static_cast<size_t>(queued), 0);
            n = ::recv(fd, record.data(), record.size(), MSG_PEEK | MSG_DONTWAIT);
        }
        if (n > 0) return n;
        if (n == 0) return -2;
        if (errno != EINTR) return errno == EAGAIN ? -1 : -2;
    }
}

// ---- long writes --------------------------------------------------------------------------
// On Windows all of what one call writes is there for a reader at once, however much it is, and programs rely on it: they read a
// length and then take what one more call gives for the whole. A Linux socket gets long data in pieces. So who writes some says so
// here, and a reader that got less than it wants waits for the rest.

//
// It is the other way round for a read that waits already when somebody writes: it ends with what that one write brings, even if the
// next one follows at once. Git reads a line that way, two bytes at a time, and lost the first byte of what came behind it. A socket
// does not say where a write ends, so who waits says so here, too, and the first to write leaves its length there.

struct PipeWrites {
    struct Slot {
        std::atomic<i32> pid;  // of the host; 0: free
        std::atomic<u64> pipe;
    } slot[256];
    struct Waiting {  // all but the lock is under the lock
        i32 pid;
        u32 first;  // how much the first write brings, 0 before it
        u64 pipe;
    };
    struct Bucket {
        std::atomic<i32> lock;  // the host's id of the process that has it
        Waiting reader[4];
    } bucket[256];
};
constexpr u32 kOnePiece = 2048;  // Linux does not split what is this short

PipeWrites& pipe_writes() { return win32k::shared_state<PipeWrites>(win32k::SLOT_PIPE_WRITES); }

// A connection and its direction, the same number at both ends. 0 if it has no address.
u64 direction_of(const File& f, bool writes) {
    sockaddr_un a;
    socklen_t n = sizeof a;
    const bool server = f.pipe != nullptr;
    if ((server ? ::getsockname : ::getpeername)(f.fd, reinterpret_cast<sockaddr*>(&a), &n) != 0) return 0;
    const size_t head = offsetof(sockaddr_un, sun_path);
    if (n <= head + 1) return 0;
    u64 h = 0xCBF29CE484222325;
    for (size_t i = 1; i < n - head; ++i) h = (h ^ static_cast<u8>(a.sun_path[i])) * 0x100000001B3;
    return (h << 1 | (server == writes)) | u64{1} << 63;
}

class LongWrite {
public:
    LongWrite(const File& f, u32 len) {
        const u64 pipe = len > kOnePiece && !f.messages ? direction_of(f, true) : 0;
        if (!pipe) return;
        for (auto& s : pipe_writes().slot) {
            i32 old = s.pid.load();
            if (old && (::kill(old, 0) == 0 || errno == EPERM)) continue;
            if (!s.pid.compare_exchange_strong(old, getpid())) continue;
            s.pipe.store(pipe);
            mine_ = &s;
            return;
        }
    }
    ~LongWrite() {
        if (!mine_) return;
        mine_->pipe.store(0);
        mine_->pid.store(0);
    }
    LongWrite(const LongWrite&) = delete;
    LongWrite& operator=(const LongWrite&) = delete;

private:
    PipeWrites::Slot* mine_ = nullptr;
};

bool process_gone(i32 pid) { return ::kill(pid, 0) != 0 && errno == ESRCH; }

// Held for a look and a call that does not wait. The innermost lock.
class WaitingLock {
public:
    explicit WaitingLock(u64 pipe) : b_(pipe_writes().bucket[(pipe ^ pipe >> 17) % std::size(pipe_writes().bucket)]) {
        for (u32 n = 1;; ++n) {
            i32 owner = 0;
            if (b_.lock.compare_exchange_weak(owner, getpid(), std::memory_order_acquire)) return;
            if (n % 64 == 0) sched_yield();
            if (n % 65536 == 0 && owner && process_gone(owner)) b_.lock.compare_exchange_strong(owner, 0);
        }
    }
    ~WaitingLock() { b_.lock.store(0, std::memory_order_release); }
    WaitingLock(const WaitingLock&) = delete;
    WaitingLock& operator=(const WaitingLock&) = delete;
    PipeWrites::Waiting* find(u64 pipe) {
        for (auto& w : b_.reader)
            if (w.pid && w.pipe == pipe) return &w;
        return nullptr;
    }
    PipeWrites::Waiting* add(u64 pipe) {
        if (auto* w = find(pipe); w && !process_gone(w->pid)) return nullptr;  // two that read at once: either may get it
        for (auto& w : b_.reader)
            if (!w.pid || w.pipe == pipe || process_gone(w.pid)) return w = {getpid(), 0, pipe}, &w;
        return nullptr;
    }

private:
    PipeWrites::Bucket& b_;
};

// A read from a pipe of bytes, which may have to wait.
class WaitingRead {
public:
    explicit WaitingRead(const File& f) : pipe_(f.messages ? 0 : direction_of(f, false)) {}
    ~WaitingRead() {
        if (!mine_) return;
        WaitingLock lk(pipe_);
        mine_->pid = 0;
    }
    WaitingRead(const WaitingRead&) = delete;
    WaitingRead& operator=(const WaitingRead&) = delete;

    // As recv. len becomes less if the write that ended the wait is shorter.
    ssize_t take(int fd, void* to, u32& len) {
        if (!pipe_) return ::recv(fd, to, len, MSG_DONTWAIT);
        WaitingLock lk(pipe_);
        if (mine_ && mine_->first) len = std::min(len, mine_->first);
        const ssize_t n = ::recv(fd, to, len, MSG_DONTWAIT);
        const int error = errno;
        if (n < 0 && error == EAGAIN) {
            if (!mine_) mine_ = lk.add(pipe_);
        } else if (mine_ && !(n < 0 && error == EINTR)) {
            mine_->pid = 0;
            mine_ = nullptr;
        }
        errno = error;
        return n;
    }

private:
    const u64 pipe_;
    PipeWrites::Waiting* mine_ = nullptr;
};

// The first piece of a write, as send. Who waits for it learns how long all of it is.
ssize_t begin_write(const File& f, const void* from, u32 len) {
    const u64 pipe = f.messages ? 0 : direction_of(f, true);
    if (!pipe) return ::send(f.fd, from, len, MSG_DONTWAIT | MSG_NOSIGNAL);
    WaitingLock lk(pipe);
    const ssize_t n = ::send(f.fd, from, len, MSG_DONTWAIT | MSG_NOSIGNAL);
    const int error = errno;
    if (auto* w = n > 0 ? lk.find(pipe) : nullptr; w && !w->first) w->first = len;
    errno = error;
    return n;
}

// Whether somebody is at it. Not for the network thread if it is this process: it would wait for itself.
bool being_written(u64 pipe, bool sync) {
    for (auto& s : pipe_writes().slot)
        if (s.pipe.load() == pipe) {
            const i32 pid = s.pid.load();
            if (pid && (sync || pid != getpid())) return true;
        }
    return false;
}

template <typename Receive>
ssize_t read_pipe_socket(File& file, Receive receive) {
    std::shared_ptr<Object> context;
    if (file.pipe) {
        std::lock_guard lock(file.pipe->mu);
        context = file.pipe->context;
    }
    if (!context) return receive();
    ssize_t n;
    int error;
    {
        ke::Guard guard;
        n = receive();
        error = errno;
        auto& flow = *context->cell->pipe_context;
        u64 left = n > 0 ? static_cast<u64>(n) : 0;
        while (left && !flow.writes.empty()) {
            auto& write = flow.writes.front();
            if (flow.last != write.token) {
                write.token->in_flight++;
                if (flow.last) ke::unpin(flow.last);
                flow.last = write.token;
            }
            flow.last_level = write.level;
            const u64 take = std::min(left, write.remaining);
            left -= take;
            write.remaining -= take;
            if (!write.remaining) {
                ke::unpin(write.token);
                flow.writes.pop_front();
            }
        }
        // An untracked byte must not inherit a previous writer's identity.
        if (left && flow.last) {
            ke::unpin(flow.last);
            flow.last = nullptr;
        }
    }
    errno = error;
    return n;
}

void rest_of_write(File& f, u64 buf, u32 len, u64& got, bool sync) {
    const u64 pipe = direction_of(f, false);
    // The writer runs: whenever the socket is full there is something to read. The limit is for one that was stopped or killed.
    for (int idle = 0; pipe && got < len && idle < 100;) {
        const bool more = being_written(pipe, sync);  // looked at first: what was written before it ended is there
        const ssize_t n = read_pipe_socket(f, [&] { return ::recv(f.fd, gp<void>(buf + got), len - got, MSG_DONTWAIT); });
        if (n > 0) {
            got += static_cast<u64>(n), idle = 0;
            continue;
        }
        if (n == 0 || !more) return;
        pollfd p{f.fd, POLLIN, 0};
        if (::poll(&p, 1, 1) == 0) ++idle;
    }
}

void record_pipe_read(File& f, u64 bytes) {
    if (!f.pipe || !bytes) return;
    std::lock_guard lk(f.pipe->mu);
    f.pipe->set_client_read(true);
}

bool read_once(File& f, u64 buf, u32 len, NTSTATUS& s, u64& info, bool sync, WaitingRead* waiting = nullptr) {
    std::lock_guard lk(f.mu);
    s = st::SUCCESS;
    if (!f.rest.empty()) {
        info = std::min<size_t>(len, f.rest.size());
        std::memcpy(gp<void>(buf), f.rest.data(), info);
        f.rest.erase(0, info);
        if (!f.rest.empty() && f.read_messages) s = MESSAGE_CUT;
        record_pipe_read(f, info);
        return true;
    }
    if (f.messages) {
        long size = next_message(f.fd);
        if (size == -1) return false;
        if (size == -2) return s = PIPE_IS_BROKEN, true;
        if (static_cast<u64>(size) > len) {
            std::string tail(static_cast<size_t>(size) - len, 0);
            iovec buffers[] = {{gp<void>(buf), len}, {tail.data(), tail.size()}};
            msghdr message{};
            message.msg_iov = buffers;
            message.msg_iovlen = std::size(buffers);
            ssize_t n;
            do n = read_pipe_socket(f, [&] { return ::recvmsg(f.fd, &message, MSG_DONTWAIT); });
            while (n < 0 && errno == EINTR);
            if (n < 0 && errno == EAGAIN) return false;
            if (n <= 0) return s = n < 0 && errno == EFAULT ? st::ACCESS_VIOLATION : PIPE_IS_BROKEN, true;
            info = std::min<u64>(len, n);
            tail.resize(static_cast<size_t>(n) - info);
            f.rest.swap(tail);
            if (f.read_messages && !f.rest.empty()) s = MESSAGE_CUT;
            record_pipe_read(f, info);
            return true;
        }
    } else if (!len) {  // asks whether there is anything
        long size = next_message(f.fd);
        if (size == -2) s = PIPE_IS_BROKEN;
        return size != -1;
    }
    for (;;) {
        ssize_t n = read_pipe_socket(f, [&] {
            return waiting ? waiting->take(f.fd, gp<void>(buf), len) : ::recv(f.fd, gp<void>(buf), len, MSG_DONTWAIT);
        });
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) return false;
        if (n <= 0) s = n < 0 && errno == EFAULT ? st::ACCESS_VIOLATION : PIPE_IS_BROKEN;
        else info = static_cast<u64>(n);
        if (info && info < len && !f.messages) rest_of_write(f, buf, len, info, sync);
        record_pipe_read(f, info);
        return true;
    }
}

std::shared_ptr<Token> pipe_writer(const File& file) {
    if (!file.pipe_client_context) return {};
    auto token = thread_effective_token();
    // A scoped impersonation can pass on its effective identity without
    // widening its own impersonation level.
    if (token->client_token && !token->client_effective_only)
        token = token->client_token;
    std::lock_guard lock(wait_mutex());
    return ke::share(token) ? token : nullptr;
}

bool write_once(File& f, u64 buf, u32 len, u64& sent, NTSTATUS& s, const std::shared_ptr<Token>& writer,
                u8 writer_level) {
    s = st::SUCCESS;
    while (sent < len) {
        ssize_t n;
        int error;
        {
            ke::Guard guard(writer != nullptr);
            n = sent ? ::send(f.fd, gp<void>(buf + sent), len - sent, MSG_DONTWAIT | MSG_NOSIGNAL)
                     : begin_write(f, gp<void>(buf), len);
            error = errno;
            if (n > 0 && writer) {
                auto& writes = f.pipe_client_context->cell->pipe_context->writes;
                if (!writes.empty() && writes.back().token == writer->cell && writes.back().level == writer_level) {
                    writes.back().remaining += static_cast<u64>(n);
                } else {
                    writer->cell->in_flight++;
                    writes.push_back({writer->cell, static_cast<u64>(n), writer_level});
                }
            }
        }
        errno = error;
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) return false;
        if (n < 0) return s = errno == EFAULT ? st::ACCESS_VIOLATION : errno == EMSGSIZE ? 0xC0000206u : PIPE_CLOSING, true;
        sent += static_cast<u64>(n);
        if (f.messages) break;
    }
    return true;
}

class PipeWait {
public:
    explicit PipeWait(Call& call) : c(call) {}
    PipeWait(const PipeWait&) = delete;
    ~PipeWait() {
        if (!signal) return;
        std::lock_guard lock(wait_mutex());
        // The pipe may have become ready just before cancellation. Drain
        // the wake-up even if the operation won the race and succeeded.
        if (signal->cancelled) {
            eventfd_t n;
            while (::eventfd_read(signal->fd, &n) && errno == EINTR) {}
            signal->cancelled = false;
        }
        signal->active = false;
        signal->iosb = 0;
    }

    NTSTATUS wait(int fd, short events, int timeout = -1) {
        if (!signal) {
            if (!c.th) return st::INVALID_PARAMETER;
            std::lock_guard lock(wait_mutex());
            auto& slot = c.th->pipe_signal;
            if (!slot || slot->fd < 0) slot = std::make_shared<PipeSignal>();
            if (slot->fd < 0 || slot->active) return st::INSUFFICIENT_RESOURCES;
            signal = slot.get();
            signal->iosb = c.arg(4);
            signal->active = true;
        }
        pollfd fds[] = {{fd, events, 0}, {signal->fd, POLLIN, 0}};
        int rc;
        do {
            rc = ::poll(fds, 2, timeout);
        } while (rc < 0 && errno == EINTR);
        if (rc < 0) return st::INSUFFICIENT_RESOURCES;
        if (fds[1].revents & POLLIN) {
            constexpr NTSTATUS cancelled = 0xC0000120;
            complete_io(c, c.arg(1), signal->iosb, cancelled, 0);
            return cancelled;
        }
        if ((fds[0].revents | fds[1].revents) & POLLNVAL) return st::INVALID_HANDLE;
        return st::SUCCESS;
    }

private:
    Call& c;
    PipeSignal* signal = nullptr;
};

NTSTATUS finish_now(Call& c, const std::shared_ptr<File>& f, NTSTATUS s, u64 info) {
    if (s >= 0xC0000000) return s;
    return submit_io(c, f, 0, [s, info](NTSTATUS& rs, u64& ri, NTSTATUS) { return rs = s, ri = info, true; });
}

}  // namespace

std::vector<std::pair<std::u16string, u32>> pipe_list() {
    auto& all = pipe_names();
    std::vector<std::pair<std::u16string, u32>> found;
    {
        std::lock_guard lk(all.lock);
        found.reserve(all.names.size());
        for (const auto& [key, entry] : all.names)
            found.emplace_back(win32k::str(entry.text), entry.slots);
    }
    for (auto& [name, n] : found) n = instances(pipe_key(name), n);
    std::erase_if(found, [](const auto& p) { return !p.second; });
    return found;
}

static NTSTATUS connect_named_pipe(u64 key, const std::u16string& name, u32 access, u32 options,
                                   PipeClientSecurity security, std::shared_ptr<File>& out) {
    const std::string base = address_base(key);
    auto& all = pipe_names();
    std::unique_lock lk(all.lock);
    const auto metadata = all.names.find(key);
    const u32 slots = metadata == all.names.end() ? 4 : metadata->second.slots;
    bool any = false;
    for (u32 i = 0; i < slots; ++i) {
        std::string address = base + std::to_string(i);
        for (int type : {SOCK_STREAM, SOCK_SEQPACKET}) {
            int s = ::socket(AF_UNIX, type | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
            if (s < 0) return st::INSUFFICIENT_RESOURCES;
            sockaddr_un a;
            socklen_t n = fill_address(a, address + "+");
            if (::connect(s, reinterpret_cast<sockaddr*>(&a), n) == 0) {
                std::shared_ptr<Object> context;
                if (security.dynamic) {
                    context = create_pipe_context();
                    security.context = reinterpret_cast<u64>(context->cell);
                }
                ssize_t sent;
                do sent = ::send(s, &security, sizeof(security), MSG_DONTWAIT | MSG_NOSIGNAL);
                while (sent < 0 && errno == EINTR);
                if (sent != sizeof(security)) {
                    ::close(s);
                    return PIPE_NOT_AVAILABLE;
                }
                if (context) {
                    context->cell->in_flight++;
                    all.pending_contexts.emplace(security.context, PipeNames::Address(address.begin(), address.end()));
                    if (all.pending_contexts.size() >= all.next_context_prune) {
                        discard_pipe_contexts(all);
                        all.next_context_prune = all.pending_contexts.size() + 64;
                    }
                }
                const Account owner = metadata == all.names.end() ? Account::User : metadata->second.owner;
                lk.unlock();
                fcntl(s, F_SETFL, 0);
                size_buffers(s, type == SOCK_SEQPACKET);
                out = pipe_file(s, name, options, type == SOCK_SEQPACKET);
                out->pipe_client_context = std::move(context);
                out->pipe_owner = owner;
                out->access = access;
                return st::SUCCESS;
            }
            ::close(s);
        }
        if (address_taken(address)) any = true;
    }
    return any ? PIPE_NOT_AVAILABLE : st::OBJECT_NAME_NOT_FOUND;  // all busy: WaitNamedPipe, then again
}

NTSTATUS pipe_open(const std::u16string& name, u32 access, u32 options, u64 attrs, std::shared_ptr<File>& out) {
    if (name.empty()) {  // the file system root, which CreatePipe creates its pipe relative to
        out = make_fd_file(-1, false, Device::Pipe);
        out->pipe_dir = true;
        out->nt_path = kRoot;
        out->options = options;
        return st::SUCCESS;
    }
    PipeClientSecurity security;
    if (const u64 qos = attrs ? gp<ObjectAttributes>(attrs)->SecurityQualityOfService : 0) {
        // SECURITY_QUALITY_OF_SERVICE has no pointer-sized fields.
        if (!AddressSpace::get().readable(qos, 12)) return st::ACCESS_VIOLATION;
        const u32 length = *gp<u32>(qos), level = *gp<u32>(qos + 4);
        if (length != 12 || level > 3) return st::INVALID_PARAMETER;
        security.level = static_cast<u8>(level);
        security.dynamic = *gp<u8>(qos + 8) != 0;
        security.effective_only = *gp<u8>(qos + 9) != 0;
    }
    const auto token = effective_token();
    security.token = token_state(token.get());
    if (token->impersonation) security.level = std::min(security.level, token->level);
    {
        std::lock_guard lk(g_anonymous_mu);
        if (auto it = g_anonymous.find(name); it != g_anonymous.end()) {
            auto inst = it->second.lock();
            g_anonymous.erase(it);
            if (!inst || inst->client_fd < 0) return PIPE_NOT_AVAILABLE;
            {
                std::lock_guard instance_lock(inst->mu);
                inst->client_security = security;
                if (security.dynamic) inst->context = create_pipe_context();
                inst->publish_security();
            }
            out = pipe_file(std::exchange(inst->client_fd, -1), name, options, inst->messages);
            out->pipe_client_context = inst->context;
            out->pipe_owner = inst->owner;
            out->access = access;
            return st::SUCCESS;
        }
    }
    const u64 key = pipe_key(name);
    auto& listeners = win32k::pipe_listeners();
    u32 seen = listeners.seq.load(std::memory_order_acquire);
    NTSTATUS status = connect_named_pipe(key, name, access, options, security, out);
    // Workstation starts on demand. Read the generation before checking the
    // listener so one created during connect or the request cannot be missed.
    static std::atomic<bool> gave_up{false};
    if (status != st::OBJECT_NAME_NOT_FOUND || gave_up.load(std::memory_order_relaxed) ||
        upcase(name) != u"WKSSVC" || !win32k::want_services()) return status;
    StartupSpan start("workstation-pipe", startup_services_enabled());
    win32k::want_workstation();
    const u64 end = win32k::now_ms() + 9000;
    for (u64 now = win32k::now_ms(); now < end; now = win32k::now_ms()) {
        listeners.wait(seen, end - now);
        seen = listeners.seq.load(std::memory_order_acquire);
        status = connect_named_pipe(key, name, access, options, security, out);
        if (status != st::OBJECT_NAME_NOT_FOUND) return status;
    }
    gave_up.store(true, std::memory_order_relaxed);
    return status;
}

// NtCreateNamedPipeFile(FileHandle, DesiredAccess, ObjectAttributes, IoStatusBlock, ShareAccess,
//   CreateDisposition, CreateOptions, NamedPipeType, ReadMode, CompletionMode, MaximumInstances,
//   InboundQuota, OutboundQuota, DefaultTimeout)
NTSYS(NtCreateNamedPipeFile) {
    if (c.th->token && !can_act_as(static_cast<const Token&>(*c.th->token)))
        return st::BAD_IMPERSONATION_LEVEL;
    std::u16string path;
    NTSTATUS s = object_path(c.arg(2), path);
    if (!nt_success(s)) return s;
    std::u16string up = upcase(path);
    std::u16string root = upcase(std::u16string(kRoot));
    std::u16string name;
    if (up.compare(0, root.size(), root) == 0) name = path.substr(root.size());
    else if (up.compare(0, 9, u"\\??\\PIPE\\") == 0) name = path.substr(9);
    else return st::OBJECT_NAME_INVALID;

    bool messages = c.arg32(7) & 1;
    auto inst = std::make_shared<PipeInstance>();
    const u64 attributes = c.arg(2);
    inst->owner = pipe_creator_account(attributes ? gp<ObjectAttributes>(attributes)->SecurityDescriptor : 0);
    inst->messages = messages;
    inst->max_instances = c.arg32(10);
    inst->in_quota = c.arg32(11);
    inst->out_quota = c.arg32(12);
    int fd = -1;
    if (name.empty()) {  // only who has this handle can open the other end
        char buf[48];
        std::snprintf(buf, sizeof buf, "Anonymous.%d.%u", static_cast<int>(getpid()), ++g_serial);
        name = widen(buf);
        int sv[2];
        if (socketpair(AF_UNIX, (messages ? SOCK_SEQPACKET : SOCK_STREAM) | SOCK_CLOEXEC, 0, sv) != 0) return st::INSUFFICIENT_RESOURCES;
        // An address that Linux chooses, by which both ends know the pipe (direction_of).
        const sockaddr_un any{.sun_family = AF_UNIX};
        ::bind(sv[0], reinterpret_cast<const sockaddr*>(&any), sizeof any.sun_family);
        pipe_writes();
        fd = sv[0];
        inst->client_fd = sv[1];
        inst->state = PipeState::Connected;
        std::lock_guard lk(g_anonymous_mu);
        std::erase_if(g_anonymous, [](auto& e) { return e.second.expired(); });
        g_anonymous[name] = inst;
    } else {
        const u64 key = pipe_key(name);
        const std::string base = address_base(key);
        {
            auto& all = pipe_names();
            std::lock_guard lk(all.lock);
            const auto entry = all.names.find(key);
            const bool exists = entry != all.names.end() && instances(key, entry->second.slots);
            bool only = c.arg32(5) == 2;  // FILE_CREATE: the first instance or none
            u32 limit = only ? 1 : std::min(inst->max_instances, kMaxInstances);
            u32 slots = 0;
            for (; slots < limit && inst->marker < 0; ++slots) {
                inst->address = base + std::to_string(slots);
                inst->marker = bound_socket(SOCK_DGRAM, inst->address);
                if (inst->marker < 0 && errno != EADDRINUSE) return st::INSUFFICIENT_RESOURCES;
                // Its maker may have handed that instance on and closed it. It listens all the same.
                if (inst->marker >= 0 && listens(inst->address)) ::close(std::exchange(inst->marker, -1));
            }
            if (inst->marker < 0) return only ? st::ACCESS_DENIED : INSTANCE_NOT_AVAILABLE;
            if (exists) {
                inst->owner = entry->second.owner;
                entry->second.slots = std::max(entry->second.slots, slots);
            } else {
                remember_name(all, key, name, inst->owner, slots);
            }
        }
        // RPC keeps an instance that can neither be read nor written, so that the name stays its own. No client is to get it.
        if (c.arg32(1) & (0xC0000000 | 0x10000000 | 0x02000000 | 0x3)) {
            fd = listener(inst->address, messages);
            StartupSpan ready("workstation-listening", fd >= 0 && up.ends_with(u"\\WKSSVC") && startup_services_enabled());
        } else {
            fd = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
            inst->state = PipeState::Disconnected;
        }
        if (fd < 0) return st::INSUFFICIENT_RESOURCES;
        pipe_writes();  // made here, before anybody needs it under a lock
    }
    auto f = pipe_file(fd, name, c.arg32(6), messages);
    f->read_messages = c.arg32(8) & 1;
    f->no_wait = c.arg32(9) & 1;
    f->pipe = inst;
    f->pipe_owner = inst->owner;
    f->access = c.arg32(1);
    u64 attrs = c.arg(2);
    put_word(c.arg(0), handles().insert(f, c.arg32(1), attrs ? gp<ObjectAttributes>(attrs)->Attributes : 0));
    put_iosb(c.arg(3), st::SUCCESS, 2 /* FILE_CREATED */);
    PN_TRACE("    pipe %s", narrow(name).c_str());
    return st::SUCCESS;
}

NTSTATUS pipe_read(Call& c, const std::shared_ptr<File>& f, u64 buf, u32 len) {
    if (f->pipe)
        if (NTSTATUS s = not_connected(*f)) return s;
    NTSTATUS s = st::SUCCESS;
    u64 info = 0;
    if (f->no_wait) return read_once(*f, buf, len, s, info, true) ? finish_now(c, f, s, info) : PIPE_EMPTY;
    if (f->synchronous()) {
        PipeWait waiter(c);
        while (!read_once(*f, buf, len, s, info, true))
            if (NTSTATUS stop = waiter.wait(f->fd, POLLIN)) return stop;
        return finish_now(c, f, s, info);
    }
    return submit_io(c, f, POLLIN, [w = std::weak_ptr<File>(f), buf, len, waiting = std::make_shared<WaitingRead>(*f)](NTSTATUS& rs, u64& ri, NTSTATUS end) {
        auto file = w.lock();
        if (end || !file) return rs = end ? end : 0xC0000120, true;
        return read_once(*file, buf, len, rs, ri, false, waiting.get());
    });
}

NTSTATUS pipe_write(Call& c, const std::shared_ptr<File>& f, u64 buf, u32 len) {
    if (f->pipe)
        if (NTSTATUS s = not_connected(*f)) return s;
    const auto source = thread_effective_token();
    const u8 level = source->impersonation ? source->level : 3;
    const auto writer = pipe_writer(*f);
    if (f->pipe_client_context && !writer) return st::INSUFFICIENT_RESOURCES;
    if (f->synchronous() || f->no_wait) {
        NTSTATUS s = st::SUCCESS;
        u64 sent = 0;
        const LongWrite here(*f, len);
        PipeWait waiter(c);
        while (!write_once(*f, buf, len, sent, s, writer, level))
            if (NTSTATUS stop = waiter.wait(f->fd, POLLOUT)) return stop;
        return finish_now(c, f, s, sent);
    }
    return submit_io(c, f, POLLOUT, [w = std::weak_ptr<File>(f), buf, len, writer, level, sent = u64{0}, here = std::make_shared<LongWrite>(*f, len)](NTSTATUS& rs, u64& ri, NTSTATUS end) mutable {
        auto file = w.lock();
        bool ok = end || !file ? (rs = end ? end : 0xC0000120, true) : write_once(*file, buf, len, sent, rs, writer, level);
        ri = sent;
        if (ok) here.reset();
        return ok;
    });
}

std::u16string pipe_name(const File& f) {
    const std::u16string_view root = kRoot, all = f.nt_path;
    if (!all.starts_with(root) || all.substr(root.size()).starts_with(u"Anonymous.")) return u"\\";
    return std::u16string(all.substr(root.size() - 1));
}

struct PipeTransfer {
    u32 max_instances, in_quota, out_quota;
};

bool pipe_encode(const File& f, std::string& data, int& channel, u64& context) {
    channel = -1;
    context = 0;
    if (f.pipe_client_context) {
        auto* cell = f.pipe_client_context->cell;
        cell->in_flight++;
        context = reinterpret_cast<u64>(cell);
    }
    data.clear();
    if (!f.sock) return true;
    const char head[] = {'p', static_cast<char>('0' + f.messages), static_cast<char>('0' + f.read_messages),
                         static_cast<char>('0' + static_cast<u8>(f.pipe_owner))};
    std::string server = "-";
    if (f.pipe) {
        auto& pipe = *f.pipe;
        std::lock_guard lk(pipe.mu);
        server = std::string(1, static_cast<char>('0' + static_cast<int>(pipe.state))) + pipe.address;
        if (!pipe.server_context) {
            pipe.server_context = create_pipe_context();
            pipe.set_client_read(pipe.client_data_read);
            pipe.publish_security();
        }
        // Retain the marker for named instances so the name stays reserved
        // across a transfer even when the creating process closes its handle.
        std::vector<int> descriptors{f.fd};
        if (!pipe.address.empty()) descriptors.push_back(pipe.marker);
        int sv[2];
        if (::socketpair(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, sv) != 0) return false;
        const PipeTransfer transfer{pipe.max_instances, pipe.in_quota, pipe.out_quota};
        if (!send_fds(sv[0], &transfer, sizeof transfer, descriptors)) {
            ::close(sv[0]);
            ::close(sv[1]);
            return false;
        }
        if (pipe.state == PipeState::Listening)
            pipe.peers.push_back(sv[0]);
        else
            ::close(sv[0]);
        channel = sv[1];
        auto* cell = pipe.server_context->cell;
        cell->in_flight++;
        context = reinterpret_cast<u64>(cell);
    }
    data = std::string(head, sizeof head) + server + '\n' + narrow(f.nt_path) + '\n' + f.rest;
    return true;
}

bool pipe_decode(File& f, const std::string& s, u64 context) {
    auto flow = receive_pipe_context(context);
    if (s.size() < 3 || s[0] != 'p') return true;  // a descriptor of the host's
    if (s.size() < 5 || s[3] < '0' || s[3] > '0' + static_cast<u8>(Account::NetworkService)) return false;
    f.pipe_owner = static_cast<Account>(s[3] - '0');
    size_t end = s.find('\n', 4);
    const bool server = end != std::string::npos && s[4] != '-';
    if (server) {
        f.pipe = std::make_shared<PipeInstance>();
        auto& pipe = *f.pipe;
        pipe.owner = f.pipe_owner;
        pipe.state = static_cast<PipeState>(s[4] - '0');
        pipe.address = s.substr(5, end - 5);
        pipe.messages = s[1] == '1';
        std::vector<int> fds;
        PipeTransfer transfer{};
        const size_t expected = pipe.address.empty() ? 1 : 2;
        if (recv_fds(f.fd, &transfer, sizeof transfer, fds) != sizeof transfer || fds.size() != expected || !flow) {
            for (int fd : fds) ::close(fd);
            return false;
        }
        if (pipe.state == PipeState::Listening)
            pipe.peers.push_back(f.fd);
        else
            ::close(f.fd);
        f.fd = fds[0];
        if (!pipe.address.empty()) pipe.marker = fds[1];
        pipe.max_instances = transfer.max_instances;
        pipe.in_quota = transfer.in_quota;
        pipe.out_quota = transfer.out_quota;
        pipe.server_context = std::move(flow);
        if (pipe.state == PipeState::Connected) pipe.context = pipe.read_security(pipe.client_security);
    } else {
        f.pipe_client_context = std::move(flow);
    }
    attach_endpoint(f, f.fd);
    f.messages = s[1] == '1';
    f.read_messages = s[2] == '1';
    if (end == std::string::npos) return true;
    const size_t name = end + 1;
    end = s.find('\n', name);
    if (end == std::string::npos) return true;
    f.nt_path = widen(s.substr(name, end - name));
    f.rest = s.substr(end + 1);
    return true;
}

bool pipe_file_info(File* f, u32 cls, u64 buf, u32 len, u32& written, NTSTATUS& s) {
    switch (cls) {
        case 23: {  // FilePipeInformation {ReadMode, CompletionMode}
            written = 8;
            if (len < 8) return s = st::INFO_LENGTH_MISMATCH, true;
            gp<u32>(buf)[0] = f->read_messages;
            gp<u32>(buf)[1] = f->no_wait;
            return s = st::SUCCESS, true;
        }
        case 24: {  // FilePipeLocalInformation
            written = 40;
            if (len < 40) return s = st::INFO_LENGTH_MISMATCH, true;
            int avail = 0;
            PipeState state = PipeState::Connected;
            if (f->pipe) {
                accept_client(*f);
                std::lock_guard lk(f->pipe->mu);
                state = f->pipe->state;
            }
            if (f->fd >= 0 && state == PipeState::Connected) ioctl(f->fd, FIONREAD, &avail);
            auto* p = gp<u32>(buf);
            p[0] = f->messages;                              // NamedPipeType
            p[1] = 2;                                        // NamedPipeConfiguration: full duplex
            p[2] = f->pipe ? f->pipe->max_instances : 1;
            p[3] = 1;                                        // CurrentInstances
            p[4] = f->pipe ? f->pipe->in_quota : 4096;
            p[5] = static_cast<u32>(avail) + static_cast<u32>(f->rest.size());  // ReadDataAvailable
            p[6] = f->pipe ? f->pipe->out_quota : 4096;
            p[7] = 4096;                                     // WriteQuotaAvailable
            p[8] = static_cast<u32>(state);                  // NamedPipeState
            p[9] = f->pipe ? 1 : 0;                          // NamedPipeEnd: 0 client, 1 server
            return s = st::SUCCESS, true;
        }
    }
    return false;
}

namespace {

NTSTATUS peek(File& f, u64 out, u32 out_len, u64& info) {
    // -> {NamedPipeState, ReadDataAvailable, NumberOfMessages, MessageLength, Data[]}
    if (out_len < 16) return st::BUFFER_TOO_SMALL;
    std::lock_guard lk(f.mu);
    std::string data = f.rest;
    u32 room = out_len - 16;
    int avail = 0;
    long message = f.rest.empty() ? 0 : static_cast<long>(f.rest.size());
    if (f.fd >= 0) {
        if (ioctl(f.fd, FIONREAD, &avail) != 0) avail = 0;
        if (f.rest.empty() || (!f.messages && data.size() < room)) {
            long n = f.sock ? next_message(f.fd, f.messages) : avail;
            if (n == -2 && data.empty()) return PIPE_IS_BROKEN;
            if (f.messages && n > 0) message = n;
            if (n > 0 && room > data.size() && f.sock) {
                size_t had = data.size();
                data.resize(room);
                ssize_t got = ::recv(f.fd, data.data() + had, room - had, MSG_PEEK | MSG_DONTWAIT);
                data.resize(had + (got > 0 ? static_cast<size_t>(got) : 0));
            }
        }
    }
    u32 total = static_cast<u32>(avail) + static_cast<u32>(f.rest.size());
    if (f.messages && message > static_cast<long>(total)) total = static_cast<u32>(message);
    u32 copy = std::min<u32>(room, static_cast<u32>(data.size()));
    auto* p = gp<u32>(out);
    p[0] = 3;
    p[1] = total;
    p[2] = f.messages && message ? 1 : 0;
    p[3] = f.messages ? static_cast<u32>(message) : 0;
    std::memcpy(gp<void>(out + 16), data.data(), copy);
    info = 16 + copy;
    u32 whole = f.messages ? static_cast<u32>(message) : total;
    return room && copy < whole ? st::BUFFER_OVERFLOW : st::SUCCESS;
}

// {Timeout, NameLength, TimeoutSpecified, Padding, Name[]}
NTSTATUS wait_for_instance(Call& c, bool synchronous, u64 in, u32 in_len) {
    PipeWait waiter(c);
    if (in_len < 14) return st::INVALID_PARAMETER;
    std::u16string name(gp<char16_t>(in + 14), std::min<u32>(*gp<u32>(in + 8), in_len - 14) / 2);
    int64_t timeout = *gp<u8>(in + 12) ? *gp<int64_t>(in) : -500000;  // else the pipe's own: 50 ms
    auto start = std::chrono::steady_clock::now();
    const u64 key = pipe_key(name);
    const std::string base = address_base(key);
    auto& all = pipe_names();
    for (;;) {
        u32 slots;
        {
            std::lock_guard lk(all.lock);
            const auto entry = all.names.find(key);
            slots = entry == all.names.end() ? 4 : entry->second.slots;
        }
        bool any = false;
        for (u32 i = 0; i < slots; ++i) {
            std::string address = base + std::to_string(i);
            if (!address_taken(address)) continue;
            any = true;
            // Not one with somebody at the door already; there is no asking, so the client tries.
            int s = bound_socket(SOCK_STREAM, address + "+");
            if (s < 0 && errno == EADDRINUSE) return st::SUCCESS;
            if (s >= 0) ::close(s);
        }
        if (!any) return st::OBJECT_NAME_NOT_FOUND;
        auto passed = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count() / 100;
        if (timeout > -0x7FFFFFFFFFFFFFFF && passed >= -timeout) return WAIT_TIMED_OUT;
        if (synchronous) {
            if (NTSTATUS stop = waiter.wait(-1, 0, 5)) return stop;
        } else ::usleep(5000);
    }
}

}  // namespace

constexpr u32 FSCTL_PIPE_DISCONNECT = 0x110004, FSCTL_PIPE_LISTEN = 0x110008,
              FSCTL_PIPE_PEEK = 0x11400C, FSCTL_PIPE_TRANSCEIVE = 0x11C017, FSCTL_PIPE_WAIT = 0x110018,
              FSCTL_PIPE_IMPERSONATE = 0x11001C, FSCTL_PIPE_GET_PIPE_ATTRIBUTE = 0x110028,
              FSCTL_PIPE_GET_CONNECTION_ATTRIBUTE = 0x110030;

NTSTATUS pipe_fsctl(Call& c, const std::shared_ptr<File>& file, u32 code, u64 in, u32 in_len, u64 out, u32 out_len, u64& info,
                    bool& completed) {
    File& f = *file;
    switch (code) {
        case FSCTL_PIPE_PEEK:
            if (f.pipe)
                if (NTSTATUS s = not_connected(f)) return s;
            return peek(f, out, out_len, info);
        case FSCTL_PIPE_LISTEN: {  // ConnectNamedPipe: wait for a client
            if (!f.pipe) return st::INVALID_DEVICE_REQUEST;
            {
                std::lock_guard lk(f.pipe->mu);
                if (f.pipe->state == PipeState::Disconnected) {
                    int s = own_address(*f.pipe, f.nt_path.substr(std::u16string_view(kRoot).size())) ? listener(f.pipe->address, f.messages) : -1;
                    if (s < 0) {
                        PN_INFO("[pipe] %s: cannot listen again, errno %d", narrow(f.nt_path).c_str(), errno);
                        return st::INSUFFICIENT_RESOURCES;
                    }
                    ::dup3(s, f.fd, O_CLOEXEC);
                    ::close(s);
                    f.pipe->state = PipeState::Listening;
                    if (f.no_wait) return st::SUCCESS;  // it can be connected to again; from the next call on it says that nobody has
                } else if (f.pipe->state == PipeState::Connected) {
                    return next_message(f.fd) == -2 ? PIPE_CLOSING : PIPE_CONNECTED;
                }
            }
            if (accept_client(f)) return PIPE_CONNECTED;
            if (f.no_wait) return PIPE_LISTENING;
            completed = true;
            if (f.synchronous()) {
                PipeWait waiter(c);
                while (!accept_client(f))
                    if (NTSTATUS stop = waiter.wait(f.fd, POLLIN)) return stop;
                return finish_now(c, file, st::SUCCESS, 0);
            }
            return submit_io(c, file, POLLIN, [w = std::weak_ptr<File>(file), tid = gettid()](NTSTATUS& rs, u64&, NTSTATUS end) {
                auto p = w.lock();
                if (end || !p) return rs = end ? end : 0xC0000120, true;
                if (!accept_client(*p)) return false;
                // A client that comes just now, while this thread still asks, was there before: ConnectNamedPipe never succeeds
                // at once, and UI Automation takes that for a failure without an error.
                if (gettid() == tid) rs = PIPE_CONNECTED;
                return true;
            });
        }
        case FSCTL_PIPE_DISCONNECT: {
            if (!f.pipe || f.pipe->address.empty()) return st::INVALID_DEVICE_REQUEST;
            std::lock_guard file_lock(f.mu);
            std::lock_guard lk(f.pipe->mu);
            if (f.pipe->state == PipeState::Disconnected) return PIPE_DISCONNECTED;
            int s = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);  // something for the descriptor to be
            if (f.pipe->state == PipeState::Connected) shutdown(f.fd, SHUT_RDWR);
            ::dup3(s, f.fd, O_CLOEXEC);
            ::close(s);
            f.pipe->state = PipeState::Disconnected;
            f.pipe->set_client_read(false);
            f.pipe->context.reset();
            f.pipe->client_security = {};
            f.pipe->publish_security();
            f.rest.clear();
            return st::SUCCESS;
        }
        case FSCTL_PIPE_TRANSCEIVE: {  // a message there, one back
            if (f.pipe)
                if (NTSTATUS s = not_connected(f)) return s;
            const auto source = thread_effective_token();
            const u8 level = source->impersonation ? source->level : 3;
            const auto writer = pipe_writer(f);
            if (f.pipe_client_context && !writer) return st::INSUFFICIENT_RESOURCES;
            u64 sent = 0;
            NTSTATUS s;
            PipeWait waiter(c);
            while (!write_once(f, in, in_len, sent, s, writer, level)) {
                if (f.synchronous()) {
                    if (NTSTATUS stop = waiter.wait(f.fd, POLLOUT)) return stop;
                } else {
                    pollfd p{f.fd, POLLOUT, 0};
                    ::poll(&p, 1, -1);
                }
            }
            if (!nt_success(s)) return s;
            completed = true;
            if (f.synchronous()) {
                while (!read_once(f, out, out_len, s, info, true))
                    if (NTSTATUS stop = waiter.wait(f.fd, POLLIN)) return stop;
                return finish_now(c, file, s, info);
            }
            return submit_io(c, file, POLLIN, [w = std::weak_ptr<File>(file), out, out_len](NTSTATUS& rs, u64& ri, NTSTATUS end) {
                auto p = w.lock();
                if (end || !p) return rs = end ? end : 0xC0000120, true;
                return read_once(*p, out, out_len, rs, ri, false);
            });
        }
        case FSCTL_PIPE_WAIT: return wait_for_instance(c, f.synchronous(), in, in_len);
        case FSCTL_PIPE_IMPERSONATE: {
            if (!f.pipe) return st::INVALID_DEVICE_REQUEST;
            PipeClientSecurity security;
            std::shared_ptr<Object> context;
            {
                std::lock_guard lk(f.pipe->mu);
                ke::Guard guard(f.pipe->server_context != nullptr);
                if (!f.pipe->has_read_client()) return CANNOT_IMPERSONATE;
                context = f.pipe->read_security(security);
            }

            std::shared_ptr<Token> source;
            if (security.dynamic) {
                ke::Guard guard;
                if (!context || !context->cell->pipe_context->last) return CANNOT_IMPERSONATE;
                const auto& flow = *context->cell->pipe_context;
                source = std::static_pointer_cast<Token>(ke::proxy(flow.last));
                security.level = std::min(security.level, flow.last_level);
            }
            if (security.level == 0) return BAD_IMPERSONATION_LEVEL;
            auto t = make_token(source ? token_state(source.get()) : security.token);
            const auto caller = process_token();
            constexpr u64 kSeImpersonatePrivilege = 1ull << 29;
            if (security.level >= 2 && t->account != caller->account && !(caller->enabled & kSeImpersonatePrivilege))
                return st::PRIVILEGE_NOT_HELD;
            if (security.effective_only && !retain_effective_token_rights(*t)) return st::INSUFFICIENT_RESOURCES;
            t->impersonation = true;
            t->level = security.level;
            t->client_token = std::move(source);
            t->client_effective_only = security.effective_only;
            impersonate_as(*c.th, t);
            return st::SUCCESS;
        }
        case FSCTL_PIPE_GET_PIPE_ATTRIBUTE:          // "ServerProcessId", "ServerSessionId"
        case FSCTL_PIPE_GET_CONNECTION_ATTRIBUTE: {  // "ClientProcessId", "ClientSessionId"
            const std::string what(gp<char>(in), strnlen(gp<char>(in), in_len)), whose = code == FSCTL_PIPE_GET_PIPE_ATTRIBUTE ? "Server" : "Client";
            const bool session = what == whose + "SessionId";
            // The pipe exists, but a local client has no remote computer
            // name. Win32 maps the missing attribute to ERROR_PIPE_LOCAL.
            if (!session && what != whose + "ProcessId") return st::NOT_FOUND;
            if (out_len < 4) return st::BUFFER_TOO_SMALL;
            u64 pid = process().pid;
            if ((whose == "Server") != !!f.pipe) {  // the other end's
                ucred who{};
                socklen_t n = sizeof who;
                getsockopt(f.fd, SOL_SOCKET, SO_PEERCRED, &who, &n);
                pid = static_cast<u64>(who.pid) * 8;
            }
            if (session) pid = 1;  // there is one session
            info = std::min<u32>(out_len, 8);
            std::memcpy(gp<void>(out), &pid, info);
            return st::SUCCESS;
        }
    }
    return st::INVALID_DEVICE_REQUEST;
}

}  // namespace pn
