// The bars under the name tags, all in one 2D sprite of the game's (as watch_bar.cpp's: the class, the two sets by turns
// and why are told there). It lies under every part of the HUD, so no name covers a gauge or a message. The picture is a
// round end and a plain middle, made here; the colours are on the pieces' corners.

#include "name_tag_bars.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "common.hpp"
#include "face_file.hpp"
#include "menu_drawing.hpp"
#include "party_hud.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kSpriteTable = 0x5B1A70, kSeqInit = 0x191D50, kSpriteSetUp = 0x16A900, kSeqSet = 0x192EB0, kSeqLook = 0x193280,
                         kSpritePos = 0x16B2A0;
constexpr int kSpriteFns = 5, kDrawFn = 2;
constexpr std::uintptr_t kSeq = 0x20, kFlags = 0x10, kEdge = 0x1DC, kSize = 0x1D0;
constexpr std::uint32_t kLetGo = 1, kStays = 0x80;
constexpr std::uint8_t kSetUpBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x48};
constexpr std::uint8_t kSeqInitBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0xE8, 0x22, 0x36, 0x00, 0x00, 0x48, 0x8D};
constexpr std::uint8_t kSeqSetBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xDA, 0x48, 0x8B, 0xF9};
constexpr std::uint8_t kSeqLookBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0xE8, 0xC2, 0xED, 0xFF, 0xFF, 0xC7, 0x83};
constexpr std::uint8_t kPictureBytes[] = {0x4C, 0x8B, 0xDC, 0x57, 0x48, 0x83, 0xEC, 0x60, 0x48, 0x8B, 0xF9, 0x48, 0x63, 0x49, 0x10, 0x83};

constexpr int kBlock = 0x3F70;  // our place for the picture (the name bar's: 0x3F80)
constexpr int kLayer = 0x100;   // under the HUD's own parts (0x32C8 and more)
constexpr int kGroup = 0x57;
constexpr ULONGLONG kStillShown = 250;  // ms: nobody asked for them since (a room load): they don't draw

constexpr int kSide = 64, kRadius = 30;  // the picture: a disc's left half, then plain; two clear rows at the top and bottom
constexpr menu2d::Cut kEndCut{2, 0, 32, kSide}, kPlainCut{40, 0, 56, kSide};
constexpr float kDark = 0.62f;               // of the player's colour: the bright name stands on it
constexpr std::uint32_t kThrough = 0x60;     // 0x80 = solid

using SeqInitFn = void(__fastcall*)(std::uintptr_t);
using SetUpFn = void(__fastcall*)(std::uintptr_t, int, const void*, void*, int, int, int);
using SeqSetFn = void(__fastcall*)(std::uintptr_t, const void*, void*);
using SeqLookFn = void(__fastcall*)(std::uintptr_t, int);
using PosFn = void(__fastcall*)(std::uintptr_t, int, int);
using SpriteFn = void(__fastcall*)(std::uintptr_t);

struct Sprite {
    alignas(16) std::uint8_t bytes[0x200];
};
Sprite g_sets[2] {};
int g_set = 0;
bool g_built = false;  // g_sets[g_set] is in the HUD's list
int g_ok = -1;
void* g_fns[kSpriteFns] {};
SpriteFn g_realDraw = nullptr;
std::vector<std::uint8_t> g_picture, g_start, g_layout[2];
alignas(16) std::uint8_t g_texture[0x100] {};
int g_turn = 0;           // the layouts by turns: the one drawn from stays as it is
ULONGLONG g_askedAt = 0;  // 0: hidden
void (*g_text)() = nullptr;

std::uintptr_t At(Sprite& s) { return reinterpret_cast<std::uintptr_t>(s.bytes); }
template <typename T>
void Put(std::uintptr_t a, T v) { *reinterpret_cast<volatile T*>(a) = v; }
template <typename F>
F Fn(std::uintptr_t rva) { return reinterpret_cast<F>(GameBase() + rva); }

void __fastcall Draw(std::uintptr_t sprite) {
    if (!g_askedAt || GetTickCount64() - g_askedAt >= kStillShown || At(g_sets[g_set]) != sprite) return;
    g_realDraw(sprite);
    if (g_text) g_text();
}

// As the game keeps such pictures (IMGD, 256 colours): white, and how solid it is.
void MakeThePicture() {
    constexpr std::uint32_t kPixels = kSide * kSide;
    const std::uint32_t head[16] = {face_fit::kImgd, 0x100, 0x40, kPixels, 0x40 + kPixels, 0x400, 0xFFFFFFFF, kSide | kSide << 16,
                                    6 | 6 << 16 /* 2^6 x 2^6 */, 1 | 0x13 << 16, 0xFFFFFFFF, 0x100010, 1, 0x30005, 0, 3};
    g_picture.assign(0x40 + kPixels + 0x400, 0);
    std::memcpy(g_picture.data(), head, sizeof(head));
    for (int y = 0; y < kSide; ++y)
        for (int x = 0; x < kSide; ++x) {
            const float dx = std::min(0.0f, static_cast<float>(x) + 0.5f - kSide / 2), dy = static_cast<float>(y) + 0.5f - kSide / 2;
            g_picture[0x40 + y * kSide + x] = static_cast<std::uint8_t>(std::clamp(kRadius + 0.5f - std::sqrt(dx * dx + dy * dy), 0.0f, 1.0f) * 255);
        }
    for (int c = 0; c < 256; ++c) {
        const int place = (c & 0x18) == 0x08 ? c + 8 : (c & 0x18) == 0x10 ? c - 8 : c;  // as the PS2 kept them (watch_bar.cpp)
        std::uint8_t* p = g_picture.data() + 0x40 + kPixels + place * 4;
        p[0] = p[1] = p[2] = 0xFF;
        p[3] = static_cast<std::uint8_t>((c * 128 + 127) / 255);
    }
    menu2d::Drawing nothing;
    nothing.Quad(kPlainCut, {0, 0, 1, 1}, menu2d::All(0));
    g_start = nothing.Bytes();
}

