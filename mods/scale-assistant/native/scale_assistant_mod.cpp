#include "somf/mod_api.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sstream>

namespace somf::mods::scale_assistant {

namespace {

// AOB 签名定义
constexpr BytePattern kPatDrawGrid = {
    "scale.drawGrid", 0x10D2650,
    "48 8B C4 48 89 58 20 48 89 50 10 55 56 57 41 54 41 55 41 56 41 57 "
    "48 8D 68 B9 48 81 EC 00 01 00 00 0F 29 70 B8 0F 29 78 A8 "
    "41 8B D9 49 8B F0 4C 8B E2 4C 8B F1 48 8B 39 33 D2 FF 97 B0 00 00 00"
};

constexpr BytePattern kPatDrawKeyboard = {
    "scale.drawKeyboard", 0x111EB10,
    "48 8B C4 4C 89 48 20 4C 89 40 18 55 53 56 57 41 54 41 55 41 56 41 57 "
    "48 8D A8 08 F7 FF FF 48 81 EC B8 09 00 00 0F 29 70 A8 0F 29 78 98 "
    "44 0F 29 40 88 44 0F 29 88 78 FF FF FF 4D 8B F9 48 8B FA"
};

constexpr BytePattern kPatDrawKeyLabel = {
    "scale.drawKeyLabel", 0x111DD70,
    "48 8B C4 48 89 58 10 48 89 70 18 48 89 78 20 55 41 54 41 55 41 56 41 57 "
    "48 8D 68 A1 48 81 EC A0 00 00 00 0F 29 70 C8 "
    "4D 8B F1 49 8B F0 4C 8B EA 4C 8B E1 0F 57 C0 66 0F 7F 45 E7"
};

constexpr BytePattern kPatDegreeToString = {
    "scale.degreeToString", 0x1256E90,
    "48 89 5C 24 10 48 89 4C 24 08 57 48 83 EC 30 44 8B CA 48 8B D9 "
    "C7 44 24 20 00 00 00 00 B8 AB AA AA 2A F7 EA D1 FA 44 8B C2 41 C1 E8 1F 41 03 D0"
};

constexpr BytePattern kPatComputeNoteColors = {
    "scale.computeNoteColors", 0x10F1010,
    "48 8B C4 55 53 56 57 41 55 41 56 41 57 48 8D 68 A9 48 81 EC F0 00 00 00 "
    "0F 29 70 B8 48 8B F1 0F 29 78 A8 48 8D 0D ?? ?? ?? ?? "
    "44 0F 29 48 88 4D 8B F9 44 0F 29 98 68 FF FF FF 4D 8B F0"
};

constexpr BytePattern kPatEditorChordsUpdate = {
    "scale.editorChordsUpdate", 0x105BBF0,
    "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48 8B F9 "
    "F6 81 A8 01 00 00 01 74 19 48 8B 89 88 01 00 00 48 8B 01 FF 50 18 "
    "33 DB 8B F3 84 C0 40 0F 94 C6 EB 17 48 8B 89 98 01 00 00 48 8B 01 FF 50"
};

// ABI 偏移契约探针（全部已在 Studio Pro 8.2.0 Build 114903 实机二进制上核验）
constexpr AbiOffsetProbe kProbeGridScalePtr = {
    "drawGrid.pitchScaleModel.scalePtr(+0xF8)",
    "49 39 96 ?? ?? ?? ?? 75 08",
    0x200, 3, 4, false, 0xF8, true, 0, 0
};

constexpr AbiOffsetProbe kProbeGridSnapBranch = {
    "drawGrid.musicalScale.snap(+0x40/+0x41)",
    "41 80 79 41 00 75 ?? 41 80 79 40 00 75 ??",
    0x700, 0, 0, false, 0, true, 0, 0
};

constexpr AbiOffsetProbe kProbeKeyRootMarkFlag = {
    "drawKeyboard.rootMark(+0xF7)",
    "80 BE ?? ?? ?? ?? 00 74",
    0xA00, 2, 4, false, 0xF7, true, 0, 0
};

constexpr AbiOffsetProbe kProbeKeyViewMode = {
    "drawKeyboard.viewMode(+0xF0)",
    "83 BE ?? ?? ?? ?? 00 75",
    0x600, 2, 4, false, 0xF0, true, 0, 0
};

constexpr AbiOffsetProbe kProbeKeyFontSize = {
    "drawKeyboard.fontSize(+0x98)",
    "F3 0F 10 86 ?? ?? ?? ?? F3 0F 11",
    0x300, 4, 4, false, 0x98, true, 0, 0
};

constexpr AbiOffsetProbe kProbeKeyScalePtr = {
    "drawKeyboard.pitchScaleModel.scalePtr(+0xF8)",
    "48 8B 87 ?? ?? ?? ?? 48 85 C0 0F 84",
    0x1000, 3, 4, false, 0xF8, true, 0, 0
};

constexpr AbiOffsetProbe kProbeNoteFlagsOffset = {
    "computeNoteColors.noteEvent.flags(+0x48)",
    "F7 43 ?? 00 20 00 00",
    0x300, 2, 1, false, 0x48, true, 0, 0
};

constexpr AbiOffsetProbe kProbeNoteScaleModelAndPitch = {
    "computeNoteColors.scaleModel(+0x100)+pitch(+0x60)",
    "48 8B 8E ?? ?? ?? ?? 44 8B 73 60",
    0x600, 3, 4, false, 0x100, true, 0, 0
};

constexpr AbiOffsetProbe kProbeChordCursorBuf = {
    "editorChords.cursorBuf(+0x188)",
    "48 8B 89 ?? ?? ?? ?? 48 8B 01 FF 50 18",
    0x80, 3, 4, false, 0x188, true, 0, 0
};

constexpr AbiOffsetProbe kProbeChordCursorPtr = {
    "editorChords.cursorPtr(+0x190)",
    "48 89 83 ?? ?? ?? ?? 48 8D 05",
    0x200, 3, 4, false, 0x190, true, 0, 0
};

// 结构偏移常量（经上述 ABI 探针严格守卫）
constexpr size_t kPitchScaleModelOrientationOffset = 0x40;
constexpr size_t kPitchScaleModelRowScaleOffset = 0x58;
constexpr size_t kPitchScaleModelScaleOffset = 0xF8;
constexpr size_t kPitchScaleModelGetCountVtableOffset = 0xA8;
constexpr size_t kPitchScaleModelGetPitchAtVtableOffset = 0xB0;

constexpr size_t kScaleRootNoteOffset = 0x38;
constexpr size_t kScaleMaskOffset = 0x3C;
constexpr size_t kScaleSnapOffset = 0x40;
constexpr size_t kScaleInScaleOnlyOffset = 0x41;
constexpr size_t kScaleShadowCopySize = 0x80;

constexpr size_t kKeyboardFontOffset = 0x88;
constexpr size_t kKeyboardFontSizeOffset = 0x98;
constexpr size_t kKeyboardMinFontSizeOffset = 0xE0;
constexpr size_t kKeyboardViewModeOffset = 0xF0;
constexpr size_t kKeyboardRootMarkFlagOffset = 0xF7;
constexpr size_t kKeyboardGetKeyRectVtableOffset = 0x98;

constexpr size_t kMusicEventRendererScaleModelOffset = 0x100;
constexpr size_t kNoteEventFlagsOffset = 0x48;
constexpr size_t kNoteEventPitchOffset = 0x60;
constexpr uint32_t kNoteFlagSelected = 0x1u;
constexpr uint32_t kNoteFlagMuted = 0x1000u;

constexpr size_t kEditorChordsCursorBufOffset = 0x188;
constexpr size_t kEditorChordsCursorPtrOffset = 0x190;
constexpr size_t kComReleaseVtableOffset = 0x10;
constexpr size_t kStringBufIsEmptyVtableOffset = 0x18;
constexpr size_t kStringBufCloneMutableVtableOffset = 0x90;
constexpr size_t kStringBufGetPtrVtableOffset = 0xA8;
constexpr size_t kStringBufAppendEncodedVtableOffset = 0xC8;
constexpr uint32_t kStringEncodingAscii = 0x41534349u;

struct RectI32 {
    int32_t left = 0;
    int32_t top = 0;
    int32_t right = 0;
    int32_t bottom = 0;
};
static_assert(sizeof(RectI32) == 16, "RectI32 must be 16 bytes");

struct CclString {
    void* buf = nullptr;
    const void* ptr = nullptr;
};
static_assert(sizeof(CclString) == 16, "CclString must be 16 bytes");

struct KeyLabelArgs {
    int32_t midiPitch = 0;
    int32_t padding04 = 0;
    const CclString* text = nullptr;
    const RectI32* keyRect = nullptr;
    const void* font = nullptr;
    uint8_t invertColor = 0;
    uint8_t rightAlign = 1;
    uint8_t padding22[6] = {};
};
static_assert(sizeof(KeyLabelArgs) == 0x28, "KeyLabelArgs layout check");

struct NoteColorResult {
    uint32_t velocityFillColor = 0;
    uint32_t bodyFillColor = 0;
    uint32_t borderColor = 0;
    uint32_t padding0C = 0;
    uint8_t* noteEventPtr = nullptr;
    uint8_t hideVelocityBar = 0;
};

using DrawGridFn = void (*)(void*, void*, const void*, uint32_t, uint64_t, uint64_t, uint64_t);
using DrawKeyboardFn = void (*)(void*, void*, const void*, void*, const void*);
using DrawKeyLabelFn = void (*)(void*, void*, void*, const KeyLabelArgs*);
using DegreeToStringFn = CclString* (*)(CclString*, int32_t);
using ComputeNoteColorsFn = bool (*)(void*, NoteColorResult*, const void*, const void*, uint32_t);
using EditorChordsUpdateFn = void (*)(void*);

constexpr uint16_t kMaskMajor =
    (1u << 0) | (1u << 2) | (1u << 4) | (1u << 5) | (1u << 7) | (1u << 9) | (1u << 11);
constexpr uint16_t kMaskNaturalMinor =
    (1u << 0) | (1u << 2) | (1u << 3) | (1u << 5) | (1u << 7) | (1u << 8) | (1u << 10);
constexpr uint16_t kMaskMelodicMinor =
    (1u << 0) | (1u << 2) | (1u << 3) | (1u << 5) | (1u << 7) | (1u << 9) | (1u << 11);
constexpr uint16_t kMaskDorian =
    (1u << 0) | (1u << 2) | (1u << 3) | (1u << 5) | (1u << 7) | (1u << 9) | (1u << 10);
constexpr uint16_t kMaskLydian =
    (1u << 0) | (1u << 2) | (1u << 4) | (1u << 6) | (1u << 7) | (1u << 9) | (1u << 11);
constexpr uint16_t kMaskMixolydian =
    (1u << 0) | (1u << 2) | (1u << 4) | (1u << 5) | (1u << 7) | (1u << 9) | (1u << 10);
constexpr uint16_t kMaskLocrian =
    (1u << 0) | (1u << 1) | (1u << 3) | (1u << 5) | (1u << 6) | (1u << 8) | (1u << 10);
constexpr uint16_t kMaskWholeTone =
    (1u << 0) | (1u << 2) | (1u << 4) | (1u << 6) | (1u << 8) | (1u << 10);
constexpr uint16_t kMaskDiminishedWH =
    (1u << 0) | (1u << 2) | (1u << 3) | (1u << 5) | (1u << 6) | (1u << 8) | (1u << 9) | (1u << 11);
constexpr uint16_t kMaskPhrygDom =
    (1u << 0) | (1u << 1) | (1u << 4) | (1u << 5) | (1u << 7) | (1u << 8) | (1u << 10);
constexpr uint16_t kMaskAltered =
    (1u << 0) | (1u << 1) | (1u << 3) | (1u << 4) | (1u << 6) | (1u << 8) | (1u << 10);

constexpr bool kIsBlackKey[12] = {
    false, true, false, true, false, false, true, false, true, false, true, false,
};

struct RenderState {
    bool followScale = false;
    bool rootMark = false;
    bool outOfScaleAlert = false;
    int scaleDegreeMode = 0;
    int scaleSource = 0;
    int customRoot = 0;
    int pianoRollTheme = 0;
    uint16_t customScaleMask = kMaskMajor;
};

struct EffectiveScale {
    int32_t root = 0;
    uint16_t mask = kMaskMajor;
    bool overridden = false;
    bool valid = false;
};

HookHandle g_drawGridHook;
HookHandle g_drawKeyboardHook;
HookHandle g_computeNoteColorsHook;
HookHandle g_editorChordsUpdateHook;

DrawKeyLabelFn g_drawKeyLabelFn = nullptr;
DegreeToStringFn g_degreeToStringFn = nullptr;

// 单次 64-bit 原子加载全部渲染热路径状态，零额外锁与堆分配
std::atomic<uint64_t> g_packedRenderState{static_cast<uint64_t>(kMaskMajor) << 16};
std::atomic<uint32_t> g_packedChordScale{0};
VtableTypeCache g_musicEventThemeCache;

CclString g_romanDegreeCache[12] = {};
CclString g_arabicDegreeCache[12] = {};
bool g_degreeCacheReady = false;
uint64_t g_lastChordTextHash = 0;

uint64_t PackRenderState(const RenderState& rs) noexcept {
    uint64_t v = 0;
    if (rs.followScale) v |= (1ull << 0);
    if (rs.rootMark) v |= (1ull << 1);
    if (rs.outOfScaleAlert) v |= (1ull << 2);
    v |= (static_cast<uint64_t>(rs.scaleDegreeMode & 0x3) << 4);
    v |= (static_cast<uint64_t>(rs.scaleSource & 0x3) << 6);
    v |= (static_cast<uint64_t>(rs.customRoot & 0xF) << 8);
    v |= (static_cast<uint64_t>(rs.pianoRollTheme & 0x3) << 12);
    v |= (static_cast<uint64_t>(rs.customScaleMask & 0x0FFFu) << 16);
    return v;
}

RenderState LoadRenderState() noexcept {
    const uint64_t v = g_packedRenderState.load(std::memory_order_relaxed);
    RenderState rs{};
    rs.followScale = (v & (1ull << 0)) != 0;
    rs.rootMark = (v & (1ull << 1)) != 0;
    rs.outOfScaleAlert = (v & (1ull << 2)) != 0;
    rs.scaleDegreeMode = static_cast<int>((v >> 4) & 0x3u);
    rs.scaleSource = static_cast<int>((v >> 6) & 0x3u);
    rs.customRoot = static_cast<int>((v >> 8) & 0xFu);
    rs.pianoRollTheme = static_cast<int>((v >> 12) & 0x3u);
    rs.customScaleMask = static_cast<uint16_t>((v >> 16) & 0x0FFFu);
    return rs;
}

int NormalizePitchClass(int v) noexcept {
    const int r = v % 12;
    return (r < 0) ? (r + 12) : r;
}

uint32_t PackChordScale(int32_t root, uint16_t mask) noexcept {
    return 0x10000000u | (static_cast<uint32_t>(NormalizePitchClass(root)) << 16) |
           static_cast<uint32_t>(mask & 0x0FFFu);
}

constexpr uint32_t MakeAbgr(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 0xFF) noexcept {
    return (static_cast<uint32_t>(a) << 24) |
           (static_cast<uint32_t>(b) << 16) |
           (static_cast<uint32_t>(g) << 8) |
           static_cast<uint32_t>(r);
}

uint32_t ReplaceRgbPreserveAlpha(uint32_t origAbgr, uint8_t r, uint8_t g, uint8_t b) noexcept {
    const uint8_t a = static_cast<uint8_t>((origAbgr >> 24) & 0xFFu);
    return MakeAbgr(r, g, b, a);
}

template <typename Fn>
Fn GetVtableMethod(void* obj, size_t offset) noexcept {
    auto* vtable = *reinterpret_cast<uint8_t* const*>(obj);
    return *reinterpret_cast<Fn const*>(vtable + offset);
}

bool ParseChordSymbolToScale(const wchar_t* raw, int32_t& outRoot, uint16_t& outMask) noexcept {
    if (!raw || !*raw) return false;
    char clean[128] = {};
    size_t cleanLen = 0;
    auto pushChar = [&](char c) noexcept {
        if (cleanLen + 1 < sizeof(clean)) clean[cleanLen++] = c;
    };
    auto pushLit = [&](const char* s) noexcept {
        while (*s && cleanLen + 1 < sizeof(clean)) clean[cleanLen++] = *s++;
    };

    bool inTag = false;
    for (const wchar_t* p = raw; *p; ++p) {
        const wchar_t wc = *p;
        if (wc == L'<') { inTag = true; continue; }
        if (wc == L'>') { inTag = false; continue; }
        if (inTag) continue;
        if (wc == 0x266F) pushChar('#');
        else if (wc == 0x266D) pushChar('b');
        else if (wc == 0x00F8 || wc == 0x00D8) pushLit("m7b5");
        else if (wc == 0x00B0) pushLit("dim");
        else if (wc == 0x0394 || wc == 0x25B3) pushLit("maj7");
        else if (wc >= 0x20 && wc < 0x7F) pushChar(static_cast<char>(wc));
    }
    clean[cleanLen] = '\0';

    size_t pos = 0;
    while (pos < cleanLen && (clean[pos] == ' ' || clean[pos] == '\t')) ++pos;
    if (pos >= cleanLen) return false;

    int root = -1;
    switch (clean[pos]) {
        case 'C': case 'c': root = 0; break;
        case 'D': case 'd': root = 2; break;
        case 'E': case 'e': root = 4; break;
        case 'F': case 'f': root = 5; break;
        case 'G': case 'g': root = 7; break;
        case 'A': case 'a': root = 9; break;
        case 'B': case 'b': root = 11; break;
        default: return false;
    }
    ++pos;

    while (pos < cleanLen) {
        if (clean[pos] == '#') { root = NormalizePitchClass(root + 1); ++pos; }
        else if (clean[pos] == 'b') { root = NormalizePitchClass(root - 1); ++pos; }
        else break;
    }

    char qual[64] = {};
    size_t qualLen = 0;
    for (size_t i = pos; i < cleanLen && qualLen + 1 < sizeof(qual); ++i) {
        char c = clean[i];
        if (c == '/' || c == ' ' || c == '\t') break;
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        qual[qualLen++] = c;
    }
    qual[qualLen] = '\0';

    auto has = [&](const char* sub) noexcept { return std::strstr(qual, sub) != nullptr; };
    auto eq = [&](const char* s) noexcept { return std::strcmp(qual, s) == 0; };

    uint16_t mask = kMaskMajor;
    if (qualLen == 0 || eq("5") || eq("sus2") || eq("6") || eq("69") ||
        eq("6/9") || eq("add9") || eq("add2") || eq("add11")) {
        mask = kMaskMajor;
    } else if (has("m7b5") || has("min7b5") || has("-7b5") || has("m7-5")) {
        mask = kMaskLocrian;
    } else if (has("dim")) {
        mask = kMaskDiminishedWH;
    } else if (has("aug") || has("+")) {
        mask = kMaskWholeTone;
    } else if (has("mmaj") || has("minmaj") || has("m(maj") || has("-maj")) {
        mask = kMaskMelodicMinor;
    } else if ((qual[0] == 'm' && std::strncmp(qual, "maj", 3) != 0) || qual[0] == '-') {
        mask = (has("6") || has("13")) ? kMaskDorian : kMaskNaturalMinor;
    } else if (has("maj") && has("#11")) {
        mask = kMaskLydian;
    } else if (has("maj")) {
        mask = kMaskMajor;
    } else if (has("alt") || has("#9")) {
        mask = kMaskAltered;
    } else if (has("b9") || has("b13")) {
        mask = kMaskPhrygDom;
    } else if (has("7") || has("9") || has("11") || has("13") || has("sus")) {
        mask = kMaskMixolydian;
    }

    outRoot = root;
    outMask = mask;
    return true;
}

EffectiveScale ResolveEffectiveScaleFromState(void* pitchScaleModel, const RenderState& rs) noexcept {
    EffectiveScale result;
    if (rs.scaleSource == 1) {
        result.root = NormalizePitchClass(rs.customRoot);
        result.mask = rs.customScaleMask;
        result.overridden = true;
        result.valid = (result.mask != 0);
        return result;
    }
    if (rs.scaleSource == 2) {
        const uint32_t packed = g_packedChordScale.load(std::memory_order_relaxed);
        if ((packed & 0x10000000u) != 0) {
            result.root = static_cast<int32_t>((packed >> 16) & 0xFu);
            result.mask = static_cast<uint16_t>(packed & 0x0FFFu);
            result.overridden = true;
            result.valid = (result.mask != 0);
            return result;
        }
    }

    if (!pitchScaleModel) return result;
    const auto* scaleObj = *reinterpret_cast<const uint8_t* const*>(
        static_cast<const uint8_t*>(pitchScaleModel) + kPitchScaleModelScaleOffset);
    if (!scaleObj) return result;

    int32_t hostRoot = 0;
    uint16_t hostMask = 0;
    std::memcpy(&hostRoot, scaleObj + kScaleRootNoteOffset, sizeof(hostRoot));
    std::memcpy(&hostMask, scaleObj + kScaleMaskOffset, sizeof(hostMask));
    if (hostMask == 0) return result;

    result.root = NormalizePitchClass(hostRoot);
    result.mask = hostMask;
    result.overridden = false;
    result.valid = true;
    return result;
}

class ScopedShadowScale {
public:
    ScopedShadowScale(void* pitchScaleModel, const RenderState& rs, bool forceSnapVisual) noexcept {
        if (!pitchScaleModel) return;
        auto** slot = reinterpret_cast<uint8_t**>(
            static_cast<uint8_t*>(pitchScaleModel) + kPitchScaleModelScaleOffset);
        uint8_t* orig = *slot;
        if (!orig || orig[kScaleInScaleOnlyOffset] != 0) return;

        const EffectiveScale eff = ResolveEffectiveScaleFromState(pitchScaleModel, rs);
        const bool needSnap = forceSnapVisual && (orig[kScaleSnapOffset] == 0);
        const bool needOverride = eff.overridden && eff.valid;
        if (!needSnap && !needOverride) return;

        std::memcpy(shadow_, orig, kScaleShadowCopySize);
        if (needOverride) {
            std::memcpy(shadow_ + kScaleRootNoteOffset, &eff.root, sizeof(eff.root));
            std::memcpy(shadow_ + kScaleMaskOffset, &eff.mask, sizeof(eff.mask));
        }
        if (needSnap) {
            shadow_[kScaleSnapOffset] = 1;
        }
        slot_ = slot;
        orig_ = orig;
        *slot_ = shadow_;
    }

