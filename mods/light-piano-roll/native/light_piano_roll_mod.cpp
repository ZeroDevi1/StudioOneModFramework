#include "somf/mod_api.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <sstream>

namespace somf::mods::light_piano_roll {

namespace {

// AOB 签名定义
constexpr BytePattern kPatDrawGrid = {
    "lightRoll.drawGrid", 0x10D2650,
    "48 8B C4 48 89 58 20 48 89 50 10 55 56 57 41 54 41 55 41 56 41 57 "
    "48 8D 68 B9 48 81 EC 00 01 00 00 0F 29 70 B8 0F 29 78 A8 "
    "41 8B D9 49 8B F0 4C 8B E2 4C 8B F1 48 8B 39 33 D2 FF 97 B0 00 00 00"
};

constexpr BytePattern kPatDrawMusicBg = {
    "lightRoll.drawMusicBg", 0x10BC280,
    "48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 4C 89 74 24 20 55 48 8B EC 48 83 EC 60 "
    "48 8B FA 48 8B F1 48 8B 0A 48 8B 01 4C 8B 48 78 48 8B 42 20 "
    "44 8B 00 45 33 F6 44 89 75 E0 C7 45 E4 00 00 00"
};

constexpr BytePattern kPatDrawVertGrid = {
    "lightRoll.drawVertGrid", 0x10E12A0,
    "48 89 5C 24 08 57 48 83 EC 20 48 81 C1 E0 00 00 00 48 8B DA 48 8B 01 FF 50 18 "
    "33 D2 48 8D 78 40 48 8B 40 40 48 8B CF FF 90 98 00 00 00 "
    "48 85 C0 75 0E 48 8B 07 33 D2 48 8B CF FF 90 98 00 00 00"
};

constexpr BytePattern kPatUpdateCursorColor = {
    "lightRoll.updateCursorColor", 0x1045D20,
    "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 40 "
    "48 8B D9 48 8B 41 50 48 8B 88 E8 02 00 00 48 83 BB 00 01 00 00 00 "
    "0F 84 ?? ?? ?? ?? 48 85 C9 0F 84 ?? ?? ?? ?? 48 8B 01 FF 90 A8 00"
};

constexpr BytePattern kPatCursorSpriteSetColor = {
    "lightRoll.cursorSpriteSetColor", 0x1482910,
    "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 30 "
    "4C 8B F2 48 8B D9 48 8B 49 38 48 85 C9 0F 84 ?? ?? ?? ?? "
    "48 8B 01 FF 50 28 48 8D 78 F0 33 ED 48 85 C0 48 0F 44 FD"
};

constexpr BytePattern kPatCursorSpriteCreateInner = {
    "lightRoll.cursorSpriteCreateInner", 0x1482610,
    "48 89 5C 24 18 56 57 41 56 48 83 EC 50 "
    "4C 8B F1 48 83 79 38 00 0F 85 ?? ?? ?? ?? "
    "48 8B 01 FF 90 B0 00 00 00"
};

constexpr BytePattern kPatCursorSpriteGetRect = {
    "lightRoll.cursorSpriteGetRect", 0x14828C0,
    "48 89 5C 24 08 57 48 83 EC 20 48 8B 41 30 "
    "48 8B D9 48 8B FA 48 8B 48 38 48 8B 01 FF 50 38 "
    "8B 4B 40 44 8B 43 44"
};

// ABI 偏移契约探针（验证关键结构偏移而非仅匹配函数序言）
constexpr AbiOffsetProbe kProbeDrawContextPalette = {
    "drawContext.palettePtr(+0x20)",
    "48 8B 42 ?? 44 8B 00",
    0x80, 3, 1, false, 0x20, true, 0, 0
};

constexpr AbiOffsetProbe kProbeCursorRecorderOff = {
    "hostContext.recorder(+0x2E8)",
    "48 8B 88 ?? ?? ?? ?? 48 83 BB",
    0x60, 3, 4, false, 0x2E8, true, 0, 0
};

constexpr AbiOffsetProbe kProbeCursorSpriteOff = {
    "timeLineView.cursorSprite(+0x100)",
    "48 83 BB ?? ?? ?? ?? 00 0F 84",
    0x60, 3, 4, false, 0x100, true, 0, 0
};

constexpr AbiOffsetProbe kProbeIsRecordingSlot = {
    "recorder.isRecording(+0xA8)",
    "48 8B 01 FF 90 ?? ?? ?? ??",
    0x80, 5, 4, false, 0xA8, true, 0, 0
};

constexpr AbiOffsetProbe kProbeCursorSpriteColorField = {
    "cursorSprite.brushColor(+0x1C)",
    "8B 57 ?? 44 8B C2",
    0x80, 2, 1, false, 0x1C, true, 0, 0
};

constexpr AbiOffsetProbe kProbeCursorSpriteOwnerOff = {
    "cursorSprite.owner(+0x30)",
    "48 8B 41 ?? 48 8B D9",
    0x30, 3, 1, false, 0x30, true, 0, 0
};

constexpr AbiOffsetProbe kProbeCursorSpriteWidthOff = {
    "cursorSprite.width(+0x40)",
    "8B 4B ?? 44 8B 43",
    0x40, 2, 1, false, 0x40, true, 0, 0
};

// 调色板与播放线布局常量（由上述 ABI 探针与动态虚表定位印证）
constexpr size_t kMusicTimeLineLoadPaletteVtableOffset = 0x148;
constexpr size_t kMusicTimeLineSlot150VtableOffset = 0x150;
constexpr size_t kMusicTimeLineDrawBgVtableOffset = 0x158;
constexpr size_t kMusicTimeLineDrawVertGridVtableOffset = 0x160;
constexpr size_t kDrawContextPalettePtrOffset = 0x20;
constexpr size_t kMusicTimeLineActivePaletteOffset = 0x140;
constexpr size_t kMusicTimeLineInactivePaletteOffset = 0x174;
constexpr size_t kMusicTimeLineBackgroundPaletteOffset = 0x1A8;
constexpr size_t kMusicTimeLineActiveLoopPaletteOffset = 0x1DC;
constexpr size_t kMusicTimeLineInactiveLoopPaletteOffset = 0x210;
constexpr size_t kMusicTimeLinePaletteSize = 0x34;
constexpr size_t kPaletteBlackKeyColorOffset = 0x00;
constexpr size_t kPaletteWhiteKeyColorOffset = 0x04;
constexpr size_t kPaletteGridThickColorOffset = 0x0C;
constexpr size_t kPaletteGridThick2ColorOffset = 0x18;
constexpr size_t kPaletteGridNormalColorOffset = 0x24;

constexpr size_t kTimeLineViewHostContextOffset = 0x50;
constexpr size_t kHostContextRecorderOffset = 0x2E8;
constexpr size_t kRecorderIsRecordingVtableOffset = 0xA8;
constexpr size_t kTimeLineViewCursorSpriteOffset = 0x100;
constexpr size_t kTimeLineViewAuxCursorSpriteOffset = 0x108;
constexpr size_t kCursorSpriteOwnerOffset = 0x30;
constexpr size_t kCursorSpriteInnerOffset = 0x38;
constexpr size_t kCursorSpriteWidthOffset = 0x40;
constexpr size_t kCursorSpriteUpdateRectVtableOffset = 0x90;
constexpr size_t kCursorSpriteGetHolderVtableOffset = 0x28;
constexpr size_t kCursorSpriteBrushColorOffset = 0x1C;
constexpr int32_t kNativeCursorWidth = 1;
constexpr int32_t kLightCursorWidth = 2;

using DrawGridFn = void (*)(void*, void*, const void*, uint32_t, uint64_t, uint64_t, uint64_t);
using DrawMusicTimeLineFn = void (*)(void*, void*);
using UpdateCursorColorFn = void (*)(void*);
using CursorSpriteSetColorFn = void (*)(void*, const uint32_t*);
using CursorSpriteCreateInnerFn = void (*)(void*);

enum class LightPaletteKind : uint8_t {
    kNone = 0,
    kActive,
    kActiveLoop,
    kInactive,
    kInactiveLoop,
    kOutside,
};

enum class CursorThemeState : uint8_t {
    kNative = 0,      // 未修改过光标色，或已彻底恢复原生色
    kDarkApplied = 1, // 浅色主题下已将播放线设为深炭黑
    kRestoring = 2,   // 切回默认主题/关闭 Mod 后的短暂恢复窗口：恢复全部可见视图后立即物理脱钩
};

// 仅同步事件内部的 4 套调色板；+0x1A8 仅供事件外深色空白画布绘制竖向网格线（0x10E1310），必须保留宿主原色
constexpr size_t kMusicTimeLinePaletteCount = 4;
constexpr size_t kMusicTimeLinePaletteOffsets[kMusicTimeLinePaletteCount] = {
    kMusicTimeLineActivePaletteOffset,
    kMusicTimeLineInactivePaletteOffset,
    kMusicTimeLineActiveLoopPaletteOffset,
    kMusicTimeLineInactiveLoopPaletteOffset,
};

constexpr size_t kMaxTrackedMusicVtables = 4;

struct PaletteColorBackup {
    uint32_t colors[kMusicTimeLinePaletteCount][5] = {};
    bool valid = false;
};

HookHandle g_drawMusicBgHook;
HookHandle g_drawGridHook;
HookHandle g_updateCursorHook;
HookHandle g_cursorCreateHook;
HookHandle g_cursorSetColorHook;
CursorSpriteSetColorFn g_rawCursorSetColorFn = nullptr;
UpdateCursorColorFn g_rawUpdateCursorFn = nullptr;

std::atomic<int> g_pianoRollTheme{0};
std::atomic<uintptr_t> g_musicTimeLineVtables[kMaxTrackedMusicVtables] = {};
std::atomic<uint8_t> g_cursorState{static_cast<uint8_t>(CursorThemeState::kNative)};
std::atomic<bool> g_cursorColorReadSafe{false};
std::atomic<bool> g_cursorOwnerSafe{false};
std::atomic<bool> g_cursorWidthSafe{false};
std::atomic<uint32_t> g_savedMainCursorColor{0};
std::atomic<uint32_t> g_savedAuxCursorColor{0};
std::atomic<uint32_t> g_restoreGen{0};
std::atomic<bool> g_restoreDetachScheduled{false};
std::atomic<bool> g_cursorSyncRepaintPending{false};
std::atomic<int> g_cursorSyncRetriesLeft{0};
PaletteColorBackup g_nativePaletteBackup{};

thread_local LightPaletteKind g_activeLightDrawKind = LightPaletteKind::kNone;
thread_local int g_activeLightDrawTheme = 0;

constexpr uint32_t MakeAbgr(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 0xFF) noexcept {
    return (static_cast<uint32_t>(a) << 24) |
           (static_cast<uint32_t>(b) << 16) |
           (static_cast<uint32_t>(g) << 8) |
           static_cast<uint32_t>(r);
}

constexpr uint32_t kDarkCursorColor = MakeAbgr(20, 24, 30);
constexpr uint32_t kFallbackLightAuxColor = MakeAbgr(220, 220, 220);

template <typename Fn>
Fn GetVtableMethod(void* obj, size_t offset) noexcept {
    auto* vtable = *reinterpret_cast<uint8_t* const*>(obj);
    return *reinterpret_cast<Fn const*>(vtable + offset);
}

uint32_t ReadU32(const uint8_t* src, size_t offset) noexcept {
    uint32_t v = 0;
    std::memcpy(&v, src + offset, sizeof(v));
    return v;
}

void WriteU32(uint8_t* dst, size_t offset, uint32_t value) noexcept {
    std::memcpy(dst + offset, &value, sizeof(value));
}

LightPaletteKind ClassifyMusicPalette(void* musicTimeLine, const uint8_t* palette) noexcept {
    if (!musicTimeLine || !palette) return LightPaletteKind::kOutside;
    const auto base = reinterpret_cast<uintptr_t>(musicTimeLine);
    const auto ptr = reinterpret_cast<uintptr_t>(palette);
    if (ptr < base) return LightPaletteKind::kOutside;
    switch (static_cast<size_t>(ptr - base)) {
        case kMusicTimeLineActivePaletteOffset: return LightPaletteKind::kActive;
        case kMusicTimeLineActiveLoopPaletteOffset: return LightPaletteKind::kActiveLoop;
        case kMusicTimeLineInactivePaletteOffset: return LightPaletteKind::kInactive;
        case kMusicTimeLineInactiveLoopPaletteOffset: return LightPaletteKind::kInactiveLoop;
        case kMusicTimeLineBackgroundPaletteOffset:
        default: return LightPaletteKind::kOutside;
    }
}

LightPaletteKind PaletteIndexToKind(size_t idx) noexcept {
    switch (idx) {
        case 0: return LightPaletteKind::kActive;
        case 1: return LightPaletteKind::kInactive;
        case 2: return LightPaletteKind::kActiveLoop;
        case 3: return LightPaletteKind::kInactiveLoop;
        default: return LightPaletteKind::kOutside;
    }
}

uint32_t ActiveBlackKeyColorForTheme(int theme) noexcept {
    if (theme == 2) return MakeAbgr(219, 213, 200);
    if (theme == 3) return MakeAbgr(214, 214, 214);
    return MakeAbgr(220, 220, 220);
}

bool IsAnyLightThemeBlackKeyColor(uint32_t c) noexcept {
    return c == MakeAbgr(220, 220, 220) ||
           c == MakeAbgr(219, 213, 200) ||
           c == MakeAbgr(214, 214, 214);
}

// 全部网格线均使用与浅色背景预混合好的不透明实色（alpha=0xFF），避免每帧上百条全高竖线触发 Alpha 混合慢路径
void ApplyLightThemeColors(uint8_t* palette, int theme, LightPaletteKind kind) noexcept {
    uint32_t blackRow = MakeAbgr(220, 220, 220);
    uint32_t whiteRow = MakeAbgr(242, 242, 242);
    uint32_t gridNormal = MakeAbgr(210, 210, 212);
    uint32_t gridBeat = MakeAbgr(178, 178, 182);
    uint32_t gridBar = MakeAbgr(118, 120, 126);

    if (theme == 2) {
        blackRow = MakeAbgr(219, 213, 200);
        whiteRow = MakeAbgr(239, 235, 226);
        gridNormal = MakeAbgr(209, 204, 194);
        gridBeat = MakeAbgr(180, 174, 162);
        gridBar = MakeAbgr(126, 120, 108);
    } else if (theme == 3) {
        blackRow = MakeAbgr(214, 214, 214);
        whiteRow = MakeAbgr(247, 247, 247);
        gridNormal = MakeAbgr(204, 204, 208);
        gridBeat = MakeAbgr(168, 168, 174);
        gridBar = MakeAbgr(104, 106, 112);
    }

    switch (kind) {
        case LightPaletteKind::kActive:
            break;
        case LightPaletteKind::kActiveLoop:
            if (theme == 2) {
                blackRow = MakeAbgr(213, 213, 209);
                whiteRow = MakeAbgr(234, 235, 232);
                gridNormal = MakeAbgr(204, 204, 200);
                gridBeat = MakeAbgr(176, 176, 172);
                gridBar = MakeAbgr(122, 124, 120);
            } else if (theme == 3) {
                blackRow = MakeAbgr(208, 216, 226);
                whiteRow = MakeAbgr(239, 245, 252);
                gridNormal = MakeAbgr(198, 206, 216);
                gridBeat = MakeAbgr(162, 174, 188);
                gridBar = MakeAbgr(104, 116, 132);
            } else {
                blackRow = MakeAbgr(213, 221, 232);
                whiteRow = MakeAbgr(235, 241, 248);
                gridNormal = MakeAbgr(204, 212, 222);
                gridBeat = MakeAbgr(172, 182, 196);
                gridBar = MakeAbgr(116, 128, 144);
            }
            break;
        case LightPaletteKind::kInactive:
            if (theme == 2) {
                blackRow = MakeAbgr(205, 200, 190);
                whiteRow = MakeAbgr(224, 220, 212);
                gridNormal = MakeAbgr(198, 193, 184);
                gridBeat = MakeAbgr(174, 169, 160);
                gridBar = MakeAbgr(130, 125, 116);
            } else {
                blackRow = MakeAbgr(206, 206, 206);
                whiteRow = MakeAbgr(226, 226, 226);
                gridNormal = MakeAbgr(198, 198, 200);
                gridBeat = MakeAbgr(172, 172, 176);
                gridBar = MakeAbgr(126, 128, 132);
            }
            break;
        case LightPaletteKind::kInactiveLoop:
            blackRow = MakeAbgr(200, 207, 216);
            whiteRow = MakeAbgr(220, 227, 236);
            gridNormal = MakeAbgr(192, 200, 210);
            gridBeat = MakeAbgr(166, 176, 188);
            gridBar = MakeAbgr(122, 132, 146);
            break;
        case LightPaletteKind::kOutside:
        case LightPaletteKind::kNone:
        default:
            return;
    }

    WriteU32(palette, kPaletteBlackKeyColorOffset, blackRow);
    WriteU32(palette, kPaletteWhiteKeyColorOffset, whiteRow);
    WriteU32(palette, kPaletteGridThickColorOffset, gridBeat);
    WriteU32(palette, kPaletteGridThick2ColorOffset, gridBar);
    WriteU32(palette, kPaletteGridNormalColorOffset, gridNormal);
}

uint32_t LightHorizontalLineBaseColor(int theme, LightPaletteKind kind) noexcept {
    switch (kind) {
        case LightPaletteKind::kActive:
            if (theme == 2) return MakeAbgr(200, 195, 185);
            if (theme == 3) return MakeAbgr(198, 198, 198);
            return MakeAbgr(204, 204, 204);
        case LightPaletteKind::kActiveLoop:
            return (theme == 2) ? MakeAbgr(194, 194, 191) : MakeAbgr(196, 202, 210);
        case LightPaletteKind::kInactive:
        case LightPaletteKind::kInactiveLoop:
            return (theme == 2) ? MakeAbgr(188, 184, 176) : MakeAbgr(190, 190, 190);
        case LightPaletteKind::kOutside:
        case LightPaletteKind::kNone:
        default:
            return (theme == 2) ? MakeAbgr(178, 175, 169) : MakeAbgr(178, 180, 184);
    }
}

void BackupNativePalettesIfNeeded(const uint8_t* musicTimeLineBase) noexcept {
    const uint32_t curActiveBlack = ReadU32(musicTimeLineBase + kMusicTimeLineActivePaletteOffset, kPaletteBlackKeyColorOffset);
    if (IsAnyLightThemeBlackKeyColor(curActiveBlack)) {
        return;
    }
    for (size_t i = 0; i < kMusicTimeLinePaletteCount; ++i) {
        const uint8_t* pal = musicTimeLineBase + kMusicTimeLinePaletteOffsets[i];
        g_nativePaletteBackup.colors[i][0] = ReadU32(pal, kPaletteBlackKeyColorOffset);
        g_nativePaletteBackup.colors[i][1] = ReadU32(pal, kPaletteWhiteKeyColorOffset);
        g_nativePaletteBackup.colors[i][2] = ReadU32(pal, kPaletteGridThickColorOffset);
        g_nativePaletteBackup.colors[i][3] = ReadU32(pal, kPaletteGridThick2ColorOffset);
        g_nativePaletteBackup.colors[i][4] = ReadU32(pal, kPaletteGridNormalColorOffset);
    }
    g_nativePaletteBackup.valid = true;
}

// 原地同步事件内部 4 套调色板的纯 POD 颜色槽位（不动线宽、Pen style 与事件外 +0x1A8 调色板）：
// 稳态热路径只需 1 次 4 字节整数比较，彻底省去每帧影子拷贝与全宿主 drawVertGrid Hook
bool SyncInPlaceLightPalettes(void* musicTimeLine, int theme) noexcept {
    if (!musicTimeLine || theme <= 0) return false;
    auto* base = static_cast<uint8_t*>(musicTimeLine);
    const uint32_t expectedBlack = ActiveBlackKeyColorForTheme(theme);
    const uint32_t curActiveBlack = ReadU32(base + kMusicTimeLineActivePaletteOffset, kPaletteBlackKeyColorOffset);
    if (curActiveBlack == expectedBlack) {
        return false; // 已是目标浅色主题，0 写入直接返回
    }
    BackupNativePalettesIfNeeded(base);
    for (size_t i = 0; i < kMusicTimeLinePaletteCount; ++i) {
        ApplyLightThemeColors(base + kMusicTimeLinePaletteOffsets[i], theme, PaletteIndexToKind(i));
    }
    return true;
}

void RestoreInPlaceNativePalettes(void* musicTimeLine) noexcept {
    if (!musicTimeLine || !g_nativePaletteBackup.valid) return;
    auto* base = static_cast<uint8_t*>(musicTimeLine);
    const uint32_t curActiveBlack = ReadU32(base + kMusicTimeLineActivePaletteOffset, kPaletteBlackKeyColorOffset);
    if (!IsAnyLightThemeBlackKeyColor(curActiveBlack)) {
        return; // 已是宿主原生色，避免重复写入
    }
    for (size_t i = 0; i < kMusicTimeLinePaletteCount; ++i) {
        uint8_t* pal = base + kMusicTimeLinePaletteOffsets[i];
        WriteU32(pal, kPaletteBlackKeyColorOffset, g_nativePaletteBackup.colors[i][0]);
        WriteU32(pal, kPaletteWhiteKeyColorOffset, g_nativePaletteBackup.colors[i][1]);
        WriteU32(pal, kPaletteGridThickColorOffset, g_nativePaletteBackup.colors[i][2]);
        WriteU32(pal, kPaletteGridThick2ColorOffset, g_nativePaletteBackup.colors[i][3]);
        WriteU32(pal, kPaletteGridNormalColorOffset, g_nativePaletteBackup.colors[i][4]);
    }
}

class ScopedLightDrawTag {
public:
    ScopedLightDrawTag(void* musicTimeLine, void* drawContext, int theme) noexcept
        : prevKind_(g_activeLightDrawKind), prevTheme_(g_activeLightDrawTheme) {
        if (!musicTimeLine || !drawContext || theme <= 0) return;
        const auto* orig = *reinterpret_cast<const uint8_t* const*>(
            static_cast<const uint8_t*>(drawContext) + kDrawContextPalettePtrOffset);
        g_activeLightDrawKind = ClassifyMusicPalette(musicTimeLine, orig);
        g_activeLightDrawTheme = theme;
    }

