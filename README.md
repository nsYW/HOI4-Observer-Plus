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
- **纯粹看海模式**：一键隐藏全部 HUD 与右下角眼球，自动切观察者并去战争迷雾，保留地图兵牌（支持 `0.6x ~ 1.65x` 实时缩放）与战斗气泡，顶栏自带**暂停 / 1~5 速控制**及**可展开 Top-16 全球伤亡榜**，按 `ESC` 退出。
- **极简免配置**：直接将 [`dist/hoi4_observe+.dll`](dist/hoi4_observe+.dll) 放入游戏目录 `plugins/` 文件夹（由 `version.dll` 插件加载器引导）；自行编译请带子模块拉取 `git clone --recursive` 后运行 [`build.bat`](build.bat)（底层基于 [`sig_engine`](https://github.com/nsYW/sig_engine) 与 [`engine_core`](https://github.com/nsYW/engine_core)，采用 GPL-3.0 协议）。

### 看海和恢复

- 拖动眼球按钮可以调整位置，切换分辨率时保留相对位置。按钮大小跟随游戏画面高度，1080p、1440p、2160p 下分别为 30、40、60 像素。鼠标移入或移出时，外圈会在 120 毫秒内渐亮或淡出。
- 点击顶栏兵牌倍率右侧的按钮，按 **自动聚合 → 仅战斗 → 详细显示** 循环切换。默认「自动聚合」保留远景兵牌和战斗气泡，按游戏或 Mod 原有的距离合并兵牌，不再延长模型和箭头的显示距离。「仅战斗」通过距离设置隐藏兵牌、部队模型和移动箭头，保留陆战和海战气泡，适合大规模战争。「详细显示」沿用旧版的远景细节，兵牌较多时开销更高。
- 左键点击兵牌倍率放大一档，右键缩小一档。缩放只在看海绘制时生效，退出后各图标沿用游戏原本的大小。「仅战斗」会暂停缩放，切回其他档位后沿用上次的倍率。插件会记住视图和倍率，旧版配置无需修改。`[Settings]` 下的 `WatchCounterView` 可设为 `grouped`（默认）、`battles` 或 `detailed`。
- 游戏内面板需要 DirectX 11。只有确认已进入观察者模式，插件才会隐藏 HUD 和启用自动继续。手动点击暂停或按空格暂停后，自动继续会等待手动恢复。
- `ESC` 会尝试恢复原国家或观察目标，以及原先的暂停、速度、迷雾、事件、HUD 和 AI 托管状态。如果原国家无法接管，面板会提示重试。点击顶部「观察者」重试，或先选择其他国家再接管。
- 顶栏日期跟随游戏时钟，跨天即更新。右键点击伤亡栏可切换当前战事和本局累计。伤亡从本次载入开始，每秒采样一次，退出看海后继续统计。读档前已结束的战争及两次采样间的变化可能无法还原。返回菜单、游戏状态对象更换或游戏日期回退会清空记录，数据不会写入存档。
- TNO 超级事件有需要玩家确认的后续效果。过滤时，眼球上的橙点提示有待处理事件。退出纯粹看海，打开面板并点击底部提示，即可在原版事件窗口中手动选择。插件不会自动代选。事件仍受 Mod 自己的条件和时限约束。

### 过滤与测试

`plugins/hoi4_observe+.ini` 支持带或不带 BOM 的 UTF-8。可在 `[SguiAllow]` 和 `[SguiBlock]` 中每行写一个窗口或音效标识，忽略英文大小写，按子串匹配，允许规则优先。已知 TNO 和 TFR 窗口会关联相应音效。对未识别的关联，可单独添加音效标识。退出游戏后编辑，重启生效。

```ini
[Settings]
BlockSuperEvents=1
MuteBlockedSuperEvents=1

[SguiAllow]
USA_american_iranian_war_super_event
```

安装 MSVC x64、Windows SDK 并拉取子模块后，可在项目目录运行以下命令。第一条编译插件并运行离线回归测试，第二条额外只读检查指定游戏文件。在支持 DX11 WARP 的系统上还会检查 1× 和 2× 离屏渲染。将示例路径替换为本机路径。可用环境变量 `OBS_BUILD_DIR` 和 `OBS_DIST_DIR` 指定输出目录。

```bat
build.bat test
build.bat test "E:\SteamLibrary\steamapps\common\Hearts of Iron IV\hoi4.exe"
```

---

Still annoyed that exiting Observer Mode breaks event popups?  
Still frustrated that you can't control AI countries while observing?  
Still stuck unable to close or toggle `script_gui` windows (Super Events, custom policy/mechanic UIs)?  

**Come try HOI4 Observer+ (看海+)!**

> ⚠️ **Note**: Currently just a little **toy project** (works with Vanilla & overhaul mods like TNO / MD / TFR / KR; standalone native x64 DLL, compatible with `hoi4_perf_accel.dll` and Steam Overlay).

- **Full Observer Control**: Click focuses, techs, decisions, and modded `script_gui` buttons directly in Observer Mode; one-click `Player ⇄ Observer` toggle in the title bar with automatic fix for the vanilla missing-events bug when taking over a nation.
- **Smart Popup Filtering**: Optionally filter welcome/peace popups, Super Events, and standalone mechanic panels while keeping embedded topbar HUDs and opener buttons intact.
- **Pure Watch Mode**: Hide all HUDs & the floating eyeball in one click, auto-enter Observer Mode & toggle off Fog of War, keep map unit counters (live `0.6x – 1.65x` scaling) and combat bubbles visible, with built-in **Pause / Speed 1–5** controls and an expandable **Top-16 Global Casualties Leaderboard** (`ESC` exits and attempts to restore the prior game state).
- **Drop-in Usage**: Copy [`dist/hoi4_observe+.dll`](dist/hoi4_observe+.dll) into your game's `plugins/` folder (loaded by a `version.dll` plugin loader); to build from source, clone with `git clone --recursive` and run [`build.bat`](build.bat) (powered by [`sig_engine`](https://github.com/nsYW/sig_engine) & [`engine_core`](https://github.com/nsYW/engine_core), licensed under GPL-3.0).

### Recovery and testing

Drag the floating eye to reposition it. It keeps its relative position across resolution changes and measures 30, 40 or 60 pixels at 1080p, 1440p or 2160p respectively. Its highlight fades in and out over 120 ms on hover.

Click the button beside the counter scale to cycle through **Grouped → Battles → Detailed**. Grouped keeps distant counters and battle bubbles visible while using the game's or mod's normal grouping, model and arrow distances. Battles hides unit counters, models and movement arrows while keeping land and naval battle bubbles. Detailed restores the previous long-range detail and can cost more in large wars.

Left-click the scale to step up and right-click to step down. Scaling applies only while drawing Pure Watch. Battles suspends scaling without losing your preference. The plugin remembers both settings. Existing INIs default to `WatchCounterView=grouped` under `[Settings]`. The other values are `battles` and `detailed`.

The overlay requires DirectX 11. If control cannot be restored, click the Observer badge to retry. The date follows the game clock independently of the casualty counter. Right-click the casualty bar to switch between active losses and an estimate sampled once a second since loading. Returning to the menu, replacing the game state or rewinding the game date resets the estimate. No history is written to the save.

An orange dot on the floating button indicates a pending TNO Super Event. Leave Pure Watch and use the panel footer to open the native event. Choose the option yourself before the mod replaces or expires the event. Known event names also apply to linked sounds. For other sounds, put the sound identifier on its own line under `[SguiAllow]` or `[SguiBlock]` in the plugin INI.

Run `build.bat test` with MSVC x64 and the Windows SDK for offline regression tests. Pass the path to `hoi4.exe` as a second argument for the optional read-only compatibility check. On systems with DX11 WARP the suite also checks 1× and 2× offscreen rendering. Neither test starts the game.
