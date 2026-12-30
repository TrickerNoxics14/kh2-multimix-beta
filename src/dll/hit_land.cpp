// A friend's hit lands on the host's enemy like a hit of the host's own.
//
// The damage of a friend's hit comes as a claim (world_sync.cpp). Everything else a hit does (the stagger, the script's
// damage event, the counterattack meter) happens only when the friend's copy, which replays the swing here, touches the
// enemy too, and many claims have no such swing. A claim whose swing does not come is made to land: the game's own steps
// for a direct hit (exe+0x3D0780, which its scripts use) with the copy as the attacker, the claimed attack and the
// direction the friend's game had. Its damage part is dropped like the copy's (the claim carries it).
//
// The counterattack meter ("revenge" in the game's data): an enemy adds the attack row's +0x2A to its +0xD48 on every hit
// (exe+0x3DB730, exe+0x3DBB90) and its stagger motion starts the counterattack once it reaches +0xD4C. A friend's hit adds
// half.
//
// KH2COOP_FRIEND_HITS_LAND: 1 on (default), 0 off, 2 only count and log.
#include "hit_land.hpp"

#include <windows.h>

#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "grab_sync.hpp"
#include "hit_land_rules.hpp"
#include "motion_mirror.hpp"
#include "offsets.hpp"
#include "party_players.hpp"
#include "puppet.hpp"