    ~ScopedLightDrawTag() noexcept {
        g_activeLightDrawKind = prevKind_;
        g_activeLightDrawTheme = prevTheme_;
    }

    ScopedLightDrawTag(const ScopedLightDrawTag&) = delete;
    ScopedLightDrawTag& operator=(const ScopedLightDrawTag&) = delete;

private:
    LightPaletteKind prevKind_ = LightPaletteKind::kNone;
    int prevTheme_ = 0;
};

void RegisterMusicTimeLineVtable(uintptr_t vt) noexcept {
    if (vt == 0) return;
    for (size_t i = 0; i < kMaxTrackedMusicVtables; ++i) {
        const uintptr_t existing = g_musicTimeLineVtables[i].load(std::memory_order_acquire);
        if (existing == vt) {
            return;
        }
        if (existing == 0) {
            uintptr_t expected = 0;
            if (g_musicTimeLineVtables[i].compare_exchange_strong(
                    expected, vt, std::memory_order_release, std::memory_order_acquire) ||
                expected == vt) {
                return;
            }
        }
    }
}

bool IsMusicTimeLineObject(void* obj) noexcept {
    if (!obj) return false;
    const uintptr_t vt = *reinterpret_cast<const uintptr_t*>(obj);
    if (vt == 0) return false;
    for (size_t i = 0; i < kMaxTrackedMusicVtables; ++i) {
        const uintptr_t known = g_musicTimeLineVtables[i].load(std::memory_order_acquire);
        if (known == 0) return false;
        if (known == vt) return true;
    }
    return false;
}

// 结合基类虚表的 {+0x148 loadPalette, +0x150, +0x160 drawVertGrid} 三个共有槽位，
// 在激活期一次性发现所有 MusicTimeLine 子类虚表（如钢琴卷帘实际使用的 0x1814520），
// 保证启动即开钢琴卷帘时首帧前就能在 CursorSprite 创建/设色阶段精确识别。
void DiscoverMusicTimeLineSubclassVtables(const PeModuleView& pe, uintptr_t baseVtable, const void* drawVertGridAddr) noexcept {
    if (!pe.rdataStart || !baseVtable || !drawVertGridAddr) return;
    const auto* rdataStart = pe.rdataStart;
    const auto* rdataEnd = pe.rdataStart + pe.rdataSize;
    const auto* basePtr = reinterpret_cast<const uint8_t*>(baseVtable);
    if (basePtr < rdataStart || basePtr + kMusicTimeLineDrawVertGridVtableOffset + 8 > rdataEnd) {
        return;
    }

    uintptr_t slot148 = 0;
    uintptr_t slot150 = 0;
    const uintptr_t slot160 = reinterpret_cast<uintptr_t>(drawVertGridAddr);
    std::memcpy(&slot148, basePtr + kMusicTimeLineLoadPaletteVtableOffset, sizeof(slot148));
    std::memcpy(&slot150, basePtr + kMusicTimeLineSlot150VtableOffset, sizeof(slot150));
    if (slot148 == 0 || slot150 == 0) return;

    const size_t minOff = kMusicTimeLineLoadPaletteVtableOffset;
    const size_t tailBytes = kMusicTimeLineDrawVertGridVtableOffset - kMusicTimeLineLoadPaletteVtableOffset + 8;
    for (size_t off = minOff; off + tailBytes <= pe.rdataSize; off += 8) {
        uintptr_t v148 = 0;
        uintptr_t v150 = 0;
        uintptr_t v160 = 0;
        std::memcpy(&v148, rdataStart + off, sizeof(v148));
        if (v148 != slot148) continue;
        std::memcpy(&v150, rdataStart + off + 8, sizeof(v150));
        if (v150 != slot150) continue;
        std::memcpy(&v160, rdataStart + off + 24, sizeof(v160));
        if (v160 != slot160) continue;
        const uintptr_t vt = reinterpret_cast<uintptr_t>(rdataStart + off - kMusicTimeLineLoadPaletteVtableOffset);
        RegisterMusicTimeLineVtable(vt);
    }
}

bool IsMusicPlayheadCursor(void* cursorSprite, void*& outOwner, bool& outIsAux) noexcept {
    if (!cursorSprite || !g_cursorOwnerSafe.load(std::memory_order_acquire)) {
        return false;
    }
    void* owner = *reinterpret_cast<void**>(
        static_cast<uint8_t*>(cursorSprite) + kCursorSpriteOwnerOffset);
    if (!IsMusicTimeLineObject(owner)) {
        return false;
    }
    auto* ownerBase = static_cast<uint8_t*>(owner);
    void* mainCursor = *reinterpret_cast<void**>(ownerBase + kTimeLineViewCursorSpriteOffset);
    void* auxCursor = *reinterpret_cast<void**>(ownerBase + kTimeLineViewAuxCursorSpriteOffset);
    if (cursorSprite == mainCursor) {
        outOwner = owner;
        outIsAux = false;
        return true;
    }
    if (cursorSprite == auxCursor) {
        outOwner = owner;
        outIsAux = true;
        return true;
    }
    return false;
}

void CallNativeCursorSetColor(void* cursorSprite, const uint32_t* color) noexcept {
    if (!cursorSprite || !color) return;
    CursorSpriteSetColorFn fn = g_cursorSetColorHook.IsEnabled()
        ? g_cursorSetColorHook.Next<CursorSpriteSetColorFn>()
        : g_rawCursorSetColorFn;
    if (fn) {
        fn(cursorSprite, color);
    }
}

bool SetCursorSpriteWidth(void* cursorSprite, int32_t desiredWidth) noexcept {
    if (!cursorSprite || !g_cursorWidthSafe.load(std::memory_order_acquire)) {
        return false;
    }
    auto* widthPtr = reinterpret_cast<int32_t*>(
        static_cast<uint8_t*>(cursorSprite) + kCursorSpriteWidthOffset);
    if (*widthPtr == desiredWidth) {
        return false;
    }
    *widthPtr = desiredWidth;
    void* inner = *reinterpret_cast<void**>(
        static_cast<uint8_t*>(cursorSprite) + kCursorSpriteInnerOffset);
    if (inner) {
        using UpdateRectFn = void (*)(void*);
        GetVtableMethod<UpdateRectFn>(cursorSprite, kCursorSpriteUpdateRectVtableOffset)(cursorSprite);
    }
    return true;
}

bool IsTimeLineRecording(void* timeLineView) noexcept {
    if (!timeLineView) return false;
    void* hostCtx = *reinterpret_cast<void**>(
        static_cast<uint8_t*>(timeLineView) + kTimeLineViewHostContextOffset);
    if (!hostCtx) return false;
    void* recorder = *reinterpret_cast<void**>(
        static_cast<uint8_t*>(hostCtx) + kHostContextRecorderOffset);
    if (!recorder) return false;
    using IsRecordingFn = bool (*)(void*);
    return GetVtableMethod<IsRecordingFn>(recorder, kRecorderIsRecordingVtableOffset)(recorder);
}

bool ReadCursorSpriteColor(void* cursorSprite, uint32_t& outColor) noexcept {
    if (!cursorSprite || !g_cursorColorReadSafe.load(std::memory_order_acquire)) {
        return false;
    }
    void* inner = *reinterpret_cast<void**>(static_cast<uint8_t*>(cursorSprite) + kCursorSpriteInnerOffset);
    if (!inner) return false;
    using GetHolderFn = uint8_t* (*)(void*);
    uint8_t* holder = GetVtableMethod<GetHolderFn>(inner, kCursorSpriteGetHolderVtableOffset)(inner);
    if (!holder) return false;
    const uint8_t* brush = holder - 0x10;
    std::memcpy(&outColor, brush + kCursorSpriteBrushColorOffset, sizeof(outColor));
    return true;
}

void UiCursorSyncRepaintTask(void* /*userData*/) {
    g_cursorSyncRepaintPending.store(false, std::memory_order_release);
    if (g_pianoRollTheme.load(std::memory_order_acquire) > 0) {
        HostBridge::RequestHostRepaint();
    }
}

void ScheduleCursorSyncRepaintIfNeeded(uint32_t delayMs) noexcept {
    if (g_pianoRollTheme.load(std::memory_order_relaxed) <= 0) {
        return;
    }
    int left = g_cursorSyncRetriesLeft.load(std::memory_order_acquire);
    while (left > 0) {
        if (g_cursorSyncRetriesLeft.compare_exchange_weak(
                left, left - 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
            if (!g_cursorSyncRepaintPending.exchange(true, std::memory_order_acq_rel)) {
                if (HostBridge::EnsureUiDispatcherOnCurrentThread()) {
                    if (!HostBridge::PostUiTask(&UiCursorSyncRepaintTask, nullptr, delayMs)) {
                        g_cursorSyncRepaintPending.store(false, std::memory_order_release);
                    }
                } else {
                    g_cursorSyncRepaintPending.store(false, std::memory_order_release);
                }
            }
            return;
        }
    }
}

void UiFinalizeCursorRestoreTask(void* userData) {
    const uint32_t expectedGen = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(userData));
    g_restoreDetachScheduled.store(false, std::memory_order_release);
    if (g_pianoRollTheme.load(std::memory_order_acquire) == 0 &&
        g_restoreGen.load(std::memory_order_acquire) == expectedGen &&
        g_cursorState.load(std::memory_order_acquire) == static_cast<uint8_t>(CursorThemeState::kRestoring)) {
        g_cursorState.store(static_cast<uint8_t>(CursorThemeState::kNative), std::memory_order_release);
        HookRegistry::SetHookEnabled(g_drawMusicBgHook, false);
    }
}

void ApplyDarkPlayheadCursorIfNeeded(void* musicTimeLine) noexcept {
    if (!musicTimeLine || !g_rawCursorSetColorFn) {
        return;
    }
    auto* base = static_cast<uint8_t*>(musicTimeLine);
    void* mainCursor = *reinterpret_cast<void**>(base + kTimeLineViewCursorSpriteOffset);
    void* auxCursor = *reinterpret_cast<void**>(base + kTimeLineViewAuxCursorSpriteOffset);

    if (!mainCursor || !auxCursor) {
        ScheduleCursorSyncRepaintIfNeeded(60);
    }

    // 极速热路径：若主/辅光标色均已是深炭黑且线宽已为 2px，直接返回（零虚调用与设色调用）
    uint32_t mainColor = 0;
    uint32_t auxColor = 0;
    const bool hasMainColor = mainCursor && ReadCursorSpriteColor(mainCursor, mainColor);
    const bool hasAuxColor = auxCursor && ReadCursorSpriteColor(auxCursor, auxColor);
    const bool widthSafe = g_cursorWidthSafe.load(std::memory_order_acquire);
    const bool mainWidthNeeds = mainCursor && widthSafe &&
        (*reinterpret_cast<const int32_t*>(static_cast<const uint8_t*>(mainCursor) + kCursorSpriteWidthOffset) != kLightCursorWidth);
    const bool auxWidthNeeds = auxCursor && widthSafe &&
        (*reinterpret_cast<const int32_t*>(static_cast<const uint8_t*>(auxCursor) + kCursorSpriteWidthOffset) != kLightCursorWidth);
    const bool mainNeedsSet = mainCursor && (!hasMainColor || mainColor != kDarkCursorColor);
    const bool auxNeedsSet = auxCursor && (!hasAuxColor || auxColor != kDarkCursorColor);
    if (!mainNeedsSet && !auxNeedsSet && !mainWidthNeeds && !auxWidthNeeds) {
        if (mainCursor && auxCursor) {
            g_cursorSyncRetriesLeft.store(0, std::memory_order_relaxed);
        }
        return;
    }

    if (IsTimeLineRecording(musicTimeLine)) {
        return;
    }

    bool applied = false;
    if (mainCursor && mainWidthNeeds) {
        SetCursorSpriteWidth(mainCursor, kLightCursorWidth);
        applied = true;
    }
    if (auxCursor && auxWidthNeeds) {
        SetCursorSpriteWidth(auxCursor, kLightCursorWidth);
        applied = true;
    }
    if (mainNeedsSet) {
        if (hasMainColor && mainColor != kDarkCursorColor &&
            g_savedMainCursorColor.load(std::memory_order_relaxed) == 0) {
            g_savedMainCursorColor.store(mainColor, std::memory_order_release);
        }
        CallNativeCursorSetColor(mainCursor, &kDarkCursorColor);
        applied = true;
    }
    // 同步处理 +0x108 的定位/返回起点光标（Z-order 在 +0x100 上层，避免停止态重合时浅色盖住深炭黑）
    if (auxNeedsSet) {
        if (hasAuxColor && auxColor != kDarkCursorColor &&
            g_savedAuxCursorColor.load(std::memory_order_relaxed) == 0) {
            g_savedAuxCursorColor.store(auxColor, std::memory_order_release);
        }
        CallNativeCursorSetColor(auxCursor, &kDarkCursorColor);
        applied = true;
    }
    if (applied) {
        g_cursorState.store(static_cast<uint8_t>(CursorThemeState::kDarkApplied), std::memory_order_release);
        if (mainCursor && auxCursor) {
            g_cursorSyncRetriesLeft.store(0, std::memory_order_relaxed);
        }
    }
}

void RestoreNativePlayheadCursor(void* musicTimeLine) noexcept {
    if (!musicTimeLine) return;
    auto* base = static_cast<uint8_t*>(musicTimeLine);
    void* mainCursor = *reinterpret_cast<void**>(base + kTimeLineViewCursorSpriteOffset);
    void* auxCursor = *reinterpret_cast<void**>(base + kTimeLineViewAuxCursorSpriteOffset);

    if (mainCursor) {
        SetCursorSpriteWidth(mainCursor, kNativeCursorWidth);
    }
    if (auxCursor) {
        SetCursorSpriteWidth(auxCursor, kNativeCursorWidth);
    }

    uint32_t mainColor = 0;
    const bool hasMainColor = mainCursor && ReadCursorSpriteColor(mainCursor, mainColor);
    if (mainCursor && (!hasMainColor || mainColor == kDarkCursorColor)) {
        UpdateCursorColorFn nativeUpdate = g_updateCursorHook.IsEnabled()
            ? g_updateCursorHook.Next<UpdateCursorColorFn>()
            : g_rawUpdateCursorFn;
        if (nativeUpdate) {
            nativeUpdate(musicTimeLine);
        }
        // 兜底：若宿主原函数因状态未刷新导致主光标仍为深炭黑，直接回写改色前记录的宿主原色
        uint32_t afterMainColor = 0;
        if (g_rawCursorSetColorFn && !IsTimeLineRecording(musicTimeLine) &&
            ReadCursorSpriteColor(mainCursor, afterMainColor) && afterMainColor == kDarkCursorColor) {
            const uint32_t savedMain = g_savedMainCursorColor.load(std::memory_order_acquire);
            if (savedMain != 0 && savedMain != kDarkCursorColor) {
                CallNativeCursorSetColor(mainCursor, &savedMain);
            }
        }
    }

    if (auxCursor && g_rawCursorSetColorFn) {
        uint32_t auxColor = 0;
        const bool hasAuxColor = ReadCursorSpriteColor(auxCursor, auxColor);
        if (!hasAuxColor || auxColor == kDarkCursorColor) {
            uint32_t savedAux = g_savedAuxCursorColor.load(std::memory_order_acquire);
            if (savedAux == 0 || savedAux == kDarkCursorColor) {
                savedAux = kFallbackLightAuxColor;
            }
            CallNativeCursorSetColor(auxCursor, &savedAux);
        }
    }

    // 延后 250ms 彻底物理脱钩 drawMusicBg，给同窗口/多编辑器中的所有 MusicTimeLine 充足的还原时机
    if (!g_restoreDetachScheduled.exchange(true, std::memory_order_acq_rel)) {
        const uint32_t gen = g_restoreGen.load(std::memory_order_acquire);
        if (HostBridge::EnsureUiDispatcherOnCurrentThread()) {
            if (!HostBridge::PostUiTask(
                    &UiFinalizeCursorRestoreTask,
                    reinterpret_cast<void*>(static_cast<uintptr_t>(gen)),
                    250)) {
                g_restoreDetachScheduled.store(false, std::memory_order_release);
            }
        } else {
            g_restoreDetachScheduled.store(false, std::memory_order_release);
        }
    }
}

void DetourDrawGridLightLines(
    void* pitchScaleModel,
    void* graphics,
    const void* clipRect,
    uint32_t bgColor,
    uint64_t arg5,
    uint64_t arg6,
    uint64_t arg7) {
    ScopedHookCall guard(g_drawGridHook);
    auto origFn = g_drawGridHook.Next<DrawGridFn>();
    if (!origFn) return;
    if (!guard.ShouldRun()) {
        origFn(pitchScaleModel, graphics, clipRect, bgColor, arg5, arg6, arg7);
        return;
    }

    uint64_t effectiveLineBase = arg5;
    if (g_activeLightDrawKind != LightPaletteKind::kNone &&
        g_activeLightDrawKind != LightPaletteKind::kOutside &&
        g_activeLightDrawTheme > 0) {
        effectiveLineBase = LightHorizontalLineBaseColor(g_activeLightDrawTheme, g_activeLightDrawKind);
    }
    origFn(pitchScaleModel, graphics, clipRect, bgColor, effectiveLineBase, arg6, arg7);
}

void DetourDrawMusicBackground(void* musicTimeLine, void* drawContext) {
    ScopedHookCall guard(g_drawMusicBgHook);
    auto origFn = g_drawMusicBgHook.Next<DrawMusicTimeLineFn>();
    if (!origFn) return;
    if (!guard.ShouldRun()) {
        origFn(musicTimeLine, drawContext);
        return;
    }

    if (musicTimeLine) {
        RegisterMusicTimeLineVtable(*reinterpret_cast<const uintptr_t*>(musicTimeLine));
    }

    const int theme = g_pianoRollTheme.load(std::memory_order_relaxed);
    if (theme > 0) {
        if (SyncInPlaceLightPalettes(musicTimeLine, theme)) {
            g_cursorState.store(static_cast<uint8_t>(CursorThemeState::kDarkApplied), std::memory_order_release);
            g_cursorSyncRetriesLeft.store(3, std::memory_order_release);
        }
        // 每帧均走 ApplyDarkPlayheadCursorIfNeeded 的极速判等路径，确保启动延迟创建或宿主二次刷白的播放线立即同步
        ApplyDarkPlayheadCursorIfNeeded(musicTimeLine);
        ScopedLightDrawTag lightTag(musicTimeLine, drawContext, theme);
        origFn(musicTimeLine, drawContext);
    } else {
        if (g_cursorState.load(std::memory_order_acquire) != static_cast<uint8_t>(CursorThemeState::kNative)) {
            RestoreInPlaceNativePalettes(musicTimeLine);
            RestoreNativePlayheadCursor(musicTimeLine);
        }
        origFn(musicTimeLine, drawContext);
    }
}

void DetourCursorSpriteCreateInner(void* cursorSprite) {
    ScopedHookCall guard(g_cursorCreateHook);
    auto origFn = g_cursorCreateHook.Next<CursorSpriteCreateInnerFn>();
    if (!origFn) return;
    if (!guard.ShouldRun()) {
        origFn(cursorSprite);
        return;
    }

    void* owner = nullptr;
    bool isAux = false;
    const bool isLightMusicCursor =
        g_pianoRollTheme.load(std::memory_order_relaxed) > 0 &&
        IsMusicPlayheadCursor(cursorSprite, owner, isAux) &&
        !IsTimeLineRecording(owner);

    if (isLightMusicCursor) {
        // 在原生构造 inner Sprite 前将线宽置为 2px，确保初始几何尺寸即为 2px
        SetCursorSpriteWidth(cursorSprite, kLightCursorWidth);
    }

    origFn(cursorSprite);

    if (isLightMusicCursor) {
        uint32_t origColor = 0;
        if (ReadCursorSpriteColor(cursorSprite, origColor) && origColor != kDarkCursorColor) {
            auto& slot = isAux ? g_savedAuxCursorColor : g_savedMainCursorColor;
            if (slot.load(std::memory_order_relaxed) == 0) {
                slot.store(origColor, std::memory_order_release);
            }
        }
        CallNativeCursorSetColor(cursorSprite, &kDarkCursorColor);
        g_cursorState.store(static_cast<uint8_t>(CursorThemeState::kDarkApplied), std::memory_order_release);
    }
}

void DetourCursorSpriteSetColor(void* cursorSprite, const uint32_t* colorPtr) {
    ScopedHookCall guard(g_cursorSetColorHook);
    auto origFn = g_cursorSetColorHook.Next<CursorSpriteSetColorFn>();
    if (!origFn) return;
    if (!guard.ShouldRun() || !colorPtr) {
        origFn(cursorSprite, colorPtr);
        return;
    }

    void* owner = nullptr;
    bool isAux = false;
    if (g_pianoRollTheme.load(std::memory_order_relaxed) > 0 &&
        IsMusicPlayheadCursor(cursorSprite, owner, isAux) &&
        !IsTimeLineRecording(owner)) {
        const uint32_t incoming = *colorPtr;
        if (incoming != kDarkCursorColor) {
            auto& slot = isAux ? g_savedAuxCursorColor : g_savedMainCursorColor;
            if (slot.load(std::memory_order_relaxed) == 0) {
                slot.store(incoming, std::memory_order_release);
            }
        }
        SetCursorSpriteWidth(cursorSprite, kLightCursorWidth);
        g_cursorState.store(static_cast<uint8_t>(CursorThemeState::kDarkApplied), std::memory_order_release);
        origFn(cursorSprite, &kDarkCursorColor);
        return;
    }

    origFn(cursorSprite, colorPtr);
}

void DetourUpdateCursorColor(void* timeLineView) {
    ScopedHookCall guard(g_updateCursorHook);
    auto origFn = g_updateCursorHook.Next<UpdateCursorColorFn>();
    if (!origFn) return;
    if (!guard.ShouldRun()) {
        origFn(timeLineView);
        return;
    }

    if (g_pianoRollTheme.load(std::memory_order_relaxed) > 0 &&
        IsMusicTimeLineObject(timeLineView) &&
        !IsTimeLineRecording(timeLineView)) {
        // 浅色主题非录音态直接设为深炭黑，避免先调 origFn 刷白再改黑导致同帧两次 Sprite 失效重绘
        if (g_savedMainCursorColor.load(std::memory_order_relaxed) == 0) {
            origFn(timeLineView);
        }
        // 若正处于 TimeLineView::onAttach(0x10459C0) 中、auxCursor(+0x108) 尚未创建，则预约一次短延迟同步以覆盖其后的刷白调用
        auto* base = static_cast<uint8_t*>(timeLineView);
        if (*reinterpret_cast<void**>(base + kTimeLineViewAuxCursorSpriteOffset) == nullptr) {
            g_cursorSyncRetriesLeft.store(2, std::memory_order_release);
        }
        ApplyDarkPlayheadCursorIfNeeded(timeLineView);
        return;
    }

    origFn(timeLineView);
}

class LightPianoRollMod final : public IMod {
public:
    const char* Id() const noexcept override { return "light-piano-roll"; }
    const char* DisplayName() const noexcept override { return "Light Piano Roll"; }
    int Priority() const noexcept override { return 20; }

