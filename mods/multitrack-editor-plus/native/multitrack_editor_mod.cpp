#include "somf/mod_api.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace somf::mods::multitrack_editor {

namespace {

// 与 scale-assistant 共享同一目标函数，通过 HookPolicy::Chainable 无冲突链式共存
constexpr BytePattern kPatComputeNoteColors = {
    "multitrack.computeNoteColors", 0x10F1010,
    "48 8B C4 55 53 56 57 41 55 41 56 41 57 48 8D 68 A9 48 81 EC F0 00 00 00 "
    "0F 29 70 B8 48 8B F1 0F 29 78 A8 48 8D 0D ?? ?? ?? ?? "
    "44 0F 29 48 88 4D 8B F9 44 0F 29 98 68 FF FF FF 4D 8B F0"
};

// ABI 契约探针：验证 computeNoteColors 内对背景/非活动轨标志位 (flags & 0x0C) 的原生淡化分支
constexpr AbiOffsetProbe kProbeBgNoteAlphaBranch = {
    "computeNoteColors.bgNoteFlags(flags&0x0C)",
    "41 F6 C7 0C 0F 84 ?? ?? ?? ?? 41 0F B6 03 F3 0F 10 0D",
    0xB00, 0, 0, false, 0, true, 0, 0
};

// ABI 契约探针：验证 computeNoteColors 内对背景/静音遮罩位 (flags & 0x10) 的 region.mutedOverlay 混合分支
constexpr AbiOffsetProbe kProbeBgMutedOverlayBranch = {
    "computeNoteColors.bgMutedOverlay(flags&0x10)",
    "41 F6 C7 10 74 ?? F3 0F 10 35 ?? ?? ?? ?? 49 8B CE 8B 56 5C",
    0xC00, 0, 0, false, 0, true, 0, 0
};

// ABI 契约探针：验证 NoteEvent::flags (+0x48) 静音位 0x1000
constexpr AbiOffsetProbe kProbeNoteMutedFlags = {
    "computeNoteColors.noteEvent.muted(+0x48)",
    "F7 43 ?? 00 10 00 00",
    0xA80, 2, 1, false, 0x48, true, 0, 0
};

constexpr size_t kNoteEventFlagsOffset = 0x48;
constexpr uint32_t kNoteFlagMuted = 0x1000u;

// flags (5th param of computeNoteColors):
// 0x01 = selected
// 0x04 = non-active part in editRegionList (host dims fill to 60%, border to 40%)
// 0x08 = backgroundRegionList track (eye ON, pencil OFF; host passes baseFlags = 0x18 = 0x10 | 0x08)
// 0x10 = region.mutedOverlay (#31373DCC 80% opaque dark gray overlay in host computeNoteColors)
constexpr uint32_t kDrawFlagSelected = 0x01u;
constexpr uint32_t kDrawFlagBackgroundTrack = 0x08u;
constexpr uint32_t kDrawFlagBackgroundMask = 0x0Cu;
constexpr uint32_t kDrawFlagMutedOverlay = 0x10u;

constexpr int kOpacityPercentTable[7] = { 60, 15, 30, 45, 65, 85, 100 };

// 热路径零堆分配多虚表继承缓存：同时覆盖 MusicEventTheme / DrumEventTheme / VelocityEventTheme
class InheritsVtableCache {
public:
    static constexpr size_t kSlots = 4;

    void Reset() noexcept {
        for (auto& s : positives_) s.store(0, std::memory_order_release);
        for (auto& s : negatives_) s.store(0, std::memory_order_release);
        nextPos_.store(0, std::memory_order_relaxed);
        nextNeg_.store(0, std::memory_order_relaxed);
    }

