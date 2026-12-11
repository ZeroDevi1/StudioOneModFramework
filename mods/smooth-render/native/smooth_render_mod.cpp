#include "somf/mod_api.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <sstream>
#include <windows.h>

namespace somf::mods::smooth_render {

namespace {

// 全部目标均位于 cclgui.dll，经实机二进制唯一性扫描验证 (count == 1)
constexpr BytePattern kPatD2DPresentOnTimer = {
    "smoothRender.d2dPresentOnTimer", 0x84D10,
    "40 56 48 83 EC 30 0F 29 74 24 20 48 8B F1 FF 15 ?? ?? ?? ?? "
    "F2 0F 10 4E 28 0F 28 F0 F2 0F 58 0D ?? ?? ?? ?? 66 0F 2F C1 76 ?? "
    "48 89 5C 24 40 48 8B 5E 10 48 89 7C 24 48 8B 7E 18"
};

constexpr BytePattern kPatGuiAddTimerTask = {
    "smoothRender.guiAddTimerTask", 0x1DDAC0,
    "48 89 5C 24 08 57 48 83 EC 20 48 8B D9 48 8B FA 48 8B 49 20 "
    "48 85 C9 75 ?? 48 8B 03 BA 0A 00 00 00 48 8B CB FF 90 E8 00 00 00"
};

constexpr BytePattern kPatGuiCreateTimer = {
    "smoothRender.guiCreateTimer", 0xD64F0,
    "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 8B FA B9 90 00 00 00 "
    "FF 15 ?? ?? ?? ?? 48 8B D8 48 89 44 24 40 33 F6 48 85 C0 74 ?? 8B D7 48 8B C8"
};

constexpr BytePattern kPatD2DOnPaint = {
    "smoothRender.d2dOnPaint", 0x85F20,
    "48 89 5C 24 20 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 F0 48 81 EC 10 01 00 00 "
    "4C 8B F1 48 8B 49 30 48 81 C1 00 02 00 00 48 8B 01 FF 50 28 "
    "4C 8B F8 32 DB 33 F6 49 39 B6 90 00 00 00 0F 85"
};

constexpr BytePattern kPatD2DPresent = {
    "smoothRender.d2dPresent", 0x857F0,
    "48 8B C4 48 89 58 10 48 89 70 18 48 89 78 20 55 41 54 41 55 41 56 41 57 "
    "48 8D 68 A1 48 81 EC 00 01 00 00 0F 29 70 C8 48 8B F9 "
    "C6 81 88 00 00 00 00 48 8B 41 40 80 78 41 00"
};

constexpr BytePattern kPatPumpAndSleep10ms = {
    "smoothRender.pumpAndSleep10ms", 0xD5160,
    "48 89 5C 24 08 57 48 83 EC 60 48 8B F9 84 D2 74 ?? 8B 59 34 "
    "FF 15 ?? ?? ?? ?? 2B C3 83 F8 0A 73 ?? B9 0A 00 00 00 2B C8 "
    "FF 15 ?? ?? ?? ?? FF 15 ?? ?? ?? ?? 41 B9 0F 00 00 00"
};

// ABI 偏移契约探针（覆盖全部动态解析偏移与函数地址，失配安全降级）
constexpr AbiOffsetProbe kProbeProfileTimeIat = {
    "d2dOnTimer.profileTimeIat+lastPresent(+0x28)",
    "FF 15 ?? ?? ?? ?? F2 0F 10 4E 28",
    0x40, 2, 4, true, 0, false, -0x20000000LL, 0x20000000LL
};

constexpr AbiOffsetProbe kProbePendingAndPresentCall = {
    "d2dOnTimer.pending(+0x88)+presentCall",
    "80 B9 88 00 00 00 00 74 ?? E8 ?? ?? ?? ??",
    0x70, 10, 4, true, 0, false, -0x10000000LL, 0x10000000LL
};

constexpr AbiOffsetProbe kProbeSharedTimerField = {
    "igui.sharedTimer(+0x20)+10ms",
    "48 8B 49 ?? 48 85 C9 75 ?? 48 8B 03 BA 0A 00 00 00",
    0x30, 3, 1, false, 0x20, false, 0x08, 0x80
};

constexpr AbiOffsetProbe kProbeTimerProcLea = {
    "timerCreate.timerProc(lea)",
    "4C 8D 0D ?? ?? ?? ?? 44 8B C7 33 D2 33 C9 FF 15",
    0xA0, 3, 4, true, 0, false, -0x10000000LL, 0x10000000LL
};

constexpr AbiOffsetProbe kProbeTimerIdStore = {
    "timerCreate.timerId(+0x70)->iface(+0x30)",
    "48 89 43 ?? EB 03 48 8B DE 48 8D 43 30",
    0xB0, 3, 1, false, 0x70, false, 0x38, 0xB0
};

constexpr AbiOffsetProbe kProbeOnPaintSwapChain = {
    "d2dOnPaint.swapChain(+0x90)",
    "49 39 B6 ?? ?? ?? ?? 0F 85",
    0x80, 3, 4, false, 0x90, true, 0, 0
};

constexpr AbiOffsetProbe kProbeOnPaintEngine = {
    "d2dOnPaint.d2dEngine(+0x40)",
    "49 8B 7E ?? 0F B6 47 ??",
    0x80, 3, 1, false, 0x40, true, 0, 0
};

constexpr AbiOffsetProbe kProbePresentPending = {
    "d2dPresent.pending(+0x88)",
    "C6 81 ?? ?? ?? ?? 00 48 8B 41 ?? 80 78 ?? 00",
    0x40, 2, 4, false, 0x88, true, 0, 0
};

constexpr AbiOffsetProbe kProbePumpSleepCmp10 = {
    "pump.sleep10ms",
    "83 F8 0A 73 ?? B9 0A 00 00 00 2B C8",
    0x40, 0, 0, false, 0, true, 0, 0
};

constexpr uint32_t kNativeTimerIntervalMs = 10;
constexpr size_t kSchedulerRtArrayOffset = 0x10;
constexpr size_t kSchedulerRtCountOffset = 0x18;
constexpr size_t kSchedulerLastPresentOffset = 0x28;
constexpr size_t kTimerIfaceOffset = 0x30;
constexpr size_t kRtEngineOffset = 0x40;
constexpr size_t kRtPendingPresentOffset = 0x88;
constexpr size_t kRtSwapChainOffset = 0x90;
constexpr size_t kEngineFlipModelOffset = 0x41;
constexpr size_t kMaxFlipTargets = 64;

using D2DOnTimerFn = void (*)(void*);
using D2DPresentFn = void (*)(void*);
using D2DOnPaintFn = void (*)(void*);
using GuiCreateTimerFn = void* (*)(void*, uint32_t);
using PumpAndSleepFn = bool (*)(void*, bool);
using ProfileTimeFn = double (*)();
using GetGuiFn = void* (*)();
using TimePeriodFn = UINT (WINAPI*)(UINT);

HookHandle g_d2dOnTimerHook;
HookHandle g_guiCreateTimerHook;
HookHandle g_d2dOnPaintHook;
HookHandle g_d2dPresentHook;
HookHandle g_pumpSleepHook;

ProfileTimeFn* g_profileTimeIatSlot = nullptr;
D2DPresentFn g_rawD2DPresentFn = nullptr;
GetGuiFn g_getGuiFn = nullptr;
TIMERPROC g_cclTimerProcFn = nullptr;
TimePeriodFn g_timeBeginPeriodFn = nullptr;
TimePeriodFn g_timeEndPeriodFn = nullptr;

std::atomic<int> g_fpsMode{0};
std::atomic<bool> g_dragBoost{false};
std::atomic<bool> g_flipModelRequested{false};
std::atomic<bool> g_highResClockActive{false};
std::atomic<bool> g_timerPatchReady{false};
std::atomic<size_t> g_iguiSharedTimerOff{0x20};
std::atomic<size_t> g_timerIdFromIfaceOff{0x40};
std::atomic<uint32_t> g_desiredTimerMs{kNativeTimerIntervalMs};
std::atomic<uint32_t> g_appliedTimerMs{kNativeTimerIntervalMs};
std::atomic<uint32_t> g_restoreGen{0};
std::atomic<bool> g_restoreDetachScheduled{false};

// Flip Model 隔离状态：确保绝不向旧 DISCARD SwapChain 误走 Present1 触发 DXGI_ERROR_INVALID_CALL
std::atomic<int> g_nativeFlipFlag{-1}; // -1=未探测, 0=宿主原生关闭, 1=宿主原生开启(如 Studio Pro.settings)
std::atomic<void*> g_flipTargets[kMaxFlipTargets] = {};
std::atomic<int> g_flipLogBudget{4};

void ResolveWinmmTimePeriod() noexcept {
    if (g_timeBeginPeriodFn && g_timeEndPeriodFn) return;
    HMODULE winmm = GetModuleHandleW(L"winmm.dll");
    if (!winmm) {
        winmm = LoadLibraryW(L"winmm.dll");
    }
    if (winmm) {
        g_timeBeginPeriodFn = reinterpret_cast<TimePeriodFn>(GetProcAddress(winmm, "timeBeginPeriod"));
        g_timeEndPeriodFn = reinterpret_cast<TimePeriodFn>(GetProcAddress(winmm, "timeEndPeriod"));
    }
}

void SetHighResClock(bool enable) noexcept {
    ResolveWinmmTimePeriod();
    if (!g_timeBeginPeriodFn || !g_timeEndPeriodFn) return;
    if (enable) {
        if (!g_highResClockActive.exchange(true, std::memory_order_acq_rel)) {
            if (g_timeBeginPeriodFn(1) != 0) {
                g_highResClockActive.store(false, std::memory_order_release);
            }
        }
    } else {
        if (g_highResClockActive.exchange(false, std::memory_order_acq_rel)) {
            g_timeEndPeriodFn(1);
        }
    }
}

uint32_t TargetTimerIntervalMsForMode(int mode) noexcept {
    switch (mode) {
        case 1: return 4; // 真 60Hz 对齐（消除 10ms/16.67ms 混叠，不再跌到 50/32 FPS）
        case 2: return 4; // 120Hz 高刷平滑
        case 3: return 3; // 144Hz+ 超高刷
        case 4: return 2; // 无上限即时刷新
        default: return kNativeTimerIntervalMs;
    }
}

double TargetPresentIntervalSecForMode(int mode) noexcept {
    switch (mode) {
        case 1: return 0.0155; // ~60-64 FPS（留 1.1ms 余量消除与 4ms 定时器的相位混叠）
        case 2: return 0.0078; // ~120 FPS
        case 3: return 0.0062; // ~144-160 FPS
        case 4: return 0.0;    // 无节流，每帧脏即呈现
        default: return 1.0 / 60.0;
    }
}

bool RegisterFlipTarget(void* rt) noexcept {
    if (!rt) return false;
    for (size_t i = 0; i < kMaxFlipTargets; ++i) {
        void* cur = g_flipTargets[i].load(std::memory_order_acquire);
        if (cur == rt) return true;
        if (cur == nullptr) {
            void* expected = nullptr;
            if (g_flipTargets[i].compare_exchange_strong(
                    expected, rt, std::memory_order_release, std::memory_order_acquire) ||
                expected == rt) {
                return true;
            }
        }
    }
    return false;
}

bool IsRegisteredFlipTarget(void* rt) noexcept {
    if (!rt) return false;
    for (size_t i = 0; i < kMaxFlipTargets; ++i) {
        void* cur = g_flipTargets[i].load(std::memory_order_acquire);
        if (cur == nullptr) return false;
        if (cur == rt) return true;
    }
    return false;
}

// 仅在主 UI 线程调用：原地热更新宿主全局共享 Win32 SetTimer 周期（不改 Timer ID，关闭时恢复 10ms）
void SyncSharedTimerOnUiThread() noexcept {
    if (!g_timerPatchReady.load(std::memory_order_acquire) || !g_getGuiFn || !g_cclTimerProcFn) {
        return;
    }
    const uint32_t desired = g_desiredTimerMs.load(std::memory_order_acquire);
    const uint32_t applied = g_appliedTimerMs.load(std::memory_order_acquire);
    if (desired == applied) {
        return;
    }

    void* igui = g_getGuiFn();
    if (!igui) return;
    void* sharedTimerIface = *reinterpret_cast<void**>(
        static_cast<uint8_t*>(igui) + g_iguiSharedTimerOff.load(std::memory_order_acquire));
    if (!sharedTimerIface) return;

    UINT_PTR timerId = 0;
    std::memcpy(
        &timerId,
        static_cast<const uint8_t*>(sharedTimerIface) + g_timerIdFromIfaceOff.load(std::memory_order_acquire),
        sizeof(timerId));
    if (timerId == 0) return;

    if (SetTimer(nullptr, timerId, desired, g_cclTimerProcFn) != 0) {
        g_appliedTimerMs.store(desired, std::memory_order_release);
    }
}

void UiFinalizeTimerRestoreTask(void* userData) {
    const uint32_t expectedGen = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(userData));
    g_restoreDetachScheduled.store(false, std::memory_order_release);
    if (g_fpsMode.load(std::memory_order_acquire) == 0 &&
        g_restoreGen.load(std::memory_order_acquire) == expectedGen) {
        SyncSharedTimerOnUiThread();
        if (g_appliedTimerMs.load(std::memory_order_acquire) == kNativeTimerIntervalMs) {
            HookRegistry::SetHookEnabled(g_d2dOnTimerHook, false);
        }
    }
}

void CallD2DPresent(void* rt) noexcept {
    if (!rt) return;
    D2DPresentFn fn = g_d2dPresentHook.IsEnabled()
        ? g_d2dPresentHook.Next<D2DPresentFn>()
        : g_rawD2DPresentFn;
    if (fn) {
        fn(rt);
    }
}

void DetourD2DPresentOnTimer(void* scheduler) {
    ScopedHookCall guard(g_d2dOnTimerHook);
    auto origFn = g_d2dOnTimerHook.Next<D2DOnTimerFn>();
    if (!origFn) return;

    // 在主 UI 线程原地同步全局共享 SetTimer 周期（含关闭时的 10ms 还原）
    SyncSharedTimerOnUiThread();

    const int mode = g_fpsMode.load(std::memory_order_relaxed);
    if (!guard.ShouldRun() || mode <= 0 || !scheduler || !g_profileTimeIatSlot || !*g_profileTimeIatSlot) {
        origFn(scheduler);
        if (mode == 0 && g_appliedTimerMs.load(std::memory_order_acquire) == kNativeTimerIntervalMs &&
            !g_restoreDetachScheduled.exchange(true, std::memory_order_acq_rel)) {
            const uint32_t gen = g_restoreGen.load(std::memory_order_acquire);
            if (HostBridge::EnsureUiDispatcherOnCurrentThread()) {
                if (!HostBridge::PostUiTask(
                        &UiFinalizeTimerRestoreTask,
                        reinterpret_cast<void*>(static_cast<uintptr_t>(gen)),
                        80)) {
                    g_restoreDetachScheduled.store(false, std::memory_order_release);
                }
            } else {
                g_restoreDetachScheduled.store(false, std::memory_order_release);
            }
        }
        return;
    }

    auto* base = static_cast<uint8_t*>(scheduler);
    const double now = (*g_profileTimeIatSlot)();
    double lastPresent = 0.0;
    std::memcpy(&lastPresent, base + kSchedulerLastPresentOffset, sizeof(lastPresent));

    double intervalSec = TargetPresentIntervalSecForMode(mode);
    // 拖拽/缩放防卡顿：鼠标左键按住拖动分割条或视口期间不跳过任何待提交帧
    if (intervalSec > 0.0 && g_dragBoost.load(std::memory_order_relaxed) &&
        (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) {
        intervalSec = 0.0;
    }

    if (intervalSec > 0.0 && now <= lastPresent + intervalSec) {
        return;
    }

    void** rtArray = *reinterpret_cast<void***>(base + kSchedulerRtArrayOffset);
    uint32_t rtCount = 0;
    std::memcpy(&rtCount, base + kSchedulerRtCountOffset, sizeof(rtCount));
    if (rtArray && rtCount > 0 && rtCount <= 256) {
        for (uint32_t i = 0; i < rtCount; ++i) {
            void* rt = rtArray[i];
            if (!rt) continue;
            if (*(static_cast<const uint8_t*>(rt) + kRtPendingPresentOffset) != 0) {
                CallD2DPresent(rt);
            }
        }
    }

    std::memcpy(base + kSchedulerLastPresentOffset, &now, sizeof(now));
}

void* DetourGuiCreateTimer(void* igui, uint32_t intervalMs) {
    ScopedHookCall guard(g_guiCreateTimerHook);
    auto origFn = g_guiCreateTimerHook.Next<GuiCreateTimerFn>();
    if (!origFn) return nullptr;

    uint32_t effectiveMs = intervalMs;
    const int mode = g_fpsMode.load(std::memory_order_relaxed);
    if (guard.ShouldRun() && mode > 0 && intervalMs == kNativeTimerIntervalMs) {
        effectiveMs = TargetTimerIntervalMsForMode(mode);
        g_appliedTimerMs.store(effectiveMs, std::memory_order_release);
    }
    return origFn(igui, effectiveMs);
}

bool DetourPumpAndSleep10ms(void* app, bool throttleSleep) {
    ScopedHookCall guard(g_pumpSleepHook);
    auto origFn = g_pumpSleepHook.Next<PumpAndSleepFn>();
    if (!origFn) return false;

    if (guard.ShouldRun() && throttleSleep &&
        g_dragBoost.load(std::memory_order_relaxed) &&
        g_fpsMode.load(std::memory_order_relaxed) > 0) {
        return origFn(app, false);
    }
    return origFn(app, throttleSleep);
}

void DetourD2DOnPaint(void* renderTarget) {
    ScopedHookCall guard(g_d2dOnPaintHook);
    auto origFn = g_d2dOnPaintHook.Next<D2DOnPaintFn>();
    if (!origFn) return;
    if (!guard.ShouldRun() || !renderTarget) {
        origFn(renderTarget);
        return;
    }

    auto* rtBase = static_cast<uint8_t*>(renderTarget);
    auto* d2dEngine = *reinterpret_cast<uint8_t**>(rtBase + kRtEngineOffset);
    if (!d2dEngine) {
        origFn(renderTarget);
        return;
    }

    // 首次见到 Direct2DEngine 时记录宿主原生 FlipModelEnabled 态（尊重用户在 Studio Pro.settings 的显式设置）
    int expectedNative = -1;
    if (g_nativeFlipFlag.load(std::memory_order_acquire) < 0) {
        g_nativeFlipFlag.compare_exchange_strong(
            expectedNative, static_cast<int>(d2dEngine[kEngineFlipModelOffset] != 0 ? 1 : 0),
            std::memory_order_release, std::memory_order_acquire);
    }

    void* existingSwapChain = *reinterpret_cast<void**>(rtBase + kRtSwapChainOffset);
    if (existingSwapChain == nullptr && g_flipModelRequested.load(std::memory_order_acquire)) {
        const uint8_t prevFlag = d2dEngine[kEngineFlipModelOffset];
        d2dEngine[kEngineFlipModelOffset] = 1;
        origFn(renderTarget);

        void* createdSwapChain = *reinterpret_cast<void**>(rtBase + kRtSwapChainOffset);
        if (createdSwapChain != nullptr) {
            RegisterFlipTarget(renderTarget);
            if (Diagnostics::IsFileLoggingEnabled() && g_flipLogBudget.fetch_sub(1, std::memory_order_relaxed) > 0) {
                Diagnostics::LogFormat("SmoothRender: created Flip Model SwapChain for RT 0x%p.", renderTarget);
            }
        } else {
            // 驱动或特殊窗口不支持 Flip Model 时自动回退原生 DISCARD 重试，防止黑屏
            d2dEngine[kEngineFlipModelOffset] = prevFlag;
            if (Diagnostics::IsFileLoggingEnabled()) {
                Diagnostics::LogFormat("SmoothRender: Flip Model fallback to native SwapChain for RT 0x%p.", renderTarget);
            }
            origFn(renderTarget);
        }
        return;
    }

    origFn(renderTarget);
}

void DetourD2DPresent(void* renderTarget) {
    ScopedHookCall guard(g_d2dPresentHook);
    auto origFn = g_d2dPresentHook.Next<D2DPresentFn>();
    if (!origFn) return;
    if (!guard.ShouldRun() || !renderTarget || !g_flipModelRequested.load(std::memory_order_relaxed)) {
        origFn(renderTarget);
        return;
    }

    if (g_nativeFlipFlag.load(std::memory_order_acquire) == 0) {
        auto* rtBase = static_cast<uint8_t*>(renderTarget);
        auto* d2dEngine = *reinterpret_cast<uint8_t**>(rtBase + kRtEngineOffset);
        if (d2dEngine) {
            const uint8_t wantFlag = IsRegisteredFlipTarget(renderTarget) ? 1 : 0;
            const uint8_t prevFlag = d2dEngine[kEngineFlipModelOffset];
            if (prevFlag != wantFlag) {
                d2dEngine[kEngineFlipModelOffset] = wantFlag;
                origFn(renderTarget);
                d2dEngine[kEngineFlipModelOffset] = prevFlag;
                return;
            }
        }
    }

    origFn(renderTarget);
}

class SmoothRenderMod final : public IMod {
public:
    const char* Id() const noexcept override { return "smooth-render"; }
    const char* DisplayName() const noexcept override { return "Smooth Render (Experimental)"; }
    int Priority() const noexcept override { return 70; }

    ModActivationResult Activate(const ModContext& ctx) override {
        ModActivationResult res{};
        res.abiChecksTotal = 9;
        if (!ctx.cclGuiPe || !ctx.cclGuiPe->base) {
            res.status = ModHealthStatus::Skipped;
            res.detail = "cclgui.dll unavailable";
            return res;
        }

        const auto& guiPe = *ctx.cclGuiPe;

        // 1. D2DPresentScheduler::onTimer（核心帧步调去混叠）
        bool onTimerReady = false;
        uint8_t* onTimerAddr = SignatureResolver::ResolvePattern(guiPe, kPatD2DPresentOnTimer);
        if (onTimerAddr) {
            const auto pProf = SignatureResolver::VerifyAbiProbe(guiPe, onTimerAddr, kProbeProfileTimeIat);
            const auto pPres = SignatureResolver::VerifyAbiProbe(guiPe, onTimerAddr, kProbePendingAndPresentCall);
            if (pProf.ok && pProf.matchAddr) {
                const uint8_t* iatPtr = pProf.matchAddr + 6 + pProf.extractedValue;
                if (iatPtr >= guiPe.base && iatPtr + sizeof(void*) <= guiPe.base + guiPe.imageSize) {
                    g_profileTimeIatSlot = reinterpret_cast<ProfileTimeFn*>(const_cast<uint8_t*>(iatPtr));
                    ++res.abiChecksPassed;
                }
            }
            if (pPres.ok && pPres.matchAddr && guiPe.textStart) {
                const uint8_t* targetFn = pPres.matchAddr + 14 + pPres.extractedValue;
                if (targetFn >= guiPe.textStart && targetFn < guiPe.textStart + guiPe.textSize) {
                    g_rawD2DPresentFn = reinterpret_cast<D2DPresentFn>(const_cast<uint8_t*>(targetFn));
                    ++res.abiChecksPassed;
                }
            }
            if (g_profileTimeIatSlot && g_rawD2DPresentFn &&
                HookRegistry::RegisterHook(
                    Id(), "cclgui.d2dPresentOnTimer", onTimerAddr,
                    reinterpret_cast<void*>(&DetourD2DPresentOnTimer),
                    g_d2dOnTimerHook, HookPolicy::Exclusive, false)) {
                onTimerReady = true;
                ++res.installedHooks;
            }
        }

        // 2. 共享 10ms SetTimer 热调频（IGUI::addTimerTask + Timer::create + CCLGetGUI）
        bool timerBoostReady = false;
        uint8_t* addTaskAddr = SignatureResolver::ResolvePattern(guiPe, kPatGuiAddTimerTask);
        uint8_t* createTimerAddr = SignatureResolver::ResolvePattern(guiPe, kPatGuiCreateTimer);
        g_getGuiFn = reinterpret_cast<GetGuiFn>(GetProcAddress(guiPe.module, "CCLGetGUI"));
        if (addTaskAddr && createTimerAddr && g_getGuiFn) {
            const auto pShared = SignatureResolver::VerifyAbiProbe(guiPe, addTaskAddr, kProbeSharedTimerField);
            const auto pProc = SignatureResolver::VerifyAbiProbe(guiPe, createTimerAddr, kProbeTimerProcLea);
            const auto pTid = SignatureResolver::VerifyAbiProbe(guiPe, createTimerAddr, kProbeTimerIdStore);

            if (pShared.ok) ++res.abiChecksPassed;
            TIMERPROC resolvedProc = nullptr;
            if (pProc.ok && pProc.matchAddr && guiPe.textStart) {
                const uint8_t* procPtr = pProc.matchAddr + 7 + pProc.extractedValue;
                if (procPtr >= guiPe.textStart && procPtr < guiPe.textStart + guiPe.textSize) {
                    resolvedProc = reinterpret_cast<TIMERPROC>(const_cast<uint8_t*>(procPtr));
                    ++res.abiChecksPassed;
                }
            }
            if (pTid.ok) ++res.abiChecksPassed;

            if (pShared.ok && resolvedProc && pTid.ok && pTid.extractedValue >= static_cast<int64_t>(kTimerIfaceOffset)) {
                g_iguiSharedTimerOff.store(static_cast<size_t>(pShared.extractedValue), std::memory_order_release);
                g_timerIdFromIfaceOff.store(
                    static_cast<size_t>(pTid.extractedValue) - kTimerIfaceOffset, std::memory_order_release);
                g_cclTimerProcFn = resolvedProc;
                g_timerPatchReady.store(true, std::memory_order_release);
                timerBoostReady = true;
                if (HookRegistry::RegisterHook(
                        Id(), "cclgui.guiCreateTimer", createTimerAddr,
                        reinterpret_cast<void*>(&DetourGuiCreateTimer),
                        g_guiCreateTimerHook, HookPolicy::Exclusive, false)) {
                    ++res.installedHooks;
                }
            }
        }

        // 3. Direct2D Flip Model 脏矩形呈现（窗口级隔离，与 Studio Pro.settings 零冲突）
        bool flipReady = false;
        uint8_t* onPaintAddr = SignatureResolver::ResolvePattern(guiPe, kPatD2DOnPaint);
        uint8_t* presentAddr = SignatureResolver::ResolvePattern(guiPe, kPatD2DPresent);
        if (onPaintAddr && presentAddr) {
            const auto pSc = SignatureResolver::VerifyAbiProbe(guiPe, onPaintAddr, kProbeOnPaintSwapChain);
            const auto pEng = SignatureResolver::VerifyAbiProbe(guiPe, onPaintAddr, kProbeOnPaintEngine);
            const auto pPend = SignatureResolver::VerifyAbiProbe(guiPe, presentAddr, kProbePresentPending);
            if (pSc.ok) ++res.abiChecksPassed;
            if (pEng.ok) ++res.abiChecksPassed;
            if (pPend.ok) ++res.abiChecksPassed;

            if (pSc.ok && pEng.ok && pPend.ok) {
                const bool ok1 = HookRegistry::RegisterHook(
                    Id(), "cclgui.d2dOnPaint", onPaintAddr,
                    reinterpret_cast<void*>(&DetourD2DOnPaint),
                    g_d2dOnPaintHook, HookPolicy::Exclusive, false);
                const bool ok2 = ok1 && HookRegistry::RegisterHook(
                    Id(), "cclgui.d2dPresent", presentAddr,
                    reinterpret_cast<void*>(&DetourD2DPresent),
                    g_d2dPresentHook, HookPolicy::Exclusive, false);
                if (ok2) {
                    flipReady = true;
                    res.installedHooks += 2;
                }
            }
        }

        // 4. 拖拽/模态消息泵去 Sleep(10ms) 阻塞
        bool pumpReady = false;
        uint8_t* pumpAddr = SignatureResolver::ResolvePattern(guiPe, kPatPumpAndSleep10ms);
        if (pumpAddr) {
            const auto pSleep = SignatureResolver::VerifyAbiProbe(guiPe, pumpAddr, kProbePumpSleepCmp10);
            if (pSleep.ok) {
                ++res.abiChecksPassed;
                if (HookRegistry::RegisterHook(
                        Id(), "cclgui.pumpAndSleep10ms", pumpAddr,
                        reinterpret_cast<void*>(&DetourPumpAndSleep10ms),
                        g_pumpSleepHook, HookPolicy::Exclusive, false)) {
                    pumpReady = true;
                    ++res.installedHooks;
                }
            }
        }

        if (res.installedHooks == 0) {
            res.status = ModHealthStatus::Skipped;
            res.detail = "no cclgui smooth-render signatures matched";
            return res;
        }

        res.status = (onTimerReady && timerBoostReady && flipReady && pumpReady)
            ? ModHealthStatus::Active
            : ModHealthStatus::Degraded;
        std::ostringstream oss;
        oss << "onTimer=" << (onTimerReady ? 1 : 0)
            << ", timerBoost=" << (timerBoostReady ? 1 : 0)
            << ", flipModel=" << (flipReady ? 1 : 0)
            << ", dragPump=" << (pumpReady ? 1 : 0);
        res.detail = oss.str();
        return res;
    }

    bool DeferHookDisableOnUnload() const noexcept override {
        return g_appliedTimerMs.load(std::memory_order_acquire) != kNativeTimerIntervalMs;
    }

    void OnStateChanged(const StateSnapshot& state) override {
        const bool modOn = IsEnabledInState(state);
        const int mode = modOn ? state.GetInt("smooth_render_fps_mode", 0, 4, 2) : 0;
        const bool dragBoost = modOn && state.GetBool("smooth_drag_boost", true);
        const bool flipReq = modOn && state.GetBool("smooth_flip_model", false);

        g_fpsMode.store(mode, std::memory_order_release);
        g_dragBoost.store(dragBoost, std::memory_order_release);
        g_flipModelRequested.store(flipReq, std::memory_order_release);
        g_desiredTimerMs.store(TargetTimerIntervalMsForMode(mode), std::memory_order_release);

        // 仅在启用平滑帧步调时申请 1ms 系统时钟精度，关闭时立即归还
        SetHighResClock(mode > 0);

        if (g_guiCreateTimerHook.IsRegistered()) {
            HookRegistry::SetHookEnabled(g_guiCreateTimerHook, mode > 0);
        }
        if (g_pumpSleepHook.IsRegistered()) {
            HookRegistry::SetHookEnabled(g_pumpSleepHook, mode > 0 && dragBoost);
        }
        if (g_d2dOnPaintHook.IsRegistered()) {
            HookRegistry::SetHookEnabled(g_d2dOnPaintHook, flipReq);
        }
        if (g_d2dPresentHook.IsRegistered()) {
            HookRegistry::SetHookEnabled(g_d2dPresentHook, flipReq);
        }

        if (g_d2dOnTimerHook.IsRegistered()) {
            if (mode > 0) {
                g_restoreGen.fetch_add(1, std::memory_order_acq_rel);
                g_restoreDetachScheduled.store(false, std::memory_order_release);
                HookRegistry::SetHookEnabled(g_d2dOnTimerHook, true);
            } else if (g_appliedTimerMs.load(std::memory_order_acquire) == kNativeTimerIntervalMs) {
                HookRegistry::SetHookEnabled(g_d2dOnTimerHook, false);
            } else {
                // 短暂保留 onTimer Hook 让 UI 线程在下一次 tick 还原 Win32 SetTimer 为 10ms 后自动脱钩
                g_restoreGen.fetch_add(1, std::memory_order_acq_rel);
                g_restoreDetachScheduled.store(false, std::memory_order_release);
                HookRegistry::SetHookEnabled(g_d2dOnTimerHook, true);
            }
        }
    }

    void OnPostDisable(bool isProcessTerminating) override {
        if (!isProcessTerminating) {
            SetHighResClock(false);
        }
        g_fpsMode.store(0, std::memory_order_release);
        g_dragBoost.store(false, std::memory_order_release);
        g_flipModelRequested.store(false, std::memory_order_release);
        g_desiredTimerMs.store(kNativeTimerIntervalMs, std::memory_order_release);
        g_appliedTimerMs.store(kNativeTimerIntervalMs, std::memory_order_release);
        g_timerPatchReady.store(false, std::memory_order_release);
        g_restoreDetachScheduled.store(false, std::memory_order_release);
        g_profileTimeIatSlot = nullptr;
        g_rawD2DPresentFn = nullptr;
        g_getGuiFn = nullptr;
        g_cclTimerProcFn = nullptr;
        for (auto& slot : g_flipTargets) {
            slot.store(nullptr, std::memory_order_release);
        }
    }
};

} // namespace

} // namespace somf::mods::smooth_render

SOMF_REGISTER_MOD(somf::mods::smooth_render::SmoothRenderMod)
