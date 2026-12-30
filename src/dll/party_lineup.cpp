// The party's members (who is in the field with Sora) the same in both games.
//
// The game: the world party entry save+0x3534 + 4*world (exe+0x3E2E20(world, or -1 for the current one) -> u8[4]: the
// player, the two members in the field and the bench; the low 5 bits are the character, 0x12 = none). The pause menu's
// Party screen keeps its choice in a working copy (pointer exe+0xBF0E68, made from the live entry when the screen opens)
// and applies it on close with exe+0x36B460, against the live entry:
//   - both members changed = they swapped places: the live entry's places 1 and 2 swap (exe+0x3E38D0), nothing else;
//   - the bench member that the choice puts in place i: outside the field places i and 3 swap; in the field a task
//     (exe+0x36B400, in the pause menu's task group) sends the leaving member off, frees its files, loads the coming
//     one's files and sound bank and builds it where the other stood (exe+0x3E90E0), then benches the leaving one.
// The other game runs none of it: its entry and its field keep the old members, so it has no actor with the host's new
// member's object id and world_sync.cpp has nothing to mirror that member on.
// That task can't run in a live field: the menu's group keeps the field frozen until it's done, and in the field's group
// the companions' AI step calls the removed member's AI object (exe+0x1B3A0F) and other code reads the freed member
// (exe+0x1A52DC, EFACCAFE). So the other game gets the new members the way every room gets them: its entry is made the
// same and the room is loaded again (follow.cpp RoomFollowReloadRoom, the same reload that brings Donald and Goofy back
// after the other game is gone). Only that game reloads (a second or two of black screen, Sora back at the room's
// entrance); a Party change is never in a fight.
// Here:
//   Host:   streams its entry for its world ("KH2y") when it changes and every second.
//   Friend: once it is safe (in the field, no menu, no load, no cutscene, no Drive Form, summon or Limit), makes its
//           entry the host's. Places 1 and 2 swapped: that's all (as in the Party screen). Other members: the room is
//           reloaded to build them.
//   Friend's own Party screen: its game applies the choice itself; the choice goes to the host ("KH2y" with the request
//           flag, over the reliable link), which makes its entry the same as soon as it safely can and, for other members,
//           reloads its room (the load barrier takes the friend's game through the same reload). The friend keeps its own
//           choice meanwhile (LineupAskState).

#include "party_lineup.hpp"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "follow.hpp"
#include "limit_sync.hpp"
#include "puppet.hpp"
#include "reliable_link.hpp"
#include "sender_rules.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

constexpr std::uint32_t kMagic = 0x7932484B;  // "KH2y"
constexpr std::uint16_t kVersion = 2;
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;              // u8 world, room
constexpr std::uintptr_t kPartyEntry = 0x3E2E20;       // (world or -1) -> u8[4]
constexpr std::uintptr_t kInField = ::kh2coop::offsets::kInField;          // u8: 0 while a room loads
constexpr std::uintptr_t kOpenMenu = 0x7435D0;         // u8: 0xFF = no menu
constexpr std::uintptr_t kFrozenGroups = 0x2A171E8;    // u32: 0 = no entity group frozen (cutscenes...)
constexpr std::uintptr_t kSceneState = 0xB65210;       // u32: 3 = a story cutscene is playing
constexpr std::uintptr_t kLoadTask = ::kh2coop::offsets::kLoadTask;         // the load task a room change makes
constexpr std::uintptr_t kPlayer = ::kh2coop::offsets::kPlayer;          // the player actor
constexpr std::uintptr_t kSummonState = ::kh2coop::offsets::kSummonState;     // u32, 2 = a summon is out
constexpr std::uintptr_t kAntiInBattle = ::kh2coop::offsets::kAntiInBattle;          // u32: 1 while enemies are around
constexpr std::uintptr_t kWorkingCopy = 0xBF0E68;      // u8* the Party screen's choice (while it is open)
constexpr std::uintptr_t kApplied = 0xBF0E70;          // u8: the Party screen applied its choice
constexpr std::uintptr_t kMenuApply = 0x36B460;
constexpr std::uint8_t kMenuApplyBytes[] = {0x40, 0x56, 0x48, 0x83, 0xEC, 0x40, 0xB9, 0xFF, 0xFF, 0xFF, 0xFF};
constexpr std::uint8_t kFlagRequest = 1;
constexpr std::uint64_t kSendEveryMs = 1000, kStaleMs = 5000, kReloadGiveUpMs = 30000;
// How long the host holds a request; the friend holds its choice a little longer, for the answer to get back.
constexpr std::uint64_t kAskHoldMs = 60000, kOwnChoiceMs = kAskHoldMs + kStaleMs;

