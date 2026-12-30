#pragma once
#include <cstdint>
// The effects on a player's Sora and Keyblades, the same on his copy in every game (body_fx.cpp).

namespace kh2coop {

// From OnInit (KH2COOP_BODY_FX=0: every copy keeps only what its own motions start).
void BodyFxInit();
// A "KH29" packet from the link (game thread): what runs on another player's Sora now.
void BodyFxOnPacket(const char* buf, int n);
// Every frame, after OwnFxFrame (game thread).
void BodyFxFrame(bool roomTransition);
// Does this copy wear its player's body and follow his list now? Then no timer of ours ends its effects.
bool BodyFxFollows(std::uintptr_t copy);
// The game has let go of this actor and it only waits to be taken away: ends what still hangs on it without particles. How many.
int BodyFxFreeLeaving(std::uintptr_t actor);

}  // namespace kh2coop
