// The field keeps running behind our menu while other players are here.
//
// The game runs one "mode" object per screen, each with a task that loops (exe+0x150310): run my own tasks once if my
// state is 1, sleep until the next frame (exe+0x150060). Opening the menu writes 2 (paused) to the field's state, so the
// field's task still wakes every frame and only sleeps again. Here it takes one whole step of the field first: at the
// place in the frame and on the fiber where the game itself runs it, so nothing is left half done. (Calling single actors
// from outside that loop crashes.)
//
// The menu also switches what the two share. For the step each is set as in the field, then put back:
// - 0xB63628: what a new effect belongs to (1 field, 3 menu), and bit 0x4000000 of every live effect ("held"): the menu holds
//   the field's effects. Both sides of it are flipped, so the menu's own effects are held during the step.
// - 0xABCD20: the list the 2D drawing goes to (0xABCD70 is the field's).
// - 0x716A54: the menu's own state. The game asks for the topmost running mode (rumble writes through null without a field).
// - the two pads 0xBF31A0 and their raw records 0xBF3270: empty for the field, the menu's buttons don't move Sora.
//
// No step while: we are alone, the party is paused, the menu closes (it may rebuild the party), its models or any file load, a
// room change or another screen waits, or we are in a Drive Form, a Limit or with a summon (their files share memory with
// the menu's). The menu before a boss (ready_menu.cpp) has no field to run.
//
// The mod's own frame work runs before that step, outside it; LiveMenuField sets the shared values for it, or a motion or an
// effect it starts would belong to the menu (exe+0x1A7B05 faults on those).
//
// In a fight the menu closes by itself: once the game's own battle state is set, which is what makes Start open the fight's
// pause instead, or something hits our Sora. Each page gets the press it closes on (live_menu_rules.hpp), so what the
// player had finished is kept and the page cleans up as it always does.
//
// In a story scene Start opens the game's small menu (Continue / Skip Scene): the scene plays on behind it, with its voices and
// its picture as they are (party_vote.cpp has the votes). It draws none of our own characters, so a Drive Form doesn't matter.
//
// The shop is another mode of the game (exe+0x716B60) and leaves the menu byte 0x9006B0 at 0, which a room change needs set to
// wait: the step sets it. The save screen and the worlds' lists are run by the menu's own mode, like the full menu.
#include "live_menu.hpp"

#include <windows.h>
#include <intrin.h>

#include <cstdint>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "diag_hud.hpp"
#include "live_menu_rules.hpp"
#include "offsets.hpp"
#include "party_link.hpp"
#include "party_vote.hpp"
#include "pause_sync.hpp"
#include "puppet.hpp"
#include "ready_menu.hpp"
#include "tips.hpp"

