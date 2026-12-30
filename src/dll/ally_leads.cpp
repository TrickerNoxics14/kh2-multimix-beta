// Donald and Goofy follow any player of the party (ally_leads.hpp).
//
// The allies' code reads its leader from one table, {our Sora, ally 1, ally 2}, filled once a frame before they think, and the
// way he walked from a list of 32 places beside it (one more every few steps; an ally that can't see him goes along it). For
// the time an ally thinks and moves, both are the ones of the player it goes with: that player's copy, and a list we keep the
// same way with the game's own function. So is the enemy the leader aims at (the friends' lock-ons are shared already).
// Its script and its actions run apart from its brain and ask "where is my leader" and "go to him" themselves: those two
// functions are covered too, or the ally is sent to one player by its brain and to the other by its script, on the spot.
// Where an ally stands beside its leader is worked out once a frame for both together: again for each friend who leads one.
// Only the host's allies think; the friends' games show what they do (companion_sync.cpp, world_sync.cpp).

#include "ally_leads.hpp"

#include <windows.h>

#include <cstring>

#include "ally_leads_rules.hpp"
#include "avatar_link.hpp"
#include "common.hpp"
#include "limit_sync.hpp"
#include "lockon_sync.hpp"
#include "offsets.hpp"
#include "party_link.hpp"
#include "puppet.hpp"
#include "summon_sync.hpp"
#include "world_sync.hpp"

namespace kh2coop {
namespace {

using ally_leads::kAllies;

constexpr std::uintptr_t kTable = 0xAD6A18;     // our Sora, ally 1, ally 2
constexpr std::uintptr_t kTrail = 0xAD6AE0;     // the way our Sora walked
constexpr std::uintptr_t kAim = 0xAD6AC8;       // the enemy he aims at: {handle, point, handle, -1, 0}
constexpr std::uintptr_t kStruck = 0xAD6A78;    // the enemy he struck last (an actor), 0 = none lately
constexpr std::uintptr_t kAimAt = 0x3BEE60;      // (aim, actor, point)
constexpr std::uintptr_t kNoAim = 0x3BDA50;      // (aim)
constexpr std::uintptr_t kTrailStep = 0x1B3EA0;  // (trail, place): notes the place when it is far enough from the last one
constexpr std::uintptr_t kPlaceOf = 0x3B5B40;    // (actor) -> its place, four floats
constexpr std::uint8_t kTrailStepBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x18, 0x55, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x63, 0x41, 0x04, 0x48, 0x8B};
constexpr std::uintptr_t kBrain = 0x1B15F0;      // (ally): a frame of its thinking, the jump back to a leader far ahead too
constexpr std::uint8_t kBrainBytes[] = {0x40, 0x57, 0x48, 0x83, 0xEC, 0x60, 0xF7, 0x81, 0x18, 0x0E, 0x00, 0x00};
constexpr std::uintptr_t kFindLeader = 0x1B8910;  // (ally, bool) -> bool: way and distance to him, into the ally's +0xE1C
constexpr std::uint8_t kFindLeaderBytes[] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x68, 0x18, 0x48, 0x89, 0x70, 0x20, 0x57};
constexpr std::uintptr_t kGoToLeader = 0x1B4820;  // (ally): its way and pace towards him (the script's follow_player)
constexpr std::uint8_t kGoToLeaderBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8D, 0x91, 0x1C, 0x0E, 0x00, 0x00};
constexpr std::uintptr_t kWorkOutSpots = 0x1B2450;  // (): the spots from the table's leader, once a frame
constexpr std::uint8_t kWorkOutSpotsBytes[] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x20, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56};
constexpr std::uintptr_t kSpots = 0x71D760;      // the leader's place, ally 1's spot, ally 2's; the same of the frame before
constexpr std::uintptr_t kAttackers = 0xAD6A70;  // how many enemies are noted as hurting our Sora (their list is at 0xAD6A30)
constexpr std::uintptr_t kState = 0x18C;         // actor: what it does; bit 14 = no ground under it
constexpr std::uint32_t kInTheAir = 1u << 14;
constexpr std::uintptr_t kTrailTried = 0xF70;     // ally: how many places of the trail it has tried to catch up at
constexpr std::uintptr_t kNumbers = 0x5C0;       // actor: its HP block (a copy has our own Sora's), read without a test

