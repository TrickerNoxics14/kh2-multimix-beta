// A mission's Retry and Quit follow the leader: what the leader picks happens for every player.
//
// The game (pause menu, menu 8): a mission's result menu (the
// Struggle's YOU LOSE: Quit / Retry; a cup's result) and the mission pause (Continue / Retry / Help / Quit) are the
// generic menu 8; its input handlers exe+0x31DD70 / exe+0x31E280 send item kinds 3 (Retry) and 4 (Quit) to
// exe+0x3A3DD0(kind), their only callers (0x31DEEA, 0x31E351). Without this module each game runs its own player's
// pick, so the friend sits on its YOU LOSE screen (or restarts alone) whatever the leader does.
// Here:
//   Leader: its pick, once the party voted for it (party_vote.cpp), is sent to every friend ("KH2r", with the mission's
//           name), for 2 s.
//   Friend: its own Retry / Quit is a vote while the leader is connected (the menu stays; Continue and the rest are
//           its own). The leader's pick is made in its game the way a player makes
//           it: as soon as its own menu offering it is up and taking input, the cursor is stepped onto that item (the
//           list's cursor at +2) and confirmed, so the game's own handler runs it and closes the menu. A direct call of
//           exe+0x3A3DD0 leaves the menu up (a black screen, the room load waiting), and closing it
//           ourselves (exe+0x2F6500) crashes the game (exe+0x166E4C). When the friend's game shows no such
//           menu within 3 s (it is still playing: the leader paused and picked Retry), the pick is made directly
//           then, while the same mission runs there (no menu to close). Older than 20 s or another mission: dropped.
//   The leader gone (no word for 3 s), or its pick given up here: the friend chooses itself (OwnResultRefused).

#include "result_sync.hpp"

#include <windows.h>

#include <cstdint>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "follow.hpp"
#include "sender_rules.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kChoiceFn = 0x3A3DD0;  // (kind): 3 Retry, 4 Quit
constexpr std::uint8_t kChoiceBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x50, 0x48, 0x8B, 0x05};
constexpr std::uint16_t kUp = 0x0010, kDown = 0x0040, kCross = 0x4000;
constexpr int kStepFrames = 12, kPressTries = 3;
constexpr std::uintptr_t kOpenMenu = 0x7435D0;   // u8: 8 = the generic menu (pause, result, Game Over)
constexpr std::uintptr_t kMenuRoot = 0xBEF528;   // the open list: +0x16 s16 item count
constexpr std::uintptr_t kMenuItems = 0xBEF538;  // u16 item kinds, by cursor place
constexpr std::uintptr_t kMenuFrame = 0xBEE64C, kMenuMode = 0xBEE650;  // 0 / 1: the menu takes input
constexpr std::uintptr_t kMission = ::kh2coop::offsets::kMission;   // the running mission object; +0x40 its file name
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;         // u8 world, room
constexpr std::uintptr_t kInField = ::kh2coop::offsets::kInField;   // u8: 0 while a room loads
constexpr int kRetry = 3, kQuit = 4;
constexpr std::uintptr_t kExits = 0x2AE6ED0;     // the room's ways out: 16 of 0x60 bytes, u32 number first
constexpr std::uint32_t kExitRetry = 0x8B, kExitQuit = 0x8D;
constexpr std::uint32_t kLeaderGoneMs = 3000, kNoMenuMs = 3000, kStaleMs = 20000, kSendMs = 2000;

constexpr std::uint32_t kMagic = 0x7232484B;  // "KH2r"
constexpr std::uint16_t kVersion = 1;
#pragma pack(push, 1)
struct Packet {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint32_t build;
    std::uint32_t epoch;    // the leader's picks so far (0 = none yet: a keep-alive)
    std::int32_t kind;      // 3 Retry, 4 Quit
    std::uint32_t mission;  // its mission's name hash (0 = none)
    std::uint8_t world, room;
};
#pragma pack(pop)

