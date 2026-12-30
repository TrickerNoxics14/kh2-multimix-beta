// Enemies scale with the party size: with three to five Soras the bosses go down too fast otherwise.
//
// ENEMY_SCALE in the host's kh2coop_player.ini is the extra HP every enemy (team 2) gets for each player in the party
// beyond the first, in percent: 0 = off (the game's own HP), 50 = 150% with two players, 200% with three, up to 300%
// with five; any value up to 200 (1 counts as 50). Only players whose game is connected and past its title count,
// so a party of four with one friend away is scaled for three.
//
// Every game scales its own enemies the same way, because the friends take the host's HP values for the enemies
// every frame (world_sync.cpp) but keep their own maximum: both must grow by the same factor, or a friend's HP bar
// would read wrong. The host decides the percent and sends it ("KH2s", once a second); a friend scales nothing until
// it has heard it. An enemy is scaled once, the first time its update is seen: its HP and maximum HP both become
// percent / 100 of the game's own. When the percent changes (a player joins or leaves) every enemy already scaled is
// moved to the new percent, its HP kept in proportion. Boss part pools (entries 1-5 of a sheet) are left alone.
//
// The extra percent is the party's Enemy HP rule (party_rules.cpp; the host's pause Config), read every frame: a
// change applies at once, and enemies already scaled move to the new percent with their HP in proportion, as when a
// player joins or leaves. A friend scales its copies by the host's one percent and takes the host's HP values, so
// keeping old enemies at the old percent would put the friends' HP bars out of step.
// No enemy is scaled past 3400 HP, the most the game's enemy HP gauge holds (kGaugeMaxHp below: a bigger maximum
// overflows the gauge and crashes the game). The gauge keeps the maximum it was built with, so after a rescale the
// gauge of a scaled enemy is built again (KeepGaugeInStep).
//
// Damage mode (the default; KH2COOP_ENEMY_SCALE_MODE=hp selects the HP mode above). The HP mode cannot reach the
// enemies that matter most: the 3400 cap leaves a 3400 HP boss (the level 99 ones) exactly as it is and bigger bosses
// short of the factor, boss part pools (sheet entries 1-5) are left alone, and the game's percent-of-maximum attacks
// (attack row +4 == 5) grow with the maximum, so HP scaling cancels them. So no HP is written: every hit's damage on
// an enemy (team 2) is divided by the percent where the game computes it, exe+0x3C12F0(victim sheet, attacker, attack
// row, stat channel) -> damage, which both hit builders store at hit +0x28 (exe+0x3CE8A2, exe+0x3CEFBB). The enemy's
// HP, its maximum and its gauge stay the game's, and a hit never does less than 1 (a remainder is carried per enemy,
// so small hits are not rounded up for free). Each game scales the hits it computes: the host its own, a friend its
// own (with the percent it heard from the host), which its claims then carry; the host never computes a friend's hits
// (the copy's hits are dropped, world_sync.cpp). Scripted HP changes (instant kills, phase breaks, the game's damage
// over time) don't pass through it and stay the game's.
// Alone (co-op off, or nobody else connected) the rule counts once, as for one player past the first, so Enemy HP works
// when playing by yourself. The default, Up 50, is for parties: alone only a choice of the player's own counts.

#include "enemy_scale.hpp"

#include <windows.h>

#include <cstdint>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "party_link.hpp"
#include "party_presence_rules.hpp"
#include "party_rules.hpp"
#include "puppet.hpp"
#include "offsets.hpp"
#include "status_rules.hpp"