#pragma pack(push, 1)
struct Packet {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint32_t build;
    std::uint8_t world, flags;
    std::uint8_t entry[4];
    std::uint32_t seq;
};
#pragma pack(pop)

bool g_on = false, g_host = false;
std::uint32_t g_seq = 0;
std::uint8_t g_sentWorld = 0xFF, g_sent[4] = {};
std::uint64_t g_sentAt = 0;
// What we want our entry to be: the host's (friend) or the friend's request (host).
bool g_haveWant = false;
std::uint8_t g_wantWorld = 0xFF, g_want[4] = {};
std::uint64_t g_wantAt = 0;
// Host: our entry when we first saw the request in its world.
bool g_haveBase = false;
std::uint8_t g_wantBase[4] = {};
// Friend: our own Party screen's choice, kept until the host has it; g_ownBase = the host's entry when we chose.
bool g_ownChoice = false;
std::uint8_t g_own[4] = {}, g_ownBase[4] = {}, g_ownWorld = 0xFF;
std::uint64_t g_ownAt = 0;
// Our entry has members our field doesn't: the room is to be loaded again (in this world and room).
bool g_reloadPending = false;
std::uint16_t g_reloadRoom = 0xFFFF;
std::uint64_t g_reloadSince = 0;
std::uint32_t g_blockedLogs = 0;
const char* g_lastWait = nullptr;

using PFN_MenuApply = bool(__fastcall*)();
PFN_MenuApply g_realMenuApply = nullptr;

template <typename T>
T Fn(std::uintptr_t rva) { return reinterpret_cast<T>(GameBase() + rva); }
template <typename T>
T At(std::uintptr_t rva) { return *reinterpret_cast<const volatile T*>(GameBase() + rva); }

std::uint64_t Now() { return GetTickCount64(); }
std::uint8_t* Entry() { return Fn<std::uint8_t*(__fastcall*)(int)>(kPartyEntry)(-1); }
std::uint8_t Char(const std::uint8_t* e, int place) { return e[place] & 0x1F; }
std::uint16_t Room() { return At<std::uint16_t>(kNow); }

// The same two members in the field (in either order) and the same one on the bench.
bool OrderOnly(const std::uint8_t* a, const std::uint8_t* b) {
    return Char(a, 3) == Char(b, 3) && ((Char(a, 1) == Char(b, 1) && Char(a, 2) == Char(b, 2)) ||
                                        (Char(a, 1) == Char(b, 2) && Char(a, 2) == Char(b, 1)));
}

void Text(const std::uint8_t* e, char (&out)[24]) {
    sprintf_s(out, "%02X %02X %02X %02X", e[0], e[1], e[2], e[3]);
}

void Send(const std::uint8_t* entry, std::uint8_t world, std::uint8_t flags) {
    Packet p{kMagic, kVersion, NetLinkBuild(), world, flags, {}, ++g_seq};
    std::memcpy(p.entry, entry, 4);
    // The stream repeats itself every second; a request is said once and must arrive.
    if (flags & kFlagRequest) ReliableSendNoted("party-lineup", 0, &p, static_cast<int>(sizeof(p)));
    else NetLinkSendRaw(&p, sizeof(p));
}

void LogWait(const char* what, const char* why) {
    if (why != g_lastWait && g_blockedLogs < 60) {
        ++g_blockedLogs;
        LogLine("party lineup: %s; waiting (%s)", what, why);
    }
    g_lastWait = why;
}

bool RoomLoads() { return !At<std::uint8_t>(kInField) || At<std::uintptr_t>(kLoadTask); }

