# 验收指南

覆盖安装与全新安装分别验证。覆盖安装检查已有 Windows、共享目录授权和文件能否保留。全新安装使用可清理数据的测试设备或测试环境。

## 构建机冒烟测试

准备 `qemu-system-aarch64`、`cpio` 和支持 QEMU `virt` 的 4 KiB 页 ARM64 Linux 内核。测试会生成自用 PE 夹具，校验独立入口、NT 返回值、会话帧缓冲区握手，以及 `fork` 子进程能否加入使用非默认地址的共享会话。 [Debian ARM64 netboot 内核](https://deb.debian.org/debian/dists/trixie/main/installer-arm64/current/images/netboot/debian-installer/arm64/linux)

```bash
scripts/build-native.sh
source scripts/environment.sh
python3 tests/smoke.py --kernel "${ARM64_KERNEL:?}"
```

有自备的英文 ARM64 Windows 精简根目录时，可在同一命令加上 `--windows-root "$WINDOWS_ROOT"`，用原版 `winver.exe` 验证窗口协议。可用 PocketNT 的 `scripts/make_rootfs.py --small --lang en-US` 从自己的安装介质生成。

## ARM64 子进程入口

在 Linux 构建机上运行 [child-stubs-host](../tests/child-stubs-host.cpp)。测试使用移植后的地址空间实现，在子进程恢复前检查分段写入的 NT 服务入口，不执行客体指令。

```bash
scripts/prepare-pocketnt.sh
kernel=out/pocketnt-source/kernel/src
mkdir -p out/probes
c++ -std=c++20 -O2 -D__OHOS__ -ffunction-sections -fdata-sections -Wl,--gc-sections -pthread -I"$kernel" \
  tests/child-stubs-host.cpp "$kernel/vm.cpp" "$kernel/oldlinux.cpp" -o out/probes/child-stubs-host
out/probes/child-stubs-host
```

预期输出 `CHILD_STUBS_OK`。跨页分段、乱序和重叠写入应与单次完整写入一致。缺字节、内容被覆盖、页面不可执行或已释放时应跳过该入口，并保留保护页标志。

## 跨进程会话锁

在 Linux 构建机上运行 [session-lock-host](../tests/session-lock-host.cpp)。测试链接内核的共享锁实现，仅在测试进程里让打开线程状态文件的操作返回 `ENOENT`，模拟鸿蒙沙箱中看不到其他进程的情况。

```bash
scripts/prepare-pocketnt.sh
kernel=out/pocketnt-source/kernel/src
mkdir -p out/probes
c++ -std=c++20 -O2 -D__OHOS__ -ffunction-sections -fdata-sections -Wl,--gc-sections -Wl,--wrap=open -pthread -I"$kernel" \
  tests/session-lock-host.cpp "$kernel/win32k/session.cpp" -o out/probes/session-lock-host
out/probes/session-lock-host
```

主线程和工作线程各有存活、退出两个用例，四项均应输出 `OK`。持锁线程存活时，等待方跨过两次超时仍须等到递归锁完全释放。持锁线程退出后，等待方应能接管锁，即使该线程所在的进程还在运行。

## 真机回归

用[签名 Release HAP](build.md#调试签名-release-hap)执行下列用例。记录设备型号、系统版本、应用构建、Windows 镜像和应用架构，以便复现问题。

| 范围 | 操作与预期 |
| --- | --- |
| Windows 安装 | 从文件选择器导入 ARM64 ISO，枚举镜像版本、安装并打开桌面。复测 WIM、ESD 版本枚举。应用内下载测试暂停和继续、完整性校验和安装后清理 |
| 系统服务配置 | 若原镜像含 `Windows\IdentityCRL`，核对导入后的目录与镜像一致。用 `sc qtriggerinfo wlidsvc` 核对 RPC 触发器，再用 `sc start wlidsvc` 和 `sc query wlidsvc` 确认服务能启动。按需服务在没有客户端请求时可以停止 |
| 系统语言 | 用简体中文镜像检查开始菜单、资源管理器和 `winver.exe`，在编辑器里确认拼音选词、保存和 UTF-8 读回 |
| 重装 | 在可丢弃的系统中确认安装失败后原 C 盘仍可启动，安装成功后原 C 盘被清除，D 盘和已授权的 E 盘内容保留 |
| 全屏与输入 | 检查分辨率与触点位置，用同一个手势按钮切换直接触控和触控板。覆盖长按右键、拖动、横向与纵向滚动和实体键鼠 |
| 悬浮工具 | 拖动工具栏和软键盘，确认没有点击穿透。切换触控板、点击桌面、开关软键盘、按键和取消关机后，工具栏都应保持展开。展开时验证 Shift、Ctrl+A、Win+R 和修饰键自动松开，隐藏软键盘后验证鸿蒙输入法。右箭头只收起工具栏，确认关机后回到首页 |
| 剪贴板 | 在鸿蒙和 Windows 之间双向复制粘贴中文文本，验证读取授权及拒绝后 Windows 自身的粘贴 |
| 共享盘与资源管理器 | 打开回收站和「此电脑」，检查盘符、容量及首次和重复导航。用 D、E 盘打开、编辑、保存文档，从鸿蒙读回，重启后检查 E 盘授权 |
| 应用架构 | ARM64、x64、x86 分别启动测试程序，检查事件和消息等待、线程、子进程及退出状态。有条件时补测 x86 安装器和 WOW64 补装 |
| 图形 | 开启加速后验证 D3D11 和随包 OpenGL 的绘制、像素读回、窗口上屏与尺寸变化，分别记录 GPU 和路径。见[图形验证](graphics.md) |

如果只需预检微软镜像的版本、架构和默认语言，使用原生 ARM64 环境中的 `pntsetup list "$WINDOWS_IMAGE"`。

## 客体探针

以下例子使用 `PATH` 中的 Zig，从项目根目录执行。探针放入共享盘，在 Windows 中运行。从应用的会话日志和探针输出读取结果。

```bash
scripts/prepare-pocketnt.sh
mkdir -p out/probes
zig c++ -target aarch64-windows-gnu -O2 -Wl,--subsystem,windows \
  tests/message-wait.cpp -o out/probes/MessageWait.exe -luser32
zig c++ -target x86_64-windows-gnu -O2 tests/x64-probe.cpp -o out/probes/X64.exe
zig c++ -target x86_64-windows-gnu -O2 tests/x64-reservation.cpp -o out/probes/X64Reservation.exe
for arch in x86 x86_64; do
  zig c++ -target "$arch"-windows-gnu -O2 tests/translated-unaligned.cpp -o "out/probes/Unaligned-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 -s -fno-exceptions -fno-rtti \
    tests/translated-order.cpp -o "out/probes/Order-$arch.exe"
done
zig c++ -target x86-windows-gnu -O2 tests/x86-probe.cpp -o out/probes/X86.exe -luser32
for arch in aarch64 x86_64 x86; do
  zig c++ -target "$arch"-windows-gnu -O2 tests/user32-init.cpp -o "out/probes/User32Init-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 -D_WIN32_WINNT=0x0a00 \
    tests/desktop-api.cpp -luser32 -limm32 -o "out/probes/DesktopApi-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 \
    tests/gdi-mapping.cpp -lgdi32 -luser32 -o "out/probes/GdiMapping-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 \
    tests/d3dkmt-device-state.cpp -lgdi32 -o "out/probes/D3dKmtDeviceState-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 -municode \
    tests/pipe-inherit.cpp -o "out/probes/PipeInherit-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 \
    tests/thread-init.cpp -o "out/probes/ThreadInit-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 -DTHREAD_INIT_DLL -shared \
    tests/thread-init.cpp -o "out/probes/ThreadInit-$arch.dll"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 -municode \
    tests/session-processes.cpp -o "out/probes/SessionProcesses-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 \
    tests/process-info.cpp -o "out/probes/ProcessInfo-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 \
    tests/known-folders.cpp -lshell32 -lole32 -luuid -o "out/probes/KnownFolders-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 \
    tests/local-pipe.cpp -lnetapi32 -o "out/probes/LocalPipe-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 -D_WIN32_WINNT=0x0a00 \
    tests/sync-cancel.cpp -lws2_32 -o "out/probes/SyncCancel-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 -D_WIN32_WINNT=0x0a00 \
    tests/power-notifications.cpp -lpowrprof -luser32 -o "out/probes/PowerNotifications-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 -municode \
    tests/registry-replay.cpp -ladvapi32 -o "out/probes/RegistryReplay-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 -D_WIN32_WINNT=0x0a00 \
    out/pocketnt-source/tests/guest/src/regwatch.cpp -ladvapi32 -o "out/probes/RegWatch-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 -D_WIN32_WINNT=0x0a00 \
    tests/registry-notification.cpp -ladvapi32 -o "out/probes/RegistryNotification-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 -D_WIN32_WINNT=0x0a00 \
    tests/service-profiles.cpp -ladvapi32 -o "out/probes/ServiceProfiles-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 -D_WIN32_WINNT=0x0a00 -municode \
    tests/service-environment.cpp -ladvapi32 -luserenv -o "out/probes/ServiceEnvironment-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 -D_WIN32_WINNT=0x0a00 \
    tests/token-privileges.cpp -ladvapi32 -o "out/probes/TokenPrivileges-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 -D_WIN32_WINNT=0x0a00 \
    tests/bits-logon.cpp -lole32 -o "out/probes/BitsLogon-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 \
    tests/rpc-service.cpp -lole32 -ladvapi32 -o "out/probes/RpcService-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 \
    out/pocketnt-source/tests/guest/src/unanswered.cpp -lrpcrt4 -luser32 -o "out/probes/RpcCancel-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 \
    tests/alpc-listener.cpp -lntdll -o "out/probes/AlpcListener-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 -D_WIN32_WINNT=0x0a00 \
    out/pocketnt-source/tests/guest/src/clientgone.cpp -lrpcrt4 -luser32 -lntdll -o "out/probes/ClientGone-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 \
    tests/mutant-lifetime.cpp -o "out/probes/MutantLifetime-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 \
    tests/cim-process.cpp -ladvapi32 -o "out/probes/CimProcess-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 \
    tests/process-identity.cpp -ladvapi32 -o "out/probes/ProcessIdentity-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 \
    tests/process-startup.cpp -o "out/probes/ProcessStartup-$arch.exe"
done
for arch in aarch64 x86_64; do
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 \
    tests/processor-features.cpp -o "out/probes/ProcessorFeatures-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 \
    tests/thread-teb.cpp -o "out/probes/ThreadTeb-$arch.exe"
done
```

[ThreadTeb](../tests/thread-teb.cpp) 对当前线程和同进程的工作线程分别进行普通读取和原子读取。对齐的 1、2、4、8 字节读取应与线程自己取得的值一致，原子读取必须拒绝越界、未对齐、长度错误和权限不足的请求。成功时输出 `ATOMIC_TEB_OK`。此项针对 64 位程序。部分 Windows 11 镜像的 WOW64 在转交内核前就会拒绝 32 位程序的原子查询。

在 ARM64 和 x64 上运行 [ProcessorFeatures](../tests/processor-features.cpp)，确认返回位图与共享页前 64 项一致、保留字段未被覆盖，并显示 `PROCESSOR_FEATURES_OK`。32 位 WoW64 可能在进入内核前就拒绝此信息类。

将三个架构的 [ProcessIdentity](../tests/process-identity.cpp) 放在同一目录，分别运行。父子进程通过共享内存核对进程序列号，并检查进程号、创建时间、会话信息和可变长度字段的边界。成功时显示 `PROCESS_IDENTITY_OK`。部分 WoW64 版本会在进入内核前拒绝第 92 号查询，x86 此时只验证第 64 号查询并显示 `PROCESS_TELEMETRY_OK class92 unavailable`。在 ARM64 和 x64 版本上分别加 `--x86-child` 运行，核对 64 位父进程查到的序列号与 x86 子进程回传的值，确认输出 `X86_CHILD_IDENTITY_OK`。

分别运行三个架构的 [ProcessStartup](../tests/process-startup.cpp)。子进程恢复前后应读到相同的 Unicode 启动标题和窗口标志。首次恢复前，挂起时间应随等待增加。子进程退出后，保留句柄再查，退出时间和累计时间应保持不变。成功时输出 `PROCESS_STARTUP_OK`。

在三个架构上运行 [SyncCancel](../tests/sync-cancel.cpp)，确认输出 `SYNCHRONOUS_CANCEL_OK`。它用自己的工作线程测试 [CancelSynchronousIo](https://learn.microsoft.com/windows/win32/api/ioapiset/nf-ioapiset-cancelsynchronousio)，覆盖管道读写、连接、等待实例、请求应答、目录变更和本机回环套接字。取消后，同一线程应能继续读取数据，异步请求应正常完成。

并发测试让 4 个线程分别读取自己的管道，每轮只取消其中一个线程的读取。其余 3 个线程应保持等待，直到收到本轮的数据。32 轮后应输出 `concurrent cancels=32 reads=96`。再用 VS Code 打开本地文件并关闭最后一个窗口，核对主进程和子进程都已退出。

在构建机上执行 `source scripts/environment.sh` 和 `node tests/desktop-power.mjs`。测试使用模拟的鸿蒙事件，覆盖充放电、无电池、熄屏、省电、待机和连接恢复。空闲时应停止查询电源状态，结束会话后旧订阅应失效。

在 Windows 中分别运行三个架构的 [PowerNotifications](../tests/power-notifications.cpp)。[电源回调](https://learn.microsoft.com/windows/win32/api/powersetting/nf-powersetting-powersettingregisternotification)应在注册后收到当前值。探针还让窗口延迟处理 `WM_POWERBROADCAST`，检查它收到的电源来源和电量是否与回调、系统查询一致。电池在位状态也应与设备相符。成功时输出 `POWER_NOTIFICATIONS_OK`。加上 `--watch` 可等待一次真实变化，例如电量下降或插拔电源。十分钟内没有变化时，探针会报告未观测到更新。

在 Windows 冷启动后运行 [RpcService](../tests/rpc-service.cpp)。它只连接本地任务计划服务，不读取或创建任务。服务起初停止时应显示 `before=1 loaded=1 after=4`，表示加载 DLL 不会提前启动服务。再次连接应显示 `before=4 loaded=4 after=4`。分别在三个架构上检查 `SCHEDULER_CONNECTION_OK`，并与 Office 服务探针交替运行，确认系统事件代理启动后仍能按需启动服务。

使用 [BitsLogon](../tests/bits-logon.cpp) 检查 Windows 用户管理器是否已经收到交互登录通知。探针用后台智能传输服务（BITS）[创建暂停的任务](https://learn.microsoft.com/windows/win32/api/bits/nf-bits-ibackgroundcopymanager-createjob)，向其中添加一个回环地址，确认传输字节数为零后取消任务。它不会启动下载。若取消失败，按输出的任务 ID 清理本次测试的任务。

在桌面启动后和至少 6 分钟后各运行一轮，三个架构均应输出 `BITS_SUSPENDED_JOB_OK`。用 `sc qtriggerinfo UserManager` 检查镜像自带的 [RPC 接口触发器](https://learn.microsoft.com/windows/win32/api/winsvc/ns-winsvc-service_trigger)，测试期间不要手动启动服务。

用 `sc queryex UserManager` 记录两轮的服务进程号。若进程号变化，核对会话日志中原进程的退出状态、`RPC trigger for UserManager` 和新进程的启动顺序。服务可能因登录流程不完整而异常退出。此时应分别记录进程稳定性和服务恢复后第一笔任务的结果。

分别运行三个架构的 `RpcCancel`，检查测试进程在本机 RPC 的同步、异步和回调过程中退出时，另一端是否及时收到错误。将标准输出的六行结果与 `out/pocketnt-source/tests/guest/unanswered.expected` 比较。只看退出码会漏掉未返回的调用。

在三个架构上运行 [AlpcListener](../tests/alpc-listener.cpp)，确认输出 `ALPC_LISTENER_OK`。它验证连接被接受、被拒绝，以及服务端读走请求后断开或关闭监听端口的情况。同步和异步客户端都应在超时前得到响应。完成通知已发出但请求随后撤回时，`withdrawn` 和 `final` 应恢复到初始计数，空队列读取应返回 `STATUS_PORT_DISCONNECTED`。另运行 `ClientGone`，将七行输出与 `out/pocketnt-source/tests/guest/clientgone.expected` 对照，核对连接回收时机和消息序号。

在同一目录放置三个架构的 [ProcessInfo](../tests/process-info.cpp)，从该目录分别运行 ARM64 和 x64 版本。两者都会创建暂停的 x86 子进程，核对自身与子进程的扩展基本信息、保护类型和 WoW64 状态。子进程恢复执行并正常退出后应显示 `PROCESS_INFO_OK`。

在全新导入和保留旧 C 盘升级两种环境中，分别运行三个架构的 [KnownFolders](../tests/known-folders.cpp)。探针通过 `SHGetKnownFolderPath` 查询公共文档、用户启动目录等 13 个位置，查询时不创建目录。所有目录存在时显示 `KNOWN_FOLDERS_OK`。

在三个架构上运行 [LocalPipe](../tests/local-pipe.cpp)。本机管道两端的进程号应正确，查询远程计算机名时应得到 `ERROR_PIPE_LOCAL`（229）。在完整桌面中加 `--workstation` 复测，确认 Windows 工作站服务能响应本机查询，输出 `local workstation status=0` 和 `LOCAL_PIPE_OK`。

运行三个架构的 [DesktopApi](../tests/desktop-api.cpp)。当前触屏和触控板手势在宿主转换为鼠标输入，Windows 应能成功枚举并返回零个数字化仪，自动旋转查询应报告 `AR_NOSENSOR`。探针还检查通知注册、窗口销毁、线程和进程的 IME 禁用请求，以及窗口额外数据中两字节写入的边界。成功输出 `DESKTOP_API_OK`。

分别运行三个架构的 [D3dKmtDeviceState](../tests/d3dkmt-device-state.cpp)，确认输出 `D3DKMT_DEVICE_STATE_OK`。探针在每个适配器上自建两个逻辑设备。一个被显式标记出错后，已创建的上下文和新建上下文请求都应返回 `STATUS_DEVICE_REMOVED`，另一个设备仍能工作。检查通用错误和驱动错误两条路径，避免误报整个桌面发生重置。

在同一桌面上运行三个架构的 [GdiMapping](../tests/gdi-mapping.cpp)。它从当前分辨率和显示尺寸计算预期映射，测试公制、英制、缇、等比和非等比坐标，以及世界变换、原点和正反向换算。裁剪复制和重叠复制均应显示 `missed=0`，最终输出 `GDI_MAPPING_OK`。同时回归上游 `points`、`mirrored`、`textscale` 和下文的 DirectWrite 测试。

分别运行三个架构的 [RegistryReplay](../tests/registry-replay.cpp)，加上 `--stdout` 可直接在终端查看结果。子进程先验证同一键的连续写入和删除，再验证原键改名、同名新键重建后两者的值各自正确，成功时输出 `REGISTRY_REPLAY PASS`。测开销时在同一 C 盘、相近的日志记录数下重复启动相同探针，比较 `trace.startup` 输出中 `registry-journal` 的耗时中位数。

在三个架构上依次运行 `RegWatch`，将输出和 `out/pocketnt-source/tests/guest/regwatch.expected` 对照。末行 `[exit 0]` 表示退出码。探针会在当前用户下创建临时键，遇到同名键时退出并保留原数据。检查跨进程写入、子树筛选、重新订阅、同步等待和关闭通知。

再运行 [RegistryNotification](../tests/registry-notification.cpp)，确认输出 `KEY_NOTIFICATION_OK`。它验证 `KEY_NOTIFY` 权限、订阅线程退出、重复句柄和直接等待键句柄，并检查写入 64 KiB 值后重新订阅收到的状态块和相邻内存。

在三个架构上运行 [ServiceProfiles](../tests/service-profiles.cpp)，确认输出 `SERVICE_PROFILES_OK`。它核对 LocalService 和 NetworkService 的配置目录、AppData 和类注册表根键，再依次写入临时键，检查经另一账户、LocalSystem 和 `.DEFAULT` 路径都读不到该值。旧版共享树里的记录没有写入账户信息，升级时保留在 `.DEFAULT`，不复制到独立配置中。

在测试 Windows 内依次运行三个架构的 [ServiceEnvironment](../tests/service-environment.cpp)。探针通过服务管理器为自身注册按需启动的临时服务，分别在 LocalService 和 NetworkService 下核对账户、配置目录、环境变量和当前用户注册表。服务还创建一条使用默认描述符的命名管道。服务端、交互用户持有的客户端和继承客户端句柄的子进程都应读到创建账户，输出 `client-owner=1 inherited-owner=1`。每个账户分别测试默认配置和[只保留一项权限](https://learn.microsoft.com/windows/win32/api/winsvc/ns-winsvc-service_required_privileges_infow)的配置。`minimal=1` 时令牌应只含 `SeChangeNotifyPrivilege`。四次启动都应输出 `failures=0`、`cleanup=0`，最后输出 `SERVICE_ENVIRONMENT_OK`。

[TokenPrivileges](../tests/token-privileges.cpp) 只在当前进程令牌的副本上测试[移除权限](https://learn.microsoft.com/windows/win32/api/securitybaseapi/nf-securitybaseapi-adjusttokenprivileges)和[创建受限令牌](https://learn.microsoft.com/windows/win32/api/securitybaseapi/nf-securitybaseapi-createrestrictedtoken)。重复复制后已移除的权限应保持缺失，原令牌应保持不变。三个架构都应输出 `TOKEN_REMOVALS_OK`。

分别在三个架构上运行 [SessionProcesses](../tests/session-processes.cpp) 和 [CimProcess](../tests/cim-process.cpp)。前者检查父子进程通过 Toolhelp 枚举彼此的线程、读取创建时间，验证持锁线程及子进程退出时的互斥量废弃通知，并确认退出的线程和进程从快照中消失，成功时输出 `SESSION_PROCESSES_OK`。后者通过 WMI 的 `Win32_Process` 按当前进程号查询，确认返回的唯一一行具有正确的进程号和程序名，成功时输出 `CIM_OK`。

在允许 [Windows 按内存拆分服务](https://learn.microsoft.com/en-us/windows/application-management/svchost-service-refactoring) 的设备上，运行 `CimProcess-aarch64.exe --watch-services`。测试按需启动用户管理服务，在 315 秒内每秒核对 WMI 和用户配置文件服务的进程号。两项服务应一直在原进程中运行，首尾两次查询都应显示 `CIM_OK`。平行窗直接启动桌面，用户管理服务可能因等待完整登录流程而退出。测试允许该服务退出，其他两项服务中断或重启都会导致测试失败。

[MutantLifetime](../tests/mutant-lifetime.cpp) 测试无名互斥量。持锁线程退出后，等待方应收到一次 `WAIT_ABANDONED`，再次取得同一个锁时应返回 `WAIT_OBJECT_0`。探针分别检查单个对象等待、多选一等待和等待全部对象，成功时输出 `MUTANT_LIFETIME_OK`。

运行 [PipeInherit](../tests/pipe-inherit.cpp) 时，父进程会在子进程继承管道后关闭原句柄。检查 `listening`、`connected` 和 `disconnected` 三行均为 `status=0`。子进程应能保留原实例的配额、创建第二个实例，并在重连后通过两个实例分别收发消息。子进程退出后父进程应能重新独占该名称。另一个用例先创建七个同名实例并关闭前六个，检查剩余实例仍可等待并连接，输出 `PIPE_SURVIVING_INSTANCE status=0`。

依次运行三个 [User32Init](../tests/user32-init.cpp) 探针。普通进程应能动态加载 USER32 和 OLE32，初始化 COM，在新线程创建并销毁隐藏窗口，收到窗口回调后输出 `USER32_INIT_OK`。受保护进程的启动还需要用系统服务单独验证，分别检查 DLL 初始化、服务状态和实际客户端调用。

将每个 [ThreadInit](../tests/thread-init.cpp) 探针和同名 DLL 放在同一目录。运行探针，确认DLL 对普通线程各收到一次 `DLL_THREAD_ATTACH` 和 `DLL_THREAD_DETACH` 通知，指定 `SKIP_THREAD_ATTACH` 时两项均为零。ARM64 另测 `SKIP_LOADER_INIT`。三种架构都应输出 `THREAD_INIT_OK`。

在 39 位地址空间的设备上运行 [X64Reservation](../tests/x64-reservation.cpp)。它加载 DLL 后连续两次预留并释放 256 GiB 虚拟地址，每次仅提交首、中、尾三页，检查各页的读写和相邻保留区的状态。成功时输出 `X64_RESERVATION_OK`。这覆盖了使用 snmalloc 等分配器的 x64 程序在启动时需要的大块连续地址空间。

在 Windows 命令行运行 x86 和 x64 版[非对齐访问探针](../tests/translated-unaligned.cpp)。分别检查 4 字节和 8 字节读写，覆盖对齐、块内非对齐、跨 16 字节边界、跨页和重新对齐。每组运行两轮，所有行应显示 `result=ok`，退出码为 0。同一设备上比较第二轮的单次读写耗时（纳秒），第一轮可能包含翻译和异常处理开销。

分别运行 `Order-x86.exe` 和 `Order-x86_64.exe`。两个线程在同一读写位置交替处理对齐、非对齐和跨页数据，独立核对传递的值和原子计数。两次都应输出 `ORDER OK`、`turns=32768` 和 `first_error=0`。

`MessageWait.exe` 结果写到 C 盘的 `MessageWaitProbe.txt`，覆盖零超时、线程消息、事件唤醒和自动重置事件消费。x64 探针检查线程创建和正常退出。x86 探针检查架构信息、窗口回调及启动另一个 x86 进程，父进程退出码为 0，内部测试子进程刻意以 `0x49` 退出。

### Edge 和 WebView2

使用包含 Edge 的 Windows 11 ARM64 镜像安装。在「运行」中输入 `msedge`，打开 HTTPS 网页和本地 HTML，检查脚本、画布、输入和刷新。关闭后重新启动 Windows，复测桌面快捷方式。安装器应当允许导入不含浏览器的精简镜像。

[WebView2 探针](../tests/webview2.cpp) 使用微软 [WebView2 SDK](https://www.nuget.org/packages/Microsoft.Web.WebView2) 的公开接口。将 `WEBVIEW2_SDK` 指向解包后的 SDK 根目录，使用带有 Windows SDK 的 ARM64 目标开发者命令提示符编译。将生成的 EXE 和同架构的加载器放在一起。

```bat
cl /std:c++17 /EHsc /utf-8 /O2 /I"%WEBVIEW2_SDK%\build\native\include" tests\webview2.cpp user32.lib ole32.lib uuid.lib
copy "%WEBVIEW2_SDK%\build\native\arm64\WebView2Loader.dll" .
webview2.exe
```

加载器应能自动找到运行时，窗口显示 `WV_JS_OK` 与中文。检查脚本返回 `"WV_JS_OK:42"`、输出 `WEBVIEW_OK` 且退出码为零。关闭 Windows 后重启并重复测试，确认链接仍能解析。

### 安装向导和子进程

从共享盘运行微软的 [VS Code ARM64 用户安装程序](https://code.visualstudio.com/Download)。确认 x86 引导程序和解包后的向导都能加载系统的 `comctl32.dll`，按正常流程安装。在桌面启动编辑器，打开测试文件、修改、保存、关闭后重新打开。用集成终端读回文件，确认磁盘内容一致。

在相同的 Windows 版本、显示缩放和共享盘下复测。用独立的测试系统，记录安装包版本与架构。安装器、解压出的子程序和最终应用可能使用不同架构。

- 从共享盘打开简体中文 ARM64 版 `Firefox Setup 162.0.2.exe`。选「标准」，点击两次「下一步」。核对确认页的目标路径，点击「安装」直至完成。打开 Firefox，确认能在新标签页加载网页。检查会话日志中 32 位 `setup.exe` 的退出码，外层解压程序单独返回 0 不能证明安装成功。
- 从共享盘打开微软的 `OfficeSetup.exe`。分别核对启动准备页、`OfficeClickToRun.exe` 从自身目录加载清单声明的运行库、进入下载以及最终安装结果。准备窗口关闭时检查后续进程和安装日志，用户及服务的日志通常分别位于 `%TEMP%` 和 `C:\Windows\Temp`。记录网络错误和安装器错误码。

以下探针覆盖字体查询、异常记录和清单声明的 DLL 搜索。将各架构的目录分别放入共享盘，保持 DLL 和 EXE 在同一目录。按架构逐个运行并保存报告，每次运行会覆盖同名报告。

```bash
for cpu in aarch64 x86_64 x86; do
  dir="out/probes/$cpu"
  mkdir -p "$dir"
  for probe in edit-font guard-page fiber-stack; do
    zig c++ -target "$cpu-windows-gnu" -std=c++20 -O2 "tests/$probe.cpp" \
      -o "$dir/$probe.exe" -luser32 -lgdi32
  done
  zig c++ -target "$cpu-windows-gnu" -std=c++20 -O2 tests/dwrite-gdi.cpp \
    -o "$dir/dwrite-gdi.exe" -ldwrite -lgdi32 -luuid
  zig c++ -target "$cpu-windows-gnu" -std=c++20 -O2 -DBUILD_COMPONENT -shared \
    tests/manifest-files.cpp -o "$dir/ProbeComponent.dll"
  cp "$dir/ProbeComponent.dll" "$dir/OtherComponent.dll"
  zig c++ -target "$cpu-windows-gnu" -std=c++20 -O2 tests/manifest-files.cpp \
    tests/manifest-files.rc -o "$dir/manifest-files.exe"
  zig c++ -target "$cpu-windows-gnu" -std=c++20 -O2 tests/manifest-load-from.cpp \
    tests/manifest-load-from.rc -o "$dir/manifest-load-from.exe"
done
```

| 程序 | C 盘根目录下的报告 | 成功条件 |
| --- | --- | --- |
| `edit-font.exe` | `EditFontProbe.txt` | `EDIT_FONT_OK`，字符宽度结构前后的标记未变，只读编辑框能设置字体和显示路径 |
| `dwrite-gdi.exe` | 输出到控制台 | 12 项均为 `OK` 并返回 0。核对从 GDI 创建的 DirectWrite 字体、字体文件属性和集合内的字体索引。简体中文镜像上同时检查微软雅黑 UI 的非零字体索引 |
| `guard-page.exe` | `GuardPageProbe.txt` | `GUARD_PAGE_OK`，两次读取只收到一次 `0x80000001`，异常标志为零 |
| `fiber-stack.exe` | 输出到控制台 | `FIBER_STACK_OK`，同时使用六个独立栈，核对栈增长、切换后的局部变量和纤程退出回调 |
| `manifest-files.exe` | `ManifestFilesProbe.txt` | `MANIFEST_FILES_OK`，仅清单中声明的同目录 DLL 能在受限搜索中加载 |
| `manifest-load-from.exe` | 输出到控制台 | `MANIFEST_LOAD_FROM_OK`，清单中的环境变量目录和绝对路径都生效，x86 在会话日志中对应 SysWOW64 |

### Office 启动和阅读

在构建机上生成三个不含宏的文档，并按需要编译 [服务连接探针](../tests/office/service.cpp)。

```bash
python3 -m venv out/office-env
out/office-env/bin/python -m pip install python-docx==1.2.0 python-pptx==1.0.2 xlsxwriter==3.3.7
out/office-env/bin/python tests/office/documents.py out/office
for arch in aarch64 x86_64 x86; do
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 -s tests/office/service.cpp \
    -ladvapi32 -o "out/office/OfficeService-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 -municode tests/office/startup.cpp \
    -luser32 -o "out/office/OfficeStartup-$arch.exe"
done
```

将 `out/office` 放入共享盘。记录 Windows、Office 的版本和架构，保留原有的授权与策略设置。每个应用先从开始菜单单独启动，等待首页加载并确认可操作，再退出并从资源管理器双击对应文档。重启 Windows 后再测一次。出现要求修复后关闭的弹窗、白屏、切页无响应或异常退出均判为失败，即使已经画出首页或进程退出码为 0。

- PowerPoint 打开 `PWRead.pptx`，依次点选蓝色「山川」、绿色「森林」、棕色「云霞」并返回首页。按 F5 放映，前后翻页，按 Esc 返回窗口。
- Word 打开 `PWRead.docx`，核对首页「春风」和末页「冬雪」，共四页。用 Ctrl+End 和 Ctrl+Home 往返。
- Excel 打开 `PWRead.xlsx`，在「平行窗」工作表滚动到第 160 行，核对 D160 为 159000，再回到首行。

启动时可能自动恢复上次的文档。若出现错误，先退出应用，在 Windows 的「运行」中执行 [`powerpnt /B`](https://support.microsoft.com/en-us/office/lifecycle/command-line-switches-for-microsoft-office-products) 新建空白演示文稿。再分别用 [安全模式](https://support.microsoft.com/en-us/office/lifecycle/open-office-apps-in-safe-mode-on-a-windows-pc) 启动 `powerpnt /safe`、`winword /safe` 和 `excel /safe`，每次只打开一个应用。核对标题栏的文档名和启动模式，记录错误是否在打开已有文档前出现。保留待恢复的文件，关闭错误提示时选「关闭」。安全模式仅用于排查，验收仍需在正常模式下完成。

可用 [OfficeStartup](../tests/office/startup.cpp) 检查主窗口是否被对话框禁用。退出待测应用后，在 Windows 命令提示符中将实际 EXE 路径传给探针，例如 `OfficeStartup-aarch64.exe "%ProgramFiles%\Microsoft Office\root\Office16\POWERPNT.EXE"`。`OFFICE_STARTUP_MODAL` 表示存在阻塞主窗口的对话框，需查看画面判断是修复、登录还是其他提示。`OFFICE_STARTUP_WINDOW_OK` 表示主窗口持续可用 30 秒且能处理消息。随后还要执行上面的文档阅读验收。探针结束后，从 Office 界面退出本次打开的窗口。

若启动报错，在命令提示符中单独运行 `OfficeService-aarch64.exe`。探针仅通过系统 DLL 的 [SLOpen](https://learn.microsoft.com/windows/win32/api/slpublic/nf-slpublic-slopen) 和 SLClose 打开、关闭连接，并记录调用前后的服务状态。成功输出 `SERVICE_CONNECTION_OK`。若连接失败，探针额外观察至多两秒。服务可能还在退出，需同时记录调用的 HRESULT 和服务停止后的 Win32 退出码。

在未安装 Office 的干净系统也能运行该探针。用它对照原系统，分别测试 ARM64、x64 和 x86，并核对 Windows 应用程序日志中同一时间的 `Microsoft-Windows-Security-SPP` 事件。服务可连接、应用能阅读和授权账户能编辑分开验收。

### 文件保存、替换和刷盘

```bash
for probe in file-save file-replacement file-append file-flush file-reparse file-hardlink; do
  zig c++ -target aarch64-windows-gnu -std=c++20 -O2 -municode \
    "tests/$probe.cpp" -o "out/probes/$probe.exe"
done
for arch in aarch64 x86_64 x86; do
  zig c++ -target "$arch"-windows-gnu -std=c++20 -O2 -D_WIN32_WINNT=0x0a00 \
    tests/volume-identity.cpp -o "out/probes/VolumeIdentity-$arch.exe"
done
```

- 在非 C 盘的可写测试目录依次运行三个架构的 [VolumeIdentity](../tests/volume-identity.cpp)，加 `--shared`。验证两个盘的卷对象标识不同，同卷内文件与父目录查询一致，硬链接和重新打开后文件标识不变。强制写入的两条 USN 关闭记录应能按返回序号读回，缓冲区过短时不能跳过记录，重新打开应读到最后一条序号。成功时显示 `VOLUME_ID_USN_OK`。探针只创建和删除自己的临时文件，省略参数时仅测试 C 盘。
- [file-save](../tests/file-save.cpp) 接收一个尚不存在的目录路径。检查 `FILE_SAVE_OK`，核对 `Report.bak` 和 `report.txt` 分别保存替换前后的内容。
- [file-reparse](../tests/file-reparse.cpp) 接收 C 盘上一个尚不存在的目录路径。检查文件和目录符号链接、目录联接、目标替换、循环链接、并发创建和跨盘限制。通过时输出 `FILE_REPARSE_OK` 并移除测试目录。
- [file-hardlink](../tests/file-hardlink.cpp) 接收 C 盘上一个尚不存在的目录路径。检查两个名称指向同一文件、读写互通、改名和删除后的链接数，以及删除暂存名称后从安装目录启动程序。通过时输出 `FILE_HARDLINK_OK`。
- [file-replacement](../tests/file-replacement.cpp) 接收 E 盘下一个尚不存在的目录路径。按日志提示在鸿蒙侧创建 `close.txt`、`rename.txt`，内容均为 `new host document` 加一个 LF 换行，再创建 `host.ready`。检查关闭旧文件句柄或按旧句柄改名时，鸿蒙新写入的文件得到保留。
- [file-append](../tests/file-append.cpp) 接收一个尚不存在的文件路径，检查 `FILE_APPEND_OK`，确认四个进程并发追加的数据完整。
- [file-flush](../tests/file-flush.cpp) 接收一个尚不存在的文件路径，验证 Win32 与 NT 刷新接口及参数检查，检查 `FILE_FLUSH_OK`。路径使用 `.db` 后缀时，可验证 SQLite WAL 提交、检查点与重开读回。

更多探针位于 [tests/](../tests)，包括 [共享区映射](../tests/sections.cpp)、[进程内存](../tests/process-memory.cpp)、[命名管道](../tests/named-pipe.cpp)、[注册表回放](../tests/registry-replay.cpp)和[桌面指针](../tests/desktop-pointer.cpp)。

## 日志

应用私有 `files/hondows/` 中的 `install.log`、`session.log`、`graphics.log` 分别用于排查镜像安装、Windows 会话和图形。将同目录的 `trace.verbose` 写为 `1` 并重开会话可获取详细日志。性能测量方法见 [Explorer 性能诊断](explorer-performance.md)。
