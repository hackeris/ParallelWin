#include "display.hpp"
#include "graphics_launcher.hpp"
#include "windows_root.hpp"

#include <AbilityKit/native_child_process.h>
#include <IPCKit/ipc_cparcel.h>
#include <IPCKit/ipc_cremote_object.h>
#include <fcntl.h>
#include <napi/native_api.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <string>
#include <string_view>
#include <thread>

namespace {
std::atomic<int32_t> session_pid{0};
std::atomic<int32_t> install_pid{0};
// A capability result belongs to this app process, so an OS or app update
// always tests its own drivers. A stalled child must not hold the session open.
constexpr int32_t kUnprobed = -2, kProbing = -1;
std::atomic<int32_t> graphics_support{kUnprobed};
std::atomic<int> probe_output{-1};
napi_deferred clipboard_pending = nullptr;
std::chrono::steady_clock::time_point clipboard_deadline;
napi_env frame_env = nullptr;
napi_ref frame_callback = nullptr;

void child_exited(int32_t pid, int32_t)
{
    int32_t match = pid;
    session_pid.compare_exchange_strong(match, 0);
    match = pid;
    install_pid.compare_exchange_strong(match, 0);
}

bool running(std::atomic<int32_t>& slot)
{
    int32_t pid = slot.load();
    if (pid <= 0) return false;
    if (kill(pid, 0) == 0 || errno != ESRCH) return true;
    slot.compare_exchange_strong(pid, 0);
    return false;
}

napi_value string_value(napi_env env, const std::string& value)
{
    napi_value result = nullptr;
    napi_create_string_utf8(env, value.data(), value.size(), &result);
    return result;
}

std::string text_value(napi_env env, napi_value value, bool multiline = false, size_t max_bytes = 4096)
{
    size_t length = 0;
    if (napi_get_value_string_utf8(env, value, nullptr, 0, &length) != napi_ok || length > max_bytes) return {};
    std::string result(length + 1, '\0');
    if (napi_get_value_string_utf8(env, value, result.data(), result.size(), &length) != napi_ok) return {};
    result.resize(length);
    if (result.find('\0') != std::string::npos || (!multiline && result.find_first_of("\r\n") != std::string::npos)) return {};
    return result;
}

std::string start_child(const char* entry, std::string params, int fd, std::atomic<int32_t>& slot)
{
    static std::atomic_bool callback_registered{false};
    if (!callback_registered) {
        const auto result = OH_Ability_RegisterNativeChildProcessExitCallback(child_exited);
        if (result != NCP_NO_ERROR)
            return "注册子进程退出回调失败，错误码 " + std::to_string(result);
        callback_registered = true;
    }
    char input_key[] = "input";
    NativeChildProcess_Fd input{input_key, fd, nullptr};
    NativeChildProcess_Args args{params.data(), {fd >= 0 ? &input : nullptr}};
    NativeChildProcess_Options options{NCP_ISOLATION_MODE_NORMAL, 0};
    int32_t pid = -1;
    const auto rc = OH_Ability_StartNativeChildProcess(entry, args, options, &pid);
    if (rc != NCP_NO_ERROR || pid <= 0)
        return "启动原生子进程失败，错误码 " + std::to_string(rc);
    slot.store(pid);
    return {};
}

napi_value install(napi_env env, napi_callback_info info)
{
    size_t argc = 5;
    napi_value argv[5]{};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    int32_t fd = -1;
    if (argc < 3 || napi_get_value_int32(env, argv[0], &fd) != napi_ok || fd < 0)
        return string_value(env, "镜像文件未打开");
    const auto home = text_value(env, argv[1]);
    auto edition = text_value(env, argv[2]);
    if (home.empty() || edition.find_first_not_of("0123456789") != std::string::npos)
        return string_value(env, "请输入 Windows 镜像中的 ARM64 版本索引");
    if (running(install_pid) || running(session_pid)) return string_value(env, "已有任务正在运行");
    if (edition.empty()) edition = "auto";
    bool add_x86 = false;
    bool reinstall = false;
    if (argc > 3) napi_get_value_bool(env, argv[3], &add_x86);
    if (argc > 4) napi_get_value_bool(env, argv[4], &reinstall);
    return string_value(env, start_child("libhondows_child.so:HondowsInstall",
                                        home + '\n' + edition + '\n' + (add_x86 ? '1' : '0') + '\n' +
                                            (reinstall ? '1' : '0'), fd, install_pid));
}

napi_value inspect_image(napi_env env, napi_callback_info info)
{
    size_t argc = 2;
    napi_value args[2]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    int32_t fd = -1;
    if (argc != 2 || napi_get_value_int32(env, args[0], &fd) != napi_ok || fd < 0)
        return string_value(env, "无法打开安装镜像");
    const auto home = text_value(env, args[1]);
    if (home.empty() || running(install_pid) || running(session_pid))
        return string_value(env, "暂时无法读取安装镜像");
    return string_value(env, start_child("libhondows_child.so:HondowsInspectImage", home, fd, install_pid));
}

napi_value start(napi_env env, napi_callback_info info)
{
    size_t argc = 7;
    napi_value argv[7]{};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    const auto home = argc > 0 ? text_value(env, argv[0]) : "";
    const auto zone = argc > 1 ? text_value(env, argv[1]) : "";
    const auto download = argc > 2 ? text_value(env, argv[2]) : "";
    const auto shared = argc > 3 ? text_value(env, argv[3]) : "";
    int32_t dpi = 96;
    if (argc > 4) napi_get_value_int32(env, argv[4], &dpi);
    bool opengl = false;
    if (argc > 5) napi_get_value_bool(env, argv[5], &opengl);
    if (home.empty()) return string_value(env, "应用目录不可用");
    if (running(session_pid)) return string_value(env, "");
    if (running(install_pid)) return string_value(env, "已有任务正在运行");
    const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto socket = "hondows." + std::to_string(getpid()) + "." + std::to_string(tick);
    int graphics[2]{-1, -1};
    // Resolved in GuestComponents.ets before the session starts.
    enum class GraphicsMode : int32_t { Off, On, Compatible };
    int32_t graphics_mode = 0;
    if (argc > 6) napi_get_value_int32(env, argv[6], &graphics_mode);
    const auto graphics_setting = static_cast<GraphicsMode>(graphics_mode);
    if ((graphics_setting == GraphicsMode::On || graphics_setting == GraphicsMode::Compatible) &&
        socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, graphics) != 0) {
        return string_value(env, "无法建立图形加速通道");
    }
    const auto error = start_child("libhondows_child.so:HondowsSession",
                                   home + '\n' + socket + '\n' + zone + '\n' + download + '\n' + shared + '\n' +
                                       std::to_string(std::clamp(dpi, 96, 480)) + '\n' + (opengl ? '1' : '0'),
                                   graphics[1], session_pid);
    if (graphics[1] >= 0) {
        close(graphics[1]);
        if (error.empty()) std::thread(serve_graphics_launcher, graphics[0], graphics_setting == GraphicsMode::Compatible).detach();
        else close(graphics[0]);
    }
    if (error.empty()) display::begin(socket, home, graphics_setting == GraphicsMode::On);
    return string_value(env, error);
}

