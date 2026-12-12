# Ailunia 渲染实验

默认构建仍使用 zui 和 Vulkan。可用 `-Dcpu_renderer=true` 单独编译 [soft7](cpu/README.md)，使用同一套桌面功能、Cairo 绘制和 Wayland 共享内存。已核对[透明和毛玻璃](cpu/README.md#透明毛玻璃和锁屏)、组模糊、混合缩放、双屏和错误提交。路径图集补丁继续独立存放。

## CPU 绘制

以下两版用于复现历史结果，都缺少锁屏用的组模糊。新构建请看 [Meson 选项和实测方法](cpu/README.md#构建和试用)。

[实测版 soft5.cpp](cpu/soft5.cpp) 在 C ABI 边界接收现有的绘图命令。Cairo 把[形状与路径](cpu/soft5-shapes.h)和[图片与字形](cpu/soft5-images.h)画入 Wayland 共享缓冲。每次提交都重画目标表面。静止时无需连续出帧。

[soft6.cpp](cpu/soft6.cpp) 试验缓冲区释放、待提交帧替换和图片引用计数。后续实测空闲 RSS 中位数为 19.68 MiB，关窗后为 23.26 MiB。旧版在替换帧绘制失败后会丢失已排队的末帧。用下述链接命令加 `--lifecycle`，在空白测试会话运行 `lifecycle --failed-submit` 可复现。下表与日历截图只对应 **soft5**。

| 软件 Vulkan，A2 | CPU 绘制，B2 |
| --- | --- |
| [![原版日历](cpu/a2-calendar.png)](cpu/a2-calendar.png) | [![原型日历](cpu/b2-calendar.png)](cpu/b2-calendar.png) |

CachyOS 虚拟机，1280×720、1×，正常时钟、默认壁纸、无插件。按 A1、B1、B2、A2 启动四个独立进程。初始桌面每秒采样，共 65 点。开关日历三次，最后关闭 6 秒后另采 31 点。下表为主进程中位数，单位 MiB。

| 方案 | 线程 | 空闲 PSS | 空闲 RSS | 关窗后 RSS |
| --- | ---: | ---: | ---: | ---: |
| A1 / A2 软件 Vulkan | 13 | 44.20 / 44.99 | 47.18 / 49.88 | 50.59 / 52.55 |
| B1 / B2 CPU 绘制 | 7 | 16.56 / 17.11 | 20.85 / 21.68 | 25.20 / 25.24 |

[逐点采样](../../docs/assets/cpu-probe-samples.csv) · [空闲及合成器占用](../../docs/assets/cpu-probe-idle.csv) · [截图差异](../../docs/assets/cpu-probe-scenes.csv) · [交互时延](../../docs/assets/cpu-probe-timings.csv)

合成器的文件映射受启动次序影响。不能从主进程 RSS 直接推算整机节省，也不能从软件 Vulkan 外推 Intel 核显的功耗。两版日历仍有少量像素差异。需要另查分数缩放、多屏、频繁重绘和第三方插件。

### 单独链接诊断版

需要已构建的 Ailunia、Ninja、C++23、Python 3、pkg-config、Cairo 和 Wayland 客户端开发文件。按[构建说明](../../docs/08-workflow.md)启用 zui，然后从仓库根目录执行。下例假设 Meson 目录是 `noctalia/build`。

```bash
out=$(mktemp -d)
python3 experiments/rendering/cpu/build.py noctalia/build "$out/soft5"
python3 experiments/rendering/cpu/build.py noctalia/build "$out/soft6" --variant soft6
```

[构建脚本](cpu/build.py)读取 Ninja 链接命令，在独立目录将 `libailunia_zui.a` 替换为选定的原型目标文件，检查原程序哈希并输出新哈希。旧的实测基准程序和原型哈希前缀分别是 `3721e39f` 和 `cda3bb14`。重新链接时应用对象文件和工具链可能改变。

也可指定 `--variant soft7` 单独比较绘制层。重链接会继承原有应用对象，包括旧版启动日志、命令数组和 SVG 加载方式。实测完整 CPU 版本应重新用 Meson 配置。soft7 的详细统计需开启 `AILUNIA_CPU_TRACE=1`。

可在独立测试会话里用现有脚本打开日历做冒烟检查。这里的 `zui` 选择 C ABI 入口，日志里的 `QA_SOFT first` 证明实际走了 CPU 绘制。脚本默认插件配置与上面的无插件采样不同。

```bash
run=$(mktemp -d)
NOCTALIA_BIN="$out/soft5/ailunia" AILUNIA_RUN_DIR="$run" \
NOCTALIA_APP_ASSETS_DIR="$PWD/noctalia/assets" \
NOCTALIA_LIBRARY_ASSETS_DIR="$PWD/noctalia/lib/assets" \
AILUNIA_RENDERER=zui AILUNIA_OUTPUT_MODE=1280x720@60 AILUNIA_SCALE=1 \
AILUNIA_STATIC_BAR=0 AILUNIA_SURFACE=control-center-calendar \
  tools/zui-app-check.sh
grep 'QA_SOFT first' "$run/noctalia.log"
```

[采样脚本](cpu/soft5-meter.py)和[进程统计](cpu/footprint.py)保留了原测量方法。仅在专用测试用户、单一无头 umbriel 和独立运行目录中使用。需要 Pillow、grim、同目录的 `ailuniactl` 和目标进程的 Wayland 与 XDG 环境。它会开关控制中心并写入截图和 CSV。不要指向个人桌面。

## 共享图集中的路径页

[候选补丁及两项测试](atlas/path-pages.patch)让画布退场时释放自己的路径引用，保留另一个画布正在使用的页。新增路径先尝试复用未被引用的块。补丁按 PR 的 `7b73584` 生成，未应用到默认源码。

**已知阻塞**　同一调试构建下，补丁前 79/80、补丁后 81/82。两者均在 [scene.zig](../../third_party/zui/src/scene.zig) 的 `steps skips off-area 64-entry chunks and splits draws even after upload clears instances` 测试中止。当时第 540 行读到空实例数组的索引 3。两边均复现，不能把它归为新补丁独有，也不能宣布图集回收通过。

在干净的 PR 检出中，先用以下命令检查补丁。要比较两组 Zig 测试，可分别在两个临时副本中运行，保留工作区原样。

```bash
patch="$PWD/experiments/rendering/atlas/path-pages.patch"
git apply --check "$patch"
tmp=$(mktemp -d)
for name in base candidate; do
  mkdir "$tmp/$name"
  git archive HEAD third_party/zui zui-shim | tar -x -C "$tmp/$name"
done
(cd "$tmp/candidate" && git apply --no-index "$patch")
(cd "$tmp/base/third_party/zui" && zig build test --summary all)
(cd "$tmp/candidate/third_party/zui" && zig build test --summary all)
```

[双画布探针](atlas/path6-probe.cpp)和[判定脚本](atlas/path6-verify.py)是待运行的验证方案。[链接脚本](atlas/build.py)接收基准 Meson 目录、单独构建的候选 `libailunia_zui.a` 和新输出目录，复用 `surface_blur_region_test` 的编译与链接设置。两组共享一个探针目标文件。`base` 与 `fixed` 仅用来区分基准和候选。

应在独立的 1280×720、1.25× 无头输出中，对两种构建分别运行 `large` 和 `small`。每次使用空目录，保存标准错误为 `live.log`。将四组文件按 `base-large-`、`fixed-large-`、`fixed-small-`、`base-small-` 前缀放到同一个结果目录，传给判定脚本。它会检查帧回调、存活画布、重开后的像素和跨构建一致性。内存变化单独记录，当前没有双画布实测结论。
