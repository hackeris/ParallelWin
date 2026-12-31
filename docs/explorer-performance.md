# Explorer 性能诊断

分开测量从桌面打开回收站到 Explorer 窗口首次可见，以及窗口内打开「此电脑」到 C、D 盘容量条出现。记录新会话的首次操作和同一会话的重复操作。对比 HarmonyOS 和 Android 时，固定 PocketNT 基线、Windows 镜像、桌面 DPI、盘符和测试步骤，记录设备型号与分辨率。

## 采集 Explorer 首窗

在平行窗的应用私有 `files/hondows/` 中将 `trace.startup` 写为 `1`，重开 Windows。测量基线时关闭 `trace.startup-services`、`trace.latency`、`trace.explorer`。后两项会停用直接分发，适合另开一轮定位慢调用。

Android 对照包的构建入口是 [scripts/build-android-explorer.sh](../scripts/build-android-explorer.sh)。当前锁定的 PocketNT 源码需要先适配该脚本使用的 `win32k/host.cpp` 诊断补丁。在已有的 Android 对照包中，可将 `POCKETNT_EXPLORER_STARTUP=1` 写入 `files/environment` 开启记录，建立 `files/explorer-probe-drive-d` 目录可提供 D 盘。比较前核对对照包的基线提交。

打开新会话，让回收站图标可见，确认 `explorer.exe` 尚未运行。安装 Pillow 后，从构建机记录输入、会话日志和截图。`PLATFORM` 取 `harmony` 或 `android`，`DEVICE` 是 HDC 地址或 ADB 序列号。

```bash
python3 tests/explorer-startup.py capture "${PLATFORM:?}" "${DEVICE:?}" "${CAPTURE_DIR:?}" \
  --x "${RECYCLE_X:?}" --y "${RECYCLE_Y:?}"
```

使用 Android 对照包时，加 `--package com.pocketnt.app.explorerprobe`。修改过包名时传入实际包名。默认采集可用于判断设备截图中的首帧。加 `--guest-only` 可以省去连续截图开销，测量 Windows 收到 Enter 到窗口变为可见的时间。比较多轮结果时使用同一种采集方式。

报告分段显示创建进程、加载 DLL、创建和定位窗口、首窗可见。阶段可能嵌套，计算总耗时时以最外层区间为准。要看单个服务和窗口过程的耗时，可单独启用 `trace.startup-services`。Android 对照包对应 `POCKETNT_EXPLORER_STARTUP_SERVICES=1`。

## 测量「此电脑」导航

```bash
mkdir -p out/probes
zig c++ -target aarch64-windows-gnu -O2 -std=c++20 -Wl,--subsystem,windows \
  tests/explorer-navigation.cpp -o out/probes/ExplorerNavigation.exe -luser32 -lgdi32
```

将回收站窗口最大化，确认「此电脑」入口、返回按钮和两条蓝色容量条的坐标，回到回收站。从 Windows「运行」打开探针，参数为逗号分隔的八个数，依次为入口 X、入口 Y、返回 X、返回 Y、C 盘容量条 X、D 盘容量条 X、两条容量条的共同 Y、重复次数。

探针从点击开始计时，容量条出现后返回回收站。`C:\ExplorerNavigation.txt` 中的 `EXPLORER_NAV` 给出最后一次未检出到首次检出的区间，以 Windows 合成画面为准。`input_unix_ns` 和 `bars_unix_ns` 用于对齐这一区间内的 CPU 样本。

## 分析调度与系统调用

从设备 shell 执行 `hitrace --trace_begin --trace_clock mono -b 65536 sched freq` 开始记录，采集后用 `hitrace --trace_finish` 导出文本。Android 对照可用 `atrace --async_start -b 32768 sched freq` 和 `atrace --async_stop`。缩短采集跨度，避免缓冲区覆盖输入前后的事件。

```bash
python3 tests/explorer-startup.py "$CAPTURE_DIR/session.log" "$CAPTURE_DIR/timeline" \
  --scheduler-trace "${SCHEDULER_TRACE:?}"
```

调度报告按实际线程统计运行、等待调度和阻塞时间，并报告有频率记录的区间占比。若同时采集了「此电脑」导航，加入 `--navigation-log "$NAVIGATION_LOG"` 对齐导航探针的时间。

要采集一段导航期间的 NT 和 Win32k 服务，先将 `trace.explorer` 写为 `1` 并重开 Windows。回收站画面稳定后改为 `2`，等日志出现 `[profile]` 再操作。导出日志中指明的 `explorer-*.trace`，记录点击和首次看见盘符的设备 Unix 毫秒时间戳。

```bash
python3 tests/explorer-syscalls.py "${EXPLORER_TRACE:?}" \
  --start-ms "${CLICK_MS:?}" --end-ms "${DRIVES_VISIBLE_MS:?}"
```

独占耗时扣除同线程的嵌套调用，仍包含该服务调用的窗口回调和等待。仅需查找长 NT 调用时，可另开一轮用 `trace.latency=1` 记录超过 150 ms 的调用和 5 秒汇总。测试结束后将诊断开关恢复原值并重开 Windows。

## 区分分发与客体开销

```bash
mkdir -p out/probes
zig c++ -target aarch64-windows-gnu -O2 -std=c++20 tests/explorer-host-probe.cpp \
  -o out/probes/ExplorerHostProbe.exe -luser32 -lgdi32 -ladvapi32
```

在两个平台的同一 Windows 环境运行探针，读取 `C:\ExplorerHostProbe.txt`。它分别测量纯计算、NT 查询、零超时事件轮询、窗口属性查询、Win32k 回调和 GDI 填充。记录诊断开关状态，按相同设置对照。对比宿主差异时，实际首窗和容量条仍以整条用户路径采集。