void finish_clipboard(napi_env env, int state)
{
    if (!clipboard_pending) return;
    auto result = display::take_clipboard_reply();
    if (result.empty() && state == 2 && std::chrono::steady_clock::now() < clipboard_deadline) return;
    napi_resolve_deferred(env, clipboard_pending, string_value(env, result.empty() ? "unavailable" : result));
    clipboard_pending = nullptr;
}

napi_value stop(napi_env env, napi_callback_info)
{
    const int32_t pid = session_pid.load();
    if (pid > 0) OH_Ability_KillChildProcess(pid);
    display::end();
    finish_clipboard(env, 0);
    return nullptr;
}

napi_value poll(napi_env env, napi_callback_info)
{
    int state = 0;
    if (running(install_pid)) state = 3;
    else if (running(session_pid)) state = display::poll_session();
    else display::end();
    finish_clipboard(env, state);
    napi_value result = nullptr;
    napi_create_int32(env, state, &result);
    return result;
}

napi_value desktop_ready(napi_env env, napi_callback_info)
{
    napi_value ready = nullptr;
    napi_get_boolean(env, display::desktop_ready(), &ready);
    return ready;
}

napi_value present_frame(napi_env env, napi_callback_info)
{
    napi_value pending = nullptr;
    napi_get_boolean(env, display::present_frame(), &pending);
    return pending;
}

void clear_frame_callback()
{
    if (frame_callback) napi_delete_reference(frame_env, frame_callback);
    frame_callback = nullptr;
}