    ModActivationResult Activate(const ModContext& ctx) override {
        ModActivationResult res{};
        if (!ctx.hostPe) {
            res.detail = "host PE unavailable";
            return res;
        }

        const auto& pe = *ctx.hostPe;
        uint8_t* bgAddr = SignatureResolver::ResolvePattern(pe, kPatDrawMusicBg);
        uint8_t* vgAddr = SignatureResolver::ResolvePattern(pe, kPatDrawVertGrid);
        uint8_t* gridAddr = SignatureResolver::ResolvePattern(pe, kPatDrawGrid);

        res.abiChecksTotal = 7;
        if (!bgAddr || !vgAddr) {
            res.detail = "drawMusicBg/drawVertGrid signature missing";
            return res;
        }

        const auto palProbe = SignatureResolver::VerifyAbiProbe(pe, bgAddr, kProbeDrawContextPalette);
        if (!palProbe.ok) {
            res.detail = palProbe.reason;
            return res;
        }
        res.abiChecksPassed += 1;

        // 动态定位 MusicTimeLine 基类虚表及其全部子类虚表（含钢琴卷帘实际使用的子类虚表），不再 Hook 全宿主 drawVertGrid
        const uintptr_t vt = SignatureResolver::FindVtableByAdjacentSlots(
            pe, bgAddr, vgAddr, kMusicTimeLineDrawBgVtableOffset);
        if (vt != 0) {
            RegisterMusicTimeLineVtable(vt);
            DiscoverMusicTimeLineSubclassVtables(pe, vt, vgAddr);
        }

        if (!HookRegistry::RegisterHook(
                Id(), "drawMusicBg", bgAddr, reinterpret_cast<void*>(&DetourDrawMusicBackground),
                g_drawMusicBgHook, HookPolicy::Exclusive, false)) {
            res.status = ModHealthStatus::Failed;
            res.detail = "failed to install drawMusicBg hook";
            return res;
        }
        res.installedHooks += 1;

        // 通过 HookPolicy::Chainable 与 scale-assistant 链式共享 drawGrid 入口，互不冲突
        bool gridLineReady = false;
        if (gridAddr && HookRegistry::RegisterHook(
                Id(), "drawGrid.lightLines", gridAddr, reinterpret_cast<void*>(&DetourDrawGridLightLines),
                g_drawGridHook, HookPolicy::Chainable, false)) {
            gridLineReady = true;
            res.installedHooks += 1;
        }

        // 可选子能力：深炭黑 2px 播放线（含 6 项 ABI 探针，覆盖启动建窗与全部设色路径）
        bool cursorReady = false;
        bool cursorLifecycleHooked = false;
        uint8_t* updCursorAddr = SignatureResolver::ResolvePattern(pe, kPatUpdateCursorColor);
        uint8_t* setCursorAddr = SignatureResolver::ResolvePattern(pe, kPatCursorSpriteSetColor);
        uint8_t* createCursorAddr = SignatureResolver::ResolvePattern(pe, kPatCursorSpriteCreateInner);
        uint8_t* getRectAddr = SignatureResolver::ResolvePattern(pe, kPatCursorSpriteGetRect);

        bool ownerSafe = false;
        bool widthSafe = false;
        if (getRectAddr) {
            const auto pOwner = SignatureResolver::VerifyAbiProbe(pe, getRectAddr, kProbeCursorSpriteOwnerOff);
            const auto pWidth = SignatureResolver::VerifyAbiProbe(pe, getRectAddr, kProbeCursorSpriteWidthOff);
            if (pOwner.ok) {
                ++res.abiChecksPassed;
                ownerSafe = true;
                g_cursorOwnerSafe.store(true, std::memory_order_release);
            }
            if (pWidth.ok) {
                ++res.abiChecksPassed;
                widthSafe = true;
                g_cursorWidthSafe.store(true, std::memory_order_release);
            }
        }

        if (updCursorAddr && setCursorAddr) {
            const auto pRec = SignatureResolver::VerifyAbiProbe(pe, updCursorAddr, kProbeCursorRecorderOff);
            const auto pSpr = SignatureResolver::VerifyAbiProbe(pe, updCursorAddr, kProbeCursorSpriteOff);
            const auto pIso = SignatureResolver::VerifyAbiProbe(pe, updCursorAddr, kProbeIsRecordingSlot);
            const auto pCol = SignatureResolver::VerifyAbiProbe(pe, setCursorAddr, kProbeCursorSpriteColorField);
            if (pRec.ok) ++res.abiChecksPassed;
            if (pSpr.ok) ++res.abiChecksPassed;
            if (pIso.ok) ++res.abiChecksPassed;
            if (pCol.ok) {
                ++res.abiChecksPassed;
                g_cursorColorReadSafe.store(true, std::memory_order_release);
            }

            if (pRec.ok && pSpr.ok && pIso.ok) {
                g_rawCursorSetColorFn = reinterpret_cast<CursorSpriteSetColorFn>(setCursorAddr);
                g_rawUpdateCursorFn = reinterpret_cast<UpdateCursorColorFn>(updCursorAddr);
                if (HookRegistry::RegisterHook(
                        Id(), "updateCursorColor", updCursorAddr,
                        reinterpret_cast<void*>(&DetourUpdateCursorColor),
                        g_updateCursorHook, HookPolicy::Exclusive, false)) {
                    cursorReady = true;
                    res.installedHooks += 1;
                } else {
                    g_rawCursorSetColorFn = nullptr;
                    g_rawUpdateCursorFn = nullptr;
                }

                if (cursorReady && ownerSafe) {
                    if (HookRegistry::RegisterHook(
                            Id(), "cursorSprite.setColor", setCursorAddr,
                            reinterpret_cast<void*>(&DetourCursorSpriteSetColor),
                            g_cursorSetColorHook, HookPolicy::Exclusive, false)) {
                        res.installedHooks += 1;
                        cursorLifecycleHooked = true;
                    }
                    if (createCursorAddr && HookRegistry::RegisterHook(
                            Id(), "cursorSprite.createInner", createCursorAddr,
                            reinterpret_cast<void*>(&DetourCursorSpriteCreateInner),
                            g_cursorCreateHook, HookPolicy::Exclusive, false)) {
                        res.installedHooks += 1;
                    }
                }
            }
        }

        res.status = (gridLineReady && cursorReady) ? ModHealthStatus::Active : ModHealthStatus::Degraded;
        std::ostringstream oss;
        oss << "inPlacePalette=1, gridLines=" << (gridLineReady ? 1 : 0)
            << ", darkCursor=" << (cursorReady ? 1 : 0)
            << ", cursorHook=" << (cursorLifecycleHooked ? 1 : 0)
            << ", boldWidth=" << (widthSafe ? kLightCursorWidth : kNativeCursorWidth);
        res.detail = oss.str();
        return res;
    }

