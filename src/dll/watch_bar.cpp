// The name bar while a player who is down watches a friend: a ring with the friend's face, a plate
// with their name, both in the friend's color.
//
// The bar is our own drawing (watch_bar_art.inc). The face is the game's HUD face of the body
// the friend has on this screen (their Drive Form's, Mickey's...), out of that body's own file (face_file.cpp). Its visible
// part goes on the ring's middle: each face sits somewhere else in its picture (face_fit.hpp).
//
// Both are 2D sprites of the game's (the class its HUD parts are made of, exe+0x5B1A70) in memory of ours, put in the
// HUD's list when the game builds its HUD, as party_hud.cpp's extra gauges are. The list keeps a sprite that is let go
// (flag 1) until its next clean-up, so a set of sprites is used again only once the list no longer has it: two sets, by
// turns. They draw only while WatchBarShow is called; the name is drawn by the bar's own draw, so it is on the plate and
// not under it.

#include "watch_bar.hpp"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <vector>

#include "common.hpp"
#include "face_file.hpp"
#include "face_fit.hpp"
#include "name_tags.hpp"
#include "party_hud.hpp"
#include "party_link.hpp"

namespace kh2coop {
namespace {

#include "watch_bar_art.inc"

// The game's sprite.
constexpr std::uintptr_t kSpriteTable = 0x5B1A70;  // its functions: 0 gone from the list, 1 update, 2 draw, 3 delete, 4 let go
constexpr int kSpriteFns = 5, kDrawFn = 2;
constexpr std::uintptr_t kSeqInit = 0x191D50;      // (sprite + 0x20)
constexpr std::uintptr_t kSpriteSetUp = 0x16A900;  // (sprite, layer, layout, texture, look, group, x of a wide screen's edge)
constexpr std::uintptr_t kSeqSet = 0x192EB0;       // (sprite + 0x20, layout, texture)
constexpr std::uintptr_t kSeqLook = 0x193280;      // (sprite + 0x20, look): an animation group of the layout
constexpr std::uintptr_t kSpritePos = 0x16B2A0;    // (sprite, x, y)
constexpr std::uintptr_t kSeq = 0x20, kFlags = 0x10, kEdge = 0x1DC, kSize = 0x1D0;
constexpr std::uint32_t kLetGo = 1, kStays = 0x80, kFrozenOrHidden = 0x18;
constexpr std::uint8_t kSetUpBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x48};
constexpr std::uint8_t kSeqInitBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0xE8, 0x22, 0x36, 0x00, 0x00, 0x48, 0x8D};
constexpr std::uint8_t kSeqSetBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xDA, 0x48, 0x8B, 0xF9};
constexpr std::uint8_t kSeqLookBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0xE8, 0xC2, 0xED, 0xFF, 0xFF, 0xC7, 0x83};
constexpr std::uint8_t kPictureBytes[] = {0x4C, 0x8B, 0xDC, 0x57, 0x48, 0x83, 0xEC, 0x60, 0x48, 0x8B, 0xF9, 0x48, 0x63, 0x49, 0x10, 0x83};

constexpr int kBarBlock = 0x3F80, kFaceBlock = 0x3FA0;  // our places for the pictures (the save menu's face: 0x3FC0)
constexpr int kBarLayer = 0x3400, kFaceLayer = 0x3401;  // over the HUD's own parts (its faces are at 0x32C8)
constexpr int kGroup = 0x57;                            // no part of the HUD's is in it

// Where it goes, in the 2D space: 512 x 416, the middle 256; a unit is 13/12 as wide as it is high.
constexpr float kUnitX = 183.5f / kBarW, kUnitY = kUnitX * 13.0f / 12.0f;
constexpr int kX = 184, kY = 366;     // the ring's middle
constexpr float kFaceAbove = 1.06f, kFaceBelow = 1.0f;  // ring radii: the hair goes over the ring's top, the necklace over
                                                        // its bottom, as Sora's face on the HP ring
constexpr std::uint32_t kNameColor = 0x80FFFFFFu;

constexpr std::uintptr_t kActorRow = 0x918;  // actor: its object row, the model's name at +8
constexpr ULONGLONG kStillShown = 250;       // ms: nobody asked for it since (a room load): it doesn't draw

