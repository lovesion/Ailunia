# zui — 接口

状态：P0，P3（保留式场景，组动效）。只有主管改本文件。施工线需要不同的接口时，在交接说明中写出。
文体：ASD-STE100 风格的中文。未做正式 ASD-STE100 检查。

## 1. 范围（P0）

- 平台：Linux Wayland、Windows（`VK_KHR_win32_surface`）和 macOS（MoltenVK，`VK_EXT_metal_surface`）。三个平台用同一个 Vulkan 后端。平台差异只在 `src/gpu/window_system.zig`。
- 内容：Vulkan 设备、实例渲染、纹理数组、路径栅格化、离屏层（边缘渐隐）、`Scene`、组动效、命中测试。
- 不在 P0：窗口和输入（调用方负责）、文字整形（调用方把字形放进 glyph 页）、BC7 上传路径之外的图片格式、项目动效（只有组动效）。

## 2. 目录

| 路径 | 内容 |
|---|---|
| `build.zig`、`build.zig.zon` | 模块 `zui`（根 `src/root.zig`，`link_libc`），单元测试步骤 `test`。步骤 `check-windows` 把 zui 和它的测试编译到 `x86_64-windows-gnu`，只编译，不运行。步骤 `check-macos` 把它们编译到 `aarch64-macos`，只编译，不运行。步骤 `check` 依赖这两个步骤 |
| `src/root.zig` | 第 3 节的公开声明与类型导出 |
| `src/features.zig` | 编译期特性开关 `Features`（通过消费方根模块 `pub const zui_features` 裁剪未启用的着色器、管线与表面通道，默认全开） |
| `src/minimal_check.zig` | 验证最小特性集下零着色器字节嵌入与编译期死代码消除的独立检查程序 |
| `src/gpu/` | Vulkan 设备与交换链（`device.zig`、`target.zig`、`window_system.zig`、`driver.zig`、`pipelines.zig`、`export.zig`、`import.zig`，许可证 MIT）。Vulkan 声明在构建时由 `src/gpu/vulkan.h` 翻译（`addTranslateC`，模块名 `vulkan`，头文件目录来自 `ZUI_VULKAN_INCLUDE`，即 nixpkgs `vulkan-headers`）。`import.zig` 封装三端 Vulkan 外部内存纹理导入（Linux `dma-buf`、Windows `VK_KHR_external_memory_win32` DXGI Shared `HANDLE`、macOS `VK_EXT_metal_objects` `IOSurface`/Metal）。不链接 Vulkan 加载器。加载器在运行时打开。`window_system.zig` 的 `Library` 是两个平台的同一接口（`open`、`lookup`、`close`）。Linux 上 `Library` 是 `std.DynLib`，打开 `libvulkan.so.1`。Windows 上 `Library` 用 `std.os.windows.ntdll` 已有的 `LdrLoadDll`、`LdrGetProcedureAddress`、`LdrUnloadDll` 声明打开 `vulkan-1.dll`。macOS 上 `Library` 是 `std.DynLib`。`openLoader` 先打开 `libvulkan.1.dylib`，失败时打开 `libMoltenVK.dylib`。macOS 实例启用 `VK_EXT_metal_surface`。实例列出 `VK_KHR_portability_enumeration` 时（经 Vulkan 加载器），zui 也启用它，并设置 `VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR`。直接打开 MoltenVK 时没有这个扩展，zui 不请求它。设备报告 `VK_KHR_portability_subset` 时，zui 启用它 |
| `src/glass.zig` | Liquid Glass（含最多 8 面板 `smin` 融合）、`ProgressiveBlur`、`ThemeWave` 数据结构与 `GpuParams`（384 字节）/ `Push`（32 字节）打包 |
| `src/surface.zig` | 全分辨率（`>1024px`）纹理槽选项、双缓冲即时流式表面与跨平台外部纹理描述符（`SurfaceOptions`、`ExternalFormat`、`ExternalHandle`、`ExternalTexture`） |
| `src/canvas.zig`、`src/canvas_test.zig` | `Canvas`：数组、全分辨率/流式/外部纹理上传、效果合成、帧流程与单元测试 |
| `src/scene.zig` | `Scene`：64 字节实例写入、表外效果数组、差异、组、动效、命中测试 |
| `src/motion.zig` | 曲线公式（cubic、spring、decay） |
| `src/path.zig` | 路径 → `FT_Outline` → 覆盖率位图（FreeType 的 `extern` 声明在本文件中，所以 zui 不需要 FreeType 头文件）。FreeType 库由调用方提供。Linux 目标链接系统的 `freetype`。Windows 和 macOS 目标链接 `ZUI_FREETYPE` 目录下的 `lib/libfreetype.a`、`lib/libbrotlidec.a`、`lib/libbrotlicommon.a`。zui 没有自己的路径栅格器 |
| `src/shaders/` | `zui.vert`、`zui.frag`、`filter.vert`、`filter.frag`、`glass.frag` 和预编译的 `.spv`（`glass.frag.spv` 按 `zui_features` 编译期惰性嵌入与创建） |

