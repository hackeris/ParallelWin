#include <AbilityKit/native_child_process.h>
#include <fcntl.h>
#include <unistd.h>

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
}

extern "C" __attribute__((visibility("default"))) void HondowsSession(NativeChildProcess_Args args)
{
    const std::string params = args.entryParams ? args.entryParams : "";
    size_t at = 0;
    const auto home = field(params, at);
    const auto socket = field(params, at);
    const auto zone = field(params, at);
    if (home.empty() || socket.empty()) _exit(2);

    const std::string log = home + "/session.log";
    redirect(log);
    setenv("POCKETNT_GPU", "0", 1);
    setenv("POCKETNT_SHARED_IMAGES", "0", 1);
    setenv("POCKETNT_LOG_LIMIT", "2000000", 1);
    if (!zone.empty()) setenv("TZ", zone.c_str(), 1);
    const bool trace = access((home + "/trace").c_str(), F_OK) == 0;
    std::vector<std::string> command = {"pocketnt", "--root", home + "/rootfs", "--log", log,
                                        trace ? "-vv" : "-v", "--session", socket};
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

    redirect(home + "/install.log");
    const int image = args.fdList.head->fd;
    if (dup2(image, STDIN_FILENO) < 0) _exit(2);
    if (image != STDIN_FILENO) close(image);
    const std::string staged = home + "/rootfs.importing";
    const std::string root = home + "/rootfs";
    std::error_code ec;
    if (std::filesystem::exists(root, ec)) {
        dprintf(STDERR_FILENO, "已有 Windows 根目录。\n");
        _exit(1);
    }
    std::filesystem::remove_all(staged, ec);
    if (ec) {
        dprintf(STDERR_FILENO, "清理上次未完成的导入失败。\n");
        _exit(1);
    }
    std::vector<std::string> command = {"pntsetup", "install", "-", edition, staged};
    auto argv = arguments(command);
    const int status = pntsetup_main(static_cast<int>(command.size()), argv.data());
    fflush(stdout);
    if (status != 0 || !std::filesystem::is_regular_file(staged + "/Windows/System32/ntdll.dll", ec)) _exit(1);
    if (rename(staged.c_str(), root.c_str()) != 0) {
        dprintf(STDERR_FILENO, "发布 Windows 根目录失败。\n");
        _exit(1);
    }
    _exit(0);
}
