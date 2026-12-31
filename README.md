# 平行窗

平行窗将 [PocketNT](https://github.com/everettjf/PocketNT) 移植到 HarmonyOS，在支持原生子进程的 ARM64 鸿蒙平板和二合一设备上运行 Windows 11 桌面和应用。ARM64 应用原生执行，x64 和 32 位 x86 应用依赖 Windows 11 ARM64 镜像提供的兼容组件。

- 从应用内下载简体中文 Windows 11，或导入已有的 ARM64 ISO、WIM、ESD。
- 全屏使用 Windows 桌面，支持直接触控、触控板、悬浮软键盘、实体键鼠和鸿蒙中文输入法。
- 在 Windows 里直接访问下载目录和已授权的鸿蒙共享文件夹。

![平行窗在 HarmonyOS 设备上运行 Windows 11，桌面同时打开了 VS Code 和文件资源管理器](docs/images/windows-desktop.jpg)

## 开始使用

1. 在鸿蒙设备上安装平行窗。需要从源码打包时，见[构建与发布](docs/build.md)。
2. 打开应用，点击「下载 Windows 11」或「选择本地镜像」，选择并安装 Windows 版本。
3. 点击「打开 Windows」进入桌面。点右侧的悬浮箭头可以切换触控板、打开软键盘或通过电源按钮关机。

使用有权使用的 Windows 11 ARM64 安装介质。仓库和应用包均不包含 Windows 安装文件。Windows 应用的音频、网络和不同 GPU 的兼容性仍需验证。

## 文档

- [使用指南](docs/usage.md)涵盖镜像、中文输入、共享文件和重装。
- [构建与发布](docs/build.md)涵盖构建工具、签名、代码目录和 PocketNT 补丁维护。
- [验收指南](docs/validation.md)涵盖构建机冒烟测试和真机回归。
- [图形验证](docs/graphics.md)涵盖 Direct3D、OpenGL、Vulkan 和 GPU 兼容性。
- [Explorer 性能诊断](docs/explorer-performance.md)涵盖首窗、盘符加载和系统调用采样。

## 许可证

[GPL-3.0](LICENSE)

安装包附有 PocketNT 的许可证和[名称、图标附加条款](https://github.com/everettjf/PocketNT/blob/v0.3.1/ADDITIONAL-TERMS.md)。