struct Trail {  // the game's
    std::uint8_t moved, stepped;
    std::uint8_t pad[2];
    std::int32_t last;  // -1: none yet
    float place[32][4];
};
static_assert(sizeof(Trail) == 0x208);

struct Spots {  // the game's
    float now[3][4], before[3][4];
};
static_assert(sizeof(Spots) == 0x60);

bool g_on = false;
int g_forced = 0;              // debug: both go with this player (1..6)
std::uint32_t g_visit = 0;     // the room visit the draw was for
bool g_drawn = false;
int g_leads[kAllies] = {0, 0};
Trail g_trail[kPartyPlayerCount];
Spots g_spots[kPartyPlayerCount];      // the allies' spots beside each friend who leads one
bool g_spotsKnown[kPartyPlayerCount];  // worked out this frame
std::uint32_t g_roll = 0;
struct Aim {
    std::uint32_t word[5];
};

bool g_inside = false;
std::uintptr_t g_leaderWas = 0, g_struckWas = 0;
Aim g_aimWas;
Trail g_trailWas;
Spots g_spotsWas;
int g_attackersWas = 0;

template <typename T>
T Get(std::uintptr_t at) { return *reinterpret_cast<const volatile T*>(at); }

std::uintptr_t Ally(int k) { return Get<std::uintptr_t>(GameBase() + kTable + 8 * (k + 1)); }

// The copy of a friend who is in our room; 0 while they are not, or for ourselves.
std::uintptr_t LeaderActor(int player) {
    if (player <= 0 || player >= static_cast<int>(kPartyPlayerCount)) return 0;
    PeerPose pose{};
    if (!NetLinkPlayerNow(static_cast<unsigned>(player), pose) || !pose.hasActor) return 0;
    if (Get<std::uint16_t>(GameBase() + offsets::kNow) != (pose.world | pose.room << 8)) return 0;
    const std::uintptr_t copy = SummonSyncCopyOfPlayer(static_cast<unsigned>(player));
    return copy != 0 && Get<std::uintptr_t>(copy + kNumbers) != 0 ? copy : 0;
}

int LeadOf(std::uintptr_t ally) {
    for (int k = 0; k < kAllies; ++k)
        if (ally != 0 && Ally(k) == ally) return g_leads[k];
    return 0;
}

void DrawForRoom() {
    int players[kPartyPlayerCount] = {}, count = 0;
    for (unsigned p = 0; p < kPartyPlayerCount; ++p)
        if (p == NetLinkPlayerId() || NetLinkPlayerPlays(p)) players[count++] = static_cast<int>(p);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    g_roll = (g_roll ^ static_cast<std::uint32_t>(t.QuadPart)) * 1664525u + 1013904223u;
    if (count) ally_leads::Draw(players, count, g_roll >> 8, g_leads);
    if (g_forced > 0) g_leads[0] = g_leads[1] = g_forced - 1;
    for (Trail& trail : g_trail) trail.last = -1;
    if (count > 1)
        LogLine("allies: in this room Donald's place goes with player %d, Goofy's with player %d", g_leads[0] + 1, g_leads[1] + 1);
}

