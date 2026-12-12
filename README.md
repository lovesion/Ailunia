# Ailunia

<img src="docs/assets/ailunia-logo.png" width="160" alt="Ailunia logo">

包名 / 应用 ID：`icu.mismiaow.ailunia`。

主命令是 `ailunia`，安装时也会创建兼容符号链接 `noctalia`。快捷键可用轻量客户端 `ailuniactl`，例如 `ailuniactl panel-open control-center calendar`。原有 `ailunia msg` 命令继续可用。

**可选 CPU 绘制**　默认使用 Vulkan。用 `-Dcpu_renderer=true` 可单独构建 Cairo 与 Wayland 共享内存版本。[构建和运行方法、透明及毛玻璃实拍](experiments/rendering/cpu/README.md)。

zui 版 Noctalia：用 **zui (Zig/Vulkan)** 替换 noctalia 的 **GLES + Cairo/Pango** 渲染层，
保留 noctalia 的全部功能、配置、插件 API 与外观，先只支持 **umbriel** 合成器。

## 一句话结论

不复刻、不改写、不换栈 —— **只换渲染后端**。复用 noctalia 约 70% 的代码
（服务层、配置、插件宿主、全部界面逻辑），把 `lib/render` 与文本层换成 zui。

| 项 | 结论 |
|---|---|
| 基线 | noctalia 5.7.0（上游 fork），只保留 umbriel driver |
| 引擎 | zui（Zig + Vulkan），通过 C ABI 薄封装嵌入 |
| 语言 | C++23（noctalia 现有代码）+ Zig（zui） |
| 目标内存 | **40–55 MB**（不是 20 MB，原因见 `docs/04-measurements.md`） |
| 工程量 | 17–23 周 ≈ 4–6 人月 |
| 首版可用 | 1.5–2 个月 |
| 外观/动效等价 | 3–4 个月 |

## 预期收益与实测范围

- 能拿到的：摆脱 Cairo/Pango 的整串光栅化、GLES 后端和每串一张纹理；
  换成共享字形 atlas + Vulkan 提交。实测这部分上限约 **15–20 MB**。
- [早期测量](docs/04-measurements.md)的 24 个 Luau VM 合计 22.3 MB。维护者在 Intel 原机上对照 master 和 `5f868302`，两版均加载 12 个插件、22 个 VM。各采 75 次，线程由 32 降到 15，PSS / RSS 由 83.56 / 104.00 降到 59.09 / 70.37 MiB。[原机长测与后续版本](docs/16-memory.md)单独记录。
- [同机对照](docs/16-memory.md)使用 CachyOS 客体和软件 Vulkan。Ailunia 无插件、带时钟时，75 秒的主进程 PSS / RSS 中位数为 45.45 / 48.39 MiB。面板、插件和显卡驱动都会影响结果。

本轮交付的 `4c33ba7` 修复了双屏圆角占满画布、控制中心标签错位、锁屏背景倒置、壁纸平铺和淡入时变暗等问题。构建时请同时更新 C++、zui-shim 和仓库内的 zui。使用官方录屏插件 1.6.1 时，当前固定图与双后端对照各通过 19/20，选区下侧的遮罩仍需外部插件修复。[历史 20 张图与当前对照的差别](docs/15-ux-audit.md)单列。

## 文档

