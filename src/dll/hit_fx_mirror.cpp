// The hit bursts of a player's own Limit, shown in the other games.
//
// Without this, other players' Limits show their motions but not their hit effects. The caster's game makes them,
// one or more for every hit, through exe+0x3F6410(group, mask, const float pos[4], a, b, c), which makes the effect of
// `group` whose flags hold `mask` (exe+0x2C6730) through exe+0x2C6B30 and puts it at pos; the other games make none,
// since they never file the copy's Limit attacks (the caster's game makes the damage: motion_mirror.cpp
// DetourMotionAttack). The groups are the Limit's own effects (PAX exe+0x19CCB40), the hit enemy's own (a Shadow's:
// exe+0x1932900) and one more; those files sit at the same place in every game's exe image.
//
// So the caster's game sends each burst made on its own Limit's effects (the PAX of the Limit file its Sora plays,
// motion_mirror.cpp) while that Limit's moves play (limit_sync.cpp: not the second its object outlives them): the
// group's PAX as an exe offset, the mask, the place and a, b, c. Only one Limit runs at a time in a party, so no other
// player's hit makes those. The flash of Sora himself and of his Keyblades is sent for every hit of his: his copy's hits in
// the other games make some of them and miss others, and in a Limit it has none. Each hit shows once: what the copy's own
// hit makes just before or after is the same one. The hit enemy's own flash is not sent (another player's copy hitting the same enemy makes
// one too: it would show twice), nor anything during a summon (the player's normal hits).
// Another game finds a group with that PAX (the effect group list exe+0xB63608) and makes the same burst at the same
// place. Nothing is hit, damaged or moved. KH2COOP_HIT_FX_MIRROR=0 turns it off.
//
// An enemy's attack that lands on somebody or strikes the ground makes its flash through the same helper, on the
// enemy's own effects, mostly in the host's game only, where enemies hit. The host sends those with the enemy's other
// visible calls (world_mirror.cpp), one frame later, once the game has turned the flash. A friend's own copy of the
// enemy may make the same flash itself, a little before or after: then only the first one is shown.
#include "hit_fx_mirror.hpp"

#include <windows.h>
#include <intrin.h>

#include <cstdint>
#include <cstring>

#include "ally_moves.hpp"
#include "avatar_link.hpp"
#include "common.hpp"
#include "effect_gate.hpp"
#include "file_heap.hpp"
#include "limit_sync.hpp"
#include "motion_mirror.hpp"
#include "packet_checks.hpp"
#include "offsets.hpp"
#include "party_link.hpp"
#include "summon_sync.hpp"
#include "world_mirror.hpp"
#include "world_sync.hpp"