    ~ScopedShadowScale() noexcept {
        if (slot_) *slot_ = orig_;
    }

    ScopedShadowScale(const ScopedShadowScale&) = delete;
    ScopedShadowScale& operator=(const ScopedShadowScale&) = delete;

private:
    alignas(16) uint8_t shadow_[kScaleShadowCopySize] = {};
    uint8_t** slot_ = nullptr;
    uint8_t* orig_ = nullptr;
};

class ScopedRootMarkFlag {
public:
    ScopedRootMarkFlag(void* keyboardRenderer, bool enable) noexcept {
        if (!keyboardRenderer || !enable) return;
        flagPtr_ = static_cast<uint8_t*>(keyboardRenderer) + kKeyboardRootMarkFlagOffset;
        origValue_ = *flagPtr_;
        if (origValue_ == 0) {
            *flagPtr_ = 1;
            modified_ = true;
        }
    }

    ~ScopedRootMarkFlag() noexcept {
        if (modified_ && flagPtr_) *flagPtr_ = origValue_;
    }

    ScopedRootMarkFlag(const ScopedRootMarkFlag&) = delete;
    ScopedRootMarkFlag& operator=(const ScopedRootMarkFlag&) = delete;

private:
    uint8_t* flagPtr_ = nullptr;
    uint8_t origValue_ = 0;
    bool modified_ = false;
};

class ScopedKeyboardFontSize {
public:
    ScopedKeyboardFontSize(void* keyboardRenderer, float newSize) noexcept {
        if (!keyboardRenderer || newSize <= 0.0f) return;
        sizePtr_ = reinterpret_cast<float*>(
            static_cast<uint8_t*>(keyboardRenderer) + kKeyboardFontSizeOffset);
        origSize_ = *sizePtr_;
        *sizePtr_ = newSize;
        modified_ = true;
    }

