# zui-shim

`zui`（Zig + Vulkan）→ C ABI 薄封装，供 `noctalia` 的 C++ 渲染层调用。
接口定义在 [`include/ailunia_zui.h`](include/ailunia_zui.h)，实现只有
[`src/shim.zig`](src/shim.zig) 一个文件，目标是把边界压在 1500 行以内。

## 构建

```sh
zig build                 # Debug
zig build --release=fast  # 产物在 zig-out/
zig build test            # ABI 尺寸/转换单测
zig build smoke           # 构建 C 版矩形冒烟程序
```

产物：

| 路径 | 内容 |
|---|---|
| `zig-out/lib/libailunia_zui.a` | 静态库，meson 链接进 `noctalia` |
| `zig-out/include/ailunia_zui.h` | 公开头文件 |
| `zig-out/bin/ailunia-zui-smoke` | M0 验收程序（C，真实 Wayland xdg-toplevel） |

## ABI 约定（v3）

- 只跨 `extern "C"`；结构体全部是 POD，不含 C++/Zig 容器。
- 一帧一次提交：C++ 侧把整帧写进 `ailunia_zui_command[]`，调用一次
  `ailunia_zui_submit()`；Zig 侧不回调 C++。
- `AILUNIA_ZUI_SUBMIT_PARTIAL` 表示跳过了不支持的命令，其余场景照常处理。
  对完整帧和部分帧，都以 `frame.drawn` 判断是否已提交缓冲，用 `frame.more` 判断是否继续。
  只有这一轮所有尝试都没有提交时才恢复旧视口并补交帧回调。提前失败会清空输出。
- zui 拥有像素与 GPU 资源；C++ 只持有不透明 `ailunia_zui*`。
- 颜色是直通（非预乘）RGBA，逻辑像素，原点左上。
- 支持 `BOX`、`PICTURE`、`GLYPHS`、`PUSH`、`POP`、`SHADOW`、`ERASE`、`ARC` 和 `PATH`。
  `PATH` 复用 quad 数组，每段按起点、两个控制点、终点存 8 个浮点数。
  每条路径最多 128 段。描边用 `edge` 与 `edge_width`，可选填充渐隐至
  `rect.y`，填充的独立标签存入 `reserved`。
- 图片走 `ailunia_zui_picture()` 上传预乘 RGBA8，`PICTURE` 通过 key 引用图片。
  `ailunia_zui_picture_present()` 用于图集淘汰后重传。
  若设置 `AILUNIA_ZUI_FLAG_HAS_SCRIM`，渐变颜色和方向随命令传递，
  四个色标位置 `scrim_position` 复用 `PUSH` 的 `transform` 存储，能与色调调整并用。
  v3 的命令在 x86_64 仍占 280 字节。须同时构建 C++、shim 和仓库内附带的 zui 着色器。
- `ailunia_zui_picture_exact()` 为放大的静态壁纸申请与上传图像匹配的单层纹理，
  避免线性采样跨到图集的未用区域。只有壁纸目标启用 `ailunia_zui_set_idle_release()`。
  渲染线程调用 `ailunia_zui_trim_idle()` 时跳过尚未完成的提交，保留共享图集和设备。
  下次提交重建画布并全量重绘。C++ 的源图副本可供图集淘汰后重新上传。
- 平铺使用 `ailunia_zui_picture_repeat()` 和独立的 key。命令设
  `fit = AILUNIA_ZUI_FIT_REPEAT`，`clip.width`、`clip.height` 存原图在逻辑坐标下的周期。
  平铺纹理有独立槽和循环采样，不能与普通图集或 `picture_exact` 共用 key。
  上传失败要在下一帧重试，不能显示其他槽的内容。
- 成功上传或 `picture_present` 命中时，独立槽保留至当前句柄建立下一次场景。
  销毁画布和回收时需避开其他画布的场景及未提交的预留。显式
  `ailunia_zui_picture_drop()` 会让共享图集上的该 key 和已有预留一并失效。

- 文本走 `ailunia_zui_glyph_page()` + `ailunia_zui_glyph_update()` 写入共享
  glyph page，`GLYPHS` 命令携带 `ailunia_zui_quad[]`（dest 逻辑坐标，source
  页内像素）；一帧的 quad 平铺数组通过 `ailunia_zui_submit()` 一次传入。
- `ailunia_zui_atlas_generation()` 返回当前显示连接的共享图集代次。新建图集时
  分配新代次，即使地址或页号相同，旧的字形、图标、阴影坐标和相关录制层也要失效。
  `ailunia_zui_uses_lavapipe()` 判断当前选中的物理设备，供后端区分 Mesa CPU 渲染。
  两个查询都在 v3 增补，打包时一起重建 C++ 客户端和静态 shim。

`PUSH` 的 `transform` 是 `[a b c d e f]` 2×3 列主序；`tag` 传给 zui 的
scene diff，同一父组下的 tag 必须稳定且唯一。`tag = 0` 合法但不参与动效。
`PUSH.reserved` 为 `blur_radius * 1000`，用于 zui 组模糊（离屏层/缓存层重放）。

## 冒烟测试

```sh
# 当前图形会话（会打开一个测试窗口）
WAYLAND_DISPLAY=wayland-1 ./zig-out/bin/ailunia-zui-smoke --seconds 3
WAYLAND_DISPLAY=wayland-1 ./zig-out/bin/ailunia-zui-smoke --seconds 3 --missing-repeat

# 无头：umbriel 直接跑 wlroots headless 后端，不需要 greeter 父合成器
./examples/headless-smoke.sh
```

两种模式均须在时限内正常退出，日志中至少出现一次 `frame drawn=1`。
`--missing-repeat` 在三个矩形之后添加缺图的平铺命令，须记录 `partial status=5`，
且矩形和背景与普通模式保持一致。

## 接进 noctalia

`noctalia/meson.build` 用 `custom_target` 调
[`build-for-meson.sh`](build-for-meson.sh)，把静态库复制到构建目录，再由
`declare_dependency(link_with: ...)` 链进 `noctalia`。关闭：
`meson configure build -Dzui=false`。

`noctalia --version` 会附加 `[zui 0.1.2 / ailunia-zui 0.3.0]`，用于确认
链接的是同一份 shim。

真实表面：`NOCTALIA_RENDERER=zui ./build/noctalia`，或
`../tools/zui-app-check.sh`（无头 + 截图）。