void Frame() {
    const std::uint32_t visit = WorldRoomInstance();
    if (!g_drawn || visit != g_visit) {
        g_visit = visit;
        g_drawn = true;
        DrawForRoom();
    }
    int limitOf[kAllies];
    for (int k = 0; k < kAllies; ++k) limitOf[k] = LimitShareUserOfPartner(k);
    if (g_forced == 0 && ally_leads::TakeAlong(limitOf, g_leads))
        LogLine("allies: a Limit takes them along: Donald's place goes with player %d now, Goofy's with player %d", g_leads[0] + 1, g_leads[1] + 1);
    for (int p = 1; p < static_cast<int>(kPartyPlayerCount); ++p) {  // every friend: a Limit can give them an ally any time
        const std::uintptr_t copy = LeaderActor(p);
        if (copy == 0) {
            g_trail[p].last = -1;
            continue;
        }
        if (Get<std::uint32_t>(copy + kState) & kInTheAir) continue;
        const std::uintptr_t place = reinterpret_cast<std::uintptr_t(__fastcall*)(std::uintptr_t)>(GameBase() + kPlaceOf)(copy);
        if (!reinterpret_cast<bool(__fastcall*)(Trail*, std::uintptr_t)>(GameBase() + kTrailStep)(&g_trail[p], place)) continue;
        for (int k = 0; k < kAllies; ++k)
            if (g_leads[k] == p && Ally(k) != 0) *reinterpret_cast<std::int32_t*>(Ally(k) + kTrailTried) = 0;
    }
}

void(__fastcall* g_realSpots)() = nullptr;

bool Active();