namespace kh2coop {

namespace {

using u16 = std::uint16_t;
using u32 = std::uint32_t;
using addr_t = std::uintptr_t;

constexpr u32 kTag = 0x7332484B;  // "KH2s"
constexpr u16 kWireVersion = 1;

#pragma pack(push, 1)
struct ScalePacket {
    u32 tag;
    u16 version;
    u32 build;
    u32 seq;
    u16 percent;
    u16 players;
};
#pragma pack(pop)
static_assert(sizeof(ScalePacket) == 18, "KH2s packet must stay 18 bytes");

constexpr addr_t kOffStatSheet = 0x5C0;   // actor -> its stat channels: HP, then maximum HP
constexpr addr_t kNow = static_cast<addr_t>(::kh2coop::offsets::kNow);  // u16: world and room
constexpr int kMaxPerPlayer = 200;  // ENEMY_SCALE's top value
constexpr int kTracked = 160;
constexpr u32 kHeardTimeoutMs = 5000;    // a friend keeps the host's last percent this long without news
constexpr u32 kPlayerFreshMs = 3000;     // a player counts while their game was heard this recently
constexpr int kSendEveryFrames = 60;
constexpr int kWalkEveryFrames = 15;
constexpr addr_t kListHead = static_cast<addr_t>(::kh2coop::offsets::kListHead);  // u64: the first actor of the game's actor list
constexpr addr_t kOffNextActor = 0xA90;       // u32 handle of the next actor
constexpr addr_t kOffTeam = static_cast<addr_t>(::kh2coop::actor_field::kTeam);            // u32: 2 = enemies
constexpr addr_t kFnHandleToActor = 0x4AD270; // actor (int handle)
constexpr int kWalkLimit = 400;
using HandleToActorFn = addr_t(__fastcall*)(int);

struct Scaled {
    addr_t actor;
    addr_t sheet;
    int ownMax;   // the game's own maximum HP
    int applied;  // the percent it has now
};

bool g_ready = false;       // EnemyScaleInit has run
bool g_wanted = false;      // the host: ENEMY_SCALE asks for scaling
int g_perPlayer = 0;        // the host: extra percent per extra player
bool g_isHost = false;
int g_percent = 100;        // the host's percent (a friend: the one it heard)
int g_want = 100;           // what enemies should have now (FrameBody: the host's, alone our rule once, or 100)
int g_players = 1;
u32 g_heardMs = 0;          // a friend: when the host's percent came
u32 g_sendSeq = 0;
u32 g_lastSeq = 0;
unsigned g_frame = 0;
u16 g_room = 0xFFFF;
Scaled g_list[kTracked];
int g_count = 0;
u32 g_scaledTotal = 0, g_rescaled = 0, g_full = 0;

template <typename T>
T Peek(addr_t a) {
    return *reinterpret_cast<const volatile T*>(a);
}

bool SheetReadable(addr_t sheet) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!sheet || !VirtualQuery(reinterpret_cast<const void*>(sheet), &mbi, sizeof(mbi))) return false;
    return mbi.State == MEM_COMMIT && (mbi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) &&
           sheet + 8 <= reinterpret_cast<addr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

// Players in the game and in touch with ours right now (we count ourselves).
int ConnectedPlayers() {
    const unsigned total = NetLinkPlayerCount();
    const unsigned me = NetLinkPlayerId();
    int n = 1;
    for (unsigned id = 0; id < total && id < kPartyPlayerCount; ++id) {
        if (id == me) continue;
        PeerPose pose{};
        if (NetLinkPlayerRecent(id, pose, kPlayerFreshMs) && presence::InGame(pose.world)) ++n;  // long enough that a busy game does not flip the Enemy HP
    }
    return n;
}

// Alone counts as one player past the first: the rule applies once, if the player chose it.
int PercentFor(int players) {
    if (players < 2 && !PartyRuleChosen(PartyRule::EnemyScale)) return 100;
    if (players < 2) players = 2;
    return 100 + g_perPlayer * (players - 1);
}

// ---- Damage mode ----------------------------------------------------------------------------------------------------
constexpr addr_t kFnHitDamage = 0x3C12F0;  // (victim sheet, attacker record, attack row, stat channel) -> damage
constexpr std::uint8_t kHitDamageSig[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x89, 0x6C,
                                          0x24, 0x50, 0x33, 0xDB, 0x48, 0x89, 0x74, 0x24, 0x58};
constexpr addr_t kOffSheetOwner = 0x268;   // sheet: its actor's handle (exe+0x3C1488 reads it for the victim)
using HitDamageFn = int(__fastcall*)(addr_t, addr_t, addr_t, int);
HitDamageFn g_realHitDamage = nullptr;
bool g_damageMode = true;  // KH2COOP_ENEMY_SCALE_MODE=hp: the HP mode instead
bool g_damageHooked = false;
u32 g_scaledHits = 0;

// The part of a hit that a division left over, in 1/percent units, per enemy: the next hit on it gets it back. A hit
// forced up to 1 owes the difference (never more than one hit's worth), so 1-damage hits stay 1.
struct Carry {
    addr_t actor;
    int owed;
};
constexpr int kCarrySlots = 32;
Carry g_carry[kCarrySlots];
int g_carryNext = 0;

Carry& CarryFor(addr_t actor) {
    for (Carry& c : g_carry)
        if (c.actor == actor) return c;
    Carry& c = g_carry[g_carryNext];
    g_carryNext = (g_carryNext + 1) % kCarrySlots;
    c = Carry{actor, 0};
    return c;
}

int Wanted();

// The damage the game computed for a hit on `sheet`, scaled for an enemy; any other victim's is the game's.
int ScaleHit(addr_t sheet, int raw, int percent) {
    __try {
        const auto toActor = reinterpret_cast<HandleToActorFn>(GameBase() + kFnHandleToActor);
        const addr_t victim = toActor(Peek<std::int32_t>(sheet + kOffSheetOwner));
        if (!victim || Peek<std::uint32_t>(victim + kOffTeam) != 2) return raw;
        Carry& c = CarryFor(victim);
        const long long total = static_cast<long long>(raw) * 100 + c.owed;
        long long scaled = total / percent;
        if (scaled < 1) scaled = 1;
        long long owed = total - scaled * percent;
        if (owed < -percent) owed = -percent;
        c.owed = static_cast<int>(owed);
        if (g_scaledHits++ < 8)
            LogLine("enemy scale: a hit on enemy exe+0x%llX does %lld of the game's %d (enemies count as %d%% HP)",
                static_cast<unsigned long long>(victim - GameBase()), scaled, raw, percent);
        return static_cast<int>(scaled);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return raw;
    }
}

// ---- A hit on a friend -----------------------------------------------------------------------------------------------
// A player's copy has the host's own stat sheet (the same +0x5C0), so the game worked out a friend's damage from the host's
// armor, defense and HP. A friend's own numbers count. Every friend sends them
// (status_rules.hpp GuardStats); a hit on its copy goes through the game's routine again with a copy of the sheet that holds
// them. The hit builder exe+0x3CE740 takes a record from its pool and fills in who is hit before it asks for the damage.
constexpr addr_t kHitPool = 0x2A24530, kHitPoolFree = 0x2A24A30, kHitPoolCount = 0x2A24A80;
constexpr int kHitPoolSize = 20;            // (0x2A24A30 - 0x2A24530) / 0x40
constexpr addr_t kFnActorToHandle = 0x4AD240;
constexpr addr_t kOffForm = 0xDE0;          // i32: 6 = Anti Form, which takes more damage
constexpr int kAntiForm = 6;
constexpr addr_t kOurSheet = 0x2A23598;     // our Sora's stat sheet (avatar_link.cpp kSoraStats)
bool g_friendGuard = true;                  // KH2COOP_FRIEND_ARMOR=0: the host's numbers, as before (both ways)
u32 g_friendHits = 0;

addr_t VictimOfNewHit(addr_t attacker, addr_t attack) {
    const auto toActor = reinterpret_cast<HandleToActorFn>(GameBase() + kFnHandleToActor);
    const int left = Peek<int>(GameBase() + kHitPoolCount);
    if (left < 0 || left >= kHitPoolSize) return 0;
    const int index = Peek<int>(GameBase() + kHitPoolFree + 4 * static_cast<addr_t>(left));
    if (index < 0 || index >= kHitPoolSize) return 0;
    const addr_t hit = GameBase() + kHitPool + 0x40 * static_cast<addr_t>(index);
    if (toActor(Peek<int>(hit + 0x1C)) != attacker || toActor(Peek<int>(hit + 0x20)) != attack) return 0;
    return toActor(Peek<int>(hit + 0x14));
}

// The damage of a hit on a friend's copy with that friend's own numbers; `raw` for any other hit.
int FriendDamage(addr_t sheet, addr_t attacker, addr_t attack, int channel, int raw) {
    __try {
        const addr_t victim = VictimOfNewHit(attacker, attack);
        const int peer = victim ? PlayerIdOfCopy(victim) : -1;
        const status::PeerStatus* own = peer >= 0 ? NetLinkPeerStatus(peer) : nullptr;
        if (!own || !status::GuardUsable(own->guard)) return raw;
        alignas(16) unsigned char theirs[status::kGuardSheetBytes];
        std::memcpy(theirs, reinterpret_cast<const void*>(sheet), sizeof(theirs));
        status::WriteGuard(theirs, own->guard, own->defense);
        // Whose hit it is, for the two rules about the character itself (the difficulty, Anti Form): the copy, in the friend's form.
        const std::int32_t handle = reinterpret_cast<std::int32_t(__fastcall*)(addr_t)>(GameBase() + kFnActorToHandle)(victim);
        std::memcpy(theirs + kOffSheetOwner, &handle, 4);
        auto& form = *reinterpret_cast<std::int32_t*>(victim + kOffForm);
        const std::int32_t formHere = form;
        int damage = raw;
        __try {
            form = own->antiForm ? kAntiForm : 0;
            damage = g_realHitDamage(reinterpret_cast<addr_t>(theirs), attacker, attack, channel);
        } __finally {
            form = formHere;
        }
        if (g_friendHits++ < 40)
            LogLine("friend armor: a hit on player %d does %d with their own defense %d and resistances (%d with ours, defense %d)", peer + 1,
                damage, own->defense, raw, Peek<std::int16_t>(sheet + status::kSheetDefenseOff));
        return damage;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return raw;
    }
}

// The other way round: a blow of a friend's copy that counts in our game (a script holds the copy: a reaction command's
// blows). The routine takes strength and magic from the sheet of the attacker's owner (attacker+0x10), which for a copy is
// ours: a strong friend's command did a weak host's damage. The copy gets a sheet with the friend's numbers for the call.
u32 g_friendBlows = 0;

int FriendBlow(addr_t sheet, addr_t attacker, addr_t attack, int channel, int raw) {
    __try {
        const auto toActor = reinterpret_cast<HandleToActorFn>(GameBase() + kFnHandleToActor);
        const addr_t owner = attacker ? toActor(Peek<std::int32_t>(attacker + 0x10)) : 0;
        const int peer = owner ? PlayerIdOfCopy(owner) : -1;
        const status::PeerStatus* own = peer >= 0 ? NetLinkPeerStatus(peer) : nullptr;
        const addr_t shared = own ? Peek<addr_t>(owner + kOffStatSheet) : 0;
        if (shared != GameBase() + kOurSheet) return raw;
        alignas(16) unsigned char theirs[status::kGuardSheetBytes + 8];  // one sheet, as the game's pool holds them (0x278)
        std::memcpy(theirs, reinterpret_cast<const void*>(shared), sizeof(theirs));
        if (!status::WriteBlow(theirs, own->strength, own->magic)) return raw;
        auto& slot = *reinterpret_cast<addr_t*>(owner + kOffStatSheet);
        int damage = raw;
        __try {
            slot = reinterpret_cast<addr_t>(theirs);
            damage = g_realHitDamage(sheet, attacker, attack, channel);
        } __finally {
            slot = shared;
        }
        if (damage != raw && g_friendBlows++ < 40)
            LogLine("friend strength: a blow of player %d does %d with their own strength %d and magic %d (%d with ours, %d and %d)",
                peer + 1, damage, own->strength, own->magic, raw, Peek<std::int16_t>(shared + status::kSheetStrengthOff),
                Peek<std::int16_t>(shared + status::kSheetMagicOff));
        return damage;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return raw;
    }
}

int __fastcall HookHitDamage(addr_t sheet, addr_t attacker, addr_t attack, int channel) {
    int raw = g_realHitDamage(sheet, attacker, attack, channel);
    // Row type 5 and 6 are the game's healing: not a hit.
    if (g_friendGuard && g_isHost && channel == 0 && sheet == GameBase() + kOurSheet && Peek<std::uint8_t>(attack + 4) - 5u >= 2u)
        raw = FriendDamage(sheet, attacker, attack, channel, raw);
    else if (g_friendGuard && g_isHost && raw >= 0 && Peek<std::uint8_t>(attack + 4) - 5u >= 2u)
        raw = FriendBlow(sheet, attacker, attack, channel, raw);
    if (!g_damageMode || raw <= 0) return raw;
    const int percent = Wanted();
    return percent > 100 ? ScaleHit(sheet, raw, percent) : raw;
}

// The party's Enemy HP rule now: 1 counts as 50 (the first version's on/off value), 0..200.
int RuleNow() {
    int v = PartyRuleValue(PartyRule::EnemyScale);
    if (v == 1) v = 50;
    if (v < 0) v = 0;
    if (v > kMaxPerPlayer) v = kMaxPerPlayer;
    return v;
}

// The game's enemy HP gauge (its object at *(exe+0xABD260); exe+0x183520 builds it, exe+0x183220 sets its HP) has a
// main bar and 16 segments of 200 HP (exe+0x182D90: cmp ebx, 0x10): 3400 HP at most. Its build and set loops light
// (HP - 1) / 200 segments with no bound, so a bigger maximum writes past the 16 into the memory after the gauge (crash
// exe+0x192085: B_EX130_LV99 has 3400 HP, at 200% 6800 = 33 segments). No enemy is scaled past it; one the
// game itself gives more keeps its own maximum.
constexpr long long kGaugeMaxHp = 3400;

// An enemy's maximum at `percent` of the game's own, capped by the gauge (never below the game's own).
long long ScaledMax(int ownMax, int percent) {
    const long long scaled = static_cast<long long>(ownMax) * percent / 100;
    const long long cap = ownMax > kGaugeMaxHp ? ownMax : kGaugeMaxHp;
    return scaled > cap ? cap : scaled;
}

// Moves one enemy to `percent`: HP in proportion, maximum from the game's own.
void Apply(Scaled& s, int percent) {
    std::int32_t* hp = reinterpret_cast<std::int32_t*>(s.sheet);
    const long long newMax = ScaledMax(s.ownMax, percent);
    const long long oldMax = ScaledMax(s.ownMax, s.applied > 0 ? s.applied : 100);
    if (newMax < static_cast<long long>(s.ownMax) * percent / 100) {
        static int capped = 0;
        if (capped++ < 6)
            LogLine("enemy scale: enemy exe+0x%llX capped at %lld HP (%d%% would be %lld; the game's HP gauge holds %lld)",
                static_cast<unsigned long long>(s.actor - GameBase()), newMax, percent,
                static_cast<long long>(s.ownMax) * percent / 100, kGaugeMaxHp);
    }
    long long newHp = oldMax > 0 ? static_cast<long long>(hp[0]) * newMax / oldMax : newMax;
    if (newHp > newMax) newHp = newMax;
    if (hp[0] > 0 && newHp < 1) newHp = 1;  // a living enemy stays alive through a rescale
    hp[1] = static_cast<std::int32_t>(newMax);
    hp[0] = static_cast<std::int32_t>(newHp);
    s.applied = percent;
}

// The enemy HP gauge copies its target's HP and maximum once, when the target is set: exe+0x3DD440 builds it from the
// target's stat sheet (freeing the old one first; the game runs it whenever the target changes), and the HP updates
// after it (exe+0x183220 / exe+0x1832A0, through exe+0x3DCBB0 / exe+0x3DCC10) are clamped to that maximum. A rescale
// changes the maximum under it, so a gauge that shows one of our scaled enemies with another maximum than the enemy's
// own now is built again the game's way. Otherwise, after Enemy HP is lowered (or a player leaves) a boss at full HP
// shows a part-empty bar, and after it is raised the bar stays full until the HP falls below the old maximum.
constexpr addr_t kBarTarget = static_cast<addr_t>(::kh2coop::offsets::kBarTarget);  // pointer to the gauge's target record
constexpr addr_t kOffBarHandle = 0x4;          // record: the target actor's handle
constexpr addr_t kOffBarGauge = 0x28;          // record: the gauge object (zero when none is up)
constexpr addr_t kOffBarChannel = 0x30;        // record: the stat channel shown (0 = HP; 1-5 a boss part's pool)
constexpr addr_t kOffGaugeMax = 0x4B0C;        // gauge: the maximum it was built with
constexpr addr_t kFnBuildBar = 0x3DD440;       // (record): frees the gauge and builds it again from the target's sheet
constexpr std::uint8_t kBuildBarSig[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9,
                                         0x48, 0x8B, 0x49, 0x28, 0x48, 0x85, 0xC9, 0x74, 0x0D};
// The build frees the gauge first and builds the new one only for a target without this flag (exe+0x3DD440: actor
// +0x120 bit 14): a gauge the game built before the flag was set would be gone until the next target, so such a
// target is left alone, as is one at 0 HP.
constexpr addr_t kOffActorFlags120 = 0x120;
constexpr std::uint32_t kNoGaugeBit = 1u << 14;
constexpr unsigned kRebuildGapFrames = 30;  // at most one build per enemy in this many frames (a maximum the game resets)
using BuildBarFn = void(__fastcall*)(addr_t);
int g_barSig = -1;  // -1 = the build's first bytes not checked yet, 0 = they differ or the build faulted (no rebuilds)
u32 g_barRebuilds = 0;
addr_t g_barLastActor = 0;
unsigned g_barLastFrame = 0;

void KeepGaugeInStep() {
    if (g_count == 0 || g_barSig == 0) return;
    const addr_t exe = GameBase();
    if (g_barSig < 0) {
        g_barSig = kh2coop::ExeCodeIs(kFnBuildBar, kBuildBarSig, sizeof(kBuildBarSig));
        if (!g_barSig) {
            LogLine("enemy scale: the enemy HP gauge's build differs on this game: a rescaled enemy's gauge keeps its old "
                    "maximum");
            return;
        }
    }
    const addr_t record = Peek<addr_t>(exe + kBarTarget);
    if (!record) return;
    const addr_t gauge = Peek<addr_t>(record + kOffBarGauge);
    if (!gauge || Peek<std::int32_t>(record + kOffBarChannel) != 0) return;
    const auto toActor = reinterpret_cast<HandleToActorFn>(exe + kFnHandleToActor);
    const addr_t target = toActor(Peek<std::int32_t>(record + kOffBarHandle));
    if (!target) return;
    for (int i = 0; i < g_count; ++i) {
        const Scaled& s = g_list[i];
        if (s.actor != target) continue;
        const std::int32_t ownNow = Peek<std::int32_t>(s.sheet + 4);
        const std::int32_t shown = Peek<std::int32_t>(gauge + kOffGaugeMax);
        if (ownNow <= 0 || shown == ownNow) return;
        if (Peek<std::int32_t>(s.sheet) <= 0 || (Peek<std::uint32_t>(target + kOffActorFlags120) & kNoGaugeBit)) return;
        if (target == g_barLastActor && g_frame - g_barLastFrame < kRebuildGapFrames) return;
        g_barLastActor = target;
        g_barLastFrame = g_frame;
        __try {
            reinterpret_cast<BuildBarFn>(exe + kFnBuildBar)(record);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            g_barSig = 0;
            LogLine("enemy scale: building the enemy HP gauge again faulted: no more rebuilds this run");
            return;
        }
        const addr_t rebuilt = Peek<addr_t>(record + kOffBarGauge);
        if (g_barRebuilds++ < 6)
            LogLine("enemy scale: the enemy HP gauge showed maximum %d for enemy exe+0x%llX, whose maximum is %d now: built "
                    "again (now %d)", shown, static_cast<unsigned long long>(s.actor - exe), ownNow,
                    rebuilt ? Peek<std::int32_t>(rebuilt + kOffGaugeMax) : 0);
        return;
    }
}

int Wanted();
void TakeEnemy(addr_t actor, int want);

// A friend's copies of the host's enemies don't run the game's own update (the host's brain drives them), so the
// update hook never sees them there: every few frames the game's actor list is walked for enemies too.
void WalkEnemies(int want) {
    const auto next = reinterpret_cast<HandleToActorFn>(GameBase() + kFnHandleToActor);
    addr_t node = Peek<addr_t>(GameBase() + kListHead);
    for (int steps = 0; node && steps < kWalkLimit; ++steps) {
        if (Peek<std::uint32_t>(node + kOffTeam) == 2) TakeEnemy(node, want);
        node = next(static_cast<int>(Peek<std::uint32_t>(node + kOffNextActor)));
    }
}

void ForgetRoom() {
    g_count = 0;
    for (Carry& c : g_carry) c = Carry{0, 0};  // another room's actors may come at the same addresses
}

void SendPercent() {
    ScalePacket p{};
    p.tag = kTag;
    p.version = kWireVersion;
    p.build = NetLinkBuild();
    p.seq = ++g_sendSeq;
    p.percent = static_cast<u16>(g_percent);
    p.players = static_cast<u16>(g_players);
    NetLinkSendRaw(&p, static_cast<int>(sizeof(p)));
}

// `alone`: co-op is off (playing by yourself): our own rule, counted once, and nothing is sent.
void FrameBody(bool alone) {
    ++g_frame;
    const u16 room = Peek<u16>(GameBase() + kNow);
    if (room != g_room) {
        g_room = room;
        ForgetRoom();
    }
    int want = 100;
    const int rule = RuleNow();
    if (rule != g_perPlayer) {
        g_perPlayer = rule;
        g_wanted = rule > 0;
        LogLine("enemy scale: now +%d%% per player (the party's Enemy HP rule; enemies already here move with it)", rule);
    }
    if (g_isHost || alone) {
        g_players = alone ? 1 : ConnectedPlayers();
        want = g_wanted ? PercentFor(g_players) : 100;
        if (g_frame % kSendEveryFrames == 0 || want != g_percent) {
            if (want != g_percent)
                LogLine("enemy scale: enemies %s %d%% HP (%d player%s%s%s)", g_damageMode ? "take hits as with" : "get",
                        want, g_players, g_players == 1 ? "" : "s", g_players == 1 && want != 100 ? ", alone: the rule once" : "",
                        g_wanted ? "" : ", ENEMY_SCALE off");
            g_percent = want;
            if (!alone) SendPercent();
        }
    } else {
        // The host's percent while it is heard; nothing heard yet: the game's own. A host heard before that went silent
        // (its game closed, the link lost) leaves us alone: our rule once.
        const bool fresh = g_heardMs && NetLinkNowMs() - g_heardMs <= kHeardTimeoutMs;
        want = fresh ? g_percent : (g_heardMs && g_wanted) ? PercentFor(1) : 100;
        if (!fresh && g_heardMs && want != g_want)
            LogLine("enemy scale: the host's percent isn't heard any more: enemies %s %d%% HP (alone: the rule once)",
                g_damageMode ? "take hits as with" : "get", want);
    }
    if (want != g_want) g_scaledHits = 0;  // the first hits at each new percent are logged
    g_want = want;
    if (g_damageMode) return;  // no HP is written: the hits are scaled where the game computes them (HookHitDamage)
    if (want != 100 && g_frame % kWalkEveryFrames == 0) WalkEnemies(want);
    // enemies already scaled follow a changed percent; gone ones are dropped
    for (int i = 0; i < g_count;) {
        Scaled& s = g_list[i];
        const bool same = Peek<addr_t>(s.actor + kOffStatSheet) == s.sheet && SheetReadable(s.sheet);
        if (!same) {
            static int dropped = 0;
            if (dropped++ < 6)
                LogLine("enemy scale: enemy exe+0x%llX dropped (its stat sheet changed or went)",
                        static_cast<unsigned long long>(s.actor - GameBase()));
            g_list[i] = g_list[--g_count];
            continue;
        }
        // The game (or a friend's replay of the host's enemy scripts, which arrives a little later) can set the
        // maximum again: that's its own value now, scaled again from there.
        const std::int32_t* hp = reinterpret_cast<const std::int32_t*>(s.sheet);
        const long long expected = ScaledMax(s.ownMax, s.applied);  // capped as Apply caps it
        if (hp[1] > 0 && hp[1] != expected) {
            static int resets = 0;
            if (resets++ < 6)
                LogLine("enemy scale: enemy exe+0x%llX maximum HP set to %d by the game: scaled again",
                        static_cast<unsigned long long>(s.actor - GameBase()), hp[1]);
            s.ownMax = hp[1];
            s.applied = 100;
        }
        if (s.applied != want) {
            Apply(s, want);
            ++g_rescaled;
        }
        ++i;
    }
    KeepGaugeInStep();
    if (g_frame % 3600 == 0 && g_scaledTotal)
        LogLine("enemy scale: %u enemies scaled so far, %u moved to a new percent, list full %u times, gauge built again "
                "%u times", g_scaledTotal, g_rescaled, g_full, g_barRebuilds);
}

int Wanted() { return g_want; }  // FrameBody's choice of the frame (host, friend or alone)

}  // namespace

