// NEW GAME's Skip the Prologue: the new game goes from its first calm moment straight to the Dive to the Heart, the end
// of Roxas's days, so Sora's weapon choice (which sets his growth) still comes.
//
// The game: the story progress flags are bits at save+0x1C90 + 0x20 * world (flag 0x400 * world + bit; on a new game
// Twilight Town's byte 0 bit 0 is set, flag 0x800 TT_START_1). Roxas's days are Twilight Town's flags 0x800 TT_START_1
// to 0x847 TT_310_END_L. In the room scripts, 02/20 (tt32, the Station of Awakening) program 0x9C plays event 310, the
// Dive's start, sets 0x847 and goes on into the Dive, which runs as in the story from there (the weapon choice, MS302 /
// MS303, the Twilight Thorn). So: flags 0x800 - 0x846 set, then a room change to 02/20 with programs 0x9C (the debug
// warp's safe path, follow.cpp). In the online party the leader's choice rides on its NEW GAME (party_save.cpp); each
// friend's game sets the flags too and follows the leader's room change like any other.
// Not given: what Roxas's days hand out (munny, items, the Struggle trophies).
// The save also keeps each room's programs (save+0x10, 0x180 bytes per world, 3 u16 per room: map, battle, event); a room
// asked for with programs 0xFFFF loads those. Event 310 ends by asking for 02/20 that way, and the story has set 02/20's
// map program to 1 by then (the three Dream weapons and their Take It: the weapon choice, event 311a). A new game's save
// still has 0 there (the Station's later layout: save point, chest, no weapons), so the skip sets 1 too; without it the
// weapon choice never comes and Sora's growth stays unchosen.

#include "prologue_skip.hpp"

#include <windows.h>

#include <cstdint>
#include <cstring>

#include "common.hpp"
#include "follow.hpp"
#include "skip_sync.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kSave = 0x9A98B0;
constexpr std::uintptr_t kProgress = 0x1C90;  // + 0x20 * world: the story flags
constexpr std::uintptr_t kRoomPrograms = 0x10;  // + 0x180 * world + 6 * room: u16 map, battle, event programs
constexpr std::uint16_t kDiveChoiceMap = 1;     // 02/20's map program with the three Dream weapons
constexpr unsigned kWorldTT = 2;
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;        // u8 world, room
constexpr std::uintptr_t kInField = ::kh2coop::offsets::kInField;    // u8: 0 while a room loads
constexpr std::uintptr_t kOpenMenu = 0x7435D0;   // u8: 0xFF = no menu
constexpr std::uintptr_t kFrozen = 0x2A171E8;    // u32: entity groups frozen (cutscenes)
constexpr std::uintptr_t kSceneState = 0xB65210; // u32: 3 = a story cutscene is playing
constexpr std::uint8_t kDiveRoom = 0x20;
constexpr std::uint16_t kDiveProgram = 0x9C;
constexpr ULONGLONG kArmedMs = 30 * 60 * 1000;   // a new game that never got calm (or never started): forgotten
constexpr std::uintptr_t kTitleRows = 0xB1D5D8;  // u64: the title's rows (0 while no title is up)
constexpr std::uintptr_t kTitleRow = 0xB1D5E4;   // i32: the title's chosen row (0 NEW GAME; LOAD and the co-op loads 1, 2)

// Twilight Town's story flags (flag 0x800 + n = bit n % 8 of byte n / 8). The ranges are those of real story saves: none
// has 0x801-0x813, so they stay clear.
struct FlagRange {
    unsigned first, last;
};
// Hop 1, to the Dive (Roxas's day 3): his first days, as the real save at the Twilight Thorn has them.
constexpr FlagRange kToDive[] = {{0x800, 0x800}, {0x814, 0x846}};
// Hop 2, to Sora's wake-up: the rest of Roxas's days to the end of his scenario 6 (0x892), without the two lost-Struggle
// flags 0x85A / 0x85D, the Roxas-ended group (0x8CC, 0x8CE-0x8D0) and 0x8FF, as the collection's last Roxas save (slot 8)
// plus its delta to the first Sora save (slot 9) has them; 0x893 (TT_701_END_L) and later are the game's own scenes'.
constexpr FlagRange kToSora[] = {{0x847, 0x859}, {0x85B, 0x85C}, {0x85E, 0x892}, {0x8CC, 0x8CC}, {0x8CE, 0x8D0},
                                 {0x8FF, 0x8FF}};
