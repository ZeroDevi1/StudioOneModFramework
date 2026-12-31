# Studio One Mod Framework

面向 Windows x64 **Studio One / Fender Studio Pro 8.x** 的模块化原生扩展框架（由 `FenderScaleAssistant` 正式升级重构）。

> **核心理念**：100% 原生 CCL UI 融合（零割裂外部浮窗）+ 工程级加固 Hook 引擎（MinHook + ABI 契约校验 + 两阶段排空卸载 + 构建期 Skin 插槽合成）。后续新增任何编曲或效率功能，只需在 `mods/<mod-id>/` 新建独立 Mod 目录，**无需修改 Loader、Hook 引擎或构建主干**。

---

## 架构总览

```text
┌────────────────────────────────────────────────────────────────────┐
│                       功能模块 Mods (mods/)                         │
│  scale-assistant · chord-assistant · harmony-assistant-pro         │
│  midi-strum · multitrack-editor-plus · smooth-render               │
│  light-piano-roll · auto-pin · transport-plus                      │
└─────────────────────────────────⇅──────────────────────────────────┘
┌────────────────────────────────────────────────────────────────────┐
│                  Mod SDK / Framework (framework/)                  │
│  Hook Registry      (vendored MinHook v1.3.4 · 冲突拦截 · 链式挂载) │
│  Signature & ABI    (全局唯一 AOB + 18 项指令操作数/偏移契约探针)    │
│  Skin Composer      (共享面板插槽合并 · 独占冲突拦截 · 禁 @fenderbase)│
│  Host Bridge        (CCL 反射 · 动态虚表 · 统一 UI 线程安全派发器)   │
│  State & Events     (命名空间配置 · 跨 Mod 事件总线 · 旧配置自动迁移)│
│  Diagnostics        (两阶段排空卸载 · 零开销日志开关 · Mod 健康报告) │
└─────────────────────────────────⇅──────────────────────────────────┘
┌───────────────────┬─────────────────────┬──────────────────────────┐
│  C++20 Native SDK │  CCL JS Mod Runtime │  CCL Skin XML Composer   │
└───────────────────┴─────────────────────┴──────────────────────────┘
┌────────────────────────────────────────────────────────────────────┐
│           Studio One / Fender Studio Pro 8.x (Windows x64)         │
│       Note Editor · Arrangement · Chord Track · PlugIn Editors     │
└────────────────────────────────────────────────────────────────────┘
```

---

## 内置 9 大独立 Mod

| Mod ID | 功能简介 | 核心能力 |
| --- | --- | --- |
| `scale-assistant` | **音阶助理** | 保持 `Snap to Scale = Off` 自由输入；网格与琴键跟随参考调式（宿主调式 / 锁定独立音阶 / 跟随和弦轨）、独立主音标记、白/黑键首调音级（`1–7` / `I–VII`）、调外音暖红警示色 |
| `chord-assistant` | **和弦助手 & 色彩和声工作台** | 无缝融合进宿主原生 `600×400` 和弦选择器（编辑 / 24 行色块列表 / 4 层同心弧邻近雷达 / 360° 双环五度圈 / 华萃康《色彩和声》工作台），点击推算音阶通过跨 Mod 事件一键锁定钢琴卷帘 |
| `harmony-assistant-pro` | **和声助手 Pro** | 14 项原生 Undo/Redo 快捷键与「和弦」动作菜单命令：和弦上下转位、还原原位、Drop 2 / Drop 3 / Drop 2&4、密集/开放排列、自动声部进行、5 种 R&B/Jazz 声部排列、避让友好张力音推荐、斜杠低音（Slash）与低音八度加倍 |
| `midi-strum` | **MIDI 扫弦** | Cubase 16 风格非破坏式 MIDI 扫弦弹窗与快速命令（下扫/上扫/交替扫弦/重置/固化），支持起始/结尾张力、斜率曲线、力度斜坡与微人性化 |
| `multitrack-editor-plus` | **多轨编辑增强** | 动作菜单与快捷键：Cubase 式一键切换「仅编辑当前轨 / 允许编辑多轨」（兼容展开自动化包络轨）、独编选中音符所在轨、切至上/下一可见轨、背景音符透明度（15%–100%）与柔和降饱和/鬼影灰色彩、隐藏背景力度条（含底部力度泳道）、跨轨选中最高/最低声部 |
| `light-piano-roll` | **浅色钢琴卷帘** | 位于「选项 → 常规 → 外观」，提供 **默认深色 / Cubase 浅灰 / 护眼暖灰 / 高对比浅色** 四档预置，同步切换深炭黑/浅色自适应播放线，并与 `scale-assistant` 通过 `HookPolicy::Chainable` 零冲突叠加 |
| `smooth-render` | **平滑渲染优化** | 位于「选项 → 高级 → 编辑」，基于 DWM VBlank 硬件帧步调同步、主线程占空比感知自适应分频与小数 DPI 滚动优化，显著提升高刷屏播放与拖拽缩放流畅度 |
| `auto-pin` | **插件自动图钉** | 位于「选项 → 高级 → 编辑」，顺应原生 `cclgui` `PopupFrameItem::setPinned` 机制，支持 **关闭 / 仅乐器 / 乐器与效果器** 三档默认独立窗口（自动跳过工程恢复与选轨切窗） |
| `transport-plus` | **走带增强** | 停止状态调整工程 BPM 时按音乐拍子（Bar.Beat）自动锚定并保持播放线所在小节位置（播放中不干预防跳音） |

---

## Hook 框架 4 项工程加固

