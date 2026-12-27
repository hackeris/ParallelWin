# Hondows

Hondows 将 [PocketNT](https://github.com/everettjf/PocketNT) 的用户态 NT 内核移植到 HarmonyOS。它把 ARM64 Windows PE 程序和 Windows 系统 DLL 装入应用沙箱内的宿主进程，由 PocketNT 提供 NT 系统调用和 Win32 窗口服务。HAP 面向支持 Native Child Process 的 ARM64 鸿蒙平板和 2-in-1 设备，目标 SDK 为 HarmonyOS 6.0.2（API 22）。

当前交付包括 ARM64 的 `pocketnt`、`pntsetup` 和 HarmonyOS HAP。在 SLG-W10 平板（API 26，4 KiB 页）上，已验证签名 Release HAP 安装、WIM 导入、NT 会话启动和原版 ARM64 `winver.exe` 上屏。验收使用从 Windows 11 26H2 build 26300.10251 提取系统文件并制作的精简 WIM。

## 构建

需要 Linux 构建机、Git、Bash、patch、Python 3、CMake、Ninja、DevEco 命令行工具与 HarmonyOS Native SDK。完整 HAP 还需要 Zig 0.17.0 来编译 PocketNT 的 ARM64 Windows 桌面组件。已使用 DevEco 命令行工具 26.0.0.851 和 Hvigor 6.26.8 构建。

```bash
export HARMONY_HOME=/path/to/harmony
python3 -m pip install --no-deps --target .temp/ref/zig-python     ziglang==0.17.0.post0
scripts/build.sh debug
```

也可以用 `ZIG=/path/to/zig` 指定已有的 Zig 0.17.0。若 `hvigorw` 已在 PATH 中，构建脚本自动定位 SDK。使用 `scripts/build.sh release` 生成 Release HAP。只需要两个独立的 ARM64 命令行工具和原生库时，运行 `scripts/build-native.sh` 即可，该步骤无需 Zig 或 Hvigor。

| 产物 | 路径 |
| --- | --- |
| 未签名 HAP | `out/hap/Hondows-debug-unsigned.hap` 或 `out/hap/Hondows-release-unsigned.hap` |
| 独立 ARM64 NT 运行时 | `out/native/pocketnt` |
| 独立 ARM64 Windows 镜像提取器 | `out/native/pntsetup` |
| PocketNT 的 ARM64 Windows 桌面程序 | `out/guest/pntshell.exe` |

首次构建按 `pocketnt.lock` 获取 PocketNT 的固定提交。Git 缓存放在 `.temp/ref/PocketNT`，构建从该提交导出源码并应用 `patches/` 中的移植补丁。相邻项目只用于查阅实现，构建无需它们。HAP 会校验两份 ARM64 原生库、NCP 导出、ArkTS 字节码和随包的开源 `pntshell.exe`。Hvigor 的打包时间会改变 HAP 文件的字节内容。

## 使用 WineHua 调试签名构建 Release HAP

`scripts/build-winehua-test.sh 1000013` 使用 `app.hackeris.winehua` 和相邻 `../wineohos` 的调试签名，生成 `out/hap/Hondows-winehua-release-signed.hap`。数字是测试设备上 WineHua 的版本号，也可用 `HONDOWS_SIGNING_PROFILE` 指定本地签名配置。构建使用 Release 模式，临时签名配置放在私有暂存目录中。安装该包会替换设备上同包名的应用。

## 功能入口

在支持的鸿蒙设备上完成应用签名和安装后，使用自己有权使用的 **Windows 11 ARM64** 安装介质。仓库和 HAP 不分发微软的 Windows 文件。

1. 在应用里选择 ISO、WIM 或 ESD。留空版本索引时优先选 ARM64 Professional，其次选第一个 ARM64 版本。要查看索引，可在 ARM64 Linux 上运行 `out/native/pntsetup list /path/to/image.iso`。x86-64 Linux 上可加 `qemu-aarch64` 前缀。
2. 镜像提取完成后点击「启动 NT」。界面连接会话后可运行 `winver.exe`，或点击「Windows 桌面」启动随包的 PocketNT 桌面。程序路径也支持 `C:\Windows\System32\winver.exe` 这类绝对路径。
3. 「导入 EXE」会把所选文件复制到 C 盘的独立目录。需要配套 DLL 和资源的应用，需将整套文件放到 Windows 根目录的同一位置。应用提供画面、触控点击和文字输入，并在界面上提供安装或会话日志。

暂以原生 ARM64 Win32 桌面程序为范围。x86/x64、宿主 GPU 加速、宿主音频和 Windows 应用的网络暂未接入。运行可信程序，因为 Windows 进程与 Hondows 在宿主侧共享应用沙箱的权限。

## 实现与验证

- 参考 `../sandbox` 的进程和描述符行为记录。主应用通过 HarmonyOS Native Child Process 启动 NT 会话。在初始化共享 NT 状态前，会话创建一个 zygote。每个 Windows 程序由 zygote `fork`，在子进程恢复共享会话和程序的文件描述符后，直接进入 PocketNT。命令行入口也使用这条 Windows 子进程启动路径。 [HarmonyOS Native Child Process API](https://developer.huawei.com/consumer/cn/doc/harmonyOS-references/capi-native-child-process-h/)
- HarmonyOS 版本在客体内存中将 `ntdll.dll` 和 `win32u.dll` 的 ARM64 NT 调用桩转换为断点指令。异常处理器按已登记的客体指令地址调度原来的 NT 服务。文件里的 Windows DLL 原样保留。
- Windows CRT 的 `CurrentEL` 探测按 EL0 应答。Win32k 服务在 HarmonyOS 信号处理程序返回后切到独立栈执行，避免 Windows 窗口回调跨过宿主的信号链。回调结束后由宿主信号把 ARM64 寄存器和浮点状态交还给客体。
- PocketNT 通过 Unix socket 和共享内存交付画面。Hondows 把画面写到 ArkUI XComponent 的 NativeWindow。上屏实现参考了 `../gamepunk`，应用沙箱及子进程接口的接入也查阅了 `../wineohos`。 [HarmonyOS XComponent 原生渲染](https://developer.huawei.com/consumer/en/doc/harmonyos-guides-V13/napi-xcomponent-guidelines-V13/)

构建机的冒烟测试需要 `qemu-system-aarch64`、`cpio` 以及支持 QEMU `virt` 的 4 KiB 页 ARM64 Linux 内核。测试会从原始汇编生成自己的 PE 夹具，无需 Windows 镜像。可使用 [Debian ARM64 netboot 内核](https://deb.debian.org/debian/dists/trixie/main/installer-arm64/current/images/netboot/debian-installer/arm64/linux)。

```bash
scripts/build-native.sh
source scripts/environment.sh
python3 tests/smoke.py --kernel /path/to/arm64/linux
```

测试覆盖独立入口和会话启动两条路径，校验 `CurrentEL` 探测、NT 服务返回到宿主的退出码，以及会话 socket 传出的帧缓冲描述符和头部。

对已有的英文 ARM64 精简 Windows 根目录，可追加 `--windows-root /path/to/rootfs`。这一档从同一个会话入口启动原版 `winver.exe`，并检查窗口协议报告的「About Windows」标题。用 PocketNT 的 `scripts/make_rootfs.py --small --lang en-US` 可以从自备介质生成该根目录。两档测试在构建机运行，真机验收另外检查签名安装、文件选择器导入和触控上屏。

项目使用 [GPL-3.0](LICENSE)。