// Why our entry can't be changed right now (nullptr = it can).
const char* WaitReason() {
    if (RoomLoads()) return "a room loads";
    if (At<std::uint8_t>(kOpenMenu) != 0xFF) return "a menu is open";
    if (At<std::uint32_t>(kFrozenGroups) || At<std::uint32_t>(kSceneState) == 3) return "a cutscene";
    if (!At<std::uintptr_t>(kPlayer)) return "no player";
    if (ProxyDriveForm() != 0) return "our Drive Form";
    if (At<std::uint32_t>(kSummonState) == 2) return "our summon";
    if (LimitShareAnyLimit()) return "a Limit";
    return nullptr;
}

// Makes our live entry the wanted one; members our field doesn't have are built by reloading the room.
void TakeEntry(const std::uint8_t* want, std::uint8_t world) {
    std::uint8_t* live = Entry();
    if (!live) return;
    char a[24], b[24];
    Text(live, a);
    Text(want, b);
    const bool same = sender_rules::LineupSameMembers(live, want), order = !same && OrderOnly(live, want);
    std::memcpy(live + 1, want + 1, 3);
    if (same) return;
    if (order) {
        LogLine("party lineup: world %02X entry %s -> %s: the two members swapped places (the entry is all that changes)",
            world, a, b);
        return;
    }
    g_reloadPending = true;
    g_reloadRoom = Room();
    g_reloadSince = Now();
    g_lastWait = nullptr;
    LogLine("party lineup: world %02X entry %s -> %s: other members; our room is reloaded to build them", world, a, b);
}

// A pending reload: true while it still waits (nothing else to do this frame).
bool ReloadStep() {
    if (!g_reloadPending) return false;
    // Also the same room again, with the host's new program: a second load would play its opening scene twice.
    if (Room() != g_reloadRoom || RoomLoads()) {
        g_reloadPending = false;
        LogLine("party lineup: another room load came first: it builds the members");
        return false;
    }
    if (Now() - g_reloadSince > kReloadGiveUpMs) {
        g_reloadPending = false;
        LogLine("party lineup: no safe moment to reload the room in %llu s: the next room builds the members",
            static_cast<unsigned long long>(kReloadGiveUpMs / 1000));
        return false;
    }
    const char* why = WaitReason();
    if (!why && At<std::uint32_t>(kAntiInBattle) == 1) why = "a fight";
    if (!why && !RoomFollowReloadRoom(&why) && !why) why = "refused";
    if (why) {
        LogWait("the room reload for the new members", why);
        return true;
    }
    g_reloadPending = false;
    g_lastWait = nullptr;
    LogLine("party lineup: reloading our room for the new members");
    return true;
}