    bool DeferHookDisableOnUnload() const noexcept override {
        return g_cursorState.load(std::memory_order_acquire) != static_cast<uint8_t>(CursorThemeState::kNative);
    }

    void OnStateChanged(const StateSnapshot& state) override {
        int theme = 0;
        if (IsEnabledInState(state)) {
            theme = state.GetInt("piano_roll_theme", 0, 3, -1);
            if (theme < 0 && state.Has("light_piano_roll")) {
                theme = state.GetBool("light_piano_roll", false) ? 1 : 0;
            }
            if (theme < 0) theme = 0;
        }

        g_pianoRollTheme.store(theme, std::memory_order_release);
        if (theme > 0) {
            g_restoreGen.fetch_add(1, std::memory_order_acq_rel);
            g_restoreDetachScheduled.store(false, std::memory_order_release);
            g_cursorSyncRetriesLeft.store(3, std::memory_order_release);
            HookRegistry::SetHookEnabled(g_drawMusicBgHook, true);
            if (g_drawGridHook.IsRegistered()) {
                HookRegistry::SetHookEnabled(g_drawGridHook, true);
            }
            if (g_updateCursorHook.IsRegistered()) {
                HookRegistry::SetHookEnabled(g_updateCursorHook, true);
            }
            if (g_cursorSetColorHook.IsRegistered()) {
                HookRegistry::SetHookEnabled(g_cursorSetColorHook, true);
            }
            if (g_cursorCreateHook.IsRegistered()) {
                HookRegistry::SetHookEnabled(g_cursorCreateHook, true);
            }
            return;
        }

        // 默认深色主题或 Mod 已关闭：立即物理脱钩非恢复 Hook
        g_cursorSyncRetriesLeft.store(0, std::memory_order_release);
        if (g_drawGridHook.IsRegistered()) {
            HookRegistry::SetHookEnabled(g_drawGridHook, false);
        }
        if (g_updateCursorHook.IsRegistered()) {
            HookRegistry::SetHookEnabled(g_updateCursorHook, false);
        }
        if (g_cursorSetColorHook.IsRegistered()) {
            HookRegistry::SetHookEnabled(g_cursorSetColorHook, false);
        }
        if (g_cursorCreateHook.IsRegistered()) {
            HookRegistry::SetHookEnabled(g_cursorCreateHook, false);
        }

        const auto curState = static_cast<CursorThemeState>(g_cursorState.load(std::memory_order_acquire));
        if (curState == CursorThemeState::kNative) {
            // 从未修改过调色板/播放线：立刻物理脱钩 drawMusicBg，0 延迟、0 Hook 开销
            HookRegistry::SetHookEnabled(g_drawMusicBgHook, false);
        } else {
            // 曾修改过浅色调色板/播放线：短暂保留 drawMusicBg 进入恢复态，重绘还原后 250ms 自动脱钩
            g_restoreGen.fetch_add(1, std::memory_order_acq_rel);
            g_restoreDetachScheduled.store(false, std::memory_order_release);
            g_cursorState.store(static_cast<uint8_t>(CursorThemeState::kRestoring), std::memory_order_release);
            HookRegistry::SetHookEnabled(g_drawMusicBgHook, true);
        }
    }

    void OnPostDisable(bool /*isProcessTerminating*/) override {
        g_rawCursorSetColorFn = nullptr;
        g_rawUpdateCursorFn = nullptr;
        g_cursorColorReadSafe.store(false, std::memory_order_release);
        g_cursorOwnerSafe.store(false, std::memory_order_release);
        g_cursorWidthSafe.store(false, std::memory_order_release);
        g_cursorState.store(static_cast<uint8_t>(CursorThemeState::kNative), std::memory_order_release);
        g_restoreDetachScheduled.store(false, std::memory_order_release);
        g_cursorSyncRepaintPending.store(false, std::memory_order_release);
        g_cursorSyncRetriesLeft.store(0, std::memory_order_release);
        for (auto& slot : g_musicTimeLineVtables) {
            slot.store(0, std::memory_order_release);
        }
    }
};

} // namespace

} // namespace somf::mods::light_piano_roll

SOMF_REGISTER_MOD(somf::mods::light_piano_roll::LightPianoRollMod)