namespace kh2coop {
namespace {

using live_menu::Press;
using live_menu::Screen;
using Addr = std::uintptr_t;
using u8 = std::uint8_t;
using u32 = std::uint32_t;

constexpr Addr kFnYield = 0x150060, kFnModeLoop = 0x150310, kFnRunTasks = 0x14FC20, kFnToObject = 0x4AD270;
constexpr u8 kSigYield[] = {0x48, 0x8B, 0x41, 0x70, 0x89, 0x50, 0x1C, 0x48, 0x8B, 0x51, 0x58, 0x48, 0x8B, 0x49, 0x70};
constexpr u8 kSigModeLoop[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20};
constexpr u8 kSigRunTasks[] = {0x45, 0x33, 0xC0, 0x33, 0xD2, 0xE9};
constexpr Addr kField = 0x716860, kTasks = 0x08, kState = 0x24, kTaskObject = 0x18;
constexpr Addr kFieldState = kField + kState, kMenu = 0x716A30, kMenuState = kMenu + kState;
constexpr Addr kMenuId = 0x7435D0, kSceneKind = 0x9006B4, kEffectMode = 0xB63628, kDrawList = 0xABCD20, kFieldList = 0xABCD70;
constexpr u8 kSmallMenu = 8, kNoMenu = 0xFF;
constexpr Addr kEffects = 0xB1D988, kEffectFlags = 0x0C, kEffectNext = 0x40;
constexpr u32 kHeld = 0x4000000;
constexpr Addr kMenuCloses = 0xBEE658, kPartyRebuild = 0xBF0E70, kMenuModels = 0xBF0E71, kRoomChange = 0x9BA928, kNextScreen = 0x716B48;
constexpr Addr kFnRebuildRuns = 0x36B7E0, kFnModelsReady = 0x36B820, kFnFilesLoad = 0x39DCC0;
constexpr Addr kPads = 0xBF31A0, kPadSize = 0x68, kPadInput = 0x44, kPadFlags = 0x50;
constexpr Addr kRaw = 0xBF3270, kRawSize = 0x58, kRawInput = 0x4C;
constexpr int kNoPress = -1, kEventBack = -2, kEventStart = -4;  // what a list's input gives
constexpr Addr kHosted = 0x744A50, kHostedNext = 0x744A54, kHostedAfter = 0x744A58, kPage = 0xBEE64C, kPagePhase = 0xBEE650;
constexpr Addr kShop = 0x716B60, kShopDone = 0xB0D3BA, kShopLeaves = 0xABAC59, kMenuByte = 0x9006B0, kAfterMenu = 0x9006B8;
constexpr Addr kLayoutLoads = 0xB66630, kSaveStarts = 0xBEE0C0;  // u16: two bytes
constexpr Addr kActorFlags = 0x18C, kActorState = 0xDE0, kPlayerHp = 0x2A23598;
constexpr u32 kGrabbed = 1u << 14, kStateFalls = 0x0C;
constexpr u32 kPadStartBit = 0x100;
constexpr Addr kDrawQueue = 0x18;  // the 2D pictures queued in a list (its draw task: exe+0x166640)
constexpr Addr kFnDrawLayout = 0x1948C0, kFnSetColour = 0x1931B0, kFnPushSound = 0x2EB810, kFnFightPause = 0x2E4C20, kFightPauseSize = 0x300;
constexpr u8 kSigDrawLayout[] = {0x40, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x8B, 0x41, 0x64, 0x48, 0x8B, 0xF9, 0x83, 0xC0, 0xFE};
constexpr u8 kSigSetColour[] = {0xF3, 0x0F, 0x10, 0x05, 0xC8, 0x08, 0x49, 0x00, 0x48, 0x8B, 0xD1, 0x0F, 0x2E, 0xC8};
constexpr u8 kSigPushSound[] = {0x48, 0x83, 0xEC, 0x28, 0x85, 0xC9};
// A menu's own 2D layout: its first sequence is what darkens the room (stripes and a black quad, half each).
struct Shade {
    Addr layout;
    int firstGroup, lastGroup, animations;
};
constexpr Shade kShades[] = {{0xBEED20, 12, 14, 2}, {0xBEF680, 7, 9, 2}, {0xB0D3D0, 13, 26, 4}};  // full menu, save, shop
constexpr Addr kLayoutInner = 0x50, kSequences = 0x58, kSequenceCount = 0x60, kSequenceGroup = 0x158, kSequenceAnimations = 0x100;
constexpr float kShadeLeft = 0.5f;  // of the shade, while the room is live: the room keeps about 66 % of its light, not 37 %
constexpr Addr kActorQueue = 0x2A17230, kFrameTime = 0x717480;
constexpr Addr kScenePhase = 0xB65210, kMovieRuns = 0x2B561E8, kMovieHeld = 0x2B561E9, kFnHoldMovie = 0x528110;

void(__fastcall* g_realYield)(void*, int) = nullptr;
void(__fastcall* g_realDrawLayout)(Addr) = nullptr;
void(__fastcall* g_realPushSound)(int) = nullptr;
enum Wait { kGo, kAlone, kPaused, kReady, kClosing, kModels, kFiles, kLeaving, kScreen, kPower, kScene, kSaving, kOther, kWaits };
constexpr const char* kWaitNames[kWaits] = {"steps", "alone", "paused", "ready", "closing", "models", "files", "leaving", "screen", "power", "scene", "saving", "other"};
constexpr const char* kScreenNames[] = {"no menu", "between pages", "the menu", "the Journal", "a world's list", "the save screen", "the shop", "the scene's menu"};
constexpr std::uint64_t kShortWaitMs = 1500;  // the menu's own files load in less
u32 g_frames[kWaits];
std::uint64_t g_saidAt = 0;
std::int64_t g_cost = 0, g_worst = 0;
float g_time = 0.0f;
bool g_on = false, g_open = false;
bool g_ranBehind = false;             // the field has run behind the menu that is open
bool g_coop = false, g_runs = false;  // decided at the frame's start
std::uint64_t g_ranAt = 0;            // the last frame the field ran behind a menu
bool g_closing = false;               // we close our menu: a fight
std::uint64_t g_closingAt = 0;
bool g_closingLate = false;           // said once that a page stays
bool g_stepping = false;              // inside the field's step behind a menu
bool g_shopAsked = false;             // we set the shop's own "leave now" for this frame
int g_hp = 0;                         // our Sora's in the last frame behind a menu
bool g_inScene = false;               // the small menu that is up (or opens) is a story scene's
std::uint64_t g_inSceneAt = 0;        // when it was asked for
float g_light = 0.0f;                 // 0 the menu's usual shade, 1 the room's light; eases, as short waits would blink

template <typename T>
T& At(Addr address) {
    return *reinterpret_cast<T*>(address);
}

template <typename R>
R Call(Addr rva) {
    return reinterpret_cast<R(__fastcall*)()>(GameBase() + rva)();
}

bool OthersHere() {
    for (unsigned id = 0; id < kPartyPlayerCount; ++id) {
        if (id != NetLinkPlayerId() && NetLinkPlayerPlays(id)) return true;
    }
    return false;
}

Screen ScreenNow(Addr exe) {
    if (At<u32>(exe + kFieldState) != 2) return Screen::kNone;
    if (At<u8>(exe + kMenuId) == kSmallMenu) return g_inScene ? Screen::kScene : Screen::kNone;
    return live_menu::ScreenOf(At<u8>(exe + kMenuId), At<std::int16_t>(exe + kHosted));
}

int PageNow(Addr exe) { return At<int>(exe + kPage); }

Addr ModeState(Screen screen) { return screen == Screen::kShop ? kShop + kState : kMenuState; }

// These files share memory with the menu's characters.
bool OwnPower(Addr exe) {
    return At<u8>(exe + offsets::kForm) || At<Addr>(exe + offsets::kCurrentLimit) || At<u32>(exe + offsets::kSummonState);
}

// A cutscene, or a talk with more to come. Bit 0 may stay set: the end of the talk that opened a list or a shop.
bool InScene(Addr exe) { return At<Addr>(exe + offsets::kEventObject) || (At<u32>(exe + offsets::kFrozenGroups) & ~1u); }

Wait WhyNot(Addr exe, Screen screen) {
    if (!g_coop || !OthersHere()) return kAlone;
    if (PauseSharePartyPaused()) return kPaused;
    if (ReadyMenuArmed()) return kReady;
    if (screen == Screen::kNone || screen == Screen::kBetween) return kOther;
    if (At<u32>(exe + ModeState(screen)) != 1 || At<u32>(exe + kSceneKind) != 1 || At<u32>(exe + kEffectMode) != 3) return kOther;
    if (!At<u8>(exe + offsets::kInField) || At<Addr>(exe + kRoomChange)) return kLeaving;
    // New gear or members come in. The task that builds them hangs on the full menu's own list, which a shop has not.
    if (At<u8>(exe + kPartyRebuild) || (At<Addr>(exe + kMenu + kTasks) && Call<bool>(kFnRebuildRuns))) return kClosing;
    if (screen == Screen::kShop && At<u8>(exe + kShopDone)) return kClosing;
    if (At<int>(exe + kNextScreen) != -1 || At<u32>(exe + kAfterMenu)) return kScreen;
    if (screen == Screen::kScene) return kGo;
    if (InScene(exe)) return kScene;
    if (!live_menu::FieldMayRun(screen, PageNow(exe)) || (screen == Screen::kSave && At<std::uint16_t>(exe + kSaveStarts))) return kSaving;
    if (screen == Screen::kMain && At<u8>(exe + kMenuModels) && !Call<bool>(kFnModelsReady)) return kModels;
    if (At<u8>(exe + kLayoutLoads) || Call<bool>(kFnFilesLoad)) return kFiles;
    if (OwnPower(exe)) return kPower;
    return kGo;
}

// Every effect the menu holds runs during the step, and every other one is held.
void FlipHeld(Addr exe) {
    const auto toObject = reinterpret_cast<Addr(__fastcall*)(u32)>(exe + kFnToObject);
    int most = 20000;
    for (Addr e = At<Addr>(exe + kEffects); e && most--; e = toObject(At<u32>(e + kEffectNext))) At<u32>(e + kEffectFlags) ^= kHeld;
}

void Step(Addr exe, Screen screen) {
    u32& menuState = At<u32>(exe + ModeState(screen));
    u8& menuByte = At<u8>(exe + kMenuByte);
    const u8 menuByteWas = menuByte;
    u8 pads[2][kPadInput], raw[2][kRawInput];
    const u32 mode = At<u32>(exe + kEffectMode), kept = At<u32>(exe + kEffectMode + 4);
    const Addr list = At<Addr>(exe + kDrawList), list2 = At<Addr>(exe + kDrawList + 8);
    for (int i = 0; i < 2; ++i) {
        void* pad = &At<u8>(exe + kPads + i * kPadSize);
        void* record = &At<u8>(exe + kRaw + i * kRawSize);
        std::memcpy(pads[i], pad, kPadInput);
        std::memset(pad, 0, kPadInput);
        std::memcpy(raw[i], record, kRawInput);
        std::memset(record, 0, kRawInput);
    }
    FlipHeld(exe);
    At<u32>(exe + kEffectMode) = 1;
    At<Addr>(exe + kDrawList) = exe + kFieldList;
    menuState = 2;
    menuByte = 1;
    At<u32>(exe + kFieldState) = 1;

    g_stepping = true;
    reinterpret_cast<void(__fastcall*)(Addr)>(exe + kFnRunTasks)(At<Addr>(exe + kField + kTasks));
    g_stepping = false;

    if (At<u32>(exe + kFieldState) == 1) At<u32>(exe + kFieldState) = 2;
    if (menuState == 2) menuState = 1;
    menuByte = menuByteWas;
    At<Addr>(exe + kDrawList) = list;
    At<Addr>(exe + kDrawList + 8) = list2;
    At<u32>(exe + kEffectMode) = mode;
    At<u32>(exe + kEffectMode + 4) = kept;
    FlipHeld(exe);
    for (int i = 0; i < 2; ++i) {
        std::memcpy(&At<u8>(exe + kPads + i * kPadSize), pads[i], kPadInput);
        std::memcpy(&At<u8>(exe + kRaw + i * kRawSize), raw[i], kRawInput);
        // A room change takes the pad away and waits for the menu to close, which nobody could do then.
        if (At<Addr>(exe + kRoomChange)) At<u8>(exe + kPads + i * kPadSize + kPadFlags) &= ~1;
    }
}

void Report(Addr exe, bool last) {
    const std::uint64_t now = GetTickCount64();
    if (!last && now - g_saidAt < 1000) return;
    g_saidAt = now;
    LARGE_INTEGER hz;
    QueryPerformanceFrequency(&hz);
    char waits[160] = "";
    for (int i = 1; i < kWaits; ++i)
        if (g_frames[i]) {
            const std::size_t n = std::strlen(waits);
            wsprintfA(waits + n, " %s %u", kWaitNames[i], g_frames[i]);
        }
    const u32 n = g_frames[kGo] ? g_frames[kGo] : 1;
    const Addr sora = At<Addr>(exe + offsets::kListHead);
    LogLine("live menu%s: %u steps (%.2f ms each, worst %.2f), frame time %.2f, not:%s | field %u menu %u effects %u queue %llX | "
            "Sora %.0f,%.0f,%.0f motion %d", last ? " closed" : "", g_frames[kGo], 1000.0 * g_cost / hz.QuadPart / n,
            1000.0 * g_worst / hz.QuadPart, g_time / n, waits[0] ? waits : " -", At<u32>(exe + kFieldState), At<u32>(exe + kMenuState),
            At<u32>(exe + kEffectMode), static_cast<unsigned long long>(At<Addr>(exe + kActorQueue)), sora ? At<float>(sora + 0x670) : 0.0f,
            sora ? At<float>(sora + 0x674) : 0.0f, sora ? At<float>(sora + 0x678) : 0.0f, sora ? At<int>(sora + 0x180) : -1);
    std::memset(g_frames, 0, sizeof g_frames);
    g_cost = g_worst = 0;
    g_time = 0.0f;
}

// The game's pages, once we want our menu gone: what its list input says instead of the player's press.
int CloseEvent(Press press, int event) {
    switch (press) {
        case Press::kPlayers: return event;
        case Press::kStart: case Press::kPadStart: return kEventStart;
        case Press::kBack: return kEventBack;
        default: return kNoPress;
    }
}

// The pages that read no list. Before the menu's turn of this frame.
void PressOtherwise(Addr exe, Press press) {
    if (At<u8>(exe + kMenuCloses)) return;
    if (press == Press::kPadStart) At<u32>(exe + kPads + 8) |= kPadStartBit;
    if (press == Press::kCloseFlag && At<int>(exe + kPagePhase) == 1 && !Call<bool>(kFnFilesLoad)) At<u8>(exe + kMenuCloses) = 1;
}

// What closes the page that is up now, from the first frame of the fight on.
Press PressNow(Addr exe) {
    const Screen screen = ScreenNow(exe);
    const Press press = live_menu::PressFor(screen, PageNow(exe));
    return GetTickCount64() - g_closingAt > live_menu::kLateMs ? live_menu::PressWhenLate(screen, press) : press;
}

void AskShop(Addr exe, bool ask) {
    if (ask == g_shopAsked || (ask && At<u8>(exe + kShopLeaves))) return;
    At<u8>(exe + kShopLeaves) = ask;
    g_shopAsked = ask;
}

// The shop's turn: its own "leave now" is set for it alone, as other code takes it for a soft reset.
void ShopYield(void* task, int wait) {
    const Addr exe = GameBase();
    AskShop(exe, false);
    g_realYield(task, wait);
    if (g_closing && ScreenNow(exe) == Screen::kShop && !At<u8>(exe + kShopDone) && !At<u8>(exe + kMenuCloses) &&
        live_menu::PressFor(Screen::kShop, PageNow(exe)) == Press::kShopLeaves)
        AskShop(exe, true);
}

void __fastcall HookYield(void* task, int wait) {
    const Addr exe = GameBase(), t = reinterpret_cast<Addr>(task);
    const Addr mode = t && At<Addr>(t) == exe + kFnModeLoop ? At<Addr>(t + kTaskObject) : 0;
    if (mode == exe + kShop) return ShopYield(task, wait);
    g_realYield(task, wait);  // the task sleeps in there: what follows runs a frame later
    if (mode != exe + kField) return;
    const Screen screen = ScreenNow(exe);
    if (screen == Screen::kNone) {
        if (g_open) Report(exe, true);
        g_open = g_ranBehind = false;
        return;
    }
    g_open = true;
    const Wait why = WhyNot(exe, screen);
    ++g_frames[why];
    if (why == kGo) {
        LARGE_INTEGER from, to;
        QueryPerformanceCounter(&from);
        Step(exe, screen);
        g_ranBehind = true;
        QueryPerformanceCounter(&to);
        g_cost += to.QuadPart - from.QuadPart;
        if (to.QuadPart - from.QuadPart > g_worst) g_worst = to.QuadPart - from.QuadPart;
        g_time += At<float>(exe + kFrameTime);
    }
    Report(exe, false);
}

// The sequence that darkens the room, if `inner` is one of our menus' layouts (0: not, or not as we know it).
Addr ShadeOf(Addr exe, Addr inner) {
    for (const Shade& s : kShades) {
        const Addr layout = At<Addr>(exe + s.layout);
        if (!layout || inner != layout + kLayoutInner) continue;
        const Addr first = At<int>(inner + kSequenceCount) > 0 ? At<Addr>(inner + kSequences) : 0;
        if (!first) return 0;
        const int group = At<int>(first + kSequenceGroup);
        return group >= s.firstGroup && group <= s.lastGroup && At<int>(first + kSequenceAnimations) == s.animations ? first : 0;
    }
    return 0;
}

void __fastcall HookDrawLayout(Addr inner) {
    const Addr exe = GameBase(), shade = g_light > 0.0f ? ShadeOf(exe, inner) : 0;
    if (!shade) return g_realDrawLayout(inner);
    const auto setColour = reinterpret_cast<void(__fastcall*)(Addr, float, float, float, float)>(exe + kFnSetColour);
    setColour(shade, 1.0f, 1.0f, 1.0f, 1.0f - g_light * (1.0f - kShadeLeft));
    g_realDrawLayout(inner);
    setColour(shade, 1.0f, 1.0f, 1.0f, 1.0f);
}

// The rings, the command list and the prompts of the field would show through the menu's own lists: they go on, unseen, also in
// the moments the field waits (the save is written).

// A menu turns the music down and holds every other sound; behind a live one the room is heard as it is. The push still
// happens, as the menu takes it back when it closes.
void __fastcall HookPushSound(int mode) {
    const Addr exe = GameBase(), from = reinterpret_cast<Addr>(_ReturnAddress()) - exe;
    const bool fightPause = from >= kFnFightPause && from < kFnFightPause + kFightPauseSize;
    if (fightPause) {
        g_inScene = LiveMenuBehindScenes() && g_coop && At<int>(exe + kScenePhase) == 3 && OthersHere();
        g_inSceneAt = GetTickCount64();
        if (g_inScene) {
            LogLine("live menu: the scene plays on behind its menu");
            mode = 0;
        }
    }
    if (g_coop && !fightPause && At<u8>(exe + offsets::kInField) && !InScene(exe) && !ReadyMenuArmed() && !OwnPower(exe) && OthersHere()) {
        LogLine("live menu: the room's sounds go on (%d)", mode);
        mode = 0;
    }
    g_realPushSound(mode);
}

const char* FightReason(Addr exe) {
    if (At<u32>(exe + offsets::kBattle)) return "an enemy is near";
    const Addr sora = At<Addr>(exe + offsets::kListHead);
    if (sora && ((At<u32>(sora + kActorFlags) & kGrabbed) || At<u32>(sora + kActorState) == kStateFalls)) return "something holds our Sora";
    return At<int>(exe + kPlayerHp) < g_hp ? "our Sora was hit" : nullptr;
}

// Once per PC: a player expects a menu to stop the game.
void TellOnce() {
    static bool told = SavedPlayerSettingInt("TIP_LIVE_MENU", 0) == 1;
    if (told || !ShowTip(L"The game goes on behind your menu. The menu closes by itself when a fight starts.", GetTickCount64(), InfoPanelNotice))
        return;
    told = true;
    SetPlayerSetting("TIP_LIVE_MENU", 1);
    LogLine("live menu: told the player that the game goes on");
}

}  // namespace

void LiveMenuInit() {
    if (SettingInt("KH2COOP_LIVE_MENU", 1) != 1) {
        LogLine("live menu: off (LIVE_MENU=0): a menu stops our game");
        return;
    }
    g_on = ExeCodeIs(kFnModeLoop, kSigModeLoop, sizeof kSigModeLoop) && ExeCodeIs(kFnRunTasks, kSigRunTasks, sizeof kSigRunTasks) &&
           InstallHook(kFnYield, kSigYield, sizeof kSigYield, reinterpret_cast<void*>(HookYield), reinterpret_cast<void**>(&g_realYield),
                       "live menu: a mode sleeps");
    if (g_on && ExeCodeIs(kFnSetColour, kSigSetColour, sizeof kSigSetColour))
        InstallHook(kFnDrawLayout, kSigDrawLayout, sizeof kSigDrawLayout, reinterpret_cast<void*>(HookDrawLayout),
                    reinterpret_cast<void**>(&g_realDrawLayout), "live menu: a lighter room");
    if (g_on)
        InstallHook(kFnPushSound, kSigPushSound, sizeof kSigPushSound, reinterpret_cast<void*>(HookPushSound),
                    reinterpret_cast<void**>(&g_realPushSound), "live menu: the room's sounds");
    LogLine("live menu: %s", g_on ? "on: our game goes on behind our menu while others are here" : "OFF: the game's code differs");
}

bool LiveMenuHidesList(Addr task) {
    const Addr list = At<Addr>(task + kTaskObject);
    if (!(g_stepping || g_ranBehind) || g_inScene || list != GameBase() + kFieldList) return false;
    At<Addr>(list + kDrawQueue) = At<Addr>(list + kDrawQueue + 8) = At<Addr>(list + 0x70) = 0;  // as the game leaves it
    return true;
}

void LiveMenuFrame(bool coop) {
    g_coop = coop;
    g_runs = false;
    if (!g_on) return;
    const Addr exe = GameBase();
    const std::uint64_t now = GetTickCount64();
    AskShop(exe, false);  // the shop's turn ended without a next one
    if (g_inScene && At<u8>(exe + kMenuId) == kNoMenu && now - g_inSceneAt > 500) g_inScene = false;
    const Screen screen = ScreenNow(exe);
    if (screen == Screen::kNone) {
        if (g_closing) LogLine("live menu: closed for the fight after %llu ms", static_cast<unsigned long long>(now - g_closingAt));
        g_closing = false;
        g_light = 0.0f;
        g_hp = At<int>(exe + kPlayerHp);
        return;
    }
    g_runs = WhyNot(exe, screen) == kGo;
    if (g_runs) {
        g_ranAt = now;
        if (screen != Screen::kScene) TellOnce();
    }
    if (screen == Screen::kScene) {  // it closes for its scene's end or by the player, not for a fight
        g_hp = At<int>(exe + kPlayerHp);
        // The menu holds a movie; it lets go by itself when it closes, and once is enough.
        if (g_runs && At<u8>(exe + kMovieRuns) && At<u8>(exe + kMovieHeld)) reinterpret_cast<void(__fastcall*)(int)>(exe + kFnHoldMovie)(0);
        return;
    }
    const float light = g_light + (now - g_ranAt < 200 ? 0.1f : -0.1f);
    g_light = light < 0.0f ? 0.0f : light > 1.0f ? 1.0f : light;
    if (!g_closing && LiveMenuOn()) {
        if (const char* why = FightReason(exe)) {
            g_closing = true;
            g_closingAt = now;
            g_closingLate = false;
            LogLine("live menu: %s (battle state %u): %s closes, page 0x%02X", why, At<u32>(exe + offsets::kBattle),
                    kScreenNames[static_cast<int>(screen)], PageNow(exe));
        }
    }
    g_hp = At<int>(exe + kPlayerHp);
    if (!g_closing) return;
    PressOtherwise(exe, PressNow(exe));
    if (screen != Screen::kSave && screen != Screen::kShop && At<u8>(exe + kMenuCloses))  // nor another page after this one
        At<std::int16_t>(exe + kHostedNext) = At<std::int16_t>(exe + kHostedAfter) = -1;
    if (!g_closingLate && now - g_closingAt > 3000) {
        g_closingLate = true;
        LogLine("live menu: %s stays open in the fight: page 0x%02X phase %d", kScreenNames[static_cast<int>(screen)], PageNow(exe),
                At<int>(exe + kPagePhase));
    }
}

bool LiveMenuRuns() { return g_runs; }

bool LiveMenuStepping() { return g_stepping; }

bool LiveMenuBehindScenes() { return g_on && PartyVoteEnabled(); }  // the votes close that menu when its scene ends

bool LiveMenuInScene() { return g_inScene; }

bool LiveMenuOn() {
    return g_on && g_ranAt && GetTickCount64() - g_ranAt < kShortWaitMs && ScreenNow(GameBase()) != Screen::kNone;
}

int LiveMenuEvent(int event) {
    if (!g_closing) return event;
    return CloseEvent(PressNow(GameBase()), event);
}

int MainMenuCloseEvent() {
    const Addr exe = GameBase();
    const bool journal = At<std::int16_t>(exe + kHosted) == 2;  // under the same menu id; the menu after a scene is page 1
    const Press press = journal ? Press::kCloseFlag : live_menu::PressFor(Screen::kMain, PageNow(exe));
    PressOtherwise(exe, press);
    if (journal && At<u8>(exe + kMenuCloses))  // not back to the main page
        At<std::int16_t>(exe + kHostedNext) = At<std::int16_t>(exe + kHostedAfter) = -1;
    return CloseEvent(press, kNoPress);
}

LiveMenuField::LiveMenuField() : modeState_(g_runs && At<u32>(GameBase() + kEffectMode) == 3 ? ModeState(ScreenNow(GameBase())) : 0) {
    if (!modeState_) return;
    const Addr exe = GameBase();
    FlipHeld(exe);
    At<u32>(exe + kEffectMode) = 1;
    At<u32>(exe + modeState_) = 2;
}

LiveMenuField::~LiveMenuField() {
    if (!modeState_) return;
    const Addr exe = GameBase();
    if (At<u32>(exe + modeState_) == 2) At<u32>(exe + modeState_) = 1;
    if (At<u32>(exe + kEffectMode) == 1) At<u32>(exe + kEffectMode) = 3;
    FlipHeld(exe);
}

}  // namespace kh2coop
