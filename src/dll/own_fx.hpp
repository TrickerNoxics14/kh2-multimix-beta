#pragma once
#include <cstdint>
// The effects our summon, Limit and Drive start apart from their motions, shown in the other games (own_fx.cpp).

namespace kh2coop {

// From OnInit: hooks the game's effect start exe+0x2C6B30 (KH2COOP_SUMMON_SCRIPT_FX=0: nothing).
void OwnFxInit();
// A "KH23" packet from the link (game thread): the effects another player runs now.
void OwnFxOnPacket(const char* buf, int n);
// downed.cpp hooks the game's exe+0x3B6670, which starts most effects: the place that called it, for the time of the call.
void OwnFxStartedBy(std::uintptr_t caller);
// An effect of our own Sora that this mod starts between the two calls shows in the other games too.
void OwnFxShare(bool on);
// Starts effect `number` of this actor's own effects file on it; false when the file has none (body_fx.cpp).
bool OwnFxStartOn(std::uintptr_t body, std::uint16_t number, bool once);
// Our Sora gets up again (downed.cpp): the Potion's light round the whole body, in every game.
void OwnFxRevived();
// Before the game moves a loaded object file ("P_EX360.a.us") or drops the area they lie in (nullptr): what we show from it ends.
void OwnFxFilesGoing(const char* fileName);
// Every frame, after SummonSyncFrame (game thread). In a room change everything is forgotten: the effects go with the room.
void OwnFxFrame(bool roomTransition);

}  // namespace kh2coop