using PFN_Choice = void(__fastcall*)(int);
PFN_Choice g_realChoice = nullptr;
bool g_on = false, g_host = false, g_applying = false;
bool g_hooked = false, g_inputOk = false;  // the choice hook is in / the input-inject hook is in
// Leader
std::uint32_t g_epoch = 0, g_sendUntil = 0, g_lastKeep = 0;
std::int32_t g_kind = 0;
std::uint32_t g_mission = 0;
// Friend
std::uint32_t g_leaderMs = 0, g_seenEpoch = 0;
bool g_pending = false;
std::int32_t g_pendingKind = 0;
std::uint32_t g_pendingMission = 0, g_pendingSince = 0;
std::uint8_t g_pendingWorld = 0, g_pendingRoom = 0;
std::uint32_t g_pendingLoads = 0;  // RoomFollowRoomChanges() when the pick came: another room change ends its run
bool g_gaveUp = false;  // the leader's pick couldn't be made here
std::uint32_t g_gaveUpLoads = 0;  // RoomFollowRoomChanges() then
int g_refusedLogs = 0;
bool g_pressing = false;  // our cross is on its way to the menu
int g_wait = 0, g_presses = 0;
// Debug command resultpick: our own player's pick, pressed in our menu (any role)
std::int32_t g_debugKind = 0;
int g_debugWait = 0, g_debugPresses = 0;

template <typename T>
T Read(std::uintptr_t offset) {
    return *reinterpret_cast<const volatile T*>(GameBase() + offset);
}

