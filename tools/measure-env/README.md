# 本机 12 插件测量环境

不使用任何外部虚拟机；数据来自运行这台仓库的机器（Intel 核显、2560×1600@1.25、CPU 渲染构建，12 插件 / 20 VM）。换到别的机器时，先改 `setup.sh` 里拷贝的 `$HOME/.config/noctalia` 与 `$HOME/.local/state/noctalia` 路径为本机日常配置。

## 组成

- `setup.sh <variant> <源码树> <构建目录>`：建隔离目录（`${AILUNIA_MEASURE_ROOT:-$HOME/.local/state/ailunia-measure}/<variant>`）、复制插件与设置、生成固定测试壁纸、写 `run.sh`。
- `measure.sh <variant> <构建目录>`：起会话、启用 12 个公开插件、开壁纸、按协议采样开关面板前后各 75 点。
- `stages.sh <variant> <构建目录>`：按阶段（启动/启动器/系统页/音频页/静置）各采 30 点，拆出增长发生在哪一步。
- `trace.sh <variant> <构建目录> <源码树>`：用 heaptrack 起会话、开关面板、退出时取存活分配（`SKIP_TOGGLES=1` 则只测启动）。
- `summarize.py` / `compare.py`：CSV 汇总成中位数；两个 heaptrack 泄漏表做栈级差分。

隔离内容：`XDG_RUNTIME_DIR` / `XDG_CONFIG_HOME` / `XDG_STATE_HOME` / `XDG_DATA_HOME` / `XDG_CACHE_HOME` 全部指向 `<root>/<variant>`，会话由 `dbus-run-session` 包一层避免与日常会话抢 mpris、通知、polkit；合成器是 `WLR_BACKENDS=headless` 的 umbriel，输出 2560×1600、scale 1.25。

## 复现

```sh
bash tools/measure-env/setup.sh base /path/to/checkout /path/to/build
bash tools/measure-env/measure.sh base /path/to/build
run_dir="${AILUNIA_MEASURE_ROOT:-$HOME/.local/state/ailunia-measure}/base"
python3 tools/measure-env/summarize.py "$run_dir/startup.csv" "$run_dir/after.csv"
# 面板分阶段 / heaptrack
bash tools/measure-env/stages.sh base /path/to/build
bash tools/measure-env/trace.sh base /path/to/build /path/to/checkout
```

汇总脚本接受一个或多个 CSV 路径，每个文件输出一行。也可沿用成对传入标签和路径的形式，如 `summarize.py startup "$run_dir/startup.csv" after "$run_dir/after.csv"`。

结果按时间戳存到 `${AILUNIA_MEASURE_RESULTS:-$HOME/.local/state/ailunia-measure/results}`。

## 口径说明（列定义）

`idle-sample.py` 读内核 `smaps_rollup`，各列均为**主进程**的中位数，单位 MiB：

- 总 PSS / RSS：`Pss` / `Rss` 的 75 点中位数。
- **Anon+Shmem**：逐点 `Pss_Anon + Pss_Shmem` 的中位数（以及窗口最小值）。

任何写成「X 版本内存是 Y MiB」的地方，必须写清是总 PSS、RSS、匿名 PSS 还是 Anon+Shmem。例如本机 `eb7ea36` 启动稳对应：总 PSS 42.95、RSS 54.88、Anon+Shmem 30.34。三列不能混用，同一对比也要用同一列。

## 与外部客体的口径差异

| 项 | 外部 CachyOS 客体 | 本机 |
| --- | --- | --- |
| 插件 | 12 个公开插件，21 VM | 12 个公开插件（含 `tordex/stdout`），20 VM |
| `liuguang` | `lovesion/liuguang` | `local/liuguang` |
| 布局 | 时钟、双栏、玻璃、测试壁纸 | 日常双栏（胶囊、任务栏、可视化、天气、托盘）+ 生成的测试壁纸 |
| 字体 | 回退字体 | 完整中英文字体 |
| 合成器 | 软件 Vulkan | umbriel headless + hero 核显 GLES |
| PipeWire | 私有 PipeWire 会话 | 未隔离，每 5 秒重连（日志噪声） |

绝对数不能和外部客体的 24 MiB 验收直接对比；同机 A/B 与归属分析可用。

## 首批结果（2026-12-14）

同机、同配置、每次全新隔离目录，75 点、1 Hz。Anon+Shmem 为逐点 `Pss_Anon+Pss_Shmem` 中位数。

| 构建 | 窗口 | 总 PSS | RSS | 匿名 PSS | 文件 PSS | Anon+Shmem | 最小 |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `eb7ea36` | 启动稳定 | 42.95 | 54.88 | 29.06 | 12.57 | 30.34 | 30.10 |
| `eb7ea36` | 九次关窗后 | 47.42 | 61.82 | 32.03 | 13.13 | 34.34 | 33.30 |
| `86318d9e` | 启动稳定 | 43.47 | 55.54 | 29.34 | 12.90 | 30.57 | 29.23 |
| `86318d9e` | 九次关窗后 | 47.22 | 61.93 | 31.71 | 13.38 | 33.84 | 32.50 |
| `eb7ea36` 复测 | 启动稳定 | 42.75 | 54.74 | 28.63 | — | 29.91 | — |
| `eb7ea36` 复测 | 九次关窗后 | 45.35 | 58.67 | 30.73 | — | 32.04 | — |

同版本重复的关窗窗口差约 2 MiB（42.75/45.35 与 47.42 两轮），比版本间差（约 0.5 MiB）大，一轮一个样本分辨不了。本机字体映射 `FilePmdMapped=0`、`VmFlags` 只有 `rd`，从不提升大页，`#9` 在本机无作用对象。

