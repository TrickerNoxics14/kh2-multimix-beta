// Steam link (see steam_link.hpp). Everything goes through the flat C exports of the
// game's own steam_api64.dll: we never initialise Steam ourselves, we poll until the
// game has, and connection events reach us as function pointers registered through the
// networking utils' global config values. The structs below mirror the Steamworks
// SDK layouts (steamnetworkingtypes.h, steam_api_common.h, isteamfriends.h).

#include <windows.h>

#include <algorithm>

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <type_traits>

#include "avatar_link.hpp"
#include "common.hpp"
#include "party_link.hpp"
#include "party_save.hpp"
#include "diag_hud.hpp"
#include "lobby_orphan_rules.hpp"
#include "log_private.hpp"
#include "name_tags.hpp"
#include "party_code_hash.hpp"
#include "party_door_rules.hpp"
#include "rejoin_rules.hpp"
#include "place_rules.hpp"
#include "reach_rules.hpp"
#include "session_cap_rules.hpp"
#include "steam_link.hpp"

namespace kh2coop {
namespace {  // everything below is private to this file

// Plain-data twins of the Steamworks types we touch. Steam owns the real objects; only the layout matters here.
#pragma pack(push)
#pragma pack(1)
struct NetId {  // SteamNetworkingIdentity
    std::int32_t kind;
    std::int32_t length;
    std::uint8_t raw[128];
};
#pragma pack(pop)  // back to the default packing
static_assert(sizeof(NetId) == 136, "NetId has to be as large as SteamNetworkingIdentity");

// Leading part of SteamNetworkingMessage_t. Only these members are read; Steam keeps the rest.
struct NetMsg {
    void* payload;
    std::int32_t length;
    std::uint32_t conn;
    NetId from;
};

// Argument Steam hands our session-request callback (SteamNetworkingMessagesSessionRequest_t).
struct SessionAsk {
    NetId who;
};

// Same virtual table shape as Valve's CCallbackBase, so Steam can call into our object. The two Run overloads and
// the size getter must keep this exact declaration order.
class SteamCallbackShim {
public:
    virtual void Run(void* payload) = 0;
    virtual void Run(void* payload, bool ioFailed, std::uint64_t apiCall) = 0;
    virtual int GetCallbackSizeBytes() = 0;  // payload size Steam should hand to Run

protected:
    std::uint8_t flags_ = 0;
    int callbackId_ = 0;
};

constexpr int kCallbackJoinRequestId = 337;  // callback id of GameRichPresenceJoinRequested_t { u64 friend; char connect[256]; }
constexpr int kJoinPayloadBytes = 264;
constexpr int kCallbackSessionRequestId = 204;  // config value: Callback_MessagesSessionRequest
constexpr int kCallbackSessionFailedId = 205;   // config value: Callback_MessagesSessionFailed
constexpr int kSendTransportFlags = 1 | 32;          // unreliable + no Nagle + auto-restart of a broken session
constexpr int kFriendRelationCode = 3;      // EFriendRelationship: friend

// Function-pointer shapes of the steam_api64.dll flat exports we call.
using FnIface = void* (*)();
using FnHandle = std::int32_t (*)();
using FnIfaceId = std::uint64_t (*)(void*);
using FnNameOf = const char* (*)(void*, std::uint64_t);
using FnShowPage = void (*)(void*, const char*);
using FnCountFlags = int (*)(void*, int);
using FnIdAtFlags = std::uint64_t (*)(void*, int, int);
using FnIdToInt = int (*)(void*, std::uint64_t);
using FnGamePlayed = bool (*)(void*, std::uint64_t, void*);
using FnInvite = bool (*)(void*, std::uint64_t, const char*);
using FnAppId = std::uint32_t (*)(void*);
using FnSetText = bool (*)(void*, const char*, const char*);
using FnVoidIface = void (*)(void*);
using FnSetPtr = bool (*)(void*, int, void*);
using FnSetInt = bool (*)(void*, int, std::int32_t);
using FnSendTo = int (*)(void*, const NetId*, const void*, std::uint32_t, int, int);
using FnRecvOn = int (*)(void*, int, NetMsg**, int);
using FnAcceptFrom = bool (*)(void*, const NetId*);
using FnFreeMsg = void (*)(NetMsg*);
using FnIdWrite = void (*)(NetId*, std::uint64_t);
using FnIdRead = std::uint64_t (*)(const NetId*);
using FnAddCb = void (*)(SteamCallbackShim*, int);
using FnMakeLobby = std::uint64_t (*)(void*, int, int);
using FnCallOnly = std::uint64_t (*)(void*);
using FnFilterText = void (*)(void*, const char*, const char*, int);
using FnFilterInt = void (*)(void*, int);
using FnLobbyAt = std::uint64_t (*)(void*, int);
using FnLobbyOp = std::uint64_t (*)(void*, std::uint64_t);
using FnLobbyLeave = void (*)(void*, std::uint64_t);
using FnLoggedOn = bool (*)(void*);
using FnLobbyGet = const char* (*)(void*, std::uint64_t, const char*);
using FnLobbySet = bool (*)(void*, std::uint64_t, const char*, const char*);
using FnMemberAt = std::uint64_t (*)(void*, std::uint64_t, int);
using FnLobbyCount = int (*)(void*, std::uint64_t);
using FnCallDone = bool (*)(void*, std::uint64_t, bool*);
using FnCallGet = bool (*)(void*, std::uint64_t, void*, int, int, bool*);

// Resolved exports. Entries without "= nullptr" are required; the rest may be absent and their features then stay off.
struct SteamFns {
    FnHandle userHandle;
    FnIface userIface, friendsIface, socketsIface, messagesIface, utilsIface;
    FnIfaceId ownId;
    FnNameOf nameOf;
    FnIdToInt friendTie;
    FnSetText setPresence;
    FnVoidIface pumpCallbacks, startRelay;
    FnSetPtr setCfgPtr;
    FnSetInt setCfgInt = nullptr;  // optional: without it Steam's own rule decides who sees our IP address
    FnAcceptFrom closeSession = nullptr;  // optional (bool CloseSessionWithUser has the same shape)
    FnSendTo sendMsg;
    FnRecvOn recvMsgs;
    FnAcceptFrom acceptPeer;
    FnFreeMsg freeMsg;
    FnIdWrite idSet;
    FnIdRead idGet;
    FnAddCb regCallback;
    // friends list and invites (optional)
    FnShowPage overlayOpen = nullptr;
    FnCountFlags friendTotal = nullptr;
    FnIdAtFlags friendAt = nullptr;
    FnIdToInt onlineState = nullptr;
    FnGamePlayed friendGame = nullptr;
    FnInvite inviteFn = nullptr;
    FnIface appUtilsIface = nullptr;
    FnAppId appIdOf = nullptr;
    FnLoggedOn loggedOn = nullptr;  // optional: without it a failed lobby waits for its pause or a press
    // lobbies (optional: without them codes and Public Parties are off, invites still work)
    FnIface lobbyIface = nullptr;
    FnMakeLobby lobbyCreate = nullptr;
    FnCallOnly listRequest = nullptr;
    FnFilterText filterStr = nullptr;
    FnFilterInt filterDist = nullptr;
    FnFilterInt filterCount = nullptr;
    FnLobbyAt lobbyAt = nullptr;
    FnLobbyOp lobbyJoin = nullptr;
    FnLobbyLeave lobbyLeave = nullptr;
    FnLobbyGet dataGet = nullptr;
    FnLobbySet dataSet = nullptr;
    FnLobbyOp ownerOf = nullptr;
    FnLobbyCount membersN = nullptr;
    FnMemberAt memberAt = nullptr;
    FnCallDone callComplete = nullptr;
    FnCallGet callFetch = nullptr;
};

SteamFns g_fn{};
// Progress flags of the Steam setup.
bool g_enabled = false;       // the settings picked the Steam transport
bool g_exportsFound = false;  // every required steam_api64.dll export was located
bool g_up = false;            // the game's Steam session is running and our setup is done
bool g_isHost = false;
bool g_advertising = false;   // the "connect" rich presence is published right now (host, co-op on)
std::uint32_t g_setupFrames = 0;
// Steam interface objects, taken from the exports once Steam is up.
void* g_userIf = nullptr;
void* g_friendsIf = nullptr;
void* g_socketsIf = nullptr;
void* g_messagesIf = nullptr;
void* g_utilsIf = nullptr;
std::uint64_t g_selfId = 0;
// Connected friends. A guest has one (the host); a party host up to kPartyPlayerCount - 1.
constexpr int kMaxPeers = kPartyPlayerCount - 1;  // friends a host can hold: a full party minus the host
int g_maxPeers = 1;  // how many of the slots this game actually uses
int g_friends = 1;   // the host: how many friends the party takes, never more than the slots
int g_extra = 0;     // the host: players in the party that are no Steam peers (second games on a PC, avatar_link.cpp)
std::uint64_t g_peerIds[kMaxPeers] = {};
NetId g_peerNetIds[kMaxPeers] {};
ULONGLONG g_lastSeen[kMaxPeers] = {};  // GetTickCount64 at each peer's latest message
bool g_member[kMaxPeers] = {};        // it sent a packet of this build: its place is kept when it falls silent
std::uint64_t g_lastTurnedAway = 0;  // the last account we logged a refusal for (one log per account and party)
// Accounts whose messages are dropped because they hold no place in this party (logged once each per party), so a friend
// of an earlier party whose game still sends can be told from one that sends nothing.
constexpr int kDroppedLogged = 8;
std::uint64_t g_droppedFrom[kDroppedLogged] = {};
int g_droppedCount = 0;

// Lobby codes. Host: g_lobby while joinable, its code in g_code. Friend: g_wantCode until the host is found.
constexpr int kLobbyPublic = 2;            // k_ELobbyTypePublic: findable by its data
constexpr int kLobbyWorldwide = 3;         // k_ELobbyDistanceFilterWorldwide
constexpr int kCompareEqual = 0, kCompareNotEqual = 3;  // k_ELobbyComparisonEqual, ...NotEqual
constexpr int kLobbyCreated = 513, kLobbyMatchList = 510, kLobbyEnter = 504;  // callback ids (isteammatchmaking.h)
constexpr const char* kCodeKey = "kh2coop_codehash";  // PartyCodeHash of the code, a piece only: everyone can read a lobby's data
constexpr const char* kBuildKey = "kh2coop_build";
constexpr const char* kBetaKey = "kh2coop_beta";  // "1" when the host plays the beta build (crossplay phase 3); absent/0 = full
void* g_matchmaking = nullptr;
std::uint64_t g_lobby = 0, g_lobbyCall = 0;
enum class LobbyPhase { None, Making, Finding, Entering };
LobbyPhase g_lobbyStep = LobbyPhase::None;
char g_code[8] = {}, g_wantCode[8] = {};
CodePiece g_codeHash = {}, g_wantHash = {};  // what the lobby shows and a search asks for, made once per code
std::uint64_t g_found[party_door::kLobbiesTried] = {};  // a friend: the lobbies its last search found, tried in turn
int g_foundCount = 0, g_foundNext = 0;
char g_toldCode[8] = {};   // a friend: the party's code as its host told it (for Rejoin Last Party)
// More seats than a party has players: Steam's search leaves out a lobby with no free seat, so a stranger on the last one
// would hide the party from the friend whose place is kept. Who gets in is the host's decision (AdmitOrTurnAway).
constexpr int kLobbySeats = 16;
std::uint64_t g_codeHost = 0;  // Rejoin: the code's host. A host that started again has a new code; a Steam friend is called directly
int g_codeMisses = 0;          // searches that found no lobby with the code
bool g_notAFriend = false;     // the host we were pointed at (an invite, a start link) is no Steam friend: not called
ULONGLONG g_boundAt = 0;       // a friend: when it got to know the host it calls
ULONGLONG g_searchAt = 0;
lobby_orphan::MakeRetry g_make;  // host: the pause after a lobby Steam could not make
bool g_toldNoCode = false;       // the player was told there is no code yet (once per party)

// No role yet (KH2 started on its own, the title's ONLINE menu picks one): Steam is set up all the same, so the friends
// list, the public parties and an accepted invite work. An invite accepted (or Join Game pressed) while idle waits in
// g_pendingJoin for the title to start the friend role (SteamPartyTakeJoin); a stale one is dropped.
bool g_idle = false;
std::uint64_t g_pendingJoin = 0;
ULONGLONG g_pendingAt = 0;
constexpr ULONGLONG kPendingJoinMs = 120000;  // time to get back to the title (a role starts only there)

// Public parties: a host can be public or private. Every host lobby is a Steam "public" lobby (that is what lets a code
// find it); ours says in its data whether it is listed in Public Parties (kh2coop_public), and the host keeps its name,
// its size and its free places there for the list. Listed while the host is at its title (also back there after playing,
// co-op still on) and a place is free.
constexpr const char* kPublicKey = "kh2coop_public";
constexpr const char* kNameKey = "kh2coop_name";
constexpr const char* kSizeKey = "kh2coop_size";
constexpr const char* kOpenKey = "kh2coop_open";
constexpr const char* kPlayingKey = "kh2coop_playing";
constexpr const char* kLooksKey = "kh2coop_looks";  // the characters in the party (party_looks_rules.hpp)
constexpr const char* kOwnerKey = "kh2coop_owner";  // party_door::OwnerMark (a list result can't ask Steam for its owner)
bool g_public = false;          // host: the player picked a public lobby
char g_published[48 + party_looks::kTextBytes] = {};  // the lobby data last written (public / size / open / characters), to write only changes
std::uint64_t g_wantLobby = 0;  // friend: the public party picked in the list (its lobby), joined without a code search
int g_wantLobbyFails = 0;       // failed joins of g_wantLobby (three: it is gone or full)
// The public party search (no role, the Online menu).
std::uint64_t g_partyCall = 0;
bool g_partySearching = false;
bool g_otherVersions = false;    // the search now running looks for parties of other versions (the first one found none)
int g_otherVersionParties = 0;   // how many that one found

// Steam persona name of an account; "?" when unknown.
const char* DisplayName(std::uint64_t id) {
    const char* shown = g_friendsIf != nullptr ? g_fn.nameOf(g_friendsIf, id) : nullptr;
    return (shown != nullptr && shown[0] != '\0') ? shown : "?";
}

bool IsFriend(std::uint64_t id) { return g_fn.friendTie(g_friendsIf, id) == kFriendRelationCode; }

// Who learns our IP address (party_door::HideAddress). Steam keeps one setting for the game and a connection takes it over
// when it starts, so it is set before. Hidden is 0 (..._ICE_Enable_Disable): no address leaves this PC and Steam's relays
// carry the party. 2 (..._Private) would still tell a stranger this PC's home network address. Not hidden is -1: the rule
// the player set in Steam, a direct route between friends.
bool g_hideAddress = false;
bool g_canHide = true;  // Steam takes the setting; without it no party of ours is listed for strangers

bool SetAddressRule(bool hide) {
    constexpr int kIceEnable = 104, kSteamsRule = -1, kNoAddress = 0;  // k_ESteamNetworkingConfig_P2P_Transport_ICE_Enable
    return g_utilsIf && g_fn.setCfgInt && g_fn.setCfgInt(g_utilsIf, kIceEnable, hide ? kNoAddress : kSteamsRule);
}

void NoteCannotHide() {
    if (g_canHide) LogLine("steam link: Steam can't keep IP addresses private (%s): no party of ours is listed in Public Parties",
        g_fn.setCfgInt ? "it refused the setting" : "it has no such setting");
    g_canHide = false;
}

void HideAddress(bool on) {
    if (g_hideAddress == on) return;
    g_hideAddress = on;
    if (!g_utilsIf) return;  // BringUp sets it
    const bool ok = SetAddressRule(on);
    if (on && !ok) NoteCannotHide();
    else if (ok) LogLine("steam link: our IP address is %s", on ? "kept from the other side (Steam's relays carry the party)" : "shared by Steam's own rule");
}

// Names of a list (Public Parties, friends to invite): many, and most never play with us. log_private.hpp's table never
// drops one, so they may fill only half of it: the rest is for the party.
void RememberListed(const char* name) {
    constexpr int kListed = static_cast<int>(sizeof(log_private::g_names) / sizeof(log_private::g_names[0])) / 2;
    if (log_private::g_nameCount.load(std::memory_order_relaxed) < kListed) RememberName(-1, name);
}

// The same account in a log line, which players post in public: no Steam name (the ID beside it is cut to its last digits).
const char* LogName(std::uint64_t id) { return id == g_selfId ? "this player" : "a friend"; }

// A party code in a log line: only its last two letters (the whole code with KH2COOP_LOG_PRIVATE=0).
const char* LogCode(const char* code) {
    static const bool whole = [] {
        char v[4] = {};
        return GetEnvironmentVariableA("KH2COOP_LOG_PRIVATE", v, sizeof(v)) > 0 && v[0] == '0';
    }();
    static char out[8];
    party_door::CodeForLog(code, whole, out);
    return out;
}

void BindPeer(int slot, std::uint64_t id) {
    g_peerIds[slot] = id;
    g_lastSeen[slot] = 0;
    g_member[slot] = false;
    std::memset(&g_peerNetIds[slot], 0, sizeof(g_peerNetIds[slot]));
    g_fn.idSet(&g_peerNetIds[slot], id);
    if (g_isHost) return;
    g_boundAt = GetTickCount64();
    g_toldCode[0] = 0;
    g_notAFriend = false;
    HideAddress(party_door::HideAddress(false, false, false, IsFriend(id)));
}

// A host named by an invite, a start link or a settings file is only called when it is a Steam friend: a link made by a
// stranger must not connect this game to them, and a stranger's party wants its code anyway.
void RefuseStranger(std::uint64_t id) {
    const unsigned long long wide = id;
    LogLine("steam link: %llu is no Steam friend: not called (the party's code works)", wide);
    InfoPanelNotice(L"That invite is not from a Steam friend. Join with the party code (ONLINE).", 8000);
}

void CallHost(std::uint64_t id) {
    if (IsFriend(id)) {
        BindPeer(0, id);
        return;
    }
    g_peerIds[0] = 0;
    g_notAFriend = true;
    RefuseStranger(id);
}

int PeerSlot(std::uint64_t id) {
    for (int i = 0; i < g_maxPeers; ++i)
        if (id && g_peerIds[i] == id) return i;
    return -1;
}

// The Steam slots as places (place_rules.hpp); returns how many are taken: playing, or kept for a friend who fell silent.
unsigned SlotPlaces(places::Place (&place)[kMaxPeers]) {
    const ULONGLONG now = GetTickCount64();
    for (int i = 0; i < g_maxPeers; ++i) place[i] = places::ForMember(places::Of(g_peerIds[i] != 0, g_lastSeen[i], now), g_member[i]);
    return places::CountTaken(place, 0, static_cast<unsigned>(g_maxPeers));
}

// A slot a new friend may take: a never used one, else one no longer kept; none while the party's places are taken (the
// second games on our friends' PCs hold places too, without a Steam slot). A friend's own slot is found by PeerSlot.
int ClaimSlot() {
    places::Place place[kMaxPeers] = {};
    if (static_cast<int>(SlotPlaces(place)) + g_extra >= g_friends) return -1;
    return places::Pick(place, 0, static_cast<unsigned>(g_maxPeers), -1, 0);
}

int LobbyMembers() { return g_lobby && g_matchmaking && g_fn.membersN && g_fn.memberAt ? g_fn.membersN(g_matchmaking, g_lobby) : 0; }

// The member list of our lobby says this account joined it (for a player who is no Steam friend: party_door::DoorFor).
bool InLobby(std::uint64_t id) {
    const int members = LobbyMembers();
    for (int i = 0; i < members; ++i)
        if (g_fn.memberAt(g_matchmaking, g_lobby, i) == id) return true;
    return false;
}

// The host: players Steam lets talk to us who hold no place: they still have to show the party's code, or no place is free.
// Whoever showed a wrong code stays listed until the party ends.
struct AtDoor {
    std::uint64_t id = 0;
    party_door::WrongCodes wrong;
    ULONGLONG saidHello = 0;
};
constexpr int kMaxAtDoor = kLobbySeats;
AtDoor g_atDoor[kMaxAtDoor] = {};

AtDoor* FindAtDoor(std::uint64_t id) {
    for (AtDoor& a : g_atDoor)
        if (id && a.id == id) return &a;
    return nullptr;
}

bool StandAtDoor(std::uint64_t id) {
    if (FindAtDoor(id)) return true;
    for (AtDoor& a : g_atDoor) {
        if (a.id && (a.wrong.count || InLobby(a.id) || IsFriend(a.id))) continue;
        a = AtDoor{id};
        return true;
    }
    return false;
}

// Whom the host removed from this party (SteamPartyRemovePlayer).
struct RemovedPlayer {
    std::uint64_t id = 0;
    ULONGLONG closeAt = 0;  // his connection is still open until then: his game has to hear it; 0: closed
    ULONGLONG toldAt = 0;
};
RemovedPlayer g_removed[16];
int g_removedNext = 0;
RemovedPlayer* FindRemoved(std::uint64_t id) {
    for (RemovedPlayer& r : g_removed)
        if (id && r.id == id) return &r;
    return nullptr;
}

party_door::Door DoorOf(std::uint64_t id) {
    if (FindRemoved(id)) return party_door::Door::Shut;
    const AtDoor* a = FindAtDoor(id);
    return party_door::DoorFor(IsFriend(id), InLobby(id), g_public, a ? a->wrong.count : 0);
}

// A stranger's first message can come before our copy of the lobby's member list shows him (Steam's local lobby
// answers lag the real lobby). His request waits here up to 10 s, re-checked every frame.
struct PendingAsk {
    NetId who;
    ULONGLONG since;
    bool restart;  // it came while our address was not hidden: closed, his next message starts a new connection
};
constexpr int kMaxWaiting = kMaxPeers;  // one parked request per friend the host can take
PendingAsk g_asks[kMaxWaiting] = {};
int g_askCount = 0;
ULONGLONG g_strangerAskedAt = 0;

// The host's address rule: set before a stranger's connection starts, as soon as the lobby shows him.
void HostAddressStep() {
    static ULONGLONG nextAt = 0;
    const ULONGLONG now = GetTickCount64();
    if (!g_isHost || now < nextAt) return;
    nextAt = now + 250;
    bool strangers = g_strangerAskedAt && now - g_strangerAskedAt < 30000;
    for (const std::uint64_t id : g_peerIds) strangers = strangers || (id && !IsFriend(id));
    const int members = LobbyMembers();
    for (int i = 0; i < members && !strangers; ++i) {
        const std::uint64_t id = g_fn.memberAt(g_matchmaking, g_lobby, i);
        strangers = id && id != g_selfId && !IsFriend(id);
    }
    HideAddress(party_door::HideAddress(true, g_public, strangers, false));
}

void CloseSession(std::uint64_t id) {
    NetId who{};
    g_fn.idSet(&who, id);
    if (g_fn.closeSession) g_fn.closeSession(g_messagesIf, &who);
}

// Everybody a party of ours talked to: their sessions are closed once it is over. Steam asks us again (OnPeerSessionAsk)
// only for an account without a session, so one left open would keep its player out of our next party. Closed a moment
// later, or when the next role starts: the "closed" notices leave first.
constexpr ULONGLONG kCloseAfterMs = 1000;
std::uint64_t g_closing[kMaxPeers + kMaxAtDoor + kMaxWaiting] = {};
int g_closingCount = 0;
ULONGLONG g_closeAt = 0;

void CloseLater(std::uint64_t id) {
    if (!id || g_closingCount == static_cast<int>(sizeof(g_closing) / sizeof(g_closing[0]))) return;
    g_closing[g_closingCount++] = id;
    g_closeAt = GetTickCount64() + kCloseAfterMs;
}

void CloseOldSessions() {
    if (g_up)
        for (int i = 0; i < g_closingCount; ++i) CloseSession(g_closing[i]);
    g_closingCount = 0;
}

void CloseRemoved(RemovedPlayer& r) {
    const int slot = PeerSlot(r.id);
    if (slot >= 0) BindPeer(slot, 0);
    CloseSession(r.id);
    r.closeAt = 0;
}
void RemovedFrame() {
    const ULONGLONG now = GetTickCount64();
    for (RemovedPlayer& r : g_removed)
        if (r.id && r.closeAt && now >= r.closeAt) CloseRemoved(r);
}

void AcceptPeer(const NetId& remote, std::uint64_t id) {
    // a Steam friend in a party with strangers keeps the direct route
    const bool direct = g_hideAddress && IsFriend(id);
    if (direct) SetAddressRule(false);
    g_fn.acceptPeer(g_messagesIf, &remote);
    if (direct) SetAddressRule(true);
}

void TakeSlot(int slot, std::uint64_t id) {
    if (g_peerIds[slot] != 0) {
        const unsigned long long old = g_peerIds[slot];
        LogLine("steam link: %s (%llu) went quiet; their place goes to the next friend", LogName(g_peerIds[slot]), old);
    }
    BindPeer(slot, id);
    g_lastSeen[slot] = GetTickCount64();
    if (AtDoor* a = FindAtDoor(id)) *a = AtDoor{};
    const unsigned long long wideId = id;
    LogLine("steam link: %s (%llu) joined", LogName(id), wideId);
}

// Lets `remote` talk to us if it may: a player with a place at once, anybody else waits at the door until his game says
// hello (HearAtDoor). Only a hello takes a place: a host we left goes on sending to us, and would hold one of our party's.
// False: not (yet).
bool AdmitOrTurnAway(const NetId& remote, bool lastTry) {
    const std::uint64_t id = g_fn.idGet(&remote);
    if (PeerSlot(id) >= 0) {
        AcceptPeer(remote, id);
        return true;
    }
    const party_door::Door door = g_isHost ? DoorOf(id) : party_door::Door::Shut;
    if (door == party_door::Door::Shut || !StandAtDoor(id)) {
        if (!lastTry) return false;
        if (id != g_lastTurnedAway) {
            const char* why = "not on your Steam friends list, and not in your code's lobby or without its code";
            if (!g_isHost) why = "this PC isn't the host";
            else if (door != party_door::Door::Shut) why = "too many players ask at once";
            const unsigned long long wide = id;
            LogLine("steam link: %s (%llu) tried to connect; refused (%s)", LogName(id), wide, why);
        }
        g_lastTurnedAway = id;
        return false;
    }
    AcceptPeer(remote, id);
    return true;
}

// A message from a player at the door. True: it was a join packet that opened it, and they have a place now.
bool HearAtDoor(AtDoor& a, const void* data, int length) {
    char shown[8] = {};
    if (!NetLinkReadHello(data, length, shown)) return false;
    a.saidHello = GetTickCount64();
    const std::uint64_t id = a.id;
    const unsigned long long wide = id;
    party_door::Door door = DoorOf(id);
    if (door == party_door::Door::AskCode) {
        if (!party_door::CodeFits(shown, g_code)) {
            party_door::NoteWrongCode(a.wrong, shown);
            if (a.wrong.count < party_door::kWrongCodes) return false;
            LogLine("steam link: %llu showed %d wrong party codes: refused while this party is open", wide, a.wrong.count);
            CloseSession(id);
            return false;
        }
        door = party_door::Door::Open;
    }
    if (door != party_door::Door::Open) return false;
    // A public party asks for no code, but whoever shows another party's found our lobby by mistake (its 16-bit mark is the
    // same): without an answer his game goes on to the next one.
    if (rejoin::IsCode(shown) && !IsFriend(id) && !party_door::CodeFits(shown, g_code)) return false;
    const int slot = ClaimSlot();
    if (slot < 0) {
        NetLinkTellFull(id, data, length);
        return false;
    }
    TakeSlot(slot, id);
    return true;
}

// Answers a removed player who has no place any more; his connection closes again a moment later.
void TellRemovedAgain(RemovedPlayer& r, const NetId& who) {
    const ULONGLONG now = GetTickCount64();
    if (!g_isHost || (r.toldAt && now - r.toldAt < 1500)) return;
    if (!r.toldAt) LogLine("steam link: %s, removed by the host, asks to join again: told so", LogName(r.id));
    r.toldAt = now;
    if (!r.closeAt) r.closeAt = now + 3000;
    unsigned char notice[128];
    const int length = NetLinkRemovedNotice(notice, sizeof(notice));
    if (!IsFriend(r.id)) HideAddress(true);
    AcceptPeer(who, r.id);
    if (length > 0) g_fn.sendMsg(g_messagesIf, &who, notice, static_cast<std::uint32_t>(length), kSendTransportFlags, 0);
}

// A Steam user started a session with us (their first message). Called from RunCallbacks, on the game thread.
void OnPeerSessionAsk(SessionAsk* request) {
    const std::uint64_t id = g_fn.idGet(&request->who);
    if (RemovedPlayer* const r = FindRemoved(id); r && PeerSlot(id) < 0) {  // his game missed the notice, or he tries again
        TellRemovedAgain(*r, request->who);
        return;
    }
    const bool stranger = g_isHost && g_lobby && !IsFriend(id) && PeerSlot(id) < 0;
    const bool restart = stranger && !g_hideAddress && g_fn.closeSession;
    if (stranger) {
        g_strangerAskedAt = GetTickCount64();
        HideAddress(true);
    }
    if (!restart && AdmitOrTurnAway(request->who, !stranger)) return;
    const AtDoor* const known = FindAtDoor(id);
    if (!stranger || (known && known->wrong.count >= party_door::kWrongCodes)) return;
    for (int i = 0; i < g_askCount; ++i)
        if (g_fn.idGet(&g_asks[i].who) == id) return;  // this one is already parked
    if (g_askCount >= kMaxWaiting) return;  // no room to park it: it asks again
    g_asks[g_askCount++] = PendingAsk{request->who, GetTickCount64(), restart};
    if (id == g_lastTurnedAway) return;  // refused before: it asks every 2 s
    const unsigned long long wide = id;
    LogLine("steam link: %s (%llu) wants to join; waiting for him to show in our code's lobby", LogName(id), wide);
}

// Each frame: the waiting requests are accepted once their account shows in the lobby, or refused after 10 s.
void WaitingFrame() {
    const ULONGLONG now = GetTickCount64();
    int i = 0;
    while (i < g_askCount) {
        bool done = g_asks[i].restart;
        if (done) g_fn.closeSession(g_messagesIf, &g_asks[i].who);
        const bool expired = now - g_asks[i].since > 10000;
        if (!done) done = AdmitOrTurnAway(g_asks[i].who, expired) || expired;
        if (done) {
            g_asks[i] = g_asks[g_askCount - 1];
            --g_askCount;
        } else {
            ++i;
        }
    }
}

// Session-failed notice from Steam (its struct opens with the other side's identity); only logged.
void OnPeerSessionError(void* notice) {
    const std::uint64_t who = g_fn.idGet(static_cast<const NetId*>(notice));
    const unsigned long long wide = who;
    LogLine("steam link: the Steam connection to %s (%llu) failed or closed", LogName(who), wide);
}

// Fires when the player presses Join Game on a friend, or accepts an Invite to Game.
class JoinGameCallback : public SteamCallbackShim {
public:
    JoinGameCallback() { callbackId_ = kCallbackJoinRequestId; }
    void Run(void* payload) override {
        std::uint64_t inviter = 0;
        std::memcpy(&inviter, payload, sizeof(inviter));  // the payload begins with the inviter's Steam ID
        const unsigned long long wide = inviter;
        if (!g_isHost && !IsFriend(inviter)) {
            RefuseStranger(inviter);
            return;
        }
        switch (lobby_orphan::OnInvite(g_idle, GameAtTitle(), g_isHost, g_peerIds[0], inviter)) {
        case lobby_orphan::Invite::WaitForTitle:
            InfoPanelNotice(L"Invite received. Go to the title screen within 2 minutes to join.", 8000);
            [[fallthrough]];
        case lobby_orphan::Invite::TakeNow:
            g_pendingJoin = inviter;
            g_pendingAt = GetTickCount64();
            LogLine("steam link: Join Game on %s (%llu) with no role yet: the title joins them", LogName(inviter), wide);
            return;
        case lobby_orphan::Invite::Hosting:
            LogLine("steam link: Join Game on %s ignored: this PC is the host", LogName(inviter));
            InfoPanelNotice(L"You are hosting a party. Leave it at the title (ONLINE), then accept again.", 8000);
            return;
        case lobby_orphan::Invite::OtherParty:
            LogLine("steam link: Join Game on %s (%llu) refused: this game still holds a role in another party (leave it at the title first)",
                LogName(inviter), wide);
            InfoPanelNotice(L"You are in another party. Leave it at the title (ONLINE), then accept again.", 8000);
            return;
        case lobby_orphan::Invite::Connect:
            break;
        }
        BindPeer(0, inviter);
        const char* loadHint = "";
        if (!CoopOn()) loadHint = "; load your save through LOAD (CO-OP) to start";
        LogLine("steam link: Join Game: connecting to %s (%llu)%s", LogName(inviter), wide, loadHint);
    }
    void Run(void* payload, bool, std::uint64_t) override { Run(payload); }
    int GetCallbackSizeBytes() override { return kJoinPayloadBytes; }
};
JoinGameCallback g_joinCb;

// Looks up one export into `slot`; logs and reports false when the dll lacks it.
template <class Fn>
bool BindRequired(HMODULE module, Fn& slot, const char* symbol) {
    const FARPROC addr = GetProcAddress(module, symbol);
    slot = reinterpret_cast<Fn>(addr);
    if (addr != nullptr) return true;
    LogLine("steam link: steam_api64.dll has no %s; Steam connection OFF", symbol);
    return false;
}

bool ResolveExports() {
    HMODULE steamDll = GetModuleHandleW(L"steam_api64.dll");
    SteamFns& fn = g_fn;
    // Optional exports: a missing one leaves its pointer null and the feature off, without a log line.
    auto bindOptional = [steamDll](auto& slot, const char* symbol) {
        slot = reinterpret_cast<std::remove_reference_t<decltype(slot)>>(GetProcAddress(steamDll, symbol));
    };
    bindOptional(fn.setCfgInt, "SteamAPI_ISteamNetworkingUtils_SetGlobalConfigValueInt32");
    bindOptional(fn.closeSession, "SteamAPI_ISteamNetworkingMessages_CloseSessionWithUser");
    bindOptional(fn.overlayOpen, "SteamAPI_ISteamFriends_ActivateGameOverlay");  // only the invite button needs this
    bindOptional(fn.friendTotal, "SteamAPI_ISteamFriends_GetFriendCount");
    bindOptional(fn.friendAt, "SteamAPI_ISteamFriends_GetFriendByIndex");
    bindOptional(fn.onlineState, "SteamAPI_ISteamFriends_GetFriendPersonaState");
    bindOptional(fn.friendGame, "SteamAPI_ISteamFriends_GetFriendGamePlayed");
    bindOptional(fn.inviteFn, "SteamAPI_ISteamFriends_InviteUserToGame");
    bindOptional(fn.appUtilsIface, "SteamAPI_SteamUtils_v010");
    bindOptional(fn.appIdOf, "SteamAPI_ISteamUtils_GetAppID");
    bindOptional(fn.loggedOn, "SteamAPI_ISteamUser_BLoggedOn");
    bindOptional(fn.callComplete, "SteamAPI_ISteamUtils_IsAPICallCompleted");
    bindOptional(fn.callFetch, "SteamAPI_ISteamUtils_GetAPICallResult");
    bindOptional(fn.lobbyIface, "SteamAPI_SteamMatchmaking_v009");
    bindOptional(fn.lobbyCreate, "SteamAPI_ISteamMatchmaking_CreateLobby");
    bindOptional(fn.listRequest, "SteamAPI_ISteamMatchmaking_RequestLobbyList");
    bindOptional(fn.filterStr, "SteamAPI_ISteamMatchmaking_AddRequestLobbyListStringFilter");
    bindOptional(fn.filterDist, "SteamAPI_ISteamMatchmaking_AddRequestLobbyListDistanceFilter");
    bindOptional(fn.filterCount, "SteamAPI_ISteamMatchmaking_AddRequestLobbyListResultCountFilter");
    bindOptional(fn.lobbyAt, "SteamAPI_ISteamMatchmaking_GetLobbyByIndex");
    bindOptional(fn.lobbyJoin, "SteamAPI_ISteamMatchmaking_JoinLobby");
    bindOptional(fn.lobbyLeave, "SteamAPI_ISteamMatchmaking_LeaveLobby");
    bindOptional(fn.dataGet, "SteamAPI_ISteamMatchmaking_GetLobbyData");
    bindOptional(fn.dataSet, "SteamAPI_ISteamMatchmaking_SetLobbyData");
    bindOptional(fn.ownerOf, "SteamAPI_ISteamMatchmaking_GetLobbyOwner");
    bindOptional(fn.membersN, "SteamAPI_ISteamMatchmaking_GetNumLobbyMembers");
    bindOptional(fn.memberAt, "SteamAPI_ISteamMatchmaking_GetLobbyMemberByIndex");
    // Required exports, in this order; the first one missing ends the search (BindRequired logs it).
    return BindRequired(steamDll, fn.userHandle, "SteamAPI_GetHSteamUser") &&
           BindRequired(steamDll, fn.userIface, "SteamAPI_SteamUser_v023") &&
           BindRequired(steamDll, fn.friendsIface, "SteamAPI_SteamFriends_v017") &&
           BindRequired(steamDll, fn.socketsIface, "SteamAPI_SteamNetworkingSockets_SteamAPI_v012") &&
           BindRequired(steamDll, fn.messagesIface, "SteamAPI_SteamNetworkingMessages_SteamAPI_v002") &&
           BindRequired(steamDll, fn.utilsIface, "SteamAPI_SteamNetworkingUtils_SteamAPI_v004") &&
           BindRequired(steamDll, fn.ownId, "SteamAPI_ISteamUser_GetSteamID") &&
           BindRequired(steamDll, fn.nameOf, "SteamAPI_ISteamFriends_GetFriendPersonaName") &&
           BindRequired(steamDll, fn.friendTie, "SteamAPI_ISteamFriends_GetFriendRelationship") &&
           BindRequired(steamDll, fn.setPresence, "SteamAPI_ISteamFriends_SetRichPresence") &&
           BindRequired(steamDll, fn.pumpCallbacks, "SteamAPI_ISteamNetworkingSockets_RunCallbacks") &&
           BindRequired(steamDll, fn.startRelay, "SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess") &&
           BindRequired(steamDll, fn.setCfgPtr, "SteamAPI_ISteamNetworkingUtils_SetGlobalConfigValuePtr") &&
           BindRequired(steamDll, fn.sendMsg, "SteamAPI_ISteamNetworkingMessages_SendMessageToUser") &&
           BindRequired(steamDll, fn.recvMsgs, "SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel") &&
           BindRequired(steamDll, fn.acceptPeer, "SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser") &&
           BindRequired(steamDll, fn.freeMsg, "SteamAPI_SteamNetworkingMessage_t_Release") &&
           BindRequired(steamDll, fn.idSet, "SteamAPI_SteamNetworkingIdentity_SetSteamID64") &&
           BindRequired(steamDll, fn.idGet, "SteamAPI_SteamNetworkingIdentity_GetSteamID64") &&
           BindRequired(steamDll, fn.regCallback, "SteamAPI_RegisterCallback");
}

// Completes our setup once the game's own Steam session is running. The game initialises Steam itself; we only
// wait for it. Called about once a second until it succeeds.
void BringUp() {
    if (!g_exportsFound) {
        const HMODULE loaded = GetModuleHandleW(L"steam_api64.dll");
        if (loaded == nullptr) {
            if (g_setupFrames == 1) LogLine("steam link: steam_api64.dll not loaded yet; waiting");
            return;
        }
        if (!ResolveExports()) {
            g_enabled = false;  // BindRequired has logged the missing export
            return;
        }
        g_exportsFound = true;
    }
    if (g_fn.userHandle() == 0) return;  // the game's Steam is not running yet
    g_userIf = g_fn.userIface();
    g_friendsIf = g_fn.friendsIface();
    g_socketsIf = g_fn.socketsIface();
    g_messagesIf = g_fn.messagesIface();
    g_utilsIf = g_fn.utilsIface();
    if (!g_userIf || !g_friendsIf || !g_socketsIf || !g_messagesIf || !g_utilsIf) return;
    g_selfId = g_fn.ownId(g_userIf);
    g_fn.startRelay(g_utilsIf);
    if (!SetAddressRule(true)) NoteCannotHide();
    SetAddressRule(g_hideAddress);
    // Steam calls these two functions directly when a session opens or fails.
    bool hooked = g_fn.setCfgPtr(g_utilsIf, kCallbackSessionRequestId, reinterpret_cast<void*>(&OnPeerSessionAsk));
    if (hooked) hooked = g_fn.setCfgPtr(g_utilsIf, kCallbackSessionFailedId, reinterpret_cast<void*>(&OnPeerSessionError));
    if (!hooked) {
        LogLine("steam link: Steam refused our connection callbacks; Steam connection OFF");
        g_enabled = false;
        return;
    }
    g_fn.regCallback(&g_joinCb, kCallbackJoinRequestId);
    const bool lobbyApiComplete = g_fn.lobbyIface && g_fn.lobbyCreate && g_fn.listRequest && g_fn.filterStr &&
                                  g_fn.lobbyAt && g_fn.lobbyJoin && g_fn.lobbyLeave && g_fn.dataGet && g_fn.dataSet &&
                                  g_fn.ownerOf && g_fn.callComplete && g_fn.callFetch && g_fn.appUtilsIface;
    g_matchmaking = lobbyApiComplete ? g_fn.lobbyIface() : nullptr;
    if (!g_matchmaking) LogLine("steam link: this steam_api64.dll has no lobbies: lobby codes are off (invites still work)");
    g_up = true;
    if (g_peerIds[0]) CallHost(g_peerIds[0]);  // a host named before Steam came up
    const char* mode = "waiting for Join Game (Steam overlay: right-click the host > Join Game)";
    if (g_isHost) mode = "your friend can use Join Game in the Steam friends list once co-op is on";
    if (g_peerIds[0]) mode = "sending to the Steam ID in PEER";
    const unsigned long long selfWide = g_selfId;
    LogLine("steam link: ready as %s (Steam ID %llu); %s", LogName(g_selfId), selfWide, mode);
}

// ---- lobby codes ----
// A six-character code from letters and digits that can't be mixed up (no 0/O, 1/I/L).
void MakeCode(char* out) {
    static const char kAlphabet[] = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";
    LARGE_INTEGER q{};
    QueryPerformanceCounter(&q);
    std::uint64_t x = static_cast<std::uint64_t>(q.QuadPart) ^ (g_selfId * 0x9E3779B97F4A7C15ull) ^ GetTickCount64();
    for (int i = 0; i < 6; ++i) {
        x ^= x >> 33; x *= 0xFF51AFD7ED558CCDull; x ^= x >> 29;
        out[i] = kAlphabet[x % (sizeof(kAlphabet) - 1)];
    }
    out[6] = 0;
}

// The code beside the game for the Co-op Online window (it shows it with a Copy button); removed when hosting stops.
void WriteCodeFile(const char* code) {
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    wchar_t* slash = n && n < MAX_PATH ? wcsrchr(path, L'\\') : nullptr;
    if (!slash || wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), L"kh2coop_lobby_code.txt") != 0) return;
    if (!code || !*code) { DeleteFileW(path); return; }
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(f, code, static_cast<DWORD>(std::strlen(code)), &written, nullptr);
    CloseHandle(f);
}