constexpr unsigned kPickFlag = 0x848;   // TT_311_END: the Dream weapon's Take It
constexpr std::uint8_t kPodRoom = 0x17; // the Mansion's Pod Room: Sora's scenario 7 (tt23.ard holds event 702)
constexpr std::uint16_t kAfterPick = 0x9A; // 02/20's Dusk fight after the pick (MS302, tt32.ard btl 154)

enum class Stage { kIdle, kToDive, kPicking, kToSora };
constexpr std::uintptr_t kSceneName = 0xB65578;   // the running scene's name ("tt_event_618")
Stage g_stage = Stage::kIdle;
bool g_warp = false;
ULONGLONG g_warpAskedAt = 0;
ULONGLONG g_armedAt = 0;
bool g_leftTitle = false;  // the game left the title since we were armed
int g_titleRow = 0;        // the title's chosen row, while the title is up
int g_waitLogs = 0;
constexpr std::uint16_t kPodPrograms[3] = {0, 0, 2};  // the Pod Room's map, battle, event programs (event 2: its event points)

template <typename T>
T Read(std::uintptr_t rva) {
    return *reinterpret_cast<const volatile T*>(GameBase() + rva);
}

bool Calm() {
    return Read<std::uint8_t>(kInField) != 0 && Read<std::uint8_t>(kOpenMenu) == 0xFF && Read<std::uint32_t>(kFrozen) == 0 &&
           Read<std::uint32_t>(kSceneState) != 3;
}

volatile std::uint8_t* TtFlags() {
    return reinterpret_cast<volatile std::uint8_t*>(GameBase() + kSave + kProgress + 0x20 * kWorldTT);
}

bool TtFlag(unsigned flag) {
    const unsigned n = flag - 0x800;
    return (TtFlags()[n / 8] >> (n % 8)) & 1;
}

// The game's own flag set: sets the bit and runs the flag's 00progress effects (room programs, journal, linked flags), as
// a story script does. Raised in ascending order and only when still clear, as the game's own callers do (the effects run
// again on every call; pairs like 0x859 / 0x85A clear each other).
constexpr std::uintptr_t kSetProgressFlag = 0x39AFC0;  // (u32 flag 0x400 * world + bit)
constexpr std::uint8_t kSetProgressFlagSig[] = {0x41, 0x56, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x89,
                                                0x5C, 0x24, 0x50, 0x44, 0x8B, 0xF1, 0x48, 0x89};
constexpr std::uintptr_t kProgressScripts = 0xBF30B0;  // u64[world]: the world's 00progress stream (0 until loaded)

bool GameSetsFlags() {
    return kh2coop::ExeCodeIs(kSetProgressFlag, kSetProgressFlagSig, sizeof(kSetProgressFlagSig)) &&
           Read<std::uint64_t>(kProgressScripts + 8 * kWorldTT) != 0;
}

template <std::size_t N>
unsigned SetFlags(const FlagRange (&ranges)[N], bool& byGame) {
    volatile std::uint8_t* tt = TtFlags();
    byGame = GameSetsFlags();
    unsigned set = 0;
    for (const FlagRange& r : ranges)
        for (unsigned f = r.first; f <= r.last; ++f) {
            if (TtFlag(f)) continue;
            ++set;
            if (byGame) {
                reinterpret_cast<void(__fastcall*)(std::uint32_t)>(GameBase() + kSetProgressFlag)(f);
            } else {
                const unsigned n = f - 0x800;
                tt[n / 8] = static_cast<std::uint8_t>(tt[n / 8] | (1u << (n % 8)));
            }
        }
    return set;
}

