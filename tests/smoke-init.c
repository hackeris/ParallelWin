#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static const char log_path[] = "/session.log";

static void stop(pid_t process)
{
    if (process > 0) {
        kill(process, SIGKILL);
        waitpid(process, NULL, 0);
    }
}

static pid_t start(int session)
{
    pid_t pid = fork();
    if (pid != 0) return pid;
    if (session)
        execl("/pocketnt", "pocketnt", "--root", "/guest", "-vv",
              "--log", log_path, "--session", "hondows.smoke", NULL);
    else
        execl("/pocketnt", "pocketnt", "--root", "/guest", "-vv", "smoke.exe", NULL);
    _exit(127);
}

static int has_frame(int connection)
{
    for (int attempt = 0; attempt < 8; attempt++) {
        char data[4096];
        union {
            struct cmsghdr align;
            char buf[CMSG_SPACE(sizeof(int))];
        } control;
        struct iovec io = {data, sizeof(data)};
        struct msghdr msg = {0};
        msg.msg_iov = &io;
        msg.msg_iovlen = 1;
        msg.msg_control = control.buf;
        msg.msg_controllen = sizeof(control.buf);
        if (recvmsg(connection, &msg, 0) <= 0) return 0;
        struct cmsghdr *cms = CMSG_FIRSTHDR(&msg);
        if (!cms || cms->cmsg_level != SOL_SOCKET || cms->cmsg_type != SCM_RIGHTS) continue;
        int fd;
        memcpy(&fd, CMSG_DATA(cms), sizeof(fd));
        uint32_t header[4];
        const ssize_t size = pread(fd, header, sizeof(header), 0);
        close(fd);
        return size == sizeof(header) && header[0] == 0x46544E50 &&
            header[1] == 1280 && header[2] == 800 && header[3] == 5120;
    }
    return 0;
}

static int launch_from_display(void)
{
    const char name[] = "hondows.smoke";
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    memcpy(addr.sun_path + 1, name, sizeof(name) - 1);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return 0;
    struct timeval timeout = { .tv_sec = 2 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    const socklen_t length = offsetof(struct sockaddr_un, sun_path) + sizeof(name);
    for (int i = 0; i < 80; i++) {
        if (connect(fd, (struct sockaddr *)&addr, length) == 0) {
            const char hello[] = "z 1280 800\n";
            const char run[] = "r\tsmoke.exe\n";
            const int success = write(fd, hello, sizeof(hello) - 1) == sizeof(hello) - 1 &&
                has_frame(fd) && write(fd, run, sizeof(run) - 1) == sizeof(run) - 1;
            close(fd);
            return success;
        }
        if (errno != ECONNREFUSED) break;
        usleep(100000);
    }
    close(fd);
    return 0;
}

static int worker_exited(void)
{
    for (int i = 0; i < 80; i++) {
        char log[32768];
        const int fd = open(log_path, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            const ssize_t size = read(fd, log, sizeof(log) - 1);
            close(fd);
            if (size >= 0) {
                log[size] = 0;
                if (strstr(log, "NtTerminateProcess(ffffffffffffffff, 2a,") &&
                    strstr(log, "[process] exit status 0x2a")) {
                    printf("%s", log);
                    return 1;
                }
            }
        }
        usleep(100000);
    }
    return 0;
}

int main(void)
{
    mount("proc", "/proc", "proc", 0, NULL);
    mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
    const int console = open("/dev/console", O_RDWR);
    if (console >= 0) {
        for (int fd = 0; fd < 3; fd++) dup2(console, fd);
        if (console >= 3) close(console);
    }
    pid_t direct = start(0);
    int status = 0;
    if (direct > 0 && waitpid(direct, &status, 0) == direct && WIFEXITED(status) &&
        WEXITSTATUS(status) == 42) {
        puts("ARM64 PE entry and NT system call passed");
        const pid_t session = start(1);
        if (session > 0 && launch_from_display() && worker_exited())
            puts("HONDOWS SMOKE PASSED");
        else
            puts("display memory handoff or fork-only NT worker failed");
        stop(session);
    } else {
        printf("PE exit status was %d\n", status);
    }
    fflush(stdout);
    reboot(RB_POWER_OFF);
    return 1;
}
