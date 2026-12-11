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

constexpr size_t kSchedulerRtArrayOffset = 0x10;
constexpr size_t kSchedulerRtCountOffset = 0x18;
constexpr size_t kSchedulerLastPresentOffset = 0x28;
constexpr size_t kTimerIfaceOffset = 0x30;
constexpr size_t kRtPendingPresentOffset = 0x88;

constexpr UINT kWmVBlankTick = WM_APP + 0x41;
constexpr UINT kWmDestroyPacer = WM_APP + 0x42;
constexpr wchar_t kPacerWndClass[] = L"SomfSmoothVBlankPacerWnd";

using D2DOnTimerFn = void (*)(void*);
using D2DPresentFn = void (*)(void*);
using PumpAndSleepFn = bool (*)(void*, bool);
using ProfileTimeFn = double (*)();
using GetGuiFn = void* (*)();
using DwmFlushFn = HRESULT (WINAPI*)();
using DwmGetTimingFn = HRESULT (WINAPI*)(HWND, DWM_TIMING_INFO*);

HookHandle g_d2dOnTimerHook;
HookHandle g_pumpSleepHook;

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

class SmoothRenderMod final : public IMod {
public:
    const char* Id() const noexcept override { return "smooth-render"; }
    const char* DisplayName() const noexcept override { return "Smooth Render (VBlank Paced)"; }
    int Priority() const noexcept override { return 70; }

    ModActivationResult Activate(const ModContext& ctx) override {
        ModActivationResult res{};
        res.abiChecksTotal = 6;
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

        const bool dwmReady = ResolveDwmFunctions();
        if (res.installedHooks == 0) {
            res.status = ModHealthStatus::Skipped;
            res.detail = "no cclgui smooth-render signatures matched";
            return res;
        }

        res.status = (onTimerReady && timerProbeReady && pumpReady && dwmReady)
            ? ModHealthStatus::Active
            : ModHealthStatus::Degraded;
        std::ostringstream oss;
        oss << "onTimer=" << (onTimerReady ? 1 : 0)
            << ", timerProbe=" << (timerProbeReady ? 1 : 0)
            << ", dwmVBlank=" << (dwmReady ? 1 : 0)
            << ", dragPump=" << (pumpReady ? 1 : 0)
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