void* Utils() { return g_fn.appUtilsIface ? g_fn.appUtilsIface() : nullptr; }

// The connect text of Join Game and of an invite: "+kh2coop:<host SteamID64>". Steam puts it on the command line of a
// game it starts for the friend (PartnerSetting reads the host from it); older mod versions only look for "+kh2coop".
const char* ConnectText() {
    static char text[40];
    std::snprintf(text, sizeof(text), "+kh2coop:%llu", static_cast<unsigned long long>(g_selfId));
    return text;
}

// The finished call's result (`size` bytes of callback `id`), false while it runs or when it failed.
bool CallFinished(std::uint64_t call, void* out, int size, int id, bool& failed) {
    void* utils = Utils();
    failed = false;
    if (!utils || !g_fn.callComplete(utils, call, &failed)) return false;
    if (failed) return true;
    bool ioFailed = false;
    if (!g_fn.callFetch(utils, call, out, size, id, &ioFailed) || ioFailed) failed = true;
    return true;
}

// A lobby that Steam was still making (or joining) when we left the party: left as soon as Steam is done with it, so it
// doesn't stay findable by its old code with this account as its owner.
std::uint64_t g_orphanCall = 0, g_orphanLobby = 0;
int g_orphanKind = 0;  // kLobbyCreated or kLobbyEnter