## 3. 公开声明（`src/root.zig`）

```zig
pub const Rect = struct {
    x: f32 = 0,
    y: f32 = 0,
    w: f32 = 0,
    h: f32 = 0,
    pub fn overlap(a: Rect, b: Rect) Rect // 交集；没有交集时宽或高为 0
};
pub const Color = [4]f32;
pub const Tag = u32;
pub const Size = struct { width: u32, height: u32, scale: f32 };
pub const Surface = struct { display: *anyopaque, window: *anyopaque };
// Linux：display 是 wl_display，window 是 wl_surface。
// Windows：display 是 HINSTANCE，window 是 HWND。
// macOS：display 不使用（任一非空指针），window 是 CAMetalLayer。

pub const Stop = struct { color: Color, position: f32 };
pub const Gradient = union(enum) {
    linear: struct { angle_degrees: f32, stops: []const Stop },
    radial: struct { center: [2]f32, radius: [2]f32, stops: []const Stop },
};
pub const Fill = union(enum) { color: Color, gradient: Gradient };
pub const Edge = struct { color: Color, width: f32 };
pub const Shadow = struct { color: Color, offset: [2]f32, blur: f32, spread: f32 };
pub const Fit = enum(u8) { fill, cover, contain };

pub const Command = union(enum) {
    move: [2]f32,
    line: [2]f32,
    cubic: [3][2]f32,
    arc: struct { center: [2]f32, radius: f32, from: f32, to: f32, clockwise: bool },
    close,
};
pub const Rule = enum(u8) { nonzero, even_odd };
pub const Join = enum(u8) { miter, round, bevel };
pub const Cap = enum(u8) { butt, round, square };
pub const Stroke = struct { width: f32, color: Color, join: Join = .miter, cap: Cap = .butt };
pub const Path = struct {
    id: u64 = 0,
    commands: []const Command,
    rule: Rule = .nonzero,
    fill: ?Fill = null,
    stroke: ?Stroke = null,
};
pub const Quad = struct { dest: Rect, source: Rect };
pub const Ease = struct { duration_ms: f32, curve: Curve };

pub const Item = union(enum) {
    box: struct { rect: Rect, radii: [4]f32 = @splat(0), fill: Fill, edge: ?Edge = null, ease: ?Ease = null },
    shadow: struct { rect: Rect, radii: [4]f32 = @splat(0), shadow: Shadow, ease: ?Ease = null },
    picture: struct {
        key: []const u8, rect: Rect, fit: Fit = .fill, tile_count: ?[2]f32 = null,
        radii: [4]f32 = @splat(0),
        alpha: f32 = 1, flip_y: bool = false, scrim: ?Gradient = null, erase: bool = false,
    },
    glyphs: struct { page: u32, quads: []const Quad, color: Color },
    path: Path,
};
pub const Clip = struct { rect: Rect, radius: f32 = 0 };
pub const Group = struct {
    transform: [6]f32 = .{ 1, 0, 0, 1, 0, 0 },
    clip: ?Clip = null,
    alpha: f32 = 1,
    tone: [2]f32 = .{ 1, 1 },
    fade: ?[4]f32 = null,
    exit: ?Motion = null,
    blur: f32 = 0,
    backdrop_blur: f32 = 0,
    glass: ?*const Glass = null,
    progressive_blur: ?*const ProgressiveBlur = null,
    theme_wave: ?*const ThemeWave = null,
};

pub const Features = struct {
    glass: bool = true,
    progressive_blur: bool = true,
    theme_wave: bool = true,
    full_res_surface: bool = true,
    external_import: bool = true,
}; // 消费方根模块可定义 `pub const zui_features: zui.Features = .{ ... };` 在编译期裁剪能力

pub const Property = enum(u8) { translation, scale, opacity, tone };
pub const Curve = union(enum) {
    cubic: [4]f32,
    spring: struct { stiffness: f32, damping: f32, mass: f32 },
    decay: struct { time_constant_ms: f32 },
};
pub const Motion = struct {
    property: Property,
    to: [2]f32,
    duration_ms: f32,
    delay_ms: f32 = 0,
    curve: Curve,
    from: ?[2]f32 = null,
    repeat: u16 = 1,
    alternate: bool = false,
};

pub const Format = enum(u8) { rgba8, bc7 };
pub const Pixels = struct { format: Format, width: u32, height: u32, levels: u8 = 1, bytes: []const u8 };
pub const glyph_side: u32 = 1024;
pub const Box = extern struct { x: i32, y: i32, w: u32, h: u32 };
pub const Frame = struct {
    drawn: bool,
    more: bool,
    instances: u32,
    draws: u32,
    rects: []const Box = &.{},
    clear: bool = false,
};
pub const Tap = struct { ns: u64, rects: []const Box, pixels: []const u8 };
pub const Error = error{Unavailable} || std.mem.Allocator.Error;

pub const Scene = struct {
    diff: bool = true,
    pub fn begin(s: *Scene) void
    pub fn item(s: *Scene, tag: Tag, value: Item) void
    pub fn push(s: *Scene, tag: Tag, group: Group) void
    pub fn pop(s: *Scene) void
    pub fn end(s: *Scene) void
    pub fn animate(s: *Scene, tag: Tag, motion: Motion, now_ns: u64) Allocator.Error!void
};

pub const Canvas = struct {
    pub fn open(gpa: Allocator, surface: Surface, size: Size) Error!*Canvas
    pub fn close(c: *Canvas) void
    pub fn resize(c: *Canvas, size: Size) void
    pub fn scene(c: *Canvas, index: u8) *Scene
    pub fn damage(c: *Canvas, rect: Rect) void
    pub fn frame(c: *Canvas, now_ns: u64, background: Color) Frame
    pub fn picture(c: *Canvas, key: []const u8, pixels: Pixels) Allocator.Error!void
    pub fn pictureFullRes(c: *Canvas, key: []const u8, pixels: Pixels, opts: SurfaceOptions) Allocator.Error!void
    pub fn updateStream(c: *Canvas, key: []const u8, pixels: Pixels) Allocator.Error!void
    pub fn importExternal(c: *Canvas, key: []const u8, desc: ExternalTexture) !void
    pub fn dropPicture(c: *Canvas, key: []const u8) void
    pub fn pictureSize(c: *const Canvas, key: []const u8) ?[2]u32
    pub fn pictureUse(c: *Canvas, key: []const u8) ?[2]u32
    pub fn pictureTrim(c: *Canvas, limit_bytes: u64) void
    pub fn glyphPage(c: *Canvas, colored: bool) ?u32
    pub fn glyphUpdate(c: *Canvas, page: u32, x: u32, y: u32, width: u32, height: u32, pixels: []const u8, row: u32) void
    pub fn glyphDrop(c: *Canvas, page: u32) void
    pub fn gpuTime(c: *Canvas) u64
    pub fn tapped(c: *Canvas) Error!?Tap
};
```

