#pragma once
// Avatar link: each game copy sends its own player's state to its peer and
// receives the peer's, over UDP or Steam. The received poses drive the other players' Sora copies every
// frame (FeedPuppets in avatar_link.cpp).
//
// Disabled unless configured before the game starts:
//   KH2COOP_LISTEN=<port>         UDP port this copy listens on
//   KH2COOP_PEER=<ipv4>:<port>    where this copy sends its avatar (auto: learned from the peer)
// or through Steam (steam_link.hpp; no LISTEN socket required):
//   KH2COOP_PEER=steam, or steam:<SteamID64>
// Short form in kh2coop.ini (PartnerSetting in common.hpp): PEER=steam or PEER=local, with
// the host's address in STEAM_ID= or LOCAL_IP=, so switching takes one word.

#include <cstdint>

#include "status_rules.hpp"

namespace kh2coop {
struct PeerPose;

void NetLinkInit();   // from OnInit; reads the environment and opens the socket

// The role at run time. NetLinkInit sets every co-op module up once; a role comes from
// KH2COOP_PEER at launch, or from the title's ONLINE menu with NetLinkStart (only while co-op is off).
struct NetLinkStartParams {
    bool host = false;
    bool steam = false;           // over Steam; else the network (Radmin VPN / LAN: UDP)
    std::uint64_t steamPeer = 0;  // a friend over Steam: the host's SteamID64 (0: by code, or Join Game). With a code: called when
                                  // no lobby has that code any more
    char code[8] = {};            // a friend over Steam: the host's lobby code
    char address[64] = {};        // a friend over the network: the host's ip[:port]
    int listenPort = 27701;       // the network: our port
    int players = 2;              // a host: the party's size (2 to 4)
    bool publicLobby = false;     // a host over Steam: listed in Public Parties
    std::uint64_t lobby = 0;      // a friend over Steam: the public party picked in the list (its Steam lobby)
    bool guest = false;           // the second game on this PC: `address` is the first game's guest socket (loopback)
};
bool NetLinkHasRole();  // hosting or joining (from KH2COOP_PEER or the ONLINE menu)
// A friend role that started by itself (a Steam invite or Join Game, the second game on a PC): true once, so the title
// opens the party lobby.
bool NetLinkTakeInviteStart();
// Rejoin Last Party (rejoin_rules.hpp): a friend's game keeps how it found the party once it hears the leader
// (NetLinkRememberParty), and starts that role again from the ONLINE menu. NotFound: the leader was not heard.
void NetLinkRememberParty();
bool NetLinkRejoinAvailable();
bool NetLinkRejoinLast();
bool NetLinkRejoinOnSteam(char* host, int size);  // that party was on Steam (else on the network); its host's name when Steam knows it, else ""
bool NetLinkRejoinNotFound();
bool NetLinkStart(const NetLinkStartParams& p);  // false: it couldn't (bad address, port in use, co-op on)
void NetLinkLeave();    // back to no role: the link closes, the modules are a host's with nobody linked
void NetLinkFrame();  // from OnFrame; non-blocking send, then drains the receive queue
void NetLinkIgnore(); // from OnFrame while co-op is off; sends nothing and discards incoming data

#pragma pack(push, 1)
// Data the game's hit reaction (exe+0x3D2FE0) needs, collected in the game where the hit landed
// (puppet.cpp): the hit record's direction (first 16 bytes), its byte +0x24, and the knockback
// values read from the attack object (exe+0x3CEAB0 / exe+0x3CEA00), which only that game can access. `attack` and `variant`
// name the attack's row (as in hit_land.hpp HitDetails); 0 = no attack named. The receiver's game has the same rows.
struct HitShape {
    float dir[4];
    float speed;
    float push[2];
    std::uint8_t b24;
    std::uint32_t attack;
    std::uint8_t variant;
};
#pragma pack(pop)

// Notifies the peer that its player was hit in our game (our copy of that player lost
// `damage` HP). Sent three times with an id; the receiver drops duplicates.
// `info` = the hit's details for the receiver's protection and survival rules (puppet.cpp); 0 when the game's
// hit apply returned none; `shape` = what the receiver's game needs to play the hit reaction (null = none).
void NetLinkSendHit(int damage, int react, int info, const HitShape* shape);
// Notifies the peer that we healed its player (our Cure reached their copy, or we used an item on
// it): `percent` of their max HP; `source` 1 = Cure, 2 = item. Sent the same way as a hit.
void NetLinkSendHeal(int percent, int source);

// Sends a raw packet to the peer (routed through the network simulator when it is enabled).
void NetLinkSendRaw(const void* data, int len);
// Party player ids are zero-based; ID 0 owns the world.
unsigned NetLinkPlayerCount();   // the places the party's tables have; how many may join is NetLinkPartyLimit
unsigned NetLinkPartyLimit();
unsigned NetLinkLowestLimit();   // the host: the smallest limit that still holds everyone in the party
const char* NetLinkWhyEnded();  // a friend whose party ended: the sentence for the ONLINE menu
unsigned NetLinkRemovableMask();  // the host: whom NetLinkRemovePlayer takes, a bit per player id
int NetLinkRemovedNotice(void* out, int size);  // the packet that tells a removed player so; its length
bool NetLinkRemovePlayer(unsigned playerId);  // the host, at any time: he goes to his title and can't come back into this party
bool NetLinkSetPartyLimit(unsigned players);  // the host, at any time; false: nothing changed
unsigned NetLinkPlayerId();
unsigned NetLinkReceivePlayerId();
// Measurement only: a world ("KH2W") datagram of the sender being read now has arrived (its sender clock); feeds the
// per-stream offset spread and the share of frames the newest sample is behind the playback clock (a 30 s log line).
void NetLinkNoteWorldArrival(std::uint32_t sentAtMs);
void NetLinkSendRawTo(unsigned playerId, const void* data, int len);
// A reliable wrapper's payload, handled as coming from `fromMember` (reliable_link.cpp): the envelope path's checks, then the module.
void NetLinkDispatchInner(const void* inner, int n, unsigned fromMember);
// Capabilities of a party member (0-5; the two-player peer is member 0), from its capability datagram (capability_rules.hpp).
// False for an out-of-range id, before that datagram arrived, and after the slot was freed or re-bound.
bool NetLinkPeerHasCap(int memberId, std::uint32_t cap);
// The last status block of a player (status_rules.hpp, kRxStatus), by player id; nullptr before the first, after the slot was
// freed or re-bound, after that game restarted, and for an id out of 0-5.
const status::PeerStatus* NetLinkPeerStatus(int memberId);
// Our own status as the sender reads it (false = a read faulted); sync_probe prints it as ps=.
bool NetLinkBuildOwnStatus(status::StatusBlock& out);
// -1 unknown, 0 full, 1 beta (capability::kEditionUnknown/Full/Beta).
int NetLinkPeerEdition(int memberId);
// The join flags' write: only while the slot is unknown, so the capability datagram wins.
void NetLinkNotePeerEdition(int memberId, int edition);
// Up to 4 hooks, called the first time a member's caps become known (the datagram's arrival).
void NetLinkRegisterCapsKnown(void (*hook)(int memberId));
void NetLinkSendHitTo(unsigned playerId, int damage, int react, int info, const HitShape* shape);
void NetLinkSendHealTo(unsigned playerId, int percent, int source);
bool NetLinkPlayerNow(unsigned playerId, PeerPose& out);
// The same with a longer limit: that player's last pose when it came within maxAgeMs (a game busy loading sends none).
// NetLinkPlayerNow (500 ms) is for where a player is right now (drawing, aiming). Whether a player is in the party at all
// (wait for it, count it, ask it) is NetLinkPlayerRecent(id, pose, kPresentPoseMs): with 500 ms a friend whose game is
// busy for a moment would be taken for gone.
constexpr unsigned kPresentPoseMs = 3000;
bool NetLinkPlayerRecent(unsigned playerId, PeerPose& out, unsigned maxAgeMs);
// In the party and in a game: one that went back to its title keeps sending, and nobody waits for its vote there.
bool NetLinkPlayerPlays(unsigned playerId);
// The other players who are in the game (not one waiting at the title), a bit per player id. A load of up to 10 s counts:
// for what a player has in our world (their Gummi ship, their double in a scene), not for waiting on them.
unsigned NetLinkPlayersInGame();
// How long that player's game takes to answer ours, in ms, evened out; -1: no answer in the last seconds.
int NetLinkPingOf(unsigned playerId);
// The newest pose datagram's motion id and frames-into-it.
// False when that player's stream is older than 500 ms.
bool NetLinkPlayerMotionTime(unsigned playerId, std::uint32_t& motion, float& time);
bool NetLinkIsHost();  // this copy's role; false until NetLinkInit has run
bool NetLinkLobbyUp();     // a link (UDP socket or Steam) is configured: the party lobby can use it
bool NetLinkPartyOnline(); // the online three-player party (the host is the hub; party_link.hpp)
unsigned NetLinkPartyMask();  // the players in the party, a bit per player id (online: those who joined)
bool NetLinkIsSteam();     // the link runs over Steam (not UDP)

// Two players on one PC (second_game.hpp): a game in the online party is a gateway for the second game on its PC.
int NetLinkGuestPort();            // our guest socket's port; 0 = none (not in an online party of 3 to 5 yet)
int NetLinkGuestPlayerId();        // the second game that joined through us: its player id (0-based), -1 = none
unsigned NetLinkPartyFreePlaces(); // free places in the online party as we know it (0 when not in one)
unsigned NetLinkKeptPlaces();      // the host: places kept for players who dropped (place_rules.hpp)
bool NetLinkIsGuest();             // this game is the second game on its PC (KH2COOP_GUEST=1)
bool NetLinkPartyFull();           // a friend: the host (or our gateway) said there is no place for us
// Crossplay (editions are NetLinkPeerEdition's: -1 unknown, 0 full, 1 beta; our own slot is EditionIsBeta()).
int NetLinkEditionOf(int playerId);   // our own id: our edition; any other id: its member's edition (two-player link: the peer is slot 0)
bool NetLinkPeerIsBeta(int playerId); // known beta only
bool NetLinkPartyHasBeta();        // any present player, us and the host included, whose edition MAY be beta (unknown counts)
bool NetLinkPartyHasKnownBeta();   // a present player known to be beta (unknown does not count)
bool NetLinkHostIsBeta();          // friend side: the host's edition (join flags, then the capability datagram); host side: ours
unsigned NetLinkFullSize();        // a friend: the size of the party that answered "full" (0: unknown)
// steam_link.cpp, for a Steam player without a place: the code its hello shows (false: not a hello), and the host's "full".
bool NetLinkReadHello(const void* data, int len, char (&code)[8]);
void NetLinkTellFull(std::uint64_t steam, const void* hello, int len);
void NetLinkTellClosed(std::uint64_t steam);  // ... and "the host left its party"
bool NetLinkHostHasOtherBuild();   // a friend: the party host said (in the last 10 s) that we run another build
bool NetLinkGuestGatewayGone();    // the second game: the first game on this PC left its party
void NetLinkGuestJoinAgain();      // the second game, after its own Leave: join through the first game again
void NetLinkGuestClosed();         // the first game: our second game's process ended: its place is free at once

// The sender's clock time (its NowMs) that playback shows right now: the newest data
// minus the playback delay, mapped onto the peer's clock. 0 until data arrives.
std::uint32_t NetLinkPlaybackSenderMs();
// The same for one player's stream (the parties of 3 to 5: each other player's clock and data), 0 until data arrives.
std::uint32_t NetLinkPlaybackSenderMsOf(unsigned playerId);
bool NetLinkPlaybackOffsetOf(unsigned playerId, std::int32_t& offsetMs);  // the smallest (our - sender) clock offset behind that player's playback target
int NetLinkInterpMs();  // playback delay: the peer's events are shown this many ms after they happen
int NetLinkHitLagMs();  // a friend: how old our pose on the host's screen was when a hit from there reaches us

// Counters for the diagnostic panel (diag_hud.cpp), as of now.
struct LinkDiag {
    bool host, steam, peerKnown;
    std::uint32_t sent, received, gaps, late;  // packets we sent; the peer's packets received in order, missing, and out of order
    int jitterMs;    // spread of the peer's packet delays (last 128 packets)
    int interpMs;    // the playback delay
    int rttMs;       // round trip of our last ping (-1 = none answered yet)
    std::uint32_t peerAgeMs;  // since the peer's last packet (0xFFFFFFFF = none yet)
    std::uint8_t peerWorld, peerRoom;
};
void NetLinkDiag(LinkDiag& out);

// Our clock; the same time stamped into outgoing packets.
std::uint32_t NetLinkNowMs();

// Milliseconds since the peer's last packet arrived (0xFFFFFFFF if none has arrived).
std::uint32_t NetLinkPeerAgeMs();
// The age the "connection lost" screen goes by: the online party's host takes its freshest friend (one friend leaving
// doesn't stop the others' game); everyone else, the same as NetLinkPeerAgeMs.
std::uint32_t NetLinkPartyAgeMs();

// Build id that both machines must share; packets from other builds are dropped.
std::uint32_t NetLinkBuild();
// The wire protocol version both machines must share (kWireProtocolVersion).
std::uint16_t NetLinkWireVersion();
// Tells the player once, in the game's own information window, that a WORLD setting could not follow the host: "Co-op settings
// differ - World Sync" (+ " and N more"). `key` is the KH2COOP_ name of the first one.
void NetLinkRaiseSettingsNotice(const char* key, int more);

// The peer's newest reported state (not the delayed playback pose); false when
// nothing has arrived in the last 0.5 s.
struct PeerPose;
bool NetLinkPeerNow(PeerPose& out);
bool NetLinkPeerRecent(PeerPose& out, unsigned maxAgeMs);  // the main peer's, NetLinkPlayerRecent's limit
// The main peer's (a friend's: the host's) world, room and the three room programs of its newest pose; false when none
// arrived in the last maxAgeMs (a friend's held fight ending drops when the host stands in another spot).
bool NetLinkPeerSpot(std::uint8_t& world, std::uint8_t& room, std::uint16_t (&programs)[3], unsigned maxAgeMs);

}  // namespace kh2coop