void OrphanFrame() {
    if (!g_orphanCall) return;
    std::uint64_t lobby = g_orphanLobby;
    bool failed = false;
    if (g_orphanKind == kLobbyCreated) {
        struct { std::int32_t result; std::uint32_t pad; std::uint64_t lobby; } created{};  // LobbyCreated_t
        if (!CallFinished(g_orphanCall, &created, sizeof(created), kLobbyCreated, failed)) return;
        if (!failed && created.result == 1) lobby = created.lobby;
    } else {
        struct { std::uint64_t lobby; std::uint32_t permissions; bool locked; std::uint8_t pad[3]; std::uint32_t response; std::uint32_t pad2; } enter{};  // LobbyEnter_t
        if (!CallFinished(g_orphanCall, &enter, sizeof(enter), kLobbyEnter, failed)) return;
    }
    g_orphanCall = 0;
    if (lobby && g_matchmaking && g_fn.lobbyLeave) {
        g_fn.lobbyLeave(g_matchmaking, lobby);
        LogLine("steam link: left the lobby Steam finished %s after we had left the party",
            g_orphanKind == kLobbyCreated ? "making" : "joining");
    }
}

// The lobby call Steam has not answered yet (a lobby being made or joined) is handed to OrphanFrame, which leaves the lobby
// when Steam is done with it. Used when the party is left and when the host stops being joinable (rr/small-fixes 1: the
// second one forgot the call, and the lobby it made later was never left).
void OrphanPendingLobby() {
    const lobby_orphan::OrphanPlan plan = lobby_orphan::PlanOrphan(g_lobbyCall, g_lobbyStep == LobbyPhase::Making, g_lobbyStep == LobbyPhase::Entering);
    if (!plan.orphan) return;
    g_orphanCall = g_lobbyCall;  // Steam is still making / joining it: OrphanFrame leaves it when it is done
    g_orphanKind = plan.created ? kLobbyCreated : kLobbyEnter;
    g_orphanLobby = plan.withLobby ? g_lobby : 0;
}

