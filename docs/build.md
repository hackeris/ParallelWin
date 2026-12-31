# 构建与发布

## 构建环境

在项目根目录运行以下命令。构建机需要 Linux、Git、Bash、patch、Python 3、CMake、Ninja 和 HarmonyOS Native SDK。完整 HAP 或 APP 还需要 DevEco 命令行工具（含 `hvigorw`、`ohpm`）和 Zig 0.17.0。应用的目标和兼容 SDK 版本均在 [build-profile.json5](../build-profile.json5) 中声明。

| 环境变量 | 用途 |
| --- | --- |
| `HARMONY_HOME` | DevEco 命令行工具安装目录，脚本以其 `bin` 和 `sdk` 为默认位置 |
| `DEVECO_SDK_HOME` | 单独指定 DevEco SDK 根目录 |
| `OHOS_NATIVE_SDK` | 单独指定 HarmonyOS Native SDK 目录 |
| `ZIG` | Zig 0.17.0 可执行文件 |
| `MESA_SOURCE` | 可选，构建 Zink 时使用的 Mesa Git 仓库 |
| `LIBDRM_SOURCE` | 可选，构建 Zink 时使用的 libdrm Git 仓库 |

SDK 和工具使用绝对路径。源码仓库可使用相对于项目根目录的路径。各源码变量独立配置，脚本只读取所需提交。未指定某个源码仓库时，对应的构建脚本会按固定提交获取它。PocketNT 内核与驱动源码直接在本仓库的 `kernel/`、`driver/`、`setup/`、`shell/` 目录内，不需要另行准备。

若 `hvigorw` 已在 `PATH` 中，脚本可以按 DevEco 命令行工具的目录结构推导 SDK 位置。Zig 可通过 `ZIG`、`PATH` 或当前 Python 环境的 `ziglang==0.17.0.post0` 提供。

## 本地构建

```bash
ohos/build_app.sh release
```

将 `release` 换成 `debug` 可构建 Debug HAP。只构建内核、命令行工具和原生库时，运行 `ohos/build_kernel.sh` 和 `ohos/build_host.sh`，无需 Zig 或 Hvigor；Windows 组件由上游脚本 `scripts/build_driver.sh`、`scripts/build_shell.sh` 构建。

| 产物 | 路径 |
| --- | --- |
| 未签名 HAP | `build/ohos/hap/ParallelWin-release-unsigned.hap` 或 `build/ohos/hap/ParallelWin-debug-unsigned.hap` |
| PocketNT 和镜像提取命令行工具 | `build/ohos/native/pocketnt`、`build/ohos/native/pntsetup` |
| Windows 桌面程序及客体 DLL | `build/guest/pntshell.exe`、`build/guest/pntd3d*.dll`、`build/guest/pntgl*.dll`、`build/guest/pntvk*.dll` 等 |

PocketNT 原生组件始终使用 CMake Release（`-O2 -DNDEBUG`），Windows 组件使用 Zig 的 `-O2 -s`。两组优化设置独立于 HAP 模式和签名。依赖固定到仓库里的输入，Hvigor 的打包时间可能改变包文件的字节内容。`build/` 被 Git 忽略。

## 签名真机包和发布包

将 `SIGNING_PROFILE` 指向开发者本地的签名 JSON。支持单条 HarmonyOS 签名配置，或含 `default` 签名配置的完整 DevEco 构建配置。证书、Profile 和密钥库可使用绝对路径，也可相对于签名配置文件填写。签名材料、密码和 AppGallery Connect 凭据由开发者在仓库外保管。若签名工具安装在 SDK 之外，用 `HAP_SIGN_TOOL` 指定 `hap-sign-tool.jar`。

Profile 需覆盖 `app.hackeris.parallelwin`，其 ACL 需包含 [模块清单](../ohos/app/entry/src/main/module.json5)声明的 `ohos.permission.READ_PASTEBOARD`。发布时，隐私政策中的用户授予权限应与实际发布包的声明一致。

### 调试签名 Release HAP

使用覆盖测试设备的调试 Profile。覆盖安装时，签名需兼容设备上的已装包，`VERSION_CODE` 需大于或等于已装版本号。

```bash
SIGNING_PROFILE="${SIGNING_PROFILE:?}" ohos/sign_app.sh "${VERSION_CODE:?}" hap
```

产物为 `build/ohos/hap/ParallelWin-release-signed.hap`。可在连接测试设备后安装。

```bash
hdc -t "${DEVICE:?}" install -r build/ohos/hap/ParallelWin-release-signed.hap
```

### AppGallery 发布 APP

