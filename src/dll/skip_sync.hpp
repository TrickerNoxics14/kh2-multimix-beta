#pragma once
// Cutscene skips follow the host (see skip_sync.cpp). Setting SKIP_SYNC=0 in kh2coop.ini lets each
// player skip independently.

namespace kh2coop {

// Our own Skip Scene is the host's to decide only while the host is there.
constexpr bool OwnSkipHeld(bool isHost, bool selfInvoked, bool hostHere) { return !isHost && !selfInvoked && hostHere; }

void SkipShareInit(bool host);                 // from NetLinkInit, once the role is known
void SkipShareSetRole(bool host);              // the role changed (title screen only): store it, reset the skip state
void SkipShareOnPacket(const char* buf, int n);  // a "KH2K" packet from the peer
void SkipShareFrame();                         // from OnFrame (game thread)
bool SkipShareSkipNow(const char* why);       // skip the running cutscene ourselves (true: the game took it)
bool SkipShareOwnSkipAllowed();                // our player's Skip Scene needs no vote: the host skipped or left this scene, or is gone
void SkipShareLetNext();                       // the next Skip Scene is decided (party_vote.cpp)
void SkipShareHostLeftScene(const char* why);  // friend: the host went on without our scene: end our copy of it
void SkipShareDebugRestart();                  // testing: our notices start again from 1 as a new session (a restarted game)
void SkipShareDebugQuiet(bool quiet);          // testing: our notices are not sent (lost on the way)

}  // namespace kh2coop