// The host's lobby data for Public Parties, written when it changes (checked twice a second): listed while public and
// with a free place, at the title or playing with the party; the name, the party size, the free places and the characters for the
// list's rows.
void PublishLobbyData() {
    if (!g_isHost || !g_lobby || !g_matchmaking) return;
    static ULONGLONG nextAt = 0;
    const ULONGLONG now = GetTickCount64();
    if (now < nextAt && g_published[0]) return;
    nextAt = now + 500;
    places::Place place[kMaxPeers] = {};  // a friend who fell silent keeps its place for a while (place_rules.hpp)
    const int joined = static_cast<int>(SlotPlaces(place));
    const int cap = g_friends + 1;
    const int left = cap - 1 - joined - g_extra, open = left > 0 ? left : 0;
    const bool atTitle = GameAtTitle();
    const bool listed = reach::ListPublic(g_public, g_canHide, atTitle, PartySaveHostAlone(), open);
    char looks[party_looks::kTextBytes] = {}, state[sizeof(g_published)];
    if (listed) PartyLooks(looks);
    std::snprintf(state, sizeof(state), "%d/%d/%d/%d/%s", listed ? 1 : 0, cap, open, atTitle ? 0 : 1, looks);
    if (std::strcmp(state, g_published) == 0) return;
    char size[8], places[8];
    std::snprintf(size, sizeof(size), "%d", cap);
    std::snprintf(places, sizeof(places), "%d", open);
    g_fn.dataSet(g_matchmaking, g_lobby, kPublicKey, listed ? "1" : "0");
    g_fn.dataSet(g_matchmaking, g_lobby, kSizeKey, size);
    g_fn.dataSet(g_matchmaking, g_lobby, kOpenKey, places);
    g_fn.dataSet(g_matchmaking, g_lobby, kPlayingKey, atTitle ? "0" : "1");
    // Anyone can search Steam's lobbies: the name and the characters are only there while the party is listed in Public
    // Parties.
    char name[32] = {}, owner[8] = {};
    if (listed) {
        if (!NameTagsOwnRealName(name, sizeof(name))) std::snprintf(name, sizeof(name), "Player");
        std::snprintf(owner, sizeof(owner), "%u", party_door::OwnerMark(g_selfId));
    }
    g_fn.dataSet(g_matchmaking, g_lobby, kNameKey, name);
    g_fn.dataSet(g_matchmaking, g_lobby, kOwnerKey, owner);
    g_fn.dataSet(g_matchmaking, g_lobby, kLooksKey, looks);
    const bool wasListed = g_published[0] == '1';
    std::snprintf(g_published, sizeof(g_published), "%s", state);
    if (listed != wasListed)
        LogLine("steam link: the party is %s Public Parties (%s)", listed ? "listed in" : "not in",
            listed ? "anyone can join it" : !g_public ? "a private lobby" : !g_canHide ? "Steam can't keep addresses private" : open <= 0 ? "it is full" : "the host plays alone");
}

