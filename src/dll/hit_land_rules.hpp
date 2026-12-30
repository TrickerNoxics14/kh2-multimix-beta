// Which of a friend's hits have landed on the host's enemy (hit_land.cpp). Pure rules, tested by tools/test_hit_land_rules.cpp.
//
// A friend's hit reaches the host twice: as a claim (the damage, sent by the friend's game) and as the swing of the friend's
// copy, which the host's game plays a moment later and which staggers the enemy when it touches it. About one swing in five
// misses there (the enemy or the copy stands elsewhere). The ledger pairs the two; a claim without a swing is made to land by
// the host, and a swing that touches after all is then not counted a second time.
#pragma once
#include <cstdint>

namespace kh2coop::land_rules {

enum class SlotState : std::uint8_t { Free, ClaimWaits, SwingAlone, MadeHere };
enum class Swing { Counts, Repeat };  // Repeat: this hit was already made to land here

struct LandSlot {
    std::uintptr_t enemy;
    std::uint64_t ms;
    std::uint32_t attack;  // the attack row's first four bytes: combo count, sub id, id (u16)
    std::uint8_t variant;  // the row's +0x25
    std::uint8_t player;
    SlotState state;
    float dir[3];
};

// The combo count byte may differ between two games: the attack is its id and sub id.
inline bool SameAttack(std::uint32_t a, std::uint32_t b) { return (a >> 8) == (b >> 8); }

// The gift cannon's three toys take no HP: the box counts them itself. They are claimed too, without damage, and as nobody
// has a Sora there, the host's own cannon stands in for the friend's.
constexpr bool CountsWithoutDamage(std::uint32_t attack) { return (attack >> 16) >= 972 && (attack >> 16) <= 974; }

// So does a friend's own swing at a body without HP (hp < 0): the presents on Oogie Boogie's belts, which a hit sends flying
// at him. Unclaimed it counted only when the copy's later swing touched the present in the host's game as well.
constexpr bool TouchCounts(std::uint32_t attack, bool ownSwing, int hp) {
    return CountsWithoutDamage(attack) || (ownSwing && attack != 0 && hp < 0);
}

// An attack a script makes in the name of a friend's copy. The friend's own game deals the hits of their spells, Limits and weapons:
// quiet here. But the strikes of the command a friend pressed (Roxas's Break, the wall's Charge at the MCP) come from the enemy's or
// object's own script (teams 2 and 3), which only the host runs: nobody else would deal them.
enum class CopyAttack { Loud, Quiet, HostStrike };
constexpr CopyAttack JudgeCopyAttack(bool copyScript, bool scriptMade, bool ownerIsCopy, bool host, unsigned runnerTeam) {
    if (copyScript) return CopyAttack::Quiet;
    if (!scriptMade || !ownerIsCopy) return CopyAttack::Loud;
    return host && (runnerTeam == 2 || runnerTeam == 3) ? CopyAttack::HostStrike : CopyAttack::Quiet;
}

struct LandLedger {
    static constexpr int kSlots = 64;
    static constexpr std::uint64_t kForgetMs = 700;  // a claim and a swing further apart than this are two hits
    LandSlot slots[kSlots] = {};

    LandSlot* Find(std::uintptr_t enemy, std::uint8_t player, std::uint32_t attack, SlotState state, std::uint64_t now) {
        LandSlot* oldest = nullptr;
        for (LandSlot& s : slots) {
            if (s.state != state || s.enemy != enemy || s.player != player || !SameAttack(s.attack, attack)) continue;
            if (now - s.ms > kForgetMs) continue;
            if (!oldest || s.ms < oldest->ms) oldest = &s;
        }
        return oldest;
    }

    LandSlot& Take(std::uint64_t now) {
        LandSlot* pick = &slots[0];
        for (LandSlot& s : slots) {
            if (s.state == SlotState::Free || now - s.ms > 2 * kForgetMs) return s;
            if (s.ms < pick->ms) pick = &s;
        }
        return *pick;  // full: the oldest one goes
    }

    // A claim came in. True when its swing has already landed here: `sinceMs` = how long ago.
    bool Claim(const LandSlot& c, std::uint64_t now, std::uint64_t& sinceMs) {
        if (LandSlot* s = Find(c.enemy, c.player, c.attack, SlotState::SwingAlone, now)) {
            sinceMs = now - s->ms;
            s->state = SlotState::Free;
            return true;
        }
        LandSlot& s = Take(now);
        s = c;
        s.ms = now;
        s.state = SlotState::ClaimWaits;
        return false;
    }

    // The copy's swing touched the enemy here. `waitedMs` = how long its claim had waited (-1: no claim yet).
    Swing Touch(std::uintptr_t enemy, std::uint8_t player, std::uint32_t attack, std::uint64_t now, long long& waitedMs) {
        waitedMs = -1;
        if (LandSlot* s = Find(enemy, player, attack, SlotState::ClaimWaits, now)) {
            waitedMs = static_cast<long long>(now - s->ms);
            s->state = SlotState::Free;
            return Swing::Counts;
        }
        if (LandSlot* s = Find(enemy, player, attack, SlotState::MadeHere, now)) {
            waitedMs = static_cast<long long>(now - s->ms);
            s->state = SlotState::Free;
            return Swing::Repeat;
        }
        LandSlot& s = Take(now);
        s = LandSlot{enemy, now, attack, 0, player, SlotState::SwingAlone, {}};
        return Swing::Counts;
    }

    // The next claim on `enemy` whose swing has not come within `waitMs`, or null. It is to be made here now: Made() when it
    // landed, so that a swing that touches later is a repeat, NotMade() when it did not, so that such a swing counts.
    const LandSlot* Due(std::uintptr_t enemy, std::uint64_t now, std::uint64_t waitMs) {
        for (LandSlot& s : slots) {
            if (s.state != SlotState::ClaimWaits || s.enemy != enemy || now - s.ms < waitMs) continue;
            if (now - s.ms > kForgetMs) {  // its enemy had no update for so long: too late for a stagger
                s.state = SlotState::Free;
                continue;
            }
            return &s;
        }
        return nullptr;
    }
    void Made(const LandSlot* due, std::uint64_t now) {
        slots[due - slots].state = SlotState::MadeHere;
        slots[due - slots].ms = now;
    }
    void NotMade(const LandSlot* due) { slots[due - slots].state = SlotState::Free; }

    void Clear() { *this = LandLedger{}; }
};

// The counterattack meter in the middle of a hit, right after the hit raised it: a friend's hit adds half (docs/DECISIONS.md),
// one that was counted already adds nothing.
inline float MeterAfter(float before, float after, bool friends, bool repeat) {
    if (after <= before) return after;
    return repeat ? before : friends ? before + (after - before) * 0.5f : after;
}

}  // namespace kh2coop::land_rules
