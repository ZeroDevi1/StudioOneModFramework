#include "somf/mod_api.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <dwmapi.h>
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

constexpr BytePattern kPatPumpAndSleep10ms = {
    "smoothRender.pumpAndSleep10ms", 0xD5160,
    "48 89 5C 24 08 57 48 83 EC 60 48 8B F9 84 D2 74 ?? 8B 59 34 "
    "FF 15 ?? ?? ?? ?? 2B C3 83 F8 0A 73 ?? B9 0A 00 00 00 2B C8 "
    "FF 15 ?? ?? ?? ?? FF 15 ?? ?? ?? ?? 41 B9 0F 00 00 00"
};

// cclgui.dll::D2DWindowRenderTarget::scroll（修复 125%/150%/175% 小数 DPI 放弃 GPU 位图滚动导致整屏重绘）
constexpr BytePattern kPatD2DScroll = {
    "smoothRender.d2dScroll", 0x87020,
    "48 8B C4 55 57 41 54 41 55 48 8D 68 A1 48 81 EC F8 00 00 00 "
    "48 83 B9 90 00 00 00 00 4D 8B E0 4C 8B EA 48 8B F9 0F 84 ?? ?? ?? ?? "
    "48 89 58 10 48 83 C1 38"
};

// Studio Pro.exe::TimeLineContext::setTimeOffset（小数 DPI 平滑自动滚动步长对齐物理像素整数量子）
constexpr BytePattern kPatTimeLineSetTimeOffset = {
    "smoothRender.timeLineSetTimeOffset", 0x1051BD0,
    "48 8B C4 48 89 58 08 48 89 68 10 48 89 70 18 48 89 78 20 41 56 "
    "48 81 EC 50 01 00 00 0F 29 70 E8 0F 29 78 D8 41 0F B6 E8 48 8B F2 "
    "48 8B D9 45 33 F6 4C 89 74 24 20 48 8B 3A 48 85 FF 74 09"
};

// ABI 偏移契约探针（失配时安全降级）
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

constexpr AbiOffsetProbe kProbePumpSleepCmp10 = {
    "pump.sleep10ms",
    "83 F8 0A 73 ?? B9 0A 00 00 00 2B C8",
    0x40, 0, 0, false, 0, true, 0, 0
};

constexpr AbiOffsetProbe kProbeD2DScrollDpiIface = {
    "d2dScroll.dpiIface(+0x38)",
    "48 83 C1 ?? 49 8B 18",
    0x50, 3, 1, false, 0x38, false, 0x10, 0x80
};

constexpr AbiOffsetProbe kProbeD2DScrollWinPtr = {
    "d2dScroll.window(+0x30)",
    "48 8B 4F ?? 03 C3 44 03 C3",
    0x420, 3, 1, false, 0x30, false, 0x10, 0x80
};

constexpr AbiOffsetProbe kProbeD2DScrollInvalidate = {
    "d2dScroll.winInvalidate(+0x40,+0xB8)",
    "48 83 C1 ?? 89 45 ?? 48 8B 01 FF 90 B8 00 00 00",
    0x460, 3, 1, false, 0x40, true, 0, 0
};

constexpr AbiOffsetProbe kProbeTimeOffsetFormat = {
    "timeLineCtx.offsetFormat(+0xF0)",
    "48 8D 93 ?? ?? ?? ?? 44 8B 83 ?? ?? ?? ??",
    0x90, 10, 4, false, 0xF0, false, 0x40, 0x400
};

constexpr AbiOffsetProbe kProbeTimeOffsetMin = {
    "timeLineCtx.minOffset(+0xC8)",
    "F2 0F 10 BB ?? ?? ?? ?? F2 0F 5F F8",
    0x100, 4, 4, false, 0xC8, false, 0x40, 0x400
};

constexpr AbiOffsetProbe kProbeTimeOffsetPerPx = {
    "timeLineCtx.timePerPx(+0xA0)",
    "F2 0F 59 83 ?? ?? ?? ?? F2 0F 10 8B ?? ?? ?? ??",
    0x120, 4, 4, false, 0xA0, false, 0x40, 0x400
};

constexpr AbiOffsetProbe kProbeTimeOffsetCur = {
    "timeLineCtx.timeOffset(+0xF8)",
    "F2 0F 10 B3 ?? ?? ?? ?? 66 0F 2E F7 0F 84",
    0x140, 4, 4, false, 0xF8, false, 0x40, 0x400
};

constexpr size_t kSchedulerRtArrayOffset = 0x10;
constexpr size_t kSchedulerRtCountOffset = 0x18;
constexpr size_t kSchedulerLastPresentOffset = 0x28;
constexpr size_t kTimerIfaceOffset = 0x30;
constexpr size_t kRtPendingPresentOffset = 0x88;
constexpr size_t kRtRenderTargetHandleOffset = 0x90;
constexpr size_t kDpiIfaceGetScaleVtableOffset = 0x10;
constexpr size_t kWinIfaceInvalidateVtableOffset = 0xB8;

struct RectI32 {
    int32_t left = 0;
    int32_t top = 0;
    int32_t right = 0;
    int32_t bottom = 0;
};
static_assert(sizeof(RectI32) == 16, "RectI32 must be 16 bytes");

struct PointI32 {
    int32_t x = 0;
    int32_t y = 0;
};
static_assert(sizeof(PointI32) == 8, "PointI32 must be 8 bytes");

struct TimePosition {
    void* timeScale = nullptr;
    int32_t format = 0;
    int32_t padding = 0;
    double value = 0.0;
};
static_assert(sizeof(TimePosition) == 24, "TimePosition must be 24 bytes");

constexpr UINT kWmVBlankTick = WM_APP + 0x41;
constexpr UINT kWmDestroyPacer = WM_APP + 0x42;
constexpr wchar_t kPacerWndClass[] = L"SomfSmoothVBlankPacerWnd";

using D2DOnTimerFn = void (*)(void*);
using D2DPresentFn = void (*)(void*);
using D2DScrollFn = void* (*)(void*, const RectI32*, const PointI32*);
using SetTimeOffsetFn = void* (*)(void*, TimePosition*, char);
using PumpAndSleepFn = bool (*)(void*, bool);
using ProfileTimeFn = double (*)();
using GetGuiFn = void* (*)();
using DwmFlushFn = HRESULT (WINAPI*)();
using DwmGetTimingFn = HRESULT (WINAPI*)(HWND, DWM_TIMING_INFO*);

