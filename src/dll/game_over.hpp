#pragma once
// Shared Game Over (see game_over.cpp). Enabled unless GAMEOVER_SYNC=0.

namespace kh2coop {

void DefeatShareInit(bool host);                // from NetLinkInit
void DefeatShareSetRole(bool host);             // role change at the title (co-op off)
void DefeatShareOnPacket(const char* buf, int n);  // a "KH2G" packet from the peer
void DefeatShareFrame();                        // from OnFrame (game thread)
void DefeatShareOnPeerRestart(unsigned playerId);  // that player's game is a new one
// Our load screen is open over the Game Over menu (or was, within the last second). A room change that is asked for
// right now is the save our player picked there (follow.cpp lets it past the door lock).
bool DefeatLoadScreenOpen();
// The Game Over screen (its Continue / Load menu) or its load screen is up: a same-room reload asked for now is
// Continue or a picked save, not a story step (follow.cpp, g_aheadOf).
bool GameOverScreenUp();
// Our player picked Continue at the Game Over menu within the last few seconds (ours or pressed like the host's): the
// room change asked for now is that Continue (follow.cpp lets it past the door lock).
bool DefeatContinuePickedRecently();
bool DefeatChoiceShown();  // the Continue / Load list is up in our game
bool DefeatOwnChoice();    // friend: our own pick there counts (the host is gone)
void DefeatReturnToTitle();  // friend: our player leaves the list for its title, the others play on

}  // namespace kh2coop