    bool Matches(const void* obj, const char* baseClassName) noexcept {
        if (!obj || !baseClassName) return false;
        const auto vt = *reinterpret_cast<const uintptr_t*>(obj);
        if (vt == 0) return false;

        for (size_t i = 0; i < kSlots; ++i) {
            if (vt == positives_[i].load(std::memory_order_acquire)) return true;
        }
        for (size_t i = 0; i < kSlots; ++i) {
            if (vt == negatives_[i].load(std::memory_order_acquire)) return false;
        }

        if (HostBridge::InheritsCclClass(obj, baseClassName)) {
            const uint32_t slot = nextPos_.fetch_add(1, std::memory_order_relaxed) % kSlots;
            positives_[slot].store(vt, std::memory_order_release);
            return true;
        }
        const uint32_t slot = nextNeg_.fetch_add(1, std::memory_order_relaxed) % kSlots;
        negatives_[slot].store(vt, std::memory_order_release);
        return false;
    }

private:
    std::atomic<uintptr_t> positives_[kSlots] = {};
    std::atomic<uintptr_t> negatives_[kSlots] = {};
    std::atomic<uint32_t> nextPos_{0};
    std::atomic<uint32_t> nextNeg_{0};
};

struct NoteColorResult {
    uint32_t velocityFillColor = 0;
    uint32_t bodyFillColor = 0;
    uint32_t borderColor = 0;
    uint32_t padding0C = 0;
    uint8_t* noteEventPtr = nullptr;
    uint8_t hideVelocityBar = 0;
};

struct MultiTrackState {
    bool enabled = true;
    int opacityPreset = 0; // 0 = 宿主默认(60%), 1..6 = 自定义 15%..100%
    int colorMode = 0;     // 0 = 保持轨色, 1 = 柔和降饱和, 2 = 鬼影淡灰
    bool hideBgVel = false;
};

using ComputeNoteColorsFn = bool (*)(void*, NoteColorResult*, const void*, const void*, uint32_t);

HookHandle g_computeNoteColorsHook;
InheritsVtableCache g_musicEventThemeCache;
InheritsVtableCache g_velocityEventThemeCache;
std::atomic<uint32_t> g_packedState{0};
std::atomic<bool> g_hasMutedOverlayBranch{false};

uint32_t PackState(const MultiTrackState& s) noexcept {
    uint32_t v = 0;
    if (s.enabled) v |= 1u;
    if (s.hideBgVel) v |= (1u << 1);
    v |= (static_cast<uint32_t>(std::clamp(s.opacityPreset, 0, 6)) & 0x7u) << 2;
    v |= (static_cast<uint32_t>(std::clamp(s.colorMode, 0, 2)) & 0x3u) << 5;
    return v;
}

MultiTrackState LoadState() noexcept {
    const uint32_t v = g_packedState.load(std::memory_order_acquire);
    MultiTrackState s{};
    s.enabled = (v & 1u) != 0;
    s.hideBgVel = (v & (1u << 1)) != 0;
    s.opacityPreset = static_cast<int>((v >> 2) & 0x7u);
    s.colorMode = static_cast<int>((v >> 5) & 0x3u);
    return s;
}

inline uint32_t ReplaceAlpha(uint32_t abgr, uint8_t targetAlpha) noexcept {
    if (((abgr >> 24) & 0xFFu) == 0) return abgr;
    return (abgr & 0x00FFFFFFu) | (static_cast<uint32_t>(targetAlpha) << 24);
}

inline uint32_t AdjustSaturation(uint32_t abgr, int mode, bool isBorder) noexcept {
    if (mode <= 0) return abgr;
    // CCL 颜色内存布局为 ABGR（低字节 R, G, B，高字节 A）
    const int r = static_cast<int>(abgr & 0xFFu);
    const int g = static_cast<int>((abgr >> 8) & 0xFFu);
    const int b = static_cast<int>((abgr >> 16) & 0xFFu);
    const int luma = (r * 30 + g * 59 + b * 11) / 100;

    int nr, ng, nb;
    if (mode == 1) {
        // 柔和降饱和（60% 趋向中性灰，保留清晰轨色倾向）
        nr = (r * 40 + luma * 60) / 100;
        ng = (g * 40 + luma * 60) / 100;
        nb = (b * 40 + luma * 60) / 100;
    } else {
        // 鬼影淡灰（纯中性灰，边框按明暗反向微调以兼顾深/浅色钢琴卷帘）
        int gray = std::clamp(luma, 104, 178);
        if (isBorder) {
            gray = (luma < 128)
                ? std::clamp(luma + 22, 112, 196)
                : std::clamp(luma - 22, 88, 172);
        }
        nr = gray;
        ng = gray;
        nb = gray;
    }
    return (abgr & 0xFF000000u) |
           static_cast<uint32_t>(nr & 0xFF) |
           (static_cast<uint32_t>(ng & 0xFF) << 8) |
           (static_cast<uint32_t>(nb & 0xFF) << 16);
}

bool DetourComputeNoteColors(
    void* musicEventRenderer,
    NoteColorResult* out,
    const void* noteDrawInfo,
    const void* palette,
    uint32_t flags) {
    ScopedHookCall guard(g_computeNoteColorsHook);
    auto origFn = g_computeNoteColorsHook.Next<ComputeNoteColorsFn>();
    if (!origFn) return false;

    const bool canTransform = guard.ShouldRun() &&
                              musicEventRenderer &&
                              out &&
                              ((flags & kDrawFlagBackgroundMask) != 0) &&
                              ((flags & kDrawFlagSelected) == 0);

    MultiTrackState st{};
    bool active = false;
    if (canTransform) {
        st = LoadState();
        active = st.enabled &&
                 (st.opacityPreset > 0 || st.colorMode > 0 || st.hideBgVel) &&
                 g_musicEventThemeCache.Matches(musicEventRenderer, "MusicEventThemeBase");
    }

    // 底部力度泳道（VelocityEventTheme::drawEvent）在 computeNoteColors 返回 false 时会直接安全跳过绘制。
    // 开启「隐藏背景力度条」时仅隐藏只读背景轨（flags & 0x08）的力度柱，保留可编辑轨（0x04）与选中音符以贴合原生交互。
    if (active &&
        st.hideBgVel &&
        ((flags & kDrawFlagBackgroundTrack) != 0) &&
        g_velocityEventThemeCache.Matches(musicEventRenderer, "VelocityEventTheme")) {
        return false;
    }

    // 宿主绘制 backgroundRegionList（可见但不可编辑的背景参考轨）时固定传入 baseFlags = 0x18 (0x10 | 0x08)，
    // 使 computeNoteColors 叠加 80% 不透明深灰 region.mutedOverlay (#31373DCC)，把原 alpha 抬高至 ~235 并压暗轨色。
    // 当用户显式配置背景透明度或着色模式时，仅对背景轨标志 (0x08) 剥离 0x10 泥灰叠加，以在干净轨色上精确生效。
    const bool wantVisualRecolor = active && (st.opacityPreset > 0 || st.colorMode > 0);
    const bool stripBgOverlay =
        wantVisualRecolor &&
        g_hasMutedOverlayBranch.load(std::memory_order_relaxed) &&
        ((flags & kDrawFlagBackgroundTrack) != 0) &&
        ((flags & kDrawFlagMutedOverlay) != 0);
    const uint32_t callFlags = stripBgOverlay ? (flags & ~kDrawFlagMutedOverlay) : flags;

    const bool ok = origFn(musicEventRenderer, out, noteDrawInfo, palette, callFlags);
    if (!ok || !active || !out->noteEventPtr) {
        return ok;
    }

    // 1. 精确映射背景音符透明度至 15%..100%（不依赖易被 overlay 抬高的旧 alpha）
    if (st.opacityPreset > 0 && st.opacityPreset < 7) {
        uint32_t noteFlags = 0;
        std::memcpy(&noteFlags, out->noteEventPtr + kNoteEventFlagsOffset, sizeof(noteFlags));
        const bool isMuted = (noteFlags & kNoteFlagMuted) != 0;

        const float targetPct = static_cast<float>(kOpacityPercentTable[st.opacityPreset]);
        float fillAlphaF = 255.0f * (targetPct / 100.0f);
        if (isMuted) {
            fillAlphaF *= 0.55f;
        }
        const uint8_t targetFillAlpha = static_cast<uint8_t>(
            std::clamp(static_cast<int>(std::lround(fillAlphaF)), isMuted ? 12 : 16, 255));

        const float borderRatio = (targetPct >= 95.0f) ? 1.0f : 0.78f;
        const uint8_t targetBorderAlpha = static_cast<uint8_t>(
            std::clamp(static_cast<int>(std::lround(fillAlphaF * borderRatio)), isMuted ? 14 : 20, 255));

        out->bodyFillColor = ReplaceAlpha(out->bodyFillColor, targetFillAlpha);
        out->velocityFillColor = ReplaceAlpha(out->velocityFillColor, targetFillAlpha);
        out->borderColor = ReplaceAlpha(out->borderColor, targetBorderAlpha);
    }

    // 2. 调整背景音符饱和度 / 鬼影淡灰
    if (st.colorMode > 0) {
        out->bodyFillColor = AdjustSaturation(out->bodyFillColor, st.colorMode, false);
        out->velocityFillColor = AdjustSaturation(out->velocityFillColor, st.colorMode, false);
        out->borderColor = AdjustSaturation(out->borderColor, st.colorMode, true);
    }

    // 3. 可选隐藏背景音符内部力度条，降低多轨视觉杂讯
    if (st.hideBgVel) {
        out->hideVelocityBar = 1;
    }

    return ok;
}

class MultiTrackEditorMod final : public IMod {
public:
    const char* Id() const noexcept override { return "multitrack-editor-plus"; }
    const char* DisplayName() const noexcept override { return "Multi-track Editor Plus"; }
    int Priority() const noexcept override { return 60; }