// Hop 1: at the new game's first calm moment, Roxas's first days marked done and (the game that warps) to the Dive.
void ToDive() {
    volatile std::uint8_t* tt = TtFlags();
    if (!(tt[0] & 1)) {  // TT_START_1: set by the new game itself; without it this isn't the new game's save yet
        if (g_waitLogs++ == 0) LogLine("prologue skip: Twilight Town's first flag isn't set yet: waiting");
        return;
    }
    bool byGame = false;
    const unsigned set = SetFlags(kToDive, byGame);
    LogLine("prologue skip: Twilight Town's flags 0x800 and 0x814-0x846 set (%u new%s: Roxas's days up to the Dive)", set,
        byGame ? ", the game's way" : ", bits only: the game's flag set isn't the build we know");
    volatile std::uint16_t* dive = reinterpret_cast<volatile std::uint16_t*>(
        GameBase() + kSave + kRoomPrograms + 0x180 * kWorldTT + 6 * kDiveRoom);
    dive[0] = kDiveChoiceMap;
    LogLine("prologue skip: the Dive's map program set to %u (the weapon choice)", kDiveChoiceMap);
    if (g_warp) {
        RoomFollowDebugWarp(kWorldTT, kDiveRoom, 0, kDiveProgram, kDiveProgram, kDiveProgram);
        LogLine("prologue skip: going to the Dive to the Heart");
    }
    g_stage = Stage::kPicking;
    LogLine("prologue skip: after the Dream weapon's pick, the rest of Roxas's days are skipped too");
}

// Hop 2: once our own Dream weapon is taken (0x848), the rest of Roxas's days marked done and (the game that warps) to
// the Pod Room, where Sora's scenario 7 starts. A friend follows its leader there (follow.cpp keeps it at the Dive until
// its own pick).
// Our Dream weapon is taken: Take It's flag 0x848, or the room's programs moving on to the Dusk fight that follows it
// (02/20 program 0x9A, MS302), whichever comes first.
bool Picked() {
    const std::uint16_t* programs = reinterpret_cast<const std::uint16_t*>(GameBase() + kNow + 4);
    const bool fight = Read<std::uint8_t>(kNow + 1) == kDiveRoom && (programs[1] == kAfterPick || programs[2] == kAfterPick);
    return TtFlag(kPickFlag) || fight;
}

void ToSora() {
    const std::uint16_t* programs = reinterpret_cast<const std::uint16_t*>(GameBase() + kNow + 4);
    LogLine("prologue skip: the Dream weapon is taken (flag 0x848 %s, programs %u/%u/%u)", TtFlag(kPickFlag) ? "set" : "not set yet",
        programs[0], programs[1], programs[2]);
    bool byGame = false;
    const unsigned set = SetFlags(kToSora, byGame);
    LogLine("prologue skip: flags to the end of Roxas's days set (%u new%s)", set, byGame ? ", the game's way" : ", bits only");
    if (g_warp) {
        RoomFollowDebugWarp(kWorldTT, kPodRoom, 0, kPodPrograms[0], kPodPrograms[1], kPodPrograms[2]);
        LogLine("prologue skip: going to the Pod Room 02/17 (programs %u/%u/%u): Sora wakes up", kPodPrograms[0], kPodPrograms[1], kPodPrograms[2]);
    }
    g_stage = g_warp ? Stage::kToSora : Stage::kIdle;
    g_warpAskedAt = GetTickCount64();
}

}  // namespace

void PrologueSkipArm(bool on, bool warp) {
    g_stage = on ? Stage::kToDive : Stage::kIdle;
    g_warp = on && warp;
    g_armedAt = GetTickCount64();
    g_waitLogs = 0;
    g_leftTitle = false;
    g_titleRow = 0;
    if (on) LogLine("prologue skip: armed: at the new game's first calm moment Roxas's days are marked done%s"
                "; after the weapon pick on to Sora's wake-up",
                g_warp ? " and we go to the Dive to the Heart (02/20 program 0x9C)" : " (the leader takes us to the Dive)");
}

bool PrologueSkipArmed() { return g_stage == Stage::kToDive; }