void frame_available()
{
    if (!frame_callback) return;
    napi_handle_scope scope = nullptr;
    if (napi_open_handle_scope(frame_env, &scope) != napi_ok) return;
    napi_value callback = nullptr, receiver = nullptr;
    if (napi_get_reference_value(frame_env, frame_callback, &callback) == napi_ok &&
        napi_get_undefined(frame_env, &receiver) == napi_ok)
        napi_call_function(frame_env, receiver, callback, 0, nullptr, nullptr);
    napi_close_handle_scope(frame_env, scope);
}

napi_value on_frame_available(napi_env env, napi_callback_info info)
{
    if (frame_env != env) return nullptr;
    size_t argc = 1;
    napi_value arg = nullptr;
    napi_get_cb_info(env, info, &argc, &arg, nullptr, nullptr);
    clear_frame_callback();
    napi_valuetype type = napi_undefined;
    if (argc && napi_typeof(env, arg, &type) == napi_ok && type == napi_function)
        napi_create_reference(env, arg, 1, &frame_callback);
    return nullptr;
}

std::string single_text(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value arg = nullptr;
    napi_get_cb_info(env, info, &argc, &arg, nullptr, nullptr);
    return argc ? text_value(env, arg) : "";
}

napi_value surface(napi_env env, napi_callback_info info)
{
    display::surface(single_text(env, info));
    return nullptr;
}

napi_value desktop_visible(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value arg = nullptr;
    bool visible = false;
    napi_get_cb_info(env, info, &argc, &arg, nullptr, nullptr);
    if (argc && napi_get_value_bool(env, arg, &visible) == napi_ok) display::set_visible(visible);
    return nullptr;
}

napi_value resize_desktop(napi_env env, napi_callback_info info)
{
    size_t argc = 2;
    napi_value args[2]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    int32_t width = 0, height = 0;
    if (argc == 2 && napi_get_value_int32(env, args[0], &width) == napi_ok &&
        napi_get_value_int32(env, args[1], &height) == napi_ok) display::resize(width, height);
    return nullptr;
}

napi_value root(napi_env env, napi_callback_info info)
{
    const auto home = single_text(env, info);
    return string_value(env, home.empty() ? "" : windows_root(home));
}

void finish_probe(int result, OHIPCRemoteProxy* remote)
{
    const int fd = probe_output.exchange(-1);
    int32_t support = SoftwareOnly;
    if (remote && result == NCP_NO_ERROR) {
        auto* request = OH_IPCParcel_Create();
        auto* reply = OH_IPCParcel_Create();
        if (!request || !reply || OH_IPCParcel_WriteFileDescriptor(request, fd) != 0) {
            result = -1;
        } else {
            result = OH_IPCRemoteProxy_SendRequest(remote, RunProbe, request, reply, nullptr);
            if (result == 0) result = OH_IPCParcel_ReadInt32(reply, &support);
        }
        if (reply) OH_IPCParcel_Destroy(reply);
        if (request) {
            const OH_IPC_MessageOption option{OH_IPC_REQUEST_MODE_ASYNC, 0, nullptr};
            OH_IPCRemoteProxy_SendRequest(remote, CloseProbe, request, nullptr, &option);
            OH_IPCParcel_Destroy(request);
        }
    }
    if (remote) OH_IPCRemoteProxy_Destroy(remote);
    if (result != 0) dprintf(fd, "Vulkan probe IPC: %d\n", result);
    close(fd);
    if (result != 0 || (support != Direct3D && support != Direct3DAndZink)) support = SoftwareOnly;
    // A late IPC response must not undo the timeout for a subsequent session.
    int32_t pending = kProbing;
    graphics_support.compare_exchange_strong(pending, support);
}

void graphics_started(int result, OHIPCRemoteProxy* remote)
{
    std::thread(finish_probe, result, remote).detach();
}

napi_value probe_graphics(napi_env env, napi_callback_info info)
{
    static const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    int32_t expected = kUnprobed;
    if (graphics_support.compare_exchange_strong(expected, kProbing)) {
        const auto home = single_text(env, info);
        const int fd = home.empty() ? -1 : open((home + "/graphics.log").c_str(),
                                               O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd < 0) {
            graphics_support = SoftwareOnly;
        } else {
            probe_output = fd;
            const int result = OH_Ability_CreateNativeChildProcess("libhondows_child.so", graphics_started);
            if (result != NCP_NO_ERROR) finish_probe(result, nullptr);
        }
    }
    if (std::chrono::steady_clock::now() >= deadline) {
        int32_t pending = kProbing;
        graphics_support.compare_exchange_strong(pending, SoftwareOnly);
    }
    napi_value result = nullptr;
    napi_create_int32(env, graphics_support.load(), &result);
    return result;
}

