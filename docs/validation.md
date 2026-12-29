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

## 真机回归

用[签名 Release HAP](build.md#调试签名-release-hap)执行下列用例。记录设备型号、系统版本、应用构建、Windows 镜像和应用架构，以便复现问题。

| 范围 | 操作与预期 |
| --- | --- |
| Windows 安装 | 从文件选择器导入 ARM64 ISO，枚举镜像版本、安装并打开桌面。复测 WIM、ESD 版本枚举。应用内下载测试暂停和继续、完整性校验和安装后清理 |
| 系统语言 | 用简体中文镜像检查开始菜单、资源管理器和 `winver.exe`，在编辑器里确认拼音选词、保存和 UTF-8 读回 |
| 重装 | 在可丢弃的系统中确认安装失败后原 C 盘仍可启动，安装成功后原 C 盘被清除，D 盘和已授权的 E 盘内容保留 |
| 全屏与输入 | 检查分辨率与触点位置，分别操作直接触控、触控板和实体键鼠。覆盖长按右键、拖动、横向与纵向滚动，关闭桌面后回到首页 |
| 剪贴板 | 在鸿蒙和 Windows 之间双向复制粘贴中文文本，验证读取授权及拒绝后 Windows 自身的粘贴 |
| 共享盘与资源管理器 | 打开回收站和「此电脑」，检查盘符、容量及首次和重复导航。用 D、E 盘打开、编辑、保存文档，从鸿蒙读回，重启后检查 E 盘授权 |
| 应用架构 | ARM64、x64、x86 分别启动测试程序，检查事件和消息等待、线程、子进程及退出状态。有条件时补测 x86 安装器和 WOW64 补装 |
| 图形 | 开启加速后验证 D3D11 和随包 OpenGL 的绘制、像素读回、窗口上屏与尺寸变化，分别记录 GPU 和路径。见[图形验证](graphics.md) |

如果只需预检微软镜像的版本、架构和默认语言，使用原生 ARM64 环境中的 `pntsetup list "$WINDOWS_IMAGE"`。

## 客体探针

以下例子使用 `PATH` 中的 Zig，从项目根目录执行。探针放入共享盘，在 Windows 中运行。从应用的会话日志和探针输出读取结果。

```bash
mkdir -p out/probes
zig c++ -target aarch64-windows-gnu -O2 -Wl,--subsystem,windows \
  tests/message-wait.cpp -o out/probes/MessageWait.exe -luser32
zig c++ -target x86_64-windows-gnu -O2 tests/x64-probe.cpp -o out/probes/X64.exe
zig c++ -target x86_64-windows-gnu -O2 tests/x64-unaligned.cpp -o out/probes/X64Unaligned.exe
zig c++ -target x86-windows-gnu -O2 tests/x86-probe.cpp -o out/probes/X86.exe -luser32
for arch in aarch64 x86_64 x86; do
  zig c++ -target "$arch"-windows-gnu -O2 tests/user32-init.cpp -o "out/probes/User32Init-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -O2 tests/edit-font.cpp -luser32 -lgdi32 -o "out/probes/EditFont-$arch.exe"
  zig c++ -target "$arch"-windows-gnu -O2 tests/guard-page.cpp -o "out/probes/GuardPage-$arch.exe"
done
```

依次运行三个 [User32Init](../tests/user32-init.cpp) 探针。普通进程应能动态加载 USER32 和 OLE32，初始化 COM，在新线程创建并销毁隐藏窗口，收到窗口回调后输出 `USER32_INIT_OK`。受保护进程的启动还需要用系统服务单独验证，分别检查 DLL 初始化、服务状态和实际客户端调用。

按架构分别运行 [EditFont](../tests/edit-font.cpp) 和 [GuardPage](../tests/guard-page.cpp)，每次运行后先检查退出码，再读取 C 盘根目录下的结果文件。同名文件会在下一轮覆盖。

| 结果文件 | 通过条件 |
| --- | --- |
| `EditFontProbe.txt` | 输出 `EDIT_FONT_OK`，字符宽度缓冲区两端的标记未变，设置字体后只读编辑框能显示指定文本。 |
| `GuardPageProbe.txt` | 输出 `GUARD_PAGE_OK`，连续两次读到 42，首次读取触发一次 `0x80000001`，异常标志为零。 |

在 Windows 命令行运行 [X64Unaligned.exe](../tests/x64-unaligned.cpp)，检查 8 字节读写在对齐、跨 16 字节边界、跨页和重新对齐时的结果。每组运行两轮，所有行应显示 `result=ok`，退出码为 0。同一设备上比较第二轮的单次读写耗时（纳秒），第一轮可能包含翻译和异常处理开销。

`MessageWait.exe` 结果写到 C 盘的 `MessageWaitProbe.txt`，覆盖零超时、线程消息、事件唤醒和自动重置事件消费。x64 探针检查线程创建和正常退出。x86 探针检查架构信息、窗口回调及启动另一个 x86 进程，父进程退出码为 0，内部测试子进程刻意以 `0x49` 退出。

### 文件保存、替换和刷盘

```bash
for probe in file-save file-replacement file-append file-flush file-reparse file-hardlink; do
  zig c++ -target aarch64-windows-gnu -std=c++20 -O2 -municode \
    "tests/$probe.cpp" -o "out/probes/$probe.exe"
done
```

- [file-save](../tests/file-save.cpp) 接收一个尚不存在的目录路径。检查 `FILE_SAVE_OK`，核对 `Report.bak` 和 `report.txt` 分别保存替换前后的内容。
- [file-reparse](../tests/file-reparse.cpp) 接收 C 盘上一个尚不存在的目录路径。检查文件和目录符号链接、目录联接、目标替换、循环链接、并发创建和跨盘限制。通过时输出 `FILE_REPARSE_OK` 并移除测试目录。
- [file-hardlink](../tests/file-hardlink.cpp) 接收 C 盘上一个尚不存在的目录路径。检查两个名称指向同一文件、读写互通、改名和删除后的链接数，以及删除暂存名称后从安装目录启动程序。通过时输出 `FILE_HARDLINK_OK`。
- [file-replacement](../tests/file-replacement.cpp) 接收 E 盘下一个尚不存在的目录路径。按日志提示在鸿蒙侧创建 `close.txt`、`rename.txt`，内容均为 `new host document` 加一个 LF 换行，再创建 `host.ready`。检查关闭旧文件句柄或按旧句柄改名时，鸿蒙新写入的文件得到保留。
- [file-append](../tests/file-append.cpp) 接收一个尚不存在的文件路径，检查 `FILE_APPEND_OK`，确认四个进程并发追加的数据完整。
- [file-flush](../tests/file-flush.cpp) 接收一个尚不存在的文件路径，验证 Win32 与 NT 刷新接口及参数检查，检查 `FILE_FLUSH_OK`。路径使用 `.db` 后缀时，可验证 SQLite WAL 提交、检查点与重开读回。

更多探针位于 [tests/](../tests)，包括 [共享区映射](../tests/sections.cpp)、[进程内存](../tests/process-memory.cpp)、[命名管道](../tests/named-pipe.cpp)、[注册表回放](../tests/registry-replay.cpp)和[桌面指针](../tests/desktop-pointer.cpp)。

## 日志

应用私有 `files/hondows/` 中的 `install.log`、`session.log`、`graphics.log` 分别用于排查镜像安装、Windows 会话和图形。将同目录的 `trace.verbose` 写为 `1` 并重开会话可获取详细日志。性能测量方法见 [Explorer 性能诊断](explorer-performance.md)。
