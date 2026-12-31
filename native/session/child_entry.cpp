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
#include <stdexcept>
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

void move_missing_components(const std::filesystem::path& from, const std::filesystem::path& to)
{
    namespace fs = std::filesystem;
    const auto source = fs::symlink_status(from);
    const auto target = fs::symlink_status(to);
    if (fs::is_regular_file(source) && fs::is_regular_file(target)) return;
    if ((!fs::is_regular_file(source) && !fs::is_directory(source)) ||
        (fs::exists(target) && !(fs::is_directory(source) && fs::is_directory(target))))
        throw std::runtime_error("unexpected file type while adding WOW64 components");
    if (!fs::exists(target)) {
        fs::rename(from, to);
        return;
    }
    std::vector<fs::path> children;
    for (const auto& entry : fs::directory_iterator(from)) children.push_back(entry.path());
    for (const auto& child : children) move_missing_components(child, to / child.filename());
}

bool activate_x86(const std::string& staged, const std::string& root)
{
    namespace fs = std::filesystem;
    constexpr char loader[] = "Windows/SysWOW64/ntdll.dll";
    const fs::path source(staged), target(root);
    try {
        fs::rename(source / loader, source / "ntdll.dll");
        for (const char* top : {"Windows", "Program Files (x86)"})
            if (fs::exists(source / top)) move_missing_components(source / top, target / top);
        // The runtime uses the loader to detect WOW64. Publish it once all
        // other files have been installed so a retry can finish a partial merge.
        fs::rename(source / "ntdll.dll", target / loader);
        return true;
    } catch (const std::exception& error) {
        dprintf(STDERR_FILENO, "无法安装 32 位组件：%s\n", error.what());
        return false;
    }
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
    if (trace_enabled(home, "trace.nt-direct", true))
        setenv("POCKETNT_NT_DIRECT", "1", 1);
    if (trace_enabled(home, "trace.native-direct", true))
        setenv("POCKETNT_NATIVE_DIRECT", "1", 1);
    if (!trace_enabled(home, "trace.dir-batch", true))
        setenv("POCKETNT_READDIR_COMPAT", "1", 1);
    if (!trace_enabled(home, "trace.anonymous-image-reads", true))
        setenv("POCKETNT_COMPAT_IMAGE_READS", "1", 1);
    if (trace_enabled(home, "trace.message-wakeups"))
        setenv("POCKETNT_WAKE_ALL_MESSAGE_WAITS", "1", 1);
    if (trace_enabled(home, "trace.breakpoint-traps"))
        setenv("POCKETNT_BREAKPOINT_SYSCALL_TRAP", "1", 1);
    if (trace_enabled(home, "trace.shared-images"))
        setenv("POCKETNT_SHARED_IMAGES", "1", 1);
    if (trace_enabled(home, "trace.image-templates", true)) {
        setenv("POCKETNT_INHERITED_IMAGES", "1", 1);
        if (trace_enabled(home, "trace.image-template-sync", true))
            setenv("POCKETNT_SYNC_IMAGE_TEMPLATES", "1", 1);
        if (trace_enabled(home, "trace.inplace-image-templates", true))
            setenv("POCKETNT_INPLACE_IMAGE_TEMPLATES", "1", 1);
    }
    if (trace_enabled(home, "trace.startup")) {
        setenv("POCKETNT_EXPLORER_STARTUP", "1", 1);
        setenv("POCKETNT_LOGTIME", "1", 1);
        if (trace_enabled(home, "trace.startup-services"))
            setenv("POCKETNT_EXPLORER_STARTUP_SERVICES", "1", 1);
    }
    std::vector<std::string> command = {"pocketnt", "--root", windows_root(home), "--log", log,
                                        trace ? "-vv" : "-v", "--session", socket};
    command.insert(command.end(), {"--drive", "D=" + (directory(download) ? download : home + "/exchange") + "=下载"});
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
    const bool add_x86 = field(params, at) == "1";
    const bool reinstall = field(params, at) == "1";
    if (home.empty() || edition.empty() || !args.fdList.head) _exit(2);

    const int lock = open((home + "/install.lock").c_str(), O_CREAT | O_WRONLY | O_CLOEXEC, 0600);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) != 0) _exit(1);
    redirect(home + "/install.log");
    const int image = args.fdList.head->fd;
    if (dup2(image, STDIN_FILENO) < 0) _exit(2);
    if (image != STDIN_FILENO) close(image);
    const auto root = windows_root(home);
    const std::string staged = home + (add_x86 ? "/x86.importing" : "/rootfs.importing");
    std::error_code ec;
    std::filesystem::remove_all(staged, ec);
    if (ec) {
        dprintf(STDERR_FILENO, "清理上次未完成的导入失败。\n");
        _exit(1);
    }
    if (add_x86 && (!std::filesystem::is_regular_file(root + "/Windows/System32/xtajit.dll", ec) ||
                    std::filesystem::exists(root + "/Windows/SysWOW64/ntdll.dll", ec))) {
        dprintf(STDERR_FILENO, "当前 Windows 缺少 x86 转译器，或已安装 32 位组件。\n");
        _exit(1);
    }
    std::vector<std::string> command = {"pntsetup", add_x86 ? "add" : "install", "-", edition, staged};
    if (add_x86) command.insert(command.end(), {"x86", root});
    else command.insert(command.end(), {"--edge", "--record-edition"});
    auto argv = arguments(command);
    const int status = pntsetup_main(static_cast<int>(command.size()), argv.data());
    fflush(stdout);
    if (status == 0 && add_x86) {
        const bool activated = activate_x86(staged, root);
        std::filesystem::remove_all(staged, ec);
        _exit(activated ? 0 : 1);
    }
    if (status == 0) {
        if (!std::filesystem::is_regular_file(staged + "/Windows/System32/ntdll.dll", ec)) {
            dprintf(STDERR_FILENO, "镜像缺少 Windows/System32/ntdll.dll。\n");
        } else {
            const auto activation = activate_windows_root(home, staged, reinstall);
            if (activation != WindowsActivation::Failed) {
                dprintf(STDOUT_FILENO, "Windows 镜像已启用。\n");
                if (activation == WindowsActivation::CleanupPending)
                    dprintf(STDERR_FILENO, "原 C 盘清理未完成。\n");
                _exit(0);
            }
            dprintf(STDERR_FILENO, "启用 Windows 镜像失败。\n");
        }
    }
    std::filesystem::remove_all(staged, ec);
    _exit(1);
}

extern "C" __attribute__((visibility("default"))) void HondowsInspectImage(NativeChildProcess_Args args)
{
    const std::string home = args.entryParams ? args.entryParams : "";
    if (home.empty() || !args.fdList.head) _exit(2);
    redirect(home + "/image-editions.log");
    const int image = args.fdList.head->fd;
    if (dup2(image, STDIN_FILENO) < 0) _exit(2);
    if (image != STDIN_FILENO) close(image);
    std::vector<std::string> command = {"pntsetup", "list", "-"};
    auto argv = arguments(command);
    const int status = pntsetup_main(static_cast<int>(command.size()), argv.data());
    fflush(stdout);
    _exit(status);
}