HookHandle g_d2dOnTimerHook;
HookHandle g_pumpSleepHook;
HookHandle g_d2dScrollHook;
HookHandle g_setTimeOffsetHook;

ProfileTimeFn* g_profileTimeIatSlot = nullptr;
D2DPresentFn g_rawD2DPresentFn = nullptr;
GetGuiFn g_getGuiFn = nullptr;
TIMERPROC g_cclTimerProcFn = nullptr;
DwmFlushFn g_dwmFlushFn = nullptr;
DwmGetTimingFn g_dwmGetTimingFn = nullptr;

std::atomic<bool> g_modEnabled{false};
std::atomic<int> g_fpsMode{0};
std::atomic<bool> g_dragBoost{false};
std::atomic<bool> g_timerDispatchReady{false};
std::atomic<size_t> g_iguiSharedTimerOff{0x20};
std::atomic<size_t> g_timerIdFromIfaceOff{0x40};

// 小数 DPI（125%/150%/175%）硬件滚屏对齐契约与动态偏移
std::atomic<uint32_t> g_scrollDpiQuantum{1};
std::atomic<size_t> g_scrollDpiIfaceOff{0x38};
std::atomic<size_t> g_scrollWinPtrOff{0x30};
std::atomic<size_t> g_scrollWinIfaceOff{0x40};
std::atomic<size_t> g_ctxFormatOff{0xF0};
std::atomic<size_t> g_ctxMinOffsetOff{0xC8};
std::atomic<size_t> g_ctxTimePerPxOff{0xA0};
std::atomic<size_t> g_ctxTimeOffsetOff{0xF8};

// DWM 硬件 VBlank 节拍器状态（解决 Windows 11 SetTimer 10ms 截断与 7~22ms 抖动）
SRWLOCK g_pacerLock = SRWLOCK_INIT;
HANDLE g_pacerThread = nullptr;
HANDLE g_pacerStopEvent = nullptr;
std::atomic<HWND> g_pacerHwnd{nullptr};
std::atomic<DWORD> g_uiThreadId{0};
std::atomic<bool> g_pacerClassRegistered{false};
std::atomic<bool> g_pacerRunning{false};
std::atomic<bool> g_tickQueued{false};
std::atomic<uint32_t> g_backoffVBlanks{0};
std::atomic<uint32_t> g_baseDivisor{1};
std::atomic<uint32_t> g_maxDivisor{4};
std::atomic<uint32_t> g_adaptiveExtraDiv{0};
std::atomic<uint64_t> g_loadEpoch{1};
std::atomic<double> g_vblankPeriodSec{1.0 / 60.0};
std::atomic<double> g_frameBudgetSec{1.0 / 60.0};
std::atomic<double> g_tickPostQpc{0.0};
std::atomic<double> g_lastVBlankSec{0.0};

constexpr uint32_t kMaxPaintYieldStreak = 3;
constexpr uint32_t kMaxLateDropStreak = 2;
constexpr double kLoadWindowSec = 0.20;
constexpr double kDownshiftDutyThreshold = 0.55;
constexpr double kPredictedUpshiftDutyLimit = 0.42;
constexpr uint32_t kUpshiftConfirmWindows = 10; // ~2.0s 持续低负载才升档，消除震荡

thread_local bool t_inVBlankTick = false;
thread_local uint32_t t_paintYieldStreak = 0;
thread_local uint32_t t_lateDropStreak = 0;
thread_local uint64_t t_loadEpochSeen = 0;
thread_local double t_winWallSec = 0.0;
thread_local uint64_t t_winCpu100ns = 0;
thread_local uint32_t t_winLateEvents = 0;
thread_local uint32_t t_winPaintYields = 0;
thread_local uint32_t t_lowLoadWindows = 0;

double QueryQpcSeconds() noexcept {
    static const double kInvFreq = []() noexcept {
        LARGE_INTEGER f{};
        return (QueryPerformanceFrequency(&f) && f.QuadPart > 0)
            ? (1.0 / static_cast<double>(f.QuadPart))
            : 0.0;
    }();
    if (kInvFreq <= 0.0) return 0.0;
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return static_cast<double>(now.QuadPart) * kInvFreq;
}

uint64_t FileTimeToU64(const FILETIME& ft) noexcept {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | static_cast<uint64_t>(ft.dwLowDateTime);
}

bool QueryCurrentThreadCpu100ns(uint64_t& outTotal100ns) noexcept {
    FILETIME ct{}, et{}, kt{}, ut{};
    if (!GetThreadTimes(GetCurrentThread(), &ct, &et, &kt, &ut)) {
        return false;
    }
    outTotal100ns = FileTimeToU64(kt) + FileTimeToU64(ut);
    return true;
}

uint32_t ComputeMaxAdaptiveDivisor(uint32_t baseDiv, double refreshHz) noexcept {
    const double hz = (refreshHz >= 24.0) ? refreshHz : 60.0;
    uint32_t maxDiv = static_cast<uint32_t>(std::ceil(hz / 45.0));
    if (maxDiv < baseDiv) maxDiv = baseDiv;
    if (maxDiv > 6u) maxDiv = 6u;
    return maxDiv;
}

void ResetAdaptiveLoadWindowOnUiThread(double nowSec, uint64_t epoch) noexcept {
    t_loadEpochSeen = epoch;
    t_winWallSec = nowSec;
    t_winLateEvents = 0;
    t_winPaintYields = 0;
    t_lowLoadWindows = 0;
    t_paintYieldStreak = 0;
    t_lateDropStreak = 0;
    uint64_t cpu = 0;
    t_winCpu100ns = QueryCurrentThreadCpu100ns(cpu) ? cpu : 0;
}

