# Ailunia 续接 · 2026-12-12

[PR #3](https://github.com/lovesion/Ailunia/pull/3) 从 `CrispBiscuit:followup/zui-cache-and-controls` 指向 `lovesion:master@b8d75c5`。[此前记录](https://github.com/CrispBiscuit/Ailunia/blob/796f893d80bca43d93d044c19f073e11ce760656/HANDOFF.md)保留早期包和回滚索引。原始 [HANDOVER.md](HANDOVER.md) 按编写时的状态保留。

## 交付和环境

- `D:\Github\Ailunia`，本机复查脚本和包位于 `scratch/handoff/idle4`。程序提交 `4c33ba7`，`ailunia-4c33ba7-linux-x86_64.tar.gz` 的 SHA-256 为 `901dffb0003f13a1b504f75d170d9c6c7e33136e0cb4ce93cc7b7989e8d07a1e`。含 `usr/local` 安装树和许可证，已核对链接和 112 个文件。未在笔记本部署。保留 `5d1b2ee` 回滚包。
- Ubuntu-Codex 中用 `bash scratch/handoff/arch.sh run` 进入隔离 Arch SDK。同步 C++、zui-shim、third_party/zui。源码为 `/src`，构建为 `/work/build`。用 `meson compile -C /work/build`、`meson test -C /work/build --no-rebuild`、[Zig 测试](zui-shim/README.md)。选择控件的行高用例需真正的等宽字体。客体有中英文字体。
- `E:\VMs\Ailunia-CachyOS` 独立 UEFI VHDX、KVM、6 vCPU、8 GiB、7.3.7-2-cachyos。用 `idle4/vm.py` 传入临时介质，每轮独占。客体普通用户无头 umbriel、软件 Vulkan、离线。证据根为虚拟机目录的 `evidence/20261212T`，下列后缀按 UTC。外部录屏补丁只在本机 `scratch/handoff/vm-followup/recorder-flex.patch`。

## 进度

已推送插件修复至 `224b3f1`。`4d33a1c` 的构建 `1c56b777` 在 `135308Z-registry5-unit` 通过 222 项。`135928Z-registry5-check` 是首次和复启的事件数。`135430Z-host5-swap` 复现漏更，`140847Z-host5-fixed` 核对 `e6ec4cd`（`e757e17a`）四个入口。`142144Z-hot6-recover` 的 `90b585d4` 由 `hot6-report.py` 核对，16 个阶段均通过。该版未重复完整安装包长测。

`135608Z-props5-check`、`140136Z-vertex5-pair`、`141048Z-soft5-pair` 均为诊断版。[渲染实验](experiments/rendering/README.md)包含实测的 soft5、只验证链接的 soft6、采样脚本和图集补丁。未启用到正式构建。当前本地 3 个 Zig 文件已有该补丁，勿重复应用。`scene6-red.log` 和 `path6-compile.log` 分别为 79/80 和 81/82，均因同一个 scene 测试中断，双画布探针未运行。

## 核查索引

[工作清单](PLAN.md) · [画面](docs/15-ux-audit.md) · [内存](docs/16-memory.md) · [资源归属](docs/17-runtime.md)

- `122212Z-integration-unit` 测试程序 `611f1aed`，Meson 222 项通过，中文布局和选取另测。安装程序 `2107198e` 只变更动态链接信息。`122705Z-ship-4c33ba7` 对应 `ship-data-4c33ba7.py`、`check-legacy4.py` 和 `release-scenes.py`。新固定图和双后端各 19/20，原始 14/20。录屏临时副本分别 20、20、15。#4 五项通过。
- `084135Z-public-compare` 是 master 与 `5d1b2ee`。`123839Z-soak-4c33ba7` 对照 `5d1b2ee` 和安装包。`soak-data-4c33ba7.py` 与 `soak5-account.py` 已核对 70 分钟 841 点、32 个 VM 和 7 次后台同步。
- `100937Z-gc-replay`、`102947Z-gc-production` 农历回放，`102740Z-multi-screen` 双屏，`103523Z-graphics-pair` 回收，`104146Z-host-cost` 合成器，`104806Z-baseline-idle` 重查高 CPU。
- `111826Z-control-fixture`、`112531Z-scene-oracles`、`112816Z-blur-check` 保存 GLES 参考来源。`114044Z-variance-check` 模糊，`120808Z-mask-retry` 重试，`121120Z-tile2-check` 平铺，`121218Z-fade-check` 换图，`121750Z-cycle-fixed` 图集撤除。

[原机画面](https://github.com/lovesion/Ailunia/pull/3#issuecomment-7647991414)和[同配置短测](https://github.com/lovesion/Ailunia/pull/3#issuecomment-7648328250)对应 `5f868302`。维护者已恢复 master。[原机长测](https://github.com/lovesion/Ailunia/pull/3#issuecomment-7648363894)待回复。