// Steam made no lobby: no code yet.
void LobbyNotMade(int result) {
    if (lobby_orphan::MakeFailed(g_make, GetTickCount64(), result))
        LogLine("steam link: Steam couldn't make a lobby (result %d, Steam %s): no code yet, trying again at most once a minute (invites still work)",
            result, !g_fn.loggedOn ? "state unknown" : g_fn.loggedOn(g_userIf) ? "online" : "offline");
    if (!g_toldNoCode) InfoPanelNotice(L"No party code yet. Is Steam offline? The game keeps trying.", 8000);
    g_toldNoCode = true;
}

// No lobby let us in with the code: after two such searches a rejoin calls the code's host directly.
void CodeMissed() {
    ++g_codeMisses;
    if (!rejoin::CallHost(g_codeHost, false, g_codeMisses) || !IsFriend(g_codeHost)) return;
    BindPeer(0, g_codeHost);
    LogLine("steam link: nobody hosts with the code %s any more: calling its host directly (a Steam friend)", LogCode(g_wantCode));
}

// A friend whose code led to a lobby whose host says nothing: it can be another party's (party_code_hash.hpp). Leaves it
// for the next one found, or for a new search.
void LeaveSilentLobby() {
    if (!g_wantCode[0] || !g_lobby || g_lobbyStep != LobbyPhase::None ||
        !party_door::TryNextLobby(g_lastSeen[0] != 0, GetTickCount64() - g_boundAt)) return;
    LogLine("steam link: no answer to the code %s from the host of lobby %d of %d: %s", LogCode(g_wantCode), g_foundNext, g_foundCount,
        g_foundNext < g_foundCount ? "trying the next one" : "searching again");
    g_fn.lobbyLeave(g_matchmaking, g_lobby);
    g_lobby = 0;
    CloseSession(g_peerIds[0]);
    g_peerIds[0] = 0;
    if (g_foundNext >= g_foundCount) CodeMissed();
}