napi_value launch(napi_env env, napi_callback_info info)
{
    size_t argc = 2;
    napi_value args[2]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    const auto program = argc ? text_value(env, args[0]) : "";
    const auto argument = argc > 1 ? text_value(env, args[1]) : "";
    bool sent = false;
    if (!program.empty() && program.front() != '-' && program.find('\t') == std::string::npos &&
        argument.find('\t') == std::string::npos) {
        std::string line = "r";
        if (program.size() > 3 && program[1] == ':' && (program[2] == '\\' || program[2] == '/')) {
            const auto last_separator = program.find_last_of("\\/");
            line += "\t--cwd\t" + program.substr(0, last_separator + 1);
        }
        line += '\t' + program;
        if (!argument.empty()) line += '\t' + argument;
        sent = display::send_line(line);
    }
    napi_value result = nullptr;
    napi_get_boolean(env, sent, &result);
    return result;
}

napi_value set_power_state(napi_env env, napi_callback_info info)
{
    size_t argc = 1;
    napi_value arg = nullptr;
    napi_get_cb_info(env, info, &argc, &arg, nullptr, nullptr);
    uint32_t state = 0;
    const bool sent = argc == 1 && napi_get_value_uint32(env, arg, &state) == napi_ok &&
                      state < 0x8000 && (state & 255) <= 100 && display::send_line("B " + std::to_string(state));
    napi_value result = nullptr;
    napi_get_boolean(env, sent, &result);
    return result;
}

napi_value pointer(napi_env env, napi_callback_info info)
{
    size_t argc = 3;
    napi_value args[3]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    int32_t x = 0, y = 0;
    int32_t buttons = 0;
    if (argc == 3 && napi_get_value_int32(env, args[0], &x) == napi_ok &&
        napi_get_value_int32(env, args[1], &y) == napi_ok && napi_get_value_int32(env, args[2], &buttons) == napi_ok)
        display::pointer(std::clamp(x, 0, 10000), std::clamp(y, 0, 10000), buttons & 31);
    return nullptr;
}

napi_value type_text(napi_env env, napi_callback_info info)
{
    const auto value = single_text(env, info);
    if (!value.empty()) display::send_line("t " + value);
    return nullptr;
}

napi_value text_focus(napi_env env, napi_callback_info)
{
    return string_value(env, display::text_focus());
}

napi_value ime_edit(napi_env env, napi_callback_info info)
{
    size_t argc = 3;
    napi_value args[3]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc != 3) return nullptr;
    const auto focus = text_value(env, args[0]);
    const auto action = text_value(env, args[1]);
    if (focus.empty() || !display::text_focus().starts_with(focus + ' ') || action.size() != 1 ||
        std::string_view("tbde").find(action.front()) == std::string_view::npos) return nullptr;
    std::string line = "J " + focus + ' ' + action + ' ';
    for (const char ch : text_value(env, args[2], action == "t")) {
        if (ch == '\\') line += "\\\\";
        else if (ch == '\n') line += "\\n";
        else if (ch != '\r') line += ch;
    }
    display::send_line(line);
    return nullptr;
}

napi_value clipboard_revision(napi_env env, napi_callback_info)
{
    napi_value result = nullptr;
    napi_create_uint32(env, display::clipboard_revision(), &result);
    return result;
}

napi_value request_clipboard(napi_env env, napi_callback_info info)
{
    napi_deferred deferred = nullptr;
    napi_value promise = nullptr;
    if (napi_create_promise(env, &deferred, &promise) != napi_ok) return nullptr;
    size_t argc = 2;
    napi_value args[2]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    uint32_t revision = 0;
    std::string error;
    if (clipboard_pending) {
        error = "busy";
    } else if (argc) {
        size_t length = 0;
        if (argc == 2 && napi_get_value_uint32(env, args[1], &revision) != napi_ok) {
            error = "unavailable";
        } else if (napi_get_value_string_utf8(env, args[0], nullptr, 0, &length) != napi_ok || !length) {
            error = "no-text";
        } else if (length > display::kClipboardPayloadLimit) {
            error = "too-large";
        } else {
            const auto text = text_value(env, args[0], true, display::kClipboardPayloadLimit);
            error = text.empty() ? "no-text" : display::request_clipboard(&text, argc == 2 ? std::optional(revision) : std::nullopt);
        }
    } else {
        error = display::request_clipboard(nullptr);
    }
    if (error.empty()) {
        clipboard_pending = deferred;
        clipboard_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    } else {
        napi_resolve_deferred(env, deferred, string_value(env, error));
    }
    return promise;
}