// 基于 GetThreadTimes 的 200ms 滑动窗口评估主 UI 线程真实占空比（涵盖 WM_PAINT、Direct2D 与插件 UI），
// 在过载时按严格整数 VBlank 分频平滑降档，既消除单核饱和又保持零拍频抖动
void EvaluateAdaptiveLoadOnUiThread(double nowSec) noexcept {
    const uint64_t epoch = g_loadEpoch.load(std::memory_order_acquire);
    if (t_loadEpochSeen != epoch || t_winWallSec <= 0.0 || nowSec < t_winWallSec) {
        ResetAdaptiveLoadWindowOnUiThread(nowSec, epoch);
        return;
    }

    const double wallDt = nowSec - t_winWallSec;
    if (wallDt < kLoadWindowSec) {
        return;
    }

    uint64_t curCpu100ns = 0;
    double duty = 0.0;
    if (QueryCurrentThreadCpu100ns(curCpu100ns) && curCpu100ns >= t_winCpu100ns) {
        duty = (static_cast<double>(curCpu100ns - t_winCpu100ns) * 1e-7) / wallDt;
    }

    const uint32_t baseDiv = g_baseDivisor.load(std::memory_order_relaxed);
    const uint32_t maxDiv = g_maxDivisor.load(std::memory_order_relaxed);
    const uint32_t extraDiv = g_adaptiveExtraDiv.load(std::memory_order_acquire);
    const uint32_t effDiv = (baseDiv + extraDiv < maxDiv) ? (baseDiv + extraDiv) : maxDiv;

    const bool overloaded =
        (duty > kDownshiftDutyThreshold) ||
        (t_winLateEvents >= 2u) ||
        (t_winPaintYields >= 2u);

    if (overloaded) {
        t_lowLoadWindows = 0;
        if (effDiv < maxDiv) {
            const uint32_t nextExtra = (effDiv + 1u > baseDiv) ? (effDiv + 1u - baseDiv) : 0u;
            g_adaptiveExtraDiv.store(nextExtra, std::memory_order_release);
        }
    } else if (extraDiv > 0u && effDiv > baseDiv && t_winLateEvents == 0u && t_winPaintYields == 0u) {
        // 预测升档回 (effDiv - 1) 后的 CPU 占空比，确认升档后仍低于 42% 才放行，杜绝档位反复震荡
        const double predictedUpDuty =
            (effDiv > 1u) ? (duty * static_cast<double>(effDiv) / static_cast<double>(effDiv - 1u)) : duty;
        if (predictedUpDuty < kPredictedUpshiftDutyLimit) {
            ++t_lowLoadWindows;
            if (t_lowLoadWindows >= kUpshiftConfirmWindows) {
                t_lowLoadWindows = 0;
                g_adaptiveExtraDiv.store(extraDiv - 1u, std::memory_order_release);
            }
        } else {
            t_lowLoadWindows = 0;
        }
    } else {
        t_lowLoadWindows = 0;
    }

    t_winWallSec = nowSec;
    t_winCpu100ns = curCpu100ns;
    t_winLateEvents = 0;
    t_winPaintYields = 0;
}

HMODULE GetSelfModuleHandle() noexcept {
    HMODULE mod = nullptr;
    GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&GetSelfModuleHandle),
        &mod);
    return mod ? mod : GetModuleHandleW(nullptr);
}

bool ResolveDwmFunctions() noexcept {
    if (g_dwmFlushFn) return true;
    HMODULE dwm = GetModuleHandleW(L"dwmapi.dll");
    if (!dwm) {
        dwm = LoadLibraryW(L"dwmapi.dll");
    }
    if (!dwm) return false;
    g_dwmFlushFn = reinterpret_cast<DwmFlushFn>(GetProcAddress(dwm, "DwmFlush"));
    g_dwmGetTimingFn = reinterpret_cast<DwmGetTimingFn>(GetProcAddress(dwm, "DwmGetCompositionTimingInfo"));
    return g_dwmFlushFn != nullptr;
}

double QueryDwmRefreshHz() noexcept {
    if (!g_dwmGetTimingFn) return 60.0;
    DWM_TIMING_INFO ti{};
    ti.cbSize = sizeof(ti);
    if (SUCCEEDED(g_dwmGetTimingFn(nullptr, &ti)) &&
        ti.rateCompose.uiDenominator > 0 &&
        ti.rateCompose.uiNumerator > 0) {
        const double hz = static_cast<double>(ti.rateCompose.uiNumerator) /
                          static_cast<double>(ti.rateCompose.uiDenominator);
        if (hz >= 24.0 && hz <= 500.0) {
            return hz;
        }
    }
    return 60.0;
}

uint32_t ComputeVBlankDivisor(int mode, double refreshHz) noexcept {
    switch (mode) {
        case 1: {
            // 60Hz VBlank 对齐：严格使用整数分频，消除 120/144/165Hz 上的 3:2 拍频抖动
            const long div = std::lround(refreshHz / 60.0);
            return static_cast<uint32_t>(div < 1 ? 1 : div);
        }
        case 2:
            // 显示器原生 VBlank 1:1 满刷同步（165Hz->165, 144Hz->144, 120Hz->120, 60Hz->60）
            return 1;
        case 3:
            // 显示器半刷新率 1:2 节能同步（高刷屏减半负载且保持绝对均匀间隔）
            return (refreshHz >= 90.0) ? 2u : 1u;
        default:
            return 1;
    }
}

void PresentAllPending(void* scheduler, double now) noexcept {
    if (!scheduler || !g_rawD2DPresentFn) return;
    auto* base = static_cast<uint8_t*>(scheduler);
    void** rtArray = *reinterpret_cast<void***>(base + kSchedulerRtArrayOffset);
    uint32_t rtCount = 0;
    std::memcpy(&rtCount, base + kSchedulerRtCountOffset, sizeof(rtCount));
    if (rtArray && rtCount > 0 && rtCount <= 256) {
        for (uint32_t i = 0; i < rtCount; ++i) {
            void* rt = rtArray[i];
            if (!rt) continue;
            if (*(static_cast<const uint8_t*>(rt) + kRtPendingPresentOffset) != 0) {
                g_rawD2DPresentFn(rt);
            }
        }
    }
    std::memcpy(base + kSchedulerLastPresentOffset, &now, sizeof(now));
}

