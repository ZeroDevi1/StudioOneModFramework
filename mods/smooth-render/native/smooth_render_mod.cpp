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

constexpr BytePattern kPatD2DResizeSwapChain = {
    "smoothRender.d2dResizeSwapChain", 0x85D10,
    "48 89 5C 24 10 55 56 57 41 56 41 57 48 8B EC 48 83 EC 70 48 8B F2 48 8B F9 "
    "48 8B 89 90 00 00 00 48 85 C9 0F 84 ?? ?? ?? ?? 48 8B 47 40 0F B6 50 40 "
    "F6 DA 45 1B C0 41 83 E0 04 48 8B 01 44 89 44 24 28 33 DB 89 5C 24 20 "
    "44 8B 4E 04 44 8B 06 33 D2 FF 50 68"
};

constexpr BytePattern kPatD2DReleaseDevRes = {
    "smoothRender.d2dReleaseDevRes", 0x85440,
    "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 "
    "48 8B F9 33 ED 8B DD 8B 15 ?? ?? ?? ?? 65 48 8B 04 25 58 00 00 00 "
    "B9 04 00 00 00 48 8B 04 D0 8B 04 01 39 05 ?? ?? ?? ?? 0F 8F ?? ?? ?? ?? "
    "4C 8D 35 ?? ?? ?? ?? 4C 8D 87 D0 00 00 00"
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

constexpr AbiOffsetProbe kProbePresentWindowSize = {
    "d2dPresent.window(+0x30)+rect(+0xC0..+0xCC)",
    "48 8B 47 ?? 45 33 ED 41 8B F5 44 8B B0 C8 00 00 00 44 2B B0 C0 00 00 00",
    0xC0, 3, 1, false, 0x30, true, 0, 0
};

constexpr AbiOffsetProbe kProbePresentDirtyRgn = {
    "d2dPresent.dirtyRgn(+0xA0)->hrgn(+0x20)",
    "48 8B 9F ?? ?? ?? ?? 48 8B 4B 20 FF 15",
    0x420, 3, 4, false, 0xA0, true, 0, 0
};

constexpr AbiOffsetProbe kProbePresentScrollRect = {
    "d2dPresent.scrollRect(+0xA8)",
    "48 8D 9F ?? ?? ?? ?? 83 7C 24 40 00",
    0x80, 3, 4, false, 0xA8, true, 0, 0
};

constexpr AbiOffsetProbe kProbeResizeSwapChainCall = {
    "d2dResize.swapChain(+0x90)+ResizeBuffers(+0x68)",
    "48 8B 89 ?? ?? ?? ?? 48 85 C9 0F 84",
    0x40, 3, 4, false, 0x90, true, 0, 0
};

constexpr AbiOffsetProbe kProbeReleaseSwapChain = {
    "d2dReleaseDevRes.swapChain(+0x90)",
    "48 8B 8F ?? ?? ?? ?? 48 85 C9 74 06 48 8B 01 FF 50 10 48 89 AF 90 00 00 00",
    0x130, 3, 4, false, 0x90, true, 0, 0
};

constexpr uint32_t kNativeTimerIntervalMs = 10;
constexpr size_t kSchedulerRtArrayOffset = 0x10;
constexpr size_t kSchedulerRtCountOffset = 0x18;
constexpr size_t kSchedulerLastPresentOffset = 0x28;
constexpr size_t kTimerIfaceOffset = 0x30;
constexpr size_t kRtWindowOffset = 0x30;
constexpr size_t kRtDpiObjOffset = 0x38;
constexpr size_t kRtEngineOffset = 0x40;
constexpr size_t kRtPendingPresentOffset = 0x88;
constexpr size_t kRtSwapChainOffset = 0x90;
constexpr size_t kRtDirtyRgnOffset = 0xA0;
constexpr size_t kRtScrollRectOffset = 0xA8;
constexpr size_t kRtScrollOffsetOffset = 0xB8;
constexpr size_t kWindowRectLeftOffset = 0xC0;
constexpr size_t kWindowRectTopOffset = 0xC4;
constexpr size_t kWindowRectRightOffset = 0xC8;
constexpr size_t kWindowRectBottomOffset = 0xCC;
constexpr size_t kDirtyRgnHrgnOffset = 0x20;
constexpr size_t kEngineFlipModelOffset = 0x41;
constexpr uint32_t kDxgiSwapEffectFlipSequential = 3;
constexpr uint32_t kDxgiSwapEffectFlipDiscard = 4;
constexpr size_t kMaxFlipTargets = 128;

struct DxgiSwapChainDesc1 {
    uint32_t width;
    uint32_t height;
    uint32_t format;
    int32_t stereo;
    uint32_t sampleCount;
    uint32_t sampleQuality;
    uint32_t bufferUsage;
    uint32_t bufferCount;
    uint32_t scaling;
    uint32_t swapEffect;
    uint32_t alphaMode;
    uint32_t flags;
};
static_assert(sizeof(DxgiSwapChainDesc1) == 48, "DXGI_SWAP_CHAIN_DESC1 layout mismatch");

struct FlipRtEntry {
    void* rt = nullptr;
    void* swapChain = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    bool needsFullPresent = true;
    bool flipFailed = false;
};

using D2DOnTimerFn = void (*)(void*);
using D2DPresentFn = void (*)(void*);
using D2DOnPaintFn = void (*)(void*);
using D2DResizeSwapChainFn = bool (*)(void*, const void*);
using D2DReleaseDevResFn = void (*)(void*);
using GuiCreateTimerFn = void* (*)(void*, uint32_t);
using PumpAndSleepFn = bool (*)(void*, bool);
using ProfileTimeFn = double (*)();
using GetGuiFn = void* (*)();
using TimePeriodFn = UINT (WINAPI*)(UINT);
using GetRgnBoxFn = int (WINAPI*)(HRGN, LPRECT);
using SetRectRgnFn = BOOL (WINAPI*)(HRGN, int, int, int, int);

HookHandle g_d2dOnTimerHook;
HookHandle g_guiCreateTimerHook;
HookHandle g_d2dOnPaintHook;
HookHandle g_d2dPresentHook;
HookHandle g_d2dResizeHook;
HookHandle g_pumpSleepHook;

ProfileTimeFn* g_profileTimeIatSlot = nullptr;
D2DPresentFn g_rawD2DPresentFn = nullptr;
D2DReleaseDevResFn g_d2dReleaseDevResFn = nullptr;
GetGuiFn g_getGuiFn = nullptr;
TIMERPROC g_cclTimerProcFn = nullptr;
TimePeriodFn g_timeBeginPeriodFn = nullptr;
TimePeriodFn g_timeEndPeriodFn = nullptr;
GetRgnBoxFn g_getRgnBoxFn = nullptr;
SetRectRgnFn g_setRectRgnFn = nullptr;

std::atomic<bool> g_modEnabled{false};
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

// Flip Model 首帧全量呈现 + ResizeBuffers 复位 + 边界守卫状态（修复宿主 0x887A0001 Bug）
std::atomic<int> g_nativeFlipFlag{-1}; // -1=未探测, 0=宿主原生关闭, 1=宿主原生开启(如 Studio Pro.settings)
std::atomic<uint8_t*> g_d2dEnginePtr{nullptr};
SRWLOCK g_flipTableLock = SRWLOCK_INIT;
FlipRtEntry g_flipTable[kMaxFlipTargets] = {};
std::atomic<int> g_flipLogBudget{6};

void ResolveGdiRgnFns() noexcept {
    if (g_getRgnBoxFn && g_setRectRgnFn) return;
    HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
    if (!gdi) {
        gdi = LoadLibraryW(L"gdi32.dll");
    }
    if (gdi) {
        g_getRgnBoxFn = reinterpret_cast<GetRgnBoxFn>(GetProcAddress(gdi, "GetRgnBox"));
        g_setRectRgnFn = reinterpret_cast<SetRectRgnFn>(GetProcAddress(gdi, "SetRectRgn"));
    }
}

bool QuerySwapChainDesc1(void* swapChain, DxgiSwapChainDesc1& outDesc) noexcept {
    if (!swapChain) return false;
    auto* vtbl = *reinterpret_cast<void***>(swapChain);
    if (!vtbl || !vtbl[18]) return false;
    using GetDesc1Fn = HRESULT (STDMETHODCALLTYPE*)(void*, DxgiSwapChainDesc1*);
    auto fn = reinterpret_cast<GetDesc1Fn>(vtbl[18]);
    return SUCCEEDED(fn(swapChain, &outDesc));
}

bool IsFlipSwapEffect(uint32_t swapEffect) noexcept {
    return swapEffect == kDxgiSwapEffectFlipSequential || swapEffect == kDxgiSwapEffectFlipDiscard;
}

float GetRtDpiScale(uint8_t* rtBase) noexcept {
    void* dpiObj = rtBase + kRtDpiObjOffset;
    auto* vtbl = *reinterpret_cast<void***>(dpiObj);
    if (!vtbl || !vtbl[2]) return 1.0f;
    using GetScaleFn = float (*)(void*);
    return reinterpret_cast<GetScaleFn>(vtbl[2])(dpiObj);
}

int RoundScaledCoord(int logical, float scale) noexcept {
    if (scale == 1.0f) return logical;
    const float v = static_cast<float>(logical) * scale;
    return static_cast<int>(logical >= 0 ? (v + 0.5f) : (v - 0.5f));
}

HRGN GetRtDirtyHrgn(uint8_t* rtBase) noexcept {
    auto* dirtyObj = *reinterpret_cast<uint8_t**>(rtBase + kRtDirtyRgnOffset);
    if (!dirtyObj) return nullptr;
    return *reinterpret_cast<HRGN*>(dirtyObj + kDirtyRgnHrgnOffset);
}

void ResetRtDirtyAndScroll(uint8_t* rtBase) noexcept {
    std::memset(rtBase + kRtScrollRectOffset, 0, sizeof(RECT));
    std::memset(rtBase + kRtScrollOffsetOffset, 0, sizeof(POINT));
    ResolveGdiRgnFns();
    if (g_setRectRgnFn) {
        HRGN hrgn = GetRtDirtyHrgn(rtBase);
        if (hrgn) {
            g_setRectRgnFn(hrgn, 0, 0, 0, 0);
        }
    }
}

FlipRtEntry* FindOrCreateFlipEntryLocked(void* rt) noexcept {
    FlipRtEntry* freeSlot = nullptr;
    for (auto& e : g_flipTable) {
        if (e.rt == rt) return &e;
        if (!freeSlot && e.rt == nullptr) freeSlot = &e;
    }
    if (freeSlot) {
        freeSlot->rt = rt;
        freeSlot->swapChain = nullptr;
        freeSlot->width = 0;
        freeSlot->height = 0;
        freeSlot->needsFullPresent = true;
        freeSlot->flipFailed = false;
        return freeSlot;
    }
    return nullptr;
}

void MarkRtNeedsFullPresent(void* rt) noexcept {
    if (!rt) return;
    AcquireSRWLockExclusive(&g_flipTableLock);
    if (FlipRtEntry* e = FindOrCreateFlipEntryLocked(rt)) {
        e->needsFullPresent = true;
    }
    ReleaseSRWLockExclusive(&g_flipTableLock);
}

void MarkRtFlipFailed(void* rt) noexcept {
    if (!rt) return;
    AcquireSRWLockExclusive(&g_flipTableLock);
    if (FlipRtEntry* e = FindOrCreateFlipEntryLocked(rt)) {
        e->flipFailed = true;
        e->needsFullPresent = true;
        e->swapChain = nullptr;
    }
    ReleaseSRWLockExclusive(&g_flipTableLock);
}

bool IsRtFlipFailed(void* rt) noexcept {
    if (!rt) return false;
    bool failed = false;
    AcquireSRWLockShared(&g_flipTableLock);
    for (const auto& e : g_flipTable) {
        if (e.rt == rt) {
            failed = e.flipFailed;
            break;
        }
    }
    ReleaseSRWLockShared(&g_flipTableLock);
    return failed;
}

bool CheckAndUpdateNeedsFullPresent(void* rt, void* swapChain, uint32_t w, uint32_t h) noexcept {
    bool needsFull = true;
    AcquireSRWLockExclusive(&g_flipTableLock);
    if (FlipRtEntry* e = FindOrCreateFlipEntryLocked(rt)) {
        needsFull = e->needsFullPresent ||
                    e->swapChain != swapChain ||
                    e->width != w ||
                    e->height != h;
        e->swapChain = swapChain;
        e->width = w;
        e->height = h;
        e->needsFullPresent = false;
    }
    ReleaseSRWLockExclusive(&g_flipTableLock);
    return needsFull;
}

void RecordNativeFlipEngine(uint8_t* d2dEngine) noexcept {
    if (!d2dEngine) return;
    g_d2dEnginePtr.store(d2dEngine, std::memory_order_release);
    int expectedNative = -1;
    if (g_nativeFlipFlag.load(std::memory_order_acquire) < 0) {
        g_nativeFlipFlag.compare_exchange_strong(
            expectedNative,
            static_cast<int>(d2dEngine[kEngineFlipModelOffset] != 0 ? 1 : 0),
            std::memory_order_release,
            std::memory_order_acquire);
    }
}

bool IsFlipDesiredNow() noexcept {
    return g_flipModelRequested.load(std::memory_order_acquire) ||
           g_nativeFlipFlag.load(std::memory_order_acquire) == 1;
}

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
    if (!rt || !g_rawD2DPresentFn) return;
    // 经原始入口调用：启用 Flip 守卫时自动经过 DetourD2DPresent，避免绕过首帧/边界校验
    g_rawD2DPresentFn(rt);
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

    RecordNativeFlipEngine(d2dEngine);
    const bool wantFlip = IsFlipDesiredNow();

    void* existingSwapChain = *reinterpret_cast<void**>(rtBase + kRtSwapChainOffset);
    if (existingSwapChain != nullptr && g_d2dReleaseDevResFn) {
        DxgiSwapChainDesc1 desc{};
        if (QuerySwapChainDesc1(existingSwapChain, desc)) {
            const bool isFlip = IsFlipSwapEffect(desc.swapEffect);
            // 运行时无缝热切换：允许已打开的主窗口立即升级到 Flip Model 或退回原生 DISCARD
            if ((wantFlip && !isFlip && !IsRtFlipFailed(renderTarget)) ||
                (!wantFlip && isFlip)) {
                g_d2dReleaseDevResFn(renderTarget);
                existingSwapChain = *reinterpret_cast<void**>(rtBase + kRtSwapChainOffset);
            }
        }
    }

    if (existingSwapChain == nullptr) {
        const uint8_t targetFlag = (wantFlip && !IsRtFlipFailed(renderTarget)) ? 1 : 0;
        d2dEngine[kEngineFlipModelOffset] = targetFlag;
        // D2DOnPaint 在内部 0x86439 会立刻触发首帧 D2DPresent，必须提前置位首帧全量呈现标记
        MarkRtNeedsFullPresent(renderTarget);
        origFn(renderTarget);

        void* createdSwapChain = *reinterpret_cast<void**>(rtBase + kRtSwapChainOffset);
        if (targetFlag != 0 && createdSwapChain == nullptr) {
            // 特殊窗口（如分层/透明弹窗）不支持 Flip Model 时自动回退 DISCARD 重建，防止黑屏
            MarkRtFlipFailed(renderTarget);
            d2dEngine[kEngineFlipModelOffset] = 0;
            if (Diagnostics::IsFileLoggingEnabled()) {
                Diagnostics::LogFormat("SmoothRender: Flip Model fallback to DISCARD for RT 0x%p.", renderTarget);
            }
            origFn(renderTarget);
            d2dEngine[kEngineFlipModelOffset] = wantFlip ? 1 : 0;
        } else if (targetFlag != 0 && createdSwapChain != nullptr &&
                   Diagnostics::IsFileLoggingEnabled() &&
                   g_flipLogBudget.fetch_sub(1, std::memory_order_relaxed) > 0) {
            Diagnostics::LogFormat("SmoothRender: Flip Model SwapChain ready for RT 0x%p.", renderTarget);
        }
        return;
    }

    d2dEngine[kEngineFlipModelOffset] = wantFlip ? 1 : 0;
    origFn(renderTarget);
}

