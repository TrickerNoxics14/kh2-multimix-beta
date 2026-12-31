// Shared and personal scores in a mission or minigame (pure, no game; tools/test_mission_rules.cpp).
// The host's counter is the party's: a friend's additions reach it exactly once, a personal score belongs to its
// player, and a short lag loses neither.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "fight_end_rules.hpp"

namespace kh2coop::mission_rules {

// The host's numbers are copied into ours only while its last packet is this fresh.
constexpr std::uint32_t kCopyFreshMs = 1000;
inline bool CopiesHost(std::uint32_t hostAgeMs) { return hostAgeMs <= kCopyFreshMs; }

// A silent host that isn't gone yet still has the run: our script's additions stay held and go to it (run here
// instead, the next copy of the host's number would erase them).
inline bool HostKeepsRun(std::uint32_t hostAgeMs) { return hostAgeMs < fight_end::kHostGoneMs; }

// Our own score run lasts as long as our own mission does, whatever the host's packets do.
inline bool KeepsOwnRun(bool missionLive, std::uint32_t liveHash, std::uint32_t runHash) {
    return missionLive && liveHash == runHash;
}

// Copying one host number into ours. ownEdit: our game changed it since the last copy, which counts even when it
// happens to have reached the host's new number (both picked something up at once).
struct Copy {
    bool ownEdit;
    bool write;
};
inline Copy PlanCopy(bool known, std::uint32_t remembered, std::uint32_t ours, std::uint32_t host) {
    return {known && ours != remembered, ours != host};
}

// Is our number a real difference? Not while it is still the host's number we copied last: the host has moved on and
// this frame's copy brings us up. applied is what we asked for, so a setter that did not take stays reported.
inline bool SlotDiffers(bool known, std::uint32_t applied, std::uint32_t ours, std::uint32_t host) {
    return ours != host && !(known && ours == applied);
}

// What a mission clock really says. The value the game shows is only worked out while nothing pauses the clock: measured against
// that, one gap was corrected again and again during a friend's scene, and their clock ran out when it ended (Pete, 90 s).
constexpr std::int32_t ClockSays(bool countsDown, std::int32_t start, std::int32_t length, std::int32_t frames) {
    return countsDown ? start + length - frames : frames - start;
}

// The start our clock needs to say `wanted`; the same start when it is no more than `tolerance` frames off.
constexpr std::int32_t ClockStart(bool countsDown, std::int32_t start, std::int32_t length, std::int32_t frames, std::int32_t wanted,
                                  std::int32_t tolerance) {
    const std::int32_t gap = wanted - ClockSays(countsDown, start, length, frames);
    if (gap >= -tolerance && gap <= tolerance) return start;
    return countsDown ? start + gap : start - gap;
}

// Marluxia's mission keeps the controls and the HUD off after its first scene (trap_event_continue_control_off), because he
// starts a scene of his own right then and the end of that one gives them back. He thinks in the host's game only, so in a
// friend's game that scene never comes: they stood there without controls or HUD until the fight was over. A friend's game
// leaves the call out. Luxord makes the same call from his own script, together with the one that undoes it: that one stays.
constexpr bool LeavesControlsOff(bool followsHost, int table, int index, bool actorScript) {
    return followsHost && table == 4 && index == 56 && !actorScript;
}

// Is this mission a run that a newcomer must not fall into? Its clock runs (state 2), or a count or gauge is above 0. The
// prologue's first room has a mission that only waits until the players walk off: nobody has to wait outside for that.
inline bool IsRun(std::int32_t clockState, const std::uint32_t (&numbers)[6]) {
    for (const std::uint32_t n : numbers)
        if (n != 0) return true;
    return clockState == 2;
}

// What a player's own game counts without any script: what that player picks up, or fires. The host's number replaces it, so a
// friend's game sends each such change to the host. (exe+0x3FB2B0 adds to a counter, exe+0x3FB3A0 to a gauge: their callers are
// the game's prize classes for these worlds and the gift cannon, whose reload fills the counter again: exe+0x3FB950. The engine
// stops a counter at its maximum, so two players who reload at once still have one load.)
struct OwnCount {
    const char* mission;  // part of its file name
    bool isGauge;
    int slot;
    int sign;  // +1 only a rise is the player's, -1 only a fall
    const char* what;
};
constexpr OwnCount kOwnCounts[] = {
    {"HE00_MS104", false, 0, 1, "pot drops picked up"}, {"HE02_MS104", false, 0, 1, "pot drops picked up"},
    {"TT04_MS00", false, 0, 1, "Struggle orbs"},        {"TT04_MS01", false, 0, 1, "Struggle orbs"},
    {"TT04_MS02", false, 0, 1, "Struggle orbs"},        {"NM10_MS203", false, 1, -1, "toys fired"},
    {"NM10_MS203", false, 1, 1, "cannon reloaded"},
    {"MU01_MS102", true, 0, 1, "morale orbs"},          {"MU01_MS103", true, 0, 1, "morale orbs"},
    {"MU02_MS103", true, 0, 1, "morale orbs"},          {"MU03_MS104", true, 0, 1, "morale orbs"},
    {"MU09_MS108", true, 0, 1, "morale orbs"},          {"A_SCT_GIMMICK", true, 0, 1, "energy orbs"},
    {"TR01_MS101", true, 0, 1, "energy orbs"},          {"TR03_MS103", true, 0, 1, "energy orbs"},
};

// The entry for a number of this mission that changed in our game by itself (change > 0: it rose), or null.
inline const OwnCount* OwnCountOf(const char* mission, bool isGauge, int slot, float change) {
    for (const OwnCount& c : kOwnCounts)
        if (c.isGauge == isGauge && c.slot == slot && change * static_cast<float>(c.sign) > 0 && std::strstr(mission, c.mission)) return &c;
    return nullptr;
}
inline bool HasOwnCounts(const char* mission) {
    for (const OwnCount& c : kOwnCounts)
        if (std::strstr(mission, c.mission)) return true;
    return false;
}

// The Hunny Pot played again for points is one throw: with the round shared, the first pot to land ended it for everybody, and a
// friend had to time the throw by the host's power gauge. Each player has a whole round of their own there.
inline bool IsOwnRound(const char* mission) { return std::strstr(mission, "PO01_MS501_FREE") != nullptr; }

// True once for each new name in a row (`last` remembers it): a log line that a shared line budget can't use up.
inline bool FirstForName(char (&last)[33], const char* name) {
    if (std::strncmp(last, name, 32) == 0) return false;
    std::snprintf(last, sizeof last, "%s", name);
    return true;
}

}  // namespace kh2coop::mission_rules