bool __fastcall HookMenuApply() {
    __try {
        if (g_on && !At<std::uint8_t>(kApplied)) {
            const std::uint8_t* choice = At<std::uint8_t*>(kWorkingCopy);
            const std::uint8_t* live = Entry();
            if (choice && live && !sender_rules::LineupSameMembers(choice, live)) {
                char a[24], b[24];
                Text(live, a);
                Text(choice, b);
                const std::uint8_t world = At<std::uint8_t>(kNow);
                if (g_host) {
                    LogLine("party lineup: our Party screen: %s -> %s (streamed to the friend)", a, b);
                } else {
                    std::memcpy(g_ownBase, g_haveWant && g_wantWorld == world ? g_want : live, 4);
                    std::memcpy(g_own, choice, 4);
                    g_ownWorld = world;
                    g_ownChoice = true;
                    g_ownAt = Now();
                    Send(choice, world, kFlagRequest);
                    LogLine("party lineup: our Party screen: %s -> %s (asked the host for it)", a, b);
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return g_realMenuApply();
}

}  // namespace

void PartyLineupSetRole(bool host) {
    if (!g_on) return;
    g_host = host;
    g_seq = 0;
    g_sentWorld = 0xFF;
    std::memset(g_sent, 0, sizeof g_sent);
    g_sentAt = 0;
    g_haveWant = false;
    g_wantWorld = 0xFF;
    std::memset(g_want, 0, sizeof g_want);
    g_wantAt = 0;
    g_haveBase = false;
    g_ownChoice = false;
    g_ownWorld = 0xFF;
    g_ownAt = 0;
    g_reloadPending = false;
    g_reloadRoom = 0xFFFF;
    g_reloadSince = 0;
    g_blockedLogs = 0;
    g_lastWait = nullptr;
}

void PartyLineupInit(bool host) {
    g_host = host;
    g_on = InstallHook(kMenuApply, kMenuApplyBytes, sizeof(kMenuApplyBytes), reinterpret_cast<void*>(HookMenuApply),
                        reinterpret_cast<void**>(&g_realMenuApply), "party screen apply (party lineup)");
    LogLine("party lineup: %s", !g_on ? "off (hook failed)"
                            : host ? "on (host: our party members are streamed; the friend's Party screen asks us)"
                                   : "on (friend: our party members follow the host's)");
    PartyLineupSetRole(host);
}

void PartyLineupOnPacket(const char* buf, int n) {
    if (!g_on || n != static_cast<int>(sizeof(Packet))) return;
    Packet p;
    std::memcpy(&p, buf, sizeof(p));
    if (p.version != kVersion || p.build != NetLinkBuild()) return;
    const bool request = (p.flags & kFlagRequest) != 0;
    if (request != g_host) return;  // the host takes requests, the friend takes the host's stream
    // The stream is the host's, a request a friend's of this party; and the entry's bytes go into the live party entry,
    // so each must name a character the game has.
    if (!sender_rules::LineupSenderOk(request, NetLinkReceivePlayerId(), NetLinkPlayerId(), NetLinkPlayerCount()) ||
        !sender_rules::LineupEntryOk(p.entry) || p.world >= 0x20)
        return;
    if (!g_haveWant || p.world != g_wantWorld || !sender_rules::LineupSameMembers(p.entry, g_want)) {
        char t[24];
        Text(p.entry, t);
        if (request) LogLine("party lineup: the friend asks for world %02X entry %s", p.world, t);
        else LogLine("party lineup: the host's world %02X entry is %s", p.world, t);
    }
    g_haveWant = true;
    g_wantWorld = p.world;
    std::memcpy(g_want, p.entry, 4);
    g_wantAt = Now();
    g_haveBase = false;
}

void PartyLineupFrame() {
    if (!g_on) return;
    __try {
        const std::uint8_t world = At<std::uint8_t>(kNow);
        const std::uint8_t* live = world < 0x20 ? Entry() : nullptr;
        if (!live) return;
        if (g_host) {
            const std::uint64_t now = Now();
            if (world != g_sentWorld || std::memcmp(live, g_sent, 4) != 0 || now - g_sentAt >= kSendEveryMs) {
                if (world != g_sentWorld || !sender_rules::LineupSameMembers(live, g_sent)) {
                    char t[24];
                    Text(live, t);
                    LogLine("party lineup: our world %02X entry is %s (streamed)", world, t);
                }
                std::memcpy(g_sent, live, 4);
                g_sentWorld = world;
                g_sentAt = now;
                Send(live, world, 0);
            }
        }
        if (ReloadStep()) return;
        if (!g_haveWant) return;
        if (g_host) {
            const std::uint64_t age = Now() - g_wantAt;
            if (g_wantWorld != world) {
                if (age > kAskHoldMs) g_haveWant = false;
                return;
            }
            if (!g_haveBase) std::memcpy(g_wantBase, live, 4);
            g_haveBase = true;
            if (sender_rules::LineupAskState(live, g_wantBase, g_want, age, kAskHoldMs) == sender_rules::LineupAsk::Dropped) {
                LogLine("party lineup: the friend's request is dropped (our party changed since, or it waited too long)");
                g_haveWant = false;
                return;
            }
        } else {
            if (g_wantWorld != world || Now() - g_wantAt > kStaleMs) return;
            if (g_ownChoice) {
                if (world == g_ownWorld && sender_rules::LineupAskState(g_want, g_ownBase, g_own, Now() - g_ownAt,
                        kOwnChoiceMs) == sender_rules::LineupAsk::Waiting)
                    return;  // the host hasn't taken our own choice yet
                g_ownChoice = false;
            }
        }
        if (sender_rules::LineupSameMembers(live, g_want)) {
            if (g_host) g_haveWant = false;  // the friend's request is done
            g_lastWait = nullptr;
            return;
        }
        if (const char* why = WaitReason()) {
            LogWait(g_host ? "our entry differs from the friend's request" : "our entry differs from the host's", why);
            return;
        }
        g_lastWait = nullptr;
        TakeEntry(g_want, world);
        if (g_host) g_haveWant = false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

}  // namespace kh2coop
