# Mod 开发指南（Studio One Mod Framework）

在 **Studio One Mod Framework** 中，添加一个全新功能不需要修改 `dllmain.cpp`、`HookRegistry`、`StateStore`、`runtime.js` 或 `build.py`。只需在 `mods/<your-mod-id>/` 下创建独立目录即可。

## 1. 标准 Mod 目录结构

```text
mods/my-workflow-mod/
├─ mod.json                    # 必需：Mod 元数据、源码路径、Skin 插槽与命令声明
├─ native/
│  └─ my_workflow_mod.cpp      # 可选：C++20 Native Mod（实现 somf::IMod）
├─ js/
│  └─ my_workflow_mod.js       # 可选：JS 参数、状态持久化、事件与命令
└─ skin/
   ├─ editing_options.en.xml   # 可选：注入宿主共享面板的英文片段
   ├─ editing_options.zh.xml   # 可选：注入宿主共享面板的中文片段
   └─ custom_fragment.xml      # 可选：私有 Shapes / Styles / Forms 片段
```

## 2. 编写 `mod.json`

```json
{
  "id": "my-workflow-mod",
  "name": "My Workflow Mod",
  "localizedNameZh": "我的效率增强",
  "version": "1.0.0",
  "priority": 60,
  "enabled": true,
  "native": {
    "sources": ["native/my_workflow_mod.cpp"]
  },
  "js": {
    "scripts": ["js/my_workflow_mod.js"]
  },
  "skin": {
    "slots": [
      {
        "slot": "editing_options",
        "priority": 60,
        "en": "skin/editing_options.en.xml",
        "zh": "skin/editing_options.zh.xml"
      }
    ]
  },
  "commands": [
    {
      "classID": "{11111111-2222-4333-8444-555555555555}",
      "name": "My Mod: Toggle Feature",
      "localizedNameZh": "我的效率增强：切换开关",
      "functionName": "createMyModToggleTask",
      "commandKey": "my-workflow-mod:toggle",
      "menuGroup": "MusicGlobal",
      "menuPriority": 50,
      "icon": "SomfIconFrameworkMaster",
      "commandCategory": "Musical Functions"
    }
  ]
}
```

### 已内置的宿主共享 Skin 插槽（`skin.slots`）

| 插槽名 (`slot`) | 对应宿主原生面板 | 用途 |
| --- | --- | --- |
| `music_scale_panel` | `Engine/MusicScalePanelContent` | 顶部音阶控制条 |
| `music_editor_inspector.scale` | `Engine/MusicEditorInspectorContent` | Note Editor 左侧检查器（音阶区） |
| `music_editor_inspector.bottom` | `Engine/MusicEditorInspectorContent` | Note Editor 左侧检查器（底部追加区，慎用，仅放极简静默属性） |
| `color_scheme_score` | `CCL/ColorSchemeOption.Score` | 选项 → 常规 → 外观 |
| `editing_options` | `EditingOptionsContent` | 选项 → 高级 → 编辑（框架统一分组内） |

> 若需独占替换整个宿主面板，可声明 `skin.exclusiveOverlays`；当两个 Mod 同时独占同一目标或符号撞名时，`tools/skin_composer.py` 会在构建期立即报错拦截。

## 3. 编写 Native C++ Mod（安全范式）

```cpp
#include "somf/mod_api.h"
#include <atomic>

namespace somf::mods::my_workflow {
namespace {

constexpr BytePattern kPatTarget = { "myMod.target", 0x123456, "48 89 5C 24 08 ..." };
constexpr AbiOffsetProbe kProbeField = {
    "target.someField(+0x40)", "48 8B 81 ?? ?? ?? ??", 0x100, 3, 4, false, 0x40, true, 0, 0
};

HookHandle g_hook;
std::atomic<bool> g_enabled{false};

using TargetFn = void (*)(void*);

void DetourTarget(void* self) {
    ScopedHookCall guard(g_hook);
    auto orig = g_hook.Next<TargetFn>();
    if (!orig) return;
    if (!guard.ShouldRun() || !g_enabled.load(std::memory_order_relaxed)) {
        orig(self);
        return;
    }
    // 你的逻辑
    orig(self);
}

class MyWorkflowMod final : public IMod {
public:
    const char* Id() const noexcept override { return "my-workflow-mod"; }
    const char* DisplayName() const noexcept override { return "My Workflow Mod"; }

    ModActivationResult Activate(const ModContext& ctx) override {
        ModActivationResult res{};
        res.abiChecksTotal = 1;
        uint8_t* addr = SignatureResolver::ResolvePattern(*ctx.hostPe, kPatTarget);
        if (!addr) { res.detail = "signature not found"; return res; }

        const auto p = SignatureResolver::VerifyAbiProbe(*ctx.hostPe, addr, kProbeField);
        if (!p.ok) { res.detail = p.reason; return res; }
        res.abiChecksPassed = 1;

        if (!HookRegistry::RegisterHook(Id(), "target", addr,
                reinterpret_cast<void*>(&DetourTarget), g_hook, HookPolicy::Chainable)) {
            res.status = ModHealthStatus::Failed;
            return res;
        }
        res.status = ModHealthStatus::Active;
        res.installedHooks = 1;
        return res;
    }

    void OnStateChanged(const StateSnapshot& state) override {
        g_enabled.store(state.GetBool("my_mod_enabled", false), std::memory_order_release);
    }
};

} // namespace
} // namespace somf::mods::my_workflow

SOMF_REGISTER_MOD(somf::mods::my_workflow::MyWorkflowMod)
```

## 4. 构建与局部测试

```powershell
# 全量构建（自动包含你的新 Mod）
python .\build.py --dump-generated dist\_generated

# 仅单独构建你的 Mod 进行隔离验证
python .\build.py --mods my-workflow-mod
```