void PrologueSkipFrame() {
    if (g_stage == Stage::kIdle) return;
    if (GetTickCount64() - g_armedAt > kArmedMs) {
        LogLine("prologue skip: the new game never got through the skip in Twilight Town: forgotten");
        g_stage = Stage::kIdle;
        return;
    }
    __try {
        // Only the new game it was armed for: if a save is loaded instead (a party NEW GAME refused after the dialog, then a LOAD
        // or the lobby's load), or the title comes back before the skip runs, the skip would write Roxas's flags into that saved
        // game and warp it to the Dive. Leaving the title must be its NEW GAME (row 0); the title coming back forgets it.
        if (Read<std::uint64_t>(kTitleRows) != 0) {
            if (g_leftTitle) {
                LogLine("prologue skip: back at the title before the skip was through: forgotten");
                g_stage = Stage::kIdle;
                return;
            }
            g_titleRow = Read<std::int32_t>(kTitleRow);
            return;
        }
        if (!g_leftTitle) {
            g_leftTitle = true;
            if (g_warp && g_titleRow != 0) {  // (a friend is armed by its leader's NEW GAME, not by its own title)
                LogLine("prologue skip: the title started a saved game (row %d), not the new game: forgotten",
                    g_titleRow);
                g_stage = Stage::kIdle;
                return;
            }
        }
        if (Read<std::uint8_t>(kNow) != kWorldTT) return;
        // The opening movie and scenes before the first calm moment are skipped too; playing them takes minutes and looks like
        // nothing was skipped. Only the game that warps skips (alone, or the party's leader, whose skips reach the friends
        // through skip sync).
        if (g_stage == Stage::kToDive && g_warp && Read<std::uint32_t>(kSceneState) == 3) {
            SkipShareSkipNow("Skip the Prologue");
            return;
        }
        if (g_stage == Stage::kToSora) {
            // On the way: the pick's scene (tt_event_311) and the Dusk fight's start keep the game frozen, which can hold the warp
            // past its 15 s, so they are skipped and the warp is asked again every 20 s. In the Pod Room Roxas's last scenes
            // (tt_event_617 / 618) play first, then Sora wakes (tt_event_701, the start of his story): Roxas's are skipped, and it
            // stops at Sora's (or once 0x893 is set).
            char name[16] = {};
            for (int i = 0; i < 15; ++i) name[i] = Read<char>(kSceneName + i);
            const bool inPod = Read<std::uint8_t>(kNow + 1) == kPodRoom;
            if (TtFlag(0x893) || std::strncmp(name, "tt_event_7", 10) == 0) {
                LogLine("prologue skip: Sora's story starts (%s)", name[0] ? name : "flag 0x893");
                g_stage = Stage::kIdle;
                return;
            }
            if (Read<std::uint32_t>(kSceneState) == 3) {
                if (!inPod || std::strncmp(name, "tt_event_6", 10) == 0)
                    SkipShareSkipNow(inPod ? "Skip the Prologue: Roxas's last scene" : "Skip the Prologue: on to the Pod Room");
                return;
            }
            if (!inPod && GetTickCount64() - g_warpAskedAt > 20000 && Read<std::uint8_t>(kInField) != 0 &&
                Read<std::uint8_t>(kOpenMenu) == 0xFF) {
                g_warpAskedAt = GetTickCount64();
                RoomFollowDebugWarp(kWorldTT, kPodRoom, 0, kPodPrograms[0], kPodPrograms[1], kPodPrograms[2]);
                LogLine("prologue skip: not in the Pod Room yet: going there again");
            }
            return;
        }
        if (g_stage == Stage::kPicking) {
            // After the pick its scene (tt_event_311) and the Dusk fight's start play, and the fight keeps entity groups frozen, so a
            // calm frame never comes: the game that warps skips those scenes, and the hop runs once no scene or menu is up.
            if (!Picked()) return;
            if (Read<std::uint32_t>(kSceneState) == 3) {
                if (g_warp) SkipShareSkipNow("Skip the Prologue: after the weapon pick");
                return;
            }
            if (Read<std::uint8_t>(kInField) == 0 || Read<std::uint8_t>(kOpenMenu) != 0xFF) return;
            ToSora();
            return;
        }
        if (!Calm()) return;
        ToDive();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("prologue skip: exception: not skipped");
        g_stage = Stage::kIdle;
    }
}

}  // namespace kh2coop
