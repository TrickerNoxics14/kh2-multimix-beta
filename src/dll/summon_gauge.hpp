#pragma once
// A friend's summon on our own gauge: its face and its time take the place of our Drive bar, as on the summoner's screen
// (summon_gauge.cpp). KH2COOP_SUMMON_GAUGE=0: our Drive bar stays.

#include <cstdint>

namespace kh2coop {

void SummonGaugeInit();
// The update of our own gauge (party_hud.cpp runs `real`, the game's or its own, through this).
void SummonGaugeUpdate(void* gauge, void (*real)(void* gauge));
// The face for the game's summon window while it shows a friend's summon; false when it shows our own.
bool SummonGaugeFace(void** image, void** layout);

}  // namespace kh2coop