void EnemyScaleSetRole(bool host) {
    g_isHost = host;
    g_percent = 100;
    g_want = 100;
    g_players = 1;
    g_heardMs = 0;
    g_sendSeq = 0;
    g_lastSeq = 0;
    ForgetRoom();
}

void EnemyScaleInit(bool host) {
    g_ready = true;
    char mode[16] = {};
    g_damageMode = !(SettingText("KH2COOP_ENEMY_SCALE_MODE", mode, sizeof(mode)) && _stricmp(mode, "hp") == 0);
    g_friendGuard = SettingInt("KH2COOP_FRIEND_ARMOR", 1) != 0;
    if ((g_damageMode || g_friendGuard) && !g_damageHooked) {
        // Always on (not a co-op hook): Enemy HP works alone too. With the rule at Normal the hook hands every hit on.
        g_damageHooked = InstallHookAlways(kFnHitDamage, kHitDamageSig, sizeof(kHitDamageSig),
            reinterpret_cast<void*>(HookHitDamage), reinterpret_cast<void**>(&g_realHitDamage),
            "hit damage (Enemy HP: hits on enemies do less; a friend's own armor)");
        if (!g_damageHooked && g_damageMode) {
            g_damageMode = false;
            LogLine("enemy scale: the game's hit damage function differs on this game: enemies get more HP instead");
        }
    }
    g_perPlayer = RuleNow();  // ENEMY_SCALE at start; the party's rule from then on (FrameBody)
    g_wanted = g_perPlayer > 0;
    EnemyScaleSetRole(host);
    const char* how = g_damageMode ? "hits on enemies do less, as if they had" : "enemies get";
    if (!host)
        LogLine("enemy scale: on (friend: enemies follow the host's choice; %s more HP)", how);
    else if (g_wanted)
        LogLine("enemy scale: on (host: %s +%d%% HP per player beyond the first, alone once)", how, g_perPlayer);
    else
        LogLine("enemy scale: on (host: ENEMY_SCALE off, enemies keep the game's HP)");
}

