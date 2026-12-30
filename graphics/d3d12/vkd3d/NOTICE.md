# D3D12 试验组件的第三方源码

构建使用 vkd3d-proton 和 dxil-spirv。vkd3d-proton 的作者、版权声明及 LGPL 2.1 许可文本位于 `vkd3d-proton` 目录。dxil-spirv、SPIRV-Headers、Vulkan-Headers、SPIRV-Cross 和 SPIRV-Tools 的许可随各自子目录保存。dxil-spirv 内置的位码解码器和 glslang 生成器版权声明收录于 `third-party.txt`。HarmonyOS 构建同时保留 SDK 提供的 LLVM 声明。

`sources.json` 记录各源码仓库及固定提交。`profile.json` 记录实际使用的补丁、构建标识及是否启用可选的 GamePunk 代码。默认构建只使用公开源码。提供本地 GamePunk 源码的开发者需另行确认相应授权。

本项目对库的修改及构建工具位于 `graphics/d3d12` 和 `scripts/build-d3d12.sh`。修改包括 HarmonyOS 平台支持、非一致内存同步、查询结果计算和设备能力约束。分发含这些库的二进制时，请一并提供匹配的库源码、补丁、构建材料及适用的重链接方式。