namespace kh2coop {
namespace {

using Addr = std::uintptr_t;
constexpr Addr kHitFx = 0x3F6410;
constexpr std::uint8_t kHitFxBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83,
                                        0xEC, 0x30};
constexpr Addr kEffects = static_cast<Addr>(::kh2coop::offsets::kEffects);   // the effect group list: a group's +0 is its PAX, next = handle(+0x28)
constexpr Addr kResolveHandle = 0x4AD270;  // (handle) -> pointer
constexpr Addr kPartyAllies = static_cast<Addr>(::kh2coop::offsets::kFriend1Actor);
constexpr Addr kFlashOnBody = 0x3D1D8A;    // where the helper returns to for a flash on the one who was hit
constexpr Addr kFlashOnGround = 0x3D1A83;  // and for one on the ground or a wall
constexpr Addr kFewFlashes = 0x3D9BE0;     // (effect): the game keeps eight at a time and fades the oldest
constexpr Addr kActorWeapons = 0xD60;  // two weapon actors
constexpr Addr kActorEffects = 0x80, kEffectPart = 0x30, kPartTurn = 0x10;
constexpr Addr kNow = static_cast<Addr>(::kh2coop::offsets::kNow);       // u8 world, u8 room
constexpr std::uint32_t kTag = 0x7832484B;  // "KH2x"
constexpr std::uint16_t kVersion = 2;

#pragma pack(push, 1)
struct HitFxPacket {
    std::uint32_t tag;
    std::uint16_t ver;
    std::uint32_t build;
    std::uint32_t seq;
    std::uint16_t room;
    std::uint32_t paxOff;
    std::uint64_t mask;
    float pos[4];
    std::uint32_t a, b, c;
    std::uint8_t of;     // whose effects: a Limit's file (paxOff), or the sender's Sora or Keyblade
    std::uint16_t ally;  // not 0: the ally of that object id (the host's, or the partner in the sender's own Limit) instead of the sender's Sora
    float turn[2];
};
#pragma pack(pop)
static_assert(sizeof(HitFxPacket) == 67, "wire layout");

enum Of : std::uint8_t { kOfLimit = 0, kOfSora = 1, kOfWeapon0 = 2, kOfWeapon1 = 3, kOfCount = 4, kOfNobody = 0xFF };

using HitFxFn = Addr(__fastcall*)(Addr group, std::uint64_t mask, const float* pos, std::uint32_t a, std::uint32_t b,
                                  std::uint32_t c);
HitFxFn g_realHitFx = nullptr;
bool g_on = false;
bool g_replaying = false;  // a burst we make for another player: never sent back
std::uint32_t g_seq = 0;
std::uint32_t g_sent = 0, g_made = 0, g_noGroup = 0, g_otherRoom = 0, g_outside = 0;

template <class T>
T Get(Addr at) {
    return *reinterpret_cast<const volatile T*>(at);
}

std::uint16_t RoomNow() { return Get<std::uint16_t>(GameBase() + kNow); }

// The last flashes of enemies. Host: to be sent (effect not 0). Friend: made by our copy itself, or for the host's.
struct Flash {
    Addr enemy, effect;
    std::uint64_t mask, at;
    float place[3];
    bool hosts;
    bool onBody;   // ours only: a flash on the one who was hit
};
constexpr int kFlashes = 16;
Flash g_flash[kFlashes] = {};
int g_nextFlash = 0;
constexpr std::uint64_t kSameFlashMs = 300, kSameHitMs = 600;  // of an enemy; of a player's copy, whose game may be far away
constexpr std::uint64_t kAnyMask = ~0ull;                      // a player's flash is one of a few at random
// The mask of one blow can differ between two games in either half. Lower: 1 hit or 4 guarded, which each game judges for
// itself. Upper: the attack's flash; attacks 230 and 1490 have three, and each game picks one at random (exe+0x3D1D15).
constexpr std::uint64_t kLowerHalf = 0xFFFFFFFFull;
// Two attacks can look alike in one half, so the same blow also has to land at the same place.
constexpr float kSameBlow = 200.0f;

bool HalfTheSame(std::uint64_t a, std::uint64_t b) { return !((a ^ b) & kLowerHalf) || !((a ^ b) & ~kLowerHalf); }

bool Near(const float* a, const float* b) {
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return x * x + y * y + z * z < kSameBlow * kSameBlow;
}

bool g_tell = false;  // KH2COOP_HIT_FX_LOG=1: every enemy flash, for the bench

void TellFlash(const char* what, Addr enemy, std::uint64_t mask, const float* p) {
    if (g_tell)
        LogLine("hit fx: %s, enemy exe+0x%llX, mask 0x%llX at (%.0f, %.0f, %.0f)", what, static_cast<unsigned long long>(enemy - GameBase()),
            static_cast<unsigned long long>(mask), p[0], p[1], p[2]);
}

void NoteEnemyFlash(Addr enemy, std::uint64_t mask, const float* place, Addr effect, bool hosts, bool onBody = false) {
    g_flash[g_nextFlash] = {enemy, effect, mask, GetTickCount64(), {place[0], place[1], place[2]}, hosts, onBody};
    g_nextFlash = (g_nextFlash + 1) % kFlashes;
}

// Friend: was the same flash just made from the other side (hosts: by the host's word)? Each one answers for one only.
// onBody: the one asked about is ours and on a body. The very same mask goes first, then one at the same place that was only
// drawn differently.
bool TakeSameFlash(Addr enemy, std::uint64_t mask, bool hosts, std::uint64_t within = kSameFlashMs, const float* place = nullptr,
                   bool onBody = false) {
    const std::uint64_t now = GetTickCount64();
    Flash* drawn = nullptr;
    for (Flash& f : g_flash) {
        if (f.enemy != enemy || f.hosts != hosts || now - f.at >= within) continue;
        if (mask == kAnyMask || f.mask == mask) {
            f.enemy = 0;
            return true;
        }
        if (!drawn && place && (onBody || f.onBody) && Near(f.place, place) && HalfTheSame(f.mask, mask)) drawn = &f;
    }
    if (drawn) drawn->enemy = 0;
    return drawn != nullptr;
}

void SendEnemyFlashes() {
    for (int i = 0; i < kFlashes; ++i) {
        Flash& f = g_flash[(g_nextFlash + i) % kFlashes];
        if (!f.effect || !HostWorldNetIdOf(f.enemy, nullptr)) continue;
        const Addr part = Get<Addr>(f.effect + kEffectPart);
        const float turn[2] = {part ? Get<float>(part + kPartTurn) : 0.0f, part ? Get<float>(part + kPartTurn + 4) : 0.0f};
        f.effect = 0;
        EnemyReplayHitFlash(f.enemy, f.mask, f.place, turn);
        static int told = 0;
        if (told++ < 8) LogLine("hit fx mirror: an enemy's hit flash (mask 0x%llX) sent to the other games", static_cast<unsigned long long>(f.mask));
    }
}

// Which of a Sora's effect groups this is.
Addr GroupOf(Addr sora, std::uint8_t of) {
    if (!sora) return 0;
    const Addr body = of == kOfSora ? sora : Get<Addr>(sora + kActorWeapons + 8 * (of - kOfWeapon0));
    return body ? body + kActorEffects : 0;
}
std::uint8_t PartOf(Addr sora, Addr group) {
    for (std::uint8_t of = kOfSora; of < kOfCount; ++of)
        if (GroupOf(sora, of) == group) return of;
    return kOfNobody;
}
// The part of an ally that this group is: of one we drive (`driven`) or of one that we only show for the host.
std::uint8_t OurAlly(Addr group, bool driven, std::uint16_t* object) {
    for (int i = 0; i < kAllyPlaces; ++i) {
        const Addr ally = Get<Addr>(GameBase() + kPartyAllies + 8 * i);
        if (!ally || !AllyMovesIsAlly(ally)) continue;
        const std::uint8_t of = PartOf(ally, group);
        if (of == kOfNobody || HostWorldSkipAi(ally) == driven) continue;
        if (object) *object = static_cast<std::uint16_t>(AllyMovesObjectId(ally));
        return of;
    }
    return kOfNobody;
}
bool OnACopy(Addr group) {
    for (unsigned p = 0; p < kPartyPlayerCount; ++p)
        if (p != NetLinkPlayerId() && PartOf(SummonSyncCopyOfPlayer(p), group) != kOfNobody) return true;
    return OurAlly(group, false, nullptr) != kOfNobody;
}

// Our own bursts, sent one frame later: the game turns them after the call.
struct Own {
    HitFxPacket pkt;
    Addr effect;
};
constexpr int kOwnCap = 12;
Own g_own[kOwnCap] = {};
int g_owns = 0;

void SendOwn() {
    for (int k = 0; k < g_owns; ++k) {
        HitFxPacket& pkt = g_own[k].pkt;
        if (const Addr part = Get<Addr>(g_own[k].effect + kEffectPart)) {
            for (int t = 0; t < 2; ++t) pkt.turn[t] = Get<float>(part + kPartTurn + 4 * t);
        }
        NetLinkSendRaw(&pkt, static_cast<int>(sizeof(pkt)));
    }
    g_owns = 0;
}

// While our own Limit's moves play: the PAX of its effects (else 0).
Addr OwnLimitPax() { return LimitShareOwnLimitPlaying() ? MoveEchoOwnLimitPax() : 0; }

Addr __fastcall OnHitFx(Addr group, std::uint64_t mask, const float* pos, std::uint32_t a, std::uint32_t b,
                        std::uint32_t c) {
    const Addr from = reinterpret_cast<Addr>(_ReturnAddress()) - GameBase(), enemy = group - kActorEffects;
    const bool flash = g_on && !g_replaying && group && pos && (from == kFlashOnBody || from == kFlashOnGround);
    const bool bound = flash && HostWorldBoundTo(enemy, nullptr) != 0;
    const bool onBody = from == kFlashOnBody;
    if (bound && TakeSameFlash(enemy, mask, true, kSameFlashMs, pos, onBody)) {
        TellFlash("ours, shown by the host's word already", enemy, mask, pos);
        return 0;
    }
    if (bound) TellFlash(onBody ? "ours on a body" : "ours on the ground", enemy, mask, pos);
    const bool copys = flash && !bound && OnACopy(group);
    if (copys && TakeSameFlash(enemy, kAnyMask, true, kSameHitMs)) return 0;
    const Addr made = g_realHitFx(group, mask, pos, a, b, c);
    if (!g_on || g_replaying || !made || !group || !pos) return made;
    if (copys) {
        NoteEnemyFlash(enemy, mask, pos, 0, false);
        return made;
    }
    if (bound || (flash && HostWorldNetIdOf(enemy, nullptr) != 0)) NoteEnemyFlash(enemy, mask, pos, made, false, onBody);
    __try {
        const Addr exe = GameBase();
        const Addr limitPax = OwnLimitPax();
        const Addr pax = Get<Addr>(group);
        std::uint8_t of = limitPax && pax == limitPax ? kOfLimit : kOfNobody;
        if (of == kOfNobody && flash) of = PartOf(Get<Addr>(exe + static_cast<Addr>(::kh2coop::offsets::kListHead)), group);
        std::uint16_t ally = 0;
        if (of == kOfNobody && flash) of = OurAlly(group, true, &ally);  // a friend drives one only as the partner in his own Limit
        if (of == kOfNobody || g_owns >= kOwnCap) return made;
        // The Limit's PAX is a game file: in the exe image or in the moved file heap (up to exe+0x6C303C0), so use the
        // heap-aware rule, not an image cap (batch-4 fix round).
        std::uint32_t paxOff = 0;
        if (of == kOfLimit && !heap_grow::WireOffset32(pax, exe, heap_grow::kExeImageBytes, FileHeapStart(), FileHeapEnd(), paxOff)) {
            if (g_outside++ < 4 || (g_outside & 0xFF) == 0)
                LogLine("hit fx mirror: PAX %p outside game memory, burst not sent (%u)", reinterpret_cast<void*>(pax), g_outside);
            return made;
        }
        HitFxPacket pkt {};
        pkt.tag = kTag;
        pkt.ver = kVersion;
        pkt.build = NetLinkBuild();
        pkt.seq = ++g_seq;
        pkt.room = RoomNow();
        pkt.paxOff = paxOff;
        pkt.mask = mask;
        std::memcpy(pkt.pos, pos, sizeof(pkt.pos));
        pkt.a = a;
        pkt.b = b;
        pkt.c = c;
        pkt.of = of;
        pkt.ally = ally;
        g_own[g_owns++] = {pkt, made};
        if (g_sent++ < 8)
            LogLine("hit fx mirror: our %s hit burst (PAX exe+0x%X, mask 0x%llX) sent to the other games (%u)",
                of == kOfLimit ? "Limit's" : of == kOfSora ? "Sora's" : "Keyblade's", pkt.paxOff, static_cast<unsigned long long>(mask), g_sent);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return made;
}

// A burst whose group isn't here yet: the copy's Limit effects are made when its replayed motion starts, a moment after
// the caster's first hit can arrive. Kept 400 ms and tried again every frame.
struct Pending {
    HitFxPacket pkt;
    std::uint64_t until;
    unsigned player;
    bool used;
};
constexpr int kPendingCap = 16;
constexpr std::uint64_t kPendingMs = 400;
Pending g_pending[kPendingCap] = {};
std::uint32_t g_late = 0;

// A group in the effect group list whose PAX is `pax` (0: none).
Addr GroupWithPax(Addr pax) {
    const auto resolve = reinterpret_cast<Addr(__fastcall*)(std::uint32_t)>(GameBase() + kResolveHandle);
    Addr group = Get<Addr>(GameBase() + kEffects);
    for (int i = 0; group && i < 4096; ++i) {
        if (Get<Addr>(group) == pax) return group;
        const std::uint32_t next = Get<std::uint32_t>(group + 0x28);
        group = next ? resolve(next) : 0;
    }
    return 0;
}

// Counts the "a burst waits" log lines; never reset, so at most 4 appear per session (same cap as the live-menu branch).
std::uint32_t g_modeHeld = 0;

// Makes the burst here; false when no group of ours has its PAX (yet). Room checked by the caller.
bool MakeHere(const HitFxPacket& pkt, unsigned player) {
    // Effects start only while the effect mode exe+0xB63628 is the field's 1 (behind a menu, mode 3, a field-owned effect
    // reads its owner as a menu model and faults at exe+0x1A7B05; the group's effect path 0x2C6B30 is the same one). Until
    // it is 1 again the burst waits in the pending list (400 ms), then is dropped: a missed flash, never a fault.
    if (!FieldEffectCreateAllowed(ReadEffectMode(GameBase()))) {
        if (g_modeHeld++ < 4)
            LogLine("hit fx mirror: a burst waits: our effects are not in the field's mode (%u)", g_modeHeld);
        return false;
    }
    const Addr group = pkt.of == kOfLimit ? GroupWithPax(GameBase() + pkt.paxOff) : GroupOf(pkt.ally ? AllyMovesShown(pkt.ally) : SummonSyncCopyOfPlayer(player), pkt.of);
    if (!group) return false;
    if (pkt.of != kOfLimit && TakeSameFlash(group - kActorEffects, kAnyMask, false, kSameHitMs)) return true;
    g_replaying = true;
    const Addr made = g_realHitFx(group, pkt.mask, pkt.pos, pkt.a, pkt.b, pkt.c);
    g_replaying = false;
    if (made) {
        if (const Addr part = Get<Addr>(made + kEffectPart)) {
            for (int k = 0; k < 2; ++k) *reinterpret_cast<float*>(part + kPartTurn + 4 * k) = pkt.turn[k];
        }
        if (pkt.of != kOfLimit) {
            reinterpret_cast<void(__fastcall*)(Addr)>(GameBase() + kFewFlashes)(made);
            NoteEnemyFlash(group - kActorEffects, pkt.mask, pkt.pos, 0, true);
        }
    }
    if (made && g_made++ < 8)
        LogLine("hit fx mirror: another player's hit burst made here (PAX exe+0x%X, mask 0x%llX) (%u)", pkt.paxOff,
            static_cast<unsigned long long>(pkt.mask), g_made);
    return true;
}

}  // namespace

void HitFxMirrorInit() {
    g_on = SettingInt("KH2COOP_HIT_FX_MIRROR", 1) != 0;
    if (!g_on) {
        LogLine("hit fx mirror: off (KH2COOP_HIT_FX_MIRROR=0)");
        return;
    }
    g_tell = SettingInt("KH2COOP_HIT_FX_LOG", 0) != 0;
    g_on = InstallHookAlways(kHitFx, kHitFxBytes, sizeof(kHitFxBytes), reinterpret_cast<void*>(&OnHitFx),
                             reinterpret_cast<void**>(&g_realHitFx),
                             "hit fx mirror: our Limits' hit bursts shown in the other games");
}

void HitFxMirrorOnPacket(const char* buf, int n) {
    if (!g_on || !g_realHitFx || n < static_cast<int>(sizeof(HitFxPacket))) return;
    HitFxPacket pkt;
    std::memcpy(&pkt, buf, sizeof(pkt));
    const unsigned player = NetLinkReceivePlayerId();
    if (pkt.ver != kVersion || pkt.build != NetLinkBuild() || player >= kPartyPlayerCount || player == NetLinkPlayerId() || pkt.of >= kOfCount ||
        (pkt.of == kOfLimit && !InGameFileMemory(GameBase() + pkt.paxOff)))
        return;
    // The burst's place goes to the game's effect call as it came (packet_checks.hpp).
    float turn[2];
    std::memcpy(turn, pkt.turn, sizeof(turn));
    if (!packet_checks::AllFiniteWithin(pkt.pos, 4, packet_checks::kMaxCoord) || !packet_checks::AllFiniteWithin(turn, 2, 1000000.0f)) return;
    __try {
        if (pkt.room != RoomNow()) {
            ++g_otherRoom;
            return;
        }
        if (MakeHere(pkt, player)) return;
        for (Pending& p : g_pending) {
            if (p.used) continue;
            p = {pkt, GetTickCount64() + kPendingMs, player, true};
            return;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_replaying = false;
    }
}

void HitFxMirrorEnemyFlash(std::uintptr_t enemy, std::uint64_t mask, const float place[3], const float turn[2]) {
    if (!g_on || !g_realHitFx) return;
    if (TakeSameFlash(enemy, mask, false, kSameFlashMs, place)) {
        TellFlash("the host's, shown by ours already", enemy, mask, place);
        return;
    }
    TellFlash("the host's", enemy, mask, place);
    const float at[4] = {place[0], place[1], place[2], 1.0f};
    g_replaying = true;
    const Addr made = g_realHitFx(enemy + kActorEffects, mask, at, 1, 1, 10000);
    g_replaying = false;
    if (!made) return;
    if (const Addr part = Get<Addr>(made + kEffectPart)) {
        for (int k = 0; k < 2; ++k) *reinterpret_cast<float*>(part + kPartTurn + 4 * k) = turn[k];
    }
    reinterpret_cast<void(__fastcall*)(Addr)>(GameBase() + kFewFlashes)(made);
    NoteEnemyFlash(enemy, mask, place, 0, true);
    static int told = 0;
    if (told++ < 8) LogLine("hit fx mirror: the host's enemy hit flash (mask 0x%llX) made here", static_cast<unsigned long long>(mask));
}

void HitFxMirrorFrame() {
    if (!g_on || !g_realHitFx) return;
    const std::uint64_t now = GetTickCount64();
    __try {
        SendEnemyFlashes();
        SendOwn();
        for (Pending& p : g_pending) {
            if (!p.used) continue;
            if (p.pkt.room != RoomNow() || now > p.until) {
                p.used = false;
                if (now > p.until && g_noGroup++ < 8)
                    LogLine("hit fx mirror: another player's hit burst (PAX exe+0x%X): no effect group of ours had that "
                        "PAX in %llu ms", p.pkt.paxOff, static_cast<unsigned long long>(kPendingMs));
                continue;
            }
            if (MakeHere(p.pkt, p.player)) {
                p.used = false;
                if (g_late++ < 4) LogLine("hit fx mirror: an early burst made once our group was there (%u)", g_late);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_replaying = false;
        g_owns = 0;
        for (Pending& p : g_pending) p.used = false;
    }
}

}  // namespace kh2coop