void LobbyFrame(bool joinable) {
    if (!g_matchmaking) return;
    // Host: a lobby while joinable.
    if (g_isHost) {
        if (!joinable) {
            OrphanPendingLobby();
            if (g_lobby) {
                g_fn.lobbyLeave(g_matchmaking, g_lobby);
                LogLine("steam link: lobby %s closed (not hosting now)", LogCode(g_code));
                g_lobby = 0; g_code[0] = 0; g_published[0] = 0; WriteCodeFile(nullptr);
            }
            g_lobbyCall = 0;
            g_lobbyStep = LobbyPhase::None;
            return;
        }
        // Steam can drop the lobby under us (a second game on the same Steam account can leave it and take the
        // host's membership with it); every 5 s we check we still own it, else make it again with the same code.
        // Is our lobby still on Steam? Steam's local answers can't tell: after the lobby is gone GetLobbyOwner still names
        // us and GetNumLobbyMembers still counts us (seen after our own LeaveLobby). So every 15 s we search for our
        // own code as a friend would (a lobby we're in shows in the results); found nowhere twice in a row: gone, made
        // again with the same code.
        static ULONGLONG checkAt = 0;
        static std::uint64_t checkCall = 0;
        static int missed = 0;
        if (g_lobby && g_lobbyStep == LobbyPhase::None) {
            PublishLobbyData();
            if (checkCall) {
                std::uint32_t found = 0;  // LobbyMatchList_t
                bool failed = false;
                if (CallFinished(checkCall, &found, sizeof(found), kLobbyMatchList, failed)) {
                    checkCall = 0;
                    bool ours = false;
                    for (std::uint32_t i = 0; !failed && i < found && !ours; ++i) ours = g_fn.lobbyAt(g_matchmaking, static_cast<int>(i)) == g_lobby;
                    const int members = g_fn.membersN ? g_fn.membersN(g_matchmaking, g_lobby) : 0;
                    missed = lobby_orphan::NextMisses(missed, failed, ours, members, kLobbySeats);
                    if (missed >= 2) {
                        LogLine("steam link: our lobby (code %s) isn't on Steam any more; making it again with the same code", LogCode(g_code));
                        g_fn.lobbyLeave(g_matchmaking, g_lobby);
                        g_lobby = 0;
                        missed = 0;
                    }
                }
            } else if (GetTickCount64() >= checkAt) {
                checkAt = GetTickCount64() + 15000;
                g_fn.filterStr(g_matchmaking, kCodeKey, g_codeHash, kCompareEqual);
                if (g_fn.filterDist) g_fn.filterDist(g_matchmaking, kLobbyWorldwide);
                checkCall = g_fn.listRequest(g_matchmaking);
            }
        }
        if (!g_lobby) { checkCall = 0; missed = 0; }
        if (!g_lobby && g_lobbyStep == LobbyPhase::None) {
            if (!lobby_orphan::MayMake(g_make, GetTickCount64(), !g_fn.loggedOn || g_fn.loggedOn(g_userIf))) return;
            g_lobbyCall = g_fn.lobbyCreate(g_matchmaking, kLobbyPublic, kLobbySeats);
            g_lobbyStep = g_lobbyCall ? LobbyPhase::Making : LobbyPhase::None;
            if (!g_lobbyCall) LobbyNotMade(0);
        } else if (g_lobbyStep == LobbyPhase::Making) {
            struct { std::int32_t result; std::uint32_t pad; std::uint64_t lobby; } created{};  // LobbyCreated_t
            bool failed = false;
            if (!CallFinished(g_lobbyCall, &created, sizeof(created), kLobbyCreated, failed)) return;
            g_lobbyStep = LobbyPhase::None;
            if (failed || created.result != 1 || !created.lobby) {
                LobbyNotMade(failed ? 0 : created.result);
                g_lobbyCall = 0;
                return;
            }
            g_lobby = created.lobby;
            g_make = {};
            g_toldNoCode = false;
            if (!g_code[0]) {  // a lobby made again keeps the code the friends already have
                MakeCode(g_code);
                if (!PartyCodeHash(g_code, NetLinkBuild(), g_codeHash)) LogLine("steam link: Windows made no hash of the party code: nobody can join by it");
            }
            char build[16];
            std::snprintf(build, sizeof(build), "%08X", NetLinkBuild());
            g_fn.dataSet(g_matchmaking, g_lobby, kCodeKey, g_codeHash);
            g_fn.dataSet(g_matchmaking, g_lobby, kBuildKey, build);
            g_fn.dataSet(g_matchmaking, g_lobby, kBetaKey, EditionIsBeta() ? "1" : "0");
            WriteCodeFile(g_code);
            g_published[0] = 0;
            PublishLobbyData();
            LogLine("steam link: lobby code %s (a friend enters it in ONLINE > Enter a Code)", LogCode(g_code));
        }
        return;
    }
    // Friend: find the host by the code (or take the public party picked in the list), join its lobby, connect to its
    // owner.
    if (g_peerIds[0]) LeaveSilentLobby();
    if ((!g_wantCode[0] && !g_wantLobby) || g_peerIds[0]) return;
    const ULONGLONG now = GetTickCount64();
    if (g_lobbyStep == LobbyPhase::None && g_wantLobby) {
        if (now < g_searchAt) return;
        g_searchAt = now + 5000;  // the next try, if this one fails
        g_lobbyCall = g_fn.lobbyJoin(g_matchmaking, g_wantLobby);
        g_lobbyStep = g_lobbyCall ? LobbyPhase::Entering : LobbyPhase::None;
        LogLine("steam link: joining the public party's lobby %llu%s", static_cast<unsigned long long>(g_wantLobby),
            g_lobbyCall ? "" : " (Steam refused)");
        if (g_lobbyCall) {
            g_lobby = g_wantLobby;
        } else if (++g_wantLobbyFails >= 3) {
            LogLine("steam link: Steam refused to join the public party three times: given up");
            g_wantLobby = 0;
        }
        return;
    }
    if (g_lobbyStep == LobbyPhase::None && g_foundNext < g_foundCount) {
        const std::uint64_t lobby = g_found[g_foundNext++];
        g_lobbyCall = g_fn.lobbyJoin(g_matchmaking, lobby);
        g_lobbyStep = g_lobbyCall ? LobbyPhase::Entering : LobbyPhase::None;
        g_lobby = g_lobbyCall ? lobby : 0;
        return;
    }
    if (g_lobbyStep == LobbyPhase::None) {
        if (now < g_searchAt) return;
        g_fn.filterStr(g_matchmaking, kCodeKey, g_wantHash, kCompareEqual);
        if (g_fn.filterDist) g_fn.filterDist(g_matchmaking, kLobbyWorldwide);
        if (g_fn.filterCount) g_fn.filterCount(g_matchmaking, party_door::kLobbiesTried);
        g_lobbyCall = g_fn.listRequest(g_matchmaking);
        g_lobbyStep = g_lobbyCall ? LobbyPhase::Finding : LobbyPhase::None;
        static int searches = 0;
        if (searches++ < 3) LogLine("steam link: searching Steam's lobbies for the code %s%s", LogCode(g_wantCode), g_lobbyCall ? "" : " (Steam refused the search)");
        g_searchAt = now + 5000;  // the next search, if this one finds nothing
        return;
    }
    if (g_lobbyStep == LobbyPhase::Finding) {
        std::uint32_t found = 0;  // LobbyMatchList_t
        bool failed = false;
        if (!CallFinished(g_lobbyCall, &found, sizeof(found), kLobbyMatchList, failed)) return;
        g_lobbyStep = LobbyPhase::None;
        g_foundCount = g_foundNext = 0;
        if (failed || found == 0) {
            static int logs = 0;
            if (logs++ < 6) LogLine("steam link: no lobby with the code %s yet (is the host's game hosting, and the same version?); looking again", LogCode(g_wantCode));
            if (!failed) CodeMissed();
            return;
        }
        for (std::uint32_t i = 0; i < found && g_foundCount < party_door::kLobbiesTried; ++i)
            g_found[g_foundCount++] = g_fn.lobbyAt(g_matchmaking, static_cast<int>(i));
        return;
    }
    if (g_lobbyStep == LobbyPhase::Entering) {
        struct { std::uint64_t lobby; std::uint32_t permissions; bool locked; std::uint8_t pad[3]; std::uint32_t response; std::uint32_t pad2; } enter{};  // LobbyEnter_t
        bool failed = false;
        if (!CallFinished(g_lobbyCall, &enter, sizeof(enter), kLobbyEnter, failed)) return;
        g_lobbyStep = LobbyPhase::None;
        if (failed || enter.response != 1) {  // k_EChatRoomEnterResponseSuccess
            if (g_wantLobby) {
                // A public party: full or gone (2 doesn't exist, 4 full...). Three tries, then the lobby page says so.
                ++g_wantLobbyFails;
                LogLine("steam link: couldn't join the public party (response %u)%s", enter.response,
                    g_wantLobbyFails >= 3 ? ": it is gone or full" : "; trying again");
                if (g_wantLobbyFails >= 3) g_wantLobby = 0;
            } else {
                LogLine("steam link: couldn't join the lobby of code %s (response %u); trying again", LogCode(g_wantCode), enter.response);
            }
            g_lobby = 0;
            return;
        }
        const std::uint64_t owner = g_fn.ownerOf(g_matchmaking, g_lobby);
        if (!owner || owner == g_selfId) {
            // Our own game's lobby (the same Steam account): Steam can't connect an account to itself. Leave it (a
            // dropped lobby stayed joined) and say so once, rather than searching on in silence.
            static bool said = false;
            if (!said) LogLine(!owner ? "steam link: the lobby of code %s has no owner yet; looking again"
                                  : "steam link: code %s is a game on this same Steam account: Steam can't connect an account to itself (the host must be another Steam account)",
                           g_wantCode[0] ? LogCode(g_wantCode) : "(a public party)");
            said = true;
            g_fn.lobbyLeave(g_matchmaking, g_lobby);
            g_lobby = 0;
            if (g_wantLobby && ++g_wantLobbyFails >= 3) {  // a public party that can't be reached: the lobby page says so
                LogLine("steam link: the public party %s three times: given up", owner ? "is a game on this same Steam account" : "had no owner");
                g_wantLobby = 0;
            }
            return;
        }
        BindPeer(0, owner);
        LogLine("steam link: %s %s is %s's game (%llu): connecting", g_wantCode[0] ? "code" : "the public party",
            g_wantCode[0] ? LogCode(g_wantCode) : "", LogName(owner), static_cast<unsigned long long>(owner));
    }
}

}  // namespace

