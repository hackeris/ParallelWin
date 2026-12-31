// Link against the kernel's ShmLock implementation with --wrap=open. Only the
// test executable hides /proc/<tid>/stat, as the HarmonyOS app sandbox does.
#include "win32k/session.hpp"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdarg>
#include <fcntl.h>
#include <cstdlib>
#include <cstring>
#include <new>
#include <thread>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

namespace pn {
void logf(const char*, ...) {}
const char* syscall_name(u32) { return "test"; }
}  // namespace pn

extern "C" int __real_open(const char*, int, ...);
extern "C" int __wrap_open(const char* path, int flags, ...)
{
    if (!std::strncmp(path, "/proc/", 6) && std::strstr(path + 6, "/stat")) {
        errno = ENOENT;
        return -1;
    }
    if (flags & O_CREAT) {
        va_list args;
        va_start(args, flags);
        auto mode = va_arg(args, mode_t);
        va_end(args);
        return __real_open(path, flags, mode);
    }
    return __real_open(path, flags);
}

namespace {
struct State {
    pn::win32k::ShmLock lock;
    std::atomic<bool> ready{false}, releasing{false}, acquired{false};
};

void hold(State& s, bool abandon)
{
    s.lock.lock();
    s.lock.lock();
    s.ready.store(true);
    if (abandon) return;
    // Let the contender wait through two 200 ms timeouts before we release.
    while (!(s.lock.word.load() & 0x80000000u)) {
        if (s.acquired.load()) return;
        usleep(1000);
    }
    usleep(470000);
    if (!s.lock.mine()) return;
    s.lock.unlock();
    if (!s.lock.mine()) return;
    s.releasing.store(true);
    s.lock.unlock();
}

bool probe(bool worker, bool abandon)
{
    auto* mem = mmap(nullptr, sizeof(State), PROT_READ | PROT_WRITE, MAP_ANONYMOUS | MAP_SHARED, -1, 0);
    if (mem == MAP_FAILED) return false;
    auto& s = *new (mem) State;
    pid_t child = fork();
    if (child < 0) {
        munmap(mem, sizeof(State));
        return false;
    }
    if (!child) {
        alarm(5);
        if (worker) {
            std::thread t([&] { hold(s, abandon); });
            t.join();
            // Keep the process alive while its departed worker is recovered.
            if (abandon) while (!s.acquired.load()) usleep(1000);
        } else {
            hold(s, abandon);
        }
        _exit(0);
    }
    int status = 0;
    bool reaped = false;
    while (!s.ready.load()) usleep(1000);
    if (abandon && !worker) reaped = waitpid(child, &status, 0) == child;
    s.lock.lock();
    const bool owned = s.lock.mine() && s.lock.depth == 1;
    const bool ok = (abandon || s.releasing.load()) && owned;
    s.acquired.store(true);
    if (owned) s.lock.unlock();
    if (!reaped) reaped = waitpid(child, &status, 0) == child;
    const bool pass = ok && reaped && WIFEXITED(status) && !WEXITSTATUS(status);
    std::printf("%s %s %s\n", worker ? "worker" : "leader", abandon ? "exited" : "live", pass ? "OK" : "FAIL");
    munmap(mem, sizeof(State));
    return pass;
}
}  // namespace

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    alarm(15);
    // Catch a missing --wrap=open even on a host with unrestricted procfs.
    if (open("/proc/self/stat", O_RDONLY) >= 0 || errno != ENOENT) return 2;
    bool pass = true;
    for (bool abandon : {false, true})
        for (bool worker : {false, true}) pass &= probe(worker, abandon);
    return pass ? 0 : 1;
}
