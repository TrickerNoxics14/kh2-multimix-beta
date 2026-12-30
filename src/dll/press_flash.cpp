// The flash of a reaction command's press (press_flash.hpp). Sprites of the game's own 2D class (exe+0x5B1A70) in memory of
// ours, put in the HUD's list when the game builds its HUD and used by turns, as watch_bar.cpp does and explains. They sit on
// the prompt's triangle: the game's marker for it (menu +0xB20) knows its place on the screen, frame by frame.

#include "press_flash.hpp"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <vector>

#include "common.hpp"
#include "face_file.hpp"
#include "name_tags.hpp"
#include "offsets.hpp"
#include "party_hud.hpp"
#include "party_link.hpp"
#include "press_flash_art.hpp"

namespace kh2coop {
namespace {

using Addr = std::uintptr_t;
using press_art::Stars;

// The game's sprite (as in watch_bar.cpp).
constexpr Addr kSpriteTable = 0x5B1A70;  // its functions: 0 gone from the list, 1 update, 2 draw, 3 delete, 4 let go
constexpr int kSpriteFns = 5, kUpdateFn = 1, kDrawFn = 2;
constexpr Addr kSeqInit = 0x191D50;      // (sprite + 0x20)
constexpr Addr kSpriteSetUp = 0x16A900;  // (sprite, layer, layout, texture, look, group, x of a wide screen's edge)
constexpr Addr kSeqLook = 0x193280;      // (sprite + 0x20, look)
constexpr Addr kSpritePos = 0x16B2A0;    // (sprite, x, y)
constexpr Addr kSpriteTint = 0x16B250;   // (sprite, red, green, blue, solid): 1 is the picture's own
constexpr Addr kSeq = 0x20, kFlags = 0x10, kEdge = 0x1DC, kSize = 0x1D0;
constexpr std::uint32_t kLetGo = 1, kStays = 0x80;
constexpr std::uint8_t kSetUpBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x48};
constexpr std::uint8_t kSeqInitBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0xE8, 0x22, 0x36, 0x00, 0x00, 0x48, 0x8D};
constexpr std::uint8_t kSeqLookBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0xE8, 0xC2, 0xED, 0xFF, 0xFF, 0xC7, 0x83};
constexpr std::uint8_t kTintBytes[] = {0x48, 0x83, 0xC1, 0x20, 0xE9, 0x57, 0x7F, 0x02, 0x00};
constexpr std::uint8_t kPictureBytes[] = {0x4C, 0x8B, 0xDC, 0x57, 0x48, 0x83, 0xEC, 0x60, 0x48, 0x8B, 0xF9, 0x48, 0x63, 0x49, 0x10, 0x83};
constexpr Addr kSound = 0x1DD170;        // (number, 0): a sound of the menus' own bank
constexpr std::uint8_t kSoundBytes[] = {0x48, 0x83, 0xEC, 0x38, 0x44, 0x8B, 0xC2, 0xC7, 0x44, 0x24, 0x20, 0x40, 0x00, 0x00, 0x00, 0x8B};
constexpr int kTakenSound = 2;           // the one of a choice in a menu

// The prompt in the command menu and its triangle.
constexpr Addr kMenu = static_cast<Addr>(::kh2coop::offsets::kExe_2A10620);
constexpr Addr kMarker = 0xB20, kCommand = 0xB42, kUsable = 0xB45;
constexpr Addr kMarkerX = 0x1C0, kMarkerY = 0x1C4, kMovedX = 0x1C8, kMovedY = 0x1CC;

constexpr int kBlock = 0x3F60;        // our picture's place; no other picture of the moment has it (watch_bar.cpp: 0x3F80)
constexpr int kLayer = 0xFA3;         // over the triangle, its button and its word (0xFA0 to 0xFA2)
constexpr int kGroup = 0x57;          // no part of the HUD's is in it
constexpr int kSprites = Stars::kCount + 1, kLeavingAt = Stars::kCount;

struct Set {
    alignas(16) std::uint8_t sprite[kSprites][0x200];
};
Set g_sets[2] {};
int g_set = 0;
bool g_built = false;  // g_sets[g_set] is in the HUD's list
void* g_fns[kSpriteFns] {};
using SpriteFn = void(__fastcall*)(Addr);
SpriteFn g_realUpdate = nullptr, g_realDraw = nullptr;