## 4. 接口事实

通用：

- 长度是逻辑像素，原点在左上角。`Size` 是设备像素和缩放比例。zui 乘以 `scale`。
- `Color` 是非预乘 RGBA，0 到 1。
- 参数中的切片只在调用期间有效。zui 复制它需要保留的内容。
- 帧路径上的函数不返回错误。失败的项目不画；分配失败时丢弃这一帧，保留上一帧。
- 没有函数阻塞。`vkAcquireNextImageKHR` 用超时 0。

`Canvas`：

- `open` 打开设备和 swap chain。每个进程一个设备。`Unavailable`：没有 Vulkan 或 surface 不能用。
- `scene(index)`：固定 4 个场景，0 在最后面，3 在最前面。
- `damage`：调用方的变化矩形。`frame` 把它们与场景差异和动效包围盒合并。超过 16 个矩形时合并为整个画面。
- `frame`：设计第 6 节的流程。先用 `background` 填充 damage 区域，再画 4 个场景。surface 没有准备好时返回 `drawn = false`，damage 保留到下一帧。swap chain 的大小用 surface 报告的当前大小（Win32 上是窗口客户区）。surface 不报告当前大小时，zui 用 `resize` 的大小，并限制在 surface 允许的范围内。当前大小为 0（例如窗口最小化）时，surface 没有准备好。`more` 为 true 表示有活动动效、待上传的图片或还没有读取的抽取帧（见 `tapped`），调用方应该再请求一帧。`instances` 和 `draws` 是这一帧画的实例数和绘制调用数。`rects` 是这一帧画过的合并后 damage 区域（设备像素，含调用方的 damage 和 canvas 自己的 damage，例如图片上传完成）。`rects` 有效到下一次 `damage` 或 `frame` 调用。整个 surface 重画或这一帧没有画时，`rects` 是空切片。`clear` 为 true 时，surface 支持预乘合成 alpha，`background` 的 alpha 原样写入，没有画的区域透明。surface 不支持时，zui 按 alpha 1 画 `background`，`clear` 为 false。
- `picture`：把像素复制到 staging，按每帧上限（2 MiB）分帧上传。同一 key 替换旧图片。内存不足时返回 `error.OutOfMemory`，不保留这张图片。没有空位时不保留图片，也不报错。`rgba8` 且 `levels = 1` 时，zui 在 GPU 上用 `vkCmdBlitImage` 生成 mip。`bc7` 的 mip 由调用方给出。长边超过 1024 的图片放进 1024 类：有多级 mip 时，zui 去掉开头的级别，直到长边不超过 1024；`rgba8` 只有一级时，zui 在 CPU 上把它每次缩小一半，直到长边不超过 1024。每次缩小时，新宽 = max(1, ⌈宽 / 2⌉)，新高 = max(1, ⌈高 / 2⌉)。输出像素 (x, y) 取源列 2x、min(2x + 1, 宽 − 1) 与源行 2y、min(2y + 1, 高 − 1) 的 4 个像素，每个通道取 (和 + 2) / 4 的整数商。奇数宽或高的最后一列或一行因此进入最后一个输出像素，源像素不丢失。`bc7` 的最小一级仍超过 1024 时，不保留图片。`pictureSize` 和 `pictureUse` 返回存入后的宽和高。
- `rgba8` 像素是预乘 alpha 的 RGBA8，与彩色 glyph 页相同。
- `pictureSize`：图片已经存入（`picture` 之后、没有被删除）时返回宽和高，不看是否已经上传；没有这个 key 时返回 null。没有副作用。
- `pictureUse`：调用方要画这个图片时调用。图片还没有上传、并且这一帧的上传上限（2 MiB，第一次上传总是允许）还够时，zui 立即记录这次上传（块的图像还不存在时先创建它）（在同一个命令缓冲区中先于绘制），图片在这一帧就可以画。图片可以绘制时返回宽和高；否则返回 null。上限只计字节，不计时间。所以 CPU 负载不改变一帧上传的图片集合。字节从这一帧的第一次 `Scene.begin`、`pictureUse` 或 `frame` 开始计算。
- `pictureFullRes` / `updateStream` / `importExternal` / `dropPicture`：绕过 1024px 降采样桶与 2 MiB 分帧限流，直接分配独立全分辨率 2D 纹理槽（支持双缓冲即时更新的 OSR 流式帧）或导入外部 GPU 共享内存纹理（Linux `dma-buf`、Windows DXGI Shared `HANDLE`、macOS `IOSurface`/Metal）。使用非正方形 UV 归一化，由 `dropPicture` 显式回收。
- `backdrop_blur` / `glass` / `progressive_blur` / `theme_wave`：背景效果组在绘制组内项目之前拷贝裁剪区外扩像素并合成回目标；`glass` / `progressive_blur` / `theme_wave` 数据存放在 `Scene` 表外 `effects` 数组，不增加 `Instance`（保持 `@sizeOf(Instance) == 64`）与常规 `zui.vert`/`zui.frag` 主路径分支；当消费方通过 `root.zui_features` 关闭这些特性时，`glass.frag.spv` 与对应管线在编译期完全剔除。
- `pictureTrim`：按整个图片块（包括备用块）计算显存字节数。总数超过上限时，按最近一次使用最早的顺序整块删除没有被当前重建使用的块（块中的图片一起删除）；备用块最后删除。
- `glyphPage`：一个 `glyph_side` × `glyph_side` 的页。`colored = false` 是 R8 覆盖率，`true` 是预乘 RGBA8。没有空间时返回 null。
- `glyphUpdate`：写入页中的一个区域。`row` 是 `pixels` 的行字节数。
- `gpuTime`：上次调用以后完成的帧的 GPU 纳秒数，读取后清零。
- `tapped`：帧抽取，用于测试工具。第一次调用打开抽取，抽取一直开到 `close`。打开后，每个提交显示的帧在同一个命令缓冲区中把它的 damage 矩形从画面图像复制到一个主机可见、持久映射的缓冲区。打开后的第一帧、`resize` 后的第一帧和抽取丢失后的第一帧是整个画面（一个矩形）。zui 保存最近 3 个没有读取的抽取帧。`tapped` 返回最早的、GPU 已经完成的、还没有返回过的抽取帧；没有这样的帧时返回 null。`tapped` 不等待：它用超时 0 检查这一帧的 fence。设备错误时返回 `error.Unavailable`。`ns` 是 `vkQueuePresentKHR` 返回后读取的 `std.Io.Clock.awake` 时间（Linux 上是 `CLOCK_MONOTONIC`）。`rects` 是设备像素的矩形，按顺序。`pixels` 是这些矩形的像素：矩形一个接一个，每个矩形从上到下逐行，每行从左到右，没有行填充；每个像素 4 个字节，顺序 B、G、R、A（`VK_FORMAT_B8G8R8A8_UNORM`），颜色是画面图像中的预乘 alpha 值。`rects` 和 `pixels` 有效到下一次调用 `Canvas` 的任何函数。调用方在每次 `frame` 后循环调用 `tapped` 直到 null，就不会丢失帧。3 个帧都没有读取时，下一帧覆盖最早的一帧，并且是整个画面。没有调用过 `tapped` 时，zui 不复制，不分配缓冲区。