void SpotsBesideFriends() {
    auto* table = reinterpret_cast<std::uintptr_t*>(GameBase() + kTable);
    auto* spots = reinterpret_cast<Spots*>(GameBase() + kSpots);
    const std::uintptr_t was[3] = {table[0], table[1], table[2]};
    const Spots ours = *spots;
    __try {
        for (int p = 1; p < static_cast<int>(kPartyPlayerCount); ++p) {
            if (g_leads[0] != p && g_leads[1] != p) continue;
            const std::uintptr_t copy = LeaderActor(p);
            if (copy == 0) continue;
            table[0] = copy;
            for (int k = 0; k < kAllies; ++k) table[k + 1] = g_leads[k] == p ? was[k + 1] : 0;  // else they share out its two sides
            *spots = g_spots[p];
            g_realSpots();
            g_spots[p] = *spots;
            g_spotsKnown[p] = true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    for (int k = 0; k < 3; ++k) table[k] = was[k];
    *spots = ours;
}

void __fastcall OnSpots() {
    g_realSpots();
    for (bool& known : g_spotsKnown) known = false;
    if (Active()) SpotsBesideFriends();
}

bool Active() { return g_on && CoopOn() && NetLinkHasRole() && NetLinkIsHost() && NetLinkPlayerCount() > 1; }

// The leader's copy to put in the table for this ally, 0 for our own Sora.
std::uintptr_t FriendFor(std::uintptr_t ally, int& player) {
    __try {
        player = LeadOf(ally);
        return LeaderActor(player);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void(__fastcall* g_realBrain)(std::uintptr_t) = nullptr;
bool(__fastcall* g_realFindLeader)(std::uintptr_t, bool) = nullptr;
void(__fastcall* g_realGoToLeader)(std::uintptr_t) = nullptr;

void __fastcall OnBrain(std::uintptr_t ally) {
    AllyLeadScope lead(ally);
    g_realBrain(ally);
}

bool __fastcall OnFindLeader(std::uintptr_t ally, bool quick) {
    AllyLeadScope lead(ally);
    return g_realFindLeader(ally, quick);
}

void __fastcall OnGoToLeader(std::uintptr_t ally) {
    AllyLeadScope lead(ally);
    g_realGoToLeader(ally);
}

}  // namespace

void AllyLeadsInit() {
    g_on = SettingInt("KH2COOP_ALLIES_FOLLOW", 1) != 0;
    g_forced = SettingInt("KH2COOP_TEST_ALLIES_FOLLOW", 0);
    if (g_on && !ExeCodeIs(kTrailStep, kTrailStepBytes, sizeof(kTrailStepBytes))) g_on = false;
    // All of them or none: an ally whose brain and script go with different players runs on the spot between them.
    if (g_on && !(ExeCodeIs(kBrain, kBrainBytes, sizeof(kBrainBytes)) && ExeCodeIs(kFindLeader, kFindLeaderBytes, sizeof(kFindLeaderBytes)) &&
                  ExeCodeIs(kGoToLeader, kGoToLeaderBytes, sizeof(kGoToLeaderBytes)) &&
                  InstallHook(kWorkOutSpots, kWorkOutSpotsBytes, sizeof(kWorkOutSpotsBytes), reinterpret_cast<void*>(&OnSpots),
                              reinterpret_cast<void**>(&g_realSpots), "allies' spots beside a leader") &&
                  InstallHook(kBrain, kBrainBytes, sizeof(kBrainBytes), reinterpret_cast<void*>(&OnBrain),
                              reinterpret_cast<void**>(&g_realBrain), "ally brain") &&
                  InstallHook(kFindLeader, kFindLeaderBytes, sizeof(kFindLeaderBytes), reinterpret_cast<void*>(&OnFindLeader),
                              reinterpret_cast<void**>(&g_realFindLeader), "ally finds its leader") &&
                  InstallHook(kGoToLeader, kGoToLeaderBytes, sizeof(kGoToLeaderBytes), reinterpret_cast<void*>(&OnGoToLeader),
                              reinterpret_cast<void**>(&g_realGoToLeader), "ally goes to its leader")))
        g_on = false;
    LogLine("allies: Donald and Goofy %s", g_on ? "go with any player: drawn in every new room, and a Limit takes its partner along"
                                               : "stay with the host (KH2COOP_ALLIES_FOLLOW=0, or not the game version we know)");
}

void AllyLeadsFrame() {
    g_inside = false;  // a fault inside an ally's step never reached the scope's end
    if (!Active()) {
        g_drawn = false;
        g_leads[0] = g_leads[1] = 0;
        return;
    }
    __try {
        Frame();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool AllyLeadsAway(std::uintptr_t ally) {
    int player = 0;
    return g_inside || (Active() && FriendFor(ally, player) != 0);
}

AllyLeadScope::AllyLeadScope(std::uintptr_t ally) {
    if (g_inside || !Active()) return;
    int player = 0;
    const std::uintptr_t leader = FriendFor(ally, player);
    if (leader == 0 || !g_spotsKnown[player] || g_trail[player].last < 0) return;
    auto* table = reinterpret_cast<std::uintptr_t*>(GameBase() + kTable);
    auto* trail = reinterpret_cast<Trail*>(GameBase() + kTrail);
    if (*table == 0) return;
    auto* aim = reinterpret_cast<Aim*>(GameBase() + kAim);
    auto* struck = reinterpret_cast<std::uintptr_t*>(GameBase() + kStruck);
    auto* spots = reinterpret_cast<Spots*>(GameBase() + kSpots);
    auto* attackers = reinterpret_cast<int*>(GameBase() + kAttackers);
    g_leaderWas = *table;
    g_spotsWas = *spots;
    g_attackersWas = *attackers;
    g_struckWas = *struck;
    g_aimWas = *aim;
    std::memcpy(&g_trailWas, trail, sizeof(Trail));
    *table = leader;
    *spots = g_spots[player];
    *struck = 0;
    *attackers = 0;  // ours: an ally that goes with a friend stays with them
    std::memcpy(trail, &g_trail[player], sizeof(Trail));
    std::uintptr_t enemy = 0;
    int point = 0;
    if (LockonSyncTargetOf(static_cast<unsigned>(player), enemy, point))
        reinterpret_cast<void(__fastcall*)(Aim*, std::uintptr_t, int)>(GameBase() + kAimAt)(aim, enemy, point);
    else
        reinterpret_cast<void(__fastcall*)(Aim*)>(GameBase() + kNoAim)(aim);
    g_inside = on_ = true;
}

AllyLeadScope::~AllyLeadScope() {
    if (!on_) return;
    *reinterpret_cast<std::uintptr_t*>(GameBase() + kTable) = g_leaderWas;
    *reinterpret_cast<std::uintptr_t*>(GameBase() + kStruck) = g_struckWas;
    *reinterpret_cast<Aim*>(GameBase() + kAim) = g_aimWas;
    *reinterpret_cast<Spots*>(GameBase() + kSpots) = g_spotsWas;
    *reinterpret_cast<int*>(GameBase() + kAttackers) = g_attackersWas;
    std::memcpy(reinterpret_cast<void*>(GameBase() + kTrail), &g_trailWas, sizeof(Trail));
    g_inside = false;
}

}  // namespace kh2coop