1. **通用 Hook 引擎（MinHook + HookRegistry）**：底层升级为 vendored **MinHook v1.3.4**（HDE64 指令边界解码、RIP 相对指令重定位、线程冻结安全补丁与跳板池）；上层 `HookRegistry` 维护按 Mod 归属的独占冲突拦截与 `HookPolicy::Chainable` 多 Mod 链式调用。
2. **AOB + ABI 契约探针（`AbiOffsetProbe`）**：不再只校验函数入口序言，而是对每个 Hook 在函数体窗口内验证/提取关键结构体偏移与虚表槽位（如 `PitchScaleModel + 0xF8`、`NoteEvent + 0x48/+0x60`、`Transport + 0x140`、`PlugInEditor + 0x138` 等 18 项契约），任一偏移失配即自动安全降级该 Mod。
3. **两阶段排空卸载与生命周期**：所有 Detour 统一受 `ScopedHookCall` 引用计数守卫；卸载时严格执行「置停用标志 → 恢复入口字节 → 等待在途调用归零 → 同线程销毁 UI 派发器与释放缓存 → 最后释放跳板」，并区分 `atexit` 与进程终止期避免 Loader Lock 死锁。
4. **构建期 Skin Registry & Composer**：多个 Mod 共享 `EditingOptionsContent`、`MusicEditorInspectorContent`、`MusicScalePanelContent` 等宿主面板时，通过声明式插槽按优先级合成单一原生 Overlay；重复独占声明或符号撞名在构建期直接报错拦截，并强制禁止 `@fenderbase`。

---

## 目录结构

- `framework/native/`：C++20 Mod Framework SDK 核心（`include/somf/`、`src/`）与 vendored `third_party/minhook/`
- `framework/js/runtime.js`：CCL JavaScript Mod Runtime（统一服务对象、配置迁移、中英 UI 检测、跨 Mod 事件总线）
- `framework/skin/shells.xml`：宿主共享面板原生外壳与插槽注册表
- `mods/`：9 个独立自治的内置 Mod（每个 Mod 含 `mod.json`、`native/`、`js/`、`skin/`）
- `tools/`：`skin_composer.py` 与 `mod_builder.py`
- `build.py`：一键自动发现 Mod、编译 MSVC x64 DLL、合成 Skin/JS 并打包 Release ZIP
- `scripts/install.ps1` / `scripts/uninstall.ps1`：一键安装（自动清理旧版 `fenderscaleassistant.scaleassistant` 冲突并迁移配置）与卸载
- `showcase/`：基于 **Remotion** 的 B站 1080P60 宣传演示视频与高清封面生成工程
- `docs/MOD_DEVELOPMENT.md`：开发者指南（如何新增一个独立 Mod）

---

## 安装与使用

> **适用版本**：基线实测于 Windows x64 **Fender Studio Pro 8.2.0 Build 114903**（Studio One 生态）；采用两级唯一 AOB + 18 项 ABI 契约校验，跨小版本按 Mod 独立激活与安全降级。

### 方式一：下载 Release 压缩包安装

1. 保存工程并**完全退出 Studio Pro 8**。
2. 前往 [GitHub Releases](https://github.com/ZeroDevi1/StudioOneModFramework/releases) 下载最新 `StudioOneModFramework-<version>-win64-StudioPro-8.2.0.114903.zip` 并解压。
3. 若此前安装过旧版 `FenderScaleAssistant`，请先删除 `%APPDATA%\Fender\Studio Pro 8\Extensions\fenderscaleassistant.scaleassistant`（**你的旧配置 `FenderScaleAssistant.state` 会在首次启动时自动迁移**）。
4. 将解压后的 `studioonemodframework.core` 目录复制到：
   ```text
   %APPDATA%\Fender\Studio Pro 8\Extensions\studioonemodframework.core\
   ```
5. 重新启动 Studio Pro 8 即可生效。

### 方式二：从源码编译并安装

需要 Windows x64、Python 3 与 Visual Studio C++ x64 工具链：

```powershell
# 1. 编译原生 DLL、合成全部启用 Mod 的 JS / Skin 并生成 Release ZIP
python .\build.py --release-zip v1.2.0

# 也可仅选择部分 Mod 打包，例如：
# python .\build.py --mods scale-assistant light-piano-roll

# 2. 退出 Studio Pro 8 后安装（推荐 -NoLog 开启零日志 I/O 高性能模式；自动清理旧版冲突扩展）
.\scripts\install.ps1 -NoLog

# 3. 卸载（加 -PurgeState 可同时清理状态与诊断文件）
.\scripts\uninstall.ps1
```

> **排错诊断**：启用日志后（或设置环境变量 `SOMF_ENABLE_LOG=1`），框架会在 `%APPDATA%\Fender\Studio Pro 8\` 输出 `StudioOneModFramework.log` 与结构化的 `StudioOneModFramework.health.json`（含每个 Mod 的激活状态、Hook 数量与 ABI 校验通过率）。

---

## Remotion B站宣传片制作

`showcase/` 目录内置了完整的 Remotion 宣传片与封面生成工程（1920×1080 @ 60fps），详见 [showcase/README.md](showcase/README.md)：

```powershell
cd showcase
npm install
npm run studio        # 启动交互式预览
npm run render:cover  # 导出 B站 16:9 高清封面 PNG
npm run render:promo  # 渲染 60 秒 1080P60 宣传成片 MP4
```

---

## 延伸阅读

- [Mod 开发指南（新增独立 Mod 只需 1 个目录）](docs/MOD_DEVELOPMENT.md)
- [开发规范与踩坑记录（维护手册）](research/dev-guide.md)
- [可行性分析与二进制逆向笔记](research/feasibility.md)
