#pragma once
// One set of enemies for the whole party in a Gummi Ship mission (gummi_share.cpp).
#include <cstdint>

namespace kh2coop {

using GummiHitFn = std::uint64_t(__fastcall*)(void* enemy, void* attack);

void GummiShareInit();                            // from GummiFlyInit, once it can tell whose shots are whose
bool GummiShareOn();
void GummiShareFlightStart();                     // the mission makes its ships: a new flight (gummi_fly.cpp)
void GummiShareFrame();                           // from OnFrame every frame (missions run with co-op off)
void GummiShareOnPacket(const char* buf, int n);  // "KH2*": another player's flight and the damage it did
// A shot hits one of our enemies. whose: 0 our own, else it is the copy of player whose - 1's.
std::uint64_t GummiShareHit(void* enemy, void* attack, unsigned whose, GummiHitFn real);
void GummiSharePaid(std::uintptr_t enemy, std::uint32_t points);  // an enemy is destroyed: what our game gave for it
// A long frame of a slow PC, in short steps: the frame time is that of one of them while this lives. count 1: as the game does.
class GummiSteps {
public:
    explicit GummiSteps(float extra = 0.0f);
    ~GummiSteps();
    GummiSteps(const GummiSteps&) = delete;
    GummiSteps& operator=(const GummiSteps&) = delete;
    unsigned count = 1;

private:
    float saved_[3] = {};
    bool cut_ = false;
};
std::uint32_t GummiShareScore(std::uint32_t own);  // the party's score, by all the points our own game gave

}  // namespace kh2coop
