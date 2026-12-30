# Windows wgpu Vulkan 回归测试

这个可选探针通过系统 Vulkan loader 运行真实 wgpu，不随应用打包。它只使用 Vulkan，运行时不需要窗口、音频或其他资源。

在构建机准备 Rust、Cargo 和 LLVM-MinGW，将交叉链接器加入 PATH。从仓库根目录运行以下命令。

```sh
rustup target add aarch64-pc-windows-gnullvm x86_64-pc-windows-gnu i686-pc-windows-gnu
bash tests/wgpu-vulkan/build.sh
```

脚本默认生成三种架构，也可以在命令末尾指定需要的架构，例如 `aarch64 x86`。依赖版本由 Cargo.lock 固定。构建产物位于 `out/wgpu-vulkan/wgpu-vulkan-*.exe`。

在已启用 Vulkan 的测试 Windows 中运行对应架构的 EXE，无需参数。检查标准错误流中的 Vulkan 适配器名和结果。通过时退出码为 0，最后一行包含 `4096 pixels, 0 mismatches`。用例验证 1024 个计算结果、64 列片元着色器写入和一个哨兵值，以及用线性视图渲染到 sRGB 纹理的 4096 个像素。若驱动缺少所需的片元存储写入或可变表面格式，用例会报告缺失能力并以非零状态退出。

带上可选参数 `--multiview` 可验证双视图。探针会明确请求 wgpu 的 `MULTIVIEW` 功能，使用同一渲染通道写入两个图层，分别检查 128 列片元写入、两个哨兵值和 8192 个像素。驱动无法提供两个视图时，用例会以非零状态退出。通过时最后一行包含 `8192 pixels, 0 mismatches`。

`--draw-count` 测试由 GPU 生成的绘制数量。计算着色器写入 512 组参数和一个独立的计数缓冲区。测试覆盖普通绘制、逐条间接绘制、数量已知的批量绘制和两种动态计数绘制，验证零计数、部分绘制、超出指定上限和完整绘制，共检查 90112 个像素。缺少 `MULTI_DRAW_INDIRECT_COUNT` 能力会使该模式失败。

像素验证后，每种方式各计时 10 帧，轮换执行顺序。每帧执行相同的计算和离屏渲染，等待队列完成，计时阶段不读取像素。输出编码、提交、等待及整帧耗时各自的中位数，单位为毫秒。等待时间可能包含驱动和调度开销，整帧耗时不包含窗口呈现。