std::uint32_t MissionHash() {
    __try {
        const std::uintptr_t m = Read<std::uintptr_t>(kMission);
        if (!m) return 0;
        char name[33]{};
        std::memcpy(name, reinterpret_cast<const void*>(m + 0x40), 32);
        std::uint32_t h = 2166136261u;
        for (const char* p = name; *p; ++p) h = (h ^ static_cast<unsigned char>(*p)) * 16777619u;
        return h ? h : 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// Our menu 8 offers that kind and takes input.
bool MenuOffers(int kind) {
    __try {
        if (Read<std::uint8_t>(kOpenMenu) != 8) return false;
        if (Read<std::uint32_t>(kMenuFrame) != 0 || Read<std::uint32_t>(kMenuMode) != 1) return false;
        const std::uintptr_t root = Read<std::uintptr_t>(kMenuRoot), items = Read<std::uintptr_t>(kMenuItems);
        if (!root || !items) return false;
        const int count = *reinterpret_cast<const short*>(root + 0x16);
        if (count < 1 || count > 16) return false;
        for (int i = 0; i < count; ++i)
            if (reinterpret_cast<const unsigned short*>(items)[i] == kind) return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

bool LeaderHere() { return g_leaderMs && NetLinkNowMs() - g_leaderMs < kLeaderGoneMs; }

void Send() {
    Packet p{};
    p.magic = kMagic;
    p.version = kVersion;
    p.build = NetLinkBuild();
    p.epoch = g_epoch;
    p.kind = g_kind;
    p.mission = g_mission;
    p.world = Read<std::uint8_t>(kNow);
    p.room = Read<std::uint8_t>(kNow + 1);
    NetLinkSendRaw(&p, sizeof(p));
}

const char* KindName(int kind) { return kind == kRetry ? "Retry" : kind == kQuit ? "Quit" : "?"; }

// The leader's pick can't be made here: our own player's Retry / Quit works until our next room change.
void GiveUp() {
    g_pending = g_pressing = false;
    g_gaveUp = true;
    g_gaveUpLoads = RoomFollowRoomChanges();
}

// Retry and Quit leave by a way out of the room. Without it the game reads from a null entry (exe+0x3F61AD).
bool WayOutKnown(int kind) {
    const std::uint32_t number = kind == kRetry ? kExitRetry : kExitQuit;
    for (int i = 0; i < 16; ++i)
        if (Read<std::uint32_t>(kExits + i * 0x60) == number) return true;
    return false;
}

void __fastcall HookChoice(int kind) {
    if ((kind == kRetry || kind == kQuit) && !WayOutKnown(kind)) {
        LogLine("result sync: %s has no way out of this room any more: only the menu closes", KindName(kind));
        return;
    }
    if (!g_on || (kind != kRetry && kind != kQuit)) {  // off (no role, or no input hook): the game's own choice
        g_realChoice(kind);
        return;
    }
    if (g_host) {
        g_kind = kind;
        g_mission = MissionHash();
        ++g_epoch;
        g_sendUntil = NetLinkNowMs() + kSendMs;
        LogLine("result sync: we chose %s (mission %08X): sent to the friends", KindName(kind), g_mission);
        g_realChoice(kind);
        Send();
        return;
    }
    if (g_pressing) {  // the leader's pick, through our menu
        g_pressing = false;
        g_pending = false;
        LogLine("result sync: the leader's %s made from our menu", KindName(kind));
        g_realChoice(kind);
        return;
    }
    if (!g_applying && OwnResultRefused(LeaderHere(), g_gaveUp, g_gaveUpLoads, RoomFollowRoomChanges())) {
        if (g_refusedLogs++ < 20)
            LogLine("result sync: our player's %s waits: the leader chooses Retry / Quit for everyone", KindName(kind));
        return;
    }
    if (!g_applying) LogLine("result sync: our player chose %s (%s)", KindName(kind),
        LeaderHere() ? "the leader's pick couldn't be made here" : "the leader is gone");
    g_realChoice(kind);
}

// Our menu's cursor and the place of that kind in its list (false: no such item).
bool CursorAndTarget(int kind, int& cursor, int& target) {
    __try {
        const std::uintptr_t root = Read<std::uintptr_t>(kMenuRoot), items = Read<std::uintptr_t>(kMenuItems);
        const int count = *reinterpret_cast<const short*>(root + 0x16);
        cursor = *reinterpret_cast<const short*>(root + 2);
        target = -1;
        for (int i = 0; i < count && i < 16; ++i)
            if (reinterpret_cast<const unsigned short*>(items)[i] == kind) target = i;
        return target >= 0 && cursor >= 0 && cursor < count;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// One frame of a pick made in our open menu 8 the way a player makes it: the cursor stepped onto that item, then Cross,
// so the game's own handler runs it and closes the menu. False once kPressTries presses went unanswered.
bool PressInMenu(int kind, int& wait, int& presses, bool& pressing) {
    if (wait > 0) {
        --wait;
        return true;
    }
    int cursor = 0, target = 0;
    if (!CursorAndTarget(kind, cursor, target)) return true;
    if (cursor != target) {
        PadInject(target > cursor ? kDown : kUp, 3);
        wait = kStepFrames;
        return true;
    }
    if (presses >= kPressTries) return false;
    ++presses;
    pressing = true;
    PadInject(kCross, 3);
    wait = 45;  // the handler runs within a few frames; else press again
    return true;
}

// The debug pick, one frame: pressed while our menu offers it; over once the menu no longer does (taken or closed).
void DebugPressFrame() {
    if (!g_debugKind) return;
    if (!MenuOffers(g_debugKind)) {
        LogLine("debug command: %s: our menu no longer offers it (%s)", KindName(g_debugKind),
            g_debugPresses ? "pressed" : "closed before the press");
        g_debugKind = 0;
        return;
    }
    bool pressing = false;  // our own player's press: as a friend, the game's handler sees no leader pick
    if (!PressInMenu(g_debugKind, g_debugWait, g_debugPresses, pressing)) {
        LogLine("debug command: our menu took none of %d presses for %s", g_debugPresses, KindName(g_debugKind));
        g_debugKind = 0;
    }
}

// No menu here (our game was still playing): the pick directly, as the menu would make it.
void Apply(const char* how) {
    LogLine("result sync: the leader chose %s: %s", KindName(g_pendingKind), how);
    g_pending = false;
    g_applying = true;
    __try {
        g_realChoice(g_pendingKind);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("result sync: exception making the leader's choice here");
    }
    g_applying = false;
}

}  // namespace

std::uint32_t ResultSyncMission() { return MissionHash(); }

bool ResultSyncOwnAllowed() {
    return !g_on || g_host || !OwnResultRefused(LeaderHere(), g_gaveUp, g_gaveUpLoads, RoomFollowRoomChanges());
}

bool ResultSyncPressing(int kind) { return g_pressing && kind == g_pendingKind; }

bool ResultSyncDebugPressing() { return g_debugKind != 0; }

void ResultSyncDebugPick(int kind) {
    if (!g_hooked || (kind != kRetry && kind != kQuit)) return;
    // Only as a player makes it: Cross on that item of a menu 8 that offers it (ResultSyncFrame presses it), so the
    // game's own handler runs the pick and closes the menu. Calling the choice directly crashes the game with no mission
    // running (exe+0x3F61AD reading the null mission +8), and from the mission pause it leaves the menu up: the room load
    // after the Quit waits for ever (a black loading screen).
    if (!MenuOffers(kind) || !g_inputOk) {
        LogLine("debug command: %s refused: %s", KindName(kind),
            !g_inputOk ? "no input injection here" : "no menu offers it now (as the game's own menu)");
        return;
    }
    LogLine("debug command: our player picks %s (pressed in our menu)", KindName(kind));
    g_debugKind = kind;
    g_debugWait = g_debugPresses = 0;
}

void ResultSyncInit(bool host) {
    if (SettingInt("KH2COOP_RESULT_SYNC", 1) != 1) {
        LogLine("result sync: off (RESULT_SYNC=0): each player picks its own Retry / Quit");
        return;
    }
    g_inputOk = PadInjectEnable();  // installed for both roles; only a friend needs it
    g_hooked = InstallHook(kChoiceFn, kChoiceBytes, sizeof(kChoiceBytes), reinterpret_cast<void*>(HookChoice),
                            reinterpret_cast<void**>(&g_realChoice), "mission Retry / Quit (the leader's for everyone)");
    ResultSyncSetRole(host);
}

void ResultSyncSetRole(bool host) {
    if (!g_hooked) return;
    g_host = host;
    g_on = host || g_inputOk;
    // Back to the startup values.
    g_applying = false;
    g_epoch = g_sendUntil = g_lastKeep = 0;
    g_kind = 0;
    g_mission = 0;
    g_leaderMs = g_seenEpoch = 0;  // a late joiner ignores the leader's older picks
    g_pending = false;
    g_pendingKind = 0;
    g_pendingMission = g_pendingSince = 0;
    g_pendingWorld = g_pendingRoom = 0;
    g_gaveUp = false;
    g_refusedLogs = 0;
    g_pressing = false;
    g_wait = g_presses = 0;
    g_debugKind = 0;
    if (!g_on)
        LogLine("result sync: off: no input injection here (the leader's Retry / Quit can't be pressed for us)");
    else
        LogLine("result sync: on: %s", host ? "our Retry / Quit goes to every friend" : "the leader's Retry / Quit is ours");
}

void ResultSyncOnPacket(const char* buf, int n) {
    if (!g_on || g_host || n != static_cast<int>(sizeof(Packet))) return;
    if (!sender_rules::FromHost(NetLinkReceivePlayerId())) return;  // only the leader (the host) picks
    Packet p;
    std::memcpy(&p, buf, sizeof(p));
    if (p.version != kVersion || p.build != NetLinkBuild()) return;
    const bool first = !g_leaderMs;
    g_leaderMs = NetLinkNowMs();
    if (first) {  // the leader's picks before we heard it (a late join) are not ours to make
        g_seenEpoch = p.epoch;
        return;
    }
    if (!p.epoch || p.epoch == g_seenEpoch) return;
    g_seenEpoch = p.epoch;
    if (p.kind != kRetry && p.kind != kQuit) return;
    g_pending = true;
    g_gaveUp = false;
    g_pendingKind = p.kind;
    g_pendingMission = p.mission;
    g_pendingWorld = p.world;
    g_pendingRoom = p.room;
    g_pendingSince = NetLinkNowMs();
    g_pendingLoads = RoomFollowRoomChanges();
    g_presses = 0;
    g_wait = 0;
    g_pressing = false;
    LogLine("result sync: the leader chose %s (mission %08X in 0x%02X/0x%02X); ours as soon as our menu offers it",
        KindName(p.kind), p.mission, p.world, p.room);
}

void ResultSyncFrame() {
    DebugPressFrame();
    if (!g_on) return;
    const std::uint32_t now = NetLinkNowMs();
    if (g_host) {
        // Picks repeat for 2 s (lost packets); a keep-alive every second tells the friends the leader is here.
        if ((g_sendUntil && now < g_sendUntil) || now - g_lastKeep > 1000) {
            Send();
            g_lastKeep = now;
        }
        return;
    }
    if (!g_pending) return;
    // The leader's pick belongs to the run it was made in: once we leave that room, or the room loads again (the pick
    // was made, we followed the leader out, or a new run starts), it is over. A Quit kept pending after we had followed
    // the leader out of a 100 Acre game would be made in the next run of the same game, while its room is still
    // loading: crash exe+0x39DA55.
    // (A quick reload of the same room can come and go between two of our frames: our count of room changes tells it.)
    const bool loading = Read<std::uint8_t>(kInField) == 0;
    // our own game changing room since the pick (following the leader out, or into the next run); the leader's own
    // room change alone doesn't count: our result menu may still be up, and the pick is made there
    const bool reloaded = RoomFollowRoomChanges() != g_pendingLoads;
    if (loading || reloaded || Read<std::uint8_t>(kNow) != g_pendingWorld || Read<std::uint8_t>(kNow + 1) != g_pendingRoom) {
        LogLine("result sync: the leader's %s dropped: %s (its run is over here)", KindName(g_pendingKind),
            loading ? "a room is loading" : reloaded ? "a room was loaded since" : "we are in another room");
        g_pending = false;
        g_pressing = false;
        if (!loading && !reloaded) GiveUp();  // our game stayed put: the menu up here is our player's
        return;
    }
    if (now - g_pendingSince > kStaleMs) {
        LogLine("result sync: the leader's %s wasn't used here (no such menu or mission for 20 s)", KindName(g_pendingKind));
        GiveUp();
        return;
    }
    const std::uint32_t here = MissionHash();
    if (MenuOffers(g_pendingKind)) {
        // The result menu (YOU LOSE) may come after the mission object is gone: no mission here is fine then.
        if (here && g_pendingMission && here != g_pendingMission) {
            LogLine("result sync: the leader's %s was for another mission: dropped", KindName(g_pendingKind));
            GiveUp();
            return;
        }
        if (!PressInMenu(g_pendingKind, g_wait, g_presses, g_pressing)) {
            LogLine("result sync: our menu took none of %d presses for the leader's %s: left to our player", g_presses,
                KindName(g_pendingKind));
            GiveUp();
        }
        return;
    }
    g_pressing = false;
    if (now - g_pendingSince > kNoMenuMs && here && here == g_pendingMission &&
        Read<std::uint8_t>(kNow) == g_pendingWorld && Read<std::uint8_t>(kNow + 1) == g_pendingRoom &&
        Read<std::uint8_t>(kOpenMenu) == 0xFF)
        Apply("made here too (our game showed no menu for it; the same mission runs)");
}

}  // namespace kh2coop