使用共享图集时，`Atlas.pictureRepeat(key, pixels)` 为平铺图片分配独立纹理。
给场景的 `picture` 设置 `tile_count`，两个值依次是横向和纵向的重复次数，允许小数。
普通图片与平铺图片使用不同的 key。绘制时若 `tile_count` 的有无与纹理的重复采样属性不匹配，场景跳过该图片。

`Scene`：

- `begin` 到 `end` 重建整个场景。`diff = true` 时，`end` 与上一次重建比较（按顺序、tag 和内容哈希），只为差异添加 damage。
- `diff = false`：`end` 不比较，也不添加 damage。场景自己也不添加 damage（动效、图片上传完成都不添加）。调用方用 `Canvas.damage` 给出全部变化，场景只需要包含与 damage 相交的项目。damage 以外的画面保持上一帧的内容。
- 图片项目的图片还没有上传完时，不画任何东西，但这个图片按“最近显示”排在上传队列前面。上传完成后 `pictureUse` 不再是 null，调用方重画这个项目。
- `push` 和 `pop` 成对。组嵌套：变换相乘，裁剪相交，`alpha` 和 `tone` 相乘。`fade` 不为 null 时，组画到离屏层，再按 `fade`（上、右、下、左的渐隐长度）合成。离屏层的范围是组的 `clip` 矩形；没有 `clip` 时是整个画面。
- `blur` 大于 0 的组画到离屏层（与 `fade` 相同），模糊后再合成。`blur` 是逻辑像素，sigma 是 `blur` 的一半。`fade` 和 `blur` 可以一起用。层的模糊结果按组的 key（组和子树的内容、设备框、`blur`、实例字节）缓存；key 不变时不重画模糊。
- `backdrop_blur` 大于 0 的组在绘制组内项目之前，拷贝当前渲染目标在裁剪矩形外扩 `backdrop_blur` 范围内的像素，按 `backdrop_blur` 逻辑像素模糊后按组裁剪（含圆角）、`alpha` 和 `tone` 合成回目标，再绘制组内项目。
- `tone` 是 `[饱和度, 亮度]`，`{ 1, 1 }` 不改变颜色。组的 `tone` 乘到它的所有子项上。
- `item` 的 `picture`：key 没有准备好时不画。`glyphs` 的 `source` 是页中的像素坐标。
- `path`：按当前变换后的设备像素尺寸栅格化，结果按内容哈希加尺寸缓存。`id` 不为 0 时，缓存键是 `id` 加尺寸和描边参数，不哈希路径命令；调用方保证同一个 `id` 的命令和填充规则相同。路径已打开时，`arc` 先画一条直线到圆弧起点（与 NanoVG 相同）。zui 把 `cubic` 原样交给 FreeType，把 `arc` 拆成每段不超过 90° 的三次曲线；填充和描边都不先折成直线。
- `animate`：只支持组的 tag。动效在 `now_ns` 开始。`now_ns` 与 `frame` 的 `now_ns` 用同一个时钟。`from` 为 null 时，动效从组在 `now_ns` 时的当前值和速度开始。`from` 不为 null 时，动效从 `from` 开始，速度保持当前速度。同一属性的新动效替换旧动效。内存不足时返回 `error.OutOfMemory`，组保持原来的动效；调用方保留这个动效，下一帧再给一次。同一个 tag 的所有组一起动。tag 在下一次重建中仍然存在时，动效保留。动效停在静止值（平移 0，缩放 1，不透明度 1，tone `{ 1, 1 }`）时，zui 删除它。动效停在其他值时，zui 保留它，直到 tag 消失。
- `ease`：`box` 或 `shadow` 有 `ease` 且 tag 不为 0 时，如果上一次重建有同一个 tag 的带 `ease` 的项目，zui 在 `ease` 时间内把显示值从旧值变到新的矩形、圆角、填充颜色、边框颜色、边框宽度和阴影模糊。渐变填充和项目种类改变不过渡。过渡中给出新值时，从当前显示值开始。过渡进行时 `Frame.more` 为 true。
- `exit`：有 `exit` 的组的 tag 不在新的重建中时，`end` 把它最后的实例（组和子项）保留在场景末尾，并开始 `exit`。这个组的所有动效结束后，zui 删除这些实例，并为它们的包围盒添加 damage。tag 在后来的重建中回来时，保留的副本删除，组从当前显示值动到它的静止值。
- `repeat` 和 `alternate`：`repeat` 是动效的次数，0 表示一直重复。`alternate` 为 true 时，奇数次从 `to` 回到 `from`。有限次重复结束后，值是 `to`；`alternate` 为 true 并且 `repeat` 是偶数时，值是 `from`。重复的动效在停止前一直让 `Frame.more` 为 true。
- `Property.tone`：动效改变组的 `tone`。静止值是 `{ 1, 1 }`。
- 内存：CPU 上每个实例只保留包围盒、tag、组编号，以及差异比较用的哈希。