using SeqInitFn = void(__fastcall*)(std::uintptr_t);
using SetUpFn = void(__fastcall*)(std::uintptr_t, int, const void*, void*, int, int, int);
using SeqSetFn = void(__fastcall*)(std::uintptr_t, const void*, void*);
using SeqLookFn = void(__fastcall*)(std::uintptr_t, int);
using PosFn = void(__fastcall*)(std::uintptr_t, int, int);
using SpriteFn = void(__fastcall*)(std::uintptr_t);

struct Set {
    alignas(16) std::uint8_t bar[0x200];
    alignas(16) std::uint8_t face[0x200];
};
Set g_sets[2] {};
int g_set = 0;
bool g_built = false;             // g_sets[g_set] is in the HUD's list
void* g_barFns[kSpriteFns] {};    // the class's functions with our draws
void* g_faceFns[kSpriteFns] {};
SpriteFn g_realDraw = nullptr;

int g_ok = -1;                    // the game's code is the one we know (-1: not looked at yet)
std::vector<std::uint8_t> g_barPicture, g_barLayout;
std::vector<std::uint8_t> g_faceLayout[2];
alignas(16) std::uint8_t g_barTex[0x100] {}, g_faceTex[2][0x100] {};
int g_faceNext = 0;               // the face's layout and texture by turns: the ones drawn from stay as they are

ULONGLONG g_askedAt = 0;          // the last WatchBarShow, 0: hidden
bool g_hasFace = false;
int g_player = -1, g_slot = -1;
char g_model[32] {};              // the body whose face it shows
int g_logs = 0;

std::uintptr_t At(std::uint8_t* sprite) { return reinterpret_cast<std::uintptr_t>(sprite); }
template <typename T>
void Put(std::uintptr_t a, T v) { *reinterpret_cast<volatile T*>(a) = v; }
template <typename F>
F Fn(std::uintptr_t rva) { return reinterpret_cast<F>(GameBase() + rva); }

bool Shown() { return g_askedAt != 0 && GetTickCount64() - g_askedAt < kStillShown; }

void __fastcall DrawBar(std::uintptr_t sprite) {
    if (!Shown() || At(g_sets[g_set].bar) != sprite) return;
    g_realDraw(sprite);
    ScreenTextDrawNow(g_slot);
}
void __fastcall DrawFace(std::uintptr_t sprite) {
    if (Shown() && g_hasFace && At(g_sets[g_set].face) == sprite) g_realDraw(sprite);
}

// The bar's picture as the game keeps such pictures (IMGD, 256 colors, row after row): the header is the HUD faces' own.
void MakeBarPicture() {
    constexpr std::uint32_t kPixels = static_cast<std::uint32_t>(kBarW) * kBarSheetH;
    const std::uint32_t head[16] = {face_fit::kImgd, 0x100, 0x40, kPixels, 0x40 + kPixels, 0x400, 0xFFFFFFFF, kBarW | kBarSheetH << 16,
                                    9 | 8 << 16 /* 2^9 x 2^8 */, kBarW / 64 | 0x13 << 16, 0xFFFFFFFF, 0x100010, 1, 0x30005, 0, 3};
    g_barPicture.assign(0x40 + kPixels + 0x400, 0);
    std::memcpy(g_barPicture.data(), head, sizeof(head));
    std::size_t at = 0x40;
    for (std::size_t i = 0; i + 1 < sizeof(kBarRuns); i += 2)
        for (int n = kBarRuns[i]; n > 0 && at < 0x40 + kPixels; --n) g_barPicture[at++] = kBarRuns[i + 1];
    for (int c = 0; c < 256; ++c) {
        // in the file each block of 32 has its two middle rows of eight swapped, as the PS2 kept them
        const int place = (c & 0x18) == 0x08 ? c + 8 : (c & 0x18) == 0x10 ? c - 8 : c;
        std::uint8_t* p = g_barPicture.data() + 0x40 + kPixels + place * 4;
        p[0] = p[1] = p[2] = kBarShades[c * 2];
        p[3] = kBarShades[c * 2 + 1];
    }
}