    ~ScopedKeyboardFontSize() noexcept {
        if (modified_ && sizePtr_) *sizePtr_ = origSize_;
    }

    ScopedKeyboardFontSize(const ScopedKeyboardFontSize&) = delete;
    ScopedKeyboardFontSize& operator=(const ScopedKeyboardFontSize&) = delete;

private:
    float* sizePtr_ = nullptr;
    float origSize_ = 0.0f;
    bool modified_ = false;
};

void EnsureDegreeStringCache() noexcept {
    if (g_degreeCacheReady || !g_degreeToStringFn) return;
    using GetEmptyStringFn = void* (*)();
    using CloneMutableFn = void* (*)(void*);
    using AppendEncodedFn = void (*)(void*, uint32_t, const char*, int32_t);
    using GetPtrFn = const void* (*)(void*);

    GetEmptyStringFn getEmptyStrFn = nullptr;
    if (HMODULE cclText = GetModuleHandleW(L"ccltext.dll")) {
        getEmptyStrFn = reinterpret_cast<GetEmptyStringFn>(GetProcAddress(cclText, "CCLGetEmptyString"));
    }

    for (int i = 0; i < 12; ++i) {
        g_degreeToStringFn(&g_romanDegreeCache[i], i);

        // 从 ccltext.dll 官方导出的空串复制独立可变 IStringBuffer，再调用 +0xC8 追加阿拉伯数字，
        // 避免在罗马数字后二次追加导致 "I1 / II2 / III3" 叠加显示
        if (getEmptyStrFn) {
            void* emptyBuf = getEmptyStrFn();
            if (emptyBuf) {
                void* mutableBuf = GetVtableMethod<CloneMutableFn>(
                    emptyBuf, kStringBufCloneMutableVtableOffset)(emptyBuf);
                if (mutableBuf) {
                    char numBuf[8] = {};
                    std::snprintf(numBuf, sizeof(numBuf), "%d", i + 1);
                    GetVtableMethod<AppendEncodedFn>(mutableBuf, kStringBufAppendEncodedVtableOffset)(
                        mutableBuf, kStringEncodingAscii, numBuf, -1);
                    g_arabicDegreeCache[i].buf = mutableBuf;
                    g_arabicDegreeCache[i].ptr = GetVtableMethod<GetPtrFn>(
                        mutableBuf, kStringBufGetPtrVtableOffset)(mutableBuf);
                }
            }
        }
    }
    g_degreeCacheReady = true;
}

void ReleaseDegreeStringCache() noexcept {
    if (!g_degreeCacheReady) return;
    using ReleaseFn = void (*)(void*);
    for (int i = 0; i < 12; ++i) {
        if (g_romanDegreeCache[i].buf) {
            GetVtableMethod<ReleaseFn>(g_romanDegreeCache[i].buf, kComReleaseVtableOffset)(g_romanDegreeCache[i].buf);
            g_romanDegreeCache[i] = {};
        }
        if (g_arabicDegreeCache[i].buf) {
            GetVtableMethod<ReleaseFn>(g_arabicDegreeCache[i].buf, kComReleaseVtableOffset)(g_arabicDegreeCache[i].buf);
            g_arabicDegreeCache[i] = {};
        }
    }
    g_degreeCacheReady = false;
}

void DrawPianoKeyDegrees(
    void* keyboardRenderer,
    void* pitchScaleModel,
    const void* bounds,
    void* graphics,
    const void* clipRect,
    const RenderState& rs) noexcept {
    const int degreeMode = rs.scaleDegreeMode;
    if (degreeMode <= 0 || !keyboardRenderer || !pitchScaleModel || !bounds || !graphics || !clipRect ||
        !g_drawKeyLabelFn || !g_degreeToStringFn) {
        return;
    }

    int32_t viewMode = 0;
    int32_t orientation = 0;
    std::memcpy(&viewMode, static_cast<const uint8_t*>(keyboardRenderer) + kKeyboardViewModeOffset, sizeof(viewMode));
    std::memcpy(&orientation, static_cast<const uint8_t*>(pitchScaleModel) + kPitchScaleModelOrientationOffset, sizeof(orientation));
    if (viewMode != 0 || orientation != 0) return;

    double rowScale = 0.0;
    std::memcpy(&rowScale, static_cast<const uint8_t*>(pitchScaleModel) + kPitchScaleModelRowScaleOffset, sizeof(rowScale));
    if (rowScale <= 0.0) return;
    const double rowHeight = 1.0 / rowScale;
    if (rowHeight < 10.0) return;

    const EffectiveScale eff = ResolveEffectiveScaleFromState(pitchScaleModel, rs);
    if (!eff.valid) return;

    int degreeForPc[12] = {};
    int degCount = 0;
    for (int semi = 0; semi < 12; ++semi) {
        if ((eff.mask & static_cast<uint16_t>(1u << semi)) != 0) {
            ++degCount;
            degreeForPc[(eff.root + semi) % 12] = degCount;
        }
    }
    if (degCount == 0) return;

    EnsureDegreeStringCache();
    const CclString* labelTable = (degreeMode == 1) ? g_arabicDegreeCache : g_romanDegreeCache;

    float origFontSize = 10.0f;
    float minFontSize = 7.0f;
    std::memcpy(&origFontSize, static_cast<const uint8_t*>(keyboardRenderer) + kKeyboardFontSizeOffset, sizeof(origFontSize));
    std::memcpy(&minFontSize, static_cast<const uint8_t*>(keyboardRenderer) + kKeyboardMinFontSizeOffset, sizeof(minFontSize));

    const float whiteCapByRow = static_cast<float>(rowHeight * 0.86);
    const float blackCapByRow = static_cast<float>(rowHeight * 0.78);
    const float whiteFontSize = (std::max)(
        minFontSize,
        (std::min)(whiteCapByRow, (std::min)(15.5f, (std::max)(origFontSize * 1.40f, static_cast<float>(rowHeight * 0.66)))));
    const float blackFontSize = (std::max)(
        minFontSize,
        (std::min)(blackCapByRow, (std::min)(13.5f, (std::max)(origFontSize * 1.24f, static_cast<float>(rowHeight * 0.56)))));

    ScopedKeyboardFontSize fontSizeGuard(keyboardRenderer, whiteFontSize);
    auto* liveFontSizePtr = reinterpret_cast<float*>(
        static_cast<uint8_t*>(keyboardRenderer) + kKeyboardFontSizeOffset);

    RectI32 clip{};
    std::memcpy(&clip, clipRect, sizeof(clip));
    if (clip.right <= clip.left || clip.bottom <= clip.top) {
        return;
    }

    using GetCountFn = int32_t (*)(void*);
    using GetPitchAtFn = int32_t (*)(void*, int32_t);
    using GetKeyRectFn = void (*)(void*, RectI32*, int32_t, void*, const void*);

    auto getCount = GetVtableMethod<GetCountFn>(pitchScaleModel, kPitchScaleModelGetCountVtableOffset);
    auto getPitchAt = GetVtableMethod<GetPitchAtFn>(pitchScaleModel, kPitchScaleModelGetPitchAtVtableOffset);
    auto getKeyRect = GetVtableMethod<GetKeyRectFn>(keyboardRenderer, kKeyboardGetKeyRectVtableOffset);

    const int32_t count = getCount(pitchScaleModel);
    const void* fontPtr = static_cast<const uint8_t*>(keyboardRenderer) + kKeyboardFontOffset;

    struct PendingKeyLabel {
        int32_t midiPitch;
        int32_t degreeIdx;
        RectI32 rect;
        uint8_t invertColor;
        uint8_t rightAlign;
    };

    // 栈上定长分批：按普通白键 / 黑键 / C 键三组绘制，整帧最多切换 3 次字号，避免逐键改字号打断字体缓存
    PendingKeyLabel whiteBatch[128];
    PendingKeyLabel blackBatch[128];
    PendingKeyLabel cKeyBatch[16];
    int whiteCount = 0;
    int blackCount = 0;
    int cKeyCount = 0;
    float cKeyFontSize = whiteFontSize;

    for (int32_t i = 0; i < count; ++i) {
        const int32_t midiPitch = getPitchAt(pitchScaleModel, i);
        const int pc = NormalizePitchClass(midiPitch);
        const int deg = degreeForPc[pc];
        if (deg <= 0 || deg > 12) continue;
        if (!labelTable[deg - 1].buf) continue;

        RectI32 keyRect{};
        getKeyRect(keyboardRenderer, &keyRect, midiPitch, pitchScaleModel, bounds);
        if (keyRect.right <= clip.left || keyRect.left >= clip.right ||
            keyRect.bottom <= clip.top || keyRect.top >= clip.bottom) {
            continue;
        }
        const int32_t keyH = keyRect.bottom - keyRect.top;
        if (keyH < 9) continue;

        const bool isBlack = kIsBlackKey[pc];
        const int32_t keyW = keyRect.right - keyRect.left;
        RectI32 labelRect = keyRect;

        if (!isBlack) {
            if (pc == 0) {
                const int32_t cRightReserve = (keyW >= 54) ? 28 : 22;
                labelRect.left = keyRect.left + 9;
                labelRect.right = keyRect.right - cRightReserve;
                labelRect.top = keyRect.top + (keyH * 46) / 100;
                const float lowerH = static_cast<float>(labelRect.bottom - labelRect.top);
                if (lowerH < 9.0f || labelRect.right - labelRect.left < 10) continue;
                cKeyFontSize = (std::max)(minFontSize, (std::min)(whiteFontSize, lowerH * 0.88f));
                if (cKeyCount < 16) {
                    cKeyBatch[cKeyCount++] = { midiPitch, deg - 1, labelRect, 0, 0 };
                }
            } else {
                const int32_t shift = (keyW >= 42) ? 12 : 7;
                labelRect.right -= shift;
                if (labelRect.right - labelRect.left < 10) continue;
                if (whiteCount < 128) {
                    whiteBatch[whiteCount++] = { midiPitch, deg - 1, labelRect, 0, 1 };
                }
            }
        } else {
            const int32_t shift = (keyW >= 30) ? 8 : 4;
            labelRect.right -= shift;
            if (labelRect.right - labelRect.left < 10) continue;
            if (blackCount < 128) {
                blackBatch[blackCount++] = { midiPitch, deg - 1, labelRect, 1, 1 };
            }
        }
    }

    auto flushBatch = [&](const PendingKeyLabel* batch, int n, float fontSize) noexcept {
        if (n <= 0) return;
        *liveFontSizePtr = fontSize;
        for (int idx = 0; idx < n; ++idx) {
            const PendingKeyLabel& item = batch[idx];
            KeyLabelArgs args{};
            args.midiPitch = item.midiPitch;
            args.text = &labelTable[item.degreeIdx];
            args.keyRect = &item.rect;
            args.font = fontPtr;
            args.invertColor = item.invertColor;
            args.rightAlign = item.rightAlign;
            g_drawKeyLabelFn(keyboardRenderer, pitchScaleModel, graphics, &args);
        }
    };

    flushBatch(whiteBatch, whiteCount, whiteFontSize);
    flushBatch(blackBatch, blackCount, blackFontSize);
    flushBatch(cKeyBatch, cKeyCount, cKeyFontSize);
}

void DetourDrawGrid(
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

    const RenderState rs = LoadRenderState();
    if (!rs.followScale && rs.scaleSource == 0) {
        origFn(pitchScaleModel, graphics, clipRect, bgColor, arg5, arg6, arg7);
        return;
    }
    ScopedShadowScale shadow(pitchScaleModel, rs, rs.followScale);
    origFn(pitchScaleModel, graphics, clipRect, bgColor, arg5, arg6, arg7);
}

void DetourDrawKeyboard(
    void* keyboardRenderer,
    void* pitchScaleModel,
    const void* bounds,
    void* graphics,
    const void* clipRect) {
    ScopedHookCall guard(g_drawKeyboardHook);
    auto origFn = g_drawKeyboardHook.Next<DrawKeyboardFn>();
    if (!origFn) return;
    if (!guard.ShouldRun() || !pitchScaleModel) {
        origFn(keyboardRenderer, pitchScaleModel, bounds, graphics, clipRect);
        return;
    }

    const RenderState rs = LoadRenderState();
    if (!rs.followScale && !rs.rootMark && rs.scaleDegreeMode == 0) {
        origFn(keyboardRenderer, pitchScaleModel, bounds, graphics, clipRect);
        return;
    }
    ScopedRootMarkFlag rootMark(keyboardRenderer, rs.rootMark);
    if (rs.followScale || rs.scaleSource != 0) {
        ScopedShadowScale shadow(pitchScaleModel, rs, rs.followScale);
        origFn(keyboardRenderer, pitchScaleModel, bounds, graphics, clipRect);
    } else {
        origFn(keyboardRenderer, pitchScaleModel, bounds, graphics, clipRect);
    }
    if (rs.scaleDegreeMode > 0) {
        DrawPianoKeyDegrees(keyboardRenderer, pitchScaleModel, bounds, graphics, clipRect, rs);
    }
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

    const bool ok = origFn(musicEventRenderer, out, noteDrawInfo, palette, flags);
    if (!guard.ShouldRun()) return ok;

    const RenderState rs = LoadRenderState();
    if (!ok || !rs.outOfScaleAlert || !musicEventRenderer || !out || !out->noteEventPtr) {
        return ok;
    }

    if (!g_musicEventThemeCache.Matches(musicEventRenderer, "MusicEventTheme")) {
        return ok;
    }

    void* pitchScaleModel = *reinterpret_cast<void**>(
        static_cast<uint8_t*>(musicEventRenderer) + kMusicEventRendererScaleModelOffset);
    const EffectiveScale eff = ResolveEffectiveScaleFromState(pitchScaleModel, rs);
    if (!eff.valid) return ok;

    int32_t midiPitch = 0;
    std::memcpy(&midiPitch, out->noteEventPtr + kNoteEventPitchOffset, sizeof(midiPitch));
    const int pc = NormalizePitchClass(midiPitch);
    const int interval = NormalizePitchClass(pc - eff.root);
    if ((eff.mask & static_cast<uint16_t>(1u << interval)) != 0) {
        return ok;
    }

    uint32_t noteFlags = 0;
    std::memcpy(&noteFlags, out->noteEventPtr + kNoteEventFlagsOffset, sizeof(noteFlags));
    const bool isMuted = (noteFlags & kNoteFlagMuted) != 0;
    const bool isSelected = (noteFlags & kNoteFlagSelected) != 0;
    const bool isLight = rs.pianoRollTheme > 0;

    if (isMuted) {
        out->bodyFillColor = ReplaceRgbPreserveAlpha(out->bodyFillColor, 148, 108, 112);
        out->velocityFillColor = ReplaceRgbPreserveAlpha(out->velocityFillColor, 166, 112, 116);
        out->borderColor = ReplaceRgbPreserveAlpha(out->borderColor, 108, 64, 68);
    } else if (isSelected) {
        out->bodyFillColor = ReplaceRgbPreserveAlpha(out->bodyFillColor, 245, 112, 92);
        out->velocityFillColor = ReplaceRgbPreserveAlpha(out->velocityFillColor, 255, 76, 58);
        out->borderColor = isLight
            ? ReplaceRgbPreserveAlpha(out->borderColor, 128, 18, 22)
            : ReplaceRgbPreserveAlpha(out->borderColor, 255, 232, 184);
    } else if (isLight) {
        out->bodyFillColor = ReplaceRgbPreserveAlpha(out->bodyFillColor, 214, 76, 84);
        out->velocityFillColor = ReplaceRgbPreserveAlpha(out->velocityFillColor, 234, 54, 64);
        out->borderColor = ReplaceRgbPreserveAlpha(out->borderColor, 126, 22, 30);
    } else {
        out->bodyFillColor = ReplaceRgbPreserveAlpha(out->bodyFillColor, 188, 56, 66);
        out->velocityFillColor = ReplaceRgbPreserveAlpha(out->velocityFillColor, 226, 62, 72);
        out->borderColor = ReplaceRgbPreserveAlpha(out->borderColor, 255, 136, 140);
    }
    return ok;
}

void DetourEditorChordsUpdate(void* editorChords) {
    ScopedHookCall guard(g_editorChordsUpdateHook);
    auto origFn = g_editorChordsUpdateHook.Next<EditorChordsUpdateFn>();
    if (!origFn) return;

    origFn(editorChords);
    if (!guard.ShouldRun() || !editorChords || LoadRenderState().scaleSource != 2) return;

    void* buf = *reinterpret_cast<void**>(
        static_cast<uint8_t*>(editorChords) + kEditorChordsCursorBufOffset);
    const auto* rawPtrSlot = *reinterpret_cast<const wchar_t* const* const*>(
        static_cast<uint8_t*>(editorChords) + kEditorChordsCursorPtrOffset);

    uint32_t nextPacked = 0;
    if (buf && rawPtrSlot && *rawPtrSlot) {
        using IsEmptyFn = bool (*)(void*);
        if (!GetVtableMethod<IsEmptyFn>(buf, kStringBufIsEmptyVtableOffset)(buf)) {
            const wchar_t* rawStr = *rawPtrSlot;
            uint64_t hash = 14695981039346656037ull;
            for (const wchar_t* p = rawStr; *p; ++p) {
                hash ^= static_cast<uint64_t>(*p);
                hash *= 1099511628211ull;
            }
            if (hash == g_lastChordTextHash && g_packedChordScale.load(std::memory_order_relaxed) != 0) {
                return;
            }
            g_lastChordTextHash = hash;
            int32_t chordRoot = 0;
            uint16_t chordMask = kMaskMajor;
            if (ParseChordSymbolToScale(rawStr, chordRoot, chordMask)) {
                nextPacked = PackChordScale(chordRoot, chordMask);
            }
        } else {
            g_lastChordTextHash = 0;
        }
    } else {
        g_lastChordTextHash = 0;
    }

    const uint32_t prevPacked = g_packedChordScale.exchange(nextPacked, std::memory_order_relaxed);
    if (prevPacked != nextPacked && LoadRenderState().scaleSource == 2) {
        HostBridge::RequestHostRepaint();
    }
}

class ScaleAssistantMod final : public IMod {
public:
    const char* Id() const noexcept override { return "scale-assistant"; }
    const char* DisplayName() const noexcept override { return "Scale Assistant"; }
    int Priority() const noexcept override { return 10; }

