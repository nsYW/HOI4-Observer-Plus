<p align="center">
  <img src="assets/hoi4_observe_plus_thumbnail.png" alt="HOI4 Observer+ 看海+" width="320" />
</p>

<h1 align="center">HOI4 Observer+ / 看海+ (v1.0)</h1>

---

你还在为退出观察者模式，而不能显示事件而苦恼吗？  
你还在为观察者模式无法操纵 AI 而苦恼吗？  
你还在为 `script_gui`（超事件、政策玩法 UI）无法关闭或开启而苦恼吗？  

**快来试试 看海+（HOI4 Observer+）吧！**

> ⚠️ **说明**：目前只是个随手做的**玩具项目**（兼容原版及 TNO / MD / TFR / KR 等大型 Mod，单文件原生 DLL，与 `hoi4_perf_accel.dll` 及 Steam 覆盖层兼容）。

- **观察者随心操控**：观察者模式下可直接点国策、科技、决议及各类 Mod 的 `script_gui` 按钮，支持顶栏一键切换 `玩家模式 ⇄ 观察者`，切回扮演国家自动修复事件不弹出 Bug。
- **智能弹窗过滤**：按需拦截欢迎页/和平弹窗、超级事件、独立机制窗，同时保留顶栏嵌入式 HUD 与入口按钮。
- **纯粹看海模式**：一键隐藏全部 HUD 与右下角眼球，自动切观察者并去战争迷雾，保留地图兵牌（支持 `0.6x ~ 1.65x` 实时缩放）与战斗气泡，顶栏自带**暂停 / 1~5 速控制**及**可展开 Top-16 全球伤亡榜**，按 `ESC` 秒还原。
- **极简免配置**：直接将 [`dist/hoi4_observe+.dll`](dist/hoi4_observe+.dll) 放入游戏目录 `plugins/` 文件夹（由 `version.dll` 插件加载器引导）；自行编译请带子模块拉取 `git clone --recursive` 后运行 [`build.bat`](build.bat)（底层基于 [`sig_engine`](https://github.com/nsYW/sig_engine) 与 [`engine_core`](https://github.com/nsYW/engine_core)，采用 GPL-3.0 协议）。

---

Still annoyed that exiting Observer Mode breaks event popups?  
Still frustrated that you can't control AI countries while observing?  
Still stuck unable to close or toggle `script_gui` windows (Super Events, custom policy/mechanic UIs)?  

**Come try HOI4 Observer+ (看海+)!**

> ⚠️ **Note**: Currently just a little **toy project** (works with Vanilla & overhaul mods like TNO / MD / TFR / KR; standalone native x64 DLL, compatible with `hoi4_perf_accel.dll` and Steam Overlay).

- **Full Observer Control**: Click focuses, techs, decisions, and modded `script_gui` buttons directly in Observer Mode; one-click `Player ⇄ Observer` toggle in the title bar with automatic fix for the vanilla missing-events bug when taking over a nation.
- **Smart Popup Filtering**: Optionally filter welcome/peace popups, Super Events, and standalone mechanic panels while keeping embedded topbar HUDs and opener buttons intact.
- **Pure Watch Mode**: Hide all HUDs & the floating eyeball in one click, auto-enter Observer Mode & toggle off Fog of War, keep map unit counters (live `0.6x – 1.65x` scaling) and combat bubbles visible, with built-in **Pause / Speed 1–5** controls and an expandable **Top-16 Global Casualties Leaderboard** (`ESC` restores everything).
- **Drop-in Usage**: Copy [`dist/hoi4_observe+.dll`](dist/hoi4_observe+.dll) into your game's `plugins/` folder (loaded by a `version.dll` plugin loader); to build from source, clone with `git clone --recursive` and run [`build.bat`](build.bat) (powered by [`sig_engine`](https://github.com/nsYW/sig_engine) & [`engine_core`](https://github.com/nsYW/engine_core), licensed under GPL-3.0).