void SteamPartyInit(bool host, std::uint64_t peer, int maxPeers) {
    g_enabled = true;
    g_idle = false;
    g_pendingJoin = 0;
    g_partyCall = 0;
    g_partySearching = false;
    g_isHost = host;
    g_maxPeers = host ? static_cast<int>(SessionPlayerCap()) - 1 : 1;
    SteamPartySetFriends(maxPeers);
    lobby_orphan::AskNow(g_make);
    CloseOldSessions();
    g_peerIds[0] = peer;
    g_boundAt = GetTickCount64();  // a host named before Steam is up
    if (g_up && peer) CallHost(peer);  // Steam came up earlier (no role yet)
}

void SteamPartySetFriends(int most) { g_friends = std::clamp(most, 1, g_maxPeers); }

void SteamPartyIdle() {
    if (!g_enabled) LogLine("steam link: on with no role yet (invites and Public Parties work; the title's ONLINE menu hosts or joins)");
    g_enabled = true;
    g_idle = true;
    g_isHost = false;
    g_maxPeers = 1;
}

bool SteamPartyTakeJoin(std::uint64_t& host) {
    if (!g_pendingJoin) return false;
    const bool fresh = GetTickCount64() - g_pendingAt < kPendingJoinMs;
    host = g_pendingJoin;
    g_pendingJoin = 0;
    if (!fresh) {
        LogLine("steam link: the Join Game from %s waited too long (not at the title for 2 minutes); dropped", LogName(host));
        InfoPanelNotice(L"That invite is more than 2 minutes old. Ask your friend to send it again.", 8000);
    }
    return fresh;
}

bool SteamPartyReady() { return g_up; }
bool SteamPartyLobbies() { return g_up && g_matchmaking != nullptr; }

void SteamPartySetPublic(bool on) {
    if (on && !g_canHide) InfoPanelNotice(L"Steam can not keep your address private, so your party stays private.", 8000);
    on = on && g_canHide;
    if (g_public == on) return;
    g_public = on;
    if (on) HideAddress(true);  // at once; HostAddressStep takes it back
    g_published[0] = 0;  // written again at the next frame
    LogLine("steam link: the lobby is %s now", on ? "PUBLIC (listed in Public Parties)" : "PRIVATE (invites and the code only)");
}

bool SteamPartyPublic() { return g_public; }

void SteamPartySetLobby(std::uint64_t lobby) {
    g_wantLobby = lobby;
    g_wantLobbyFails = 0;
    g_searchAt = 0;
}

lobby_orphan::Search SteamPartySearch() {
    // a lobby that fits the code but gives no answer: not "No Party Has This Code"
    return lobby_orphan::SearchState(g_notAFriend, g_peerIds[0] != 0, GetTickCount64() - g_boundAt, g_foundCount ? 0 : g_codeMisses, g_wantLobbyFails);
}

namespace {
void AskForParties(bool otherVersions) {
    char ours[16];
    std::snprintf(ours, sizeof(ours), "%08X", NetLinkBuild());
    g_otherVersions = otherVersions;
    g_fn.filterStr(g_matchmaking, kPublicKey, "1", kCompareEqual);
    g_fn.filterStr(g_matchmaking, kBuildKey, ours, otherVersions ? kCompareNotEqual : kCompareEqual);
    if (g_fn.filterDist) g_fn.filterDist(g_matchmaking, kLobbyWorldwide);
    if (g_fn.filterCount) g_fn.filterCount(g_matchmaking, 50);
    g_partyCall = g_fn.listRequest(g_matchmaking);
    g_partySearching = g_partyCall != 0;
    LogLine("steam link: searching Public Parties%s%s", otherVersions ? " of other versions" : "", g_partySearching ? "" : " (Steam refused the search)");
}
}  // namespace

bool SteamPartySearchParties() {
    if (!SteamPartyLobbies() || g_isHost || g_lobbyStep != LobbyPhase::None) return false;
    g_otherVersionParties = 0;
    AskForParties(false);
    return g_partySearching;
}

int SteamPartyOtherVersions() { return g_otherVersionParties; }

int SteamPartyPartiesResult(SteamParty* out, int max) {
    if (!g_partySearching) return 0;
    std::uint32_t found = 0;  // LobbyMatchList_t
    bool failed = false;
    if (!CallFinished(g_partyCall, &found, sizeof(found), kLobbyMatchList, failed)) return -1;
    g_partySearching = false;
    g_partyCall = 0;
    if (failed) {
        LogLine("steam link: the Public Parties search failed");
        return 0;
    }
    if (g_otherVersions) {
        g_otherVersionParties = static_cast<int>(found);
        LogLine("steam link: Public Parties: %d of other versions", g_otherVersionParties);
        return 0;
    }
    if (!found) {  // none we could join: look whether there are any of other versions, so the page can say so
        AskForParties(true);
        return g_partySearching ? -1 : 0;
    }
    int n = 0;
    for (std::uint32_t i = 0; i < found && n < max; ++i) {
        const std::uint64_t lobby = g_fn.lobbyAt(g_matchmaking, static_cast<int>(i));
        if (!lobby) continue;
        auto data = [lobby](const char* key) {
            const char* v = g_fn.dataGet(g_matchmaking, lobby, key);
            return v ? v : "";
        };
        SteamParty& p = out[n];
        p = SteamParty{};
        p.lobby = lobby;
        std::snprintf(p.name, sizeof(p.name), "%s", data(kNameKey));
        RememberListed(p.name);
        const int size = std::atoi(data(kSizeKey)), open = std::atoi(data(kOpenKey));
        p.size = static_cast<std::uint8_t>(size < 2 || size > kPartyPlayerCount ? 2 : size);
        p.players = static_cast<std::uint8_t>(open < 0 || open >= p.size ? 1 : p.size - open);
        p.beta = std::atoi(data(kBetaKey)) == 1;
        p.playing = std::atoi(data(kPlayingKey)) == 1;
        std::snprintf(p.looks, sizeof(p.looks), "%s", data(kLooksKey));
        p.ours = std::strtoul(data(kOwnerKey), nullptr, 10) == party_door::OwnerMark(g_selfId);
        ++n;
    }
    LogLine("steam link: Public Parties: %d found", n);
    return n;
}

void SteamPartyFrame(bool coopActive) {
    if (!g_enabled) return;
    if (!g_up) {
        // Setup is retried about once a second (every 60th frame) until Steam answers.
        const bool retryNow = (g_setupFrames % 60) == 0;
        ++g_setupFrames;
        if (retryNow) BringUp();
        if (!g_up && g_setupFrames == 3600) LogLine("steam link: Steam still not ready after a minute; is Steam running?");
        return;
    }
    g_fn.pumpCallbacks(g_socketsIf);
    if (g_closingCount && GetTickCount64() >= g_closeAt) CloseOldSessions();
    RemovedFrame();
    OrphanFrame();
    // The caller's flag also means "the party lobby is open" (title screen), so only a host can be joinable.
    const bool canJoin = g_isHost && coopActive;
    if (canJoin != g_advertising) {
        g_advertising = canJoin;
        g_fn.setPresence(g_friendsIf, "status", canJoin ? "Kingdom Hearts 2: Multimix - hosting" : "");
        g_fn.setPresence(g_friendsIf, "connect", canJoin ? ConnectText() : "");
        if (canJoin)
            LogLine("steam link: joinable: your Steam friends see Join Game on you");
        else
            LogLine("steam link: not joinable (co-op is off)");
    }
    LobbyFrame(canJoin);
    HostAddressStep();
    WaitingFrame();
}

void SteamPartyLeave() {
    for (const AtDoor& a : g_atDoor) {
        // Only who is still there: a word to anybody else would open a connection to a game that is elsewhere by now. The
        // members heard it before (NetLinkLeave).
        if (a.saidHello && GetTickCount64() - a.saidHello <= places::kGoneMs) NetLinkTellClosed(a.id);
        CloseLater(a.id);
    }
    for (const std::uint64_t id : g_peerIds) CloseLater(id);
    for (int i = 0; i < g_askCount; ++i) CloseLater(g_fn.idGet(&g_asks[i].who));
    OrphanPendingLobby();
    if (g_up && g_lobby && g_matchmaking && g_fn.lobbyLeave) g_fn.lobbyLeave(g_matchmaking, g_lobby);
    g_lobby = 0;
    g_lobbyCall = 0;
    g_lobbyStep = LobbyPhase::None;
    g_make = {};
    g_toldNoCode = false;
    g_code[0] = 0;
    g_wantCode[0] = 0;
    g_toldCode[0] = 0;
    g_codeHost = 0;
    g_codeMisses = 0;
    g_foundCount = g_foundNext = 0;
    g_notAFriend = false;
    g_strangerAskedAt = 0;
    for (AtDoor& a : g_atDoor) a = AtDoor{};
    for (RemovedPlayer& r : g_removed) r = RemovedPlayer{};
    WriteCodeFile(nullptr);
    for (int i = 0; i < kMaxPeers; ++i) {
        g_peerIds[i] = 0;
        g_lastSeen[i] = 0;
        g_member[i] = false;
        std::memset(&g_peerNetIds[i], 0, sizeof(g_peerNetIds[i]));
    }
    g_askCount = 0;
    if (g_up && g_advertising) {
        g_fn.setPresence(g_friendsIf, "status", "");
        g_fn.setPresence(g_friendsIf, "connect", "");
    }
    g_advertising = false;
    g_isHost = false;
    g_maxPeers = 1;
    g_extra = 0;
    g_public = false;
    HideAddress(false);
    g_published[0] = 0;
    g_wantLobby = 0;
    g_wantLobbyFails = 0;
    g_pendingJoin = 0;
    g_lastTurnedAway = 0;  // the next party logs its own refusals (one account refused once was never logged again)
    g_droppedCount = 0;
    g_idle = true;  // Steam stays on: invites and Public Parties work with no role
    LogLine("steam link: left the party (its lobby, peers and code are gone; Steam stays ready)");
}

