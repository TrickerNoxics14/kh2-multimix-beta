// The party places our own summon holds, and the places companion sync's own bring-back may rebuild
// (companion_sync.cpp). Plain arithmetic, no game access.
//
// Another player's Drive Form can have sent Donald and Goofy away when our summon comes out, so the summon's leave finds
// nobody to send away and no hold is recorded; that player's Revert would then make companion sync rebuild both while our
// summon is leaving. A member rebuilt in the middle of a summon is never set up (formation index +0xE0C stays 0xEFACCAFE)
// and the party-member update reads it, which crashes (exe+0x1B424F).
#pragma once

#include <cstdint>

namespace kh2coop {

// Place 1 is Donald's, place 2 is Goofy's (bits 1 and 2); every other number has no bit.
constexpr std::uint32_t CompanionPlaceBit(int place) { return place == 1 ? 1u : place == 2 ? 2u : 0u; }

// The bits of the companion places in the game's rebuild list.
inline std::uint32_t ListedPlaceBits(const std::uint32_t* listed, int count) {
    std::uint32_t bits = 0;
    for (int i = 0; i < count; ++i) bits |= CompanionPlaceBit(static_cast<int>(listed[i]));
    return bits;
}

// The places our summon holds once the game's leave-both ran: those of the companions it sent away (sentBits) and every
// companion place waiting in the rebuild list after it. A companion another player's form had sent away already is in
// the list only (the leave found nobody), and only our summon's end may rebuild it.
inline std::uint32_t SummonHeldPlaces(std::uint32_t sentBits, const std::uint32_t* listed, int count) {
    return sentBits | ListedPlaceBits(listed, count);
}

// Our own summon is out or leaving (summonPhase, exe+0x2A24EDC: 0 none, 2 out, 3 leaving) or our own Drive Form runs
// (ownForm, exe+0x9ACDD4): its end brings the party back with the game's own call, so we rebuild nobody meanwhile.
constexpr bool OwnFlowHolds(std::uint32_t summonPhase, std::uint32_t ownForm) {
    return summonPhase != 0 || ownForm != 0;
}

// Another player let our places go; the bring-back waits while our own summon or Drive Form holds the party or our own
// Limit acts (ProxyOurLimitActive: end flag + grace, not the lingering object): a companion rebuilt under a running Limit
// is the rebuild-mid-action crash, and a Limit may run with the companion who stays while the other place is held.
constexpr bool ReleaseWaitsForOwnAction(bool ownFlowHolds, bool ownLimitActing) { return ownFlowHolds || ownLimitActing; }

// Nobody is rebuilt during a load, a menu or a cutscene either (a member built then is never set up). calm is GameCalm;
// sceneState (exe+0xB65210) 3 is a story cutscene, which GameCalm alone can miss.
constexpr bool ReleaseWaitsForGame(bool calm, std::uint32_t sceneState) { return !calm || sceneState == 3; }

// The places of `released` our own bring-back may rebuild now: none while our own summon or Drive Form holds the party
// (OwnFlowHolds), none our own form or summon holds (heldByUs), only those waiting in the rebuild list.
inline std::uint32_t PlacesToBringBack(std::uint32_t released, std::uint32_t heldByUs, std::uint32_t summonPhase,
                                       std::uint32_t ownForm, const std::uint32_t* listed, int count) {
    if (OwnFlowHolds(summonPhase, ownForm)) return 0;
    return released & ~heldByUs & ListedPlaceBits(listed, count);
}

}  // namespace kh2coop
