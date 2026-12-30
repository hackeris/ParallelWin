# 图形验证

默认模式在应用首次打开 Windows 前启动独立子进程，验证 Vulkan 绘制、缓冲区共享和像素读回。通过后启用硬件加速。探测失败或超时后使用兼容渲染，用户在设置中手动选择的模式优先。

| Windows 接口 | 渲染路径与验证范围 |
| --- | --- |
| Direct3D 8、9 | 使用 Windows 自带运行库，单独核对设备创建、绘制和读回。Direct3D 8 只在提供 `SysWOW64/d3d8.dll` 的镜像上测 x86。 |
| Direct3D 10、10.1、11 | 由 `pntd3d.dll` 向鸿蒙端 Vulkan 渲染进程提交命令。用 WARP 对照像素、查询结果和交换链行为。 |
| Direct3D 12 | 默认使用系统运行库。应用目录内的[实验组件](#direct3d-12-实验路径)面向指定的 ARM64 和 x64 测试程序。 |
| OpenGL | 默认 ICD `pntgl.dll` 报告 OpenGL 3.3，使用 Direct3D 11。包含 [Zink](build.md#构建-zink) 的包可使用单独的 WGL 桥接，自动模式还会测试 Zink 绘制和读回。 |
| Vulkan | Windows Vulkan 加载器通过 `pntvk.dll` 访问宿主 GPU。实例最高支持 Vulkan 1.1。物理设备按宿主能力报告 1.0 或 1.1，扩展、队列和格式以 Windows 侧查询为准。 |

这些路径共享桌面上屏环节。测试时分别核对设备名称、离屏像素和窗口内容。应用自带的 DLL 可能改变渲染路径，验证系统驱动时请用干净的测试目录。

默认 OpenGL 驱动会复用相同编译输入生成的着色器字节码。每个进程最多保留 96 项、共 1 MiB 的源码和字节码。再次启动程序时，驱动可以从 Windows 用户本地应用数据目录的 `PntGLCache` 读取字节码，磁盘用量上限为 16 MiB。缓存键包含编译器、驱动、目标阶段、入口、选项和完整源码的摘要。遇到文件损坏、占用或目录重定向到其他卷时，驱动重新编译。删除缓存只会使后续启动需要重新编译。

Vulkan 窗口优先让 GPU 直接把交换链图像写入鸿蒙原生缓冲区。每条交换链有独立的缓冲区，win32k 在 GPU 完成并同步缓存后将画面排队呈现。应用可以在等待垂直同步时准备下一帧，写入同一缓冲区之前会等待读取结束。窗口绘制和桌面合成仍由 CPU 参与。原生缓冲区分配、导入或映射失败时，驱动回退到普通读回路径，优先选择带 CPU 缓存的内存。

对于完全可见、不透明且不需要缩放的窗口，整帧呈现可以把客户区的完整像素行直接写入共享桌面，边框与圆角仍由合成器处理。遇到遮挡、移动、插入光标、窗口读回等操作时，系统先还原窗口像素。该优化省去一次中间复制，CPU 仍需将应用画面写进桌面。

图形加速开启时，桌面由独立线程持有 EGL 上下文，按垂直同步节奏呈现。支持 GLES 3.1、片元着色器存储缓冲区和 `GL_EXT_buffer_storage` 时，CPU 将 Windows 桌面的 BGRA 变更区域复制到持久映射的缓冲区，GPU 直接从中取色。写入前检查上一帧的 GPU 栅栏，尚未完成时保留上次提交的序号，下一次合并更新。上传期间源画面变化也会触发重试。

持久映射不可用时，桌面通过可复用的 GLES 3.0 纹理上传。EGL 创建或交换失败时，本次会话改用 CPU 写入原生窗口缓冲区。分辨率取自 XComponent 的实际像素，输入和悬浮控件使用鸿蒙布局坐标。

在 Linux 构建机上运行 `scripts/prepare-pocketnt.sh` 后，运行 `python3 tests/desktop-gles/run.py` 验证色彩、局部更新、尺寸变化、并发写入和失败回退。需要 C++20 编译器、pkg-config、libuv、X11、Mesa EGL 和 GLES 开发文件以及 xvfb-run 和 xauth。此项测试使用软件渲染，只验证正确性。

在可调试的设备上，将应用私有目录 `files/hondows/trace.display` 写为 `3`，重开 Windows 后采集同目录的 `display.log`。每个会话单独保存一份，测试完将开关写回 `0` 并重开 Windows。用 `python3 tests/desktop-gles/timing.py display.log` 查看上传方式、提交耗时和帧间隔。提交耗时包含准备数据及交给原生窗口的时间，等待垂直同步的时间单独统计。桌面提交频率不能代表游戏引擎的渲染帧率。

比较同一段 1280×720 窗口的整帧更新时，可加 `--bytes 3686400 --trim 60`。脚本按匹配的更新划定起止位置，各跳过首尾 60 次，再统计其间的全部提交。光标、窗口遮挡和长间隔都保留在样本中。

### 共享桌面缓冲区实验

使用 [独立测试构建](../tests/desktop-vulkan) 可以测量 Vulkan 直接读取共享桌面的开销。默认包仍使用 EGL。Linux 构建机需要 C++20 编译器和 `glslangValidator`。在项目根目录执行以下命令，输出目录必须尚未创建。

```sh
mkdir -p out
c++ -std=c++20 -O2 -pthread tests/desktop-vulkan/frame_gate_test.cpp -o out/frame-gate-test
out/frame-gate-test
tests/desktop-vulkan/prepare.sh out/desktop-vulkan
```

脚本从当前提交导出独立的源码树。进入该目录，按[构建说明](build.md)配置依赖并生成测试 HAP。启用图形加速和上屏计时后，核对 `display.log` 中的 `vkwsi map valid=1` 和连续的 `vkwsi_frame`，同时检查画面、窗口缩放和退出。仅看到桌面可能是 CPU 回退。实验路径需要宿主提供能跨进程映射的原生缓冲区和一致的可见内存。GPU 栅栏未完成时，桌面写入方会等待，驱动失去响应时可能阻塞桌面。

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
| `opengl-hardware`、`opengl-textured` | 着色器、纹理上传、索引绘制和窗口像素 |
| `opengl-present`、`opengl-framebuffer` | 交换缓冲、窗口缩放、离屏绘制、多重采样及读回 |
| `opengl-fixed-function`、`opengl-context-flags` | 兼容上下文固定管线、客户端数组，以及 Core 上下文标志 |

检查渲染子进程的启动和共享内存传递时，在探针目录打开 Windows 命令提示符，反复创建新进程。每次都应输出 `D3D11 render and readback passed`，并以 0 退出。单个进程内重复绘制只会复用已有的通道。

```cmd
for %a in (aarch64 x86_64 x86) do @for /L %i in (1,1,20) do @(Graphics-%a.exe hardware || echo FAILED %a %i)
```

## 驱动回归

在[构建环境](build.md#构建环境)中运行 `python3 tests/drivers.py build`，把 `out/driver-tests` 整个目录复制到测试 Windows，执行 `run.cmd`。将生成的 `report.txt` 复制回构建机，运行 `python3 tests/drivers.py check report.txt`。检查器核对每组程序、运行模式、退出码和预期结果，也会拒绝中断或拼接的报告。

窗口测试期间请保持桌面在前台。

- `display-color` 通过活动显示路径查询 Windows 虚拟显示器。两版高级色彩接口均应返回 8 位 RGB 与 SDR，白电平应为 SDR 参考值的 100%。测试还会传入错误的目标编号和过短的数据结构，检查系统拒绝请求。
- `display-interop` 交叉检查 DXGI 和 WinRT 的 sRGB 原色、D65 白点、亮度与 80 尼特 SDR 参考白。通过窗口和显示器分别获取颜色信息，都要能订阅再取消颜色变化通知。
- `file-volume` 从普通文件和目录句柄查询卷是否已挂载，检查同步调用和异步完成通知。从映射盘运行可以同时检查系统盘和映射盘。
- `paint-frame` 在 `WM_NCPAINT` 中再次查询、绘制、刷新或更新客户区，检查窗口边框与客户区的绘制顺序，以及回调中新增的更新区域。
- `paint-reentry` 在 `WM_ERASEBKGND` 回调中查询更新区域，检查同一区域不会重复擦除、回调中的新请求仍然生效，以及窗口拒绝擦除时 `BeginPaint` 返回的 `fErase`。
- `vulkan-maintenance3` 核对描述符数量限制和布局支持。`vulkan-texture template` 和 `vulkan-descriptor-stream` 检查通过模板更新的资源。Windows 端按模板偏移和步长读取应用数据，沿用普通描述符的批量传输路径。
- `vulkan-push` 检查命令缓冲区内直接更新的描述符和模板，核对 1542 个计算结果。`vulkan-texture push` 和 `vulkan-cube-array push` 还检查增量写入、不可变采样器与立方体阴影纹理。
- `vulkan-storage-formats`、`vulkan-shader-types` 和 `vulkan-geometry` 检查图像格式、8 位和 16 位存储、算术与着色器阶段间传输。着色器用例还覆盖非标准向量偏移，以及存储缓冲区和工作组中的指针选择。每项能力按宿主实际支持情况分别启用。
- `vulkan-indexing` 按设备能力分别测试统一缓冲区、存储缓冲区、采样图像和存储图像数组。它在每次工作组调用中使用一致的动态下标，对照固定下标的结果，并检查缓冲区两侧的数据未被改写。
- `vulkan-multiview` 和 `vulkan-multiview renderpass2` 用两代渲染通道接口检查非连续视图、输入附件和遮挡查询。支持多视图时需核对 7 层共 28672 个像素。若设备报告扩展不可用，该项仅检查能力协商。
- `vulkan-cube-array` 检查立方体数组、阴影比较、分离采样器和动态下标。已确认存在深度比较问题的 Maleoon 916 驱动只在支持描述符索引且容量足够时公开此能力。阴影比较使用同一图像的立方体视图，普通采样和尺寸查询保留数组视图。
- `vulkan-external` 验证设备和驱动标识的一致性，以及外部内存、信号量和栅栏的能力查询。Windows 句柄暂不能在这条路径上导入或导出。`vulkan-layered` 比对 256 层帧缓冲的清除区域和像素值。
- `vulkan-memory2` 验证 `VK_KHR_get_memory_requirements2` 与 `VK_KHR_dedicated_allocation`。对照缓冲区和图像的大小、对齐与内存类型，检查专用分配后两轮传输的 8192 个像素。
- `vulkan-core11` 在应用申请 Vulkan 1.1 且物理设备支持时，不显式启用 KHR 扩展，直接通过系统加载器检查核心入口、设备组和队列。`vulkan-subgroup` 运行 SPIR-V 1.3 计算着色器，按设备声明的子组操作逐项比对结果。报告中的 `limited to 1.0` 表示这次只验证了版本回退。
- `vulkan-storage-class` 验证 `VK_KHR_storage_buffer_storage_class` 的协商、存储缓冲区长度及原子操作。宿主支持该功能时，Windows 应用可通过 Vulkan 1.0 设备扩展使用它。
- `vulkan-dual-window` 同时呈现两个窗口，销毁其中一条交换链后继续核对另一条的像素。
- `gl-present` 对照 OpenGL 读回、窗口像素和桌面截图，并在调整窗口尺寸后重测。`gl-cover` 验证遮挡和恢复，`gl-sparse` 验证相距较远的 OpenGL 和 GDI 窗口同时更新。
- `gl-shader-shapes` 检查着色器中的嵌套结构体、矩阵缩放和一维数组纹理的各级尺寸。不同形状的矩阵转换要保留公共区域，新增元素按单位矩阵填充。
- `gl-integer-sampling` 验证有符号和无符号整数纹理的精确采样，包括寻址、数组层、边框、分量重排和 mip 选择。`gl-shader-expressions` 检查重载解析和动态索引写入，确保带副作用的表达式只执行一次。
- `gl-pack-alias` 将同一缓冲区用于像素回读、顶点和纹理数据，检查每次写回后其他用途都能读到新值。`gl-uniform-updates` 检查数组、矩阵、布尔值、填充和重复更新。
- `gl-stage-store` 在独立临时目录检查缓存键、容量、损坏恢复、文件占用与重定向。`gl-stage-parallel` 用四个独立上下文并发链接 160 个程序，逐个验证绘制结果。`gl-uniform-block` 检查更新、映射与复制后，后续绘制可读到新的常量数据。
- `gl-enable-state` 检查默认启用状态、不同绘制目标的混合开关和属性堆栈恢复。`gl-primitive-restart` 还验证同一个索引缓冲区在加入或移除重启标记后立即生效。
- `gl-provoking` 在固定管线和 GLSL 下对照平面着色的像素，检查默认末顶点、首顶点、邻接图元、图元重启、属性栈和 WGL 上下文切换。宿主支持按管线选择顶点时优先使用 `VK_EXT_provoking_vertex`。缺少这项能力时，普通绘制按图元重排索引。带几何着色器或变换反馈的绘制必须保留原有输入顺序，这种回退无法保证末顶点着色。
- `d3d11-raster-order` 交替使用两个 D3D11 设备，核对光栅状态和常量缓冲区。传入 `native` 时要求驱动成功协商顶点选择，输出应包含 `private=1`。传入 `warp` 时只验证系统软件设备的默认行为。无参数模式可在不支持该扩展的设备上运行。
- `gl-primitive-restart` 对照 14 种图元和三种索引宽度的绘制结果。每次遇到重启索引，当前分段末尾不完整的图元都必须丢弃。测试覆盖客户端数组、索引缓冲区、单次和批量间接绘制。
- `gl-indirect` 同时检查窗口像素和变换反馈，覆盖起始实例、索引偏移、间接批量绘制、非对齐输入、实例分频和无效命令。默认 ICD 用 GL 缓冲区已有的副本读取命令。输入能直接绑定时，同一批次共享绘制状态，按命令调用 Direct3D 11 的实例绘制。
- `gl-finish` 在单缓冲和双缓冲窗口中分别验证同步。调用 `glFinish` 返回时，此前插入的栅栏必须已完成。`glFlush` 只需保证工作已提交。
- `gl-client-arrays` 使用分开存放的位置和颜色数组，检查单次绘制的数据超过上传缓冲区容量时，前面上传的属性仍然有效。
- `d3d11-constant-window` 检查局部常量缓冲区的可见范围和越界读零。`d3d11-descriptors` 与 `gl-stage-textures` 检查切换绘制资源后使用的绑定是否正确。
- `d3d11-shared` 用两台逻辑设备交替写入同一纹理，分别检查 NT 句柄和旧式共享句柄。持锁设备销毁后，等待方应收到 `WAIT_ABANDONED`。`gdi-memory` 检查 DXGI 返回的内存 DC 及其选入的位图。
- `d3d11-pass-overlap` 交替绘制多个目标，检查提前提交已完成的渲染工作时，查询结果、最终像素和提交完成信号是否仍然正确。
- `vulkan-memory2 groups` 通过 Windows Vulkan 加载器枚举设备组，核对物理设备句柄，使用显式设备组创建设备并读回 8,192 个像素。每张可用的显卡单独成组，暂不支持多卡协同渲染。
- `vulkan-device-group` 和 `vulkan-window group` 验证 `VK_KHR_device_group` 的单卡路径，包括设备掩码、带起点的计算调度、交换链图像别名、渲染区域和获取下一帧。所有命令都限定在创建该设备时选中的一张显卡上。
- `vulkan-submit` 验证队列提交、信号量、等待任一或全部栅栏和跨包传输。多栅栏测试交替交换数组顺序，每次等待返回即读取持久映射，检查已完成的写入是否对应用可见。
- `vulkan-clip` 检查着色器裁剪距离，`vulkan-maintenance1` 检查负高度视口、绕序和命令池回收。`vulkan-cube-shadow` 检查立方体阴影纹理的比较参考值。
- `vulkan-drawparams` 和 `vulkan-drawpush` 的计数模式由 GPU 生成绘制命令和数量。支持该能力时检查 `VK_KHR_draw_indirect_count enabled`、图像和实例编号。也可以在 wgpu 测试中使用 `--draw-count` 对照批量与逐条提交的开销。
- `vulkan-descriptor-stream` 在两个逻辑设备上交替分配不同布局的描述符集，覆盖并发写入、描述符复制和重置后重新分配。计算着色器的 3078 个结果都应与 CPU 计算一致。

需要验证 WGSL 计算、片元存储写入和 sRGB 视图时，可运行[独立的 wgpu Vulkan 测试](../tests/wgpu-vulkan/README.md)。

### Blender 实体视图

将 [Blender 测试脚本](../tests/blender) 中的两个文件放到同一个目录，在 Windows 中运行 `viewport.cmd "Blender 可执行文件的完整路径"`。解压的 `blender-3.6.23-windows-x64` 目录与脚本同级时可直接运行 `viewport.cmd`。

脚本以出厂配置启动一个独立的 Blender 进程，禁用自动执行并关闭声音。它使用默认立方体，先显示左侧红色方块，再把它旋转、移动到右侧并改为青色。脚本分别核对两张视口图和两张完整窗口截图中的颜色与位置。成功时 `result/status.txt` 末行包含 `PW_BLENDER OK pixels True True`，四条 `SHOT` 记录中均有采样统计。窗口截图读取失败或显示了上一帧时，该项测试失败。核对 `INIT` 行的设备和驱动，可以确认运行时选择的渲染路径。

连续重绘时运行 `viewport.cmd "" timing`。可将空字符串换成 Blender 的路径。脚本分别显示 1 个和 100 个立方体，每组先预热两次，再记录 60 帧变换与窗口重绘的耗时。第 30、60 帧保存窗口截图，检查方块的颜色和位置。截图耗时不计入帧时间。查看 `result/status.txt` 和 `result/objects-*.csv`，这里的帧率只代表这两组脚本的重绘速度。

### Godot OpenGL 和 Vulkan

将 [godot 测试工程](../tests/godot) 整个目录和 Windows 版 Godot 4.4.1 或 4.8 放在同一目录，分别用 ARM64、x64 和 x86 的原版可执行文件运行。以下命令假定已将对应的程序命名为 `godot.exe`。

```bat
godot.exe --path godot --rendering-driver opengl3 --rendering-method gl_compatibility --audio-driver Dummy --resolution 320x240 --log-file opengl.log
godot.exe --path godot --rendering-driver vulkan --rendering-method mobile --audio-driver Dummy --resolution 320x240 --log-file mobile.log
godot.exe --path godot --rendering-driver vulkan --rendering-method forward_plus --audio-driver Dummy --resolution 320x240 --log-file forward.log
```

检查日志中的渲染路径和设备名。第一组应打印 `GODOT_OPENGL_OK`，另两组应打印 `GODOT_VULKAN_OK`。三组都应以 0 退出。工程关闭了其他图形后端的回退，在第 3、7、11 帧读回旋转立方体，分别核对背景、中心颜色、纹理色带和画面变化。

### Wine Direct3D 11 测试

[测试脚本](../tests/wine-d3d11.py)从固定的 Wine 源码构建 ARM64、x64、x86 测试程序。它为原测试增加分组入口，保留测试代码和设备选择逻辑。构建机需要 Autoconf、GNU Make、Bison、Flex、Clang、LLD、LLVM 工具和 curl。让同一版本的 LLVM 工具优先出现在 `PATH` 中。

```bash
python3 tests/wine-d3d11.py build
```

可用 `--archive` 指定同一份源码包，脚本会核对 SHA-256。将 `out/wine-d3d11` 复制到测试 Windows。运行 `run.cmd` 测硬件路径，另存 `report.txt` 后运行 `warp.cmd` 测软件对照。硬件报告用 `python3 tests/wine-d3d11.py check report.txt` 检查，软件报告用 `python3 tests/wine-d3d11.py check --warp report.txt` 检查。脚本会核对加载的适配器并分架构汇总断言、失败和跳过数量。跳过项单独列出，常见原因有设备不支持某种多重采样倍数，或指定的特性级别不支持该操作。

`test_desktop_window` 会直接向 Windows 桌面窗口呈现红色。测试结束后重启 Windows 会话即可恢复桌面。每次运行会覆盖同目录下的报告。

视频解码单独运行 `video.cmd` 或 `video-warp.cmd`，检查报告时加 `--video`，软件对照再加 `--warp`。硬件驱动尚未提供 H.264 解码配置，查询可能返回 `E_INVALIDARG`，检查器会报告失败。NV12 纹理读写通过不代表视频解码可用。

## Direct3D 12 实验路径

先按[构建说明](build.md#构建-direct3d-12-实验组件)打包并安装实验 HAP，在 Windows 中启用图形加速。将 `out/d3d12/aarch64` 或 `out/d3d12/x86_64` 复制到测试目录，两种架构分开放置。保持两个 DLL、测试程序及着色器同目录，避免覆盖系统 DLL。

可将对应架构的两个 DLL 放在 Godot 4.8 可执行文件旁，使用相同的[旋转立方体工程](../tests/godot)检查 D3D12。此用例用于定位兼容性问题，只有驱动名、图像和退出码均通过检查时才算成功。`--` 后的参数由测试脚本读取，回退到其他驱动时会判定失败。

```bat
godot.exe --path godot --rendering-driver d3d12 --rendering-method mobile --audio-driver Dummy --resolution 320x240 --log-file d3d12.log -- --expect-d3d12
```

日志应包含 `Renderer d3d12` 和 `GODOT_D3D12_OK`，退出码应为 0。

设备接受 FL 11_0。应用可用 `CheckFeatureSupport` 查询特性级别、着色器模型和可选能力。桥接层最多报告 Shader Model 6.0。仅计算阶段支持子组操作的设备在满足 DXIL 布局、整数和子组要求时可运行普通 SM 6.0 着色器，`WaveOps` 仍为假。创建管线时会检查着色器声明的可选指令需求。用 `pw12-draw.exe` 检查能力协商、可选指令和随后的绘制与计算结果。

呈现时，vkd3d 将交换链图像复制到与 win32k 共享的鸿蒙原生缓冲区，GPU 按实际行宽写入。这样可以省去 CPU 逐行去除填充和复制整帧的步骤。设备或组件不支持共享时，使用 D3D12 读回堆。两条路径都会等待 GPU 完成，再将画面绘制到窗口。

非压缩、仅供采样的彩色纹理允许使用设备支持的长边，像素数仍限制在 4096 × 4096 以内。渲染目标和深度缓冲的单边上限仍为 4096。单进程资源记账超过 192 MiB 时，驱动根据系统可用内存、普通纹理可用的本地堆和可选的 Vulkan 内存预算按需放行，最多 1 GiB。该上限不包含游戏自身的内存和驱动内部的全部开销。

单边上限为 8192 的设备可将偶数长边的图集沿中线分成两块，放进同一张物理纹理，逻辑长边最多 16384。上传和读回保持原始行距，GPU 在复制和采样时处理分界。这个布局限于单层、单级、单张二维纹理的像素着色器，要求一次隐式 LOD 采样，且采样器使用最近点和边缘钳制。纹理数组、同一个像素着色器中的多次纹理采样和线性过滤尚不支持这种布局。设备原生支持 16384 时直接使用原图。

- `pw12.exe` 验证设备、队列、资源和同步。`pw12-draw.exe` 进一步验证绘制、多个渲染目标、描述符复制、资源复制和命令包复用。每次运行后查看同目录的 `pw12.log`。
- `pw12-draw.exe` 在创建设备前验证根签名的序列化、反序列化和 1.0、1.1 两种版本间的转换，成功标记为 `D3D12_ROOT_CODEC_OK`。Windows DLL 在进程内完成这些操作。宿主在 `CreateRootSignature` 时另行检查布局能否执行。
- 实验驱动最多接收 12 个根参数，每张描述符表最多包含 16 段连续范围。CBV 和 UAV 可与 SRV 混排，CBV 和 UAV 必须位于表的前 16 个槽位。采样器使用独立的表。`pw12-draw.exe` 在两次提交间修改映射的常量缓冲区，检查按 SRV、CBV、SRV 顺序绑定时静态和动态采样器的输出。旧版 Windows DLL 只会上传首个槽位的 CBV，宿主会拒绝需要其他 CBV 位置的根签名。
- `pw12-draw.exe --sparse` 验证稀疏寄存器、三个寄存器空间和分段写入的计算根常量。64 个线程的结果全部匹配时输出 `D3D12_SPARSE_OK`。
- Linux 上构建 D3D12 后，可运行 `tests/d3d12/build-phi.sh`。脚本使用随 DXC 提供的汇编器生成 `phi.dxil`，也可通过 `DXC_SDK` 指定开发包目录。将该文件与测试程序放在同一工作目录，执行 `pw12-draw.exe --phi`。第一个循环的 PHI 指令保留一个不可达的前驱。第二个循环有两条路径返回循环头，每条路径传入不同的值。测试在 GPU 上核对 64 个线程的结果，成功时输出 `D3D12_PHI_OK`。
- `pw12-draw.exe --storage` 在计算队列上对 18 种标准格式逐一上传、读写两次并逐像素校验，成功标记为 `D3D12_TYPED_UAV_OK`。Typed UAV 支持单层、单级、单采样的二维纹理，每张描述符表最多绑定 8 个连续 UAV。缓冲区的根描述符仍走独立路径。只有设备和驱动都支持完整格式组时才报告 `TypedUAVLoadAdditionalFormats`。
- `pw12-draw.exe --color-uav` 在同一张 RGBA8 无类型纹理上用 RTV 清屏，再用 UAV 连续读写两次。分别验证独立分配和放置在指定堆偏移的纹理，每个像素都应读回 RGBA 值 `16,32,64,128`。成功标记为 `D3D12_COLOR_UAV_OK`。此路径要求 GPU 支持同时用于采样、存储和颜色附件的可变格式图像。
- `pw12-draw.exe --large-heap` 在 65,536 项资源堆的最后一个槽位运行 `--storage` 的 18 种格式测试。驱动依据 Vulkan 的每阶段限制、各类描述符限制和总量限制选择 65,536、16,384 或 1,024 项容量。创建小堆只按申请数量分配。此测试要求设备支持最大容量。
- `pw12-draw.exe --buffers` 对比普通缓冲区、禁止着色器读取的缓冲区和允许无序访问的缓冲区，输出三条 `resource copies PASS`。按 [Unmap 接口约定](https://learn.microsoft.com/windows/win32/api/d3d12/nf-d3d12-id3d12resource-unmap)，即使写入范围提示为空或只覆盖开头 64 字节，GPU 也应读到本次写入的完整内容。测试还会让计算着色器写入 288 KiB 和 1 MiB 缓冲区的末尾，并在独立复制队列上逐字核对两轮 1 MiB 传输。
- `pw12-draw.exe --indirect` 检查单一 Draw、DrawIndexed 和 Dispatch 签名，覆盖带填充的参数、复制到 DEFAULT 的参数和更新上传数据后重复提交。支持间接绘制计数的设备还可运行 `--indirect-count` 验证计数为零时不绘制。成功标记为 `D3D12_INDIRECT_OK`。每次提交最多 1,024 条间接操作。参数须来自上传缓冲区或可追踪的复制，暂不支持 GPU 写入的参数、间接更改根绑定和带计数的 Dispatch。
- `pw12-draw.exe --placed` 在同一默认堆放置两张采样纹理，检查堆对象释放、复制队列和跨队列读回。`flip.exe --copy-queue` 验证交换链拒绝复制队列，随后以直接队列呈现。
- `pw12-draw.exe --typeless --placed --shadow` 验证 RGBA8、BGRA8、R8、R32 和 RGBA32 无类型二维采样纹理。前两种格式在同一张纹理上按线性、sRGB、线性切换视图，检查绿色通道依次读到 128、55、128。还会单独检查无类型纹理的放置、跨队列复制和深度图采样，成功标记为 `D3D12_TYPELESS_OK`、`shadow PASS`。
- `pw12-draw.exe --atlas` 用 RGBA、BGRA 和 R8 三种格式在横向和纵向图集之间复制跨越接缝的矩形，校验分配大小、行距和读回内容。再运行 SDL3 用例中的 `Atlas.exe`，交替绘制 512 × 14272、16384 × 32 和普通纹理，检查边缘、接缝和局部更新，成功时输出 `SDL_ATLAS_OK`。
- `python3 tests/d3d12/build-city.py --small-resources` 构建微软 D3D12SmallResources。在 `out/d3d12-small` 对应架构目录运行 `check-small.exe --require-local`，测试 77 张棋盘格纹理从放置资源切到独立分配，再切回放置资源。成功标记为 `D3D12_SMALL_OK`。目前支持在默认堆中放置不重叠的单层采样纹理，实际对齐以设备返回值为准。
- `python3 tests/d3d12/build-mini.py` 编译微软 MiniEngine 的命令队列管理器、分配器池和本项目的计算用例。在 `out/d3d12-mini` 对应架构目录运行 `check-mini.exe`，检查复制、计算、直接队列之间的 GPU 等待、分配器复用和 2,048 个计算结果。成功标记为 `D3D12_MINI_QUEUES_OK`。在途资源的跨队列依赖检查依赖有序的栅栏信号。多个生产者对同一栅栏写入旧值时，驱动可能拒绝尚未确认安全的交接。
- `flip.exe` 检查窗口呈现、缓冲轮转、格式切换和尺寸改变，成功时输出 `D3D12_DXGI_OK`。运行 `flip.exe --bench` 可在 1281×721 下检查非对齐行宽，预热后测量 160 次关闭垂直同步的 `Present` 和 `Present1` 调用。报告的毫秒数只覆盖这些调用，实际显示帧率需在宿主端测量。
- `flip.exe --unscaled` 验证 `DXGI_SCALING_NONE`，覆盖等尺寸、窗口小于图像和窗口大于图像的情况，成功时输出 `D3D12_DXGI_UNSCALED_OK`。
- `python3 tests/d3d12/build-sdl3.py` 构建 SDL3 的 D3D12 用例。可设置 `SDL3_SDK` 指向 SDL 3.2.30 的 Windows VC SDK。进入 `out/d3d12-sdl` 下的对应架构目录运行 `Renderer.exe direct3d12`，检查离屏纹理更新、窗口内容、尺寸变化及 `SDL_RENDERER_OK`。再运行 `Sprites.exe direct3d12`，检查交替纹理、裁剪、点绘制和 `SDL_SPRITES_OK`。日志中的 `draw_read_us` 包含像素读回耗时。
- `python3 tests/d3d12/build-hello.py` 构建微软的 HelloTriangle、HelloTexture、HelloFrameBuffering、HelloConstBuffers 和 HelloBundles。在 `out/d3d12-hello` 各示例的架构目录中运行 `check-hello.exe`，它会启动示例并独立检查窗口像素。离线构建可指定 `DIRECTX_SAMPLES_SRC` 和 `DIRECTX_HEADERS_SRC`。
- `python3 tests/d3d12/build-city.py` 构建微软 D3D12Bundles 城市场景，使用动态采样器、BC1 纹理和深度缓冲。在 `out/d3d12-city` 对应架构目录中运行 `check-city.exe`，保持窗口在前台。检查器会比对建筑像素、转动视角、复位后再次比对。离线构建还需指定 `DIRECTXMATH_SRC` 和 `PIXEVENTS_SRC`。
- `python3 tests/d3d12/build-city.py --dynamic-indexing` 构建微软 D3D12DynamicIndexing 场景，验证 120 种材质的动态纹理索引，以及顶点和像素着色器分别绑定到 `b0` 的两种资源。在 `out/d3d12-dynamic` 的对应架构目录运行 `check-city.exe`。检查器会转动相机并复位，成功时输出 `D3D12_DYNAMIC_CITY_OK`。
- `pw12-draw.exe --shadow` 验证只写深度的绘制。它通过 `D32_FLOAT` 视图绘制深度，再以 `R32_FLOAT` 视图采样同一资源，逐像素检查写入值和清除值。
- `python3 tests/d3d12/build-city.py --multithreading` 构建使用传统资源屏障的微软 D3D12Multithreading 示例。在 `out/d3d12-threads` 对应架构目录运行 `check-threads.exe --require-local`。程序检查本地 DLL、阴影场景初始颜色和相机移动后的画面。成功时输出 `D3D12_THREADS_OK`。同一次提交中的多份命令列表共享资源状态，每份列表保留独立的绘制状态。
- 运行 `pw12-draw.exe --queries` 可检查遮挡查询和 64 位绘制条件。运行 `python3 tests/d3d12/build-city.py --predication` 构建微软 D3D12PredicationQueries 场景，再到 `out/d3d12-queries` 对应架构目录中运行 `check-queries.exe`。程序会核对完全遮挡、部分可见和完全可见的画面，成功时输出 `D3D12_QUERIES_OK`。当前仅支持对绘制命令设定条件。
- 在支持时间戳的设备上运行 `pw12-draw.exe --queries --timestamps`。程序读取直接队列的计时频率，连续三轮在绘制前、中、后记录 GPU 时间戳，检查同一组结果写入两个不同位置后是否一致。日志分别给出 GPU 绘制区间、CPU 提交命令和等待完成的时间。
- `python3 tests/d3d12/build-amd.py` 构建 AMD HelloD3D12。在 `out/d3d12-amd` 的架构目录中依次运行 `check-amd-quad.exe`、`check-amd-animated.exe`、`check-amd-texture.exe`。纹理示例的入口会先初始化 COM 以便使用 WIC 读取 JPEG。离线构建可指定 `AMD_HELLOD3D12_SRC`。
- `python3 tests/d3d12/build-imgui.py` 构建 Dear ImGui 的 Win32 示例和离屏测试，也可用 `IMGUI_SRC` 指定源码目录。在 `out/d3d12-imgui` 的对应架构目录中运行 `gui.exe`，检查 `gui.log`，再运行 `imgui.exe` 验证输入、拖动和颜色变化。
- `python3 tests/d3d12/build-nuklear.py` 构建 Nuklear 的 Direct3D 12 示例，可用 `NUKLEAR_SRC` 指定源码目录。在 `out/d3d12-nuklear` 的对应架构目录中运行 `check-nuklear.exe` 验证菜单展开、收起和像素变化。使用实验 DLL 运行 `check-indices.exe` 验证无界纹理表的两个有效槽位。未写入的槽位和越界下标应在提交绘制前被拒绝。
- 运行 `tests/d3d12/build-stream-latency.sh` 后，在 `out/d3d12-stream` 的对应架构目录中执行 `stream.exe`。它用三种不同大小的缓冲区测试上传，通过 GPU 复制并回读核对内容，成功时输出 `D3D12_STREAM_OK`。设置 `D3D12_BASE_LIBS` 指向另一组按架构存放的 DLL，即可在 `base` 子目录中运行同一测试进行对照。`submit_median_us` 和 `submit_p95_us` 从 `Unmap` 开始计时，直到 `ExecuteCommandLists` 返回。`write_submit_median_us` 还包括应用写入数据的时间。`write_fence_median_us` 和 `write_fence_p95_us` 从写入开始计时，直到 GPU 复制完成并唤醒应用。
- `python3 tests/d3d12/build-cdda.py` 校验并解压原版 x64《大灾变：黑暗之日》。可用 `CDDA_ARCHIVE` 指定离线 ZIP。在 `out/d3d12-cdda/x86_64` 运行 `check-cdda.exe`，测试自带的 RetroDays 贴图，也可加 `--ultimate` 测默认高清贴图。程序为每次测试创建独立目录，检查本地驱动、SDL 的实际渲染器、主菜单、教程画面、按键后场景移动一格及正常退出。成功标记为 `D3D12_CDDA_OK`。
- `python3 tests/d3d12/build-powder.py` 准备原版 The Powder Toy 和独立测试程序。可用 `POWDER_BIN_DIR` 指向已下载的上游发行文件。在 `out/d3d12-powder` 的对应架构目录中运行 `check-powder.exe`。测试程序使用独立配置离线启动游戏，让 SDL2 选择 D3D12，检查模块、工具栏颜色、画笔轨迹与粉尘下落，成功时输出 `D3D12_POWDER_OK`。

硬件路径目前只覆盖部分命令和资源组合。样例通过不能推断完整特性级别或游戏兼容性。普通应用无需安装这些 DLL。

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

在 Linux 构建机上可单独检查 Vulkan 描述符传输。以下测试使用模拟的传输接口，验证 512 次写入能合并为一次请求，同时检查容量边界、线程退出、设备切换和错误归属。

```bash
scripts/prepare-pocketnt.sh
vk=out/pocketnt-source/driver/vulkan
c++ -std=c++20 -O2 -pthread -I"$vk" tests/vulkan-descriptor-transport.cpp \
  "$vk/icd_client.cpp" -o out/vulkan-descriptor-transport
out/vulkan-descriptor-transport
```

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

下面的命令同时构建 SDL Renderer 和 SDL GPU 两组用例。SDL GPU 通过 Vulkan 提交着色器，需要 `glslangValidator` 生成 SPIR-V 头文件。

```bash
mkdir -p out/probes
for stage in vert frag; do
  glslangValidator -V "tests/sdl3-gpu.$stage" --vn "$stage" -o "out/probes/sdl3-gpu-$stage.h"
done
for cpu in aarch64 x86_64 x86; do
  lib=x86
  if [[ "$cpu" == aarch64 ]]; then lib=arm64; fi
  if [[ "$cpu" == x86_64 ]]; then lib=x64; fi
  dest="out/probes/sdl3-$cpu"
  mkdir -p "$dest"
  zig cc -target "$cpu-windows-gnu" -O2 -I "${SDL3_SDK:?}/include" \
    tests/sdl3-renderer.c "$SDL3_SDK/lib/$lib/SDL3.lib" -o "$dest/Renderer.exe"
  zig cc -target "$cpu-windows-gnu" -std=c11 -O2 -I "$SDL3_SDK/include" -I out/probes \
    tests/sdl3-gpu.c "$SDL3_SDK/lib/$lib/SDL3.lib" -luser32 -lgdi32 -o "$dest/Draw.exe"
  cp "$SDL3_SDK/lib/$lib/SDL3.dll" "$dest/"
done
```

在开启图形加速的 Windows 会话中，运行 `Renderer.exe`，分别传入 `direct3d11`、`opengl`、`vulkan`。日志中的 `SDL_RENDERER_OK` 表示流式纹理更新、离屏像素读回、上屏与缩放通过。

运行 `Draw.exe` 不需要参数。它通过 SDL GPU 的 Vulkan 后端上传带行距的纹理，交替更换着色器参数，提交绘制并等待栅栏。窗口调整大小前后共检查 8 帧的裁剪边缘与内部像素，通过时输出 `SDL_GPU_OK`。