int g_ok = -1, g_soundOk = -1;  // the game's code is the one we know (-1: not looked at yet)
std::vector<std::uint8_t> g_picture, g_layout;
alignas(16) std::uint8_t g_texture[0x100] {};

Stars g_stars;
int g_leaver = -1;           // whose color the leaving triangle has
ULONGLONG g_leavesAt = 0;
int g_x = 0, g_y = 0;        // where the prompt is, or was last
ULONGLONG g_seenAt = 0;
int g_leaveX = 0, g_leaveY = 0;
int g_logs = 0;

Addr At(std::uint8_t* sprite) { return reinterpret_cast<Addr>(sprite); }
template <typename T>
void Put(Addr a, T v) { *reinterpret_cast<volatile T*>(a) = v; }
template <typename T>
T Get(Addr a) { return *reinterpret_cast<const volatile T*>(a); }
template <typename F>
F Fn(Addr rva) { return reinterpret_cast<F>(GameBase() + rva); }

int PlaceOf(Addr sprite) {
    for (int i = 0; i < kSprites; ++i)
        if (At(g_sets[g_set].sprite[i]) == sprite) return i;
    return -1;
}

void FollowPrompt() {
    __try {
        const Addr menu = GameBase() + kMenu, marker = Get<Addr>(menu + kMarker);
        if (!marker || !Get<std::uint16_t>(menu + kCommand)) return;
        g_x = Get<int>(marker + kMarkerX) + Get<int>(marker + kMovedX);
        g_y = Get<int>(marker + kMarkerY) + Get<int>(marker + kMovedY);
        g_seenAt = GetTickCount64();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// The sprite's place, size and light now. false: it doesn't show.
bool Dress(Addr sprite, int place) {
    const ULONGLONG now = GetTickCount64();
    press_art::Shape shape;
    int x = g_x, y = g_y;
    if (place == kLeavingAt) {
        if (g_leaver < 0 || now - g_leavesAt >= press_art::kLeaves) return false;
        shape = press_art::LeavingAt(static_cast<float>(now - g_leavesAt) / press_art::kLeaves);
        x = g_leaveX, y = g_leaveY;
    } else {
        Stars::Star& s = g_stars[place];
        if (!Stars::Burns(s, now)) return false;
        shape = press_art::StarAt(static_cast<float>(now - s.since) / Stars::kBurns);
        if (s.changed) Fn<void(__fastcall*)(Addr, int)>(kSeqLook)(sprite + kSeq, press_art::LookOf(s.player, s.look));
        s.changed = false;
    }
    Fn<void(__fastcall*)(Addr, int, int)>(kSpritePos)(sprite, x, y);
    Put<float>(sprite + kSize, shape.size / face_fit::kFine);
    Fn<void(__fastcall*)(Addr, float, float, float, float)>(kSpriteTint)(sprite, 1, 1, 1, shape.solid);
    return true;
}

void __fastcall Update(Addr sprite) {
    const int place = PlaceOf(sprite);
    if (place == 0) FollowPrompt();
    if (place >= 0) Dress(sprite, place);
    g_realUpdate(sprite);
}
void __fastcall Draw(Addr sprite) {
    const int place = PlaceOf(sprite);
    if (place < 0) return;
    if (place == 0) FollowPrompt();
    if (Dress(sprite, place)) g_realDraw(sprite);
}

bool CodeOk() {
    if (g_ok < 0) {
        g_ok = ExeCodeIs(kSpriteSetUp, kSetUpBytes, sizeof kSetUpBytes) && ExeCodeIs(kSeqInit, kSeqInitBytes, sizeof kSeqInitBytes) &&
               ExeCodeIs(kSeqLook, kSeqLookBytes, sizeof kSeqLookBytes) && ExeCodeIs(kSpriteTint, kTintBytes, sizeof kTintBytes) &&
               ExeCodeIs(0x190680, kPictureBytes, sizeof kPictureBytes);
        if (g_ok) {
            g_picture = press_art::Picture();
            std::uint32_t colors[press_art::kPlayers];
            for (unsigned p = 0; p < press_art::kPlayers; ++p) colors[p] = NameTagsPlayerColor(p);
            g_layout = press_art::Layout(colors);
        } else {
            LogLine("press flash: the game's code is not the one we know: presses don't flash");
        }
    }
    return g_ok == 1;
}

// False when the game's code faulted.
bool MakeSprites(Set& set) {
    __try {
        static bool pictureMade = false;
        if (!pictureMade) MakePicture(reinterpret_cast<Addr>(g_picture.data()));
        pictureMade = true;
        PictureToTexture(g_texture, reinterpret_cast<Addr>(g_picture.data()), kBlock);
        void* const* real = reinterpret_cast<void* const*>(GameBase() + kSpriteTable);
        std::copy(real, real + kSpriteFns, g_fns);
        g_realUpdate = reinterpret_cast<SpriteFn>(real[kUpdateFn]);
        g_realDraw = reinterpret_cast<SpriteFn>(real[kDrawFn]);
        g_fns[kUpdateFn] = reinterpret_cast<void*>(&Update);
        g_fns[kDrawFn] = reinterpret_cast<void*>(&Draw);
        std::memset(&set, 0, sizeof set);
        for (std::uint8_t* s : set.sprite) {
            Put<void*>(At(s), g_fns);
            Fn<void(__fastcall*)(Addr)>(kSeqInit)(At(s) + kSeq);
            Put<std::uint32_t>(At(s) + kEdge, 0);
            Fn<void(__fastcall*)(Addr, int, const void*, void*, int, int, int)>(kSpriteSetUp)(At(s), kLayer, g_layout.data(), g_texture, 0, kGroup, 0);
            Put<float>(At(s) + kSize, 1.0f / face_fit::kFine);
            Put<std::uint32_t>(At(s) + kFlags, kStays);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void LetGo(Set& set) {
    __try {
        for (std::uint8_t* s : set.sprite) Put<std::uint32_t>(At(s) + kFlags, Get<std::uint32_t>(At(s) + kFlags) | kLetGo);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool PromptPlaceKnown() { return g_built && g_seenAt != 0 && GetTickCount64() - g_seenAt < 500; }

}  // namespace

void PressFlashHudBuilt() {
    static_assert(press_art::kPlayers >= static_cast<int>(kPartyPlayerCount), "a color for every player");
    g_built = false;
    if (!CodeOk()) return;
    const int next = g_set ^ 1;
    for (std::uint8_t* s : g_sets[next].sprite)
        if (HudListHas(At(s))) {
            if (g_logs++ < 20) LogLine("press flash: the HUD's list still has the last ones: no flashes in this room");
            return;
        }
    g_stars.Clear();
    g_leaver = -1;
    g_seenAt = 0;
    g_set = next;
    g_built = MakeSprites(g_sets[next]);
    if (!g_built) LogLine("press flash: making it faulted: no flashes");
}

void PressFlashHudGone() {
    if (g_built) LetGo(g_sets[g_set]);
    g_built = false;
}

bool PressFlashPromptIs(std::uint32_t command) {
    const Addr menu = GameBase() + kMenu;
    return command != 0 && Get<std::uint16_t>(menu + kCommand) == command && Get<std::uint8_t>(menu + kUsable) < 4;
}

void PressFlash(unsigned player) {
    if (player >= press_art::kPlayers || !PromptPlaceKnown()) return;
    g_stars.Press(static_cast<int>(player), GetTickCount64());
    if (g_logs++ < 40) LogLine("press flash: P%u at %d,%d", player + 1, g_x, g_y);
}

void PressFlashTaken(unsigned player) {
    if (player >= press_art::kPlayers || !PromptPlaceKnown()) return;
    PressFlash(player);
    if (g_soundOk < 0) g_soundOk = ExeCodeIs(kSound, kSoundBytes, sizeof kSoundBytes);
    __try {
        Fn<void(__fastcall*)(Addr, int)>(kSeqLook)(At(g_sets[g_set].sprite[kLeavingAt]) + kSeq,
                                                    press_art::LookOf(static_cast<int>(player), press_art::kLeaving));
        if (g_soundOk == 1) Fn<void(__fastcall*)(int, int)>(kSound)(kTakenSound, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    g_leaver = static_cast<int>(player);
    g_leavesAt = GetTickCount64();
    g_leaveX = g_x, g_leaveY = g_y;
    if (g_logs++ < 40) LogLine("press flash: our prompt leaves in P%u's color", player + 1);
}

}  // namespace kh2coop