void EnemyScaleSeen(std::uintptr_t actor) {
    if (!g_ready || g_damageMode) return;
    const int want = Wanted();
    if (want == 100) return;  // nothing to do; enemies first seen now are taken when scaling starts
    TakeEnemy(actor, want);
}

namespace {

// Starts scaling one enemy the first time it's seen (its HP and maximum to `want` percent of the game's own).
void TakeEnemy(addr_t actor, int want) {
    __try {
        const addr_t sheet = Peek<addr_t>(actor + kOffStatSheet);
        if (!SheetReadable(sheet)) return;
        for (int i = 0; i < g_count; ++i)
            if (g_list[i].actor == actor && g_list[i].sheet == sheet) return;
        const std::int32_t* hp = reinterpret_cast<const std::int32_t*>(sheet);
        if (hp[1] <= 0 || hp[0] <= 0) return;
        if (g_count >= kTracked) {
            ++g_full;
            return;
        }
        Scaled s{actor, sheet, hp[1], 100};
        Apply(s, want);
        g_list[g_count++] = s;
        ++g_scaledTotal;
        static int noted = 0;
        if (noted++ < 6)
            LogLine("enemy scale: enemy exe+0x%llX takes %d%%: HP %d of %d", static_cast<unsigned long long>(actor - GameBase()),
                    want, hp[0], hp[1]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

}  // namespace

namespace {
void GuardedFrame(bool alone) {
    static int faults = 0;
    __try {
        FrameBody(alone);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (faults++ < 10) LogLine("enemy scale: exception in frame update");
    }
}
}  // namespace

void EnemyScaleFrame() {
    if (g_ready) GuardedFrame(false);
}

void EnemyScaleAloneFrame() {
    if (g_ready) GuardedFrame(true);
}

void EnemyScaleOnPacket(const char* buf, int n) {
    if (!g_ready || g_isHost || n != static_cast<int>(sizeof(ScalePacket))) return;
    ScalePacket p;
    std::memcpy(&p, buf, sizeof(p));
    if (p.version != kWireVersion || p.build != NetLinkBuild()) return;
    if (NetLinkReceivePlayerId() != 0) return;  // the host's choice only
    const u32 now = NetLinkNowMs();
    if (g_heardMs == 0 || now - g_heardMs > kHeardTimeoutMs) g_lastSeq = 0;  // the host restarted or was away
    if (p.seq <= g_lastSeq) return;
    g_lastSeq = p.seq;
    if (p.percent < 100 || p.percent > 100 + kMaxPerPlayer * (kPartyPlayerCount - 1)) return;
    if (p.percent != g_percent || g_heardMs == 0)
        LogLine("enemy scale: the host's enemies have %u%% HP (%u players): ours follow", p.percent, p.players);
    g_percent = p.percent;
    g_players = p.players;
    g_heardMs = now ? now : 1;
}

}  // namespace kh2coop