使用发布证书及发布 Profile。`VERSION_CODE` 需大于已发布版本号，版本名称取自 [AppScope/app.json5](../ohos/app/AppScope/app.json5)。需要额外提供 Mesa Zink 时，将 `ZINK_LIBS` 指向[构建后的 Zink 目录](#构建-zink)。

```bash
SIGNING_PROFILE="${SIGNING_PROFILE:?}" ohos/sign_app.sh "${VERSION_CODE:?}" app
```

产物为 `build/ohos/app/ParallelWin-release-signed.app`。脚本验证外层 APP 签名，以及内嵌 HAP 的包名、版本、Release 模式、权限声明和运行时组件。

### 构建 Zink

在基本环境上准备 Meson、pkg-config、Bison、Flex、glslangValidator 和 Python Mako。

```bash
ohos/build_zink.sh
export ZINK_LIBS="$PWD/build/ohos/zink"
```

[构建脚本](../ohos/build_zink.sh)固定 Mesa、libdrm 的提交并应用 [鸿蒙移植补丁](../ohos/mesa.patch)。签名脚本从 `ZINK_LIBS` 将库和许可证一并加入 HAP 或 APP。

### 构建 Direct3D 12 实验组件

默认构建保留 Windows 自带的 Direct3D 12。需要单独验证硬件路径时，安装 Meson、Ninja、Wine 的 `widl` 或 MinGW 的 `x86_64-w64-mingw32-widl`，准备支持 `tarfile` 安全解包的 Python。运行以下命令。

```bash
scripts/build_d3d12.sh
export D3D12_LIBS="$PWD/build/ohos/d3d12"
ohos/build_app.sh release
```

真机安装需在同一环境中[签名打包](#签名真机包和发布包)。`D3D12_LIBS` 只将鸿蒙端渲染库和许可证加入包内。Windows 端的 `d3d12.dll`、`dxgi.dll` 按架构放在测试程序旁，见[图形验证](graphics.md#direct3d-12-实验路径)。普通打包前执行 `unset D3D12_LIBS`。

[依赖清单](../driver/d3d12/vkd3d/sources.json)固定 vkd3d-proton 和子模块的 Git 提交。首次构建自动获取源码，也可用 `VKD3D_SRC` 指向包含对应提交和子模块的本地仓库。Linux x86_64 可自动下载并校验 DXC，或用 `DXC_ARCHIVE` 指定清单中的压缩包。已安装编译器时用 `DXC` 指向可执行文件，其他主机架构也使用这个选项。

## 代码结构

| 路径 | 职责 |
| --- | --- |
| [kernel/](../kernel)、[driver/](../driver)、[setup/](../setup)、[shell/](../shell) | PocketNT 上游源码树，已含平行窗的全部改动。`driver/wgl/` 是 OpenGL 桥接 DLL 及其宿主半边，`driver/d3d12/` 是 Direct3D 12 实验组件 |
| [ohos/app/](../ohos/app) | hvigor 工程：`AppScope/` 应用配置与资源，`entry/` ArkTS 入口。`pages` 负责界面，`desktop` 负责触控、剪贴板和输入法，`windows` 负责安装介质、共享目录和客体组件 |
| [ohos/host/](../ohos/host)、[ohos/CMakeLists.txt](../ohos/CMakeLists.txt) | 鸿蒙宿主原生代码：`app` 负责应用原生接口和上屏，`session` 负责 Windows 会话和系统目录，`graphics` 负责渲染器启动与探针，`audio` 负责 OHAudio 播放，`cli` 提供独立命令行入口 |
| [ohos/mesa.patch](../ohos/mesa.patch) | Mesa 的鸿蒙移植补丁 |
| [ohos/](../ohos) 的 `build_kernel.sh`、`build_host.sh`、`build_app.sh`、`sign_app.sh`、`stage_runtime.sh`、`verify_build.py`、`build_zink.sh` | 鸿蒙宿主的构建脚本，与上游 `linux/build_desktop.sh`、`macos/build_host.sh` 同一组织方式；产物进 `build/ohos/` |
| [scripts/](../scripts)、[tests/](../tests) | 上游共享构建脚本（`build_driver.sh`、`build_shell.sh` 扩展了 OpenGL 桥接）、`build_d3d12.sh`，以及宿主和 Windows 客体探针 |

鸿蒙应用通过 Native Child Process 启动 NT 会话。会话启动早期创建 fork 服务，用于直接创建 Windows 子进程并恢复共享会话。ARM64 NT 与 Win32k 服务使用直接分发和异常分发，窗口回调在独立的宿主栈处理。宿主根据共享画面的变化区域更新 NativeBuffer，通过 DisplaySync 按需向全屏窗口提交。

## 跟踪 PocketNT 上游

本仓库是 PocketNT 的分叉，上游提交直接在 `main` 的历史里，改动直接提交到 `kernel/`、`driver/` 等目录。升级上游时合并其分支，按[验收指南](validation.md)复测：

```bash
git fetch upstream
git merge upstream/main
```

改为分叉之前的补丁序列（`pocketnt.lock`、`patches/`）保留在 `legacy/main` 分支，只作溯源。

维护应用内下载时，在 [WindowsDownload.ets](../ohos/app/entry/src/main/ets/windows/WindowsDownload.ets) 同步更新镜像名称、微软下载地址、文件大小和 SHA-256，并验证下载、校验、版本选择和安装。 [PocketNT 镜像来源说明](https://github.com/everettjf/PocketNT/blob/v0.3.1/docs/windows-image.md)