namespace kh2coop {
namespace {

using Addr = std::uintptr_t;
constexpr Addr kFnToObject = 0x4AD270;       // (handle) -> object
constexpr Addr kFnGameAlloc = 0x152430;      // (bytes)
constexpr Addr kFnAttackMake = 0x3CF830;     // (memory, attacker, whose hit sound, id, sub id, -1, -1) -> the attack object
constexpr Addr kFnAttackMayHit = 0x3D2060;   // (attack, victim) -> its team, its own hit list and state allow it
constexpr Addr kFnHitMake = 0x3D12C0;        // (attack, victim, attack row, body part) -> the hit record
constexpr Addr kFnHitFree = 0x3CE950;        // (hit record)
constexpr Addr kFnAttackEnd = 0x3D0EB0;      // (attack): removed in the next attack pass
constexpr Addr kAttackTable = 0x2AE57B0;     // -> {u32 version, i32 count, rows of 0x30 bytes}
constexpr Addr kFnMeterHitVt = 0x3DB730;     // (class, enemy, hit): adds to the meter, then the enemy hit handler
constexpr Addr kFnMeterHit = 0x3DBB90;       // (enemy, hit): the same for the boss classes
constexpr std::uint8_t kSigMeterHitVt[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x41, 0x8B, 0x48, 0x20};
constexpr std::uint8_t kSigMeterHit[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xF9};
constexpr Addr kMeterOff = 0xD48, kMeterFullOff = 0xD4C;  // f32
constexpr Addr kHitAttacker = 0x10, kHitAttack = 0x1C, kHitRow = 0x20, kHitPart = 0x24, kHitReaction = 0x26, kHitKind = 0x27;
constexpr Addr kClassOnHit = 0xC0;           // an actor class's "hit by" entry
constexpr Addr kActorObjectRow = 0x918;
constexpr int kAttackBytes = 200;
constexpr std::uint64_t kSwingWaitMs = 200;  // how long a claim waits for its swing (the copy is drawn about 0.1 s behind)

template <class T>
T Get(Addr at) {
    return *reinterpret_cast<const volatile T*>(at);
}
Addr ToObject(std::uint32_t handle) { return reinterpret_cast<Addr(__fastcall*)(std::uint32_t)>(GameBase() + kFnToObject)(handle); }

int g_mode = 0;
unsigned g_faults = 0;
std::uint32_t g_faultAttack = 0;  // the last attack that faulted: not made again
bool g_log = false;            // KH2COOP_CLAIM_LOG=1: every hit
land_rules::LandLedger g_ledger;
Addr g_nowEnemy = 0;           // the enemy whose hit is being handled, and that hit
HitDetails g_now{};
bool g_making = false;         // the hit being handled is one we made
bool g_strike = false;         // ... is a script's strike for a friend's command (land_rules::CopyAttack::HostStrike)
unsigned g_strikes = 0;
Addr g_meterEnemy = 0;         // the enemy whose meter this hit has raised, and the meter before
float g_meterBefore = 0.0f;
Addr g_openAttack = 0, g_openHit = 0;  // what MakeHit has taken from the game and not given back yet
unsigned g_swings = 0, g_early = 0, g_made = 0, g_repeats = 0, g_refused = 0, g_lines = 0;

std::uint64_t NowMs() { return GetTickCount64(); }

// The model's name (the actor's object row +8).
const char* NameOf(Addr actor) {
    __try {
        const Addr row = Get<Addr>(actor + kActorObjectRow);
        if (row > GameBase() && Get<std::uint32_t>(row)) return reinterpret_cast<const char*>(row + 8);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return "?";
}

// The attack row a claim names; 0 when this game has none (then nothing is made).
Addr RowOf(std::uint32_t attack, std::uint8_t variant) {
    const Addr table = Get<Addr>(GameBase() + kAttackTable);
    if (!table || (g_faults && land_rules::SameAttack(attack, g_faultAttack))) return 0;
    const int count = Get<std::int32_t>(table + 4);
    if (count <= 0 || count > 20000) return 0;
    Addr sameAttack = 0;
    for (int i = 0; i < count; ++i) {
        const Addr row = table + 8 + 0x30 * static_cast<Addr>(i);
        const auto head = Get<std::uint32_t>(row);
        if (!land_rules::SameAttack(head, attack) || Get<std::uint8_t>(row + 4) - 5u < 2u) continue;  // types 5 and 6 heal
        if (head == attack && Get<std::uint8_t>(row + 0x25) == variant) return row;
        if (!sameAttack) sameAttack = row;
    }
    return sameAttack;
}

float MeterOf(Addr enemy) {
    __try {
        return Get<float>(enemy + kMeterOff);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0.0f;
    }
}

int PlayerOfHit(Addr hit) {
    __try {
        const Addr attacker = ToObject(Get<std::uint32_t>(hit + kHitAttacker));
        return attacker ? PlayerIdOfCopy(attacker) : -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

// In the hit, before the enemy reacts to it (its reaction asks whether the meter is full).
void ShareMeter(Addr enemy, bool friends, bool repeat) {
    if (g_meterEnemy != enemy || g_mode != 1) return;
    const float after = MeterOf(enemy), want = land_rules::MeterAfter(g_meterBefore, after, friends, repeat);
    g_meterEnemy = 0;
    if (want == after) return;
    __try {
        *reinterpret_cast<float*>(enemy + kMeterOff) = want;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void NoteMeter(Addr enemy) {
    g_meterEnemy = enemy;
    g_meterBefore = MeterOf(enemy);
}

using MeterHitVtFn = void(__fastcall*)(void*, Addr, Addr);
using MeterHitFn = void(__fastcall*)(Addr, Addr);
MeterHitVtFn g_realMeterHitVt = nullptr;
MeterHitFn g_realMeterHit = nullptr;

void __fastcall OnMeterHitVt(void* cls, Addr enemy, Addr hit) {
    NoteMeter(enemy);
    g_realMeterHitVt(cls, enemy, hit);
    g_meterEnemy = 0;
}

void __fastcall OnMeterHit(Addr enemy, Addr hit) {
    NoteMeter(enemy);
    g_realMeterHit(enemy, hit);
    g_meterEnemy = 0;
}

bool MakeHit(Addr enemy, Addr attacker, const land_rules::LandSlot& s) {
    const Addr exe = GameBase();
    const Addr row = RowOf(s.attack, s.variant);
    if (!row) return false;
    const Addr memory = reinterpret_cast<Addr(__fastcall*)(int)>(exe + kFnGameAlloc)(kAttackBytes);
    if (!memory) return false;
    const Addr attack = reinterpret_cast<Addr(__fastcall*)(Addr, Addr, Addr, int, int, int, int)>(exe + kFnAttackMake)(
        memory, attacker, attacker, static_cast<int>(s.attack >> 16), static_cast<int>((s.attack >> 8) & 0xFF), -1, -1);
    // The third argument is the actor whose sound a hit plays (row +0x1C): the attacker for every swing of the game's own (0x4371D4,
    // 0x437337). The game's direct hit leaves it empty, which only an attack without a hit sound survives.
    g_openAttack = attack;
    bool landed = false;
    if (reinterpret_cast<bool(__fastcall*)(Addr, Addr)>(exe + kFnAttackMayHit)(attack, enemy)) {
        const Addr hit = reinterpret_cast<Addr(__fastcall*)(Addr, Addr, Addr, int)>(exe + kFnHitMake)(attack, enemy, row, 0);
        if (hit) {
            g_openHit = hit;
            *reinterpret_cast<std::uint8_t*>(hit + kHitPart) = 0;  // the body itself; the record keeps its last hit's
            std::memcpy(reinterpret_cast<void*>(hit), s.dir, sizeof(s.dir));
            const Addr cls = ToObject(Get<std::uint32_t>(enemy));
            g_making = true;
            reinterpret_cast<void(__fastcall*)(Addr, Addr, Addr)>(Get<Addr>(Get<Addr>(cls) + kClassOnHit))(cls, enemy, hit);
            g_making = false;
            g_openHit = 0;
            reinterpret_cast<void(__fastcall*)(Addr)>(exe + kFnHitFree)(hit);
            landed = true;
        }
    }
    g_openAttack = 0;
    reinterpret_cast<void(__fastcall*)(Addr)>(exe + kFnAttackEnd)(attack);
    return landed;
}

// After a fault: the attack must not stay in the world and hit on its own, and the hit record goes back (the game has 20).
void CloseOpenHit() {
    __try {
        if (g_openHit) reinterpret_cast<void(__fastcall*)(Addr)>(GameBase() + kFnHitFree)(g_openHit);
        if (g_openAttack) reinterpret_cast<void(__fastcall*)(Addr)>(GameBase() + kFnAttackEnd)(g_openAttack);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    g_openHit = g_openAttack = 0;
}

bool MakeHitGuarded(Addr enemy, Addr attacker, const land_rules::LandSlot& s) {
    __try {
        return MakeHit(enemy, attacker, s);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_making = false;
        CloseOpenHit();
        g_faultAttack = s.attack;
        if (++g_faults >= 3) g_mode = 2;  // the game's own state is not what we think
        LogLine("friend hits: making a hit land faulted (attack %08X)%s", s.attack, g_mode == 2 ? ": off for this session" : "");
        return false;
    }
}

}  // namespace

void HitLandInit() {
    g_mode = SettingInt("KH2COOP_FRIEND_HITS_LAND", 1);
    g_log = SettingInt("KH2COOP_CLAIM_LOG", 0) == 1;
    if (g_mode == 0) return;
    InstallHook(kFnMeterHitVt, kSigMeterHitVt, sizeof(kSigMeterHitVt), reinterpret_cast<void*>(OnMeterHitVt),
                reinterpret_cast<void**>(&g_realMeterHitVt), "enemy hit, counterattack meter (a friend's hit adds half)");
    InstallHook(kFnMeterHit, kSigMeterHit, sizeof(kSigMeterHit), reinterpret_cast<void*>(OnMeterHit),
                reinterpret_cast<void**>(&g_realMeterHit), "boss hit, counterattack meter (a friend's hit adds half)");
}

void HitLandClear() { g_ledger.Clear(); }

bool HitLandBegin(Addr enemy, Addr hit) {
    g_nowEnemy = 0;
    g_strike = false;
    __try {
        g_strike = !g_making && MoveEchoHostStrike(ToObject(Get<std::uint32_t>(hit + kHitAttack)));
        if (g_mode == 0) return true;
        const Addr row = ToObject(Get<std::uint32_t>(hit + kHitRow));
        if (!row) return true;
        g_now.attack = Get<std::uint32_t>(row);
        g_now.variant = Get<std::uint8_t>(row + 0x25);
        std::memcpy(g_now.dir, reinterpret_cast<const void*>(hit), sizeof(g_now.dir));
        g_nowEnemy = enemy;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
    if (!NetLinkIsHost()) return true;
    const int player = PlayerOfHit(hit);
    if (player < 0) return true;
    // A copy held by a script hits for this game alone: its player sends no claims meanwhile (world_sync.cpp).
    const Addr copy = g_making ? 0 : ToObject(Get<std::uint32_t>(hit + kHitAttacker));
    if (g_strike && g_strikes++ < 40)
        LogLine("friend hits: %s is struck by a script for player %d's command (attack %08X): counted here", NameOf(enemy), player + 1, g_now.attack);
    if (g_making || g_strike || GrabShareActorHeld(copy)) {
        ShareMeter(enemy, true, false);
        return true;
    }
    long long waited = -1;
    const land_rules::Swing verdict = g_ledger.Touch(enemy, static_cast<std::uint8_t>(player), g_now.attack, NowMs(), waited);
    ++g_swings;
    if (g_log)
        LogLine("friend hits: player %d's swing %08X touched %s here, %lld ms after its claim%s", player + 1, g_now.attack, NameOf(enemy),
                waited, verdict == land_rules::Swing::Repeat ? " was made to land: left out" : "");
    const bool repeat = verdict == land_rules::Swing::Repeat && g_mode == 1;
    ShareMeter(enemy, true, repeat);
    if (!repeat) return true;
    ++g_repeats;
    g_nowEnemy = 0;
    return false;
}

void HitLandEnd(Addr enemy, Addr hit) {
    g_nowEnemy = 0;
    g_strike = false;
    if (!g_log) return;
    __try {
        const Addr attacker = ToObject(Get<std::uint32_t>(hit + kHitAttacker));
        LogLine("enemy hit: %s by %s, attack %08X kind %u reaction %u, state %08X, meter %.1f of %.0f, motion %d", NameOf(enemy),
                attacker ? NameOf(attacker) : "nobody", g_now.attack, Get<std::uint8_t>(hit + kHitKind), Get<std::uint8_t>(hit + kHitReaction),
                (Get<std::uint32_t>(enemy + 0xD10) | Get<std::uint32_t>(enemy + 0xD14)) & ~Get<std::uint32_t>(enemy + 0xD18),
                static_cast<double>(Get<float>(enemy + kMeterOff)), static_cast<double>(Get<float>(enemy + kMeterFullOff)),
                Get<std::int32_t>(enemy + 0x180));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool HitLandIsStrike() { return g_strike; }

bool HitLandCurrent(Addr enemy, HitDetails& out) {
    if (g_nowEnemy == 0 || g_nowEnemy != enemy) return false;
    out = g_now;
    return true;
}

void HitLandClaim(Addr enemy, unsigned player, const HitDetails& d) {
    if (g_mode == 0 || d.attack == 0) return;
    land_rules::LandSlot s{enemy, 0, d.attack, d.variant, static_cast<std::uint8_t>(player), land_rules::SlotState::Free, {}};
    std::memcpy(s.dir, d.dir, sizeof(s.dir));
    for (float& v : s.dir)
        if (!(v >= -1.01f && v <= 1.01f)) return;  // no direction at all: not from a game
    std::uint64_t since = 0;
    if (!g_ledger.Claim(s, NowMs(), since)) return;
    ++g_early;
    if (g_log)
        LogLine("friend hits: player %u's claim %08X on %s came %llu ms after its swing touched here", player + 1, d.attack, NameOf(enemy),
                static_cast<unsigned long long>(since));
}

void HitLandEnemyUpdated(Addr enemy) {
    if (g_mode == 0) return;
    while (const land_rules::LandSlot* due = g_ledger.Due(enemy, NowMs(), kSwingWaitMs)) {
        const land_rules::LandSlot s = *due;
        const Addr copy = land_rules::CountsWithoutDamage(s.attack) ? Get<Addr>(GameBase() + offsets::kListHead)
                          : PartyPlayersEnabled()                   ? PartyPlayerForPeer(s.player)
                                                                    : ProxyCloneActor();
        // The damage of a held copy's hit counts in this game (see HitLandBegin), and the claim has brought it already.
        const bool ok = copy && g_mode == 1 && !GrabShareActorHeld(copy) && MakeHitGuarded(enemy, copy, s);
        if (ok) g_ledger.Made(due, NowMs());
        else g_ledger.NotMade(due);
        ++(ok ? g_made : g_refused);
        if (g_log || g_lines++ < 20)
            LogLine("friend hits: player %d's swing %08X missed %s here: %s (%u made, %u not)", s.player + 1, s.attack, NameOf(enemy),
                    ok ? "made to land" : g_mode == 1 ? "could not be made to land" : "only counted", g_made, g_refused);
    }
}

bool HitLandMakes(Addr attack) { return attack != 0 && attack == g_openAttack; }

Addr HitLandAttackRow(std::uint32_t attack, std::uint8_t variant) { return attack ? RowOf(attack, variant) : 0; }

void HitLandStats() {
    static unsigned told = 0;
    const unsigned all = g_swings + g_made + g_refused;
    if (all == told) return;
    told = all;
    LogLine("friend hits: %u swings of friends touched an enemy here (%u before their claim), %u missed and were made to land, %u could "
            "not, %u touched afterwards and were left out", g_swings, g_early, g_made, g_refused, g_repeats);
}

}  // namespace kh2coop
