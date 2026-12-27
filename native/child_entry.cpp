#include "windows_root.hpp"
#include "spawn.hpp"

#include <AbilityKit/native_child_process.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

int pocketnt_main(int argc, char** argv, bool worker);
int pntsetup_main(int argc, char** argv);

namespace {
std::string field(const std::string& data, size_t& offset)
{
    if (offset >= data.size()) return {};
    const size_t end = data.find('\n', offset);
    std::string value = data.substr(offset, end == std::string::npos ? end : end - offset);
    offset = end == std::string::npos ? data.size() : end + 1;
    return value;
}

void redirect(const std::string& log)
{
    const int fd = open(log.c_str(), O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) _exit(2);
    close(fd);
}

std::vector<char*> arguments(std::vector<std::string>& strings)
{
    std::vector<char*> args;
    for (std::string& value : strings) args.push_back(value.data());
    args.push_back(nullptr);
    return args;
}

bool directory(const std::string& path)
{
    struct stat st{};
    return !path.empty() && path[0] == '/' && path.find('=') == std::string::npos &&
           lstat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && access(path.c_str(), R_OK | X_OK) == 0;
}

bool trace_enabled(const std::string& home, const char* name, bool default_enabled = false)
{
    const int fd = open((home + '/' + name).c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return errno == ENOENT && default_enabled;
    char value = 0;
    const auto bytes = read(fd, &value, sizeof(value));
    close(fd);
    if (bytes == 0) return default_enabled;
    return bytes == 1 && value == '1';
}
}

extern "C" __attribute__((visibility("default"))) void HondowsSession(NativeChildProcess_Args args)
{
    const std::string params = args.entryParams ? args.entryParams : "";
    size_t at = 0;
    const auto home = field(params, at);
    const auto socket = field(params, at);
    const auto zone = field(params, at);
    const auto download = field(params, at);
    const auto shared = field(params, at);
    const auto dpi = field(params, at);
    const bool opengl = field(params, at) == "1";
    if (home.empty() || socket.empty()) _exit(2);

    const std::string log = home + "/session.log";
    redirect(log);
    const bool graphics = args.fdList.head && pn::set_gpu_launcher(args.fdList.head->fd);
    setenv("POCKETNT_GPU", graphics ? "1" : "0", 1);
    if (graphics && opengl) setenv("HONDOWS_OPENGL_DIR", home.c_str(), 1);
    setenv("POCKETNT_LOG_LIMIT", "2000000", 1);
    if (!zone.empty()) setenv("TZ", zone.c_str(), 1);
    if (!dpi.empty()) setenv("POCKETNT_DPI", dpi.c_str(), 1);
    const bool trace = trace_enabled(home, "trace.verbose");
    if (trace_enabled(home, "trace.latency")) {
        setenv("POCKETNT_LOGTIME", "1", 1);
        setenv("POCKETNT_SLOW", "150", 1);
        setenv("POCKETNT_COUNT", "5", 1);
    }
    if (trace_enabled(home, "trace.explorer"))
        setenv("HONDOWS_EXPLORER_TRACE_DIR", home.c_str(), 1);
    if (trace_enabled(home, "trace.win32k-direct", true))
        setenv("POCKETNT_WIN32K_DIRECT", "1", 1);
    std::vector<std::string> command = {"pocketnt", "--root", windows_root(home), "--log", log,
                                        trace ? "-vv" : "-v", "--session", socket};
    command.insert(command.end(), {"--drive", "D=" + (directory(download) ? download : home + "/exchange") + "=Hondows"});
    if (directory(shared)) command.insert(command.end(), {"--drive", "E=" + shared + "=Shared"});
    else if (!shared.empty()) dprintf(STDERR_FILENO, "无法访问 E: 共享目录。\n");
    auto argv = arguments(command);
    _exit(pocketnt_main(static_cast<int>(command.size()), argv.data(), false));
}

extern "C" __attribute__((visibility("default"))) void HondowsInstall(NativeChildProcess_Args args)
{
    const std::string params = args.entryParams ? args.entryParams : "";
    size_t at = 0;
    const auto home = field(params, at);
    const auto edition = field(params, at);
    if (home.empty() || edition.empty() || !args.fdList.head) _exit(2);

    const int lock = open((home + "/install.lock").c_str(), O_CREAT | O_WRONLY | O_CLOEXEC, 0600);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) != 0) _exit(1);
    redirect(home + "/install.log");
    const int image = args.fdList.head->fd;
    if (dup2(image, STDIN_FILENO) < 0) _exit(2);
    if (image != STDIN_FILENO) close(image);
    const std::string staged = home + "/rootfs.importing";
    std::error_code ec;
    std::filesystem::remove_all(staged, ec);
    if (ec) {
        dprintf(STDERR_FILENO, "清理上次未完成的导入失败。\n");
        _exit(1);
    }
    std::vector<std::string> command = {"pntsetup", "install", "-", edition, staged};
    auto argv = arguments(command);
    const int status = pntsetup_main(static_cast<int>(command.size()), argv.data());
    fflush(stdout);
    if (status == 0) {
        if (!std::filesystem::is_regular_file(staged + "/Windows/System32/ntdll.dll", ec)) {
            dprintf(STDERR_FILENO, "镜像缺少 Windows/System32/ntdll.dll。\n");
        } else if (activate_windows_root(home, staged)) {
            dprintf(STDOUT_FILENO, "Windows 镜像已启用。\n");
            _exit(0);
        } else {
            dprintf(STDERR_FILENO, "启用 Windows 镜像失败。\n");
        }
    }
    std::filesystem::remove_all(staged, ec);
    _exit(1);
}
