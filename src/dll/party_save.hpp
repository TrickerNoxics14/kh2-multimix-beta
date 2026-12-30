#pragma once
// Online party (see party_save.cpp): the title screen is the lobby. The leader (the host) picks a save in LOAD (CO-OP);
// every member's game receives that save, files it in memory (never on their disk) and loads it at the same time.
// Only the leader keeps a save. Needs a configured link (PEER); off with KH2COOP_PARTY=0.

#include <cstdint>

#include "lobby_party_rules.hpp"
#include "party_looks_rules.hpp"
#include "party_link.hpp"  // kPartyPlayerCount sizes PartyView::more

namespace kh2coop {

void PartySaveInit();                             // from OnInit after TitleRowsInit: reads the setting, hooks the save reads
void PartySaveSetRole(bool host);                 // the role changed (title screen only): leader or member; the lobby and handshake state start over
void PartySaveLeave();                            // the role ended (NetLinkLeave): the lobby is off until the next role
void PartySaveNoteOtherBuild(bool weHost);         // a join was refused for another build: tell our player (every 30 s at most)
void PartySaveDebugForget();                      // debug: the leader forgets its last save, as after a New Game
void PartySaveFrame();                           // from OnFrame, every frame, co-op on or off
void PartySaveOnPacket(const char* buf, int n);   // "KH2;" packets from the link (avatar_link.cpp)
void PartySaveOnPeerRestart(unsigned id);        // host: player `id`'s game is a new one: nothing held for the old one stays
bool PartyLobbyWanted();                          // the lobby channel is on: the host shows as joinable at the title
bool PartySaveArmed();                            // the online party can work in this game (a role can start at the title)
void PartyTitleStep();                            // from the title's menu input: a member's automatic load of the leader's save
bool PartyMemberBlocksLoad();                     // a member pressed LOAD (CO-OP) before the leader's save is here: not now
bool PartyCanJoinFromTitle();                     // a member with the leader here: from its title it can join the leader's game
void PartyJoinOnTitle();                          // the leader loaded at its Game Over: ask to join once our game is at its title
void PartyStayAtTitle();                          // our player went there by its own wish: no ask to join before Join the Host
void PartyNoteMemberSave();                       // a member's in-game save was not written (coop_save.cpp)
void PartyNoteTitleRow(bool ownRow);                // title_menu.cpp: the game's own NEW GAME / LOAD row (true) or a party pick (false)
bool PartyHostPlaysAlone();                       // friend: the leader said it plays without the party
bool PartySaveHostAlone();                        // host: we play without the party, so no friend can join
bool PartyLooksLikeState(const char* buf, int n); // a well-formed party STATE packet: the only kind the link learns a new partner's address from
bool PartyHoldsConfirm(int row);                  // the player confirmed a title row while the leader's save is on its way or loads: not now, and it is told
bool PartyLoadingByItself();                      // a member's automatic load of the leader's save is driving the title (its confirm on row 2 opens the save list)

// NEW GAME for the party (the prologue together): the leader's NEW GAME (the title row with a friend ready at the title, or
// the lobby's New game for the party) takes every member at its title into its own NEW GAME; the members follow the
// leader's difficulty and start when the leader confirms. Their saves stay in memory, the leader's go to the co-op file.
enum class PartyNewGame { kPlain, kParty, kBlocked };
PartyNewGame PartyNewGameConfirmed(bool fromLobby);  // title_menu.cpp: NEW GAME was confirmed; kParty selects the party's save
int PartyNewGameEvent(std::uintptr_t menu, int event);  // native_config.cpp: an event of a list menu; the NEW GAME screens'
                                                       // lists (difficulty, vibration, start) follow the party here
void PartyRequestNewGame();                          // the lobby's New game for the party (the leader)
bool PartyNewGameRequested();                        // title_menu.cpp: a request is waiting
bool PartyTakeNewGameRequest();                      // title_menu.cpp: true once: act as if NEW GAME was confirmed
void PartyNewGameSaveFailed();                       // title_menu.cpp: the party's save can't be used: the NEW GAME is not started
void PartyLoadSaveFailed();                          // title_menu.cpp: LOAD (CO-OP) could not open the co-op save file: tells the player

// Why a party load or follow failed (the raw reason goes to the log; the player gets a short text per kind).
enum class PartyFail { kNone, kTitleStuck, kTooLong, kNoLoad, kNotAtTitle, kInGame, kDamaged, kNoRoom, kSaveFile, kNewGame, kOther };
// A short player text for a kind, menu-safe (letters, digits, space, '.', '-', '/'); forLeader words it about the other player.
const char* PartyFailText(PartyFail kind, bool forLeader);

// The party's lobby is a native title-screen dialog (native_config.cpp, the game's own list dialog); it asks this module
// what to show and tells it what the player chose.
struct PartyView {
    bool leader = false, linked = false, steam = false, buildMismatch = false, peerLeader = false, leaderHasSave = false;
    bool invited = false;        // leader: an invite went out lately and nobody is here yet
    char inviteName[25] = {};    //   to this friend
    std::uint8_t peerState = 4;  // 0 at the title and ready, 1 getting ready, 2 loading, 3 in a game, 4 other, 5 plays alone
    int stage = 0;               // member: 0 nothing yet, 1 receiving the leader's save, 2 the save is here, 3 loading, 4 failed,
                                 //         5 following the leader into a new game
    int percent = 0;
    bool sending = false, sent = false, failed = false;  // leader: the save is on its way / the members have it / one could not
    char selfName[25] = {}, peerName[25] = {};
    char failText[72] = {};      // a short menu-safe cause per failKind (the member's wording, or the leader's about the member)
    PartyFail failKind = PartyFail::kNone;  // why it failed (stage 4 for a member, failed for the leader)
    bool saveHere = false;       // member, stage 4: the leader's save is filed here, so Join opens the save list; else it asks again
    char failName[25] = {};      // leader: the member that could not load the save (raw name: filter it with MenuSafe)
    // The online party of 3 to 5, leader: how many members are here; the first is in the peer fields, the others here.
    // One less than the friends a full party can hold (the first friend lives in the peer fields).
    int friends = 0;
    struct Other {
        char name[25] = {};
        std::uint8_t state = 4;
        bool mismatch = false;
    } more[kPartyPlayerCount - 2];
    // Everybody in the party by player id (0 = the host): the same list on every game, for the lobby screen. A member
    // the host has not let in yet stands there alone.
    struct Place {
        lobby_party::Seat seat;
        bool self = false;
        unsigned look = 0;  // characters.inc's index, as this game shows it
        char name[25] = {};
    } places[kPartyPlayerCount];
};
void PartyGetView(PartyView& out);
void PartyLooks(char (&out)[party_looks::kTextBytes]);  // the characters here, as an open party announces them
const char* PartySaveOwnName();  // our player name in the party (the Steam name; "" until it is known)
std::uint32_t PartyViewSignature();  // changes when the lobby's rows should be rewritten
bool PartyTakeLobbyReopen();         // true once after a late copy that did not load: the lobby it closed opens again
bool PartyOpensLobby();              // the ONLINE button may open the lobby now (false while a request or an automatic load runs)
void PartyRequestList();             // the lobby asks for the save list on the next title frame (the leader's Load a save)
bool PartyListRequested();           // title_menu.cpp: a list request is waiting
bool PartyTakeListRequest();         // title_menu.cpp: true once after PartyRequestList: act as if the row was confirmed
void PartyRequestJoin();
const char* PartyJoinStatusText();  // the member's lobby: why its ask to join waits (menu-safe), or null
void PartyLobbyBackedOut();         // the member closed the lobby while its ask waited: it stops asking             // a member asks the leader to let it join (the leader is in a game) or loads what it has
void PartySaveNoteMemberLobby();    // the lobby shows for a member: it may ask to join by itself from now on
void PartyInviteFriend();            // Invite a friend without Steam: says how a friend joins
struct PartyFriend {
    std::uint64_t id = 0;
    char name[32] = {};
    bool playing = false;  // in this game right now
};
int PartyInviteList(PartyFriend* out, int max, const char** why = nullptr);  // the Steam friends who are online (those in this game first); 0 shows why
bool PartyInviteSend(const PartyFriend& who);    // Invite to Game: they get it in the Steam chat and accept it there
// The save container hooks (exe+0x100EF0 read, exe+0x101590 write) are in: Endless Void needs the write hook to keep
// item 602 out of every written save (endless_void.cpp), so it is off without them (KH2COOP_PARTY=0).
bool PartySaveWriteGuardOn();
// A save slot's identity: CRC32 of its entry name and the container kind (the co-op file or the game's own). Never 0.
std::uint32_t PartySaveSlotTag(std::uintptr_t container, const char* name);

}  // namespace kh2coop
