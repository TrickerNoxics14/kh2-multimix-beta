#pragma once
// The ONLINE pages on the title screen: the game's main menu with the party in it. lobby_page_layout.hpp says what they look like; this puts them on the screen, under
// the title's own dialogs. A page's dialog stays what it is (its list takes the pad, plays the sounds, returns the choice):
// only its own look is hidden.
//
// The pause menu's Co-op (coop_menu.cpp) is the same page inside the game's Config (page.inGame): the menu's own frame, place
// name, munny and time stay around it, everything else of Config is hidden while it is up. No players on pillars there.
// Game thread only; the first LobbyPageShow in the pause menu from the menu's own code.

#include "lobby_page_layout.hpp"
#include "party_link.hpp"

namespace kh2coop {

// The page can be shown: the menu's pieces are read. False, said once in the log: something is missing, and the lobby is the
// title's plain dialog. `players`: with the characters' pictures.
bool LobbyPageReady(bool players = true);
// Shows it (it comes in as the game's own menus do, lobby_page_layout.hpp Way), with this in it from now on; another tab:
// what stands there leaves first; `looks`: each player's character, in the order of page.players (a free place's
// doesn't matter). Cheap when nothing
// changed. False: it could not be made (the plain dialog instead).
bool LobbyPageShow(const lobby_page::Page& page, const unsigned (&looks)[kPartyPlayerCount]);
// The choice is made: what the page holds leaves now, with `all` the frame too. LobbyPageStays: a page opens again after all.
void LobbyPageLeaves(bool all);
void LobbyPageStays();
bool LobbyPageLeft();     // after LobbyPageLeaves: nothing of what it held is on the screen any more
bool LobbyPageLeaving();  // the frame is still on its way out
// `menuStays`: Config shows itself again under the pause menu's page; else its hidden parts leave with their menu, unseen.
void LobbyPageClose(bool menuStays = true);
void LobbyPageShowHidden(bool now);  // every frame: the menu stayed after all (now) and shows itself again
bool LobbyPageOff();                 // not there in this session: switched off, or it failed    // at once
bool LobbyPageInFront();  // it is up, with no other dialog over it
void LobbyPageHidesDialog(bool hide);  // the lobby's own dialog is open (true), or another one over the page

}  // namespace kh2coop