bool DetourD2DResizeSwapChain(void* renderTarget, const void* newSize) {
    ScopedHookCall guard(g_d2dResizeHook);
    auto origFn = g_d2dResizeHook.Next<D2DResizeSwapChainFn>();
    if (!origFn) return false;
    if (guard.ShouldRun() && renderTarget) {
        // DXGI 规范：每次 ResizeBuffers 后的首帧必须全量呈现，否则 Present1 返回 0x887A0001
        MarkRtNeedsFullPresent(renderTarget);
    }
    const bool ok = origFn(renderTarget, newSize);
    if (guard.ShouldRun() && renderTarget) {
        MarkRtNeedsFullPresent(renderTarget);
    }
    return ok;
}

void DetourD2DPresent(void* renderTarget) {
    ScopedHookCall guard(g_d2dPresentHook);
    auto origFn = g_d2dPresentHook.Next<D2DPresentFn>();
    if (!origFn) return;
    if (!guard.ShouldRun() || !renderTarget) {
        origFn(renderTarget);
        return;
    }

    auto* rtBase = static_cast<uint8_t*>(renderTarget);
    auto* d2dEngine = *reinterpret_cast<uint8_t**>(rtBase + kRtEngineOffset);
    void* swapChain = *reinterpret_cast<void**>(rtBase + kRtSwapChainOffset);
    if (!d2dEngine || !swapChain) {
        origFn(renderTarget);
        return;
    }

    RecordNativeFlipEngine(d2dEngine);
    const uint8_t curEngineFlag = d2dEngine[kEngineFlipModelOffset];
    if (!IsFlipDesiredNow() && curEngineFlag == 0) {
        origFn(renderTarget);
        return;
    }

    DxgiSwapChainDesc1 desc{};
    const bool gotDesc = QuerySwapChainDesc1(swapChain, desc);
    const bool isFlip = gotDesc && IsFlipSwapEffect(desc.swapEffect);

    bool forceFullPresent = !isFlip || desc.width == 0 || desc.height == 0;
    if (!forceFullPresent) {
        if (CheckAndUpdateNeedsFullPresent(renderTarget, swapChain, desc.width, desc.height)) {
            forceFullPresent = true;
        }
    }

    RECT scrollRect{};
    POINT scrollOffset{};
    std::memcpy(&scrollRect, rtBase + kRtScrollRectOffset, sizeof(scrollRect));
    std::memcpy(&scrollOffset, rtBase + kRtScrollOffsetOffset, sizeof(scrollOffset));
    const bool hasScroll = (scrollRect.right > scrollRect.left) && (scrollRect.bottom > scrollRect.top);

    if (!forceFullPresent) {
        // 校验宿主窗口物理尺寸与 SwapChain 后缓冲尺寸是否一致，避免 DPI 舍入或缩放竞态导致脏区越界
        auto* window = *reinterpret_cast<uint8_t**>(rtBase + kRtWindowOffset);
        if (!window) {
            forceFullPresent = true;
        } else {
            int32_t wl = 0, wt = 0, wr = 0, wb = 0;
            std::memcpy(&wl, window + kWindowRectLeftOffset, sizeof(wl));
            std::memcpy(&wt, window + kWindowRectTopOffset, sizeof(wt));
            std::memcpy(&wr, window + kWindowRectRightOffset, sizeof(wr));
            std::memcpy(&wb, window + kWindowRectBottomOffset, sizeof(wb));
            const int logicalW = wr - wl;
            const int logicalH = wb - wt;
            const float dpiScale = GetRtDpiScale(rtBase);
            const int physW = RoundScaledCoord(logicalW, dpiScale);
            const int physH = RoundScaledCoord(logicalH, dpiScale);
            if (logicalW <= 0 || logicalH <= 0 || physW <= 0 || physH <= 0 ||
                static_cast<uint32_t>(physW) > desc.width ||
                static_cast<uint32_t>(physH) > desc.height) {
                forceFullPresent = true;
            } else {
                // 校验 ScrollRect 目标矩形与源矩形均严格落在 [0..desc.width, 0..desc.height] 内
                if (hasScroll) {
                    const int64_t srcL = static_cast<int64_t>(scrollRect.left) - scrollOffset.x;
                    const int64_t srcT = static_cast<int64_t>(scrollRect.top) - scrollOffset.y;
                    const int64_t srcR = static_cast<int64_t>(scrollRect.right) - scrollOffset.x;
                    const int64_t srcB = static_cast<int64_t>(scrollRect.bottom) - scrollOffset.y;
                    if ((scrollOffset.x == 0 && scrollOffset.y == 0) ||
                        scrollRect.left < 0 || scrollRect.top < 0 ||
                        scrollRect.right > static_cast<LONG>(desc.width) ||
                        scrollRect.bottom > static_cast<LONG>(desc.height) ||
                        srcL < 0 || srcT < 0 ||
                        srcR > static_cast<int64_t>(desc.width) ||
                        srcB > static_cast<int64_t>(desc.height)) {
                        forceFullPresent = true;
                    }
                }

                // 规避 cclgui 0x85B18 缺陷：脏区全部裁剪为空后会传入 DirtyRectsCount=0 且 pDirtyRects!=NULL 导致 0x887A0001
                if (!forceFullPresent) {
                    ResolveGdiRgnFns();
                    HRGN hrgn = GetRtDirtyHrgn(rtBase);
                    RECT rgnBox{};
                    const int rgnType = (hrgn && g_getRgnBoxFn) ? g_getRgnBoxFn(hrgn, &rgnBox) : ERROR;
                    if (rgnType == NULLREGION && !hasScroll) {
                        rtBase[kRtPendingPresentOffset] = 0;
                        return;
                    }
                    if (rgnType != NULLREGION && rgnType != ERROR) {
                        if (rgnBox.right <= 0 || rgnBox.bottom <= 0 ||
                            rgnBox.left >= logicalW || rgnBox.top >= logicalH) {
                            forceFullPresent = true;
                        }
                    }
                }
            }
        }
    }

    if (forceFullPresent) {
        // 走宿主 0x85C0E 分支执行 DXGI 合规的全量 Present(0, 0)，并重置脏区与滚动矩形
        d2dEngine[kEngineFlipModelOffset] = 0;
        std::memset(rtBase + kRtScrollRectOffset, 0, sizeof(RECT));
        std::memset(rtBase + kRtScrollOffsetOffset, 0, sizeof(POINT));
        origFn(renderTarget);
        d2dEngine[kEngineFlipModelOffset] = curEngineFlag;
        ResetRtDirtyAndScroll(rtBase);
        return;
    }

    if (curEngineFlag == 0) {
        d2dEngine[kEngineFlipModelOffset] = 1;
        origFn(renderTarget);
        d2dEngine[kEngineFlipModelOffset] = 0;
        return;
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
        res.abiChecksTotal = 14;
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

        // 3. Direct2D Flip Model 修复与热切换（首帧全量呈现 + ResizeBuffers 复位 + 边界守卫，消除 0x887A0001）
        bool flipReady = false;
        uint8_t* onPaintAddr = SignatureResolver::ResolvePattern(guiPe, kPatD2DOnPaint);
        uint8_t* presentAddr = SignatureResolver::ResolvePattern(guiPe, kPatD2DPresent);
        uint8_t* resizeAddr = SignatureResolver::ResolvePattern(guiPe, kPatD2DResizeSwapChain);
        uint8_t* releaseDevResAddr = SignatureResolver::ResolvePattern(guiPe, kPatD2DReleaseDevRes);
        if (onPaintAddr && presentAddr && resizeAddr) {
            const auto pSc = SignatureResolver::VerifyAbiProbe(guiPe, onPaintAddr, kProbeOnPaintSwapChain);
            const auto pEng = SignatureResolver::VerifyAbiProbe(guiPe, onPaintAddr, kProbeOnPaintEngine);
            const auto pPend = SignatureResolver::VerifyAbiProbe(guiPe, presentAddr, kProbePresentPending);
            const auto pWin = SignatureResolver::VerifyAbiProbe(guiPe, presentAddr, kProbePresentWindowSize);
            const auto pDirty = SignatureResolver::VerifyAbiProbe(guiPe, presentAddr, kProbePresentDirtyRgn);
            const auto pScroll = SignatureResolver::VerifyAbiProbe(guiPe, presentAddr, kProbePresentScrollRect);
            const auto pResize = SignatureResolver::VerifyAbiProbe(guiPe, resizeAddr, kProbeResizeSwapChainCall);
            if (pSc.ok) ++res.abiChecksPassed;
            if (pEng.ok) ++res.abiChecksPassed;
            if (pPend.ok) ++res.abiChecksPassed;
            if (pWin.ok) ++res.abiChecksPassed;
            if (pDirty.ok) ++res.abiChecksPassed;
            if (pScroll.ok) ++res.abiChecksPassed;
            if (pResize.ok) ++res.abiChecksPassed;

            if (releaseDevResAddr) {
                const auto pRel = SignatureResolver::VerifyAbiProbe(guiPe, releaseDevResAddr, kProbeReleaseSwapChain);
                if (pRel.ok) {
                    ++res.abiChecksPassed;
                    g_d2dReleaseDevResFn = reinterpret_cast<D2DReleaseDevResFn>(releaseDevResAddr);
                }
            }

            if (pSc.ok && pEng.ok && pPend.ok && pWin.ok && pDirty.ok && pScroll.ok && pResize.ok) {
                const bool ok1 = HookRegistry::RegisterHook(
                    Id(), "cclgui.d2dOnPaint", onPaintAddr,
                    reinterpret_cast<void*>(&DetourD2DOnPaint),
                    g_d2dOnPaintHook, HookPolicy::Exclusive, false);
                const bool ok2 = ok1 && HookRegistry::RegisterHook(
                    Id(), "cclgui.d2dPresent", presentAddr,
                    reinterpret_cast<void*>(&DetourD2DPresent),
                    g_d2dPresentHook, HookPolicy::Exclusive, false);
                const bool ok3 = ok2 && HookRegistry::RegisterHook(
                    Id(), "cclgui.d2dResizeSwapChain", resizeAddr,
                    reinterpret_cast<void*>(&DetourD2DResizeSwapChain),
                    g_d2dResizeHook, HookPolicy::Exclusive, false);
                if (ok3) {
                    flipReady = true;
                    res.installedHooks += 3;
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

        g_modEnabled.store(modOn, std::memory_order_release);
        g_fpsMode.store(mode, std::memory_order_release);
        g_dragBoost.store(dragBoost, std::memory_order_release);
        g_flipModelRequested.store(flipReq, std::memory_order_release);
        g_desiredTimerMs.store(TargetTimerIntervalMsForMode(mode), std::memory_order_release);

        // 若关闭 Flip Model 且宿主原生配置为关闭，则立即将全局 engine 标志复原，待下次绘制自动退回 DISCARD
        if (!flipReq && g_nativeFlipFlag.load(std::memory_order_acquire) == 0) {
            if (auto* eng = g_d2dEnginePtr.load(std::memory_order_acquire)) {
                eng[kEngineFlipModelOffset] = 0;
            }
        }

        // 仅在启用平滑帧步调时申请 1ms 系统时钟精度，关闭时立即归还
        SetHighResClock(mode > 0);

        if (g_guiCreateTimerHook.IsRegistered()) {
            HookRegistry::SetHookEnabled(g_guiCreateTimerHook, mode > 0);
        }
        if (g_pumpSleepHook.IsRegistered()) {
            HookRegistry::SetHookEnabled(g_pumpSleepHook, mode > 0 && dragBoost);
        }
        // Mod 启用时保持 Flip 守卫激活：不仅支持 Mod 开关热切换，也能自动修补 Studio Pro.settings 手动开启 FlipModelEnabled 的 0x887A0001
        const bool enableFlipGuards = modOn;
        if (g_d2dOnPaintHook.IsRegistered()) {
            HookRegistry::SetHookEnabled(g_d2dOnPaintHook, enableFlipGuards);
        }
        if (g_d2dPresentHook.IsRegistered()) {
            HookRegistry::SetHookEnabled(g_d2dPresentHook, enableFlipGuards);
        }
        if (g_d2dResizeHook.IsRegistered()) {
            HookRegistry::SetHookEnabled(g_d2dResizeHook, enableFlipGuards);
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
            const int nativeFlag = g_nativeFlipFlag.load(std::memory_order_acquire);
            if (nativeFlag >= 0) {
                if (auto* eng = g_d2dEnginePtr.load(std::memory_order_acquire)) {
                    eng[kEngineFlipModelOffset] = static_cast<uint8_t>(nativeFlag != 0 ? 1 : 0);
                }
            }
        }
        g_modEnabled.store(false, std::memory_order_release);
        g_fpsMode.store(0, std::memory_order_release);
        g_dragBoost.store(false, std::memory_order_release);
        g_flipModelRequested.store(false, std::memory_order_release);
        g_desiredTimerMs.store(kNativeTimerIntervalMs, std::memory_order_release);
        g_appliedTimerMs.store(kNativeTimerIntervalMs, std::memory_order_release);
        g_timerPatchReady.store(false, std::memory_order_release);
        g_restoreDetachScheduled.store(false, std::memory_order_release);
        g_profileTimeIatSlot = nullptr;
        g_rawD2DPresentFn = nullptr;
        g_d2dReleaseDevResFn = nullptr;
        g_getGuiFn = nullptr;
        g_cclTimerProcFn = nullptr;
        g_d2dEnginePtr.store(nullptr, std::memory_order_release);
        AcquireSRWLockExclusive(&g_flipTableLock);
        for (auto& e : g_flipTable) {
            e = FlipRtEntry{};
        }
        ReleaseSRWLockExclusive(&g_flipTableLock);
    }
};

} // namespace

} // namespace somf::mods::smooth_render

SOMF_REGISTER_MOD(somf::mods::smooth_render::SmoothRenderMod)
