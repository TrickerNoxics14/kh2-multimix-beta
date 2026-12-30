#pragma once
// What a friend's Stitch gives us, and when: the game's own rule for the player who called him, shared out so the party together
// gets what one player alone gets (summon_refill.cpp; tools/test_summon_refill_rules.cpp). No game calls here.

namespace kh2coop::summon_refill {

// Stitch's numbers in the game (exe+0x721550): 1 HP every 600 frames while some is missing, all MP once it is under 75%.
inline constexpr int kHpFrames = 600;
inline constexpr float kMpLow = 0.75f;
// The game lets him finish his move and run to Sora first; here it is a fixed wait.
inline constexpr int kMpFrames = 180;

// Our part of a refill for `players` players in his room, rounded up so that a small bar still gets something.
constexpr int MpPart(int most, int players) { return players < 2 ? most : (most + players - 1) / players; }
// The time left of an MP Charge of `whole` seconds after our part of a refill; 0: the charge is over.
constexpr float ChargeLeft(float left, float whole, int players) {
    const float after = players < 2 ? 0.0f : left - whole / static_cast<float>(players);
    return after > 0.0f ? after : 0.0f;
}

struct Timers {
    int hp = 0, mp = 0;
};
struct Gift {
    bool hp = false, mp = false;
};

// One frame. `out`: a friend's Stitch is out in our room and we stand. `players`: how many share him.
constexpr Gift Step(Timers& t, bool out, bool hpMissing, bool mpLow, int players = 1) {
    Gift gift;
    if (!out) {
        t = Timers{};
        return gift;
    }
    if (hpMissing && ++t.hp >= kHpFrames * players) {
        t.hp = 0;
        gift.hp = true;
    }
    t.mp = mpLow ? t.mp + 1 : 0;
    if (t.mp >= kMpFrames) {
        t.mp = 0;
        gift.mp = true;
    }
    return gift;
}

}  // namespace kh2coop::summon_refill