    ModActivationResult Activate(const ModContext& ctx) override {
        ModActivationResult res{};
        res.abiChecksTotal = 3;
        g_hasMutedOverlayBranch.store(false, std::memory_order_release);

        if (!ctx.hostPe || !ctx.hostPe->base) {
            res.status = ModHealthStatus::Skipped;
            res.detail = "host PE unavailable";
            return res;
        }

        uint8_t* fnAddr = SignatureResolver::ResolvePattern(*ctx.hostPe, kPatComputeNoteColors);
        if (!fnAddr) {
            res.status = ModHealthStatus::Degraded;
            res.detail = "computeNoteColors signature not found";
            return res;
        }

        const auto pBg = SignatureResolver::VerifyAbiProbe(*ctx.hostPe, fnAddr, kProbeBgNoteAlphaBranch);
        if (!pBg.ok) {
            res.status = ModHealthStatus::Degraded;
            res.detail = pBg.reason;
            return res;
        }
        ++res.abiChecksPassed;

        const auto pMuted = SignatureResolver::VerifyAbiProbe(*ctx.hostPe, fnAddr, kProbeNoteMutedFlags);
        if (!pMuted.ok) {
            res.status = ModHealthStatus::Degraded;
            res.detail = pMuted.reason;
            return res;
        }
        ++res.abiChecksPassed;

        const auto pOverlay = SignatureResolver::VerifyAbiProbe(*ctx.hostPe, fnAddr, kProbeBgMutedOverlayBranch);
        if (pOverlay.ok) {
            g_hasMutedOverlayBranch.store(true, std::memory_order_release);
            ++res.abiChecksPassed;
        }

        if (!HookRegistry::RegisterHook(
                Id(),
                "computeNoteColors.multitrack",
                fnAddr,
                reinterpret_cast<void*>(&DetourComputeNoteColors),
                g_computeNoteColorsHook,
                HookPolicy::Chainable)) {
            res.status = ModHealthStatus::Failed;
            res.detail = "HookRegistry::RegisterHook failed";
            return res;
        }

        res.installedHooks = 1;
        res.status = ModHealthStatus::Active;
        res.detail = pOverlay.ok
            ? "Chainable Multi-track background note renderer ready (clean bg overlay)"
            : "Chainable Multi-track background note renderer ready";
        return res;
    }

    void OnStateChanged(const StateSnapshot& state) override {
        const bool modOn = IsEnabledInState(state);
        MultiTrackState s{};
        s.enabled = modOn;
        s.opacityPreset = state.GetInt("mt_bg_opacity", 0, 6, 0);
        s.colorMode = state.GetInt("mt_bg_color_mode", 0, 2, 0);
        s.hideBgVel = state.GetBool("mt_hide_bg_vel", false);
        g_packedState.store(PackState(s), std::memory_order_release);

        // 零开销原则：仅当 Mod 启用且实际开启了任意视觉改写时激活 Hook
        const bool needHook = modOn && (s.opacityPreset > 0 || s.colorMode > 0 || s.hideBgVel);
        HookRegistry::SetModHooksEnabled(Id(), needHook);
    }

    void OnPostDisable(bool isProcessTerminating) override {
        (void)isProcessTerminating;
        g_musicEventThemeCache.Reset();
        g_velocityEventThemeCache.Reset();
        g_hasMutedOverlayBranch.store(false, std::memory_order_release);
    }
};

} // namespace

} // namespace somf::mods::multitrack_editor

SOMF_REGISTER_MOD(somf::mods::multitrack_editor::MultiTrackEditorMod)