## 5. GPU 数据

按设计第 4 节，有以下不同：

- 种类只有 `box`、`shadow`、`mask`、`picture`。字形和路径都是 `mask`。
- 纹理放在固定大小的数组块中，每块属于一个类：glyph R8、彩色 glyph RGBA8、路径 R8（每块 4 层），`rgba8` 和 `bc7` 图片各有 128、256、512、1024 四个尺寸类（每块 64、64、16、8 层，带 mip），以及按需分配的独立全分辨率表面槽（`surface_class`）与外部内存导入槽（`external_class`）。一个类的所有块都满时，在空闲的描述符位置创建一个新块；旧块不复制、不改变。块中最后一层释放时（例如 `pictureTrim` 或 `dropPicture` 删除图片），块被释放。最多 64 个块。P0 的调用方只发 `rgba8`。路径默认最多用 2 个块；当空闲描述符槽位大于 8 时自动扩容至最多 16 个块，满足高频矢量路径场景同时保留纹理槽安全余量。
- 组是变换记录加裁剪记录。组动效写在变换记录的 `motion` 字段。
- 着色器只读 `uint` 并解包，不需要 16 位存储特性和 descriptor indexing。

## 6. 测试（`zig build test`，不用 GPU）

1. 实例和记录的大小与字段偏移。
2. 动效：cubic、spring、decay 曲线数值校验；替换动效时值和速度连续。
3. 路径：凹形、带洞、nonzero 与 even-odd 结果不同的用例。
4. 场景差异：只改一个项目时只有它的矩形进入 damage。
5. 组动效：上一帧和本帧的包围盒都进入 damage；结束后没有 damage。
6. 命中测试：动画中的组在新位置命中，在原位置不命中。
7. 命令生成：没有离屏层时，每个 damage 矩形只有一条绘制命令。
8. 帧抽取：矩形的像素逐行紧密排列；3 个帧都没有读取时，下一帧是整个画面；fence 没有完成时 `tapped` 用超时 0 并返回 null；帧按提交顺序返回。
