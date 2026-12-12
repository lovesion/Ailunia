# Goal

按 [Ailunia 交接](HANDOVER.md) 解决 [#4](https://github.com/lovesion/Ailunia/issues/4) 和影响桌面使用的问题。保持现有功能、动画、输入和脚本隔离。常驻目标 PSS < 50 MiB、RSS < 100 MiB。进一步争取无插件基线 RSS 20 MiB、单插件增量 ≤ 1 MiB。可见时延、驻留、CPU 和线程分别核对。

# Done When

- [x] 复现 #4 的日历底板和系统曲线问题，核对[原机反馈](https://github.com/lovesion/Ailunia/pull/3#issuecomment-7647991414)。
- [x] 在 [PR #3](https://github.com/lovesion/Ailunia/pull/3) 交付 `4c33ba7` 及对照证据，确认 `4bd2679` 可合并。保留 20 张历史基线。外部录屏补丁只留本地。
- [x] 将插件清单和重载修复推送到同一 [PR #3](https://github.com/lovesion/Ailunia/pull/3)，核对远端代码提交 `224b3f1`。
- [x] [区分原机、客体与长测版本](docs/16-memory.md)，将[诊断程序及合成器的数字](docs/17-runtime.md)与正式程序分列。

# Plan

- [x] [上轮清单](https://github.com/CrispBiscuit/Ailunia/blob/4bd2679ffc23d97a2f1655dac7b8d4cc743f524f/PLAN.md)已完成的画面、交互及资源项目，见[交接索引](HANDOFF.md)。
- [x] 分开核对[原机短测](https://github.com/lovesion/Ailunia/pull/3#issuecomment-7648328250)和早期长测，比较同客体下正常时钟和 Calico。
- [x] 复核双屏、快捷按钮、主题、锁屏朝向与模糊、平铺、淡入、遮罩、编辑器和图集撤除。核对 222 个 Meson 用例、9 个 shim 和 80 个 zui 用例。
- [x] `4c33ba7` 安装包启用 12 个公开插件，开关 9 个面板，[观察 70 分钟](docs/16-memory.md)。核对 7 次后台刷新、脚本变化及终态。
- [x] 交叉核查启动、服务及驱动的常驻成本。排除无稳定收益的分配器、短着色器、全局提频和强制回收。
- [x] 实现同一配置事务内复用清单和缓存共享。通过同长度同时间戳变更、覆盖、拒绝、回滚和恢复用例。
- [x] 对照 16 轮更新的暂存清单。复现整目录替换后仍运行旧脚本，测试重绑、未改服务、模块修复与回调期间换目录。
- [x] 核对 `4d33a1c` 构建的 222 项测试、首次与复启的实际文件事件和 Umbriel 会话。复现图层与桌面组件漏更，验证 `e6ec4cd` 四类入口更新。
- [x] 对照 23 / 32 / 0 个 VM 的树和字典、顶点特化、CPU 合成原型。后者实测空闲 RSS 20.85 与 21.68 MiB，模糊和画质仍有差异，不作为默认后端。
- [x] 核对改名、仅修模块和时间戳变化，保留[逐阶段证据](docs/assets/retained-entry-recovery.csv)。
- [x] 将[实测 CPU 源码、后续原型和图集补丁](experiments/rendering/README.md)独立存放，核对源码哈希、两版链接、日历原图和补丁适用性。保持默认 Vulkan 构建。
- [ ] 插件修复后的完整安装包尚未长测。双画布路径缓存回收、顶点特化动画、插件分配和 CPU 原型真实配置仍需复核。
- [ ] [新版原机长测](https://github.com/lovesion/Ailunia/pull/3#issuecomment-7648363894)待维护者回复，单列 Intel 驱动、私有插件、原机主题和交换。
