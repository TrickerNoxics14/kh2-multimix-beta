#pragma once
// Who can find a party that is already playing, and what NEW GAME offers its host (tools/test_reach_rules.cpp).
// No game memory.

namespace kh2coop::reach {

// A network search is answered by a host at its title or playing with its party, never by one playing alone. Steam
// parties are found through Steam.
constexpr bool AnswerLanSearch(bool hasRole, bool isHost, bool overSteam, bool atTitle, bool playsAlone) {
    return hasRole && isHost && !overSteam && (atTitle || !playsAlone);
}

// A public Steam party is in Public Parties while it has a free place, at the title and while it plays. Never one whose host
// plays alone, or whose address Steam would show to strangers.
constexpr bool ListPublic(bool isPublic, bool addressHidden, bool atTitle, bool playsAlone, int open) {
    return isPublic && addressHidden && open > 0 && (atTitle || !playsAlone);
}

// A party host's NEW GAME always asks with or without the party, with nobody connected too: taken as alone, it shut
// out everyone who came later. Not when the lobby already chose the party.
constexpr bool OfferPartyNewGame(bool lobbyOn, bool forcedFromLobby, bool leader) {
    return lobbyOn && !forcedFromLobby && leader;
}

// The host's four rows: Play with the Party, Play Alone, Party - Skip the Prologue, Alone - Skip the Prologue.
// Picking the party counts as the lobby's own "New game for the party".
struct NewGamePick {
    bool alone, skip, fromLobby;
};
constexpr NewGamePick PartyNewGamePick(int answer) { return {(answer & 1) != 0, answer >= 2, (answer & 1) == 0}; }

// The party's new game starts with a member ready to follow, or with none when the party was chosen.
constexpr bool BeginPartyNewGame(unsigned members, bool fromLobby) { return members != 0 || fromLobby; }

}  // namespace kh2coop::reach
