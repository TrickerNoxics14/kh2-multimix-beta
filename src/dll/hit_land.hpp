#pragma once
// A friend's hit lands on the host's enemy like a hit of the host's own (hit_land.cpp).
#include <cstdint>

namespace kh2coop {

// What a claim says about the hit besides its damage. attack 0 = no attack behind it (damage over time, a team move).
#pragma pack(push, 1)
struct HitDetails {
    std::uint32_t attack;   // the attack row's first four bytes
    std::uint8_t variant;   // the row's +0x25
    float dir[3];           // where the hit pushes
};
#pragma pack(pop)

void HitLandInit();                       // hooks (once, from the damage hooks' install)
void HitLandClear();                      // another room, another world
// Around the game's enemy hit handler (puppet.cpp OnEnemyHitLanded). False: this swing of a copy was already counted, leave it out.
bool HitLandBegin(std::uintptr_t enemy, std::uintptr_t hit);
void HitLandEnd(std::uintptr_t enemy, std::uintptr_t hit);
bool HitLandIsStrike();   // the hit being handled is a host's script's strike for a friend's command: its damage counts here
bool HitLandCurrent(std::uintptr_t enemy, HitDetails& out);  // the hit `enemy` is taking right now
void HitLandClaim(std::uintptr_t enemy, unsigned player, const HitDetails& details);  // host: a friend's claim was applied
void HitLandEnemyUpdated(std::uintptr_t enemy);  // host: in the enemy's own update: the claims whose swing missed
bool HitLandMakes(std::uintptr_t attack);         // `attack` is the one being made to land right now (no overlap test, no ResolveHit)
std::uintptr_t HitLandAttackRow(std::uint32_t attack, std::uint8_t variant);  // our game's row of a named attack; 0 = none
void HitLandStats();                      // one line for the periodic statistics

}  // namespace kh2coop