### 面板分阶段（`86318d9e`，每次 3 次开关，30 点）

| 阶段 | PSS | Anon+Shmem | 堆 | 其他匿名映射 | 共享 |
| --- | ---: | ---: | ---: | ---: | ---: |
| 启动稳定 | 43.46 | 30.45 | 18.39 | 6.73 | 1.27 |
| 启动器 ×3 | 45.30 | 32.29 | 19.31 | 6.94 | 2.81 |
| 系统页 ×3 | 47.72 | 34.00 | 20.26 | 8.65 | 2.32 |
| 音频页 ×3 | 46.74 | 33.43 | 20.55 | 7.81 | 2.32 |
| 再开关并静置 | 47.45 | 33.71 | 20.78 | 8.80 | 1.28 |

启动器主要留下共享缓冲（随后回落）与约 0.9 MiB 堆；系统页留下约 1.7 MiB 非堆匿名映射；叠加后堆 +2.4 MiB、映射 +2.1 MiB，共享回基线。

## heaptrack 归属（2026-12-14）

同一隔离会话跑两次（只启动 / 各开关三组面板），退出时取存活分配，按栈对比：

| 增量 KiB | 开关后 | 基线 | 增量调用 | 栈 |
| ---: | ---: | ---: | ---: | --- |
| +705.7 | 1290.2 | 584.5 | +119,413 | Cairo 内部（scaled font / surface 缓存） |
| +490.8 | 850.4 | 359.7 | +16 | `FT_New_Face ← cairo_scaled_font_create ← measureFont` |
| +195.3 | 375.1 | 179.8 | +58,753 | `pixman_image_create_bits` |
| +152.9 | 326.6 | 173.7 | +675 | `cairo_show_glyphs ← drawWithGlyphAtlas` |
| +131.1 | 1590.0 | 1458.9 | +1 | `FT_New_Face ← pango_glyph_string_extents_range` |
| +85.5 | 85.5 | 0 | +134,891 | fontconfig `__strdup` |
| +67.6 / +66.7 / +43.7 | … | 0 | … | harfbuzz / `g_malloc` / `g_realloc` |
| +36.2 | 60.8 | 24.5 | +1,939 | expat/FcInit |

合计约 2.1 MiB，与逐点采样一致。主因是字体栈：面板排版新建的 scaled font、FT face、fontconfig 字符串、harfbuzz 计划留在全局缓存，关窗不归还；其次是 Cairo/pixman surface 与 glyph 缓存。三项已合改动碰的是图片纹理和字体文件页，不碰这块字体堆缓存，所以本机 A/B 无变化。

## 试验：面板关闭时释放字体上下文（#12）

在 `86318d9e` 上改：`CairoTextRenderer` 抽出 `createFontContext()`，新增 `releaseFontContext()`（清空度量/图集缓存、销毁并重建自有 Pango font map）；`RenderContext::releaseTextFontCaches()`；面板关闭回调调用。heaptrack 退出时存活分配：

| 场景 | 存活总量 | 面板增量 |
| --- | ---: | ---: |
| 基线（不开关面板） | 9.39 MiB | — |
| 开关面板，未打补丁 | 11.85 MiB | +2.46 |
| 开关面板，释放字体上下文 | 10.36 MiB | +0.97 |

增量 −1.49 MiB（−61%），两条 `FT_New_Face` 栈归零；剩下 +0.9 MiB 是 Cairo/pixman 库级全局缓存，销毁 font map 收不回。

**外部客体复跑结论**（#3 评论）：旧版 `045e626`/新版 `149c3b2` 各一次新启动快照，关窗后主堆 16,708 → 15,740（−968），匿名 PSS 25,264 → 24,864（−400），但文件 PSS 12,182 → 14,100（+1,918）、字体 RSS 620 → 2,432，总 PSS 38,599 → 40,118。主堆下降是真实的，总 PSS 被字体文件页读回抵消，所以 **heaptrack 的 1.49 MiB 不能记成常驻收益**；是否保留 #12 由维护者定，回退只涉及 `763683528`。

## 外部复跑与 #12 回退（2026-12-15）

#3 评论里 `eb7ea36 | 30.34 | 34.34` 那张表用的是**逐点 `Pss_Anon + Pss_Shmem` 中位数**，不是总 PSS 也不是 RSS。同两窗的总 PSS 是 42.95 / 47.42，RSS 是 54.88 / 61.82。

外部客体复跑 #12 前后两个提交（`045e626` → `149c3b2`）：

- 关窗后主堆匿名页 16,708 → 15,740 KiB（−968），其他匿名映射 4,968 → 5,536（+568），匿名 PSS 净少 400 KiB（25,264 → 24,864）。
- 文件 PSS 12,182 → 14,100，字体 RSS 620 → 2,432（`NotoSansCJK-Medium.ttc` 320 → 2,304），总 PSS 38,599 → 40,118、RSS 44,048 → 45,644。**不把 heaptrack 的 1.49 MiB 记成常驻收益。**
- 每次 `releaseFontContext()` 会清空 `m_glyphRuns` / `m_glyphAtlasCache` 与字体上下文；同一段文字下一帧重新排版、栅格化并向同一代图集重新上传字形位置（测试 9/32/64/128 次绘制累计上传 558/1,984/3,968/7,936 次，请求页数 1→2→3），存在图集膨胀风险。

处理：回退 #12（revert `763683528`），恢复面板关闭不销毁 Pango 上下文的行为；本地安装版本同步重建为回退后的 master。

## 变更记录

- 2026-12-15：整理到 `tools/measure-env/`，脚本去硬编码路径，补口径说明（总 PSS / RSS / Anon+Shmem），列名统一为纯文本。