napi_value key(napi_env env, napi_callback_info info)
{
    size_t argc = 2;
    napi_value args[2]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    int32_t vk = 0;
    if (argc && napi_get_value_int32(env, args[0], &vk) == napi_ok && vk > 0 && vk <= 255) {
        const auto prefix = "k " + std::to_string(vk);
        bool down = false;
        if (argc == 2 && napi_get_value_bool(env, args[1], &down) == napi_ok) {
            display::send_line(prefix + (down ? " 1" : " 0"));
        } else if (display::send_line(prefix + " 1")) {
            display::send_line(prefix + " 0");
        }
    }
    return nullptr;
}

napi_value gamepad(napi_env env, napi_callback_info info)
{
    // PocketNT accepts a complete XInput report, or just the slot on removal.
    napi_value args[9]{};
    size_t argc = 9;
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    int32_t fields[8]{};
    bool valid = argc == 1 || argc == 8;
    for (size_t i = 0; valid && i < argc; ++i) {
        valid = napi_get_value_int32(env, args[i], &fields[i]) == napi_ok;
    }
    bool sent = false;
    if (valid && fields[0] >= 0 && fields[0] < 4) {
        std::string line = "j " + std::to_string(fields[0]);
        if (argc == 8) {
            line += ' ' + std::to_string(fields[1] & 0xF7FF);
            for (int i = 2; i < 4; ++i) line += ' ' + std::to_string(std::clamp(fields[i], 0, 255));
            for (int i = 4; i < 8; ++i) line += ' ' + std::to_string(std::clamp(fields[i], -32768, 32767));
        }
        sent = display::send_line(line);
    }
    napi_value result = nullptr;
    napi_get_boolean(env, sent, &result);
    return result;
}

napi_value wheel(napi_env env, napi_callback_info info)
{
    size_t argc = 2;
    napi_value args[2]{};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    int32_t vertical = 0, horizontal = 0;
    if (argc == 2 && napi_get_value_int32(env, args[0], &vertical) == napi_ok &&
        napi_get_value_int32(env, args[1], &horizontal) == napi_ok) {
        if (vertical) display::send_line("w " + std::to_string(std::clamp(vertical, -1200, 1200)));
        if (horizontal) display::send_line("h " + std::to_string(std::clamp(horizontal, -1200, 1200)));
    }
    return nullptr;
}

napi_value setup_exports(napi_env env, napi_value exports)
{
    if (!frame_env && napi_add_env_cleanup_hook(env, [](void*) {
        display::set_visible(false);
        display::surface({});
        display::end();
        display::set_event_loop(nullptr, nullptr);
        clear_frame_callback();
        frame_env = nullptr;
    }, nullptr) == napi_ok) {
        frame_env = env;
        uv_loop_s* loop = nullptr;
        napi_get_uv_event_loop(env, &loop);
        display::set_event_loop(loop, frame_available);
    }
    const napi_property_descriptor methods[] = {
        {"install", nullptr, install, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"inspectImage", nullptr, inspect_image, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"root", nullptr, root, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"probeGraphics", nullptr, probe_graphics, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"start", nullptr, start, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"stop", nullptr, stop, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"poll", nullptr, poll, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"desktopReady", nullptr, desktop_ready, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setPowerState", nullptr, set_power_state, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"presentFrame", nullptr, present_frame, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"onFrameAvailable", nullptr, on_frame_available, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setSurface", nullptr, surface, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setDesktopVisible", nullptr, desktop_visible, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"resizeDesktop", nullptr, resize_desktop, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"launch", nullptr, launch, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"pointer", nullptr, pointer, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"text", nullptr, type_text, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"textFocus", nullptr, text_focus, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"imeEdit", nullptr, ime_edit, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"requestClipboard", nullptr, request_clipboard, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"clipboardRevision", nullptr, clipboard_revision, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"key", nullptr, key, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"gamepad", nullptr, gamepad, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"wheel", nullptr, wheel, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    napi_define_properties(env, exports, sizeof(methods) / sizeof(methods[0]), methods);
    return exports;
}

napi_module module{1, 0, nullptr, setup_exports, "hondows", nullptr, {}};
}

extern "C" __attribute__((constructor)) void hondows_register()
{
    napi_module_register(&module);
}