    ModActivationResult Activate(const ModContext& ctx) override {
        ModActivationResult res{};
        res.abiChecksTotal = 10;
        if (!ctx.hostPe) {
            res.detail = "host PE unavailable";
            return res;
        }
        const auto& pe = *ctx.hostPe;

        // 1. Scale Grid（链式挂载 drawGrid，可与 light-piano-roll 无冲突协同）
        bool gridReady = false;
        if (uint8_t* addr = SignatureResolver::ResolvePattern(pe, kPatDrawGrid)) {
            const auto pScale = SignatureResolver::VerifyAbiProbe(pe, addr, kProbeGridScalePtr);
            const auto pSnap = SignatureResolver::VerifyAbiProbe(pe, addr, kProbeGridSnapBranch);
            if (pScale.ok) ++res.abiChecksPassed;
            if (pSnap.ok) ++res.abiChecksPassed;
            if (pScale.ok && pSnap.ok &&
                HookRegistry::RegisterHook(
                    Id(), "drawGrid.scaleGuide", addr,
                    reinterpret_cast<void*>(&DetourDrawGrid),
                    g_drawGridHook, HookPolicy::Chainable, false)) {
                gridReady = true;
                ++res.installedHooks;
            }
        }

        // 2. Piano Keyboard + 琴键首调音级
        bool keyReady = false;
        bool degReady = false;
        if (uint8_t* addr = SignatureResolver::ResolvePattern(pe, kPatDrawKeyboard)) {
            const auto pRoot = SignatureResolver::VerifyAbiProbe(pe, addr, kProbeKeyRootMarkFlag);
            const auto pView = SignatureResolver::VerifyAbiProbe(pe, addr, kProbeKeyViewMode);
            const auto pFont = SignatureResolver::VerifyAbiProbe(pe, addr, kProbeKeyFontSize);
            const auto pScale = SignatureResolver::VerifyAbiProbe(pe, addr, kProbeKeyScalePtr);
            if (pRoot.ok) ++res.abiChecksPassed;
            if (pView.ok) ++res.abiChecksPassed;
            if (pFont.ok) ++res.abiChecksPassed;
            if (pScale.ok) ++res.abiChecksPassed;

            if (pRoot.ok && pScale.ok) {
                if (pView.ok && pFont.ok) {
                    uint8_t* labelAddr = SignatureResolver::ResolvePattern(pe, kPatDrawKeyLabel);
                    uint8_t* degAddr = SignatureResolver::ResolvePattern(pe, kPatDegreeToString);
                    if (labelAddr && degAddr) {
                        g_drawKeyLabelFn = reinterpret_cast<DrawKeyLabelFn>(labelAddr);
                        g_degreeToStringFn = reinterpret_cast<DegreeToStringFn>(degAddr);
                        degReady = true;
                    }
                }
                if (HookRegistry::RegisterHook(
                        Id(), "drawKeyboard", addr,
                        reinterpret_cast<void*>(&DetourDrawKeyboard),
                        g_drawKeyboardHook, HookPolicy::Exclusive, false)) {
                    keyReady = true;
                    ++res.installedHooks;
                }
            }
        }

        // 3. Out-of-Scale Note Alert
        bool alertReady = false;
        if (uint8_t* addr = SignatureResolver::ResolvePattern(pe, kPatComputeNoteColors)) {
            const auto pFlags = SignatureResolver::VerifyAbiProbe(pe, addr, kProbeNoteFlagsOffset);
            const auto pScalePitch = SignatureResolver::VerifyAbiProbe(pe, addr, kProbeNoteScaleModelAndPitch);
            if (pFlags.ok) ++res.abiChecksPassed;
            if (pScalePitch.ok) ++res.abiChecksPassed;
            if (pFlags.ok && pScalePitch.ok) {
                g_musicEventThemeCache.Reset();
                if (HookRegistry::RegisterHook(
                        Id(), "computeNoteColors", addr,
                        reinterpret_cast<void*>(&DetourComputeNoteColors),
                        g_computeNoteColorsHook, HookPolicy::Chainable, false)) {
                    alertReady = true;
                    ++res.installedHooks;
                }
            }
        }

        // 4. Chord Track Scale Follow
        bool chordReady = false;
        if (uint8_t* addr = SignatureResolver::ResolvePattern(pe, kPatEditorChordsUpdate)) {
            const auto pBuf = SignatureResolver::VerifyAbiProbe(pe, addr, kProbeChordCursorBuf);
            const auto pPtr = SignatureResolver::VerifyAbiProbe(pe, addr, kProbeChordCursorPtr);
            if (pBuf.ok) ++res.abiChecksPassed;
            if (pPtr.ok) ++res.abiChecksPassed;
            if (pBuf.ok && pPtr.ok &&
                HookRegistry::RegisterHook(
                    Id(), "editorChordsUpdate", addr,
                    reinterpret_cast<void*>(&DetourEditorChordsUpdate),
                    g_editorChordsUpdateHook, HookPolicy::Exclusive, false)) {
                chordReady = true;
                ++res.installedHooks;
            }
        }

        if (res.installedHooks == 0) {
            res.status = ModHealthStatus::Skipped;
            res.detail = "no scale-assistant signatures/ABI checks passed";
            return res;
        }

        res.status = (gridReady && keyReady && degReady && alertReady && chordReady)
            ? ModHealthStatus::Active
            : ModHealthStatus::Degraded;
        std::ostringstream oss;
        oss << "grid=" << (gridReady ? 1 : 0)
            << ", key=" << (keyReady ? 1 : 0)
            << ", deg=" << (degReady ? 1 : 0)
            << ", alert=" << (alertReady ? 1 : 0)
            << ", chordFollow=" << (chordReady ? 1 : 0);
        res.detail = oss.str();
        return res;
    }

