# 图形验证

Direct3D 11 通过 PocketNT 的 `pntd3d.dll` 将图形命令送往鸿蒙 Vulkan 渲染进程。OpenGL 加速使用 Windows 侧 WGL 桥接 DLL 和宿主 Mesa Zink，Zink 将 OpenGL 调用转换为 Vulkan。桌面合成与图形 API 的兼容性分别验证。 [Mesa Zink](https://docs.mesa3d.org/drivers/zink.html)

使用[包含 Zink 的签名 Release HAP](build.md#构建-zink)。没有手动设置时，平行窗在本次应用进程首次打开 Windows 前，通过独立子进程验证 Vulkan 绘制、缓冲区共享和像素读回。验证通过后开启 Direct3D 加速。随包的 Zink 还需要通过 OpenGL 绘制和读回测试。检测失败或超时后使用兼容渲染，手动设置优先。

测试程序同目录有自带的 `opengl32.dll` 时会优先加载它。复测随包驱动应使用未放置第三方 DLL 的测试目录，并从会话日志确认实际渲染器。

## 基础绘制和上屏

```bash
mkdir -p out/probes
for cpu in aarch64 x86_64 x86; do
  zig c++ -target "$cpu-windows-gnu" -std=c++20 -O2 tests/graphics.cpp \
    -o "out/probes/Graphics-$cpu.exe" -ld3d11 -lopengl32 -luser32 -lgdi32
done
```

从 Windows「运行」打开探针，每次传入一个参数。核对会话日志中的后端、像素读回和退出状态，窗口用例同时确认看得到绘制结果。

| 参数 | 验证范围 |
| --- | --- |
| `hardware`、`hardware-window`、`hardware-msaa` | Direct3D 11 硬件绘制、交换链、多重采样和有符号颜色解析 |
| `warp`、`warp-window`、`warp-msaa` | Direct3D 11 软件对照 |
| `opengl-hardware`、`opengl-textured` | Zink 上的着色器、纹理上传、索引绘制和窗口像素 |
| `opengl-present`、`opengl-framebuffer` | 交换缓冲、窗口缩放、离屏绘制、多重采样及读回 |
| `opengl-fixed-function`、`opengl-context-flags` | 兼容上下文固定管线、客户端数组，以及 Core 上下文标志 |

检查渲染子进程的启动和共享内存传递时，在探针目录打开 Windows 命令提示符，反复创建新进程。每次都应输出 `D3D11 render and readback passed`，并以 0 退出。单个进程内重复绘制只会复用已有的通道。

```cmd
for %a in (aarch64 x86_64 x86) do @for /L %i in (1,1,20) do @(Graphics-%a.exe hardware || echo FAILED %a %i)
```

## 窗口合成

用以下探针区分纹理提交、窗口合成和裁剪问题。三个架构分别编译，测试时保持桌面原始分辨率，确保窗口无遮挡。

```bash
mkdir -p out/probes
for cpu in aarch64 x86_64 x86; do
  zig c++ -target "$cpu-windows-gnu" -std=c++20 -O2 tests/dcomposition.cpp \
    -o "out/probes/dcomposition-$cpu.exe" -ld3d11 -ldcomp -lole32 -luuid -luser32 -lgdi32
  zig c++ -target "$cpu-windows-gnu" -std=c++20 -O2 tests/winrt-composition.cpp \
    -o "out/probes/winrt-composition-$cpu.exe" -lole32 -luuid -luser32 -lgdi32
done
```

- `dcomposition` 默认使用 WARP，加 `--hardware` 使用 D3D11 硬件设备。两种方式分别再加 `--large` 复测跨纹理更新。遮挡层移除后，四个象限应分别显示青、橙、蓝、红色，中心有一个跨越四个象限的白色矩形。
- `winrt-composition` 使用 Windows.UI.Composition 创建桌面目标。黑色窗口内应显示裁剪过的青色矩形，四边留白宽度不同。

探针输出 `frame ready` 后截取整屏，保留原始像素。两个程序均应以 0 退出。开发机安装 Pillow 后可执行以下检查。若截图带有窗口偏移，用 `--origin X Y` 指定探针窗口左上角。

```bash
python3 tests/check-composition.py dcomposition warp.png hardware.png warp-large.png hardware-large.png
python3 tests/check-composition.py winrt winrt.png
```

## 扩展和 GPU 兼容性

```bash
for cpu in aarch64 x86_64 x86; do
  for probe in d3d11-mips d3d11-uav-clear d3d11-depth-stencil d3d11-dual-source d3d11-snorm d3d11-border; do
    zig c++ -target "$cpu-windows-gnu" -std=c++20 -O2 "tests/$probe.cpp" \
      -o "out/probes/$probe-$cpu.exe" -ld3d11
  done
  for probe in opengl-share opengl-samplers opengl-timer opengl-dual-source \
      opengl-advanced-blend opengl-instancing; do
    zig c++ -target "$cpu-windows-gnu" -std=c++20 -O2 "tests/$probe.cpp" \
      -o "out/probes/$probe-$cpu.exe" -lopengl32 -luser32 -lgdi32
  done
done
```

Direct3D 探针覆盖 mipmap、UAV 清除、深度和模板复制、双源混合。OpenGL 探针覆盖上下文共享、采样器对象、GPU 计时、双源混合、高级混合和实例化。支持的模式及成功标记见 [各探针源码](../tests)。需要在更紧的 Vulkan 特性集上复测时，在应用私有 `files/hondows/gpu.experimental` 写入 `2` 并重开 Windows，可在支持的设备上强制使用 Vulkan 1.2 兼容路径。

- `d3d11-border` 分别使用默认硬件和 `warp`，两种模式均应输出 `D3D11_BORDER_OK`。它检查自定义边框色、线性过滤、带偏移和梯度的采样、通道聚集及运行时切换采样器。
- `d3d11-snorm` 默认使用硬件，传入 `warp` 进行软件对照。两种方式均应输出 `D3D11_SNORM_OK`。探针在一维、二维和三维纹理上检查指定 mip 和切片的有符号颜色读写、饱和混合、遮挡查询和重叠图元。另用 `hardware-msaa`、`warp-msaa` 核对各采样点和解析结果。
- `opengl-samplers` 分别使用默认参数、`core33`、`compat`，检查边框内外的像素、过滤前的颜色范围限制、运行时换色与删除采样器。3.3 核心上下文还检查纹理的红蓝通道交换。
- `opengl-dual-source` 和 `opengl-advanced-blend` 都需单独传入 `msaa` 复测多重采样。`opengl-advanced-blend` 另传入 `compat` 检查兼容上下文。

当设备缺少 Vulkan 自定义边框色扩展且采样器配额充足时，驱动用相同的纹理和采样参数分别读取透明黑边框与不透明白边框。两次结果的差值给出边框在插值中的权重。只有使用自定义边框的着色器才需要额外采样。这个方法适用于常规过滤，深度比较、最小值和最大值过滤不满足线性关系。Direct3D 路径目前仅对浮点采样结果启用此兼容处理。

部分 GPU 可以采样 `R8G8B8A8_SNORM`，但无法将它用作颜色附件。此时驱动保留原始四字节布局，直接写入时由着色器编码颜色。没有有序附件读取能力时，驱动对支持的图元列表逐图元混合，其余混合使用临时浮点附件并在每次绘制后转回有符号字节。同次绘制中多个图元覆盖同一像素时，临时附件可能保留额外精度。测试带透明叠层的应用时应与 WARP 对照。

Maleoon 916 和 920 已验证 Direct3D 11 和 Zink 的基础绘制、像素读回与窗口上屏。Vulkan 扩展、采样数和颜色附件格式取决于驱动。

有 3D 渲染进程问题时可运行[图形通道探针](../tests/graphics-transport.cpp)，验证 Vulkan 拷贝、设备时间戳以及上传和读回缓冲区。

```bash
scripts/build-shell.sh
mkdir -p out/probes
zig c++ -target aarch64-windows-gnu -std=c++20 -O2 \
  -I out/pocketnt-source/driver/umd -I out/pocketnt-source/driver/gpu \
  tests/graphics-transport.cpp out/pocketnt-source/driver/umd/client.cpp \
  -o out/probes/GraphicsTransport.exe -lntdll
```

默认检查多轮拷贝和像素内容。传入 `growth` 额外检查缓冲扩容、复用和纹理重建，传入 `hold` 可保留渲染进程用于内存采样。

## 浏览器与 ANGLE

在安装了 ARM64 浏览器的 Windows 中测试，使用浏览器随附的同一套 `libEGL.dll` 和 `libGLESv2.dll`。将它们所在目录的绝对路径作为唯一参数传给以下探针。

```bash
mkdir -p out/probes
zig c++ -target aarch64-windows-gnu -std=c++20 -O2 -municode \
  tests/angle-formats.cpp -o out/probes/AngleFormats.exe -ld3d11
```

核对 DXGI 27 至 32 的采样数、ANGLE 渲染器名称和 `ANGLE_RGBA8_OK`。再用浏览器打开 [browser-graphics.html](../tests/browser-graphics.html)，确认 Canvas、WebGL 和 WebGL 2 的像素检查均通过。页面在 90 帧检查结束后，单独统计 120 个动画回调间隔，显示 `BROWSER_GRAPHICS_OK`。回调频率只反映浏览器调度。检查 Edge 实际启用的加速项时，以 `edge://gpu` 中的各项状态为准。

## SDL 3 应用级回归

将 `SDL3_SDK` 设为解压后的 SDL 3.2.30 Windows SDK。各架构使用同架构的 `SDL3.dll`，与探针放在同一目录。 [SDL 官方发行包](https://github.com/libsdl-org/SDL/releases/tag/release-3.2.30)

```bash
for cpu in aarch64 x86_64 x86; do
  lib=x86
  if [[ "$cpu" == aarch64 ]]; then lib=arm64; fi
  if [[ "$cpu" == x86_64 ]]; then lib=x64; fi
  dest="out/probes/sdl3-$cpu"
  mkdir -p "$dest"
  zig cc -target "$cpu-windows-gnu" -O2 -I "${SDL3_SDK:?}/include" \
    tests/sdl3-renderer.c "$SDL3_SDK/lib/$lib/SDL3.lib" -o "$dest/Renderer.exe"
  cp "$SDL3_SDK/lib/$lib/SDL3.dll" "$dest/"
done
```

在开启图形加速的 Windows 会话中，分别传入 `direct3d11`、`opengl`。日志中的 `SDL_RENDERER_OK` 表示流式纹理更新、离屏像素读回、上屏与缩放通过。