void SteamPartySetExtraPlayers(int n) { g_extra = n < 0 ? 0 : n; }

// The slot stays bound (its session stays accepted, so the same friend can talk again), but no longer counts.
void SteamPartyReleasePlace(std::uint64_t id) {
    const int slot = PeerSlot(id);
    if (slot >= 0) g_lastSeen[slot] = 0;
}

void SteamPartyRemovePlayer(std::uint64_t id) {
    if (!id) return;
    RemovedPlayer* r = FindRemoved(id);
    if (!r) {
        r = &g_removed[g_removedNext];
        g_removedNext = (g_removedNext + 1) % static_cast<int>(sizeof(g_removed) / sizeof(g_removed[0]));
        if (r->id && r->closeAt) CloseRemoved(*r);
    }
    *r = RemovedPlayer{id, GetTickCount64() + 3000};
    SteamPartyReleasePlace(id);
    LogLine("steam link: %s (%llu) was removed by the host: refused until invited again", LogName(id), static_cast<unsigned long long>(id));
}

bool SteamPartyIsRemoved(std::uint64_t id) { return FindRemoved(id) != nullptr; }

unsigned SteamPartyKeptPlaces() {
    places::Place place[kMaxPeers] = {};
    SlotPlaces(place);
    unsigned kept = 0;
    for (const places::Place p : place) kept += p == places::Place::Held ? 1u : 0u;
    return kept;
}

void SteamPartyKeepPlace(std::uint64_t id) {
    const int slot = PeerSlot(id);
    if (slot >= 0) g_member[slot] = true;
}

void SteamPartySetCode(const char* code, std::uint64_t host) {
    g_codeHost = host;
    g_codeMisses = 0;
    g_foundCount = g_foundNext = 0;
    std::size_t n = 0;
    for (const char* c = code ? code : ""; *c && n < 6; ++c)
        if (std::isalnum(static_cast<unsigned char>(*c))) g_wantCode[n++] = static_cast<char>(std::toupper(static_cast<unsigned char>(*c)));
    g_wantCode[n] = 0;
    if (n && !PartyCodeHash(g_wantCode, NetLinkBuild(), g_wantHash)) LogLine("steam link: Windows made no hash of the party code: no party can be found by it");
    LogLine("steam link: we look for the host with the code %s", n ? LogCode(g_wantCode) : "(none: not six letters / digits)");
}

bool SteamPartyNoteCode(const char* code) {
    if (g_isHost || !rejoin::IsCode(code) || std::strcmp(code, g_toldCode) == 0) return false;
    std::snprintf(g_toldCode, sizeof(g_toldCode), "%s", code);
    return true;
}

const char* SteamPartyToldCode() { return g_toldCode; }

const char* SteamPartyOwnCode() { return g_isHost ? g_code : g_toldCode[0] ? g_toldCode : g_wantCode; }

bool SteamPartyLobbyCode(char* out, int size) {
    if (!g_up || !g_isHost || !g_code[0] || size <= 0) return false;
    std::snprintf(out, static_cast<std::size_t>(size), "%s", g_code);
    return true;
}

bool SteamPartyLobbyFailed() { return g_up && g_isHost && lobby_orphan::LobbyFailed(g_make, g_lobby != 0); }

bool SteamPartyHasPeer() { return SteamPartyPeerId() != 0; }

std::uint64_t SteamPartyPeerId() {
    if (!g_up) return 0;
    for (int i = 0; i < g_maxPeers; ++i)
        if (g_peerIds[i]) return g_peerIds[i];
    return 0;
}

bool SteamPartyOpenFriends() {
    lobby_orphan::AskNow(g_make);
    if (!g_up || !g_friendsIf || !g_fn.overlayOpen) return false;
    g_fn.overlayOpen(g_friendsIf, "friends");  // the Steam overlay's friends list: right-click a friend > Invite to Game
    LogLine("steam link: opened the Steam friends overlay (invite)");
    return true;
}

int SteamPartyFriends(SteamFriend* out, int max) {
    lobby_orphan::AskNow(g_make);  // the invite list was opened
    if (!g_up || !g_friendsIf || !g_fn.friendTotal || !g_fn.friendAt || !g_fn.onlineState || max <= 0) return 0;
    constexpr int kFlagImmediate = 4;  // k_EFriendFlagImmediate: the real friends list (no clan members)
    const int total = g_fn.friendTotal(g_friendsIf, kFlagImmediate);
    std::uint32_t ourApp = 0;  // the game we are playing: friends in it are listed first
    if (g_fn.appUtilsIface && g_fn.appIdOf) {
        void* utils = g_fn.appUtilsIface();
        if (utils) ourApp = g_fn.appIdOf(utils);
    }
    int n = 0;
    for (int pass = 0; pass < 2 && n < max; ++pass) {  // pass 0: playing this game, pass 1: the others who are online
        for (int i = 0; i < total && n < max; ++i) {
            const std::uint64_t id = g_fn.friendAt(g_friendsIf, i, kFlagImmediate);
            if (!id || id == g_selfId || g_fn.onlineState(g_friendsIf, id) == 0) continue;  // offline
            bool playing = false;
            if (ourApp && g_fn.friendGame) {
                alignas(8) std::uint8_t info[32] = {};  // FriendGameInfo_t: the CGameID first, whose low 24 bits are the app
                std::uint64_t gameId = 0;
                if (g_fn.friendGame(g_friendsIf, id, info)) {
                    std::memcpy(&gameId, info, sizeof(gameId));
                    playing = static_cast<std::uint32_t>(gameId & 0xFFFFFF) == ourApp;
                }
            }
            if (playing != (pass == 0)) continue;
            out[n] = SteamFriend{};
            out[n].id = id;
            out[n].playing = playing;
            std::snprintf(out[n].name, sizeof(out[n].name), "%s", DisplayName(id));
            RememberListed(out[n].name);
            ++n;
        }
    }
    return n;
}

bool SteamPartyInvite(std::uint64_t id) {
    if (!g_up || !g_friendsIf || !g_fn.inviteFn || !id) return false;
    if (RemovedPlayer* const r = FindRemoved(id)) {
        if (r->closeAt) CloseRemoved(*r);
        *r = RemovedPlayer{};
    }
    const bool sent = g_fn.inviteFn(g_friendsIf, id, ConnectText());  // the same connect text as the Join Game button
    LogLine("steam link: invite to %s (%llu): %s", LogName(id), static_cast<unsigned long long>(id), sent ? "sent" : "Steam refused it");
    return sent;
}

bool SteamPartySelfName(char* out, int size) {
    if (!g_up || !g_selfId || size <= 0) return false;
    std::snprintf(out, static_cast<std::size_t>(size), "%s", DisplayName(g_selfId));
    RememberName(static_cast<int>(NetLinkPlayerId()), out);
    return true;
}

bool SteamPartyPeerName(char* out, int size) {
    return SteamPartyHasPeer() && SteamPartyName(SteamPartyPeerId(), out, size);
}

bool SteamPartyName(std::uint64_t id, char* out, int size) {
    if (!g_up || !id || size <= 0) return false;
    std::snprintf(out, static_cast<std::size_t>(size), "%s", DisplayName(id));
    RememberName(!g_isHost && id == g_peerIds[0] ? 0 : -1, out);  // a friend's game knows its host: P1
    return true;
}

void SteamPartySend(const void* data, int len) {
    if (g_isHost && g_peerIds[0] && !g_lastSeen[0]) return;  // he said goodbye (SteamPartyReleasePlace): he may host by now
    SteamPartySendTo(SteamPartyPeerId(), data, len);
}

void SteamPartySendTo(std::uint64_t id, const void* data, int len) {
    const int slot = g_up ? PeerSlot(id) : -1;
    if (!g_up || len <= 0 || (slot < 0 && !FindAtDoor(id))) return;
    NetId atDoor{};
    if (slot < 0) g_fn.idSet(&atDoor, id);
    g_fn.sendMsg(g_messagesIf, slot < 0 ? &atDoor : &g_peerNetIds[slot], data, static_cast<std::uint32_t>(len), kSendTransportFlags, 0);
}

int SteamPartyReceiveFrom(char* dst, int capacity, std::uint64_t& from) {
    // Pull messages until one from a connected friend fits; anything else is dropped.
    while (g_up) {
        NetMsg* incoming = nullptr;
        if (g_fn.recvMsgs(g_messagesIf, 0, &incoming, 1) <= 0 || !incoming) return 0;
        from = g_fn.idGet(&incoming->from);
        const int length = incoming->length;
        char code[8];
        if (g_isHost && PeerSlot(from) < 0 && !FindAtDoor(from) && NetLinkReadHello(incoming->payload, length, code)) {
            // Somebody we know nothing of, on a session Steam still has from an earlier party: Steam did not ask for it, so
            // the hello does. Only a hello: an old party's packets left in the queue must not take a place.
            SessionAsk ask{incoming->from};
            OnPeerSessionAsk(&ask);
        }
        AtDoor* const door = g_isHost && length > 0 && PeerSlot(from) < 0 ? FindAtDoor(from) : nullptr;
        if (door) HearAtDoor(*door, incoming->payload, length);
        const int slot = PeerSlot(from);
        int delivered = 0;
        if (slot >= 0 && length > 0 && length <= capacity) {
            std::memcpy(dst, incoming->payload, length);
            delivered = length;
            g_lastSeen[slot] = GetTickCount64();
        } else if (slot < 0 && from != 0 && !door) {
            bool logged = false;
            for (int i = 0; i < g_droppedCount && !logged; ++i) logged = g_droppedFrom[i] == from;
            if (!logged && g_droppedCount < kDroppedLogged) {
                g_droppedFrom[g_droppedCount++] = from;
                const unsigned long long wide = from;
                LogLine("steam link: a message from %s (%llu) dropped: they hold no place in this party (still in an "
                    "earlier party's game?)", LogName(from), wide);
            }
        }
        g_fn.freeMsg(incoming);
        if (delivered > 0) return delivered;
    }
    return 0;
}

}  // namespace kh2coop
