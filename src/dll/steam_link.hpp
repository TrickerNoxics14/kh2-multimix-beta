#pragma once
// Steam link: carries the avatar link's packets over Steam rather than plain UDP,
// so a Steam friend can play without Radmin VPN or typing IP addresses.
//
// Runs on the game's own Steam session (its steam_api64.dll, flat API
// exports only; the game starts Steam itself). Messages are Steam networking
// messages: unreliable like our UDP, routed by Steam (via Valve's relays when needed).
// While co-op is on, the host's game shows as joinable in the Steam friends list.
// A friend connects with Join Game, or by accepting an Invite to Game, from the Steam
// overlay. Any Steam friend may join; a plain host takes only the first one, while the host of the online party
// takes up to four (a party of five). Everyone else needs the party's code, or a public party (party_door_rules.hpp).
// Settings (kh2coop.ini):
//   PEER=steam                 wait: a host waits for a friend to join; a friend waits for Join Game
//   PEER=steam:<SteamID64>     connect to that Steam account at once (typed ID)
//                              (or PEER=steam with STEAM_ID=<SteamID64>; see PartnerSetting)
//   ROLE=host                  this game is the host (with PEER=steam the default is a friend)
//   PEER=steam:code:<CODE>     a friend: find the host by the code his game shows (a Steam lobby), no invite needed
// Lobby codes (an alternative to invites; both work): while the host's game is joinable it also keeps a Steam lobby with a six-character code (written to
// kh2coop_lobby_code.txt beside the game for the Co-op Online window, and shown in the ONLINE menu). A friend's game
// given the code searches the lobbies for a piece of its hash (all the lobby shows), joins a lobby it finds, connects to its
// owner and shows the code in its join packet; the host lets it in by that. No answer: the next lobby found.

#include <cstdint>

#include "lobby_orphan_rules.hpp"
#include "party_looks_rules.hpp"

namespace kh2coop {

// From NetLinkInit / NetLinkStart; peer 0 = wait. maxPeers: the friends a host takes (2-4: the online party).
void SteamPartyInit(bool host, std::uint64_t peer, int maxPeers = 1);
// No role yet (KH2 started on its own): Steam comes up all the same, so the friends list, Public Parties and an accepted
// invite (or Join Game) work at the title. SteamPartyLeave goes back to this.
void SteamPartyIdle();
// An invite accepted / Join Game pressed while there was no role: the host's Steam ID, once (false: none, or it waited
// longer than 30 s because co-op was on).
bool SteamPartyTakeJoin(std::uint64_t& host);
bool SteamPartyReady();    // the game's Steam is up and our setup is done
bool SteamPartyLobbies();  // Steam lobbies work (codes, Public Parties)
// Host: the party is listed in Public Parties (while a place is free) or only reachable by invite / code.
void SteamPartySetPublic(bool on);
void SteamPartySetFriends(int most);  // how many friends it takes (the party's limit without the host)
bool SteamPartyPublic();
// Public Parties (no role): start a search, then poll its result (-1 still searching, else how many were written).
struct SteamParty {
    std::uint64_t lobby = 0;
    char name[32] = {};       // the host's name (NAME, else its Steam name)
    std::uint8_t players = 1;  // in the party now
    std::uint8_t size = 2;     // the party's size (2-5)
    bool beta = false;         // the host plays the beta build (lobby key kh2coop_beta)
    bool playing = false;      // the host is past its title already
    bool ours = false;         // a game on this same Steam account (Steam can't connect an account to itself)
    char looks[party_looks::kTextBytes] = {};  // who is in it (party_looks_rules.hpp); "": it doesn't say
};
bool SteamPartySearchParties();
int SteamPartyPartiesResult(SteamParty* out, int max);  // only parties of this mod version
int SteamPartyOtherVersions();  // the last search found none, but this many of other versions
// Friend: join this public party (its lobby; before SteamPartyInit), then connect to its owner.
void SteamPartySetLobby(std::uint64_t lobby);
lobby_orphan::Search SteamPartySearch();  // a friend: how far the way to the host is
void SteamPartyFrame(bool coopOn);  // called every frame: starts once the game's Steam is up, then runs Steam's callbacks
void SteamPartyLeave();  // leaves the party: its lobby, peers and code (Steam itself stays ready for the next role)
// The host: players in the party that are no Steam peers (the second games on a PC, avatar_link.cpp): they take places
// (Public Parties' free places, a new friend refused when the party is full).
void SteamPartySetExtraPlayers(int n);
// The host: this player's place is kept no longer (Leave the Party, or turned away): any friend may take it.
void SteamPartyReleasePlace(std::uint64_t id);
// The host removed this player: the place is free, and the door stays shut for him until he is invited again or the party
// ends. His connection closes a moment later, once his game has heard it.
void SteamPartyRemovePlayer(std::uint64_t id);
bool SteamPartyIsRemoved(std::uint64_t id);
// The host: this player is a member (it sent a packet of this build), so its place is kept when it falls silent.
void SteamPartyKeepPlace(std::uint64_t id);
// A friend: the host's lobby code to look for (before the peer wait), "" = none.
unsigned SteamPartyKeptPlaces();  // the host: places kept for friends who fell silent
// `host`: the code's host as last known; called directly when no lobby has the code any more (0: none).
void SteamPartySetCode(const char* code, std::uint64_t host = 0);
// The host's lobby code while it has one (false: none yet / not hosting / not Steam).
bool SteamPartyLobbyCode(char* out, int size);
// A friend: the host told it the party's code (true: news). Everyone it let in is told, so Rejoin Last Party works for a
// player from Public Parties too.
bool SteamPartyNoteCode(const char* code);
const char* SteamPartyToldCode();  // that code, "" = none
const char* SteamPartyOwnCode();   // for our join packets: the host's code; a friend's told or typed one, "" = none
bool SteamPartyLobbyFailed();  // hosting, and Steam's last try to make the lobby failed (offline)
bool SteamPartyHasPeer();
bool SteamPartyOpenFriends();  // opens the Steam overlay's friends list (to invite someone); false when Steam is not up
struct SteamFriend {
    std::uint64_t id = 0;
    char name[32] = {};
    bool playing = false;  // in this very game right now
};
int SteamPartyFriends(SteamFriend* out, int max);  // the friends who are online (those in this game first); 0 when Steam is not up
bool SteamPartyInvite(std::uint64_t id);  // Invite to Game: the friend gets the invitation in the Steam chat and accepts it there
bool SteamPartySelfName(char* out, int size);  // our own Steam name (false until Steam is up)
bool SteamPartyPeerName(char* out, int size);  // the connected friend's Steam name (false when nobody is connected)
bool SteamPartyName(std::uint64_t id, char* out, int size);  // any Steam account's name (false until Steam is up)
std::uint64_t SteamPartyPeerId();  // the first connected friend (a friend's game: the host), 0 when none
void SteamPartySend(const void* data, int len);  // to the first connected friend
void SteamPartySendTo(std::uint64_t id, const void* data, int len);  // to one connected friend, or a player told "full"
// Next message from any connected friend, 0 when none left; from = who sent it.
int SteamPartyReceiveFrom(char* buf, int size, std::uint64_t& from);

}  // namespace kh2coop