| 文件 | 内容 |
|---|---|
| `docs/01-decision.md` | 六种技术栈的选型对比与最终结论 |
| `docs/02-goal.md` | "完全兼容"的定义、兼容面清单、验收口径 |
| `docs/03-architecture.md` | 后端替换架构、FFI 边界、线程与所有权规则 |
| `docs/04-measurements.md` | 本机实测数据（noctalia / 插件 VM / calico 对照） |
| `docs/05-plan.md` | 里程碑、周级排期、每个阶段的验收标准 |
| `docs/06-risks.md` | 风险清单、跟版策略、放弃条件 |
| `docs/07-rejected.md` | 被否掉的路线（共享 VM、文本缓存降额、整栈重写） |
| `docs/08-workflow.md` | 构建、headless 验证、golden image 流程 |
| `docs/09-m0.md` | M0 交付记录：C ABI、meson 接入、无头矩形验证 |
| `docs/10-m1.md` | M1 进展：zui 后端接管真实表面（bar/设置向导） |
| `docs/11-m2.md` | M2 第一版：离屏/缓存层、锁屏模糊、1.5x、三面 golden |
| `docs/12-m3.md` | M3 起步：启动器/控制中心/设置/通知接通与逐面 golden |
| [M4](docs/13-m4.md) · [M5](docs/14-m5.md) | 双后端对照与第三方插件 |
| [桌面体验](docs/15-ux-audit.md) | 实际操作、画面对照及历史截图的适用范围 |
| [内存与响应](docs/16-memory.md) | 原机、CachyOS 客体和公开插件的短测及长测 |
| [运行时资源](docs/17-runtime.md) | 按用户操作划分常驻服务、首帧、图集和脚本的生命周期 |

## 状态

- 2026-12-10：方案定稿。
- 2026-12-10：**M0 完成** —— `zui-shim` 的 C ABI v1 可链接，meson 调
  `zig build`，`noctalia --version` 报告 zui 版本，`ailunia-zui-smoke` 在
  headless umbriel 上画出圆角矩形。详见 `docs/09-m0.md`。
- 2026-12-10：**M1 完成** —— `NOCTALIA_RENDERER=zui` 下真实 bar 与设置
  向导已由 zui 绘制（矩形/渐变/图片/共享 glyph atlas 文字），
  `tools/zui-app-check.sh` 无头验证通过。离屏层/模糊/自定义 GL 节点属于 M2。
  详见 `docs/10-m1.md`。
- 2026-12-10：**M2 完成第一版** —— zui 离屏/缓存层记录-重放、锁屏模糊
  壁纸可见、1.5x 分数缩放、bar 1x/1.5x + 锁屏三面 golden image 全部通过。
  详见 `docs/11-m2.md`。M3 开始接通全部表面。
- 2026-12-10：**M3 完成** —— 启动器、控制中心、设置、通知、OSD、
  剪贴板、壁纸面板、会话面板、桌面组件编辑器、屏幕圆角、插件面板/层/桌面组件
  已在 zui 上渲染；`tools/golden-check.sh` 覆盖 20 个检查。音频频谱/图/天气/
  壁纸过渡/倒计时环/锁屏过渡均有 zui 回退，壁纸遮罩已用 zui DestinationOut 挖洞。详见 `docs/12-m3.md`。
- 2026-12-11：**M4 完成** —— `tools/parity-check.sh --gate` 20 个 shell 面全部 ≤3%：
  最大 changed 2.17%（剪贴板），最大 mean 0.521%（控制中心静态开关行）。
  详见 `docs/13-m4.md`。
- 2026-12-11：**M5 完成** —— `tools/plugin-check.sh` 自动枚举本机 13 个插件、
  26 个 entry（10 panel / 13 bar / 2 desktop / 1 layer），全部渲染/日志通过，
  包括实际触发的 screen_recorder region overlay。详见 `docs/14-m5.md`。
- 已完成的先期工作（在 noctalia fork 上验证过）：内存回收 patch、
  `plugins stats` 计量 —— 见 `docs/04-measurements.md`。

## 交接

当前实现状态、已知问题、构建/验证/调试方法和建议顺序见
[`HANDOVER.md`](HANDOVER.md)。

从该快照继续核对的锁屏基线、纹理回归及本机验收范围见 [续接记录](HANDOFF.md)。
第三方日历底板、系统监视器曲线、进度环、加载动画、阴影和分数缩放的复现与回归结果见[桌面体验审查](docs/15-ux-audit.md)。
空闲、日历开关、连续换图、真实插件和快捷键的复现命令与逐次采样见[内存与响应实测](docs/16-memory.md)。
