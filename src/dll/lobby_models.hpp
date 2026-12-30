#pragma once
// The party lobby's characters in 3D: each player's own model in a pose of the game's box art, breathing (lobby_poses.hpp), on the page of lobby_page.cpp. Without its files a
// character has its picture.
// Game thread only.

#include <cstddef>
#include <cstdint>

#include "party_link.hpp"

namespace kh2coop {

struct LobbyModelPlace {
    bool on = false;
    unsigned look = 0;             // the character (character_catalog.hpp)
    float x = 0, foot = 0, high = 0;  // its pillar's middle and top, how high Sora would stand there (the page's units)
    float shown = 1;               // less than 1: the page is on its way in or out
    std::size_t who = 0;           // whose place it is now: only the same player's new character fades in for the old one
};

// One stage of ours for a player's model in the game's 2D list, on this layer, over what was listed before it. `set`: one of
// two, by turns, as the page's own parts. False: the game's code is not the one we know, or models are off.
bool LobbyModelsMake(int set, int player, int layer);
bool LobbyModelsListed(int set);  // the game still has a stage of this set
// Every frame of the page: who stands where. Asks for the files, builds a model once they are in. Another look of the
// same player: the one that stands there fades out and the new one in.
void LobbyModelsStep(const LobbyModelPlace (&places)[kPartyPlayerCount]);
// Later in the same frame, or in a frame without a step (`own`): the models that stand there move with the page.
void LobbyModelsMove(const LobbyModelPlace (&places)[kPartyPlayerCount], bool own);
// The picture is wanted instead: this player's model could not be made.
bool LobbyModelsNeedPicture(int player);
void LobbyModelsClose();

}  // namespace kh2coop