bool CodeOk() {
    if (g_ok < 0) {
        g_ok = ExeCodeIs(kSpriteSetUp, kSetUpBytes, sizeof(kSetUpBytes)) && ExeCodeIs(kSeqInit, kSeqInitBytes, sizeof(kSeqInitBytes)) &&
               ExeCodeIs(kSeqSet, kSeqSetBytes, sizeof(kSeqSetBytes)) && ExeCodeIs(kSeqLook, kSeqLookBytes, sizeof(kSeqLookBytes)) &&
               ExeCodeIs(0x190680, kPictureBytes, sizeof(kPictureBytes));
        if (g_ok) MakeThePicture();
        else LogLine("name tags: the game's code is not the one we know: no bars under them");
    }
    return g_ok == 1;
}

// False when the game's code faulted.
bool Make(Sprite& sprite) {
    __try {
        static bool pictureMade = false;
        if (!pictureMade) MakePicture(reinterpret_cast<std::uintptr_t>(g_picture.data()));
        pictureMade = true;
        PictureToTexture(g_texture, reinterpret_cast<std::uintptr_t>(g_picture.data()), kBlock);
        void* const* real = reinterpret_cast<void* const*>(GameBase() + kSpriteTable);
        for (int i = 0; i < kSpriteFns; ++i) g_fns[i] = real[i];
        g_realDraw = reinterpret_cast<SpriteFn>(real[kDrawFn]);
        g_fns[kDrawFn] = reinterpret_cast<void*>(&Draw);
        std::memset(&sprite, 0, sizeof(sprite));
        const std::uintptr_t s = At(sprite);
        Put<void*>(s, g_fns);
        Fn<SeqInitFn>(kSeqInit)(s + kSeq);
        Put<std::uint32_t>(s + kEdge, 0);
        Fn<SetUpFn>(kSpriteSetUp)(s, kLayer, g_start.data(), g_texture, 0, kGroup, 0);
        Fn<PosFn>(kSpritePos)(s, 0, 0);
        Put<float>(s + kSize, 1.0f / face_fit::kFine);
        Put<std::uint32_t>(s + kFlags, kStays);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool Give(const std::vector<std::uint8_t>& layout) {
    __try {
        const std::uintptr_t seq = At(g_sets[g_set]) + kSeq;
        Fn<SeqSetFn>(kSeqSet)(seq, layout.data(), g_texture);
        Fn<SeqLookFn>(kSeqLook)(seq, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void LetGo(Sprite& sprite) {
    __try {
        Put<std::uint32_t>(At(sprite) + kFlags, *reinterpret_cast<std::uint32_t*>(sprite.bytes + kFlags) | kLetGo);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

}  // namespace

void NameTagBarsHudBuilt() {
    g_built = false;
    g_askedAt = 0;
    if (!CodeOk()) return;
    const int next = g_set ^ 1;
    if (HudListHas(At(g_sets[next]))) return;  // the list still has the last one: plain names in this room
    g_set = next;
    g_built = Make(g_sets[next]);
    static bool said = false;
    if (!g_built) LogLine("name tags: making their bars faulted: plain names instead");
    else if (!said) LogLine("name tags: their bars are made");
    said = said || g_built;
}

void NameTagBarsHudGone() {
    if (g_built) LetGo(g_sets[g_set]);
    g_built = false;
    g_askedAt = 0;
}

bool NameTagBarsShow(const NameTagBar* bars, int count, void (*text)()) {
    if (!g_built) return false;
    if (count <= 0) {
        g_askedAt = 0;
        return true;
    }
    menu2d::Drawing d;
    for (int i = 0; i < count; ++i) {
        const NameTagBar& b = bars[i];
        std::uint32_t c = static_cast<std::uint32_t>(static_cast<float>(kThrough) * b.part) << 24;  // 0x80 is the picture's own white
        for (int s = 0; s < 24; s += 8) c |= static_cast<std::uint32_t>(static_cast<float>(b.color >> s & 0xFF) * kDark * 128 / 255) << s;
        const float x = static_cast<float>(b.left), top = static_cast<float>(b.middle) - kTagBarHigh / 2, bottom = top + kTagBarHigh;
        const float fade = x + b.wide - kTagBarFade;
        d.Quad(kEndCut, {x, top, x + kTagBarRound, bottom}, menu2d::All(c));
        d.Quad(kPlainCut, {x + kTagBarRound, top, fade, bottom}, menu2d::All(c));
        d.Quad(kPlainCut, {fade, top, x + b.wide, bottom}, menu2d::Across(c, c & 0xFFFFFF));
    }
    g_turn ^= 1;
    g_layout[g_turn] = d.Bytes();
    if (!Give(g_layout[g_turn])) {
        LogLine("name tags: drawing their bars faulted: plain names instead");
        NameTagBarsHudGone();
        return false;
    }
    g_text = text;
    g_askedAt = GetTickCount64();
    return true;
}

}  // namespace kh2coop
