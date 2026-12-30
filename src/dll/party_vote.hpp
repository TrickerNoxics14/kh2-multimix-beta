// The party votes: skip a scene, Continue / Load at Game Over, Retry / Quit of a mission (party_vote.cpp).
// KH2COOP_PARTY_VOTE=0: the host alone decides.
#pragma once

#include <cstdint>

namespace kh2coop {

void PartyVoteInit();                            // from ConnectionInit
void PartyVoteSetRole();                         // another party, or none
void PartyVoteFrame();                           // from OnFrame (game thread, co-op on)
void PartyVoteOnPacket(const char* buf, int n);  // a friend's vote ("KH2(") or the host's count ("KH2)")
void PartyVoteOnPeerRestart(unsigned playerId);

bool PartyVoteEnabled();                          // the setting
bool PartyVoteOn();                               // others are here and our picks are votes
int PartyVoteEvent(std::uintptr_t list, int event);  // the list input of every menu (native_config.cpp)
bool PartyVoteScenePressed();                     // Skip Scene asked for outside the menu (any button in a movie): true = skip now
bool PartyVoteHostPassedScene();                  // friend: the host is through with the scene that still runs here
void PartyVoteMake(int option);                   // the host's choice, made in our own list as if our player had picked it
void PartyVoteCloseSceneMenu();                   // the scene goes on or away: our small menu closes
const std::uint8_t* PartyVoteMessage(int id);     // the text of the Skip row once the host's next pick decides

}  // namespace kh2coop