// One look a player: the bar times their color, and its shine over it.
void MakeBarLayout() {
    face_fit::Layout l;
    const face_fit::Rect at = {-kRingX * kUnitX, -kRingY * kUnitY, (kBarW - kRingX) * kUnitX, (kBarH - kRingY) * kUnitY};
    const int light = l.AddPart({0, kBarLightAt, kBarW, kBarLightAt + kBarH}, at, 0x80808080u);
    for (unsigned p = 0; p < kPartyPlayerCount; ++p) {
        const std::uint32_t c = NameTagsPlayerColor(p);
        std::uint32_t tint = 0x80000000u;
        for (int s = 0; s < 24; s += 8) tint |= ((c >> s & 0xFF) * 143 / 255) << s;  // 0x80 is the picture's own; a little brighter
        l.AddLook({l.AddPart({0, 0, kBarW, kBarH}, at, tint), light});
    }
    g_barLayout = l.Bytes();
}

bool CodeOk() {
    if (g_ok < 0) {
        g_ok = ExeCodeIs(kSpriteSetUp, kSetUpBytes, sizeof(kSetUpBytes)) && ExeCodeIs(kSeqInit, kSeqInitBytes, sizeof(kSeqInitBytes)) &&
               ExeCodeIs(kSeqSet, kSeqSetBytes, sizeof(kSeqSetBytes)) && ExeCodeIs(kSeqLook, kSeqLookBytes, sizeof(kSeqLookBytes)) &&
               ExeCodeIs(0x190680, kPictureBytes, sizeof(kPictureBytes));
        if (g_ok) {
            MakeBarPicture();
            MakeBarLayout();
        } else {
            LogLine("name bar: the game's code is not the one we know: the plain name instead");
        }
    }
    return g_ok == 1;
}

