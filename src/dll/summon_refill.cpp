// A friend's Stitch gives us what he gives the player who called him: see summon_refill_rules.hpp for the amounts. MP comes by
// the call his own move makes for Sora (exe+0x1C8285), with that move's light on us. With several players in his room each game
// gives its own player a part of it, the caller's game too: its Stitch's call and his HP time are changed here.

#include "summon_refill.hpp"

#include <windows.h>

#include <cstdint>
#include <intrin.h>

#include "avatar_link.hpp"
#include "common.hpp"
#include "downed.hpp"
#include "effect_gate.hpp"
#include "offsets.hpp"
#include "party_link.hpp"
#include "puppet.hpp"
#include "summon_gauge_rules.hpp"
#include "summon_refill_rules.hpp"
#include "summon_sync.hpp"

namespace kh2coop {
namespace {

using Addr = std::uintptr_t;
using Byte = std::uint8_t;

constexpr std::uint32_t kStitch = 0x30A;  // his object row
constexpr Addr kStats = 0x5C0;            // of the actor; there: HP, its most
constexpr int kLight = 10;                // his effect on Sora as the MP comes

constexpr Addr kMpUnder = 0x1B3780;  // (actor, share): his own question
constexpr Byte kSigMpUnder[] = {0x8B, 0x81, 0xB8, 0x09, 0x00, 0x00, 0xC1, 0xE8, 0x02, 0xA8, 0x01};
constexpr Addr kFillMp = 0x3C2040;  // (stat block, 0)
constexpr Addr kStitchFilled = 0x1C828A;  // his own call of it returns here
constexpr Addr kStitchHpFrames = 0x721554;  // in his numbers, a float
constexpr Byte kSigFillMp[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0xF3, 0x0F, 0x10, 0x89, 0xC0, 0x01, 0x00, 0x00};
constexpr Addr kAddMp = 0x3C0CD0;  // (stat block, amount, 0)
constexpr Byte kSigAddMp[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9};
constexpr Addr kMpMost = 0x184, kChargeLeft = 0x1BC, kCharge = 0x1C0;  // of the stat block
constexpr Addr kActorEffect = 0x3B6670;  // (whose effects, number, 1, 0, on whom)
constexpr Byte kSigActorEffect[] = {0x48, 0x83, 0xEC, 0x38, 0x4C, 0x8D, 0x91, 0x80, 0x00, 0x00, 0x00};

bool g_on = false;
summon_refill::Timers g_timers;
void(__fastcall* g_realFillMp)(Addr stats, int) = nullptr;

template <class Fn>
Fn Code(Addr rva) {
    return reinterpret_cast<Fn>(GameBase() + rva);
}

// How many players stand in our room, us included; 1 when nothing is shared.
int PlayersHere() {
    if (SessionSettingInt("KH2COOP_SUMMON_SHARE", 1) != 1) return 1;
    const Byte* const place = reinterpret_cast<const Byte*>(GameBase() + offsets::kNow);
    int here = 1;
    PeerPose pose{};
    for (unsigned p = 0; p < kPartyPlayerCount; ++p)
        here += p != NetLinkPlayerId() && NetLinkPlayerRecent(p, pose, kPresentPoseMs) && pose.world == place[0] && pose.room == place[1];
    return here;
}

// Stitch's MP for the player with these stats.
void GiveMp(Addr stats, int players) {
    float& left = *reinterpret_cast<float*>(stats + kChargeLeft);
    const float whole = *reinterpret_cast<const float*>(stats + kCharge);
    const float after = whole > 0.0f ? summon_refill::ChargeLeft(left, whole, players) : 0.0f;
    if (players < 2 || (whole > 0.0f && after <= 0.0f))
        g_realFillMp(stats, 0);
    else if (whole > 0.0f)
        left = after;
    else
        Code<int(__fastcall*)(Addr, int, int)>(kAddMp)(stats, summon_refill::MpPart(*reinterpret_cast<const int*>(stats + kMpMost), players), 0);
}

void __fastcall HookFillMp(Addr stats, int flag) {
    if (reinterpret_cast<Addr>(_ReturnAddress()) != GameBase() + kStitchFilled) return g_realFillMp(stats, flag);
    const int players = PlayersHere();
    static unsigned logged = 0;
    if (logged++ < 40) LogLine("summon refill: our Stitch gave us 1/%d of our MP", players);
    GiveMp(stats, players);
}

// The friend whose Stitch is out in our room, -1 none.
int StitchsPlayer() {
    summon_gauge::Bar bar;
    const int player = SummonSyncFriendsTime(bar);
    PeerPose pose{};
    if (player < 0 || SummonSyncFriendsObject(static_cast<unsigned>(player)) != kStitch ||
        !NetLinkPlayerNow(static_cast<unsigned>(player), pose))
        return -1;
    const Byte* const place = reinterpret_cast<const Byte*>(GameBase() + offsets::kNow);
    return pose.world == place[0] && pose.room == place[1] ? player : -1;
}

void Frame(bool roomTransition) {
    const Addr sora = roomTransition ? 0 : *reinterpret_cast<const Addr*>(GameBase() + offsets::kListHead);
    const Addr stats = sora != 0 ? *reinterpret_cast<const Addr*>(sora + kStats) : 0;
    const int player = stats != 0 && !KnockDownIsDown() ? StitchsPlayer() : -1;
    const std::int32_t* const hp = reinterpret_cast<const std::int32_t*>(stats);
    const bool out = player >= 0 && hp[0] > 0;
    const int players = PlayersHere();
    *reinterpret_cast<float*>(GameBase() + kStitchHpFrames) = static_cast<float>(summon_refill::kHpFrames * players);
    const summon_refill::Gift gift = summon_refill::Step(g_timers, out, out && hp[0] < hp[1],
        out && Code<bool(__fastcall*)(Addr, float)>(kMpUnder)(sora, summon_refill::kMpLow), players);
    if (gift.hp) ProxyApplyHp(sora, 1, 0);
    if (gift.mp) {
        GiveMp(stats, players);
        const Addr stitch = SummonSyncStandInActor(static_cast<unsigned>(player), 0);
        if (stitch && FieldEffectCreateAllowed(ReadEffectMode(GameBase())))  // no light behind a menu
            Code<void(__fastcall*)(Addr, int, int, int, Addr)>(kActorEffect)(stitch, kLight, 1, 0, sora);
    }
    static unsigned logged = 0;
    if ((gift.hp || gift.mp) && logged++ < 40)
        LogLine("summon refill: player %d's Stitch gave us %s (shared by %d)", player + 1, gift.mp ? "MP" : "1 HP", players);
}

}  // namespace

void SummonRefillInit() {
    if (SettingInt("KH2COOP_SUMMON_REFILL", 1) != 1) return;
    g_on = ExeCodeIs(kMpUnder, kSigMpUnder, sizeof(kSigMpUnder)) && ExeCodeIs(kAddMp, kSigAddMp, sizeof(kSigAddMp)) &&
           ExeCodeIs(kActorEffect, kSigActorEffect, sizeof(kSigActorEffect));
    g_on = g_on && *reinterpret_cast<const float*>(GameBase() + kStitchHpFrames) == static_cast<float>(summon_refill::kHpFrames) &&
           InstallHook(kFillMp, kSigFillMp, sizeof(kSigFillMp), reinterpret_cast<void*>(&HookFillMp), reinterpret_cast<void**>(&g_realFillMp),
               "Stitch's MP, shared out");
    if (!g_on) LogLine("summon refill: off: the game's functions don't match this build");
}

void SummonRefillFrame(bool roomTransition) {
    if (!g_on || !GameBase()) return;
    __try {
        Frame(roomTransition);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static unsigned faults = 0;
        if (++faults > 8) g_on = false;
        if (faults <= 4 || !g_on) LogLine("summon refill: a frame faulted (%u)%s", faults, g_on ? "" : ": off");
    }
}

}  // namespace kh2coop
