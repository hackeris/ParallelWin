# 平行窗

平行窗将 [PocketNT](https://github.com/everettjf/PocketNT) 的用户态 NT 内核移植到 HarmonyOS。PocketNT 在应用沙箱内提供 NT 系统调用和 Win32 窗口服务，原生执行 ARM64 程序，并可使用 Windows 11 ARM64 镜像中的 Prism 运行 x64 和 32 位 x86 程序。HAP 面向支持 Native Child Process 的 ARM64 鸿蒙平板和 2-in-1 设备，目标 SDK 为 HarmonyOS 6.0.2（API 22）。

当前交付包括 ARM64 的 `pocketnt`、`pntsetup` 和 HarmonyOS HAP。在 SLG-W10 平板（API 26，4 KiB 页）上，签名 Release HAP 已从系统文件选择器导入 Windows 11 26H2 build 26300.10251 的精简 WIM 和英文 ARM64 安装 ESD，验证了换镜像失败后的原环境，以及 PocketNT 桌面、任务栏、原版 `winver.exe` 和字符映射表 `charmap.exe`。

## 代码结构

| 目录 | 职责 |
| --- | --- |
| `AppScope/`、`entry/` | HarmonyOS 应用配置、ArkTS 界面、资源和原生接口类型 |
| `entry/src/main/ets/pages/`、`desktop/`、`windows/` | 页面组合和界面状态，桌面输入、剪贴板和输入法，Windows 文件共享和客体组件准备 |
| `native/host/`、`session/`、`graphics/`、`cli/` | 原生接口和上屏，Windows 子进程与镜像根目录，宿主图形与 IPC，独立命令行入口 |
| `graphics/` | Windows 侧的 OpenGL 桥接 DLL 源码和 Mesa 移植补丁 |
| `pocketnt.lock`、`patches/` | 固定的 PocketNT 提交和按顺序应用的移植补丁 |
| `scripts/`、`tests/` | 构建、打包和验收工具，以及 Windows 和宿主回归探针 |

修改 PocketNT 时，在 `patches/` 维护差异。构建根据 `pocketnt.lock` 重新生成 `out/pocketnt-source`，原生库与命令行工具共用这份源码。签名和未签名 HAP 通过 `scripts/stage-runtime.sh` 复制相同的原生组件和 Windows DLL。

当前基线为 PocketNT `v0.2.8`。升级时同时更新 `pocketnt.lock` 和受影响的补丁。鸿蒙宿主使用 Native Child Process、`fork` 子进程、NT 调用分发和按需上屏。内核分配光盘盘符时从 F: 开始，E: 留给用户授权的共享目录。 [PocketNT v0.2.8](https://github.com/everettjf/PocketNT/releases/tag/v0.2.8)

签名 Release 1000142 在 SLG-W10 上覆盖安装并打开原有简体中文 Windows 11 25H2。通过 D: 和 E: 的替换保存、备份读取及大小写重命名，逐字节核对鸿蒙端读回的新文件和备份。Windows 内挂载测试 ISO 后，可以在 F: 读文件、加载映像和运行程序，弹出后光驱从盘符列表消失。D3D11 在 Maleoon 920 上通过 ARM64 多重采样和 x64 交换链上屏，ARM64 和 x64 OpenGL 均通过 Zink 实例绘制。上游的显存分配顺序保留了鸿蒙 NativeBuffer 作为后备路径。Linux 与 Android 的 Vulkan ICD 启动协议和 OpenGL ES 示例没有接入 HAP。

## 构建

需要 Linux 构建机、Git、Bash、patch、Python 3、CMake、Ninja、DevEco 命令行工具与 HarmonyOS Native SDK。完整 HAP 还需要 Zig 0.17.0 来编译 PocketNT 的 ARM64 Windows 桌面组件。已使用 DevEco 命令行工具 26.0.0.851 和 Hvigor 6.26.8 构建。

SDK 和工具路径由开发者提供。若 `hvigorw` 已在 `PATH` 中，构建脚本可按 DevEco 命令行工具的目录结构定位 SDK。Zig 可以放在 `PATH` 中，也可以在当前 Python 环境安装 `ziglang==0.17.0.post0`。

| 参数 | 指定内容 |
| --- | --- |
| `HARMONY_HOME` | DevEco 命令行工具的安装目录 |
| `DEVECO_SDK_HOME` | DevEco SDK 的根目录 |
| `OHOS_NATIVE_SDK` | 单独指定 HarmonyOS Native SDK 目录 |
| `ZIG` | Zig 0.17.0 可执行文件 |
| `POCKETNT_SOURCE` | 包含 `pocketnt.lock` 所列提交的 PocketNT Git 仓库 |
| `MESA_SOURCE` | 构建 Zink 时使用的 Mesa Git 仓库 |
| `LIBDRM_SOURCE` | 构建 Zink 时使用的 libdrm Git 仓库 |

工具目录使用绝对路径，源码仓库也可使用相对于项目根目录的路径。使用 `scripts/build.sh debug` 或 `scripts/build.sh release` 生成 HAP。只需要两个独立的 ARM64 命令行工具和原生库时，运行 `scripts/build-native.sh`，该步骤无需 Zig 或 Hvigor。

| 产物 | 路径 |
| --- | --- |
| 未签名 HAP | `out/hap/ParallelWin-debug-unsigned.hap` 或 `out/hap/ParallelWin-release-unsigned.hap` |
| 独立 ARM64 NT 运行时 | `out/native/pocketnt` |
| 独立 ARM64 Windows 镜像提取器 | `out/native/pntsetup` |
| PocketNT 的 ARM64 Windows 桌面程序 | `out/guest/pntshell.exe` |
| PocketNT 的 Direct3D 用户态驱动 | ARM64 为 `out/guest/pntd3d.dll`，x64 为 `out/guest/pntd3d64.dll`，x86 为 `out/guest/pntd3d32.dll` |
| Windows OpenGL 桥接 DLL | ARM64 为 `out/guest/wgl/opengl32.dll`，x64 为 `out/guest/wgl64/opengl32.dll`，x86 为 `out/guest/wgl32/opengl32.dll` |

各源码参数均可单独设置。未指定某个仓库时，脚本按固定提交下载该依赖，并在项目内的 `.temp/ref` 缓存 Git 对象。构建会导出指定提交到 `out/`，然后在导出的源码中应用移植补丁。开发者提供的仓库只用于读取固定提交。HAP 构建会校验三份 ARM64 原生库、NCP 导出、ArkTS 字节码和随包的 `pntshell.exe`、三种架构的 Direct3D 驱动和 OpenGL 桥接 DLL。Hvigor 的打包时间会改变 HAP 文件的字节内容。

`scripts/build.sh` 先编译原生库和 Windows 组件，再调用 Hvigor 组装 HAP。

PocketNT 原生组件固定使用 CMake Release，鸿蒙 SDK 生成的编译参数包含 `-O2 -DNDEBUG`。Windows 侧的桌面组件、Direct3D 和 OpenGL DLL 由 Zig 使用 `-O2 -s` 构建。HAP 编译模式和签名类型均独立于这两组优化参数。

## 使用调试签名构建 Release HAP

将 `SIGNING_PROFILE` 设为本地签名配置文件。文件可以是单条 HarmonyOS 签名配置，也可以是 DevEco `build-profile.json5` 中含 `default` 签名配置的完整文件。证书、Profile 和密钥库路径可使用绝对路径，也可相对于签名配置文件填写。Profile 应覆盖 `app.hackeris.parallelwin` 和测试设备。覆盖安装时，`VERSION_CODE` 须大于或等于设备上已安装的版本号。单独安装签名工具时，用 `HAP_SIGN_TOOL` 指定 `hap-sign-tool.jar`。

```bash
SIGNING_PROFILE="${SIGNING_PROFILE:?}" scripts/build-signed-release.sh "${VERSION_CODE:?}"
```

产物为 `out/hap/ParallelWin-release-signed.hap`。安装后在系统桌面显示为「平行窗」。签名配置和密钥由开发者保管，构建使用私有暂存目录。

模块清单声明 `ohos.permission.READ_PASTEBOARD`，签名 Profile 的 ACL 应包含该权限。第一次在前台 Windows 会话中按 Ctrl+V 读取鸿蒙复制的新文本时，应用调用系统授权弹窗。平板用户选择「始终允许」后，后续可直接在 Windows 里粘贴。 [鸿蒙受限权限](https://developer.huawei.com/consumer/cn/doc/harmonyOS-guides/restricted-permissions/)

## 构建发布 APP 包

将 `SIGNING_PROFILE` 指向包含 `app.hackeris.parallelwin` 发布 Profile、发布证书及密钥库的本地签名配置。`VERSION_CODE` 使用大于已发布版本的整数，版本名称取自 `AppScope/app.json5`。发布包需包含 Zink 时，将 `ZINK_LIBS` 指向已构建的 Zink 库及许可证目录。

```bash
SIGNING_PROFILE="${SIGNING_PROFILE:?}" scripts/build-signed-release.sh "${VERSION_CODE:?}" app
```

产物为 `out/app/ParallelWin-release-signed.app`。脚本通过 Hvigor 组装签名 APP，并验证 APP 签名及其中 HAP 的版本、Release 模式和运行时组件。

## 功能入口

在支持的鸿蒙设备上完成应用签名和安装后，使用自己有权使用的 **Windows 11 ARM64** 安装介质。仓库和 HAP 不分发微软的 Windows 文件。

1. 首次使用时，点击「下载 Windows 11」从微软获取简体中文 ARM64 安装镜像，或通过「选择本地镜像」导入已有的 Windows 11 ARM64 ISO、WIM 或 ESD。下载完成并通过校验后，点击「选择 Windows 版本」。安装完成后点击「打开 Windows」。需要重装时，关闭 Windows 后打开「设置」→「重装 Windows」。确认重装后，新系统安装成功才会删除原 C 盘里的文件、应用和设置。安装失败时仍可打开原来的 Windows。要保留的 C 盘文件请先复制到 D 盘或 E 盘。旧版本遗留的 C 盘可在「设置」→「删除旧 C 盘」中单独删除。
2. Windows 桌面就绪后自动全屏，分辨率随鸿蒙显示区域调整。点击顶部的圆形箭头展开桌面工具，拖动箭头可以改变位置。手指默认直接操作屏幕，支持轻点、长按右键、拖动和双指滚动。开启「触控板」后，单指滑动移动光标，轻点在光标处左击，长按松手右击，双击后按住第二次可拖动，双指可上下或左右滚动。再次点「触控板」切回直接触控。实体键鼠也可直接使用。
3. 点击受支持的 Windows 文本输入框会拉起鸿蒙输入法。在桌面工具中点击「关闭」并确认后，Windows 会通知正在运行的应用，应用可以先提示保存。关机完成后返回平行窗首页。关闭请求未完成时可从同一入口处理无响应会话。
4. 首页「共享文件」可将用户授权的鸿蒙文件夹映射为 E 盘，下次启动生效。Windows 会直接读写原文件。Windows 里的「下载 (D:)」对应鸿蒙「文件」里的平行窗下载目录。系统未提供该目录时，D 盘使用应用内的交换目录，首页会提供「传输文件」。从 Windows 资源管理器打开两块盘上的文件和应用。两块共享盘都独立于 C 盘。
5. 在首页「设置」可选「开启图形加速」。遇到画面问题时，可以选「关闭图形加速」切回兼容渲染。设置在下次打开 Windows 时生效。随包的 OpenGL 加速按应用架构加载。应用目录里的 `opengl32.dll` 仍优先使用。Windows 内可直接复制和粘贴，跨系统粘贴使用鸿蒙系统授予的权限。

完整的 Windows 11 ARM64 镜像在导入时会安装随镜像提供的 WOW64 组件。旧安装包含 x86 转译器但缺少 `SysWOW64` 时，可在「设置」中选择「修复 32 位应用兼容性」，再选择当前系统的原始镜像。补装会核对镜像中的 ARM64 `ntdll.dll`。镜像内含 Prism 时也可直接运行 x64 程序。宿主音频和 Windows 应用的网络仍待鸿蒙端验收。运行可信程序，因为 Windows 进程与平行窗在宿主侧共享应用沙箱的权限。 [PocketNT 的 Prism 实现说明](https://github.com/everettjf/PocketNT/blob/v0.2.5/docs/architecture.md)

测试简体中文桌面时，使用 Windows 11 **ARM64 简体中文**安装镜像。在构建机用 `pntsetup list` 核对所选版本的语言是 `zh-CN`。导入器按镜像的默认语言提取对应的 MUI 资源和字体。导入后分别检查「开始」菜单、资源管理器和 `winver.exe` 的显示语言。 [微软 Windows 11 Arm64 镜像](https://www.microsoft.com/zh-cn/software-download/windows11arm64)

应用内下载固定为 Windows 11 26H2 build 26300.10251 的简体中文 ARM64 消费者版 ESD，约 6.66 GB。鸿蒙后台下载服务允许暂停和继续，计量网络上会等待。程序在展开前核对文件大小和 SHA-256，安装成功后删除应用内下载的镜像。维护下载版本时，按 PocketNT 文档中的微软产品目录更新 `WindowsDownload.ets` 中的地址、大小和 SHA-256。 [PocketNT 镜像来源](https://github.com/everettjf/PocketNT/blob/v0.2.5/docs/windows-image.md)

签名 Release 1000148 在 SLG-W10 上恢复了暂停的微软下载，完整 ESD 通过 SHA-256 校验。版本选择页读出了简体中文家庭版、家庭单语言版和专业版。本地文件选择器复测了简体中文 WIM，构建机用 `pntsetup list` 复测了 ARM64 ISO 的版本枚举。

签名 Release 1000060 在 SLG-W10 上全新安装。使用应用的文件选择器导入从微软安装介质提取的 Windows 11 25H2（ARM64 专业版，26200.6584，`zh-CN`）WIM。全屏桌面、开始菜单、资源管理器和 `winver.exe` 显示简体中文。用原版记事本打开 C 盘文件，输入中文并保存后，从鸿蒙读取并核对了 UTF-8 内容。

签名 Release 1000062 在同一台 SLG-W10 的简体中文 25H2 环境验证了 x64 Notepad++ 8.9.9。应用和文档均从 E 盘启动和读取，鸿蒙输入法在编辑区激活时自动显示，拼音选词后用 Ctrl+S 保存，再从鸿蒙读回 UTF-8 内容。原版记事本也通过了 D 盘文件的读取、编辑和保存，并在鸿蒙应用的 Download 目录读回核对。

Release 1000081 在共享盘关闭待删除的句柄或按句柄重命名前，核对原文件名是否仍指向该句柄打开的文件。原文件名已被新文件占用时，关闭旧句柄会保留新文件，重命名旧句柄会返回文件已改名。读写仍通过原有句柄进行。 [Windows 文件重命名说明](https://learn.microsoft.com/windows-hardware/drivers/ddi/ntifs/ns-ntifs-_file_rename_information)

Release 1000092 在 SLG-W10 上验证了 C、D、E 盘的带备份替换保存，以及文件和文件夹只改名称大小写的重命名。普通文件可查询其默认数据流。原版记事本打开并保存了 E 盘的 UTF-8 文档，从鸿蒙端逐字节核对了新文档和原始备份。共享目录的 Windows 专属文件属性取决于底层文件系统，C 盘通过了拒绝覆盖只读文件的测试。 [Windows ReplaceFileW](https://learn.microsoft.com/windows/win32/api/winbase/nf-winbase-replacefilew) · [文件默认数据流](https://learn.microsoft.com/windows-hardware/drivers/ddi/ntifs/ns-ntifs-_file_stream_information)

## 发布验收

首版以可本地使用的 Win32 桌面为目标。用户应能从鸿蒙文件选择器导入安装介质、打开桌面、运行多个应用并保存和取回文档。用全屏、触控、实体键鼠和中文输入测试同一套流程。面向日常应用的兼容清单应记录应用架构、版本和已验证的操作。音频和网络另行验收。

当前提取器从安装介质选取系统 DLL、应用、注册表、字体和语言资源。SLG-W10 对 6.44 GB ESD 实际展开了 4,379,120,445 字节。桌面沿用 PocketNT 的服务配置，大部分服务按需启动，部分服务共用 `svchost.exe`。在平行窗的私有目录写入内容为 1 的 `trace.verbose` 可开启详细跟踪。

启动 Windows 前，平行窗对照 HAP 中的桌面程序和图形库，按文件内容更新客体组件。已有且内容一致的组件直接复用。

排查桌面响应时，在同一私有目录写入内容为 `1` 的 `trace.latency`，重新打开 Windows。`session.log` 会带单调时钟时间戳，并记录超过 150 ms 的 NT 调用和按 5 秒汇总的调用频次。正常复测前将该文件改为 `0`。在同一镜像比较回收站时，分别记录新会话第一次双击和 Explorer 已运行时再次双击到窗口第一次显示的时间。SLG-W10 的简体中文 25H2 实测定位到 Explorer 的窗口创建和同步消息处理。在分别开启和关闭 DLL 映像缓存的对照中，窗口都在约 6 秒出现。

签名 Release 1000128 在同一台平板上复测时，先确认新会话中尚未启动 `explorer.exe`，选中回收站后按 Enter。以平板截图为观察点，约 6 秒后首次出现资源管理器窗口。该次测量覆盖从启动 Explorer 到窗口首次上屏，与下文测量的窗口内「此电脑」导航对应两个操作。

Release 1000153 在 SLG-W10 上复测同一操作，首次上屏出现约 16 秒的慢样本，另一次采样约 5 秒。Android YLE-W09 使用同一 PocketNT v0.2.5 提交和同一简体中文 Windows 11 25H2 ARM64 专业版，首次上屏约 1–2 秒。两台设备的 `explorer.exe` 与 `ntdll.dll` 的 SHA-256 一致，Windows DPI 均为 240，桌面分辨率分别为 2800×1840 和 3000×1920。在 Explorer UI 线程上，一次对应的嵌套窗口创建在鸿蒙用时 821 ms，发起 29284 次系统调用，Android 用时 49 ms，发起 28971 次。两边该段均调用 `NtWaitForSingleObject` 约 2.05 万次。鸿蒙上此服务在处理函数内的中位数为 0.78 µs，完整调用还包括客体进入宿主与返回客体的过程。

可把同一个 ARM64 探针放到两个客体的 C 盘根目录，在「运行」中打开 `C:\ExplorerHostProbe.exe`。探针在 `C:\ExplorerHostProbe.txt` 记录纯计算、NT 查询、零超时事件轮询、Win32k 属性查询和窗口回调，以及 GDI 填充的单次平均耗时。它还验证事件等待和注册表查询的返回语义。使用同一客体 DPI，并记录鸿蒙会话是否启用了 `trace.latency` 或 `trace.explorer`。这两项会停用直接分发。

在上述两台真机上运行探针，三轮中位数显示零超时事件轮询在鸿蒙约 35 µs，Android 约 0.95 µs。窗口回调分别约 82 µs 和 1.94 µs。鸿蒙关闭采样并启用现有直调时，属性查询约 0.24 µs，采样时走异常入口约 41 µs。宿主最小异常往返在鸿蒙 NCP 内实测 `BRK` 约 17–18 µs、`UDF` 约 16–17 µs，Android 上两者均约 1.2 µs。这一差距随 Explorer 的大量短调用累积。

```bash
zig c++ -target aarch64-windows-gnu -O2 -std=c++20 tests/explorer-host-probe.cpp \
  -o ExplorerHostProbe.exe -luser32 -lgdi32 -ladvapi32
```

完整启动对照可以启用单独的 `trace.startup`，并保持 `trace.latency` 和 `trace.explorer` 关闭。打开新 Windows 会话，保持回收站图标和浅色桌面可见。Android 对照包编入相同的启动记录后，可在其可调试包的 `files/environment` 写入 `POCKETNT_EXPLORER_STARTUP=1`。两边使用以下入口采集一次冷启动。参数分别为平台 `harmony` 或 `android`、设备地址或序列号、输出目录、包名和回收站图标坐标。采集需要 Pillow，保留原始日志、输入时间和用于判定首帧的截图。

```bash
python3 tests/explorer-startup.py capture "$PLATFORM" "$DEVICE" "$CAPTURE_DIR" \
  --package "$PACKAGE" --x "$RECYCLE_X" --y "$RECYCLE_Y"
```

报告列出产生 Explorer 子进程、加载 DLL、窗口创建和定位、首帧的时序，窗口阶段同时提供线程 CPU 时间和等待或被调度移出的时间。两套分发路径都会计数，执行时间每 67 次调用取样一次。开启服务诊断时，报告同时列出扣除同线程已记录嵌套调用的 CPU 时间。计算总启动耗时使用外层阶段。

比较 Windows 窗口首次可见的时间时，可以给采集命令加 `--guest-only`，省去连续截屏和对应的 CPU 开销。这个模式记录从 Windows 收到 Enter 到窗口变为可见的时间，实际平板首帧仍用带截屏的模式验证。

需要区分线程正在执行、等待被调度和阻塞的时间时，在鸿蒙用 `hitrace --trace_begin --trace_clock mono -b 65536 sched freq` 开始记录。采集完成后用 `hitrace --trace_finish` 导出文本。Android 使用 `atrace --async_start -b 32768 sched freq` 和 `atrace --async_stop`。保持采集跨度尽量短，避免环形缓冲区覆盖输入前后的记录。

```bash
python3 tests/explorer-startup.py "$CAPTURE_DIR/session.log" "$CAPTURE_DIR/timeline" \
  --scheduler-trace "$SCHEDULER_TRACE"
```

如调度记录覆盖了「此电脑」导航，可以再加 `--navigation-log "$NAVIGATION_LOG"`，读取 Windows 探针输出的点击和容量条时间。调度报告按实际线程分别统计各区间，阻塞时间可以包含本进程其他线程正在完成的工作。报告从 `cpu_frequency` 事件计算线程实际运行时的加权频率，并列出有频率记录的 CPU 时间占比。

使用 `scripts/build-android-explorer.sh` 可以根据 `pocketnt.lock` 构建独立的 Android 对照包。用 `POCKETNT_SOURCE`、`ANDROID_HOME`、`ANDROID_NDK_HOME` 和 `ZIG` 指定构建环境。对照包的 `files/explorer-probe-drive-d` 目录存在时映射为 D 盘，便于使用相同盘符复测资源管理器。鸿蒙可以单独启用 `trace.startup-services`，记录超过 5 ms 的服务和初始加载器的调用。对比完整启动耗时用 `trace.startup`，这时可关闭更细的服务记录。

ARM64 常规 NT 与 Win32k 直接分发执行原有的服务处理函数，支持在独立宿主栈进入嵌套窗口回调。Release 1000173 在 SLG-W10 上关闭连续截图和 DLL 缓存，关闭直调的两次样本为 3.19–3.32 秒，开启后为 2.16–2.20 秒。启动期间约 7.67 万次调用中，约 7.22 万次走直接分发。Release 1000174 起默认启用，将 `trace.native-direct` 写为 `0` 后重新打开 Windows，可复测原异常分发路径。

Release 1000161 的同镜像样本按 Enter 进入 Windows 输入队列开始计时。鸿蒙窗口首次可见用时 2.30 秒，Android 安装同版 Windows 并挂载 C、D 盘后测得 0.91 秒。开启鸿蒙 DLL 缓存的另一轮中，Explorer 映射约 398 ms，其中约 357 ms 用来把 157 MiB 代码复制进匿名内存。Android DLL 映射约 5 ms。两台设备的屏幕截图采样周期较长，窗口可见时间取自 Windows 窗口状态。

Release 1000163 将目录搜索模式和文件名大小写转换移到枚举准备阶段，匹配后再排序。在 SLG-W10 的冷启动对照中，COM 辅助进程启动前，12 次超过 5 ms 的目录查询累计从 288 ms 降至 130 ms。系统 DLL 映射等阶段仍会影响完整耗时。

在 SLG-W10 上，Explorer 和 COM 辅助进程的首条 BRK 各耗时约 150–220 ms。独立的宿主 BRK 探针复现了这段等待。Release 1000168 在同一台设备和同一镜像上的两次对照中，使用 BRK 时窗口在 2.33 秒可见，使用 UDF 时在 1.93 秒可见，两个进程的首次异常入口均约 0.2 ms。该版本默认使用 UDF。将 `trace.breakpoint-traps` 写为 `1` 并重新打开 Windows 可切回 BRK 做对照。设备上的 ARM64 线程挂起和恢复、x64 窗口回调、x86 线程与子进程，以及事件和注册表语义测试均通过。

Explorer 和 Shell 的大目录枚举可以复用各自进程内大小写查找所用的目录索引。该路径限定在本地 C 盘，目录身份和变更由宿主文件系统验证，返回条目时仍读取实际文件属性。Release 1000172 有 12 次超过 5 ms 的目录查询，累计 117 ms。1000173 的同条件样本中，这些查询都低于阈值，窗口在 1.65 秒可见。这个样本使用了已有的 DLL 磁盘缓存。340 个文件的真机探针确认重新枚举能反映新增、改名和删除。

启用 `trace.shared-images` 时，鸿蒙从现有布局缓存直接把代码复制到匿名页，映像数据仍可按文件映射。Release 1000170 的缓存命中样本中，Explorer 的映像映射累计 424 ms，Release 1000173 为 239 ms。未启用布局缓存时，加载器只同步可执行段的指令缓存。DLL 布局缓存当前需要显式开启。

Release 1000178 复用会话检测出的 Windows 安装语言，两个新进程各自约 20 ms 的语言目录扫描低于 0.1 ms。以同一简体中文 Windows 11 25H2 和 240 DPI、关闭 DLL 缓存和连续截屏的样本对照，从 Enter 到窗口可见，平板用时 2.19 秒，Android 用时 0.89 秒。Explorer 自身的映像映射累计约 393 和 129 ms，首次窗口创建回调约 234 和 79 ms。

Release 1000179 合并了相邻且权限相同的映像页保护操作。同一平板的两个样本中，Explorer 的页保护阶段累计约 36 ms，上版约 41 ms。完整冷启动样本为 2.03 和 2.24 秒，后一个样本开启了服务诊断。

关闭 DLL 缓存和服务诊断的 Release 1000181 在平板上测得 2.13 秒。Explorer 映像映射累计约 371 ms，首次窗口创建阶段约 251 ms。平板与 Android 的窗口可见时间仍有差距。

启用服务诊断后，报告还会记录窗口过程的消息号、窗口句柄、CPU 时间和非 CPU 时间。Android 对照构建共用这组探针，可在采集环境中加上 `POCKETNT_EXPLORER_STARTUP_SERVICES=1`。关闭 DLL 缓存的样本中，鸿蒙和 Android 都在 Explorer 启动时为五个隐藏窗口填充了像素，累计分别约 70 和 18 ms。鸿蒙现将这类窗口的像素分配放到第一次读写像素或显示窗口时。隐藏窗口 DC 的裁剪、位图读回及窗口缩放后的像素保留可用 `tests/hidden-window-dc.cpp` 复测。

Release 1000184 使用已排序的注册表子键列表查找待移除的 Shell 关联，并将 C 盘路径的原样匹配合并为一次宿主查询。Explorer 和 COM 辅助进程的注册表初始化在相邻版本样本中分别从约 60 和 48 ms 降到约 24 ms。

平板上的 Hiperf 样本是从会话 zygote 和各 Windows 进程收集的。用 `hiperf record -p "$SESSION_PIDS" -d 6 -e sw-task-clock:u -f 503 -s fp -o "$PERF_DATA"` 开始记录后，在平板打开回收站。报告使用 `hiperf report -i "$PERF_DATA" --pids "$EXPLORER_PID" --symbol-dir "$SYMBOL_DIR"` 过滤 Explorer。符号目录需要同一版本未剥离的 `libhondows_child.so`。用 Windows 窗口可见事件比较启动耗时，用 CPU 样本定位热点。

Release 1000186 的 CPU 样本将热点指向 DIB 内存分配、字体匹配和字形光栅化。匿名 DIB 所需的预留与提交现由一次宿主映射完成。GDI 重用已选字体的匹配结果，文本宽度和边界查询只计算字形度量。字体度量与灰度位图可用 `tests/gdi-font-metrics.cpp` 对照，匿名及节支持的 DIB 可用 `tests/gdi-dib.cpp` 复测。

Release 1000190 减少了客体地址分配时对已占用范围的重复查找。DIB 探针每组创建和删除 360 次，七组中位数由上版的 22.95 ms 降到 10.87 ms。关闭 DLL 缓存和服务诊断时，平板上两次冷启动测得 2.04–2.10 秒。Explorer 自身的 DLL 映像映射累计约 390–411 ms。Android 同镜像关闭 DLL 缓存的对照样本约为 0.83–0.93 秒。

Release 1000192 在绑定 ARM64 系统调用时记录各入口的服务号和分发类型。鸿蒙读取大 PE 段时先触及即将写入的目标页。在同一实验构建中交替采样，Explorer 的映像布局累计时间由直接读取的 287–289 ms 降到 240–244 ms，计时包含目标页写入。签名 Release 1000192 关闭 DLL 缓存和服务诊断后，三次冷启动为 1.88、1.99、2.00 秒。同一 Windows 镜像的 Android 对照包新会话为 0.87 秒。首个窗口可见前耗时最长的一次尺寸调整，鸿蒙为 0.29–0.41 秒，Android 约 0.15 秒。

在 Release 1000192 的另一个 Hiperf 样本中，用 `--clockid realtime` 将采样时间与启动日志对齐。耗时 343 ms 的尺寸调整中，主线程的用户态样本仍集中在匿名 DIB 的地址分配、Windows 的 `UIRibbon.dll` 和系统调用分发。总耗时以关闭 Hiperf 和服务诊断时的样本为准。

分段计时显示，Explorer 启动期间 430 次匿名 DIB 分配的客体地址查找累计约 21.5 ms，宿主映射约 1.7 ms。Release 1000194 记录相同大小的低地址分配已经排除的范围，在释放地址时重新考虑可能受影响的范围。碎片化 DIB 探针中 360 次创建和删除的中位数降至 5.20 ms，共享节像素检查通过。

Release 1000195 复用注册表路径中的字符串片段，回放日志时重用连续写入同一键的查找结果。关闭 DLL 缓存和服务诊断后，三次冷启动分别为 1.88、1.90、2.08 秒。最新 Android 对照样本为 0.85 秒。

Release 1000197 从同一次宿主地址表读取中获取已占用范围和可执行范围。Explorer 子进程的宿主初始化用时从对照样本的 8.8–11.3 ms 降到 5.0–5.8 ms。关闭 DLL 缓存、服务诊断和 CPU 采样后，三次冷启动为 1.84、1.88、1.99 秒。

一组成对的 CPU 采样中，鸿蒙从 COM 辅助进程恢复运行到发起 Explorer 创建请求耗时 299 ms，Android 耗时 72 ms，其中有映像映射正在运行的时间分别为 118 和 34 ms。Explorer 恢复后到创建窗口的两段时间为 512 和 175 ms，其中映像映射覆盖 232 和 76 ms。`tests/explorer-startup.py` 对同一阶段内重叠的映射时段合并计时。平板尝试对 PE 映像的对齐匿名区间启用 `MADV_HUGEPAGE` 时返回 `EINVAL`。

Release 1000199 优先使用已审计的 Win32k 短处理路径，常规直调只构造分发使用的上下文字段，窗口过程只复制调用方需要的 8 字节结果。同一平板上，属性查询探针的中位数从 0.237 µs 降到 0.119 µs，窗口回调耗时仍约 2.6–2.7 µs。关闭 DLL 缓存和服务诊断后三次冷启动分别为 1.78、1.82、1.97 秒。

签名 Release 1000200 增加了会话内的 DLL 映像复用实验。在应用的会话文件目录将 `trace.image-templates` 写为 `1` 并重开 Windows 即可启用。fork 服务根据实际加载过的 ARM64 系统 DLL 构建只读匿名页模板，整个会话最多保留 128 MiB。子进程按源文件身份和段范围匹配模板，并对自己的映像完成重定位和页保护。关闭该选项需要将文件写为 `0` 并重开会话。

同一镜像上交替开启和关闭实验选项，Explorer 首窗三次分别为 1.61–1.81 秒和 1.88–1.94 秒，Explorer 复用约 35 个 DLL。另一次配对采集中，窗口可见后 13 个会话原生进程的 PSS 合计从 1263 MiB 降到 1052 MiB。两个子进程的 fork 请求耗时增加约 8–13 ms。首次打开「此电脑」的盘符加载约 0.95 秒。ARM64、x64、x86、事件等待和注册表回归通过。1000200 默认关闭该选项。

在 SLG-W10 的原生子进程内，1000220 和 1000221 对安装目录中的普通文件以及密封的 memfd 请求可执行映射，两者均返回 `EACCES`。两轮在不同 CPU 上反复写入、改为可执行并调用同一虚拟地址的匿名页，每轮 2048 次，分别出现 2 次和 22 次错误返回。1000221 的另一项探针在父进程中先显式同步代码，12 个子进程各将继承的页搬到新地址并执行 16,384 次，结果全部正确。

1000222 可在启用 `trace.image-templates` 时配合 `trace.image-template-sync=1`，让 fork 服务在填入模板时同步可执行页。只在物理索引、物理标记的指令缓存上复用这次同步。子进程完成映像修补和重定位后，重新同步发生过写时复制的可执行页。新分配的可执行映像仍走原有的显式同步路径。 [Arm CTR_EL0 寄存器说明](https://support.arm.com/documentation/ddi0601/2026-06/AArch64-Registers/CTR-EL0--Cache-Type-Register?lang=en)

在一组详细采样中，两种模板模式均命中 Explorer 的 35 个映像和 COM 辅助进程的 14 个映像。两进程内的指令缓存同步累计用时由约 99 ms 降到 48 ms。关闭详细诊断，交替测量三种模式各三次。首窗中位数分别为关闭模板 1.88 秒、原模板 1.78 秒、模板同步 1.74 秒，三组样本区间有重叠。1000222 的两项模板功能均需显式开启。

模板同步组的一次「此电脑」导航中，首次显示容量条用时 0.828–0.836 秒，随后三次用时 0.472–0.550 秒。

1000223 对刚发生变更的 DLL 使用普通加载路径。源文件时间戳已经稳定时才可建立模板，避免同一个文件系统时钟粒度内的两次写入被识别为同一版本。构建机和 Android 的原生模板探针验证了同一文件被等长改写后模板失效。平板开启详细诊断的验收样本中，首窗为 1.72 秒，「此电脑」首次加载为 0.923–0.931 秒。

同一 Windows 镜像的新会话调度对照中，鸿蒙首窗约 1.92 秒，Android 约 0.83 秒。COM 辅助进程主线程、Explorer 加载线程和 Explorer 窗口线程的运行频率加权值，鸿蒙分别为 1.50、1.76、1.42 GHz，Android 分别为 3.24、3.22、3.48 GHz。六个测量区间的线程运行时间均被频率事件覆盖。两台设备的 CPU 不同，耗时还包含各自的内核和映像处理开销。

同一台鸿蒙平板上，`OH_QoS_SetThreadQoS` 在应用主进程和系统创建的原生子进程中都成功设置了 `QOS_USER_INITIATED` 和 `QOS_USER_INTERACTIVE`。同一原生子进程直接 `fork` 后，两项请求都返回 `EPERM`。这与目前由会话 fork 服务启动的 Windows 工作进程中观察到的失败一致。 [HarmonyOS 线程 QoS](https://developer.huawei.com/consumer/cn/doc/harmonyos-references/capi-qos-h)

Release 1000225 允许短读取直接复制匿名映像页中的值名，实际由文件支持的映像视图仍通过宿主接口读取。平板上 `ExplorerHostProbe.exe` 的 DLL 常量区值名查询中位数由每次 2.64 µs 降到 0.51 µs，返回语义通过检查。将 `trace.anonymous-image-reads` 写为 `0` 并重开 Windows 可复测原路径。各三次交替采样的首窗中位数为 1.74 和 1.81 秒，样本区间重叠。

1000229 在同一实验包中保留相同的桌面启动流程，分别以 fork 和系统托管方式创建点击后的 COM 辅助进程及 Explorer。托管进程的 Windows 线程成功设置了 `QOS_USER_INITIATED`。同一镜像关闭图形加速的一组调度对照中，首窗分别为 1.79 和 3.45 秒。父进程从发起创建到获知客体就绪，COM 辅助进程分别用时 53 和 654 ms，Explorer 分别用时 62 和 527 ms。托管组中窗口线程的运行频率为 1.31 GHz，fork 组为 1.59 GHz。正式构建继续使用 fork。

开启 `trace.startup-services` 后，映像报告会分别列出地址预留、匿名目标页首次写入、PE 段读取和指令缓存同步的墙钟时间及线程 CPU 时间。段读取和预写页会附上各自涉及的 MiB。Android 对照包启用 `POCKETNT_EXPLORER_STARTUP_SERVICES=1` 后会单独记录 PE 读取，Android 的首次写页发生在读取过程中。`image-layout` 已包含预写和读取，`map-image` 已包含布局和同步。

1000236 使用相同 Windows 镜像、开启直接分发并关闭映像缓存。首窗前，Explorer 和 COM 辅助进程的 PE 段读取累计约为鸿蒙 135 ms、Android 141 ms。鸿蒙在读取前已单独为匿名映像预写目标页，累计约 194 ms，映像指令缓存同步另耗时约 99 ms。资源检查用映像在这组鸿蒙样本的首窗前映射四次，累计约 8 ms。1000237 的另一次鸿蒙样本中，两进程在首窗前共预写 311 MiB 匿名页，用时约 195 ms，PE 段读取约 133 ms，指令缓存同步约 83 ms。

同一实验包也测了以 64 KiB 为单位、在首次执行时同步指令缓存。详细样本中，Explorer 和 COM 辅助进程合计登记约 184 MiB，首窗前有约 98 MiB 经 1625 次执行缺页同步。关闭详细诊断，各三次交替采样的首窗中位数分别为全量同步 1.77 秒、按首次执行同步 2.32 秒。Release 1000237 保留分项诊断并在映像加载时完成同步。

1000238 在已有磁盘映像布局的条件下测试了代码页继承。数据页仍以磁盘布局为后备，已按布局地址重定位的代码页从 fork 服务继承。只启用磁盘布局缓存时，Explorer 和 COM 辅助进程在首窗前拷贝了约 210 MiB 代码。两种缓存同时启用后，这两进程合计拷贝约 98 MiB。关闭详细诊断时，两种缓存同时启用的两次首窗为 1.59 和 1.60 秒，只启用磁盘布局缓存的两次为 1.53 和 1.80 秒。

Release 1000240 默认使用会话内匿名页模板，并在支持物理索引和标记的指令缓存上复用模板的同步结果。将 `trace.image-templates` 写为 `0` 并重开 Windows 可对照原加载方式。磁盘布局使用独立的 `trace.shared-images` 选项。平板默认配置的真机样本中，首窗为 1.78 秒，首次打开「此电脑」到两条容量条出现为 0.758–0.767 秒。

1000239 使用同一签名包交替复测，关闭详细诊断和磁盘布局缓存。关闭模板的五次首窗中位数为 1.68 秒，复用模板和同步结果的四次中位数为 1.65 秒，两组区间重叠。关闭模板的窗口可见后，13 个会话进程的 PSS 合计为 1197 MiB。仅复用模板的一个对应样本为 1008 MiB，两值均包含系统报告的 SwapPss。

Release 1000240 的 Hiperf 和调度联合采样与同镜像的 Android 对照均从回收站 Enter 到首窗可见。下表列出三个连续关键阶段，省略输入处理和进程创建本身。

| 关键线程 | 鸿蒙运行 / 排队 / 阻塞（ms） | Android 运行 / 排队 / 阻塞（ms） |
| --- | ---: | ---: |
| COM 辅助进程 | 187 / 6 / 98 | 45 / 0 / 21 |
| Explorer 加载 | 228 / 7 / 147 | 94 / 3 / 54 |
| Explorer 首窗 | 678 / 7 / 113 | 310 / 2 / 21 |

鸿蒙窗口线程的用户态样本涉及 Windows 的 UIRibbon 和 DUI70、原生系统调用分发及 GDI，部分内核态样本落在映像布局、页映射和页保护的调用路径上。两台设备同镜像重新开启服务诊断时，对应首次 `WM_SIZE` 的墙钟时间为 394 和 136 ms，线程 CPU 为 310 和 122 ms。

Release 1000242 将图标像素按行拷入会话，并取消纯消息等待对无关 NT 对象变化的订阅。将 `trace.message-wakeups` 写为 `1` 可恢复原来的广播用于对照。关闭详细诊断，广播开启时三次首窗为 1.56–1.75 秒，中位数 1.69 秒。广播关闭时三次为 1.62–1.69 秒，中位数 1.62 秒。两组样本区间有重叠。

开启详细诊断后，报告按首窗线程列出实际消息队列睡眠、等待句柄数和超时参数。两次鸿蒙样本中，首窗线程较长的等待都带有两个句柄，实际睡眠约 6–25 ms，短于调用方指定的 1000 ms 或无限超时。

Release 1000243 的诊断会关联跨线程同步消息的发送、接收和回调内等待。一次采样中，COM 辅助进程向桌面发送 `0x0418` 后用时 14.4 ms。桌面线程在约 0.05 ms 后开始分发，其中 12.8 ms 用于回调内的消息和对象等待。Explorer 窗口线程的同类消息用时 7.5 ms，其中接收方在同一服务内用时 6.8 ms。

关闭服务诊断和 CPU 采样，1000243 的三次首窗为 1.27、1.69 和 1.56 秒。「此电脑」到两条容量条出现，首次测得 0.743–0.752 秒，随后三次为 0.438–0.539 秒。

1000243 的另一次鸿蒙硬件采样使用 `hiperf record -e hw-cpu-cycles,hw-instructions -f 997 -s fp --clockid realtime`，以启动日志截取三个关键线程各自的阶段。按周期采样权重估算，COM 辅助进程、Explorer 加载线程和窗口线程的内核态占比分别约为 76%、73% 和 51%。将内核样本的用户态调用点对照签名包对应的原生库，主要开销集中在未命中模板的映像布局和 `pread`、继承映像的 `mremap`，以及改变页面权限的 `mprotect`。这些比例来自平板上的单次硬件采样。

Release 1000245 默认允许 ARM64 系统 DLL 直接使用继承模板的地址。仅在调用方未指定地址、映像支持重定位、首选地址已被客体使用，且模板地址满足客体范围与 64 KiB 对齐要求时接管映射。将 `trace.inplace-image-templates` 写为 `0`，重开 Windows 后可测量原迁移路径。

1000244 使用同一签名包和 Windows 安装交替测试，各四轮关闭详细诊断的样本中，原迁移路径的首窗中位数为 1.76 秒，原位映射为 1.66 秒，两组区间有重叠。详细样本中，COM 辅助进程和 Explorer 共 47 次直接接管模板，查找及迁移或接管的累计时间从约 46 ms 降至约 4 ms。在另一次对应的硬件采样中，三个阶段的模板迁移调用点均未出现采样。COM 辅助进程的 `shell32.dll` 在两轮详细采样中各有三个映像视图，首个命中模板，后两次展开合计用时约 34–42 ms。

1000245 默认配置的一次真机复测中，关闭服务诊断的首窗为 1.52 秒，「此电脑」首次显示两条容量条为 0.794–0.803 秒，随后三次为 0.493–0.610 秒。

在 Windows 的「运行」中打开下列探针，可校验零超时、线程消息、事件唤醒、同时等待消息和事件，以及自动重置事件是否被正确消费。结果写入 C 盘的 `MessageWaitProbe.txt`。

```bash
zig c++ -target aarch64-windows-gnu -O2 -Wl,--subsystem,windows \
  tests/message-wait.cpp -o MessageWaitProbe.exe -luser32
```

使用 Linux 的 fork 和映射接口可以复测模板命中、原位映射、写时复制、段范围不匹配和源文件更新。先运行 `scripts/prepare-pocketnt.sh` 生成 PocketNT 源码。

```bash
src=out/pocketnt-source/kernel/src
g++ -std=c++20 -D__OHOS__ -O2 -ffunction-sections -fdata-sections -Wl,--gc-sections -pthread \
  -I "$src" tests/image-template-host.cpp "$src/image_template.cpp" "$src/vm.cpp" "$src/oldlinux.cpp" \
  -o out/image-template-host
out/image-template-host
```

两台设备运行相同的 ARM64 客体探针。SLG-W10 的 `DIC=0`，YLE-W09 的 `DIC=1`。这一差异对应首次映像映射时显式指令缓存失效的成本。对照中的 Explorer 指令缓存同步累计为鸿蒙约 77 ms、Android 不到 0.1 ms。进入稳定区间后，整数循环约为 20 和 25 ms，64 KiB 依赖读取循环约为 10.6 和 6.3 ms。探针结果写入 C 盘的 `ExplorerCpu.txt`。 [Arm 指令缓存同步](https://developer.arm.com/community/arm-community-blogs/b/architectures-and-processors-blog/posts/caches-self-modifying-code-implementing-clear-cache)

```bash
zig c++ -target aarch64-windows-gnu -O2 -s -Wl,--subsystem,windows \
  tests/explorer-cpu.cpp -o ExplorerCpu.exe
```

Release 1000201 把已读注册表父键的子键名称存放在连续缓冲区，打开或枚举到某个子键时才为它分配对象。平板上四次新进程样本中，首次打开包含 6714 个子键的 CLSID 中位数从 2.29 ms 降到 1.47 ms，包含 25487 个子键的 Interface 从 7.98 ms 降到 5.77 ms。Android 对照中位数分别为 1.59 ms 和 5.54 ms。两边的子键数量、枚举顺序及忽略大小写的查找均通过回归。

在 Windows 中运行以下探针，每个进程向 C 盘的 `RegistryChildren.txt` 追加一组首开和枚举结果。跨进程重命名和日志回放由 `tests/registry-replay.cpp` 覆盖。关闭映像复用后的三次 Explorer 冷启动分别为 1.83、1.63、1.66 秒，开启复用后的两次分别为 1.97、1.91 秒。同版本首次打开「此电脑」到盘符可见为 0.82–0.83 秒。

```bash
zig c++ -target aarch64-windows-gnu -O2 -s -Wl,--subsystem,windows \
  tests/registry-children.cpp -o RegistryChildren.exe -ladvapi32
```

Release 1000202 的同包交替试验把 Explorer 启动时的异常分发从约 4490 次降到约 1820 次，两组三次首窗耗时的中位数均约为 1.75 秒。后续发布版沿用原有直调范围。

Release 1000204 批量读取宿主目录，并以文件原名建立 ASCII 大小写不敏感的索引。文件属性查询复用路径解析时取得的元数据。在同一平板上，COM 辅助进程和 Explorer 首次读取 System32 的四条记录为 9.9–11.4 ms，1000203 的兼容读取记录为 15.7–16.8 ms。将 `trace.dir-batch` 写为 `0` 后重开 Windows，可在当前版本中对照 libc 读取方式。四次常规采集的 Explorer 首窗为 1.71–2.01 秒。关闭详细诊断后，首次打开「此电脑」到盘符显示为 0.83–0.84 秒。

开启 `trace.startup-services` 可记录本地 RPC 同步回复，以及客体入口和窗口检查点的资源计数。同一轮中，平板从 COM 辅助进程恢复到请求创建 Explorer 为 199–222 ms，从 Explorer 恢复到创建窗口为 421–491 ms。Android 的单次对照分别约为 74 和 170 ms。Explorer 从恢复到建窗期间，达到记录阈值的同步 RPC 等待在平板上占 22–26 ms，Android 约 7 ms。平板窗口线程的 `getrusage` 与阶段 CPU 时钟读数有差异，报告会显示该情况。

Release 1000205 将连续的 32 位 DIB 像素按行复制，并让窗口主题的九宫格绘制复用 GDI 的向量化 alpha 混合。相同 Pad 上，64 次主题绘制的七组中位数从 223.4 ms 降到 25.3 ms。裁剪边界、alpha 通道和正反行序的像素验证均通过。

```bash
zig c++ -target aarch64-windows-gnu -O2 -s -Wl,--subsystem,windows \
  tests/gdi-theme.cpp -o GdiTheme.exe -lgdi32
```

在 Windows 中运行 `GdiTheme.exe`，从 C 盘的 `GdiTheme.txt` 读取结果。完整冷启动在相同条件下三次为 1.80–1.87 秒。关闭详细诊断后，「此电脑」首次显示两个容量条约 0.84 秒，后三次约 0.53–0.59 秒。Android 单轮首次约 0.52 秒，后三次约 0.43–0.56 秒。局部的绘制收益在这几次完整操作中没有形成明显的总耗时差异。

一次关闭详细诊断的调度对照中，Pad 与 Android 的首窗用时分别为 1.88 和 0.86 秒。以下数字只计算各阶段对应线程的调度时间，单位为毫秒。

| 线程和阶段 | Pad 执行 | Android 执行 | Pad 排队 | Android 排队 | Pad 阻塞 | Android 阻塞 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| COM 辅助进程主线程至 Explorer 创建请求 | 137 | 44 | 1 | <1 | 78 | 17 |
| Explorer 加载线程至建窗 | 308 | 90 | 10 | 4 | 223 | 70 |
| Explorer 窗口线程至首窗可见 | 688 | 312 | 12 | 4 | 95 | 64 |

同一对照中，Explorer 恢复后至建窗有映像映射正在进行的时间分别为 252 和 81 ms。这个区间合并了多个线程重叠的映射，按实际经过时间计入加载阶段。

保留 `-O2` 的 ThinLTO 对照使用相同代码和 Windows 安装。启用 ThinLTO 的 1000206 和 1000208 各测三次，中位数分别为 1.62 和 1.90 秒，期间关闭 ThinLTO 的 1000207 三次中位数为 1.65 秒。1000209 沿用常规 Release 构建。

首次导航的调度对照中，1000209 的「此电脑」约 0.91 秒显示容量条，Android 约 0.49 秒。两边的 Explorer 界面线程分别执行约 443 和 291 ms、排队 24 和 10 ms、阻塞 444 和 187 ms。另两轮开启服务诊断的样本中，Pad 在点击后 107–311 ms 连续出现八次约 25 ms 的 `NtUserMsgWaitForMultipleObjectsEx`，Android 在点击后 70–145 ms 连续出现三次。

这组消息等待与 Explorer 工作线程首次连接 `wkssvc` 重叠。两边都通过 `sc.exe` 请求 Windows 服务控制管理器启动 Workstation。同一加载路径上的 `NtCreateFile` 在 Pad 样本中耗时约 171 ms，Android 约 76 ms。Release 1000210 由开始监听的命名管道通知同一会话的等待进程，替换 Workstation 管道启动时每 15 ms 的探测。开启诊断的另一轮中，`workstation-pipe` 记录约 183 ms，其中线程 CPU 约 0.5 ms。服务仍按需启动。

Release 1000211 在同一包内交替用标量和向量读取连续的 PE 段。关闭向量读取的两次首窗为 1.83、1.91 秒，开启的两次为 1.78、1.92 秒。后续 Release 沿用标量读取。

Release 1000212 的 ARM64 原生直调直接把寄存器写入分发使用的上下文。寄存器探针用两种直调路径核对栈、标志和不同的 FPCR、FPSR 值。设备通过 ARM64 的 1024 次挂起与恢复、x64 窗口回调、x86 子进程和跨进程命名管道检查。三次 Explorer 首窗为 1.76–1.85 秒。「此电脑」首次显示容量条约 0.86 秒，随后三次均在 0.55–0.57 秒内显示。

保留管道通知进行直调对照。旧入口的 1000213 三次首窗中位数为 1.85 秒，共用上下文的 1000212 和 1000214 各三次中位数为 1.78 和 1.82 秒，两组样本区间重叠。同一探针进入稳定段后，`NtQueryInformationProcess` 由每次 0.163–0.165 µs 降至 0.152–0.153 µs。

1000215 保留管道已存在但繁忙时的返回行为。签名包的单次复测中，Explorer 首窗为 1.75 秒，「此电脑」首次显示容量条约 0.74 秒，随后三次为 0.55–0.60 秒，跨进程管道读写通过。

1000216 的分段采样中，处理器注册表和用户目录初始化每个进程合计约 1 ms。1000217 的共享目录索引实验消除了 Explorer 和 COM 辅助进程合计约 23 ms 的 `System32` 扫描。关闭详细诊断的交替样本中，使用原索引的三次首窗中位数为 1.77 秒，共享索引组为 1.86 秒。1000218 沿用原来的进程内索引。

开启启动服务诊断后，可以用新会话的 `session.log`、启动输入记录和容量条探针输出对齐 Workstation 的请求、进程启动和监听时间。可同时传入 `--scheduler-trace`，按相同的点击和容量条时刻统计界面线程调度时间。

```bash
python3 tests/explorer-startup.py "$SESSION_LOG" "$CAPTURE_TIMELINE" \
  --navigation-log "$NAVIGATION_LOG"
```

1000218 与同步埋点的 Android 对照包使用同一 Windows 11 25H2 ARM64 安装内容。以下是一组开启服务诊断的配对样本，单位为毫秒。

| 阶段 | 鸿蒙 | Android |
| --- | ---: | ---: |
| Enter 到资源管理器首窗可见 | 1793 | 815 |
| Explorer 恢复运行到创建窗口 | 466 | 141 |
| 上一段中映像映射覆盖的时间 | 194 | 63 |
| 点击「此电脑」到两条容量条检出 | 848 | 561 |
| 点击到 Explorer 请求 Workstation 管道 | 129 | 70 |
| Workstation 管道打开耗时 | 134 | 75 |
| 其中会话宿主启动 `sc.exe` 的调用 | 10.0 | 0.6 |

两边的 Workstation 都由实际 Windows 服务控制管理器按需启动。该轮从 `sc.exe` 开始映射到 Windows 服务宿主开始映射 `wkssvc.dll`，鸿蒙用时约 62 ms，Android 约 28 ms。管道开始监听后，鸿蒙客户端在 1 ms 内收到通知并完成连接。

1000219 在注册表日志回放中复用 UTF-16 路径和值名缓冲区，并通过字节拷贝读取可能未对齐的字段。跨进程注册表探针通过。两次关闭详细诊断的 Explorer 首窗分别为 1.83 和 1.95 秒，日志回放阶段的 CPU 时间仍在相邻版本样本的波动范围内。

运行目录探针可复测跨批次枚举、创建、改名和删除，以及带中文文件名的大小写不敏感查找。探针在 Windows 临时目录创建 1501 项，完成后清理这些条目，并把结果写到 C 盘的 `DirectoryEnumeration.txt`。

```bash
zig c++ -target aarch64-windows-gnu -O2 -s -Wl,--subsystem,windows \
  tests/directory-enumeration.cpp -o DirectoryEnumeration.exe
```

在同一实验构建中，串行读取和缓存同步的两次冷启动为 1.75 和 2.02 秒，并行读取以及并行读取加缓存同步的样本分别为 1.96 和 1.91 秒。新进程写入 8 MiB 已分配内存的拷贝中位数为鸿蒙 0.43 ms、Android 0.35 ms。换成尚未触及的匿名页后为 4.29 和 1.71 ms。同一 Windows 文件读入新页的中位数为 6.58 和 2.84 ms，读入已分配页为 1.71 和 0.99 ms。

在两台设备的同一 Windows 镜像中运行下列探针，结果写入 C 盘的 `PeIoProbe.txt`。探针以 `shell32.dll` 为输入，重复读取相同的 8 MiB，并核对每次读到的内容。

```bash
zig c++ -target aarch64-windows-gnu -std=c++20 -O2 -Wl,--subsystem,windows \
  tests/explorer-image-io.cpp -o PeIoProbe.exe
```

在 Windows 的「运行」中打开下列探针。探针用两个进程验证临时注册表键的写入、删除值、改名和同名重建，结果写入 `C:\RegistryReplayProbe.txt`。

```bash
zig c++ -target aarch64-windows-gnu -std=c++20 -O2 -municode -Wl,--subsystem,windows \
  tests/registry-replay.cpp -o RegistryReplayProbe.exe -ladvapi32
```

开发验收使用应用私有目录中的 `install.log`、`session.log` 和 `graphics.log`。原生图形探针通过 HarmonyOS Create IPC 子进程查询 Vulkan 驱动与外部内存，并运行 PocketNT 的宿主渲染探针。SLG-W10 在此进程中枚举到 Vulkan 1.3.309 的 Maleoon 920。实验图形通道保留 PocketNT 原有图形协议，通过鸿蒙 NativeBuffer 共享数据。真机已验证 Direct3D 11 硬件和 WARP 的绘制、像素读回和窗口上屏。系统自带的 OpenGL 1.1 测试通过，应用可另外使用 Mesa llvmpipe 测试现代 OpenGL。 [鸿蒙 Vulkan 外部内存接口](https://developer.huawei.com/consumer/cn/doc/harmonyos-references/vulkan-oh-external-memory-guidelines/)

上架验证使用平行窗的包名和发布签名，确认客体代码执行所需的权限和坚盾守护模式下的应用行为。 [华为受限开放权限](https://developer.huawei.com/consumer/cn/doc/HarmonyOS-Guides/restricted-permissions/)

## 实现与验证

- 主应用通过 HarmonyOS Native Child Process 启动 NT 会话。在初始化共享 NT 状态前，会话创建一个 zygote。每个 Windows 程序由 zygote `fork`，在子进程恢复共享会话和程序的文件描述符后，直接进入 PocketNT。命令行入口也使用这条 Windows 子进程启动路径。 [HarmonyOS Native Child Process API](https://developer.huawei.com/consumer/cn/doc/harmonyOS-references/capi-native-child-process-h/)
- HarmonyOS 版本在客体内存中将 `ntdll.dll` 和 `win32u.dll` 的 ARM64 NT 调用桩转换为 UDF 指令。异常处理器核对已登记的地址和指令，再调度原来的 NT 服务。Windows 文件保持原样。
- 32 位 x86 进程使用 64 位 `win32u.dll` 的服务号表。鸿蒙内核单独处理 `wow64win.dll` 中的 ARM64 Win32k 调用桩，并从 `SysWOW64` 为 32 位应用加载图形 DLL。
- Windows CRT 的 `CurrentEL` 探测按 EL0 应答。Win32k 服务在 HarmonyOS 信号处理程序返回后切到独立栈执行，避免 Windows 窗口回调跨过宿主的信号链。回调结束后由宿主信号把 ARM64 寄存器和浮点状态交还给客体。
- Windows 进程之间用 PocketNT 的会话内 RPC 读取和写入客体内存。目标进程核对请求来源、地址范围和页面保护，随后复制自己的内存。SLG-W10 上已验证 `services.exe` 能启动 RPCSS，客体能注册 `\RPC Control\epmapper`。
- PocketNT 通过 Unix socket 和共享内存交付画面。平行窗按 NativeBuffer 序列号记录每个上屏缓冲已包含的桌面帧，分别复制此后的变化区域。新缓冲、分辨率变化或历史不足时复制整帧。Win32k 写入期间延后准备缓冲区，复制过程中发生并发写入则放弃该缓冲区。 [HarmonyOS XComponent 原生渲染](https://developer.huawei.com/consumer/en/doc/harmonyos-guides-V13/napi-xcomponent-guidelines-V13/) [HarmonyOS NativeBuffer](https://developer.huawei.com/consumer/en/doc/doccenter-capabilities/native-buffer-guidelines/)

构建机的冒烟测试需要 `qemu-system-aarch64`、`cpio` 以及支持 QEMU `virt` 的 4 KiB 页 ARM64 Linux 内核。测试会从原始汇编生成自己的 PE 夹具，无需 Windows 镜像。将 `ARM64_KERNEL` 设为内核文件的路径。可使用 [Debian ARM64 netboot 内核](https://deb.debian.org/debian/dists/trixie/main/installer-arm64/current/images/netboot/debian-installer/arm64/linux)。

```bash
scripts/build-native.sh
source scripts/environment.sh
python3 tests/smoke.py --kernel "${ARM64_KERNEL:?}"
```

测试覆盖独立入口和会话启动两条路径，校验 `CurrentEL` 探测、NT 服务返回到宿主的退出码，以及会话 socket 传出的帧缓冲描述符和头部。

对已有的英文 ARM64 精简 Windows 根目录，将 `WINDOWS_ROOT` 设为该目录并追加 `--windows-root "$WINDOWS_ROOT"`。这一档从同一个会话入口启动原版 `winver.exe`，并检查窗口协议报告的「About Windows」标题。用 PocketNT 的 `scripts/make_rootfs.py --small --lang en-US` 可以从自备介质生成该根目录。两档测试在构建机运行，真机验收另外检查签名安装、文件选择器导入和触控上屏。

### 桌面与图形真机回归

PocketNT v0.2.8 的签名 Release 1000251 在 SLG-W10 上覆盖安装并打开已有的简体中文 Windows 11。验证了全屏桌面、资源管理器「此电脑」的 C: 和 D:、D: 写入和刷盘读回、ARM64 消息等待、x64 线程和 x86 父子进程，以及 Maleoon 920 上的 D3D11 mipmap 像素读回和 Zink OpenGL 纹理绘制。构建机的 ARM64 冒烟测试还验证了 `fork` 出来的客体进程能加入映射到非默认地址的会话。

签名 Release 1000143 在 SLG-W10 上卸载旧 HAP 后全新安装，并重新导入来自微软简体中文 Windows 11 25H2 ARM64（26200.6584）的 WIM。用 32 位 Notepad++ 8.9.9 的 NSIS 安装器完成安装，从 D: 打开 UTF-8 文档，通过鸿蒙拼音输入「测试」并保存，从鸿蒙读回文件核对。Maleoon 920 上的 x86 Direct3D 11 硬件交换链、Zink OpenGL 4.0 绘制和像素读回也通过。 [Notepad++ 8.9.9 发布页](https://github.com/notepad-plus-plus/notepad-plus-plus/releases/tag/v8.9.9)

同一签名包也用省略 WOW64 的 25H2 WIM 单独导入了 ARM64 环境。通过「从原镜像补装 32 位应用组件」补齐文件后，同一份 x86 探针通过。提取器会拒绝为 25H2 系统补装来自 26H2 的组件。

```bash
zig c++ -target x86-windows-gnu -O2 tests/x86-probe.cpp -o ParallelWin-X86-Probe.exe -luser32
zig c++ -target x86-windows-gnu -std=c++20 -O2 tests/graphics.cpp -o ParallelWin-X86-Graphics.exe \
  -ld3d11 -lopengl32 -luser32 -lgdi32
```

从共享盘运行 `ParallelWin-X86-Probe.exe`，检查它能读取 x86 架构信息、创建线程、接收窗口回调并启动另一个 32 位进程。开启图形加速后，使用 `hardware-window` 和 `opengl-hardware` 参数运行 `ParallelWin-X86-Graphics.exe`，分别检查 Direct3D 11 换帧和 Zink 绘制上屏。

使用 Zig 构建 ARM64 和 x64 Windows 测试程序。程序源码和构建方式在仓库里，随包只交付运行时。

```bash
zig c++ -target aarch64-windows-gnu -std=c++20 -municode -DUNICODE -D_UNICODE \
  -Wl,--subsystem,windows -O2 tests/file-editor.cpp -o ParallelWin-File-Editor.exe -luser32 -lgdi32 -lshell32
zig c++ -target aarch64-windows-gnu -std=c++20 -O2 tests/graphics.cpp \
  -o ParallelWin-Graphics.exe -ld3d11 -lopengl32 -lgdi32 -luser32
zig c++ -target aarch64-windows-gnu -std=c++20 -O2 tests/gdi-dib.cpp \
  -o ParallelWin-DIB-Bench.exe -lgdi32
zig c++ -target aarch64-windows-gnu -O2 tests/sections.cpp -o ParallelWin-Sections.exe
zig c++ -target aarch64-windows-gnu -O2 tests/process-memory.cpp -o ParallelWin-Process-Memory.exe
zig c++ -target aarch64-windows-gnu -O2 tests/desktop-display.cpp -o ParallelWin-Display-Probe.exe -luser32 -lgdi32
zig c++ -target aarch64-windows-gnu -std=c++20 -O2 tests/desktop-motion.cpp \
  -o ParallelWin-Desktop-Motion.exe -luser32
zig c++ -target aarch64-windows-gnu -std=c++20 -O2 tests/explorer-drives.cpp \
  -o ParallelWin-Explorer-Drives.exe -lshell32 -lshlwapi -lole32 -luuid
zig c++ -target x86_64-windows-gnu -O2 tests/x64-probe.cpp -o ParallelWin-X64-Probe.exe
```

在 D 盘放入测试程序。给编辑器填写一个已有 UTF-8 文件的路径，使用「发送」输入中文，按 Ctrl+S 保存，再从鸿蒙读取同一个文件。SLG-W10 已使用 Notepad++ 8.9.9 ARM64 版打开、编辑和保存 E 盘 UTF-8 文件，并从鸿蒙读回核对。真机还验证了重启应用后恢复 E 盘授权，以及从 D 盘导出到鸿蒙「文档」。

用以下命令构建共享盘替换测试。运行时传入 E 盘中一个尚不存在的子目录路径。

```bash
for cpu in aarch64 x86_64; do
  zig c++ -target "$cpu-windows-gnu" -O2 -std=c++20 -municode tests/file-replacement.cpp \
    -o "ParallelWin-File-Replacement-$cpu.exe"
done
```

日志出现 `FILE_REPLACEMENT waiting for host save` 后，在鸿蒙端的对应目录创建 `close.txt` 和 `rename.txt`，两者内容均为 `new host document` 加一个 LF 换行，最后创建 `host.ready`。签名 Release 1000081 在 SLG-W10 上通过 ARM64 和 x64 测试。从鸿蒙读回两个新文件和临时文件替换保存的 `共享文档.txt`，内容均逐字节一致。同一版本的 x64 Notepad++ 也通过 E 盘中文文档的打开、鸿蒙拼音选词、Ctrl+S 保存和宿主读回。

用同一套 Zig 工具链构建带备份的保存探针。运行时传入所在盘中一个尚不存在的测试目录。检查日志中的 `FILE_SAVE_OK`，再核对 `Report.bak` 与 `report.txt` 分别保留了原始内容和修改后的内容。

```bash
for cpu in aarch64 x86_64; do
  zig c++ -target "$cpu-windows-gnu" -O2 -std=c++20 -municode tests/file-save.cpp \
    -o "ParallelWin-File-Save-$cpu.exe"
done
```

用以下命令构建并发追加测试。运行时传入一个尚不存在的文件路径。四个进程同时打开同一个文件，一半使用 `FILE_APPEND_DATA`，另一半用 `NtWriteFile` 指定文件末尾。日志应出现 `FILE_APPEND_OK`。探针逐条核对 4096 条记录的内容和顺序，并检查显式追加后的文件位置和后续定位写入。

```bash
for cpu in aarch64 x86_64; do
  zig c++ -target "$cpu-windows-gnu" -O2 -std=c++20 -municode tests/file-append.cpp \
    -o "ParallelWin-File-Append-$cpu.exe"
done
```

SLG-W10 的签名 Release 1000111 上，四个进程报告 4096 次追加成功，C 盘文件只保留了 3382 条记录。Release 1000113 使用宿主 `O_APPEND` 将查找文件末尾和写入合为一次操作。C 盘 ARM64、D 盘 x64，以及 E 盘 ARM64 和 x64 四组测试均完整保留了 4096 条记录。 [Windows NtWriteFile](https://learn.microsoft.com/windows-hardware/drivers/ddi/ntifs/nf-ntifs-ntwritefile) · [Linux O_APPEND](https://man7.org/linux/man-pages/man2/open.2.html)

用以下命令构建文件刷新探针。传入一个尚不存在的文件路径，检查 `FILE_FLUSH_OK`。探针验证 Win32 和 NT 刷新接口、只追加句柄、只读句柄和非法参数，并在关闭后重新打开文件核对内容。Windows 的数据刷新标志映射到宿主 `fdatasync`，完整刷新映射到 `fsync`。对于 Windows 要求只写回缓存的标志，宿主也会同步到存储。 [Windows NtFlushBuffersFileEx](https://learn.microsoft.com/windows-hardware/drivers/ddi/ntifs/nf-ntifs-ntflushbuffersfileex) · [Linux fsync 和 fdatasync](https://man7.org/linux/man-pages/man2/fsync.2.html)

```bash
for cpu in aarch64 x86_64; do
  zig c++ -target "$cpu-windows-gnu" -O2 -std=c++20 -municode tests/file-flush.cpp \
    -o "ParallelWin-File-Flush-$cpu.exe"
done
```

SLG-W10 上，签名 Release 1000113 对无效句柄和只读句柄误报刷新成功。Release 1000114 通过了 C 盘 ARM64、D 盘 x64 和 E 盘 ARM64 测试。C 盘测试从鸿蒙取回的数据共 24576 字节，内容逐字节一致。

给同一探针传入一个尚不存在的 `.db` 路径，可以用 Windows 自带的 SQLite 复测。探针使用 WAL 和 `synchronous=FULL`，提交 128 条 UTF-8 中文记录，回滚一次删除操作，截断 WAL 后重新打开数据库，核对完整性及记录内容。签名 Release 1000114 的 C 盘 ARM64 和 E 盘 x64 均报告 `SQLITE_FLUSH_OK`。从鸿蒙取回 C 盘数据库后，用宿主 SQLite 独立核对了全部 128 条记录。 [SQLite 同步模式](https://www.sqlite.org/pragma.html#pragma_synchronous)

在签名 Release 1000040 上，打开标准 Win32 编辑框或点击 x64 Notepad++ 编辑区时，SLG-W10 会自动显示鸿蒙软键盘。真机验证了拼音选词、退格、保存后读回 UTF-8，以及关闭文本窗口后收起键盘。

签名 Release 1000046 在 SLG-W10 上验证了双向剪贴板。从 x64 Notepad++ 复制 5649 字节的 UTF-8 文本到鸿蒙，改变 Windows 剪贴板后，从鸿蒙粘贴到另一份文档。保存的文件与原文逐字节一致，包含中文、换行、空行及反斜杠。 [鸿蒙粘贴控件](https://developer.huawei.com/consumer/cn/doc/harmonyos-guides/pastebutton)

签名 Release 1000048 验证了自动同步。x64 Notepad++ 的 Ctrl+C 将中文和路径写入鸿蒙剪贴板。取得本次前台授权后，在鸿蒙复制另一段文字，再用 Notepad++ 的 Ctrl+V 直接粘贴保存，读回内容与鸿蒙复制的原文逐字节一致。

签名 Release 1000052 在 SLG-W10 上验证了全屏粘贴按钮。在鸿蒙备忘录复制中文，切回 Windows 后点一次桌面工具旁的「粘贴」，内容写入 Win32 编辑器，保存读回与原文逐字节一致。Windows 复制的文本可直接粘贴到备忘录，切回 Windows 时桌面不会显示这份文本的粘贴按钮。

签名 Release 1000056 在 SLG-W10 上验证了主界面、更换镜像入口、文件管理和全屏工具栏。工具栏提供应用、文件和结束会话。Windows 编辑框仍会自动唤起鸿蒙输入法，长按桌面圆钮可打开手动输入。普通调试包可在 Windows 内直接复制和粘贴，也可将 Windows 文本自动复制到鸿蒙。

运行 `ParallelWin-X64-Probe.exe` 检查 AMD64 系统信息、x64 新线程和退出状态。SLG-W10 的签名 Release 1000033 上，测试程序自动加载镜像内的 Prism 并以状态 0 退出。SLG-W10 上的 x64 Notepad++ 8.9.9 也通过了 E 盘 UTF-8 文件的打开、中文输入、保存和宿主读回。 [Notepad++ 8.9.9 发布页](https://github.com/notepad-plus-plus/notepad-plus-plus/releases/tag/v8.9.9)

给图形测试程序传入 `opengl`、`opengl-modern`、`warp` 或 `hardware`，检查会话日志中的像素读回结果和退出状态。`warp-window` 和 `hardware-window` 使用各自的 Direct3D 交换链在桌面上显示绿色窗口。`hardware-msaa` 使用镜像内的 `d3dcompiler_47.dll` 编译着色器，逐个检查 RGBA8、BGRA8 和 BGRA8 sRGB 的采样数。用例开启深度模板缓冲，只写入一个颜色样本，再核对合成后的像素。`hardware`、`hardware-window` 和 `hardware-msaa` 需要开启实验图形通道。图形探针可在 Windows 会话外独立运行，日志中的 `PocketNT renderer status: 0` 表示宿主 Vulkan 绘制和读回已通过。

给 `ParallelWin-Sections.exe` 传入一个尚不存在的临时文件路径。SLG-W10 上已验证空文件映射返回 `0xc0000156`，超长只读映射返回 `0xc0000040`，可写映射把文件扩展到 16 KiB。

运行 `ParallelWin-Process-Memory.exe`，检查会话日志报告挂起子进程、跨页读写和句柄权限测试通过。测试还验证了跨越只读页面时仅写入前一页。

在已打开的资源管理器窗口中点击「此电脑」，记录点击到盘符和容量出现的时间。随后运行 `ParallelWin-Explorer-Drives.exe`，在会话日志中查看盘符、卷信息、可用空间和 Shell 文件夹枚举的单独耗时。测试 E 盘时，在挂载或取消共享目录后重新打开 Windows，并在相同镜像中重复这两项测量。

签名 Release 1000068 在 SLG-W10 的简体中文 25H2 镜像中首次切到「此电脑」时，盘符和容量约 2–3 秒后出现，挂载 E 盘的样本耗时相近。逐项查询盘符和卷信息在 0.22 ms 以内，Shell 枚举 C、D 盘约 198 ms，枚举 C、D、E 盘约 209 ms。两个样本中都观察到 Explorer 的 `INTENTAPI_UPDATE` 同步窗口消息，分别耗时 671 ms 和 584 ms，包含 Windows 窗口回调的执行时间。

需要统计整个界面切换期间的调用量时，在同一私有目录将 `trace.explorer` 写为 `1` 并重开 Windows。等资源管理器加载完当前页面，将文件改为 `2`。会话日志出现 `[profile]` 后开始点击，记录点击和盘符首次出现时的设备 Unix 毫秒时间戳，并导出日志中指明的 `explorer-*.trace`。分析脚本按线程统计开始于该区间的 NT 和 Win32k 调用，并计算落在区间内的分发耗时。独占耗时扣除同线程的嵌套调用，仍包含该调用执行的窗口回调和等待。信号投递和返回在分发前后发生。

Release 1000073 起，采样还记录两段 Win32k 切换耗时。入口从 SIGTRAP 处理器开始准备独立栈，到独立栈上开始分发。恢复从发出第二个信号，到信号处理器恢复客体寄存器。两段都是墙钟时间，包含其间的调度等待。最初的 SIGTRAP 投递和最后一次信号返回在采样点外。

```bash
python3 tests/explorer-syscalls.py "${EXPLORER_TRACE:?}" \
  --start-ms "${CLICK_MS:?}" --end-ms "${DRIVES_VISIBLE_MS:?}"
```

每个文件最多记录 131072 次调用。完成测试后将 `trace.explorer` 改为 `0` 并重新打开 Windows。

签名 Release 1000071 的一次 C、D 盘复测中，从点击到首次拍到盘符的采样窗口为 2.98 秒。Explorer 发起 46331 次调用，其中 27085 次经过 Win32k。最活跃的界面线程发起了 39969 次调用。扣除嵌套调用后，该线程的 `NtUserMessageCall` 累计约 818 ms，`NtGdiCreateDIBSection` 约 335 ms，共调用 208 次。采样窗口以设备截图时间为界，时间统计包含等待与 Windows 回调。

Release 1000072 在查找客体可用地址时，对按地址排序的宿主映射做二分查找。同一台 SLG-W10、同一镜像的对照中，首次拍到 C、D 盘符的时间为 2.21 秒，208 次 `NtGdiCreateDIBSection` 的累计耗时为 24 ms。运行 `ParallelWin-DIB-Bench.exe` 会在碎片化地址空间里测试每组 360 次匿名位图创建和删除，再检查指定偏移处的共享像素。真机上七组耗时的中位数从 182 ms 降到 31 ms，共享检查通过。

Release 1000073 的一次同机采样窗口为 2.86 秒。Explorer 界面线程上，记录完整的 30402 次 Win32k 切换中，进入独立栈累计约 57 ms，第二次信号恢复累计约 232 ms，两段合计中位数为每次 7.66 µs。

Release 1000078 起，分析脚本按消息编号和操作类型显示观察区间内完整的 `NtUserMessageCall`。`User lock` 统计取得窗口状态锁的耗时，`Wait` 统计等待接收线程回复期间的阻塞时间，`Callback` 统计进入 Windows 回调后到返回的时间。回调可继续调用 NT 和 Win32k，因此 `Nested` 已计入各阶段，父子消息行的耗时也可能重叠。

同一台 SLG-W10 的两次「此电脑」采样中，`INTENTAPI_UPDATE` 各出现两次，合计分别耗时 342 ms 和 363 ms，几乎全部在 Windows 回调期间。两组都没有等待接收线程回复，窗口锁耗时不足 0.01 ms。同一窗口线程的 `NtUserScrollWindowEx` 两组累计约 34–37 ms。

Release 1000079 将窗口滚动需要的旧像素改为按行读取。构建并运行以下程序可验证水平、垂直和斜向滚动，检查裁剪范围内外的像素，再测量 1280×720 窗口的滚动耗时。

```bash
zig c++ -target aarch64-windows-gnu -O2 -std=c++20 tests/scroll-window.cpp \
  -o ParallelWin-Scroll-Window.exe -luser32 -lgdi32
```

SLG-W10 上的签名 Release 1000078 和 1000079 均通过像素检查。七组各 96 次滚动的中位耗时从 117.8 ms 降至 32.4 ms。Release 1000079 的一次「此电脑」采样中，界面线程的 81 次 `NtUserScrollWindowEx` 合计约 14 ms。各版本首次拍到盘符的时间差小于截图采样间隔。

平行窗默认直调 `NtUserGetProp` 和 `NtUserGetAncestor` 的原生 ARM64 导出。汇编入口核对线程身份，切换到有保护页的宿主栈，并用宿主的 x18 调用 C++。用户锁忙、线程控制请求待处理或入口栈尚未注册时，查询走原有的断点分发。x64 和开启逐调用日志、延迟追踪、调用计数或像素监视的会话也走断点分发。调试时，可把应用私有目录的 `trace.win32k-direct` 写为 `0` 并重开 Windows 来关闭直调，清空该文件后恢复默认。 [Windows ARM64 ABI](https://learn.microsoft.com/cpp/build/arm64-windows-abi-conventions)

原生 ARM64 的零超时非警报事件等待、`NtQueryKey` 和 `NtQueryValueKey` 的已加载键查询也使用同一个入口。快路径只尝试获取锁，检查调用参数和客体缓冲区。阻塞或警报等待、需要同步注册表日志、键尚未加载和访存检查失败时，进入原有断点分发。把应用私有目录的 `trace.nt-direct` 写为 `0` 并重开 Windows，可以对照这三项 NT 调用的直接分发。

```bash
zig c++ -target aarch64-windows-gnu -std=c++20 -O2 tests/win32k-leaf.cpp tests/win32k-leaf-arm64.S \
  -o ParallelWin-Win32k-ARM64.exe -luser32
zig c++ -target x86_64-windows-gnu -std=c++20 -O2 tests/win32k-leaf.cpp \
  -o ParallelWin-Win32k-X64.exe -luser32
```

同一台设备用开关开启和关闭各运行一遍。ARM64 测试核对寄存器、栈、嵌套窗口回调及并发查询时的挂起与恢复。传入 `thread-stress` 可用 8 个工作线程重复 1024 次，每次核对挂起上下文的栈地址并等待恢复后的下一次查询。x64 测试核对嵌套窗口回调和并发查询。完成后恢复原调试设置并重开 Windows。

Release 1000075 在 SLG-W10 上开启直调后，两项 ARM64 查询的微基准中位数从每次约 41 µs 降到约 0.2 µs，ARM64 回归通过，会话日志也确认了窗口回调内的直调。相同构建下，「此电脑」首次拍到盘符的单次样本从 2.94 秒变为 2.33 秒，差值约为一帧截图采样间隔。Release 1000074 的 x64 普通窗口回调和并发查询通过，额外的 `thread-control` 压力用例在关闭直调时已触发 fast-fail，退出码为 `0xc0000409`。

需要更精细地对照「此电脑」导航时，可以构建一个读取 Windows 已合成画面的探针。

```bash
zig c++ -target aarch64-windows-gnu -O2 -std=c++20 -Wl,--subsystem,windows tests/explorer-navigation.cpp \
  -o ParallelWin-Explorer-Navigation.exe -luser32 -lgdi32
```

在同一分辨率下将资源管理器的回收站窗口最大化。先确认「此电脑」左侧入口、顶部返回按钮和 C、D 盘蓝色容量条的位置，再回到回收站。在「运行」中打开探针并传入一个逗号分隔的参数，顺序为入口 X、入口 Y、返回 X、返回 Y、第一条容量条 X、第二条容量条 X、两条容量条共用的 Y、重复次数。探针等资源管理器回到前台，从点击开始计时，检测两条容量条出现后返回回收站。在 `C:\ExplorerNavigation.txt` 中，`EXPLORER_NAV` 的两个时间值给出最后一次未检出到首次检出的区间，测量终点在 Windows 合成画面，鸿蒙屏幕的最终刷新发生在后续。

`input_unix_ns` 和 `bars_unix_ns` 记录点击和首次读到两条容量条的时间。用 `--clockid realtime` 录制 CPU 样本可按这两个时间截取 Explorer 的导航工作。性能对比使用关闭采样时的区间。

比较直调开关时，将 `trace.explorer` 和 `trace.latency` 置为 `0`。按 `0,1,1,0,1,0,0,1` 的顺序设置 `trace.win32k-direct`，每次改动后重开 Windows。等回收站窗口绘制稳定后运行探针，每次测量四次导航，将第一次和后三次分别统计。确认开启组日志里有 `direct ARM64 leaf dispatch active in a window callback`，然后恢复原调试设置。SLG-W10 的 2800×1840 桌面上，本轮探针参数为 `175,1402,50,415,675,1300,611,4`。

签名 Release 1000092 在 SLG-W10 的简体中文 25H2 镜像上完成了 8 次会话、32 次导航，检测区间宽度的中位数为 9.2 ms。开启两项 ARM64 直调后，每次会话的首次导航中位数从 2.26 秒降至 1.96 秒，四对样本各缩短约 0.14–0.37 秒。会话内重复导航的中位数从 2.74 秒降至 2.36 秒，关闭组范围为 2.22–4.12 秒，开启组范围为 2.07–2.70 秒。

签名 Release 1000094 默认启用这两项查询的 ARM64 直调。SLG-W10 上通过了 1024 次挂起和恢复、x64 窗口回调和并发查询，以及三次「此电脑」导航。首次出现 C、D 盘容量条约耗时 2.00 秒。原版记事本从 D 盘打开 UTF-8 文件，通过鸿蒙拼音输入「测试」，按 Ctrl+S 保存并重新打开，宿主读回内容逐字节一致。开启逐调用日志后，两项查询均出现在普通分发的日志中。将直调开关显式设为 `0` 后，ARM64 探针也通过了回调、寄存器和线程控制测试。

Release 1000163 启用 `trace.native-direct` 与启动诊断后，SLG-W10 上重复四次「此电脑」导航，出现 C、D 盘容量条用时 0.74–0.89 秒。相同 Windows 11 25H2 镜像、240 DPI、C 和 D 盘的 Android 对照包重复四次测得 0.32–0.50 秒。这个对照覆盖已打开的窗口内导航。

在新会话中首次打开「此电脑」时，Release 1000168 的容量条出现在点击后 10.19–11.78 秒的截图区间。Explorer 为打开 Workstation 服务的命名管道进入了一次 9.53 秒的 `NtCreateFile`。服务已开始监听，但系统拒绝查询会话内存描述符的 inode 后，客户端和服务端分别用了各自的 PID 生成管道地址。

Release 1000169 用已有的共享会话 ID 为命名管道命名。相同流程中，这次打开用时 0.17 秒，两条容量条出现在 0.59–2.20 秒的截图区间。Android 对照样本为 0.31–0.95 秒。测试打开相同的 C、D 盘布局，鸿蒙的 D 盘为下载目录，Android 的 D 盘为对照包私有目录。

Release 1000181 在一次新会话打开资源管理器后，用 `ExplorerNavigation.exe` 测得首次出现两条容量条的区间为 1.015–1.025 秒，随后三次点击为 0.722–0.747 秒。这个时钟从点击「此电脑」开始计时，以 Windows 合成画面中的两条容量条为终点。

Release 1000188 在同一平板上首次测得 0.982–0.991 秒，随后三次为 0.542–0.569 秒。使用了同一套 C、D 盘、显示分辨率及探针坐标。

Release 1000190 在同一流程中首次测得 0.879–0.888 秒，随后三次为 0.505–0.652 秒。

Release 1000192 在首次导航中测得 0.948–0.957 秒，后三次为 0.515–0.556 秒。Android 对照包在新会话中用同一客体探针测得首次 0.548–0.557 秒，后三次为 0.454–0.552 秒。两边均为 240 DPI，鸿蒙桌面为 2800×1840，Android 为 3000×1920。

Release 1000195 在关闭 CPU 采样的新会话中首次测得 0.854–0.863 秒，重复三次为 0.482–0.568 秒。此前 Release 1000194 的首次导航采样显示，宿主仍在进行 GDI AlphaBlend、PE 映射和系统调用分发，客体仍在运行 `UIRibbon.dll`、`windows.storage.dll` 和 `combase.dll`。

Release 1000197 对符合条件的连续 DIB 像素使用 ARM64 向量混合。32 次 800×520 位图混合的五组中位数从 144.34 ms 降到 12.70 ms。探针校验了不同全局透明度、逐像素透明度、裁剪及缩放的结果。本版「此电脑」首次出现容量条用时 0.888–0.897 秒，后三次为 0.514–0.546 秒。

Release 1000199 同一流程首次用时 0.886–0.894 秒，后三次为 0.536–0.605 秒。

```bash
zig c++ -target aarch64-windows-gnu -std=c++20 -O2 -Wl,--subsystem,windows \
  tests/gdi-alpha-blend.cpp -o GdiAlphaBlendProbe.exe -lmsimg32 -lgdi32
```

跨进程管道可用下列探针复测。在 Windows 的「运行」中打开生成的程序，检查 `C:\NamedPipeProbe.txt` 中的 `PIPE PASS`。

```bash
zig c++ -target aarch64-windows-gnu -std=c++20 -O2 -municode -Wl,--subsystem,windows \
  tests/named-pipe.cpp -o NamedPipeProbe.exe
```

运行 `ParallelWin-Display-Probe.exe`，调整宿主窗口尺寸、点击测试窗口，再用鸿蒙输入法发送文字。日志记录 `WM_DISPLAYCHANGE`、Windows 屏幕尺寸、触控坐标和收到的 Unicode 字符。SLG-W10 在全屏时为 2800×1840、240 DPI。Release 1000037 也验证了从 2740×1176 的管理界面切回全屏时，正在运行的程序能收到分辨率更新。客体每边最多 3840 像素，超过时等比缩放。会话启动时按鸿蒙界面的像素比例选择 Windows DPI。

运行 `ParallelWin-Desktop-Motion.exe`，观察窗口移动、文本滚动以及最小化、还原后的画面。在应用私有目录将 `trace.display` 写为 `1` 统计局部复制，写为 `2` 统计整帧对照。每次修改后重开 Windows，结束会话时从 `display.log` 读取上屏帧数和复制字节数。将文件改为 `0` 可关闭统计。Release 1000076 在 SLG-W10 的 2800×1840 全屏桌面上，285 帧中有 264 帧使用了局部复制，平均每帧复制约 2.76 MiB。相同用例的整帧对照平均每帧复制 19.65 MiB。窗口关闭后，移动区域的截图与测试前逐像素一致。

前台全屏桌面通过本地套接字接收 Win32k 的帧更新。宿主收到更新后准备一个原生窗口缓冲区，由 HarmonyOS DisplaySync 在下一次刷新时提交，期望频率为 60 Hz。连续两次检查没有待提交的帧后停止帧回调。窗口缓冲区只补写自上次使用以来的变化区域，分离的区域分别复制。遇到 Win32k 正在写入像素时等下一帧，复制期间遇到并发写入则放弃该缓冲区。开始菜单在滑入期间复用已绘制的位图，内容变化时重新绘制，动画结束或菜单关闭时释放位图。 [HarmonyOS DisplaySync](https://developer.huawei.com/consumer/cn/doc/harmonyos-references/js-apis-graphics-displaysync/)

将 `trace.display` 写为 `3` 并重开 Windows，可在 `display.log` 查看触点、缓冲区提交时间和 Windows 帧序号。等到桌面稳定后，反复点开开始菜单，每次等动画结束后点击菜单区域外的桌面关闭。日志中的 `submit_us` 统计准备和提交缓冲区的耗时，`queue_us` 统计缓冲区准备好后等待提交的时间，`reason` 和 `regions` 记录复制原因和区域数量。日志记录到鸿蒙显示缓冲区提交，屏幕实际刷新发生在后续。

SLG-W10 在 2800×1840、240 DPI 全屏下，用上一版代码重建的签名包 1000139 和按需刷新版 1000140 各测试 13 轮。统计第 3 至 13 轮点击开始按钮后 650 ms 内的提交，达到或超过一整帧的复制分别为 58/74 和 11/66，平均每次提交的复制量由 18.75 MiB 降到 14.70 MiB。相邻提交间隔的中位数约为 17 ms，首帧耗时分别为 138 ms 和 127 ms，末帧耗时分别为 255 ms 和 253 ms。按需刷新版在一段 9.5 秒无新帧的区间内只进行了 5 次帧检查，包含静止时的收尾检查和下一次提交。

Release 1000076 在 Maleoon 920 上验证了 x64 Direct3D 11 硬件交换链上屏，以及 ARM64 OpenGL 3.2 的 Zink 绘制、像素读回和上屏。OpenGL 交换缓冲测试完成 120 帧交替绘制，并在窗口改变尺寸后通过像素核对。

在全屏下点击两个相隔较远的位置，再拖动一次。探针的 `preceding move matched` 表示 Windows 在按钮消息前已收到同一坐标的移动消息。Release 1000050 在 SLG-W10 验证了点击和拖动的消息顺序，拖动时移动消息保留左键按住的状态。x64 Dear ImGui 示例也在全屏下验证了从窗口空白处直接点按钮，每次点击计数增加一次。 [Win32 鼠标移动消息](https://learn.microsoft.com/windows/win32/inputdev/wm-mousemove)

Release 1000083 将鼠标的后退和前进键送入 Win32 的 XBUTTON 消息路径。应用交给默认窗口过程处理时，Windows 会收到对应的导航命令。滚轮只转发轴更新，手势结束时携带的上一次增量会被忽略。 [鼠标侧键消息](https://learn.microsoft.com/windows/win32/inputdev/wm-xbuttonup) · [Win32 导航命令](https://learn.microsoft.com/windows/win32/inputdev/wm-appcommand)

```bash
zig c++ -target aarch64-windows-gnu -O2 -std=c++20 tests/desktop-pointer.cpp \
  -o ParallelWin-Desktop-Pointer.exe -luser32 -lgdi32
```

在平行窗内运行探针，分别在窗口内容区和标题栏操作鼠标。SLG-W10 上通过鸿蒙 `uinput` 验证了悬停、移出、右键、中键、滚轮方向和两个侧键。探针收到客户端与标题栏的侧键消息，并在释放后收到鼠标来源的导航命令。相同版本的资源管理器用后退侧键从「此电脑」返回「回收站」，再用前进侧键进入「此电脑」。

Release 1000085 在 SLG-W10 上用触控输入验证了轻点、双击、左键拖动和长按松手右键。长按探针窗口时会收到右键按下、释放和上下文菜单消息。长按桌面回收站可以打开 Windows 菜单。识别为触控笔的事件在笔尖落下时发送按钮按下。

签名 Release 1000145 在 SLG-W10 上验证了新版首页、简体中文 ARM64 WIM 的版本预览、全屏桌面和从悬浮菜单正常关机。启用触控板模式后，桌面指针探针分别收到相对移动后同点的左右键、保持左键的拖动及释放、同一光标位置的纵向和横向滚轮消息。签名 Release 1000146 用悬浮菜单的「键盘」向 Windows「运行」输入 `notepad.exe`，启动了系统记事本。

Release 1000088 在 SLG-W10 上验证了记事本和资源管理器的双指上下滚动，以及记事本的鼠标滚轮。运行桌面输入探针可检查双指纵向和横向的滚轮方向，以及抬手时是否产生鼠标按键消息。窗口滚动探针的 ARM64 和 x64 版本均通过了两条标准滚动条的范围、页大小和位置检查，以及 Win32 Edit 控件的纵向和横向滚动检查。 [Win32 滚轮消息](https://learn.microsoft.com/windows/win32/inputdev/wm-mousewheel) · [Win32 滚动条查询](https://learn.microsoft.com/windows/win32/api/winuser/nf-winuser-getscrollinfo)

复测现代 OpenGL 时，将 [ApiTrace 提供的 Mesa llvmpipe 26.3.1 ARM64 构建](https://github.com/apitrace/build-mesa/releases/tag/26.3.1-1) 解压。`mesa-llvmpipe-arm64-26.3.1.7z` 的 SHA-256 为 `103a59b009cd2ec808cacadbeff6a0facde5235ec0f5162abe9ffb1a9bfb6539`。将 `ParallelWin-Graphics.exe` 与解压得到的 `opengl32.dll` 放在共享盘的同一目录，从 Windows 运行该程序并传入 `opengl-modern`。SLG-W10 上 Mesa 报告 OpenGL 4.6 核心上下文，GLSL 3.30 三角形的绘制和像素读回通过。llvmpipe 只随应用目录加载，用作 CPU 渲染的兼容基线。硬件 OpenGL 的性能另行验收。

### OpenGL 硬件加速验证

SLG-W10 的系统 EGL 未开放桌面 OpenGL。实验构建将 Mesa Zink 加入鸿蒙原生图形子进程，经 Maleoon 920 的 Vulkan 驱动运行桌面 OpenGL。原生图形探针直接测试宿主的上下文、着色器绘制和像素读回。检测报告 EGL 实际返回的版本。 [华为 OpenGL 接口](https://developer.huawei.com/consumer/cn/doc/harmonyOS-references/opengl/) [Mesa Zink](https://docs.mesa3d.org/drivers/zink.html)

额外使用 Meson、pkg-config、Bison、Flex、glslangValidator 和 Python Mako 构建 Zink 验证包。

```bash
scripts/build-zink.sh
SIGNING_PROFILE="${SIGNING_PROFILE:?}" ZINK_LIBS="$PWD/out/zink" scripts/build-signed-release.sh "${VERSION_CODE:?}"
```

构建脚本固定 Mesa 与 libdrm 的提交，应用 `graphics/mesa-ohos.patch`，并随验证包附上组件许可。

开启硬件加速后启动 Windows，从共享盘或 C 盘运行 `ParallelWin-Graphics.exe`，传入 `opengl-hardware`。桥接 DLL 通过 Win32k 将 WGL 和 OpenGL 请求送往 Create IPC 图形子进程。日志应报告 Zink 和 Maleoon 920，桌面窗口应显示红色背景和绿色三角形。需要单独测试某版桥接 DLL 时，可把 EXE 和 `out/guest/wgl/opengl32.dll` 放进共享盘的同一应用目录。

签名 Release 1000041 在 SLG-W10 上通过文件选择器导入了 ARM64 和 x64 测试程序，两者均加载了随包驱动并通过 `opengl-textured`。只导入 EXE 的 x64 Dear ImGui 示例也通过这条路径显示了窗口。一起导入测试程序和 llvmpipe 的 `opengl32.dll` 时，程序继续加载自己目录里的 DLL，像素读回通过。关闭硬件加速重启会话后，已配置的 ARM64 测试程序重新使用系统 OpenGL 1.1，绘制和像素读回均通过。

签名 Release 1000131 在 SLG-W10 上从 E 盘直接启动 ARM64 和 x64 的实例化探针，二者均通过了 Maleoon 920 上的绘制和像素读回。在 E 盘测试程序旁放入 llvmpipe 的 `opengl32.dll` 后，程序加载了该 DLL。关闭图形加速并重开会话后，E 盘测试程序使用系统 OpenGL 1.1 通过绘制和读回检查。

实验驱动覆盖窗口像素格式、上下文管理、着色器、2D 纹理、缓冲对象、索引绘制和离屏帧缓冲。离屏帧缓冲可挂载颜色和深度模板附件，支持多重采样后合成到单采样纹理。`SwapBuffers` 从窗口的默认帧缓冲读回像素到共享内存，由 Win32k 直接合成到窗口，并保留应用当前绑定的离屏帧缓冲。更完整的 OpenGL API 和真实应用兼容性仍需验收，Maleoon 916 仍待真机验证。 [OpenGL 帧缓冲绑定](https://docs.gl/gl4/glBindFramebuffer) [OpenGL 帧缓冲拷贝](https://docs.gl/gl3/glBlitFramebuffer)

复测 x64 图形时，用 `-target x86_64-windows-gnu` 构建 `tests/graphics.cpp`，并将测试程序与 `out/guest/wgl64/opengl32.dll` 一起导入。SLG-W10 的签名 Release 1000033 上，x64 测试程序加载了 `pntd3d64.dll`，通过 Direct3D 11 硬件绘制、像素读回和窗口上屏。同一程序的 `opengl-hardware` 通过 OpenGL 3.2 Core 绘制、像素读回和窗口上屏。

签名 Release 1000034 上，ARM64 和 x64 的 `opengl-textured` 都通过了硬件像素读回和窗口上屏。该用例检查带行跨度和对齐的 RGB 纹理上传、带偏移和基址的索引绘制，以及裁剪区域外的原始颜色。两种架构的 Dear ImGui 1.91.9b Win32 OpenGL3 示例也通过 Zink 显示了文字和控件，x64 版验证了触控点击后按钮计数变化。 [Dear ImGui 发布页](https://github.com/ocornut/imgui/releases/tag/v1.91.9b)

用 `opengl-framebuffer` 验证离屏绘制。测试检查深度和模板对片元的拒绝、只绘制一个颜色样本后合成到纹理的像素，以及离屏帧缓冲仍处于绑定状态时的窗口像素。签名 Release 1000049 在 SLG-W10 上通过了 ARM64 和 x64 的 4× MSAA 测试。一个样本为绿色、其余为红色时，合成像素为 RGBA `(191, 64, 0, 255)`。

用 `opengl-present` 测量 `SwapBuffers`。先预热 20 帧，再测量 120 帧的调用耗时，最后放大窗口并在新尺寸下核对 OpenGL 读回和 GDI 窗口像素。Release 1000035 在 SLG-W10 上验证了两种架构的窗口放大和呈现。用同一签名包、同一个 x64 测试程序和 1040×609 客户区对比应用目录中的 DLL，提交 `ab57269` 的 DLL 约为 10.4–11.3 ms/帧，1000035 的 DLL 约为 6.7–7.0 ms/帧。该数据记录调用耗时，平板屏幕的实际帧率另行测量。

签名 Release 1000062 在简体中文 25H2 环境通过了 x64 Direct3D 11 硬件交换链上屏测试、x64 OpenGL 4× MSAA 解析与读回，以及 ARM64 OpenGL 的缩放与重新呈现。ARM64 的 1024×558 客户区在 120 帧样本中平均每次 `SwapBuffers` 耗时 5.7 ms。

Release 1000049 上，ARM64 和 x64 的 `opengl-present` 将客户区从 1024×558 放大到 1120×618，两种架构的 OpenGL 读回与 GDI 窗口像素均通过。x64 Dear ImGui 示例也显示了文字和控件。关闭硬件加速重新启动会话后，系统 OpenGL 1.1 的绘制和读回通过。

用 `opengl-fixed-function` 验证兼容上下文中的即时绘制、矩阵、光照和显示列表。签名 Release 1000057 在 SLG-W10 上通过了 ARM64 和 x64 的 OpenGL 读回及 Windows 窗口像素核对。两种架构的原版 GLFW 3.4 Gears 也通过 Zink 持续显示动画。将 `GLFW_SOURCE` 指向 GLFW 3.4 源码，并在 Windows 应用目录放入对应架构的桥接 DLL。 [GLFW 3.4 源码](https://github.com/glfw/glfw/tree/7b6aead9fb88b3623e3b3725ebb42670cbe4c579)

签名 Release 1000106 修复了 Maleoon 920 上的 OpenGL 纹理错色。Zink 为 ARM 专有 Vulkan 驱动保留完整的固定管线纹理坐标，并让同一位置的普通顶点属性使用一个向量。SLG-W10 上的 ARM64 和 x64 回归核对了即时绘制、客户端数组和 Windows 窗口中的纹理像素。两种架构的 `opengl-textured` 也核对了着色器的投影采样、索引绘制和裁剪。

```bash
test "$(git -C "${GLFW_SOURCE:?}" rev-parse HEAD)" = 7b6aead9fb88b3623e3b3725ebb42670cbe4c579
glfw_sources=(context init input monitor platform vulkan window egl_context osmesa_context
  null_init null_monitor null_window null_joystick win32_module win32_time win32_thread
  win32_init win32_joystick win32_monitor win32_window wgl_context)
for index in "${!glfw_sources[@]}"; do
  glfw_sources[index]="$GLFW_SOURCE/src/${glfw_sources[index]}.c"
done
for cpu in aarch64 x86_64; do
  mkdir -p "out/gears/$cpu"
  zig cc -target "$cpu-windows-gnu" -O2 -D_GLFW_WIN32 -DUNICODE -D_UNICODE \
    -I "$GLFW_SOURCE/include" -I "$GLFW_SOURCE/deps" "${glfw_sources[@]}" "$GLFW_SOURCE/examples/gears.c" \
    -o "out/gears/$cpu/gears.exe" -lgdi32 -luser32 -lshell32
done
cp out/guest/wgl/opengl32.dll out/gears/aarch64/
cp out/guest/wgl64/opengl32.dll out/gears/x86_64/
```

用 `opengl-context-flags` 验证 OpenGL 3.2 Core 上下文的前向兼容和调试标志。探针检查单独请求两个标志、同时请求两个标志，以及非法版本、标志和配置的错误返回，并进行硬件绘制和上屏。签名 Release 1000115 在 SLG-W10 的 ARM64 和 x64 进程中均读到与请求一致的 `GL_CONTEXT_FLAGS`。桥接层将这些请求交给宿主 EGL。 [Khronos WGL 上下文规范](https://registry.khronos.org/OpenGL/extensions/ARB/WGL_ARB_create_context.txt) · [Khronos EGL 上下文规范](https://registry.khronos.org/EGL/extensions/KHR/EGL_KHR_create_context.txt)

GLFW 3.4 原版 Heightmap 在签名 Release 1000114 的 ARM64 和 x64 进程中均因 WGL 上下文创建失败而退出。在同一台 SLG-W10 上，Release 1000115 的两个架构均经 Zink 在窗口中呈现地形。x64 固定管线和 SDL 3 Direct3D 11 探针也通过了回归。复测 Heightmap 时，将上方 GLFW 构建命令中的 `examples/gears.c` 和输出名 `gears.exe` 分别改为 `examples/heightmap.c` 和 `heightmap.exe`。 [GLFW Heightmap 示例](https://github.com/glfw/glfw/blob/7b6aead9fb88b3623e3b3725ebb42670cbe4c579/examples/heightmap.c)

在 Linux 上复测 Dear ImGui 的 Win32 OpenGL3 示例时，将 `IMGUI_SOURCE` 设为要使用的 Dear ImGui 源码目录。已有对应提交的检出时可跳过 `git clone`。以下命令为 Zig 提供 Windows 示例所用的大小写兼容头，生成两个架构的程序，并将各自的桥接 DLL 放在同一目录。

```bash
git clone --depth 1 --branch v1.91.9b https://github.com/ocornut/imgui.git "${IMGUI_SOURCE:?}"
test "$(git -C "$IMGUI_SOURCE" rev-parse HEAD)" = f5befd2d29e66809cd1110a152e375a7f1981f06
mkdir -p out/imgui/include/GL out/imgui/aarch64 out/imgui/x86_64
printf '#include <GL/gl.h>\n' > out/imgui/include/GL/GL.h
for cpu in aarch64 x86_64; do
  zig c++ -target "$cpu-windows-gnu" -std=c++20 -O2 \
    -I out/imgui/include -I "$IMGUI_SOURCE" -I "$IMGUI_SOURCE/backends" \
    "$IMGUI_SOURCE/examples/example_win32_opengl3/main.cpp" "$IMGUI_SOURCE"/imgui*.cpp \
    "$IMGUI_SOURCE/backends/imgui_impl_win32.cpp" "$IMGUI_SOURCE/backends/imgui_impl_opengl3.cpp" \
    -o "out/imgui/$cpu/imgui.exe" -lopengl32 -lgdi32 -ldwmapi -limm32
done
cp out/guest/wgl/opengl32.dll out/imgui/aarch64/
cp out/guest/wgl64/opengl32.dll out/imgui/x86_64/
```

签名 Release 1000108 的 OpenGL 兼容桥接支持默认顶点数组对象上的客户端索引绘制。应用可以把索引和顶点放在普通内存或缓冲对象中。桥接保留索引顺序和顶点基址，并在绘制后恢复应用的缓冲绑定。单次传输使用 64 MiB 的共享缓冲。在 SLG-W10 上使用随包驱动运行 `opengl-fixed-function`，ARM64 和 x64 均通过三种索引宽度、负顶点基址、图元重启、混合数据来源和窗口像素核对。 [Windows glDrawElements 文档](https://learn.microsoft.com/windows/win32/opengl/gldrawelements)

同一版本在 SLG-W10 上通过了未修改的 Dear ImGui GLFW OpenGL2 示例。ARM64 和 x64 都显示了演示窗口，点击按钮后计数从 0 变成 1。可使用本节的 GLFW 3.4 和 Dear ImGui 1.91.9b 源码复测，将 GLFW 对象文件与 ImGui 核心源码、示例和两个后端编译链接，再在开启硬件加速的会话中运行生成的 EXE。 [Dear ImGui GLFW OpenGL2 示例](https://github.com/ocornut/imgui/tree/v1.91.9b/examples/example_glfw_opengl2)

Release 1000080 的 OpenGL 桥接支持 `wglShareLists`。Mesa 在保留目标上下文的情况下共享显示列表和纹理。此功能需要用仓库当前的补丁重新运行 `scripts/build-zink.sh`。 [Windows wglShareLists 文档](https://learn.microsoft.com/windows/win32/api/wingdi/nf-wingdi-wglsharelists)

```bash
for cpu in aarch64 x86_64; do
  zig c++ -target "$cpu-windows-gnu" -O2 -std=c++20 tests/opengl-share.cpp \
    -o "ParallelWin-OpenGL-Share-$cpu.exe" -lopengl32 -luser32 -lgdi32
done
```

在开启硬件加速的 Windows 会话运行各架构测试程序。测试检查已有私有显示列表时共享请求失败，删除该列表后可共享。随后验证目标视口不变、共享纹理像素正确，以及销毁原上下文后第三个窗口仍可绘制和上屏。签名 Release 1000080 在 SLG-W10 的 Maleoon 920 上，两种架构均输出 `OPENGL_SHARE_OK`。

Release 1000089 为 OpenGL 桥接增加了浮点 uniform 的标量、向量和数组写入，以及兼容上下文中的 8 位亮度、亮度与透明度、纯透明度纹理上传。ARM64 和 x64 共享探针均在 SLG-W10 上通过了着色器采样后的像素校验。原版 GLFW 3.4 双窗口示例也通过了两种架构的上屏验证。复测时，在上方 GLFW 构建命令中把 `examples/gears.c` 换成 `examples/sharing.c`，启用随包驱动后检查两个窗口是否用同一张灰度纹理呈现两种颜色。 [OpenGL uniform](https://docs.gl/gl2/glUniform) · [OpenGL 纹理格式](https://docs.gl/gl2/glTexImage2D)

### OpenGL 采样器对象

签名 Release 1000116 在宿主支持时公开 `GL_ARB_sampler_objects`。应用可以把独立采样器绑定到各纹理单元。探针核对参数读回、上下文共享、删除和解绑，并使用两个采样器从同一纹理读回最近邻和线性过滤的颜色。开启图形加速并为探针启用随包驱动，默认走 OpenGL 3.2 Core，传入 `compat` 可测试兼容上下文。SLG-W10 上的 ARM64 和 x64 均通过这两组测试，日志报告 `OPENGL_SAMPLERS_OK`。Maleoon 920 的自定义纹理边界色仍受底层 Vulkan 驱动限制。 [Khronos 采样器对象规范](https://registry.khronos.org/OpenGL/extensions/ARB/ARB_sampler_objects.txt)

```bash
for cpu in aarch64 x86_64; do
  zig c++ -target "$cpu-windows-gnu" -O2 -std=c++20 tests/opengl-samplers.cpp \
    -o "ParallelWin-OpenGL-Samplers-$cpu.exe" -lopengl32 -lgdi32 -luser32
done
```

Dear ImGui 集成用例在一个窗口中绘制同一纹理的两种过滤效果。沿用本节的 GLFW 3.4、Dear ImGui 1.91.9b 和前文构建 GLFW 示例时准备的 `glfw_sources` 数组，并为生成的 EXE 启用随包驱动。签名 Release 1000116 的 ARM64 和 x64 均在 SLG-W10 上报告 `IMGUI_SAMPLER_OK`，x64 点按按钮后计数从 0 变成 1。

```bash
for cpu in aarch64 x86_64; do
  zig c++ -target "$cpu-windows-gnu" -O2 -D_GLFW_WIN32 -DUNICODE -D_UNICODE \
    -I "$GLFW_SOURCE/include" -I "$GLFW_SOURCE/deps" -I "$IMGUI_SOURCE" -I "$IMGUI_SOURCE/backends" \
    "${glfw_sources[@]}" tests/imgui-opengl-samplers.cpp "$IMGUI_SOURCE"/imgui{,_draw,_tables,_widgets}.cpp \
    "$IMGUI_SOURCE/backends/imgui_impl_glfw.cpp" "$IMGUI_SOURCE/backends/imgui_impl_opengl3.cpp" \
    -o "ParallelWin-ImGui-Samplers-$cpu.exe" -lopengl32 -lgdi32 -luser32 -lshell32
done
```

### OpenGL GPU 计时

开启图形加速后运行探针。默认创建 OpenGL 3.2 Core 上下文，传入 `compat` 可测兼容上下文。探针检查 `GL_ARB_timer_query`、64 位 GPU 时间戳和绘制耗时、查询完成状态、错误调用时的输出值，以及同步和队列时间戳是否使用同一个纳秒时间基准。成功时输出 `OPENGL_TIMER_OK`。 [OpenGL 计时查询规范](https://registry.khronos.org/OpenGL/extensions/ARB/ARB_timer_query.txt)

```bash
for cpu in aarch64 x86_64; do
  zig c++ -target "$cpu-windows-gnu" -O2 -std=c++20 tests/opengl-timer.cpp \
    -o "ParallelWin-OpenGL-Timer-$cpu.exe" -lopengl32 -lgdi32 -luser32
done
```

使用当前补丁重新运行 `scripts/build-zink.sh`，再构建签名 Release 包。SLG-W10 的 Maleoon 920 缺少校准时间戳扩展，Zink 从 GPU 查询取得已换算为纳秒的时间戳。Release 1000118 在此路径上重复换算同步时间戳，探针检出读数相差约 156 倍。修正后，签名 Release 1000119 的 ARM64 和 x64 探针均通过 Core、兼容上下文的计时验证，x64 采样器绘制与窗口上屏回归也通过。

### OpenGL 3.3 和双源混合

宿主图形探针在 SLG-W10 上报告 `dualSrcBlend 0` 和 `shaderTileImageColorReadAccess 1`。Zink 在片元着色器中读取当前颜色，结合应用的两个片元输出和混合状态计算目标像素。此路径公开 `GL_ARB_blend_func_extended`，支持一个双源混合的绘制缓冲区。签名 Release 1000127 在 Maleoon 920 上通过了 ARM64 和 x64 的 OpenGL 3.3 Core 前向兼容上下文测试。Zink 返回的版本为 4.0 Core。 [OpenGL 双源混合规范](https://registry.khronos.org/OpenGL/extensions/ARB/ARB_blend_func_extended.txt) · [Vulkan 片元颜色附件读取](https://docs.vulkan.org/spec/latest/chapters/fragops.html)

使用当前 Mesa 补丁重新运行 `scripts/build-zink.sh`，再构建签名 Release 包。开启图形加速后运行探针，传入 `msaa` 可额外验证 4× 多采样。探针使用 GLSL 330，核对重叠图元、混合常量、颜色写入掩码、逐样本读取和基于 Alpha 的样本覆盖率。检查窗口上屏和日志中的 `OPENGL_DUAL_SOURCE_OK`。

```bash
for cpu in aarch64 x86_64; do
  zig c++ -target "$cpu-windows-gnu" -O2 -std=c++20 tests/opengl-dual-source.cpp \
    -o "ParallelWin-OpenGL33-$cpu.exe" -lopengl32 -lgdi32 -luser32
done
```

### OpenGL 高级混合

使用当前 Mesa 补丁重新运行 `scripts/build-zink.sh`，再构建签名 Release 包。支持加速、按光栅顺序读取颜色附件的驱动可让 Zink 用 Vulkan 动态渲染实现 `GL_KHR_blend_equation_advanced_coherent`。Windows 程序可以通过 `glBlendEquation` 设置高级混合方程，并通过 `wglGetProcAddress` 取得 `glBlendBarrierKHR`。

```bash
for cpu in aarch64 x86_64; do
  zig c++ -target "$cpu-windows-gnu" -O2 -std=c++20 tests/opengl-advanced-blend.cpp \
    -o "ParallelWin-Advanced-Blend-$cpu.exe" -lopengl32 -lgdi32 -luser32
done
```

开启图形加速后运行探针。传入 `msaa` 一并验证 4× 多采样路径，传入 `compat` 验证兼容上下文。签名 Release 1000124 在 Maleoon 920 上通过 ARM64 和 x64 的重叠图元乘积混合、显式同步后的滤色混合，以及不同样本颜色的解析和读回。x64 兼容上下文的单采样测试也通过。日志输出 `OPENGL_ADVANCED_BLEND_OK`。 [OpenGL 高级混合规范](https://registry.khronos.org/OpenGL/extensions/KHR/KHR_blend_equation_advanced.txt) · [Vulkan 片元颜色附件读取](https://docs.vulkan.org/spec/latest/chapters/fragops.html)

### OpenGL 实例化绘制

宿主支持实例化时，桥接层公开 `GL_ARB_draw_instanced` 和 `GL_ARB_instanced_arrays`。探针以 3.3 Core 或兼容上下文检查顶点属性除数、索引和负顶点基址、零实例、错误查询、像素读回及上屏。在开启图形加速的会话中运行探针，传入 `compat` 时使用兼容上下文和客户端索引。 [实例化绘制规范](https://registry.khronos.org/OpenGL/extensions/ARB/ARB_draw_instanced.txt) · [实例化顶点数组规范](https://registry.khronos.org/OpenGL/extensions/ARB/ARB_instanced_arrays.txt)

```bash
for cpu in aarch64 x86_64; do
  zig c++ -target "$cpu-windows-gnu" -O2 -std=c++20 tests/opengl-instancing.cpp \
    -o "ParallelWin-OpenGL-Instancing-$cpu.exe" -lopengl32 -luser32 -lgdi32
done
```

用 raylib 5.5 的 `shaders_mesh_instancing.c` 测试应用级兼容性。该示例的片元着色器会读取 `fragColor`，构建测试资源时将顶点着色器的这一输出初始化为白色。将 `RAYLIB_SOURCE` 指向该版本的源码目录，分别构建两个架构的示例及其着色器资源。

```bash
for cpu in aarch64 x86_64; do
  dir="raylib-instancing-$cpu"
  mkdir -p "$dir/resources/shaders/glsl330"
  shaders="$RAYLIB_SOURCE/examples/shaders/resources/shaders/glsl330"
  cp "$shaders/lighting.fs" "$dir/resources/shaders/glsl330/"
  sed 's|//fragColor = vertexColor;|fragColor = vec4(1.0);|' "$shaders/lighting_instancing.vs" \
    > "$dir/resources/shaders/glsl330/lighting_instancing.vs"
  zig cc -target "$cpu-windows-gnu" -O2 -std=gnu99 -DPLATFORM_DESKTOP -DPLATFORM_DESKTOP_GLFW \
    -DGRAPHICS_API_OPENGL_33 \
    -I"$RAYLIB_SOURCE/src" -I"$RAYLIB_SOURCE/src/external/glfw/include" \
    "$RAYLIB_SOURCE"/src/{rcore,rshapes,rtextures,rtext,rmodels,rglfw,utils}.c \
    "$RAYLIB_SOURCE/examples/shaders/shaders_mesh_instancing.c" \
    -o "$dir/raylib-instancing.exe" -lopengl32 -lgdi32 -lwinmm -lshell32 -luser32
done
```

开启图形加速，在 EXE 同级放置完整的 `resources` 目录。从资源管理器在应用目录里启动程序，由示例按相对路径加载着色器。 [raylib 5.5 实例化示例](https://github.com/raysan5/raylib/blob/c1ab645ca298a2801097931d1079b10ff7eb9df8/examples/shaders/shaders_mesh_instancing.c)

签名 Release 1000130 在 Maleoon 920 上通过 ARM64 和 x64 的 Core 与兼容上下文像素探针，日志输出 `OPENGL_INSTANCING_OK`。两种架构的 raylib 示例均通过随包 Zink 加载着色器，并在 Windows 窗口内呈现 10000 个立方体。

### SDL 3 渲染验证

将 `SDL3_SDK` 指向解压后的 SDL 3.2.30 Windows SDK，分别为 ARM64 和 x64 构建探针。使用 SDK 中同架构的 `SDL3.dll`，将 EXE 和 DLL 放在同一目录。 [SDL 3.2.30 官方发布](https://github.com/libsdl-org/SDL/releases/tag/release-3.2.30)

```bash
for cpu in aarch64 x86_64; do
  lib=arm64
  if [[ "$cpu" == x86_64 ]]; then lib=x64; fi
  dest="out/guest/sdl3-$cpu"
  mkdir -p "$dest"
  zig cc -target "$cpu-windows-gnu" -O2 -I "${SDL3_SDK:?}/include" \
    tests/sdl3-renderer.c "$SDL3_SDK/lib/$lib/SDL3.lib" -o "$dest/Renderer.exe"
  cp "$SDL3_SDK/lib/$lib/SDL3.dll" "$dest/"
done
```

开启图形加速，运行探针并传入 `direct3d11` 或 `opengl`。日志中的 `SDL_RENDERER_OK` 表示局部流式纹理更新、离屏像素读回、窗口上屏和缩放后的重绘均通过。OpenGL 用例还记录实际渲染器名称。兼容上下文使用默认顶点数组对象时，桥接层把 `glDrawArrays` 使用的客户端顶点数据送入宿主的流式缓冲，并提供 SDL 着色器和帧缓冲路径使用的 ARB、EXT 入口。 [OpenGL 客户端顶点数组](https://docs.gl/gl2/glVertexPointer)

签名 Release 1000098 在 SLG-W10 的 Maleoon 920 上通过了两种架构的 SDL 3 OpenGL 和 Direct3D 11 硬件探针。OpenGL 日志报告 Zink 和 Vulkan 1.3，窗口从 512×320 放大到 644×392 后仍通过像素读回。指定 OpenGL 驱动后，原版 SDL 流式纹理示例也在两种架构上显示了移动色带。SDL 3 使用着色器进行纹理采样，独立的固定管线纹理采样探针在该设备上仍读到错误颜色。 [SDL 流式纹理示例](https://github.com/libsdl-org/SDL/tree/release-3.2.30/examples/renderer/07-streaming-textures)

接入采样器对象后的签名 Release 1000116 在同一台设备上通过了 x64 SDL 3 OpenGL 和 Direct3D 11 两个后端的流式纹理与窗口缩放回归。

### 实验图形通道

从固定版本的 PocketNT 源码构建图形通道测试。

```bash
scripts/build-shell.sh
zig c++ -target aarch64-windows-gnu -std=c++20 -O2 \
  -I out/pocketnt-source/driver/umd -I out/pocketnt-source/driver/gpu \
  tests/graphics-transport.cpp out/pocketnt-source/driver/umd/client.cpp \
  -o out/guest/ParallelWin-Graphics-Transport.exe -lntdll
```

将测试程序放入 D 盘。开启「图形加速」并打开 Windows，再运行 `D:\ParallelWin-Graphics-Transport.exe`。预期日志报告三轮 Vulkan 拷贝、256 个像素以及设备支持时的时间戳查询通过校验，进程退出码为 0。

Direct3D 的上传和读回缓冲从 4 MiB 起按需分配，Vulkan 图像内存块从 8 MiB 起。两者的池大小逐步增长，大资源按所需大小分配。传入 `growth` 可验证分配扩容、提交后复用，以及同时使用五张纹理后销毁重建。传入 `hold` 可在小纹理测试通过后保持渲染进程 35 秒，用会话日志里的渲染进程 PID 运行 `hidumper --mem`。

同一台 SLG-W10 上，签名 Release 1000109 和 1000111 运行同一个 ARM64 小纹理探针时，渲染进程的 DMA 占用从 128 MiB 降到 8 MiB，PSS 从约 212 MiB 降到 50 MiB。单次对照中，首次分配上传和读回缓冲的耗时从 33.3 ms 降到 9.9 ms。 ARM64、x64 和 x64 的 Vulkan 1.2 兼容档均通过扩容与纹理重建测试。x64 的 SDL 3 Direct3D 11 流式纹理和缩放回归通过。

鸿蒙渲染器用实际的 Vulkan 图像格式和用途查询 MSAA 采样数，并向 Direct3D 报告同一 DXGI 格式族共同支持的采样数。签名 Release 1000045 上，SLG-W10 的 Maleoon 920 通过了 ARM64 和 x64 的 BGRA8、BGRA8 sRGB 配合 D24S8 的 2×、4× 绘制与像素读回。该设备的 RGBA8 格式族保持单采样，驱动缺少其中 SNORM 格式作为颜色附件的支持。 [Direct3D 格式能力](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3d10umddi/nc-d3d10umddi-pfnd3d10ddi_checkformatsupport) [Vulkan 图像格式查询](https://docs.vulkan.org/refpages/latest/refpages/source/vkGetPhysicalDeviceImageFormatProperties.html)

用以下探针复测 Direct3D 11 的 `GenerateMips`。复测 x64 时，将编译目标换为 `x86_64-windows-gnu`。开启「图形加速」后运行，检查日志中的 `D3D11_MIPS` 结果。

```bash
zig c++ -target aarch64-windows-gnu -std=c++20 -O2 tests/d3d11-mips.cpp \
  -o ParallelWin-D3D11-Mips.exe -ld3d11
```

当视图重新解释无类型纹理时，Vulkan 渲染器先把原始像素拷贝到视图格式的临时图像，在该格式下生成缩小层级，再复制回目标层级。临时图像只分配一个数组切片，生成多个切片时顺序复用。探针核对非零起始层级、部分数组切片、sRGB 和半精度浮点的过滤结果，并检查视图范围外的像素。 [Direct3D GenerateMips](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11devicecontext-generatemips) · [Vulkan 图像过滤](https://docs.vulkan.org/refpages/latest/refpages/source/vkCmdBlitImage.html)

签名 Release 1000093 在 SLG-W10 的 Maleoon 920 上通过 ARM64 和 x64 探针，两种架构在下文的 Vulkan 1.2 兼容档中也通过。RGBA8 和 BGRA8 的无类型资源通过 sRGB 视图生成缩小层级时，黑白棋盘格的 RGB 读回值从上一版的 128 修正为 188。RGBA16 半精度浮点视图中，0 与 2 的平均值为 1。两种架构也通过了 BGRA8 和 BGRA8 sRGB 的 2×、4× MSAA 绘制、解析和读回复测。Vulkan 1.2 兼容档的 x64 硬件交换链上屏后，设备截图中的窗口内容与测试颜色一致。

复测 Direct3D 11 的纹理 UAV 清除时，开启「图形加速」，运行探针并查看 `D3D11_UAV_CLEAR`。复测 x64 时，将编译目标换为 `x86_64-windows-gnu`。传入 `warp` 可使用 Windows 软件驱动做对照。

```bash
zig c++ -target aarch64-windows-gnu -std=c++20 -O2 tests/d3d11-uav-clear.cpp \
  -o ParallelWin-D3D11-UAV-Clear.exe -ld3d11
```

签名 Release 1000109 在 SLG-W10 上通过 ARM64 和 x64 的纹理读回。x64 探针在同一设备的 Vulkan 1.2 兼容档也通过。整数清除保留每个通道指定的低位，浮点清除按视图格式编码。纹理底层格式与清除格式不一致，或视图只选中 3D 纹理的部分深度切片时，渲染器顺序复用一张单切片临时图像。探针逐个检查 mip 层、数组切片和 3D 深度切片，在视图外核对初始值。 [Direct3D 整数清除](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11devicecontext-clearunorderedaccessviewuint) · [Direct3D 3D 纹理 UAV](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/ns-d3d11-d3d11_tex3d_uav) · [Vulkan 图像拷贝](https://docs.vulkan.org/refpages/latest/refpages/source/vkCmdCopyImage.html)

复测 Direct3D 11 的 D24S8 和 D32S8 深度模板纹理时，开启「图形加速」，运行探针并检查 `D3D11_DEPTH_STENCIL_OK`。复测 x64 时，将编译目标换为 `x86_64-windows-gnu`。传入 `warp` 可用 Windows 软件驱动对照。

```bash
zig c++ -target aarch64-windows-gnu -std=c++20 -O2 tests/d3d11-depth-stencil.cpp \
  -o ParallelWin-D3D11-DepthStencil.exe -ld3d11
```

签名 Release 1000117 在 SLG-W10 的 Maleoon 920 上通过 ARM64 和 x64 硬件路径的测试。x64 探针在 Vulkan 1.2 兼容档也通过。探针逐像素检查各 mip 层和数组切片，覆盖应用映射前的连续复制，以及 CPU 写入后再上传和读回。渲染器在 Vulkan 中分别传输深度和模板，并在读回完成后组合为 Windows 的纹理字节布局。上一版的硬件路径在两种格式中都丢失了模板值。 [Direct3D 资源复制](https://learn.microsoft.com/windows/win32/api/d3d11/nf-d3d11-id3d11devicecontext-copyresource) · [Vulkan 深度和模板传输](https://docs.vulkan.org/spec/latest/chapters/copies.html)

复测 Direct3D 11 双源混合时，开启「图形加速」后运行探针并检查 `D3D11_DUAL_SOURCE_OK`。探针使用系统的 `d3dcompiler_47.dll` 编译着色器。传入 `warp` 可用 Windows 软件驱动对照。

```bash
for cpu in aarch64 x86_64; do
  zig c++ -target "$cpu-windows-gnu" -std=c++20 -O2 tests/d3d11-dual-source.cpp \
    -o "ParallelWin-DualSource-$cpu.exe" -ld3d11
done
```

签名 Release 1000121 在 SLG-W10 的 Maleoon 920 上通过 ARM64 和 x64 硬件测试，x64 WARP 对照通过。探针在一次绘制中提交两个重叠三角形，逐像素核对 RGBA8、BGRA8 及其 sRGB 格式的结果，并在同一混合状态下更换混合常量和检查颜色写入掩码。渲染器对这些单目标、单采样格式，在支持动态渲染和加速一致颜色读取的设备上，通过片元着色器取得当前像素并按光栅顺序完成混合。 [Direct3D 混合因子](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/ne-d3d11-d3d11_blend) · [Vulkan 片元颜色附件读取](https://docs.vulkan.org/spec/latest/chapters/fragops.html#fragops-shader-tileimage-reads)

渲染器根据驱动报告的队列和设备能力选择路径。调试时，在应用的 `files/hondows/gpu.experimental` 写入 `2` 可在支持的设备上强制验证 Vulkan 1.2 路径，并关闭宿主查询重置、几何着色器、双源混合、逻辑操作和空描述符。SLG-W10 的 Maleoon 920 已通过这个档位的拷贝、绘制和时间戳测试，以及 Direct3D 11 硬件绘制和像素读回。Maleoon 916 需要在实际设备上验证原生子进程、外部内存、客体像素读回与上屏。 [鸿蒙原生子进程接口](https://developer.huawei.com/consumer/cn/doc/harmonyos-references/capi-native-child-process-h)

项目使用 [GPL-3.0](LICENSE)。