void FireHostSharedTimerOnUiThread() noexcept {
    if (!g_timerDispatchReady.load(std::memory_order_acquire) || !g_getGuiFn || !g_cclTimerProcFn) {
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

    t_inVBlankTick = true;
    g_cclTimerProcFn(nullptr, WM_TIMER, timerId, GetTickCount());
    t_inVBlankTick = false;
}

LRESULT CALLBACK PacerWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == kWmVBlankTick) {
        // 必须等本拍彻底结束后再清零 g_tickQueued，杜绝高优先级 PostMessage 在本拍执行中再次入队
        struct TickQueuedGuard {
            ~TickQueuedGuard() noexcept {
                g_tickQueued.store(false, std::memory_order_release);
            }
        } queuedGuard;

        if (!t_inVBlankTick &&
            g_modEnabled.load(std::memory_order_acquire) &&
            g_fpsMode.load(std::memory_order_acquire) > 0) {
            const double t0 = QueryQpcSeconds();

            // Win32 中 Posted 消息（WM_APP）优先级高于 WM_PAINT：
            // 若 UI 线程仍有未消费的 WM_PAINT，优先让路给绘制，避免播放期间 WM_PAINT 饥饿堆积
            if ((HIWORD(GetQueueStatus(QS_PAINT)) & QS_PAINT) != 0 &&
                t_paintYieldStreak < kMaxPaintYieldStreak) {
                ++t_paintYieldStreak;
                ++t_winPaintYields;
                EvaluateAdaptiveLoadOnUiThread(t0);
                return 0;
            }
            t_paintYieldStreak = 0;

            // 失相门控：若上一帧 WM_PAINT 超时导致本拍排队延迟过大，直接丢弃这拍失相票据，
            // 等待下一个干净的硬件 VBlank，避免零间隔背靠背重绘锁死主线程
            const double postSec = g_tickPostQpc.load(std::memory_order_acquire);
            const double queueLag = (postSec > 0.0 && t0 >= postSec) ? (t0 - postSec) : 0.0;
            const double vblankPeriod = g_vblankPeriodSec.load(std::memory_order_relaxed);
            const double lateThreshold = (vblankPeriod * 0.35 > 0.0020) ? (vblankPeriod * 0.35) : 0.0020;
            if (queueLag > lateThreshold) {
                ++t_winLateEvents;
                EvaluateAdaptiveLoadOnUiThread(t0);
                if (t_lateDropStreak < kMaxLateDropStreak) {
                    ++t_lateDropStreak;
                    return 0;
                }
            } else {
                t_lateDropStreak = 0;
            }

            FireHostSharedTimerOnUiThread();
            const double t1 = QueryQpcSeconds();
            const double dt = t1 - t0;

            // 自适应耗时退避：若单拍定时派发本身超过当前帧预算 50%，跳过后续若干 VBlank 给 WM_PAINT 留余量
            const double budget = g_frameBudgetSec.load(std::memory_order_relaxed);
            if (budget > 0.0 && dt > budget * 0.50) {
                const double ratio = dt / (budget * 0.50);
                uint32_t skip = static_cast<uint32_t>(std::ceil(ratio));
                skip = (skip > 1u) ? (skip - 1u) : 1u;
                if (skip > 4u) skip = 4u;
                uint32_t cur = g_backoffVBlanks.load(std::memory_order_relaxed);
                while (cur < skip &&
                       !g_backoffVBlanks.compare_exchange_weak(
                           cur, skip, std::memory_order_release, std::memory_order_relaxed)) {
                }
            }

            EvaluateAdaptiveLoadOnUiThread(t1);
        }
        return 0;
    }
    if (msg == kWmDestroyPacer) {
        if (g_pacerHwnd.load(std::memory_order_acquire) == hwnd) {
            g_pacerHwnd.store(nullptr, std::memory_order_release);
        }
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == WM_NCDESTROY) {
        if (g_pacerHwnd.load(std::memory_order_acquire) == hwnd) {
            g_pacerHwnd.store(nullptr, std::memory_order_release);
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void EnsurePacerWindowOnUiThread() noexcept {
    if (g_pacerHwnd.load(std::memory_order_acquire) != nullptr) {
        return;
    }
    HMODULE inst = GetSelfModuleHandle();
    if (!g_pacerClassRegistered.load(std::memory_order_acquire)) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &PacerWndProc;
        wc.hInstance = inst;
        wc.lpszClassName = kPacerWndClass;
        if (RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
            g_pacerClassRegistered.store(true, std::memory_order_release);
        }
    }
    HWND hwnd = CreateWindowExW(
        0, kPacerWndClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, inst, nullptr);
    if (hwnd) {
        g_uiThreadId.store(GetCurrentThreadId(), std::memory_order_release);
        g_pacerHwnd.store(hwnd, std::memory_order_release);
    }
}

DWORD WINAPI DwmPacerThreadProc(LPVOID) {
    double cachedHz = QueryDwmRefreshHz();
    uint64_t vblankCount = 0;
    uint64_t nextHzRefresh = 120;
    uint32_t vblanksSincePost = 0;

    while (g_pacerStopEvent && WaitForSingleObject(g_pacerStopEvent, 0) == WAIT_TIMEOUT) {
        const int mode = g_fpsMode.load(std::memory_order_acquire);
        if (!g_modEnabled.load(std::memory_order_acquire) || mode <= 0) {
            break;
        }

        const HRESULT hr = g_dwmFlushFn ? g_dwmFlushFn() : E_FAIL;
        if (FAILED(hr)) {
            // DWM 暂时不可用（如远程桌面/锁屏），安全退让避免空转
            if (WaitForSingleObject(g_pacerStopEvent, 16) != WAIT_TIMEOUT) {
                break;
            }
            continue;
        }

        if (WaitForSingleObject(g_pacerStopEvent, 0) != WAIT_TIMEOUT) {
            break;
        }

        ++vblankCount;
        if (vblankCount >= nextHzRefresh) {
            cachedHz = QueryDwmRefreshHz();
            nextHzRefresh = vblankCount + static_cast<uint64_t>(cachedHz >= 24.0 ? cachedHz : 60.0);
        }

        const double effectiveHz = (cachedHz >= 24.0) ? cachedHz : 60.0;
        const uint32_t baseDiv = ComputeVBlankDivisor(mode, effectiveHz);
        const uint32_t maxDiv = ComputeMaxAdaptiveDivisor(baseDiv, effectiveHz);
        const uint32_t extraDiv = g_adaptiveExtraDiv.load(std::memory_order_acquire);
        const uint32_t effDiv = (baseDiv + extraDiv < maxDiv) ? (baseDiv + extraDiv) : maxDiv;

        g_baseDivisor.store(baseDiv, std::memory_order_relaxed);
        g_maxDivisor.store(maxDiv, std::memory_order_relaxed);
        g_vblankPeriodSec.store(1.0 / effectiveHz, std::memory_order_relaxed);
        g_frameBudgetSec.store(static_cast<double>(effDiv) / effectiveHz, std::memory_order_relaxed);

        // 连续计数而非取模，确保自适应分频升降档时不会产生半拍相位跳变
        ++vblanksSincePost;
        if (vblanksSincePost < effDiv) {
            continue;
        }

        // 若上一拍触发了自适应耗时退避，跳过本拍 VBlank 让 UI 线程排空 WM_PAINT
        uint32_t backoff = g_backoffVBlanks.load(std::memory_order_acquire);
        while (backoff > 0) {
            if (g_backoffVBlanks.compare_exchange_weak(
                    backoff, backoff - 1u, std::memory_order_acq_rel, std::memory_order_acquire)) {
                break;
            }
        }
        if (backoff > 0) {
            vblanksSincePost = 0;
            continue;
        }

        HWND hwnd = g_pacerHwnd.load(std::memory_order_acquire);
        if (!hwnd || !IsWindow(hwnd)) {
            continue;
        }

        // 严格单帧合并投递：UI 线程繁忙时绝不堆积消息队列
        if (!g_tickQueued.exchange(true, std::memory_order_acq_rel)) {
            vblanksSincePost = 0;
            g_tickPostQpc.store(QueryQpcSeconds(), std::memory_order_release);
            if (!PostMessageW(hwnd, kWmVBlankTick, 0, 0)) {
                g_tickQueued.store(false, std::memory_order_release);
            }
        }
    }

    g_pacerRunning.store(false, std::memory_order_release);
    g_tickQueued.store(false, std::memory_order_release);
    g_backoffVBlanks.store(0, std::memory_order_release);
    g_adaptiveExtraDiv.store(0, std::memory_order_release);
    g_tickPostQpc.store(0.0, std::memory_order_release);
    return 0;
}

void StartPacerThreadIfNeeded() noexcept {
    if (!g_timerDispatchReady.load(std::memory_order_acquire)) return;
    if (!ResolveDwmFunctions()) return;
    if (g_pacerHwnd.load(std::memory_order_acquire) == nullptr) return;

    AcquireSRWLockExclusive(&g_pacerLock);
    if (g_pacerThread != nullptr) {
        if (WaitForSingleObject(g_pacerThread, 0) == WAIT_OBJECT_0) {
            CloseHandle(g_pacerThread);
            g_pacerThread = nullptr;
        } else {
            ReleaseSRWLockExclusive(&g_pacerLock);
            return;
        }
    }
    if (!g_pacerStopEvent) {
        g_pacerStopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    } else {
        ResetEvent(g_pacerStopEvent);
    }
    if (g_pacerStopEvent) {
        g_tickQueued.store(false, std::memory_order_release);
        g_backoffVBlanks.store(0, std::memory_order_release);
        g_adaptiveExtraDiv.store(0, std::memory_order_release);
        g_tickPostQpc.store(0.0, std::memory_order_release);
        g_loadEpoch.fetch_add(1, std::memory_order_acq_rel);
        g_pacerRunning.store(true, std::memory_order_release);
        g_pacerThread = CreateThread(nullptr, 0, &DwmPacerThreadProc, nullptr, 0, nullptr);
        if (g_pacerThread) {
            SetThreadPriority(g_pacerThread, THREAD_PRIORITY_ABOVE_NORMAL);
        } else {
            g_pacerRunning.store(false, std::memory_order_release);
        }
    }
    ReleaseSRWLockExclusive(&g_pacerLock);
}

void StopPacerThread(bool closeEvent) noexcept {
    HANDLE threadToJoin = nullptr;
    AcquireSRWLockExclusive(&g_pacerLock);
    if (g_pacerStopEvent) {
        SetEvent(g_pacerStopEvent);
    }
    threadToJoin = g_pacerThread;
    g_pacerThread = nullptr;
    ReleaseSRWLockExclusive(&g_pacerLock);

    if (threadToJoin) {
        WaitForSingleObject(threadToJoin, 150);
        CloseHandle(threadToJoin);
    }

    g_pacerRunning.store(false, std::memory_order_release);
    g_tickQueued.store(false, std::memory_order_release);
    g_backoffVBlanks.store(0, std::memory_order_release);
    g_adaptiveExtraDiv.store(0, std::memory_order_release);
    g_tickPostQpc.store(0.0, std::memory_order_release);
    g_lastVBlankSec.store(0.0, std::memory_order_release);
    g_loadEpoch.fetch_add(1, std::memory_order_acq_rel);

    if (closeEvent) {
        AcquireSRWLockExclusive(&g_pacerLock);
        if (g_pacerStopEvent) {
            CloseHandle(g_pacerStopEvent);
            g_pacerStopEvent = nullptr;
        }
        ReleaseSRWLockExclusive(&g_pacerLock);
    }
}

void DetourD2DPresentOnTimer(void* scheduler) {
    ScopedHookCall guard(g_d2dOnTimerHook);
    auto origFn = g_d2dOnTimerHook.Next<D2DOnTimerFn>();
    if (!origFn) return;

    const int mode = g_fpsMode.load(std::memory_order_relaxed);
    if (!guard.ShouldRun() || mode <= 0 || !scheduler || !g_profileTimeIatSlot || !*g_profileTimeIatSlot) {
        origFn(scheduler);
        return;
    }

    // 首次在主 UI 线程创建隐藏消息窗并拉起 DWM VBlank 节拍线程
    if (g_pacerHwnd.load(std::memory_order_acquire) == nullptr) {
        EnsurePacerWindowOnUiThread();
    }
    if (!g_pacerRunning.load(std::memory_order_acquire)) {
        StartPacerThreadIfNeeded();
    }

    const double now = (*g_profileTimeIatSlot)();

    if (t_inVBlankTick) {
        // 硬件 DWM VBlank 驱动：严格 1:1 / 1:N 同步呈现，零相位漂移
        PresentAllPending(scheduler, now);
        g_lastVBlankSec.store(now, std::memory_order_release);
        return;
    }

    // 原生 Win32 WM_TIMER（7~22ms 抖动）：当 VBlank 节拍器健康运行时抑制异步插帧，避免破坏均匀帧步调
    if (g_pacerRunning.load(std::memory_order_acquire)) {
        const double lastVb = g_lastVBlankSec.load(std::memory_order_acquire);
        if (lastVb > 0.0 && (now - lastVb) < 0.050) {
            return;
        }
    }

    // 兜底路径（如模态菜单阻塞 PostMessage 超过 50ms，或无 DWM 环境）
    double lastPresent = 0.0;
    std::memcpy(&lastPresent, static_cast<const uint8_t*>(scheduler) + kSchedulerLastPresentOffset, sizeof(lastPresent));
    const bool dragging = g_dragBoost.load(std::memory_order_relaxed) &&
                          (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    if (dragging || now > lastPresent + 0.0155) {
        PresentAllPending(scheduler, now);
    }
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

// 计算给定 DPI 缩放因子下的最小逻辑像素整数量子 Q，使 Q * dpiScale 为精确物理像素整数：
// 100%/200%->1, 150%/250%->2 (2*1.5=3px), 125%/175%/225%->4 (4*1.25=5px, 4*1.75=7px)
uint32_t ComputeDpiScrollQuantum(float dpiScale) noexcept {
    if (!(dpiScale > 0.5f && dpiScale < 8.0f)) return 1u;
    for (uint32_t q = 1u; q <= 8u; ++q) {
        const double prod = static_cast<double>(q) * static_cast<double>(dpiScale);
        if (std::fabs(prod - std::round(prod)) < 1e-4) {
            return q;
        }
    }
    return 1u;
}

int32_t FloorToMultiple(int32_t v, int32_t q) noexcept {
    int32_t r = v % q;
    if (r < 0) r += q;
    return v - r;
}

int32_t CeilToMultiple(int32_t v, int32_t q) noexcept {
    int32_t r = v % q;
    if (r < 0) r += q;
    return (r == 0) ? v : (v + (q - r));
}

void InvalidateWindowRect(void* rt, const RectI32& r) noexcept {
    if (!rt || r.right <= r.left || r.bottom <= r.top) return;
    auto* rtBase = static_cast<uint8_t*>(rt);
    void* win = *reinterpret_cast<void**>(rtBase + g_scrollWinPtrOff.load(std::memory_order_acquire));
    if (!win) return;
    void* winIface = static_cast<uint8_t*>(win) + g_scrollWinIfaceOff.load(std::memory_order_acquire);
    auto* vt = *reinterpret_cast<uint8_t* const*>(winIface);
    if (!vt) return;
    using InvalidateFn = void (*)(void*, const RectI32*);
    auto fn = *reinterpret_cast<InvalidateFn const*>(vt + kWinIfaceInvalidateVtableOffset);
    if (fn) {
        fn(winIface, &r);
    }
}

// 根治 cclgui.dll::D2DWindowRenderTarget::scroll 在 125%/150%/175% 小数 DPI 下的全屏失效退化：
// 将滚动矩形向内收缩 1~3px 对齐到物理像素整格走 0.05ms GPU CopyFromRenderTarget 快路径，
// 并精确补发外沿 U \ C 的至多 4 条 1~3px 窄边失效，零伪影零残影
void* DetourD2DScroll(void* rt, const RectI32* rect, const PointI32* delta) {
    ScopedHookCall guard(g_d2dScrollHook);
    auto origFn = g_d2dScrollHook.Next<D2DScrollFn>();
    if (!origFn) return nullptr;

    if (!guard.ShouldRun() || !rt || !rect || !delta) {
        return origFn(rt, rect, delta);
    }

    auto* rtBase = static_cast<uint8_t*>(rt);
    if (*reinterpret_cast<void* const*>(rtBase + kRtRenderTargetHandleOffset) == nullptr) {
        return origFn(rt, rect, delta);
    }

    void* dpiIface = rtBase + g_scrollDpiIfaceOff.load(std::memory_order_acquire);
    auto* dpiVt = *reinterpret_cast<uint8_t* const*>(dpiIface);
    if (!dpiVt) {
        return origFn(rt, rect, delta);
    }
    using GetDpiScaleFn = float (*)(void*);
    auto getDpiFn = *reinterpret_cast<GetDpiScaleFn const*>(dpiVt + kDpiIfaceGetScaleVtableOffset);
    if (!getDpiFn) {
        return origFn(rt, rect, delta);
    }

    const float dpiScale = getDpiFn(dpiIface);
    const uint32_t qU32 = ComputeDpiScrollQuantum(dpiScale);
    g_scrollDpiQuantum.store(qU32, std::memory_order_release);

    if (qU32 <= 1u) {
        return origFn(rt, rect, delta);
    }

    const int32_t q = static_cast<int32_t>(qU32);
    const int32_t dx = delta->x;
    const int32_t dy = delta->y;
    if ((dx == 0 && dy == 0) || (dx % q) != 0 || (dy % q) != 0) {
        return origFn(rt, rect, delta);
    }

    const RectI32 orig = *rect;
    const RectI32 inner = {
        CeilToMultiple(orig.left, q),
        CeilToMultiple(orig.top, q),
        FloorToMultiple(orig.right, q),
        FloorToMultiple(orig.bottom, q),
    };

    const bool trimmed =
        (inner.left != orig.left) || (inner.top != orig.top) ||
        (inner.right != orig.right) || (inner.bottom != orig.bottom);
    if (!trimmed) {
        return origFn(rt, rect, delta);
    }

    const int32_t absDx = dx < 0 ? -dx : dx;
    const int32_t absDy = dy < 0 ? -dy : dy;
    if (inner.right - inner.left <= absDx || inner.bottom - inner.top <= absDy) {
        return origFn(rt, rect, delta);
    }

    void* ret = origFn(rt, &inner, delta);

    // 精确补失效 U \ C（最多 4 条互不重叠的 1~3px 边缘窄条）
    const int32_t uL = (orig.left < orig.left + dx) ? orig.left : (orig.left + dx);
    const int32_t uR = (orig.right > orig.right + dx) ? orig.right : (orig.right + dx);
    const int32_t uT = (orig.top < orig.top + dy) ? orig.top : (orig.top + dy);
    const int32_t uB = (orig.bottom > orig.bottom + dy) ? orig.bottom : (orig.bottom + dy);

    const int32_t cL = (inner.left < inner.left + dx) ? inner.left : (inner.left + dx);
    const int32_t cR = (inner.right > inner.right + dx) ? inner.right : (inner.right + dx);
    const int32_t cT = (inner.top < inner.top + dy) ? inner.top : (inner.top + dy);
    const int32_t cB = (inner.bottom > inner.bottom + dy) ? inner.bottom : (inner.bottom + dy);

    if (cT > uT) InvalidateWindowRect(rt, {uL, uT, uR, cT});
    if (cB < uB) InvalidateWindowRect(rt, {uL, cB, uR, uB});
    if (cL > uL) InvalidateWindowRect(rt, {uL, cT, cL, cB});
    if (cR < uR) InvalidateWindowRect(rt, {cR, cT, uR, cB});
    return ret;
}

// 配合小数 DPI 硬件滚屏：仅在平滑滚动（smoothScroll != 0，如自动滚动与水平滚轮）且 DPI 量子 Q > 1 时，
// 将水平时间偏移步长向零对齐到 Q 逻辑像素整数倍（150% DPI 为 2px = 3 物理像素），
// 消除 1px 奇数步长触发的全屏失效重绘；页翻、回到开头、缩放与定位全部原样直通
void* DetourSetTimeOffset(void* ctx, TimePosition* newPos, char smoothScroll) {
    ScopedHookCall guard(g_setTimeOffsetHook);
    auto origFn = g_setTimeOffsetHook.Next<SetTimeOffsetFn>();
    if (!origFn) return nullptr;

    if (!guard.ShouldRun() || smoothScroll == 0 || !ctx || !newPos) {
        return origFn(ctx, newPos, smoothScroll);
    }

    const int32_t q = static_cast<int32_t>(g_scrollDpiQuantum.load(std::memory_order_acquire));
    if (q <= 1) {
        return origFn(ctx, newPos, smoothScroll);
    }

    const auto* ctxBase = static_cast<const uint8_t*>(ctx);
    const int32_t ctxFmt = *reinterpret_cast<const int32_t*>(ctxBase + g_ctxFormatOff.load(std::memory_order_acquire));
    if (newPos->format != ctxFmt) {
        return origFn(ctx, newPos, smoothScroll);
    }

    double timePerPx = 0.0;
    double oldOffset = 0.0;
    double minOffset = 0.0;
    std::memcpy(&timePerPx, ctxBase + g_ctxTimePerPxOff.load(std::memory_order_acquire), sizeof(timePerPx));
    std::memcpy(&oldOffset, ctxBase + g_ctxTimeOffsetOff.load(std::memory_order_acquire), sizeof(oldOffset));
    std::memcpy(&minOffset, ctxBase + g_ctxMinOffsetOff.load(std::memory_order_acquire), sizeof(minOffset));

    if (!(timePerPx > 0.0)) {
        return origFn(ctx, newPos, smoothScroll);
    }

    // 滚动到起点边界时始终直通，保证精确归零
    if (newPos->value <= minOffset + timePerPx * 0.5) {
        return origFn(ctx, newPos, smoothScroll);
    }

    const double deltaPx = (newPos->value - oldOffset) / timePerPx;
    if (std::fabs(deltaPx) > 2000.0) {
        return origFn(ctx, newPos, smoothScroll);
    }

    const int32_t rawStep = static_cast<int32_t>(std::llround(deltaPx));
    const int32_t absStep = rawStep < 0 ? -rawStep : rawStep;
    if (absStep < q) {
        return nullptr; // 累积到 Q 逻辑像素（精确物理像素整数）再一次性 GPU 滚屏
    }

    if ((rawStep % q) != 0) {
        const int32_t alignedStep = (rawStep / q) * q;
        TimePosition aligned = *newPos;
        aligned.value = oldOffset + static_cast<double>(alignedStep) * timePerPx;
        return origFn(ctx, &aligned, smoothScroll);
    }

    return origFn(ctx, newPos, smoothScroll);
}

class SmoothRenderMod final : public IMod {
public:
    const char* Id() const noexcept override { return "smooth-render"; }
    const char* DisplayName() const noexcept override { return "Smooth Render (VBlank Paced)"; }
    int Priority() const noexcept override { return 70; }

    ModActivationResult Activate(const ModContext& ctx) override {
        ModActivationResult res{};
        res.abiChecksTotal = 13;
        if (!ctx.cclGuiPe || !ctx.cclGuiPe->base) {
            res.status = ModHealthStatus::Skipped;
            res.detail = "cclgui.dll unavailable";
            return res;
        }

        const auto& guiPe = *ctx.cclGuiPe;

        // 1. D2DPresentScheduler::onTimer（VBlank 帧步调同步入口）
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

        // 2. 只读探针解析共享定时器派发入口（不修改 Win32 SetTimer，完全由 DWM VBlank 驱动）
        bool timerProbeReady = false;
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
                g_timerDispatchReady.store(true, std::memory_order_release);
                timerProbeReady = true;
            }
        }

        // 3. 拖拽/模态消息泵去 Sleep(10ms) 阻塞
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

        // 4. 小数 DPI（125%/150%/175%）硬件滚屏矩形对齐修复（cclgui.dll::D2DWindowRenderTarget::scroll）
        bool d2dScrollReady = false;
        uint8_t* scrollAddr = SignatureResolver::ResolvePattern(guiPe, kPatD2DScroll);
        if (scrollAddr) {
            const auto pDpi = SignatureResolver::VerifyAbiProbe(guiPe, scrollAddr, kProbeD2DScrollDpiIface);
            const auto pWin = SignatureResolver::VerifyAbiProbe(guiPe, scrollAddr, kProbeD2DScrollWinPtr);
            const auto pInv = SignatureResolver::VerifyAbiProbe(guiPe, scrollAddr, kProbeD2DScrollInvalidate);
            if (pDpi.ok) ++res.abiChecksPassed;
            if (pWin.ok) ++res.abiChecksPassed;
            if (pInv.ok) ++res.abiChecksPassed;
            if (pDpi.ok && pWin.ok && pInv.ok) {
                g_scrollDpiIfaceOff.store(static_cast<size_t>(pDpi.extractedValue), std::memory_order_release);
                g_scrollWinPtrOff.store(static_cast<size_t>(pWin.extractedValue), std::memory_order_release);
                g_scrollWinIfaceOff.store(static_cast<size_t>(pInv.extractedValue), std::memory_order_release);
                if (HookRegistry::RegisterHook(
                        Id(), "cclgui.d2dScroll", scrollAddr,
                        reinterpret_cast<void*>(&DetourD2DScroll),
                        g_d2dScrollHook, HookPolicy::Exclusive, false)) {
                    d2dScrollReady = true;
                    ++res.installedHooks;
                }
            }
        }

        // 5. 自动滚动物理像素步长量化（Studio Pro.exe::TimeLineContext::setTimeOffset）
        bool scrollStepReady = false;
        if (ctx.hostPe && ctx.hostPe->base && d2dScrollReady) {
            const auto& hostPe = *ctx.hostPe;
            uint8_t* setOffAddr = SignatureResolver::ResolvePattern(hostPe, kPatTimeLineSetTimeOffset);
            if (setOffAddr) {
                const auto pFmt = SignatureResolver::VerifyAbiProbe(hostPe, setOffAddr, kProbeTimeOffsetFormat);
                const auto pMin = SignatureResolver::VerifyAbiProbe(hostPe, setOffAddr, kProbeTimeOffsetMin);
                const auto pPerPx = SignatureResolver::VerifyAbiProbe(hostPe, setOffAddr, kProbeTimeOffsetPerPx);
                const auto pCur = SignatureResolver::VerifyAbiProbe(hostPe, setOffAddr, kProbeTimeOffsetCur);
                if (pFmt.ok) ++res.abiChecksPassed;
                if (pMin.ok) ++res.abiChecksPassed;
                if (pPerPx.ok) ++res.abiChecksPassed;
                if (pCur.ok) ++res.abiChecksPassed;
                if (pFmt.ok && pMin.ok && pPerPx.ok && pCur.ok) {
                    g_ctxFormatOff.store(static_cast<size_t>(pFmt.extractedValue), std::memory_order_release);
                    g_ctxMinOffsetOff.store(static_cast<size_t>(pMin.extractedValue), std::memory_order_release);
                    g_ctxTimePerPxOff.store(static_cast<size_t>(pPerPx.extractedValue), std::memory_order_release);
                    g_ctxTimeOffsetOff.store(static_cast<size_t>(pCur.extractedValue), std::memory_order_release);
                    if (HookRegistry::RegisterHook(
                            Id(), "host.timeLineSetTimeOffset", setOffAddr,
                            reinterpret_cast<void*>(&DetourSetTimeOffset),
                            g_setTimeOffsetHook, HookPolicy::Exclusive, false)) {
                        scrollStepReady = true;
                        ++res.installedHooks;
                    }
                }
            }
        }

        const bool dwmReady = ResolveDwmFunctions();
        if (res.installedHooks == 0) {
            res.status = ModHealthStatus::Skipped;
            res.detail = "no cclgui smooth-render signatures matched";
            return res;
        }

        res.status = (onTimerReady && timerProbeReady && pumpReady && dwmReady && d2dScrollReady && scrollStepReady)
            ? ModHealthStatus::Active
            : ModHealthStatus::Degraded;
        std::ostringstream oss;
        oss << "onTimer=" << (onTimerReady ? 1 : 0)
            << ", timerProbe=" << (timerProbeReady ? 1 : 0)
            << ", dwmVBlank=" << (dwmReady ? 1 : 0)
            << ", dragPump=" << (pumpReady ? 1 : 0)
            << ", dpiGpuScroll=" << ((d2dScrollReady && scrollStepReady) ? 1 : 0)
            << ", hz=" << static_cast<int>(std::lround(QueryDwmRefreshHz()));
        res.detail = oss.str();
        return res;
    }

    void OnStateChanged(const StateSnapshot& state) override {
        const bool modOn = IsEnabledInState(state);
        // 兼容旧档位 4（无上限）自动映射为 2（显示器原生 1:1 满刷同步）；默认采用 3（高刷屏 1:2 半刷同步）
        int rawMode = modOn ? state.GetInt("smooth_render_fps_mode", 0, 4, 3) : 0;
        if (rawMode == 4) rawMode = 2;
        const bool dragBoost = modOn && state.GetBool("smooth_drag_boost", true);
        const bool dpiScrollFix = modOn && (rawMode > 0 || dragBoost);

        g_modEnabled.store(modOn, std::memory_order_release);
        g_fpsMode.store(rawMode, std::memory_order_release);
        g_dragBoost.store(dragBoost, std::memory_order_release);
        g_backoffVBlanks.store(0, std::memory_order_release);
        g_adaptiveExtraDiv.store(0, std::memory_order_release);
        g_tickPostQpc.store(0.0, std::memory_order_release);
        g_loadEpoch.fetch_add(1, std::memory_order_acq_rel);

        if (g_d2dOnTimerHook.IsRegistered()) {
            HookRegistry::SetHookEnabled(g_d2dOnTimerHook, rawMode > 0);
        }
        if (g_pumpSleepHook.IsRegistered()) {
            HookRegistry::SetHookEnabled(g_pumpSleepHook, rawMode > 0 && dragBoost);
        }
        if (g_d2dScrollHook.IsRegistered()) {
            HookRegistry::SetHookEnabled(g_d2dScrollHook, dpiScrollFix);
        }
        if (g_setTimeOffsetHook.IsRegistered()) {
            HookRegistry::SetHookEnabled(g_setTimeOffsetHook, dpiScrollFix);
        }

        if (rawMode > 0) {
            if (g_pacerHwnd.load(std::memory_order_acquire) != nullptr) {
                StartPacerThreadIfNeeded();
            }
        } else {
            StopPacerThread(false);
        }
    }

    void OnPostDisable(bool isProcessTerminating) override {
        g_modEnabled.store(false, std::memory_order_release);
        g_fpsMode.store(0, std::memory_order_release);
        g_dragBoost.store(false, std::memory_order_release);

        if (!isProcessTerminating) {
            StopPacerThread(true);
            HWND hwnd = g_pacerHwnd.exchange(nullptr, std::memory_order_acq_rel);
            if (hwnd && IsWindow(hwnd)) {
                if (GetCurrentThreadId() == g_uiThreadId.load(std::memory_order_acquire)) {
                    DestroyWindow(hwnd);
                } else {
                    PostMessageW(hwnd, kWmDestroyPacer, 0, 0);
                }
            }
        }

        g_timerDispatchReady.store(false, std::memory_order_release);
        g_profileTimeIatSlot = nullptr;
        g_rawD2DPresentFn = nullptr;
        g_getGuiFn = nullptr;
        g_cclTimerProcFn = nullptr;
    }
};

} // namespace

} // namespace somf::mods::smooth_render

SOMF_REGISTER_MOD(somf::mods::smooth_render::SmoothRenderMod)
