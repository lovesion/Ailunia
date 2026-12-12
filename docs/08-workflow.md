# 08 构建与验证流程

## 目录约定

```
Ailunia/
├── README.md
├── docs/
├── noctalia/            # 上游 fork（git submodule 或直接 clone）
│   ├── meson.build      # 加 custom_target 调 zig build
│   └── lib/render/      # 后端替换发生在这里
└── zui-shim/            # Zig：zui → C ABI 薄封装
    ├── build.zig
    └── src/shim.zig
```

## 构建

以下为默认 Vulkan 流程。需要试用 CPU 绘制时，使用独立构建目录并打开 `-Dcpu_renderer=true`，详见[构建、复测和切回默认版](../experiments/rendering/cpu/README.md)。两种构建都使用 zui 的命令接口，CPU 版无需构建 Zig 库。

```sh
# 1) zui 封装（Zig）
cd zui-shim && zig build --release=fast

# 2) noctalia（C++，meson 会调用上面的产物）
cd ../noctalia
meson setup build --buildtype=release --prefix=$HOME/.local -Dzui=true
ninja -C build
meson install -C build
```

约定：

- Zig 产物固定为 `libailunia_zui.a`，路径写进 `meson.build`，不依赖环境变量。
- `zig build` 的优化档位用 `--release=fast`（Zig 0.17 的根包带
  `preferred_optimize_mode`，不再接受 `-Doptimize`）。
- 关闭 zui：`meson configure build -Dzui=false`，用于对照上游行为。
- 版本锁定：zui 用 tag 而非 `main`；升级单独一个 PR，跑完整回归。
- 编译并行度：`ninja -j 8`，`nice -n 10`（全量 ~10 分钟，增量 < 2 分钟）。

## 验证环境

M0 的 zui 矩形验收不需要 layer-shell，直接让 umbriel 跑 wlroots headless
后端即可：

```sh
cd zui-shim
./examples/headless-smoke.sh         # 截图在 /tmp/opencode/ailunia-run/smoke.png
```

真实 shell（bar/设置向导）的 zui 后端检查：

```sh
NOCTALIA_RENDERER=zui ./noctalia/build/ailunia   # 当前图形会话
./tools/zui-app-check.sh                          # 无头 + 截图
```

M1 起要验证 bar/面板（需要 `wlr-layer-shell`），复用 calico 的 headless 思路
（wlroots headless → 嵌套 umbriel → 目标 shell）：

```sh
XDG_RUNTIME_DIR=/tmp/ailunia/run \
WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 WLR_RENDERER=gles2 \
  noctalia-greeter-compositor &          # 提供无 DRM 的父合成器
WAYLAND_DISPLAY=wayland-1 umbriel &      # 需要 layer-shell 的嵌套合成器
XDG_RUNTIME_DIR=/tmp/ailunia/run WAYLAND_DISPLAY=wayland-2 \
  ./noctalia --config <测试配置> &
```

要点：`noctalia-greeter-compositor` 不提供 `wlr-layer-shell`，必须再嵌一层 umbriel，
否则 bar 起不来（会报 `missing compositor/shm/layer-shell globals`）。

## 内存采样

```sh
awk '/^Rss:/{r=$2}/^Pss:/{p=$2}/^Pss_File:/{f=$2}/^Pss_Anon:/{a=$2}
     END{printf "rss=%.1f pss=%.1f file=%.1f anon=%.1f (MB)\n",
         r/1024,p/1024,f/1024,a/1024}' /proc/$PID/smaps_rollup
```

- 每 10 s 采一次，至少 3 分钟，看趋势不看单点（噪声 ±1 MB）。
- 版本对比必须同一环境、同一配置、同一插件集。

## golden image 回归

单项与全量检查：

```sh
AILUNIA_GOLDEN_ONLY=bar ./tools/golden-check.sh
./tools/golden-check.sh            # 运行 20 项
AILUNIA_PARITY_ONLY=control-center ./tools/parity-check.sh --gate
AILUNIA_GOLDEN_LEGACY=1 AILUNIA_GOLDEN_ONLY=lockscreen ./tools/golden-check.sh
AILUNIA_GOLDEN_ONLY=lockscreen ./tools/golden-check.sh --update   # 仅重取 GLES 锁屏参照
```

在客体中配置 `zh_CN.UTF-8`。启动器使用系统的 `sans-serif`，控制中心、剪贴板、插件图层和桌面卡片指定 Noto Sans 和 Noto Sans CJK SC。Arch / CachyOS 对应字体包为 `noto-fonts` 和 `noto-fonts-cjk`。控制中心首页另需 `python-dbusmock`，它在独立的系统 D-Bus 上提供 Wi-Fi、蓝牙和电源配置。启动器从临时 XDG 目录读取历史全屏图中可见的九个应用，并按桌面主题解析图标。虚拟机缺少原应用图标时会显示通用图标。[历史全屏图](assets/m3-launcher.png) · [测试应用清单](../tests/fixtures/launcher/applications.tsv)

原来的 20 张参考图保留在 [tests/golden](../tests/golden)。其中五项另设 [GLES 参照](../tests/golden/gles)。控制中心旧图的文字靠右，锁屏和半程过渡旧图的背景倒置。编辑器旧图只拍到桌面，遮罩旧图的源尺寸校验未通过。新参照由修正这些绘图路径前的 GLES 运行结果裁取，文件大小和裁剪范围按像素核对。[画面对照与版本](15-ux-audit.md)给出了复现证据。其余 15 项直接使用原图。

常规检查使用 zui。上述五项的 `--update` 显式选择 GLES。更新前先确认截图中确实有对应的内容。`AILUNIA_GOLDEN_LEGACY=1` 只把参考文件切回原图，不能与更新同用。编辑器和遮罩仍以当前启用的测试内容运行，所以两项和原图的差异也包含测试设置变化。

1. 使用默认 1280×720 输出，除另标 1.5× 的顶栏外按 1× 测试。
2. 每个界面截图：bar、启动器、控制中心、设置、通知、锁屏、OSD、剪贴板。
   普通锁屏先拍桌面，发出锁屏 IPC，等合成器确认已锁定，再检查截图尺寸、画面变化和默认登录面板的横边。
   通过检查的同一帧进入比对或更新。等待超时会报错，默认 20 s，可用 `AILUNIA_LOCK_READY_TIMEOUT` 调整。
   锁屏转场用例按指定进度停帧，只等待锁定确认和截图成功。
3. 编辑器分别取进入前、编辑中和退出后的帧，检查两侧工具和退出恢复。遮罩使用和插件源遮罩等大的纯色测试壁纸。检查卡片外、中心孔和上下实心部分，防止卡片完全消失也被判为通过。
4. 检查最大通道差超过 8 级的像素占比和全区 RGB 平均绝对差占满量程的比例，分别不得超过 3% 和 1%。双后端测试覆盖完整锁屏及六个快捷按钮，另单独检查原登录框和图标区域。
5. 截图后先单独请求应用退出，再等待私有会话和合成器结束。检查退出码和完整日志。失败时查看当次的 `shot.png`、`noctalia.log` 和检查输出。

## 提交纪律

- 渲染层替换与上游同步分开提交；不混 refactor。
- 每个 PR 附：内存采样前后对比 + 至少 4 张 golden image。
- 不提交 `build/`、`zig-cache/`、`zig-out/`。