// False when the game's code faulted.
bool MakeSprites(Set& set) {
    __try {
        static bool pictureMade = false;
        if (!pictureMade) MakePicture(reinterpret_cast<std::uintptr_t>(g_barPicture.data()));
        pictureMade = true;
        PictureToTexture(g_barTex, reinterpret_cast<std::uintptr_t>(g_barPicture.data()), kBarBlock);
        void* const* real = reinterpret_cast<void* const*>(GameBase() + kSpriteTable);
        for (int i = 0; i < kSpriteFns; ++i) g_barFns[i] = g_faceFns[i] = real[i];
        g_realDraw = reinterpret_cast<SpriteFn>(real[kDrawFn]);
        g_barFns[kDrawFn] = reinterpret_cast<void*>(&DrawBar);
        g_faceFns[kDrawFn] = reinterpret_cast<void*>(&DrawFace);
        std::memset(&set, 0, sizeof(set));
        for (std::uint8_t* s : {set.bar, set.face}) {
            const bool isBar = s == set.bar;
            Put<void*>(At(s), isBar ? g_barFns : g_faceFns);
            Fn<SeqInitFn>(kSeqInit)(At(s) + kSeq);
            Put<std::uint32_t>(At(s) + kEdge, 0);
            // the face's sprite starts on the bar's picture and draws only once it has a face (SetFace)
            Fn<SetUpFn>(kSpriteSetUp)(At(s), isBar ? kBarLayer : kFaceLayer, g_barLayout.data(), g_barTex, 0, kGroup, 0);
            Fn<PosFn>(kSpritePos)(At(s), kX, kY);
            Put<float>(At(s) + kSize, 1.0f / face_fit::kFine);
            Put<std::uint32_t>(At(s) + kFlags, kStays);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool PutFace(const FaceFile& f, int turn) {
    __try {
        PictureToTexture(g_faceTex[turn], f.picture, kFaceBlock);
        const std::uintptr_t sprite = At(g_sets[g_set].face);
        Fn<SeqSetFn>(kSeqSet)(sprite + kSeq, g_faceLayout[turn].data(), g_faceTex[turn]);
        Fn<SeqLookFn>(kSeqLook)(sprite + kSeq, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool PutLook(unsigned player) {
    __try {
        Fn<SeqLookFn>(kSeqLook)(At(g_sets[g_set].bar) + kSeq, static_cast<int>(player));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void LetGo(Set& set) {
    __try {
        for (std::uint8_t* s : {set.bar, set.face}) Put<std::uint32_t>(At(s) + kFlags, *reinterpret_cast<std::uint32_t*>(s + kFlags) | kLetGo);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// The body's model name ("P_EX100"); empty for one we can't read.
void ModelOf(std::uintptr_t actor, char (&out)[32]) {
    out[0] = 0;
    if (!actor) return;
    __try {
        const auto row = *reinterpret_cast<const std::uintptr_t*>(actor + kActorRow);
        if (!IsObjectEntry(row)) return;
        const char* name = reinterpret_cast<const char*>(row + 8);
        int n = 0;
        for (; n < 31 && name[n]; ++n) {
            const char c = name[n];
            if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) {
                n = 0;
                break;
            }
            out[n] = c;
        }
        out[n] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
    }
}

void SetFace(const char* model) {
    strcpy_s(g_model, model);
    char path[48];
    std::snprintf(path, sizeof(path), "obj/%s.a.us", model);
    const FaceFile* f = FaceFromFile(path);
    if (!f) f = FaceFromFile("obj/P_EX100.a.us");  // a body without a face of its own: Sora's
    g_hasFace = false;
    if (!f) return;
    face_fit::Cut cut;
    if (!face_fit::RestingCut(reinterpret_cast<const std::uint8_t*>(f->layout), f->layoutBytes, 3, cut)) {
        if (g_logs++ < 20) LogLine("name bar: %s's face layout can't be read: no face", f->path);
        return;
    }
    face_fit::Rect art;
    const bool read = face_fit::ArtBox(reinterpret_cast<const std::uint8_t*>(f->picture), f->pictureBytes, cut, art);
    if (!read) art = {static_cast<float>(cut.u0), static_cast<float>(cut.v0), static_cast<float>(cut.u1), static_cast<float>(cut.v1)};
    face_fit::Layout l;
    const face_fit::Rect at = face_fit::FitOnRing(cut, art, kRingOuter * kUnitX, kRingOuter * kUnitY, kFaceAbove, kFaceBelow);
    l.AddLook({l.AddPart(cut, at, 0x80808080u)});
    g_faceNext ^= 1;
    g_faceLayout[g_faceNext] = l.Bytes();
    g_hasFace = PutFace(*f, g_faceNext);
    if (g_logs++ < 20)
        LogLine("name bar: face of %s (%s): art %.0f,%.0f-%.0f,%.0f%s, drawn at %.1f,%.1f-%.1f,%.1f%s", model, f->path, art.left, art.top, art.right,
            art.bottom, read ? "" : " (the whole cut: its pixels can't be read)", at.left, at.top, at.right, at.bottom, g_hasFace ? "" : ": FAULT, no face");
}

}  // namespace

void WatchBarHudBuilt() {
    g_built = false;
    if (SettingInt("KH2COOP_WATCH_BAR", 1) != 1 || !CodeOk()) return;
    const int next = g_set ^ 1;
    if (HudListHas(At(g_sets[next].bar)) || HudListHas(At(g_sets[next].face))) {
        if (g_logs++ < 20) LogLine("name bar: the HUD's list still has the last one: the plain name in this room");
        return;
    }
    g_set = next;
    g_built = MakeSprites(g_sets[next]);
    if (!g_built) LogLine("name bar: making it faulted: the plain name instead");
    g_player = -1;
    g_model[0] = 0;
    g_hasFace = false;
}

void WatchBarHudGone() {
    if (g_built) LetGo(g_sets[g_set]);
    g_built = false;
    g_askedAt = 0;
}

bool WatchBarShow(int textSlot, unsigned player, const char* name, std::uintptr_t actor) {
    if (!g_built || player >= kPartyPlayerCount) return false;
    if (static_cast<int>(player) != g_player) {
        if (!PutLook(player)) {
            g_built = false;
            return false;
        }
        g_player = static_cast<int>(player);
    }
    char model[32];
    ModelOf(actor, model);
    if (model[0] && std::strcmp(model, g_model) != 0) SetFace(model);
    const std::size_t letters = std::strlen(name);
    const int size = letters <= 14 ? 0x0D : 0x0B;  // in the plate's middle, with room around it
    ScreenTextSet(textSlot, name, kWatchBarPlateX, kY - (size * 5 + 4) / 8, kNameColor, size, 2, kScreenTextByCaller);
    g_slot = textSlot;
    g_askedAt = GetTickCount64();
    return true;
}

void WatchBarHide() { g_askedAt = 0; }

}  // namespace kh2coop