    void OnStateChanged(const StateSnapshot& state) override {
        const bool modEnabled = IsEnabledInState(state);
        RenderState rs{};
        if (modEnabled) {
            rs.followScale = state.GetBool("follow_scale", false);
            rs.rootMark = state.GetBool("root_mark", false);
            rs.outOfScaleAlert = state.GetBool("out_of_scale_alert", false);
            rs.scaleDegreeMode = state.GetInt("scale_degree_mode", 0, 2, 0);
            rs.scaleSource = state.GetInt("scale_source", 0, 2, 0);
            rs.customRoot = state.GetInt("custom_root", 0, 11, 0);
            const bool lightModOn = state.GetBool("somf_master_enabled", true) &&
                                    state.GetBool("mod_light_piano_roll_enabled", true);
            rs.pianoRollTheme = lightModOn ? state.GetInt("piano_roll_theme", 0, 3, 0) : 0;
            const uint32_t mask = state.GetHexU32("custom_scale_mask", kMaskMajor) & 0x0FFFu;
            rs.customScaleMask = (mask != 0) ? static_cast<uint16_t>(mask) : kMaskMajor;
        }
        g_packedRenderState.store(PackRenderState(rs), std::memory_order_release);

        // 细粒度物理启停：每个 Hook 仅在对应功能实际开启时挂载，关闭后彻底恢复宿主原始入口字节
        if (g_drawGridHook.IsRegistered()) {
            HookRegistry::SetHookEnabled(g_drawGridHook, modEnabled && (rs.followScale || rs.scaleSource != 0));
        }
        if (g_drawKeyboardHook.IsRegistered()) {
            HookRegistry::SetHookEnabled(
                g_drawKeyboardHook,
                modEnabled && (rs.followScale || rs.rootMark || rs.scaleDegreeMode > 0));
        }
        if (g_computeNoteColorsHook.IsRegistered()) {
            HookRegistry::SetHookEnabled(g_computeNoteColorsHook, modEnabled && rs.outOfScaleAlert);
        }
        if (g_editorChordsUpdateHook.IsRegistered()) {
            HookRegistry::SetHookEnabled(g_editorChordsUpdateHook, modEnabled && (rs.scaleSource == 2));
        }
    }

    void OnPostDisable(bool isProcessTerminating) override {
        if (!isProcessTerminating) {
            ReleaseDegreeStringCache();
        }
        g_drawKeyLabelFn = nullptr;
        g_degreeToStringFn = nullptr;
    }
};

} // namespace

} // namespace somf::mods::scale_assistant

SOMF_REGISTER_MOD(somf::mods::scale_assistant::ScaleAssistantMod)
