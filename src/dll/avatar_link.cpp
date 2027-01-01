#include "avatar_link.hpp"
#include "reliable_link.hpp"
#include "capability_rules.hpp"
#include "link_number.hpp"
#include "status_rules.hpp"
#include "board_ride.hpp"
#include "board_ride_rules.hpp"
#include "limit_run.hpp"
#include "playback_delay.hpp"
#include "pose_flags.hpp"
#include "copy_clock.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "common.hpp"
#include "corner_map.hpp"
#include "install_check.hpp"
#include "heap_guard.hpp"
#include "latency_rules.hpp"
#include "net_sim_rules.hpp"
#include "scene_guard.hpp"
#include "crown.hpp"
#include "diag_hud.hpp"
#include "downed.hpp"
#include "mickey_sync.hpp"
#include "follow.hpp"
#include "companion_heal.hpp"
#include "fx_pool.hpp"
#include "game_over.hpp"
#include "result_sync.hpp"
#include "party_rules.hpp"
#include "room_rolls.hpp"
#include "eternal_session.hpp"
#include "party_gear.hpp"
#include "load_barrier.hpp"
#include "motion_mirror.hpp"
#include "peer_restart_rules.hpp"
#include "rejoin_rules.hpp"
#include "party_door_rules.hpp"
#include "place_rules.hpp"
#include "scene_sync.hpp"
#include "skip_sync.hpp"
#include "dialogue_sync.hpp"
#include "shared_progress.hpp"
#include "link_watch.hpp"
#include "solo_copy.hpp"
#include "party_vote.hpp"
#include "pause_sync.hpp"
#include "ally_moves.hpp"
#include "riku_hold.hpp"
#include "live_menu.hpp"
#include "ready_menu.hpp"
#include "gummi_fly.hpp"
#include "gummi_share.hpp"
#include "gummi_lobby.hpp"
#include "grab_sync.hpp"
#include "copy_keyblade.hpp"
#include "chest_sync.hpp"
#include "prologue_skip.hpp"
#include "limit_preload.hpp"
#include "limit_sync.hpp"
#include "lockon_sync.hpp"
#include "talk_vote.hpp"
#include "story_sync.hpp"
#include "session_settings.hpp"
#include "session_settings_rules.hpp"
#include "enemy_scale.hpp"
#include "name_tags.hpp"
#include "notice.hpp"
#include "companion_sync.hpp"
#include "mission_sync.hpp"
#include "shared_move.hpp"
#include "reaction_sync.hpp"
#include "world_mirror.hpp"
#include "world_sync.hpp"
#include "party_presence_rules.hpp"
#include "puppet.hpp"
#include "level_ups.hpp"
#include "ride_moves.hpp"
#include "ride_twin.hpp"
#include "grab_orphan_rules.hpp"
#include "scene_away_rules.hpp"
#include "shown_place.hpp"
#include "spawn_step.hpp"
#include "form_look.hpp"
#include "spawn_sync.hpp"
#include "stand_in.hpp"
#include "steam_link.hpp"
#include "party_save.hpp"
#include "reach_rules.hpp"
#include "packet_checks.hpp"
#include "party_link.hpp"
#include "session_cap_rules.hpp"
#include "party_players.hpp"
#include "party_lineup.hpp"
#include "character_skin.hpp"
#include "lan_find.hpp"
#include "summon_sync.hpp"
#include "hit_fx_mirror.hpp"
#include "body_fx.hpp"
#include "own_fx.hpp"
#include "stock_sync.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

bool g_hostRole = false;  // set once the role is decided; NetLinkIsHost reports it
PartyLinkConfig g_party;
unsigned g_activePeer = 1;
bool g_receiving = false;
unsigned CanonicalPeer() { return g_party.enabled ? (g_party.playerId == 0 ? 1u : 0u) : (g_hostRole ? 1u : 0u); }

// Game memory offsets (relative to the exe base unless noted).
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;            // where we are: world, room, door bytes, a pad byte, then the u16 map and the battle and event programs
constexpr std::uintptr_t kSoraStats = 0x2A23598;      // the player's HP and max HP, one i32 each
constexpr std::uintptr_t kListHead = ::kh2coop::offsets::kListHead;   // u64 pointer to the first entry of the active-entity list
constexpr std::uintptr_t kActorTransform = 0x640;       // actor field holding its transform record
constexpr std::uintptr_t kTransformPos = 0x30;          // four floats: x, y, z and a w of 1
constexpr std::uintptr_t kTransformYaw = 0x4C;        // float heading in radians
constexpr std::uintptr_t kActorMatrix = 0x40;        // actor world matrix, four rows of four floats; row 3 is where it is drawn
constexpr std::uintptr_t kActorAnimId = 0x180;       // u32 id of the running motion (0 means idle)
constexpr std::uintptr_t kActorAnimTime = 0x19C;   // float, frames since that motion started
constexpr std::uintptr_t kActorAnimBlend = 0x1A0;  // float, SetMotion cross-fade length B while it runs (the clock is then a counter from 2.0 to B), else 0
constexpr std::uintptr_t kActorAnimParked = 0x1A4; // float, the clip frame that starts when the cross-fade ends
// Which motion file the running motion is numbered in. It is 0 for motions of the player's own set and
// nonzero when the motion comes from another file (a Limit, a reaction command, Mickey's rescue).
constexpr std::uintptr_t kActorAnimBank = 0x2B8;
constexpr std::uintptr_t kTransformInAir = 0x104;    // u32, 1 while the entity is off the ground

// Message tags: the first four bytes of every datagram ("KH2" plus a letter, little endian).
constexpr std::uint32_t kAvatarTag = 0x4132484B;          // "KH2A", the pose packet
constexpr unsigned kSaveHealLogEvery = 12;           // one save-point heal log line in 12 (a minute)
constexpr std::uint32_t kHitTag = 0x4832484B;       // "KH2H", a hit on the other player's copy
constexpr std::uint32_t kHealTag = 0x5232484B;      // "KH2R", a heal for the other player (same layout as a hit)
constexpr std::uint32_t kWorldTag = 0x5732484B;     // "KH2W", handled by world_sync.cpp
constexpr std::uint32_t kFeatureTag = 0x4632484B;  // "KH2F", the settings this PC runs with
constexpr std::uint32_t kPingTag = 0x5132484B;      // "KH2Q", kind 0 is a ping and kind 1 its answer; times the round trip

// Settings handshake. Both PCs have to run the same set of co-op features or the game ends up half synced
// (for instance, with world sync off on one side the other side's enemies and companions are not mirrored).
// Every 2 seconds each side announces which of these settings are on (one bit per row, in this order) and a
// mismatch is logged. dflt is what the setting means when the ini does not mention it.
struct FeatureSwitch {
    const char* key;
    int dflt;
};
constexpr FeatureSwitch kFeatureSwitches[] = {
    {"KH2COOP_WORLD_SYNC", 1},
    {"KH2COOP_PAUSE_SYNC", 1},
    {"KH2COOP_COPY_AGGRO", 1},
    {"KH2COOP_PUPPET", 1},
    {"KH2COOP_FORWARD_HITS", 1},
    {"KH2COOP_SPAWN_SYNC", 1},
    {"KH2COOP_DOWNED", 1},
    {"KH2COOP_GAMEOVER_SYNC", 1},
    {"KH2COOP_AI_NEAREST_PLAYER", 1},
    {"KH2COOP_LOAD_BARRIER", 1},
    {"KH2COOP_DOWNED_STAY", 1},
    {"KH2COOP_SCENE_SYNC", 1},
    {"KH2COOP_SKIP_SYNC", 1},
    {"KH2COOP_MIRROR_MOTIONS", 1},
    {"KH2COOP_MISSION_SYNC", 1},
    {"KH2COOP_MICKEY_SYNC", 1},
    {"KH2COOP_SHARED_PROGRESS", 0},
    {"KH2COOP_CHEST_SYNC", 1},
    {"KH2COOP_RESULT_SYNC", 1},
    {"KH2COOP_STORY_SYNC", 1},
};
// Wire layouts below are packed with no padding: both games must agree on every byte.
#pragma pack(push, 1)
struct CapabilityDatagram {
    std::uint32_t magic; std::uint16_t version; std::uint32_t build;  // common packet header
    std::uint32_t bits;  // one bit per entry of kFeatureSwitches: that setting is on
    std::uint8_t look;   // the sender's own look (0 = Sora); their copy wears it here (character_skin.cpp)
    std::uint32_t data;  // the sender's mod-data id (install_check.cpp: its file list's hash; 0 = no list)
    // v10 tail (a v9-sized datagram stops before it: caps 0 = unknown, edition -1, nonce 0)
    std::uint32_t caps;       // capability::Cap bits this build supports
    std::uint8_t edition;     // capability::kEditionFull / kEditionBeta
    std::uint32_t linkNonce;  // the sender's reliable-link nonce (ReliableOwnNonce; 0 = none)
    std::uint32_t source;     // the sender's kSourceId (v11)
};
#pragma pack(pop)
constexpr int kFeatureV9Size = 19;  // magic 4 + version 2 + build 4 + bits 4 + look 1 + data 4: what every v10 sender still sends first
static_assert(offsetof(CapabilityDatagram, caps) == kFeatureV9Size, "the v9 base of the capability datagram");
static_assert(sizeof(CapabilityDatagram) == 32, "capability datagram: 19 + caps 4 + edition 1 + link nonce 4 + source 4");
int g_roundTripMs = -1;  // round trip of the latest ping answer, in ms (-1 = none yet)
constexpr std::uint32_t kPingOldMs = 6000;  // an answer older than this says nothing about now
struct PingOf {
    float ms = 0;
    std::uint32_t at = 0;  // when the last answer came, 0: none
} g_pingOf[kPartyPlayerCount];  // each player's, evened out for showing it
int g_hostAnswerMs = -1, g_hostShowsUsMs = 0;  // a friend: the same of the host's answer, and how late the host shows us
struct RttProbeDatagram {
    std::uint32_t magic; std::uint16_t version; std::uint32_t build;  // common packet header
    std::uint8_t kind;        // 0 = a ping, 1 = its answer
    std::uint32_t senderMs;   // the pinging PC's clock; the answer carries it back unchanged
    std::uint16_t shownMs;    // the answer: how late this game shows the pinging one
};
std::uint32_t g_ownFeatureMask = 0;                   // our own settings, one bit per kFeatureSwitches row
// Each player's last announced settings, all ones until it has announced them (one per player: with three or more, one
// shared value would flip between a matching and a differing player at every announcement).
static_assert(kPartyPlayerCount == 6, "g_peerFeatureMasks starts with one all-ones entry per player");
std::uint32_t g_peerFeatureMasks[kPartyPlayerCount] = {0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF};
// Each member's capability bits (0 = its datagram has not arrived) and edition (-1 unknown, 0 full, 1 beta). The two-player
// peer is member 0. Written by HandleFeatures, NetLinkNotePeerEdition (edition, only while unknown) and the slot resets.
std::uint32_t g_peerCaps[kPartyPlayerCount] = {};
std::int8_t g_peerEdition[kPartyPlayerCount] = {-1, -1, -1, -1, -1, -1};
constexpr int kMaxCapsHooks = 4;
void (*g_capsKnownHooks[kMaxCapsHooks])(int memberId) = {};
int g_capsKnownHookCount = 0;
bool g_capsLogged[kPartyPlayerCount] = {};
std::uint32_t g_peerNonce[kPartyPlayerCount] = {};  // the link nonce each member's game last announced
capability::UnknownTagLog g_unknownTags;
// Everything learned from the game that was in this slot.
void ForgetMemberCaps(int member) {
    if (member < 0 || member >= kPartyPlayerCount) return;
    g_peerNonce[member] = 0;
    g_peerCaps[member] = 0;
    g_peerEdition[member] = -1;
    g_capsLogged[member] = false;
}
void ForgetPeerFeatures() {
    for (auto& m : g_peerFeatureMasks) m = 0xFFFFFFFF;
    for (int i = 0; i < kPartyPlayerCount; ++i) ForgetMemberCaps(i);
}
// The settings mismatch told on screen (the game's information window, once per new mismatch; it waits until the field is
// calm). Empty = nothing to tell.
char g_settingsNotice[96] = "";
// The mixed party notice (session_cap::MixedPartyNotice), waiting for the information window like the one above.
session_cap::MixedPartyNotice g_mixedParty;
bool g_mixedNoticeWaiting = false;
// The information window's font has letters, digits, spaces and . - ! ? ' only.
constexpr char kMixedNotice[] = "A beta player is here - their game shows Riku as Sora and dual Roxas as Roxas";
constexpr char kMixedNoticeBeta[] = "A friend here has the full version - some of their looks show as Sora or Roxas";
static_assert(sizeof(kMixedNotice) <= 96 && sizeof(kMixedNoticeBeta) <= 96, "ChestSyncShowText's buffer");
constexpr std::uint16_t kSettingsNoticeIcon = 41;  // an item whose icon the window shows (party_save.cpp's notices too)
constexpr std::uint16_t kWireProtocolVersion = kLinkNumber;

// Which source this DLL was built from: the build script defines KH2COOP_BUILD_ID (a hash of src/dll). Without it, an FNV-1a
// hash of the compile date and time. For the logs only: what two games must share is link_number.hpp's number.
constexpr std::uint32_t MakeSourceId() {
#ifdef KH2COOP_BUILD_ID
    return KH2COOP_BUILD_ID;
#else
    constexpr const char* stamp = __DATE__ " " __TIME__;
    std::uint32_t h = 2166136261u;
    for (std::size_t i = 0; stamp[i] != '\0'; ++i) h = (h ^ static_cast<std::uint8_t>(stamp[i])) * 16777619u;
    return h;
#endif
}
constexpr std::uint32_t kSourceId = MakeSourceId();
constexpr std::uint32_t kThisBuild = kLinkId;

// Values for PoseDatagram::flags. kFlagOtherBank says the motion id is numbered in another motion file (see
// kActorAnimBank): the same number in the player's own set would be a different motion.
enum : std::uint8_t {
    kFlagActor = 1,
    kFlagAir = 2,
    kFlagDowned = 4,
    kFlagOtherBank = 8,
    kFlagGetUp = 16,
    kFlagCaptured = 32,
    kFlagCannotStep = 64,  // in a menu, tutorial window or story scene (follow.cpp's wait for the host's step)
    kFlagScene = 128,  // the host's game is in a story scene
};

#pragma pack(push, 1)
struct PoseDatagram {
    std::uint32_t magic; std::uint16_t version; std::uint32_t build;  // common packet header
    std::uint32_t seq;  // per-sender counter, used to spot gaps and reordering
    std::uint32_t senderMs;  // the sender's clock (NowMs)
    std::uint8_t world;
    std::uint8_t room;
    std::uint8_t door;
    std::uint8_t flags;
    float pos[3];               // x, y, z
    float angle;                // heading, radians
    std::uint32_t motion;       // id of the running motion
    float motionTime;           // frames into that motion
    std::int32_t hp;
    std::int32_t maxHp;
    std::uint16_t programs[3];  // the room's loaded map / battle / event programs (a room's event and boss versions differ)
    std::uint16_t body;         // object id of the sender's player body (0x54 Sora, 0x602 the die; stand_in.cpp)
    std::uint8_t form;          // the form byte at exe+0x9ACDD4 (Drive Forms; stays 0 for the die)
    std::int32_t mp;            // Sora's MP and max MP (stat slot +0x180 / +0x184), for the party gauge in the other games
    std::int32_t maxMp;
    std::uint16_t keyblade;     // Sora's equipped Keyblade (item id, save +0x24F0); the copies wear it (copy_keyblade.cpp)
    std::uint16_t formBlades[6];  // the Drive Forms' Keyblades, forms 1-6 with Valor first (the u16 at +0 of each form
                                  // Wire v10: a tail the v9 base (85 bytes) does not have.
    float vel[3];               // our Sora's velocity in game units per second (own last two positions; see UpdateOwnVelocity)
    std::uint16_t poseSeq;      // per-sender 16-bit counter, wraps (diagnosis; the 32-bit seq still drives the restart rule)
    std::uint8_t grounded;      // bit 0 on the ground (the inverse of kFlagAir), bit 1 riding a skateboard, bit 2 an event runs
                                // (board_ride_rules.hpp)
};
static_assert(sizeof(PoseDatagram) == 100, "the avatar packet's wire size (both games must agree)");
struct HitMsg {
    std::uint32_t magic; std::uint16_t version; std::uint32_t build;  // the header every packet starts with
    std::uint32_t serial;  // counts up per sender; the receiver drops repeats
    std::int32_t amount, source;
    std::int32_t info;  // details of the hit for the receiver's own rules (puppet.cpp ApplyOwnSoraHitRules); 0 for heals
    HitShape shape;     // what the receiver's reaction needs (puppet.cpp); zero for heals
};
#pragma pack(pop)

constexpr int kHitSendCopies = 3;  // how many times a hit or heal datagram is sent

SOCKET g_udpSocket = INVALID_SOCKET;  // the plain UDP link
sockaddr_in g_peerAddress {};             // where datagrams for the peer go
bool g_peerAddrKnown = false;   // stays false while a host is still waiting to learn where its friend is
bool g_adoptPeer = false;   // KH2COOP_PEER=auto: adopt the sender of the first valid packets as the partner
std::uint32_t g_hitCounter = 0, g_avatarSeq = 0;
// Pose v2: the poseSeq counter and the own-velocity history (copy independent: our own last two positions and their times).
std::uint16_t g_poseSeq = 0;
bool g_velHave = false;
float g_velPrev[3] = {};
std::uint32_t g_velPrevMs = 0, g_velLogMs = 0;
std::uint8_t g_velPrevWorld = 0, g_velPrevRoom = 0;
float g_b98[3] = {};  // actor+0xB98 as CaptureActor read it (logged next to the delta velocity; not sent)
std::uint64_t g_frameCount = 0;
unsigned g_featureSends = 0;  // since co-op came on: the first ones go out fast (the look must beat the first room)
bool g_buildMismatchLogged = false;  // the build mismatch has been logged
bool g_debugCmds = false;  // KH2COOP_DEBUG=1: obey the test commands sent from this PC
bool g_useSteam = false;  // PEER=steam...: datagrams travel through Steam (steam_link.cpp), not the UDP socket
int g_boundPort = 0;   // the UDP socket's port (the answer to a network party search names it)

bool HasOpenLink() { return g_useSteam || g_udpSocket != INVALID_SOCKET; }

// The role at run time: every co-op module is set up once at startup; a role comes from
// KH2COOP_PEER at launch, or later from the title's ONLINE menu (NetLinkStart). With no role the modules are a host's
// with nobody linked (the state of a host before a friend joins), the link is closed and the party lobby is off.
bool g_modulesReady = false;
bool g_hasRole = false;
char g_bindIp[32] = "0.0.0.0";  // where a UDP socket listens (KH2COOP_BIND, else every interface)
constexpr std::uint32_t kLobbyMagic = 0x3B32484B;  // "KH2;": the party's lobby packets (party_save.cpp), also at the title
ULONGLONG g_lobbyArrivalMs = 0;
bool g_lobbySeen = false;

// ---- The online party (the host's KH2COOP_PLAYERS=3 to 5): the host is the hub ----
// Each friend talks to the host only (a home router lets packets in on the host's port, not on each friend's); the
// host passes an envelope for another friend on as it came. A friend joins with "KH2+" hellos, every 2 s while it
// stays; the host answers each with a welcome: the friend's player id (the one it had, else the one it asks for, else
// the first free one), the party's size and who is in it. Only the host chooses the party: a friend's game starts as in
// two-player co-op and says hello all the same (a two-player host ignores it); the first welcome switches it over.
constexpr std::uint32_t kJoinMagic = 0x2B32484B;  // "KH2+"
// kJoinGone: a gateway tells its second game (below) that it left its party (the second game asks again later).
// kJoinClosed: the party host left its party at the title; each friend leaves too, so it can join the next one.
// kJoinRemoved: the host removed this friend: his game goes to the title and leaves. It answers his later hellos too.
// kJoinCode: a two-player Steam host's answer to its friend's hello, for the code in it (a party's welcome has it too).
enum : std::uint8_t { kJoinHello = 0, kJoinWelcome = 1, kJoinFull = 2, kJoinGone = 3, kJoinOtherBuild = 4, kJoinClosed = 5, kJoinCode = 6, kJoinRemoved = 7 };
constexpr std::uint8_t kJoinViaGateway = 1;  // flags: a hello a gateway passed on for the second game on its PC
constexpr std::uint8_t kJoinFlagBeta = 2;    // flags: the sender plays the beta build (the edition is on every join packet)
static_assert(kJoinFlagBeta == capability::kJoinFlagBetaBit, "one edition bit");
// flags of a welcome, the bits from 8 up: capability::MemberBetaBit, the friends known to play the beta
static_assert(capability::MemberBetaBit(1) > kJoinFlagBeta && kPartyPlayerCount <= 6, "a free flag bit per friend");
static const char* EditionText() { return EditionIsBeta() ? "beta" : "full"; }  // the log lines
// Every join packet carries our edition: the flags of a packet are built through this.
static std::uint8_t JoinFlags(std::uint8_t extra) { return static_cast<std::uint8_t>(extra | (EditionIsBeta() ? kJoinFlagBeta : 0)); }
#pragma pack(push, 1)
struct JoinPacket {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint32_t build;
    std::uint8_t kind;
    std::uint8_t id;    // hello: the player id asked for (0: any); welcome: the friend's
    std::uint8_t mask;  // welcome: the players in the party, a bit per player id
    std::uint8_t count; // welcome: the party's size (3 to 5)
    std::uint32_t nonce;  // 0: the sender's own; else a second game's (its hello, and every answer to it, carry it)
    std::uint8_t flags;   // kJoinViaGateway, kJoinFlagBeta, kJoinCapMixed, capability::MemberBetaBit
    // Over Steam: a hello shows the party's code (it lets a player in who is no Steam friend, steam_link.cpp), and the host
    // tells it to who it let in. Builds before it know the packet without this end.
    char code[7];
};
#pragma pack(pop)
constexpr int kJoinBase = static_cast<int>(offsetof(JoinPacket, code));
// A join packet of this build or an older one (a host tells that one it runs another version).
bool ReadJoin(const void* data, int n, JoinPacket& j) {
    if (n != kJoinBase && n != static_cast<int>(sizeof(j))) return false;
    j = JoinPacket {};
    std::memcpy(&j, data, static_cast<std::size_t>(n));
    j.code[sizeof(j.code) - 1] = 0;
    return j.magic == kJoinMagic;
}
struct Member {  // where a player's game is (a friend's game knows the host's only: member 0)
    bool bound = false;
    sockaddr_in addr {};
    std::uint64_t steam = 0;
    ULONGLONG heardMs = 0;
    // A second game on a member's PC (second_game.cpp) that joined through that member's game (its gateway): its
    // packets come from the gateway's address / Steam ID, so it is told apart by its own player id and nonce.
    bool guest = false;
    bool local = false;       // the host's own second game: on our guest socket (loopback), not on Steam / the network
    std::uint8_t via = 0;     // a guest: its gateway's player id (0: the host itself)
    std::uint32_t nonce = 0;  // a guest: its game's nonce
    // Bumped whenever the slot is bound to a new player or freed: a datagram the lag simulator held back for the
    // old player must not reach the next one (net_sim::ShouldRelease).
    std::uint32_t generation = 0;
};
Member g_members[kPartyPlayerCount];
// Each player's last status block (status_rules.hpp), by player id; a slot is empty until its first block, after the slot is
// freed or re-bound, and after the player's game restarted.
status::PeerStatus g_peerStatus[kPartyPlayerCount] = {};
bool g_peerStatusHave[kPartyPlayerCount] = {};
std::uint16_t g_statusNewest[kPartyPlayerCount] = {};
bool g_statusNewestHave[kPartyPlayerCount] = {};
void ForgetMemberStatus(int member) {
    if (member < 0 || member >= kPartyPlayerCount) return;
    g_peerStatus[member] = status::PeerStatus {};
    g_peerStatusHave[member] = false;
    g_statusNewest[member] = 0;
    g_statusNewestHave[member] = false;
}
// The slot is free again; the generation moves on so held-back datagrams for the old player are dropped.
void FreeMember(Member& m) {
    const std::uint32_t next = m.generation + 1;
    m = Member {};
    m.generation = next;
    const std::ptrdiff_t at = &m - g_members;
    if (at >= 0 && at < kPartyPlayerCount) {
        ReliableForgetMember(static_cast<int>(at));
        ForgetMemberCaps(static_cast<int>(at));
        ForgetMemberStatus(static_cast<int>(at));
    }
}
// The slot now belongs to `who` (a new player).
void BindMember(Member& m, const Member& who) {
    const std::uint32_t next = m.generation + 1;
    m = who;
    m.generation = next;
    const std::ptrdiff_t at = &m - g_members;
    if (at >= 0 && at < kPartyPlayerCount) {
        ReliableForgetMember(static_cast<int>(at));
        ForgetMemberCaps(static_cast<int>(at));
        ForgetMemberStatus(static_cast<int>(at));
        SessionSettingsSendTo(static_cast<int>(at));  // fallback: silent while the new occupant's caps are unknown (the caps hook sends)
    }
}
constexpr ULONGLONG kMemberSilentMs = places::kGoneMs;  // a friend this quiet is out of the game (place_rules.hpp)

// ---- The second game on this PC (two players on one PC) ----
// A game in the online party (the host, or a friend the host welcomed) is a GATEWAY: it listens on a loopback-only
// "guest socket" for the second game on its PC (the GUEST, started by second_game.cpp with KH2COOP_VIA). The guest is a
// plain network friend whose "host" is that socket; it never uses Steam (both games are one Steam account). A friend
// gateway passes the guest's hellos to the host (with its nonce and kJoinViaGateway) and its envelopes both ways as they
// came; the host binds the guest's player id to the gateway's Steam ID / address. The host's own guest is a member on
// the guest socket. Envelopes between a gateway and its guest stay on this PC.
constexpr int kGuestFirstPort = 27721, kGuestPorts = 8;  // not 27701-27708 (the network link, lan_find) nor 2781x (vpads)
SOCKET g_guestSock = INVALID_SOCKET;
int g_guestPort = 0;
struct Guest {  // a friend gateway's second game (the host keeps its own in g_members)
    bool bound = false, welcomed = false;
    sockaddr_in addr {};
    std::uint32_t nonce = 0;
    std::uint8_t id = 0;
    ULONGLONG heardMs = 0;
} g_guest;
// Bumped whenever g_guest is forgotten: a datagram the lag simulator held back for the old second game must not reach
// the next one (QueuedStillValid). g_peerGeneration does the same for the unbound peer (a join answer, the two-player link).
std::uint32_t g_guestGeneration = 0, g_peerGeneration = 0;
void ForgetGuest() {
    ++g_guestGeneration;
    g_guest = Guest {};
}
bool g_isGuest = false;       // this game is the second game on its PC (KH2COOP_GUEST=1)
char g_via[64] = {};          // a guest: its gateway's guest socket (KH2COOP_VIA)
bool g_guestAuto = true;      // a guest: join through the gateway by itself at the title (off after its own Leave)
ULONGLONG g_viaTryMs = 0;
std::uint32_t g_nonce = 0;    // a guest: this game's nonce
bool g_gatewayGone = false;   // a guest: the gateway said it left its party (kJoinGone)
ULONGLONG g_spoofLogMs = 0;
bool g_joined = false;         // a friend: the host welcomed us (our player id is settled)
std::uint8_t g_partyMask = 0;  // a friend: the players in the party, as the host last said
ULONGLONG g_helloMs = 0;
bool g_partyFull = false;      // a friend: the host said its party is full
unsigned g_fullSize = 0;       // a friend: that party's size
ULONGLONG g_otherBuildAtMs = 0;    // a friend: when the host last said we run another build (kJoinOtherBuild)
ULONGLONG g_otherBuildToldMs = 0;  // the host: when we last told a friend of another build so
bool g_hostClosed = false;     // a friend: our host said it left its party (kJoinClosed); we leave at the title
ULONGLONG g_hostClosedMs = 0;  // when it said so: a welcome from its next party, well after, keeps us in that one
// A welcome sent before the host's Leave can arrive after its kJoinClosed (a reordered datagram); the host's next party
// takes seconds to set up at the title, so only a welcome this much later is one from the new party.
constexpr ULONGLONG kClosedWelcomeMs = 1500;
int g_debugRehostPlayers = 0, g_debugRehostPort = 0;  // debug partyrehost: host again at the title (DebugRehostStep)
bool g_probeParty = false;     // a friend: says hello in two-player co-op too, and joins a party host's party
std::uint8_t g_wantId = 0;     // a friend: the player id it asks for (KH2COOP_PLAYER_ID; 0 = any)
ULONGLONG g_refusedLogMs = 0;  // the host: when "the party is full" was last logged

bool PartyOnline() { return g_party.enabled; }
std::uint8_t AllPlayers() { return static_cast<std::uint8_t>((1u << g_party.count) - 1); }

// "P1, P2 and P3": the players in a party mask, for the log.
const char* MaskText(std::uint8_t mask) {
    static char text[48];
    int n = 0, left = 0;
    for (unsigned id = 0; id < kPartyPlayerCount; ++id) left += (mask >> id) & 1;
    text[0] = 0;
    for (unsigned id = 0; id < kPartyPlayerCount; ++id) {
        if (!((mask >> id) & 1)) continue;
        --left;
        n += std::snprintf(text + n, sizeof(text) - n, "P%u%s", id + 1, left > 1 ? ", " : left == 1 ? " and " : "");
    }
    return text;
}

// The online host: a friend is there (heard within kMemberSilentMs); a second game only while its gateway is too.
bool MemberAlive(unsigned id) {
    if (id == 0 || id >= kPartyPlayerCount) return id == 0;
    const Member& m = g_members[id];
    if (!m.bound || GetTickCount64() - m.heardMs > kMemberSilentMs) return false;
    if (!m.guest || m.local || m.via == 0) return true;
    const Member& gate = g_members[m.via];
    return m.via < kPartyPlayerCount && gate.bound && !gate.guest && GetTickCount64() - gate.heardMs <= kMemberSilentMs;
}

// The online host: who has place `id` (place_rules.hpp). A friend's second game goes with its first game, so it is
// as quiet as the quieter of the two.
places::Place PlaceOf(unsigned id) {
    const Member& m = g_members[id];
    ULONGLONG heard = m.heardMs;
    if (m.guest && !m.local && m.via != 0 && m.via < kPartyPlayerCount)
        heard = (std::min)(heard, g_members[m.via].bound ? g_members[m.via].heardMs : 0);
    return places::Of(m.bound, heard, GetTickCount64());
}

// The players in the party, a bit per player id: the online host's friends who are there.
std::uint8_t PartyMask() {
    if (!PartyOnline()) return 3;
    if (g_party.playerId != 0) return g_joined ? g_partyMask : 0;
    std::uint8_t mask = 1;
    for (unsigned id = 1; id < g_party.count; ++id)
        if (MemberAlive(id)) mask |= 1u << id;
    return mask;
}

bool HasPeerAddress() {
    if (PartyOnline()) return (PartyMask() & ~(1u << g_party.playerId)) != 0;
    return g_useSteam ? SteamPartyHasPeer() : g_peerAddrKnown;
}

bool SameAddress(const sockaddr_in& a, const sockaddr_in& b) {
    return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port;
}

// Where a datagram goes (the lag simulator keeps burst state per target: members 0-5, guest 6, peer 7).
enum class WireTarget : std::uint8_t { Member, Guest, Peer };
void WireOut(WireTarget kind, unsigned member, const sockaddr_in* addr, const void* data, int len, std::uint64_t steam = 0);

// To the second game on this PC (the guest socket).
void SendGuestSocket(const sockaddr_in& to, const void* data, int len) { WireOut(WireTarget::Guest, 0, &to, data, len); }

// To a party member by its slot: resolved again when the datagram goes out (the slot's generation guards a held-back one).
void SendWireMember(unsigned id, const void* data, int len) {
    if (id >= kPartyPlayerCount || !g_members[id].bound) return;
    WireOut(WireTarget::Member, id, nullptr, data, len);
}

// To someone who is not in the party (yet): a join answer, to its own address / Steam ID.
void SendWirePeer(const Member& who, const void* data, int len) {
    if (!who.bound) return;
    if (who.local) WireOut(WireTarget::Guest, 0, &who.addr, data, len);
    else WireOut(WireTarget::Peer, 0, &who.addr, data, len, who.steam);
}

// The member's packets come from here: its Steam ID or address, or (the host's second game) the guest socket. A second
// game behind a friend shares its gateway's, so this alone accepts the gateway speaking for its guest's player id.
bool SameTransport(const Member& m, const sockaddr_in& from, std::uint64_t steam, bool viaGuest) {
    if (!m.bound || m.local != viaGuest) return false;
    if (m.local) return SameAddress(m.addr, from);
    return g_useSteam ? m.steam == steam : SameAddress(m.addr, from);
}

// The same game as this member (the "same friend again" test): never a second game, which shares its gateway's source.
bool SameSource(const Member& m, const sockaddr_in& from, std::uint64_t steam) {
    return !m.guest && SameTransport(m, from, steam, false);
}

// Milliseconds from the high-resolution counter, cut to 32 bits. GetTickCount64 only moves about once per game frame
// (15.6 ms), which makes the copy stutter.
std::uint32_t NowMs() {
    static const double kMillisPerCounterTick = [] {
        LARGE_INTEGER hz;
        QueryPerformanceFrequency(&hz);
        return 1000.0 / static_cast<double>(hz.QuadPart);
    }();
    LARGE_INTEGER ticks;
    QueryPerformanceCounter(&ticks);
    const double ms = static_cast<double>(ticks.QuadPart) * kMillisPerCounterTick;
    return static_cast<std::uint32_t>(static_cast<std::uint64_t>(ms));
}

// ---- Packet delay simulator, enabled by KH2COOP_NET_SIM=<latency ms>,<jitter ms>,<loss percent>[,<burst>] ----
// Sits at the wire (WireOut / WireOutNow): every datagram we send, to each destination separately, relay hops and join
// packets included, is lost, held back or reordered like a Wi-Fi link. Inactive unless the setting is present.
constexpr int kSimTargets = 8;  // members 0-5, the guest socket (6), the unbound peer (7)
struct DelayedDatagram {
    char data[1400];  // the datagram, copied
    int len;
    std::uint32_t sendAt;  // NowMs() value at which it goes out
    WireTarget kind;
    unsigned member;
    std::uint32_t generation;  // the member slot's generation when it was queued
    bool hasAddr;
    sockaddr_in addr;
    std::uint64_t steam;
};
constexpr int kDelayQueueSize = 1024;  // the host's fan-out grows with the party: (players - 1)^2 envelopes per broadcast
DelayedDatagram g_delayQueue[kDelayQueueSize];
int g_delayCount = 0;                                    // entries in use
net_sim::Config g_simCfg;
net_sim::Rng g_simRng(1);
net_sim::Link g_simLink[kSimTargets];
std::uint32_t g_simSent[kSimTargets] = {}, g_simLost[kSimTargets] = {};
std::uint32_t g_simLogMs = 0;
bool g_netSimOn = false;
std::uint32_t g_delayDropped = 0;
std::uint32_t g_delayFull = 0;  // simulator: packets lost because its queue was full (a six-player host's fan-out)

// The only place that puts a datagram on the game socket, the guest socket or Steam.
void WireOutNow(WireTarget kind, unsigned member, const sockaddr_in* addr, const void* data, int len, std::uint64_t steam = 0) {
    if (kind == WireTarget::Member) {
        if (member >= kPartyPlayerCount) return;
        const Member& m = g_members[member];
        if (!m.bound) return;
        if (m.local) WireOutNow(WireTarget::Guest, 0, &m.addr, data, len);  // the host's own second game
        else if (g_useSteam) SteamPartySendTo(m.steam, data, len);  // a second game behind a friend: its gateway's Steam ID
        else sendto(g_udpSocket, static_cast<const char*>(data), len, 0, reinterpret_cast<const sockaddr*>(&m.addr), sizeof(m.addr));
        return;
    }
    if (kind == WireTarget::Guest) {
        if (g_guestSock == INVALID_SOCKET || !addr) return;
        sendto(g_guestSock, static_cast<const char*>(data), len, 0, reinterpret_cast<const sockaddr*>(addr), sizeof(*addr));
        return;
    }
    if (!addr) {  // the two-player link on Steam
        SteamPartySend(data, len);
        return;
    }
    if (g_useSteam) SteamPartySendTo(steam, data, len);
    else sendto(g_udpSocket, static_cast<const char*>(data), len, 0, reinterpret_cast<const sockaddr*>(addr), sizeof(*addr));
}

// Sends a datagram, or (simulator on) loses it or holds it back until its due time.
void WireOut(WireTarget kind, unsigned member, const sockaddr_in* addr, const void* data, int len, std::uint64_t steam) {
    if (kind == WireTarget::Member && (member >= kPartyPlayerCount || !g_members[member].bound)) return;
    if (!g_netSimOn) {
        WireOutNow(kind, member, addr, data, len, steam);
        return;
    }
    const unsigned target = kind == WireTarget::Member ? member : kind == WireTarget::Guest ? 6u : 7u;
    ++g_simSent[target];
    if (net_sim::Lose(g_simCfg, g_simLink[target], g_simRng)) {
        ++g_simLost[target];
        ++g_delayDropped;
        return;
    }
    if (g_delayCount == kDelayQueueSize || len > static_cast<int>(sizeof(DelayedDatagram::data))) {
        if (g_delayCount == kDelayQueueSize && (g_delayFull++ % 100) == 0)
            LogLine("avatar link: simulator queue full (%d): %u packets lost to it so far", kDelayQueueSize, g_delayFull);
        ++g_simLost[target];
        return;
    }
    DelayedDatagram& queued = g_delayQueue[g_delayCount++];
    queued.sendAt = net_sim::DueAt(g_simCfg, g_simRng, NowMs());
    queued.len = len;
    queued.kind = kind;
    queued.member = member;
    queued.generation = kind == WireTarget::Member ? g_members[member].generation
                        : kind == WireTarget::Guest ? g_guestGeneration : g_peerGeneration;
    queued.hasAddr = addr != nullptr;
    if (addr) queued.addr = *addr;
    queued.steam = steam;
    std::memcpy(queued.data, data, len);
}

// Frames one datagram for party member `id` and puts it on the wire that reaches that member: a friend sends
// everything to the host, the host sends to each friend.
void SendToPartyMember(unsigned id, const void* data, int len) {
    std::uint8_t packet[kPartyMaxDatagram] {};
    std::size_t size = 0;
    const std::uint8_t member = static_cast<std::uint8_t>(id);
    if (!(PartyMask() & (1u << id))) return;
    if (!PartyLinkBuildDatagram(g_party, member, data, len, packet, sizeof(packet), size)) return;
    const bool secondGameHere = g_party.playerId != 0 && g_guest.welcomed && id == g_guest.id;
    if (secondGameHere) {
        SendGuestSocket(g_guest.addr, packet, static_cast<int>(size));
        return;
    }
    SendWireMember(g_party.playerId == 0 ? id : 0, packet, static_cast<int>(size));
}

void SendNowTo(unsigned recipient, const void* data, int len) {
    if (!g_party.enabled) {
        WireOut(WireTarget::Peer, 0, g_useSteam ? nullptr : &g_peerAddress, data, len);
        return;
    }
    for (unsigned id = 0; id < kPartyPlayerCount; ++id) {
        const bool addressed = recipient == kPartyBroadcast || recipient == id;
        if (id == g_party.playerId || !addressed) continue;
        SendToPartyMember(id, data, len);
    }
}

void SendTo(unsigned recipient, const void* data, int len) {
    if (!HasPeerAddress()) return;
    SendNowTo(recipient, data, len);  // the simulator, when on, sits below this at the wire
}
void BroadcastDatagram(const void* data, int len) { SendTo(kPartyBroadcast, data, len); }

// A held-back datagram may go out only to the same destination it was queued for: the same party member (slot not
// freed and re-taken), the same second game on this PC (g_guest not forgotten), the same unbound peer (session not ended).
bool QueuedStillValid(const DelayedDatagram& d) {
    if (d.kind == WireTarget::Member)
        return d.member < kPartyPlayerCount && net_sim::ShouldRelease(d.generation, g_members[d.member].generation, g_members[d.member].bound);
    return net_sim::ShouldRelease(d.generation, d.kind == WireTarget::Guest ? g_guestGeneration : g_peerGeneration, true);
}

// Sends every queued packet whose time has come. A sent entry is replaced by the last one (jitter reorders anyway),
// so the same slot is looked at again. A packet for a party slot that was freed or re-taken meanwhile is dropped.
void ReleaseDueSimDatagrams() {
    const std::uint32_t now = NowMs();
    int i = 0;
    while (i < g_delayCount) {
        DelayedDatagram& d = g_delayQueue[i];
        if (static_cast<std::int32_t>(now - d.sendAt) < 0) {
            ++i;
            continue;
        }
        const bool go = QueuedStillValid(d);
        if (go) WireOutNow(d.kind, d.member, d.hasAddr ? &d.addr : nullptr, d.data, d.len, d.steam);
        g_delayQueue[i] = g_delayQueue[--g_delayCount];
    }
    if (static_cast<std::int32_t>(now - g_simLogMs) >= 10000) {
        g_simLogMs = now;
        char text[400];
        int n = std::snprintf(text, sizeof(text), "avatar link: simulator per link:");
        for (unsigned t = 0; t < kSimTargets && n > 0 && n < static_cast<int>(sizeof(text)) - 60; ++t) {
            if (!g_simSent[t]) continue;
            char name[8];
            if (t < 6) std::snprintf(name, sizeof(name), "P%u", t + 1);
            else std::snprintf(name, sizeof(name), "%s", t == 6 ? "guest" : "peer");
            n += std::snprintf(text + n, sizeof(text) - n, " %s sent %u lost %u (%.1f%%),", name, g_simSent[t], g_simLost[t],
                               100.0 * g_simLost[t] / g_simSent[t]);
        }
        if (n > 0 && text[n - 1] == ',') text[n - 1] = 0;
        LogLine("%s", text);
    }
}

// A socket is about to close (or a session ends): its queued datagrams (leave / closed / gone notices) go out now, with
// no delay (they passed the loss roll when queued), then the entries for that socket are dropped. Nothing stays queued
// for a socket that is gone or replayed to a stale address in a new link. Does nothing when the simulator is off.
// guestSide: the guest socket's entries (kind Guest, a member that is the host's second game); else every other entry.
void FlushSimQueueFor(bool guestSide) {
    int i = 0;
    while (i < g_delayCount) {
        const DelayedDatagram& d = g_delayQueue[i];
        const bool onGuest = d.kind == WireTarget::Guest ||
                             (d.kind == WireTarget::Member && d.member < kPartyPlayerCount && g_members[d.member].local);
        if (onGuest != guestSide) {
            ++i;
            continue;
        }
        const bool go = QueuedStillValid(d);
        if (go) WireOutNow(d.kind, d.member, d.hasAddr ? &d.addr : nullptr, d.data, d.len, d.steam);
        g_delayQueue[i] = g_delayQueue[--g_delayCount];
    }
}

// ---- Receiving: recent poses of the peer, shown a little behind real time ----
// Drawing the peer a little in the past lets playback blend between two received poses rather than jump to each new
// one (packets over Wi-Fi arrive in clumps). How much is measured for each sender (playback_delay.hpp);
// KH2COOP_INTERP_MS=N fixes it at N ms, 0 shows the newest pose directly.
struct PoseSample {
    std::uint32_t senderMs;  // the sender's clock when the pose was taken
    PoseDatagram p;          // the pose as received
};
constexpr int kPoseHistory = 64;
int g_ourFrameMs = 0;  // how long our last frame took
int g_playbackDelayMs = -1;  // fixed by KH2COOP_INTERP_MS; -1 = measured

struct PeerView {
    PoseDatagram last {};  // newest pose by sequence number
    bool started = false;  // at least one packet has been counted
    std::uint32_t lastSeq = 0, received = 0, lost = 0;
    std::uint32_t late = 0;  // came after a newer packet; playback still uses it
};
// A separate interpolation history and hit window for each actual sender.
// Alternating two peers through a singleton would move one puppet between them.
struct PeerStream {
    PoseSample history[kPoseHistory]{};
    int historyCount=0;
    std::int32_t offsets[128]{};
    int offsetCount=0, offsetNext=0;
    std::uint32_t lastArrivalMs=0, hitSeenMax=0;
    std::uint64_t hitSeenWindow=0;
    PeerView remote;
    // The world ("KH2W") stream of this sender, measured only: its own offset ring, the newest
    // sample's sender clock, and how often that sample was behind the playback clock (once per frame).
    std::int32_t worldOffsets[128]{};
    int worldOffsetCount=0, worldOffsetNext=0;
    std::uint32_t worldNewestSentMs=0, worldLastArrivalMs=0, worldPackets=0, worldPacketsAtLine=0;
    bool worldSeen=false;
    latency::StarveWindow worldStarve;
    playback_delay::Delay delay;
    std::uint32_t newestSentMs = 0;
    int DelayMs() const { return g_playbackDelayMs >= 0 ? g_playbackDelayMs : static_cast<int>(delay.ms); }
};
PeerStream g_streams[kPartyPlayerCount];
PeerStream& Stream() { return g_streams[g_activePeer]; }

// One volatile load from the game's memory.
template <typename T>
T Read(std::uintptr_t address) {
    const volatile T* source = reinterpret_cast<const volatile T*>(address);
    return *source;
}

// The part of the packet that is read in every room: where we are, HP/MP and the equipped Keyblades.
void CaptureStatus(PoseDatagram& p, std::uintptr_t exe) {
    // The game keeps the last room in NOW after a quit to the title; the others must see that we are in no world.
    p.world = GameAtTitle() ? std::uint8_t{0xFF} : Read<std::uint8_t>(exe + kNow);
    p.room = Read<std::uint8_t>(exe + kNow + 1);
    p.door = Read<std::uint8_t>(exe + kNow + 2);
    for (int i = 0; i < 3; ++i) p.programs[i] = Read<std::uint16_t>(exe + kNow + 4 + 2 * i);
    p.hp = Read<std::int32_t>(exe + kSoraStats);
    p.maxHp = Read<std::int32_t>(exe + kSoraStats + 4);
    p.mp = Read<std::int32_t>(exe + kSoraStats + 0x180);
    p.maxMp = Read<std::int32_t>(exe + kSoraStats + 0x184);
    const std::uintptr_t soraRecord = exe + 0x9A98B0;  // Sora's record in the save
    p.keyblade = Read<std::uint16_t>(soraRecord + 0x24F0);  // the equipped weapon comes first
    for (int f = 0; f < 6; ++f) p.formBlades[f] = Read<std::uint16_t>(soraRecord + 0x32F4 + 0x38 * f);
}

// KH2COOP_COPY_BLEND (default 1; 0 = the raw actor clock on the wire, no cross-fade on the copies).
// Counters only inside the capture (it runs under a fault guard); the log line comes from SnapshotOwnPose.
int g_blendWire = -1;
unsigned g_blendWireSent = 0;
float g_blendWireLast[4] = {};  // raw clock, blend, timeline, motion of the last timeline that differed from the raw clock
bool g_blendWireNote = false;
bool BlendWireOn() {
    if (g_blendWire < 0) g_blendWire = SettingInt("KH2COOP_COPY_BLEND", 1) == 0 ? 0 : 1;
    return g_blendWire == 1;
}

// What the actor is doing: place, facing, motion, body, form and the state flags.
void CaptureActor(PoseDatagram& p, std::uintptr_t exe, std::uintptr_t actor) {
    const std::uintptr_t entity = actor + kActorTransform;
    for (int i = 0; i < 3; ++i) p.pos[i] = Read<float>(entity + kTransformPos + 4 * i);
    p.angle = Read<float>(entity + kTransformYaw);
    p.motion = Read<std::uint32_t>(actor + kActorAnimId);
    p.motionTime = Read<float>(actor + kActorAnimTime);
    if (BlendWireOn()) {  // one continuous clip timeline, negative during the cross-fade (copy_clock.hpp ClipTimeline)
        const float blend = Read<float>(actor + kActorAnimBlend);
        const float timeline = copy_clock::ClipTimeline(p.motionTime, blend, Read<float>(actor + kActorAnimParked));
        if (timeline != p.motionTime) {
            ++g_blendWireSent;
            g_blendWireLast[0] = p.motionTime;
            g_blendWireLast[1] = blend;
            g_blendWireLast[2] = timeline;
            g_blendWireLast[3] = static_cast<float>(p.motion);
            g_blendWireNote = true;
        }
        p.motionTime = timeline;
    }
    const std::uintptr_t objectRow = Read<std::uintptr_t>(actor + 0x918);  // object table row: its first u32 is the object id
    p.body = IsObjectEntry(objectRow) ? static_cast<std::uint16_t>(Read<std::uint32_t>(objectRow)) : 0;
    p.form = Read<std::uint8_t>(exe + 0x9ACDD4);

    unsigned flags = kFlagActor;
    // Bit 0 only: a friend's own Sora can keep junk above it, which would read 'airborne' on the ground, and a copy that
    // cannot play a motion would fall back to Fall instead of Idle.
    if (pose_flags::Airborne(Read<std::uint32_t>(entity + kTransformInAir))) flags |= kFlagAir;
    if (KnockDownIsLying()) flags |= kFlagDowned;
    if ((KnockDownIsDown() && !KnockDownIsLying()) || KnockDownTinkerBellComes()) flags |= kFlagGetUp;
    if (Read<std::uintptr_t>(actor + kActorAnimBank)) flags |= kFlagOtherBank;
    if (SubstituteWeAreCaptured()) flags |= kFlagCaptured;
    if (FollowGameCannotStep()) flags |= kFlagCannotStep;
    if (NetLinkIsHost() && Read<std::int32_t>(exe + offsets::kSceneState) == 3) flags |= kFlagScene;
    p.flags = static_cast<std::uint8_t>(flags);
    const bool event = Read<std::uintptr_t>(exe + offsets::kEventObject) != 0;
    // moved by another's motion file, with no scene that would show a double of him elsewhere
    const bool hiddenHeld = (flags & kFlagOtherBank) != 0 && !(flags & (kFlagCaptured | kFlagDowned)) && !event &&
                            (Read<std::uint32_t>(actor + actor_field::kDrawFlags) & scene_away::kHiddenBit) != 0;
    p.grounded = board_ride::PoseByte((flags & kFlagAir) != 0, BoardRideOwn(), event,
                                      Read<std::uint32_t>(actor + actor_field::kStandsOn) != 0, hiddenHeld);
    for (int i = 0; i < 3; ++i) g_b98[i] = Read<float>(actor + actor_field::kMovementTerms3 + 4 * i);  // logged only (UpdateOwnVelocity)
}

// Rescue motions (252..254) are numbered in the rescue's file and the copy's own set has matching ones, so the
// packet says "downed" or "getting up" instead of "other set".
void SetRescuePose(PoseDatagram& p, std::uint8_t pose) {
    p.flags = static_cast<std::uint8_t>((p.flags & ~kFlagOtherBank) | pose);
}

// Everything the packet needs from the game, read without any lock. Plain data only, so one structured-exception
// guard can wrap all of it (see SnapshotOwnPose).
bool CaptureUnguarded(PoseDatagram& p) {
    const std::uintptr_t exe = GameBase();
    CaptureStatus(p, exe);

    std::uintptr_t actor = Read<std::uintptr_t>(exe + kListHead);
    if (const std::uintptr_t carrier = RideTwinOwnSora()) actor = carrier;
    const std::uintptr_t lying = RescueTakeSora();  // Mickey is out: the other game shows our Sora lying down
    const std::uintptr_t handBack = lying ? 0 : RescueHandBackSora();  // Mickey left but heads the list for a while
    if (lying) actor = lying;
    if (handBack) actor = handBack;
    if (!actor || p.world == 0xFF) return true;  // nothing to describe: the packet goes out without kFlagActor

    CaptureActor(p, exe, actor);

    // A monster's grab (the Beast's Castle wardrobe, motions 252/253) or a ride leaves the held player's place at
    // exactly (0,0,0). So report where the actor is drawn: the world matrix at actor+0x40, whose floats 12..14 are the
    // position and whose floats 8 and 10 give the facing as atan2(-m[8], -m[10]).
    const bool attached = Read<std::uint32_t>(actor + 0x6A0) != 0;  // the parent's handle
    if (SendsDrawnPlace(p.pos, (p.flags & kFlagOtherBank) != 0, attached)) {
        const float* matrix = reinterpret_cast<const float*>(actor + kActorMatrix);
        p.pos[0] = matrix[12];
        p.pos[1] = matrix[13];
        p.pos[2] = matrix[14];
        p.angle = std::atan2(-matrix[8], -matrix[10]);
        if (grab_orphan::InGrabMotionRange(static_cast<int>(p.motion))) NameTheMiddle(p.pos);
    }
    if (lying) SetRescuePose(p, p.motion == 253 ? kFlagGetUp : kFlagDowned);
    if (handBack && p.motion >= 252 && p.motion <= 254) SetRescuePose(p, p.motion != 252 ? kFlagGetUp : kFlagDowned);
    return true;
}

// Fills our avatar packet from the game's memory. During a room load the actor pointer can briefly point at freed
// memory, so a fault anywhere in the reads is caught: false = a fault happened.
bool SnapshotOwnPose(PoseDatagram& p) {
    bool ok = false;
    __try {
        ok = CaptureUnguarded(p);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    if (g_blendWireNote) {  // rate limited (the first 12, then every 200th)
        g_blendWireNote = false;
        if (g_blendWireSent <= 12 || g_blendWireSent % 200 == 0)
            LogLine("avatar link: motion %d is in its %.1f-frame cross-fade (actor clock %.1f): sent as clip time %.1f (%u so far)",
                    static_cast<int>(g_blendWireLast[3]), g_blendWireLast[1], g_blendWireLast[0], g_blendWireLast[2], g_blendWireSent);
    }
    return ok;
}

// Velocity from OUR OWN last two positions and their times (copy independent), game units per second. No usable pair
// (no actor, another room, a gap over 200 ms) sends zero.
void UpdateOwnVelocity(PoseDatagram& out) {
    out.vel[0] = out.vel[1] = out.vel[2] = 0.0f;
    if ((out.flags & kFlagActor) == 0 || out.world == 0xFF) {
        g_velHave = false;
        return;
    }
    if (g_velHave && g_velPrevWorld == out.world && g_velPrevRoom == out.room)
        status::VelFromPositions(g_velPrev, out.pos, out.senderMs - g_velPrevMs, out.vel);
    for (int i = 0; i < 3; ++i) g_velPrev[i] = out.pos[i];
    g_velPrevMs = out.senderMs;
    g_velPrevWorld = out.world;
    g_velPrevRoom = out.room;
    g_velHave = true;
    if (out.senderMs - g_velLogMs >= 1000) {
        g_velLogMs = out.senderMs;
        LogLine("pose: vel src=delta (%.1f,%.1f,%.1f) b98=(%.1f,%.1f,%.1f)", out.vel[0], out.vel[1], out.vel[2], g_b98[0], g_b98[1],
                g_b98[2]);
    }
}

void PublishOwnPose() {
    PoseDatagram out {};
    out.magic = kAvatarTag;
    out.version = kWireProtocolVersion;
    out.build = kThisBuild;
    if (!SnapshotOwnPose(out)) return;  // the game was mid-load: skip this frame, no sequence number used
    const float clipTime = out.motionTime, yaw = out.angle;
    if (!packet_checks::CleanOwnPose(out.pos, out.angle, out.motionTime)) out.flags &= static_cast<std::uint8_t>(~kFlagActor);
    static std::uint16_t s_cleaned = 0;  // the object it was last said for
    if ((!packet_checks::ClipTimeOk(clipTime) || !packet_checks::YawOk(yaw)) && s_cleaned != out.body) {
        s_cleaned = out.body;
        LogLine("avatar link: our Sora (object %#x) has no motion clock here (clip time %g, facing %g): sent as 0", out.body,
                static_cast<double>(clipTime), static_cast<double>(yaw));
    }
    out.seq = ++g_avatarSeq;
    out.poseSeq = static_cast<std::uint16_t>(g_poseSeq++);
    out.senderMs = NowMs();
    UpdateOwnVelocity(out);
    if (!packet_checks::AllFiniteWithin(out.vel, 3, packet_checks::kMaxCoord)) out.vel[0] = out.vel[1] = out.vel[2] = 0.0f;
    BroadcastDatagram(&out, sizeof(out));
}

// ---- the status block (status_rules.hpp, wire v10) ----
// Field sources: level = Sora's record byte save+0x24F0+0xF via ReadOwnGear; form = exe+0x9ACDD4; Anti Form = form byte 6
// (forms 1-6: Valor, Wisdom, Limit, Master, Final, Anti); body = the object row's first u32; summon = exe+kSummonState;
// limit = the running Limit object (limit_run); Drive = the party slot's +0x1B1 / +0x1B2 bars (invincibility.cpp,
// save_heal.cpp); weapon, armor and accessory = save+0x24F0 +0 / +0x14 / +0x24 (party_gear.cpp's ReadOwnGear); strength,
// magic, defense = the sheet words +0x188 / +0x18A / +0x18C.
// Not sourced, sent as 0: lucky (its type and scale are unknown).
constexpr std::uintptr_t kDriveNowOff = 0x1B1, kDriveMaxOff = 0x1B2, kSheetStrength = 0x188, kSheetMagic = 0x18A, kSheetDefense = 0x18C;
constexpr std::uintptr_t kLimitObjectFlags = 0x54;

bool BuildOwnStatusUnguarded(status::StatusBlock& s) {
    const std::uintptr_t exe = GameBase();
    if (!exe) return false;
    s = status::StatusBlock {};
    ReadOwnGear(s.level, s.weapon, s.armor, s.accessory);  // party_gear.cpp's reader: the save is never read a second way here
    s.form = Read<std::uint8_t>(exe + 0x9ACDD4);
    s.antiForm = s.form == 6 ? 1 : 0;
    const std::uintptr_t actor = Read<std::uintptr_t>(exe + kListHead);
    if (actor) {
        const std::uintptr_t objectRow = Read<std::uintptr_t>(actor + 0x918);
        s.body = IsObjectEntry(objectRow) ? Read<std::uint32_t>(objectRow) : 0;
    }
    const std::uint32_t summon = Read<std::uint32_t>(exe + offsets::kSummonState);
    s.summon = static_cast<std::uint8_t>(summon > 0xFF ? 0xFF : summon);
    const std::uintptr_t limit = Read<std::uintptr_t>(exe + offsets::kCurrentLimit);
    s.limit = limit_run::LimitRunsNow(limit, limit ? Read<std::uint32_t>(limit + kLimitObjectFlags) : 0) ? 1 : 0;
    s.driveCur = Read<std::uint8_t>(exe + kSoraStats + kDriveNowOff);
    s.driveMax = Read<std::uint8_t>(exe + kSoraStats + kDriveMaxOff);
    s.strength = Read<std::int16_t>(exe + kSoraStats + kSheetStrength);
    s.magicStat = Read<std::int16_t>(exe + kSoraStats + kSheetMagic);
    s.defense = Read<std::int16_t>(exe + kSoraStats + kSheetDefense);
    s.guard = status::ReadGuard(reinterpret_cast<const unsigned char*>(exe + kSoraStats));
    return true;
}

// Our own status, read under a fault guard (a room tearing down). False = a read faulted: nothing to send.
bool BuildOwnStatus(status::StatusBlock& s) {
    __try {
        return BuildOwnStatusUnguarded(s);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::uint16_t g_statusSeq = 0;
status::StatusBlock g_statusLast {};
bool g_statusLastHave = false;
std::uint64_t g_statusSentMs = 0;
constexpr std::uint64_t kStatusMinGapMs = 50;  // a status that keeps changing (a draining gauge) is sent at most this often

// Every 250 ms and at once on a change, as plain datagrams: a status is superseded by the next one, so it must not fill
// the reliable queue. Never from NetLinkIgnore: the title path sends nothing.
void SendStatusWhenDue() {
    status::StatusBlock blk {};
    if (!BuildOwnStatus(blk)) return;
    const std::uint64_t t = NowMs();  // the module's one clock
    const bool changed = !g_statusLastHave || status::Differs(g_statusLast, blk);
    if (!status::SendDue(t, g_statusSentMs, changed)) return;
    if (changed && g_statusLastHave && t - g_statusSentMs < kStatusMinGapMs) return;
    blk.magic = status::kStatusTag;  // == kRxStatus (static_assert at the tag list)
    blk.version = kWireProtocolVersion;
    blk.build = kThisBuild;
    blk.statusSeq = ++g_statusSeq;
    g_statusLast = blk;
    g_statusLastHave = true;
    g_statusSentMs = t;
    BroadcastDatagram(&blk, sizeof(blk));
}

void LogPeerTransitions(const PoseDatagram& cur) {
    const PoseDatagram& old = Stream().remote.last;
    const bool movedRoom = cur.world != old.world || cur.room != old.room;
    if (movedRoom) {
        LogLine("peer moved to world 0x%02X room 0x%02X door 0x%02X", cur.world, cur.room, cur.door);
    } else if (std::memcmp(cur.programs, old.programs, sizeof(cur.programs)) != 0) {
        LogLine("peer's room programs changed: map %u btl %u evt %u (door 0x%02X)", cur.programs[0], cur.programs[1],
            cur.programs[2], cur.door);
    }
    const bool stateBits = ((cur.flags ^ old.flags) & (kFlagAir | kFlagOtherBank)) != 0;
    if (cur.motion != old.motion || stateBits) {
        LogLine("peer motion %u%s%s at (%.0f, %.0f, %.0f)", cur.motion, (cur.flags & kFlagOtherBank) ? " (other set)" : "",
            (cur.flags & kFlagAir) ? " airborne" : "", cur.pos[0], cur.pos[1], cur.pos[2]);
    }
    if (cur.hp != old.hp) LogLine("peer HP (player %u) %d/%d", g_activePeer + 1, cur.hp, cur.maxHp);
}

// Keeps the history sorted by sender time. A late (reordered) packet still goes in, because playback can use it; only
// the "latest state" bookkeeping in ApplyRemotePose ignores those.
void StorePoseSample(const PoseDatagram& p) {
    PeerStream& stream = Stream();
    PoseSample* const samples = stream.history;
    int at = stream.historyCount;
    while (at > 0 && static_cast<std::int32_t>(samples[at - 1].senderMs - p.senderMs) > 0) --at;
    if (at > 0 && samples[at - 1].p.seq == p.seq) return;  // already have it
    if (stream.historyCount == kPoseHistory) {
        if (at == 0) return;  // older than everything we keep
        std::memmove(&samples[0], &samples[1], (at - 1) * sizeof(PoseSample));  // drop the oldest
        --at;
    } else {
        std::memmove(&samples[at + 1], &samples[at], (stream.historyCount - at) * sizeof(PoseSample));
        ++stream.historyCount;
    }
    samples[at] = {p.senderMs, p};
}

// Player `id`'s game is a new one (restart, leave and rejoin, a new host, another game in the slot). Its numbers start at 1
// again, so everything kept per sender goes here, or the old maximum hides the new game's messages.
void PlayerGameIsNew(unsigned id) {
    if (id >= kPartyPlayerCount) return;
    g_streams[id] = PeerStream {};
    g_buildMismatchLogged = false;
    ForgetMemberStatus(static_cast<int>(id));
    PartySaveOnPeerRestart(id);
    HostWorldOnPeerRestart(id);
    PauseShareOnPeerRestart(id);
    PartyVoteOnPeerRestart(id);
    DefeatShareOnPeerRestart(id);
    MoveEchoOnPeerRestart(id);
    GrabShareOnPeerRestart(id);
    EnemyReplayOnPeerRestart(id);
    PartyGearOnPeerRestart(id);
    MissionShareOnPeerRestart(id);
    CommandShareOnPeerRestart(id);
    RescueShareOnPeerRestart(id);
    if (!peer_restart::HostIsNew(id, g_hostRole)) return;
    BossMoveShareSetRole(false);
    ResultSyncSetRole(false);
    RescueShareOnHostRestart();
    StoryStepOnHostRestart();
    SharedProgressOnHostRestart();
}

// A valid avatar packet from the active peer: counts, clock offset, latest state and the playback history.
void ApplyRemotePose(const PoseDatagram& p) {
    PeerView& view = Stream().remote;
    const std::uint32_t now = NowMs();
    if (view.started && peer_restart::SeqRestarted(p.seq, view.lastSeq)) {
        // The sequence number jumped far back, so the other game restarted (otherwise every packet after its restart
        // would count as late and never be shown).
        LogLine("avatar link: the other game restarted (packet %u after %u); starting fresh", p.seq, view.lastSeq);
        PlayerGameIsNew(g_activePeer);
    }
    // Keep (our clock - their clock) in a ring of 128; its minimum drives the playback time.
    constexpr int kOffsetRing = 128;
    PeerStream& stream = Stream();
    stream.offsets[stream.offsetNext] = static_cast<std::int32_t>(now - p.senderMs);
    stream.offsetNext = (stream.offsetNext + 1) % kOffsetRing;
    if (stream.offsetCount < kOffsetRing) ++stream.offsetCount;

    const int frames = view.started ? static_cast<int>(p.seq - view.lastSeq) : 0;  // since the newest one we had
    if (view.started) {
        if (p.seq <= view.lastSeq) {  // reordered or repeated: playback may still use it, the "latest" state does not
            ++view.late;
            StorePoseSample(p);
            return;
        }
        view.lost += p.seq - view.lastSeq - 1;
        LogPeerTransitions(p);
    } else {
        LogLine("avatar link: first packet from peer (seq %u)", p.seq);
    }
    if (!g_party.enabled || g_activePeer == 0)
        RoomFollowOnHostLocation(p.world, p.room, p.door, p.programs, (p.flags & kFlagActor) != 0,
                                 (p.flags & kFlagCannotStep) != 0);
    view.started = true;
    view.lastSeq = p.seq;
    ++view.received;
    view.last = p;
    CopyKeybladeSeen(g_activePeer, p.keyblade);
    CopyKeybladeFormsSeen(g_activePeer, p.formBlades);
    stream.lastArrivalMs = now;
    if (frames > 0) {
        const std::int32_t fastest = *std::min_element(stream.offsets, stream.offsets + stream.offsetCount);
        stream.delay.Heard(static_cast<int>(now - static_cast<std::uint32_t>(fastest) - stream.newestSentMs),
                           static_cast<int>(p.senderMs - stream.newestSentMs), frames, g_ourFrameMs);
    }
    stream.newestSentMs = p.senderMs;
    StorePoseSample(p);
}

const PoseSample& SampleAtAge(int age) {  // age 0 is the newest sample; the caller keeps age below historyCount
    const PeerStream& stream = Stream();
    return stream.history[stream.historyCount - 1 - age];
}

// Blends along the shorter way round the circle.
float BlendAngleRadians(float a, float b, float t) {
    constexpr float kHalfTurnRad = 3.14159265f;
    const float delta = std::fmod(b - a + 3 * kHalfTurnRad, 2 * kHalfTurnRad) - kHalfTurnRad;
    return a + delta * t;
}

// The playback clock in the sender's time: our clock minus the smallest observed (our - sender) offset (clock
// difference plus the fastest delivery), minus the playback delay.
std::uint32_t ComputePlaybackClock() {
    const PeerStream& stream = Stream();
    if (stream.offsetCount == 0) return 0;
    std::int32_t smallest = stream.offsets[0];
    for (int i = 1; i < stream.offsetCount; ++i) smallest = (std::min)(smallest, stream.offsets[i]);
    return NowMs() - static_cast<std::uint32_t>(smallest) - static_cast<std::uint32_t>(stream.DelayMs());
}

// Walks back from the newest pair of samples to the pair that surrounds `target`. `shown` ends at the older sample of
// the last pair looked at (the oldest one overall when the target is before everything). True = `place` holds the
// blend of that pair (x, y, z, angle).
bool BlendAroundTarget(std::uint32_t target, const PoseDatagram*& shown, float place[4], float& motionTime) {
    const int count = Stream().historyCount;
    for (int age = 0; age + 1 < count; ++age) {
        const PoseSample& newer = SampleAtAge(age);
        const PoseSample& older = SampleAtAge(age + 1);
        shown = &older.p;
        const std::int32_t sinceOlder = static_cast<std::int32_t>(target - older.senderMs);
        if (sinceOlder < 0) continue;  // the target is before this pair: keep walking back
        const std::int32_t span = static_cast<std::int32_t>(newer.senderMs - older.senderMs);
        // The motion frame of its player at the target, from the raw samples (copy_clock.hpp): it goes with the motion id shown.
        motionTime = copy_clock::ExpectedMotionTime(older.p.motion, older.p.motionTime, newer.p.motion, newer.p.motionTime,
                                                    sinceOlder, span);
        const bool sameRoom = older.p.world == newer.p.world && older.p.room == newer.p.room;
        if (span > 0 && sameRoom && (older.p.flags & kFlagActor) && (newer.p.flags & kFlagActor)) {
            const float t = (std::min)(1.0f, static_cast<float>(sinceOlder) / span);
            for (int i = 0; i < 3; ++i) place[i] = older.p.pos[i] + (newer.p.pos[i] - older.p.pos[i]) * t;
            place[3] = BlendAngleRadians(older.p.angle, newer.p.angle, t);
            return true;
        }
        return false;
    }
    return false;
}

// The peer's pose at the playback time (DelayMs behind the newest data): the two received samples around that
// moment are blended; with no usable pair the oldest sample reached is shown as it is.
PeerPose PeerPoseForPlayback() {
    const PoseDatagram* shown = &SampleAtAge(0).p;
    float place[4] = {};  // x, y, z, angle
    bool blended = false;
    float motionTime = std::numeric_limits<float>::quiet_NaN();  // stays NaN when no pair was looked at (a negative time is valid now)
    if (Stream().DelayMs() > 0 && Stream().historyCount >= 2) blended = BlendAroundTarget(ComputePlaybackClock(), shown, place, motionTime);
    const PoseDatagram& p = *shown;
    if (std::isnan(motionTime)) {  // no pair: the newest sample as it is, its clock moved on by the time since it arrived
        motionTime = shown == &SampleAtAge(0).p ? copy_clock::AgedTime(p.motionTime, static_cast<int>(NowMs() - Stream().lastArrivalMs))
                                                : copy_clock::AgedTime(p.motionTime, 0);
    }
    PeerPose pose {p.world, p.room, (p.flags & kFlagActor) != 0, (p.flags & kFlagAir) != 0,
                   {p.pos[0], p.pos[1], p.pos[2]}, p.angle, p.motion, (p.flags & kFlagDowned) != 0, p.hp,
                   (p.flags & kFlagOtherBank) != 0, (p.flags & kFlagGetUp) != 0, p.maxHp, p.body, p.form,
                   (p.flags & kFlagCaptured) != 0, p.mp, p.maxMp, p.keyblade, motionTime};
    pose.vel[0] = p.vel[0]; pose.vel[1] = p.vel[1]; pose.vel[2] = p.vel[2];
    pose.grounded = board_ride::OnGround(p.grounded);
    pose.rides = board_ride::Rides(p.grounded);
    pose.eventRuns = board_ride::EventRuns(p.grounded);
    pose.onBody = board_ride::OnBody(p.grounded);
    pose.hiddenHeld = board_ride::HiddenWhileHeld(p.grounded);
    pose.inScene = (p.flags & kFlagScene) != 0;
    if (blended) {
        for (int i = 0; i < 3; ++i) pose.pos[i] = place[i];
        pose.angle = place[3];
    }
    return pose;
}

// True the first time a hit id is seen. Ids from one peer only ever grow; a window of 64 ids covers repeats and
// reordering.
bool IsNewHitSerial(std::uint32_t id) {
    PeerStream& stream = Stream();
    if (id > stream.hitSeenMax) {
        const std::uint32_t advance = id - stream.hitSeenMax;
        stream.hitSeenWindow = advance >= 64 ? 0 : stream.hitSeenWindow << advance;
        stream.hitSeenWindow |= 1;
        stream.hitSeenMax = id;
        return true;
    }
    const std::uint32_t age = stream.hitSeenMax - id;
    if (age >= 64) return false;
    const std::uint64_t bit = 1ull << age;
    if (stream.hitSeenWindow & bit) return false;
    stream.hitSeenWindow |= bit;
    return true;
}

bool MatchesBuildStamp(std::uint16_t version, std::uint32_t build) {
    const bool same = version == kWireProtocolVersion && build == kThisBuild;
    if (same) return true;
    if (!g_buildMismatchLogged) {  // once, not for every packet
        LogLine("avatar link: IGNORING the peer: its version of the mod has another link number (%u %08X, ours %u %08X): "
            "the older one needs an update.", version, build, kWireProtocolVersion, kThisBuild);
        g_buildMismatchLogged = true;
    }
    return false;
}

// With KH2COOP_PEER=auto the address of whoever sends us a valid packet becomes our partner.
void AdoptPeerAddress(const sockaddr_in& from) {
    if (!g_adoptPeer || g_party.enabled) return;  // the online party binds its friends when they join
    const bool alreadyHim = g_peerAddrKnown && from.sin_addr.s_addr == g_peerAddress.sin_addr.s_addr &&
                            from.sin_port == g_peerAddress.sin_port;
    if (alreadyHim) return;
    ++g_peerGeneration;  // another peer: datagrams held back for the old address must not reach it
    g_peerAddress = from;
    g_peerAddrKnown = true;
    char text[32];
    inet_ntop(AF_INET, &from.sin_addr, text, sizeof(text));
    LogLine("avatar link: friend found at %s:%d; sending to it from now on", text, ntohs(from.sin_port));
}

// ---- A two-player UDP link follows its one partner ----
// A plain network link (no Steam, no party) has no member list, so it is locked to its partner: a datagram from another
// address is dropped (counted, logged): another PC until the partner's kept place is free, another game on the partner's
// PC (the friend started again) until the partner has been quiet for session_cap::kPartnerQuietMs (place_rules.hpp).
// KH2COOP_BETA_LOCK=0 turns it off.
ULONGLONG g_partnerHeardMs = 0;      // when a datagram from the partner's address last came
unsigned long long g_thirdDropped = 0;  // datagrams dropped from a source that is not the partner
ULONGLONG g_thirdLogMs = 0;
ULONGLONG g_fullToldMs = 0;

bool PartnerLockOn() {
    const bool enabled = SessionSettingInt("KH2COOP_BETA_LOCK", 1) == 1;
    return enabled && session_cap::SourceLockApplies(g_party.enabled) && !g_useSteam;
}

// Would this sender be applied on the two-player link (place_rules.hpp)? A question only: nothing changes.
bool PartnerSourceFits(const sockaddr_in& from, unsigned long long quiet) {
    const bool sameMachine = g_peerAddrKnown && from.sin_addr.s_addr == g_peerAddress.sin_addr.s_addr;
    return places::TwoPlayerSourceAllowed(g_adoptPeer, g_peerAddrKnown, g_peerAddrKnown && SameAddress(g_peerAddress, from),
                                          sameMachine, quiet, PartnerLockOn(), session_cap::kPartnerQuietMs);
}

// The same for a packet that came in: the partner's quiet clock runs here, and a dropped sender is counted.
bool PartnerSourceAllowed(const sockaddr_in& from) {
    if (g_party.enabled || g_useSteam) return true;  // a party binds its members; Steam's places are in steam_link.cpp
    const ULONGLONG now = GetTickCount64();
    const bool known = g_peerAddrKnown;
    const bool fromPartner = known && SameAddress(g_peerAddress, from);
    if (!known) {
        g_partnerHeardMs = 0;
    } else if (fromPartner || g_partnerHeardMs == 0) {
        g_partnerHeardMs = now;  // the quiet clock of a partner we never heard starts when we first looked
    }
    const unsigned long long quiet = known ? now - g_partnerHeardMs : 0;
    if (PartnerSourceFits(from, quiet)) {
        if (known && !fromPartner && g_adoptPeer) {
            char text[32];
            inet_ntop(AF_INET, &from.sin_addr, text, sizeof(text));
            LogLine("party link: the partner was quiet for %llu ms: taking packets from %s:%d now", quiet, text,
                ntohs(from.sin_port));
        }
        return true;
    }
    ++g_thirdDropped;
    if (g_thirdDropped == 1 || now - g_thirdLogMs > 10000) {
        g_thirdLogMs = now;
        char text[32];
        inet_ntop(AF_INET, &from.sin_addr, text, sizeof(text));
        LogLine("party link: this two-player link ignores a third source: dropped %llu packets from %s:%d (the partner spoke %llu ms ago)",
            g_thirdDropped, text, ntohs(from.sin_port), quiet);
    }
    return false;
}

// The party's code in a join packet over Steam.
void PutCode(JoinPacket& j) {
    if (g_useSteam) std::snprintf(j.code, sizeof(j.code), "%s", SteamPartyOwnCode());
}
bool g_partyKept = false;  // a friend: this party is kept for Rejoin Last Party
void KeepCode(const JoinPacket& j) {
    if (g_useSteam && SteamPartyNoteCode(j.code) && g_partyKept) NetLinkRememberParty();  // kept before the host had told it
}

// The host reads on its own screen that somebody was turned away because the party is full, once per person and party.
std::uint64_t g_refusedTold[8] = {};
int g_refusedToldCount = 0;
void NoteRefused(std::uint64_t who, std::uint64_t steam, unsigned size) {
    for (int i = 0; i < g_refusedToldCount; ++i)
        if (g_refusedTold[i] == who) return;
    if (g_refusedToldCount == static_cast<int>(sizeof(g_refusedTold) / sizeof(g_refusedTold[0]))) return;
    g_refusedTold[g_refusedToldCount++] = who;
    char name[25] = {};
    if (!steam || !SteamPartyName(steam, name, sizeof(name)) || name[0] == '?') std::snprintf(name, sizeof(name), "A player");
    wchar_t wide[25] = {}, text[144];
    MultiByteToWideChar(CP_UTF8, 0, name, -1, wide, 25);
    const bool canGrow = size < SessionPlayerCap();
    swprintf_s(text, canGrow && GameAtTitle() ? L"%ls wants to join, but your party takes %u. Raise the Party Limit under Party Options."
                     : canGrow ? L"%ls wants to join, but your party takes %u. Raise the Party Limit in Start > Config > Co-op."
                             : L"%ls wants to join, but your party is full (%u players).", wide, size);
    InfoPanelNotice(text, 8000);
    LogLine("party link: told our player that a friend found the party full (%u players)", size);
}

// A two-player host answers a hello it won't take: "full" (kJoinFull) to another PC while the friend's place is taken or
// kept, "another version" (kJoinOtherBuild) to another build, so that friend's menu says so instead of waiting for ever.
// The partner's own hellos get no answer, nor does a same-build hello while the place is free for it.
void TwoPlayerAnswerHello(const char* buf, int n, const sockaddr_in& from) {
    JoinPacket j;
    if (!g_hostRole || g_useSteam || g_party.enabled || !ReadJoin(buf, n, j) || j.kind != kJoinHello) return;
    const ULONGLONG now = GetTickCount64();
    const bool fromPartner = g_peerAddrKnown && SameAddress(g_peerAddress, from);
    if (fromPartner) g_partnerHeardMs = now;
    const bool sameBuild = j.version == kWireProtocolVersion && j.build == kThisBuild;
    const unsigned long long quiet = g_partnerHeardMs ? now - g_partnerHeardMs : 0;
    if (sameBuild && PartnerSourceFits(from, quiet)) return;
    if (now - g_fullToldMs < 2000) return;
    g_fullToldMs = now;
    Member who;
    who.bound = true;
    who.addr = from;
    JoinPacket answer {kJoinMagic, kWireProtocolVersion, kThisBuild, sameBuild ? kJoinFull : kJoinOtherBuild, 0, 0, 2, j.nonce,
                       JoinFlags(0)};
    SendWirePeer(who, &answer, kJoinBase);
    if (sameBuild) NoteRefused(from.sin_addr.s_addr, 0, 2);
    char text[32];
    inet_ntop(AF_INET, &from.sin_addr, text, sizeof(text));
    LogLine("party link: told %s:%d %s", text, ntohs(from.sin_port),
        sameBuild ? "that the party is full" : "that it runs another version");
}

// A two-player host reading its friend's join packets. A same-build hello makes the Steam friend a member (its place
// is kept when it falls silent); Leave the Party frees the place at once. True when the datagram was that goodbye.
bool TakeFriendJoin(const char* buf, int n, const sockaddr_in& from, std::uint64_t steam) {
    JoinPacket j;
    if (g_party.enabled || g_probeParty || !g_hostRole || !ReadJoin(buf, n, j) || !MatchesBuildStamp(j.version, j.build)) return false;
    if (g_useSteam && j.kind == kJoinHello) {
        SteamPartyKeepPlace(steam);
        JoinPacket answer {kJoinMagic, kWireProtocolVersion, kThisBuild, kJoinCode, 0, 0, 2, j.nonce, JoinFlags(0)};
        PutCode(answer);
        SteamPartySendTo(steam, &answer, sizeof(answer));
    }
    if (j.kind != kJoinGone || j.nonce != 0 || (j.flags & kJoinViaGateway)) return false;
    if (g_useSteam) {
        SteamPartyReleasePlace(steam);
    } else if (g_adoptPeer && g_peerAddrKnown && SameAddress(g_peerAddress, from)) {
        ++g_peerGeneration;
        g_peerAddrKnown = false;
        g_peerAddress = sockaddr_in {};
        g_partnerHeardMs = 0;
    } else {
        return true;
    }
    LogLine("party link: the friend left the party: the place is free");
    return true;
}

const char* SourceText(const sockaddr_in& from, std::uint64_t steam) {
    static char text[48];
    if (g_useSteam) {
        std::snprintf(text, sizeof(text), "a Steam friend (%llu)", static_cast<unsigned long long>(steam));  // for the log: no name, and the ID is cut there
        return text;
    }
    char ip[32];
    inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
    std::snprintf(text, sizeof(text), "%s:%d", ip, ntohs(from.sin_port));
    return text;
}

// A welcome we can take: a party of 2 to 6 and a friend's place in it.
bool WelcomeOk(const JoinPacket& j) {
    const bool shape = j.kind == kJoinWelcome && j.count >= kPartyMinPlayers && j.count <= kPartyPlayerCount && j.id != 0 &&
                       j.id < kPartyPlayerCount;
    if (shape && !session_cap::WelcomeCountOk(j.count, SessionPlayerCap(), (j.flags & kJoinFlagBeta) == 0)) {  // a party above our cap
        static ULONGLONG toldMs = 0;
        const ULONGLONG now = GetTickCount64();
        if (now - toldMs > 10000) {
            toldMs = now;
            LogLine("beta: This beta supports up to %u players: a welcome into a party of %u refused", SessionPlayerCap(), j.count + 0u);
        }
        return false;
    }
    if (shape) NetLinkNotePeerEdition(0, capability::EditionFromJoinFlags(j.flags));  // the host's edition
    return shape;
}

// The host: a new friend took place `id`, so a second game that came through the friend there before goes too.
void ForgetGuestsOf(unsigned id) {
    for (unsigned k = 1; k < kPartyPlayerCount; ++k) {
        Member& m = g_members[k];
        if (!m.bound || !m.guest || m.local || m.via != id) continue;
        LogLine("party link: P%u (the second game behind P%u) left with it", k + 1, id + 1);
        FreeMember(m);
        PlayerGameIsNew(k);
    }
}

// Every frame (co-op on or off): a second game behind us that went quiet is forgotten (it can join again), and the
// host's Steam lobby counts its second games as players (they are no Steam peers of their own).
void GuestHousekeeping() {
    if (g_guest.bound && GetTickCount64() - g_guest.heardMs > kMemberSilentMs) {
        LogLine("party link: the second game on this PC went quiet: forgotten (it can join again)");
        ForgetGuest();
    }
    if (!PartyOnline() || g_party.playerId != 0) return;
    static unsigned kept = 0;  // the places being kept, for the log
    int guests = 0;
    for (unsigned id = 1; id < g_party.count && id < kPartyPlayerCount; ++id) {
        const places::Place place = PlaceOf(id);
        guests += g_members[id].guest && places::Taken(place) ? 1 : 0;
        if (place == places::Place::Held && !(kept & (1u << id)))
            LogLine("party link: P%u fell silent: the place is kept for 5 minutes", id + 1);
        if (place == places::Place::Expired && (kept & (1u << id)))
            LogLine("party link: P%u did not come back: the place is free", id + 1);
        kept = place == places::Place::Held ? kept | (1u << id) : kept & ~(1u << id);
    }
    if (g_useSteam) SteamPartySetExtraPlayers(guests);
}

// A friend gateway: the host's answer to the second game on our PC, on to it.
void GatewayAnswer(const JoinPacket& j) {
    if (!g_guest.bound || j.nonce != g_guest.nonce) return;
    if (j.kind == kJoinWelcome && WelcomeOk(j)) {
        if (!g_guest.welcomed || g_guest.id != j.id)
            LogLine("party link: the second game on this PC joined the party as P%u (through us)", j.id + 1u);
        g_guest.welcomed = true;
        g_guest.id = j.id;
    } else if (j.kind == kJoinFull) {
        if (g_guest.welcomed) LogLine("party link: the host has no place for the second game on this PC any more");
        g_guest.welcomed = false;
    }
    SendGuestSocket(g_guest.addr, &j, sizeof(j));
}

// A friend: the party host told us it runs another build (kJoinOtherBuild): our lobby and a notice say so.
void HostSaysOtherBuild() {
    if (!g_otherBuildAtMs) LogLine("party link: the host runs another build of the mod: it lets nobody with ours in");
    g_otherBuildAtMs = GetTickCount64();
    PartySaveNoteOtherBuild(false);
}

// Whom the host removed on a network, by address and port (over Steam steam_link.cpp knows the account).
sockaddr_in g_removed[8] {};
int g_removedNext = 0;
bool WasRemoved(const sockaddr_in& from, std::uint64_t steam) {
    if (g_useSteam) return SteamPartyIsRemoved(steam);
    for (const sockaddr_in& r : g_removed)
        if (r.sin_port && SameAddress(r, from)) return true;
    return false;
}
JoinPacket RemovedPacket() { return {kJoinMagic, kWireProtocolVersion, kThisBuild, kJoinRemoved, 0, 0, 0, 0, JoinFlags(0)}; }
void TellRemoved(const Member& who) {
    const JoinPacket removed = RemovedPacket();
    SendWirePeer(who, &removed, sizeof(removed));
}

// The host removed us: our game goes to its title, where LeaveWhenHostClosed leaves the party.
bool g_removedUs = false;  // the last party ended for us this way (NetLinkWhyEnded)
void OnRemoved() {
    if (g_hostClosed) return;
    g_removedUs = true;
    LogLine("party link: the host removed us from the party");
    InfoPanelNotice(L"The host removed you from the party.", 10000);
    g_hostClosedMs = GetTickCount64();
    g_hostClosed = true;
    if (!GameAtTitle()) LinkGuardReturnToTitle();
}

// A "KH2+" of the online party: a friend's hello at the host, the host's welcome at a friend. `viaGuest`: it came on
// our guest socket (the second game on this PC).
void OnJoin(const JoinPacket& j, const sockaddr_in& from, std::uint64_t steam, bool viaGuest) {
    if (j.version != kWireProtocolVersion || j.build != kThisBuild) {
        // Another build: the host says so (its answer carries its own stamp, so it is read before the stamp check) and
        // both lobbies tell their player; a build from before v8 doesn't know the answer and keeps looking, but the host
        // still says someone tried. Then the stamp check ignores the packet as before.
        const ULONGLONG now = GetTickCount64();
        const bool direct = !viaGuest && (j.flags & kJoinViaGateway) == 0;
        if (g_party.enabled && g_party.playerId == 0 && j.kind == kJoinHello && direct && now - g_otherBuildToldMs > 2000) {
            g_otherBuildToldMs = now;
            Member who;
            who.bound = true;
            who.addr = from;
            who.steam = steam;
            JoinPacket answer {kJoinMagic, kWireProtocolVersion, kThisBuild, kJoinOtherBuild, 0, 0, g_party.limit, j.nonce, JoinFlags(0)};
            SendWirePeer(who, &answer, kJoinBase);  // the part every build reads
            PartySaveNoteOtherBuild(true);
        } else if (j.kind == kJoinOtherBuild && g_party.playerId != 0 && SameSource(g_members[0], from, steam)) {
            if (j.version == kWireProtocolVersion) NetLinkNotePeerEdition(0, capability::EditionFromJoinFlags(j.flags));
            HostSaysOtherBuild();
        }
        MatchesBuildStamp(j.version, j.build);  // logs it once
        return;
    }
    const ULONGLONG now = GetTickCount64();
    if (g_party.playerId == 0) {
        // A friend's second game closed (its game saw the process end, NetLinkGuestClosed): its place is free now, not after its
        // 10 s of silence, or a second game opened right after would be refused as "one per PC".
        if (j.kind == kJoinGone && (j.flags & kJoinViaGateway) && j.nonce != 0 && !viaGuest) {
            for (unsigned gate = 1; gate < g_party.count && gate < kPartyPlayerCount; ++gate) {
                if (!SameSource(g_members[gate], from, steam) || !MemberAlive(gate)) continue;
                for (unsigned k = 1; k < g_party.count && k < kPartyPlayerCount; ++k) {
                    Member& m = g_members[k];
                    if (!m.bound || !m.guest || m.local || m.via != gate || m.nonce != j.nonce) continue;
                    LogLine("party link: P%u (the second game behind P%u) closed: its place is free", k + 1, gate + 1);
                    FreeMember(m);
                    PlayerGameIsNew(k);
                }
            }
            return;
        }
        // A friend chose Leave the Party: its place (and its second game's) is free at once.
        if (j.kind == kJoinGone && j.nonce == 0 && !(j.flags & kJoinViaGateway) && !viaGuest) {
            for (unsigned k = 1; k < g_party.count && k < kPartyPlayerCount; ++k) {
                if (!SameSource(g_members[k], from, steam)) continue;
                LogLine("party link: P%u left the party: the place is free", k + 1);
                ForgetGuestsOf(k);
                FreeMember(g_members[k]);
                PlayerGameIsNew(k);
            }
            if (g_useSteam) SteamPartyReleasePlace(steam);
            return;
        }
        if (j.kind != kJoinHello) return;
        // A second game (second_game.cpp): ours on the guest socket, or a friend's that its game (the gateway) passed on.
        // It always has a nonce, and it is never "the same friend again" as its gateway (they share a Steam ID).
        const bool forwarded = (j.flags & kJoinViaGateway) != 0;
        const bool guest = viaGuest || forwarded;
        if (guest != (j.nonce != 0) || (viaGuest && forwarded)) return;
        if (!viaGuest && WasRemoved(from, steam)) {
            Member who;
            who.bound = true;
            who.addr = from;
            who.steam = steam;
            TellRemoved(who);
            return;
        }
        int gate = 0;
        if (forwarded) {  // only a friend that is in the party passes a second game on
            gate = -1;
            for (unsigned i = 1; i < g_party.count && gate < 0; ++i)
                if (SameSource(g_members[i], from, steam) && MemberAlive(i)) gate = static_cast<int>(i);
            if (gate < 0) return;
        }
        // Its own place: the same game again (by Steam ID, or address on a network, where a restarted game may have
        // another port), for a second game its nonce, else the place behind its gateway once the game there is gone.
        // Else place_rules.hpp picks. One second game per gateway: another while the first is there is told "full".
        int own = -1;
        bool otherGuest = false;
        places::Place place[kPartyPlayerCount] = {};
        for (unsigned i = 1; i < g_party.count && i < kPartyPlayerCount; ++i) {
            const Member& m = g_members[i];
            place[i] = PlaceOf(i);
            if (!guest) {
                if (SameSource(m, from, steam)) own = static_cast<int>(i);
                continue;
            }
            if (!m.bound || !m.guest || m.via != gate || m.local != viaGuest) continue;
            if (m.nonce == j.nonce) own = static_cast<int>(i);
            else if (MemberAlive(i)) otherGuest = true;
        }
        for (unsigned i = 1; i < g_party.count && i < kPartyPlayerCount && own < 0 && !otherGuest; ++i) {
            const Member& m = g_members[i];
            if (!m.bound || MemberAlive(i) || m.guest != guest) continue;
            if (guest ? m.via == gate && m.local == viaGuest
                      : !g_useSteam && !m.local && m.addr.sin_addr.s_addr == from.sin_addr.s_addr)
                own = static_cast<int>(i);
        }
        int id = otherGuest && own < 0 ? -2 : places::Pick(place, 1, g_party.count, own, j.id);
        if (id >= 0 && !MemberAlive(static_cast<unsigned>(id))) {  // a new player must fit the party's limit
            unsigned alive = 1;                                    // (the host counts); a rejoin of its own place frees it first
            // A kept place counts like a player in the party.
            for (unsigned i = 1; i < g_party.count && i < kPartyPlayerCount; ++i)
                if (static_cast<int>(i) != id && places::Taken(place[i])) ++alive;
            if (!session_cap::JoinAllowed(alive, g_party.limit)) id = -1;
        }
        Member who;
        who.bound = true;
        who.addr = from;
        who.steam = steam;
        who.guest = guest;
        who.local = viaGuest;
        who.via = static_cast<std::uint8_t>(gate);
        who.nonce = j.nonce;
        char name[64];
        if (!guest) std::snprintf(name, sizeof(name), "%s", SourceText(from, steam));
        else if (viaGuest) std::snprintf(name, sizeof(name), "the second game on our PC");
        else std::snprintf(name, sizeof(name), "the second game on P%d's PC (%s)", gate + 1, SourceText(from, steam));
        JoinPacket answer {kJoinMagic, kWireProtocolVersion, kThisBuild, kJoinFull, 0, PartyMask(), g_party.limit, j.nonce,
                           JoinFlags(0)};
        if (id < 0) {
            if (now - g_refusedLogMs > 10000) {
                LogLine("party link: %s wants to join, but the party is full (%u players at most)%s", name, g_party.limit + 0u,
                    id == -2 ? " (one second game per PC: the one there before is still playing)" : "");
                g_refusedLogMs = now;
            }
            if (!guest) NoteRefused(steam ? steam : from.sin_addr.s_addr, steam, g_party.limit);
            if (g_useSteam && !guest) SteamPartyReleasePlace(steam);  // a turned-away stranger holds no Steam place
            SendWirePeer(who, &answer, sizeof(answer));
            return;
        }
        Member& m = g_members[id];
        const bool same = guest ? m.bound && m.guest && m.nonce == j.nonce && m.via == who.via &&
                                      SameTransport(m, from, steam, viaGuest)
                                : SameSource(m, from, steam);
        if (!same) {
            LogLine("party link: %s joined the party as P%d%s", name, id + 1,
                m.bound ? " (the game there before went quiet)" : "");
            BindMember(m, who);
            NetLinkNotePeerEdition(id, capability::EditionFromJoinFlags(j.flags));
            PlayerGameIsNew(static_cast<unsigned>(id));
            if (!guest) ForgetGuestsOf(static_cast<unsigned>(id));
        }
        m.heardMs = now;
        if (g_useSteam) SteamPartyKeepPlace(steam);
        answer.kind = kJoinWelcome;
        answer.id = static_cast<std::uint8_t>(id);
        answer.mask = PartyMask();
        for (int k = 1; k < kPartyPlayerCount; ++k)
            if ((answer.mask & (1u << k)) && g_peerEdition[k] == capability::kEditionBeta) answer.flags |= capability::MemberBetaBit(k);
        if (!guest) PutCode(answer);
        SendWireMember(static_cast<unsigned>(id), &answer, sizeof(answer));
        return;
    }
    if (!SameSource(g_members[0], from, steam)) return;  // a friend: the host's answers only (a guest: its gateway's)
    g_members[0].heardMs = now;
    if (j.nonce != (g_isGuest ? g_nonce : 0u)) {  // not for us: an answer for the second game on our PC
        if (!g_isGuest) GatewayAnswer(j);
        return;
    }
    if (j.kind == kJoinClosed) {  // our own host left its party: we leave too (LeaveWhenHostClosed, at the title)
        if (!g_hostClosed) LogLine("party link: the host left its party: leaving it too, at the title");
        if (!g_hostClosed) g_hostClosedMs = GetTickCount64();
        g_hostClosed = true;
        return;
    }
    if (j.kind == kJoinRemoved) {
        OnRemoved();
        return;
    }
    if (j.kind == kJoinGone) {  // a guest: the first game on our PC left its party; we ask again until it is in one
        if (g_isGuest && !g_gatewayGone)
            LogLine("party link: the first game on this PC left its party: asking again until it is in one");
        g_gatewayGone = g_isGuest;
        g_joined = false;
        g_partyMask = 0;
        return;
    }
    g_gatewayGone = false;
    // The host's edition rides on every answer (the capability datagram, once it arrives, is the authority).
    NetLinkNotePeerEdition(0, capability::EditionFromJoinFlags(j.flags));
    if (j.kind == kJoinFull) {
        if (!g_partyFull) LogLine("party link: the host's party is full; asking again every 2 s");
        g_partyFull = true;
        g_fullSize = j.count;
        return;
    }
    if (!WelcomeOk(j)) return;
    KeepCode(j);
    if (g_hostClosed && now - g_hostClosedMs > kClosedWelcomeMs) {
        // Our host left its party while we were in a world (we wait for the title to leave), then hosted the next one,
        // and our hellos got us into it: we stay there; leaving at the title would put us out of the new party.
        g_hostClosed = false;
        LogLine("party link: the host is in a party again and took us in: staying in it");
    }
    g_partyFull = false;
    g_otherBuildAtMs = 0;
    const bool moved = j.id != g_party.playerId;
    if (g_party.limit != j.count && g_joined) LogLine("party link: the host's party takes %u players now", j.count + 0u);
    g_party.limit = j.count;
    const unsigned room = session_cap::PartyRoom(j.count, j.mask | 1u | (1u << j.id), g_party.count);
    const bool grew = room != g_party.count;
    g_party.count = static_cast<std::uint8_t>(room);
    if (grew && !moved) PartyPlayersGrow();
    const std::uint8_t mask = static_cast<std::uint8_t>((j.mask | 1u | (1u << j.id)) & AllPlayers());
    if (mask != g_partyMask && g_joined) LogLine("party link: the party is now %s", MaskText(mask));
    // Who left: nothing of theirs carries over to the next game there. Someone newly in the mask is left alone, its caps and
    // nonce may already be here (another game in a slot that stayed set is seen by its nonce, HandleFeatures).
    for (int id = 0; id < kPartyPlayerCount; ++id) {
        if (!(g_partyMask & ~mask & (1u << id)) || id == j.id) continue;
        ReliableForgetMember(id);
        ForgetMemberCaps(id);
        PlayerGameIsNew(static_cast<unsigned>(id));
    }
    for (int id = 1; id < kPartyPlayerCount; ++id)
        if (id != j.id && (mask & (1u << id)) && (j.flags & capability::MemberBetaBit(id)))
            NetLinkNotePeerEdition(id, capability::kEditionBeta);
    g_partyMask = mask;
    if (g_joined && !moved) return;
    g_party.playerId = j.id;
    g_joined = true;
    g_activePeer = CanonicalPeer();
    if (moved) PartyPlayersInit();  // its local and extra players follow our new id
    LogLine("party link: joined the host's party as P%u (the party: %s)%s", j.id + 1u, MaskText(mask),
        g_isGuest ? " through the first game on this PC" : "");
}

// A gateway: a hello of the second game on this PC (on the guest socket). The host takes it as a hello; a friend that
// is in the party passes it on to the host, marked, and remembers where the second game is for the answers.
void GatewayOnGuestJoin(JoinPacket j, const sockaddr_in& from) {
    if (!MatchesBuildStamp(j.version, j.build) || j.nonce == 0 || (j.flags & kJoinViaGateway)) return;
    if (j.kind == kJoinGone && (g_party.playerId == 0 || (g_guest.bound && g_guest.nonce == j.nonce))) {
        NetLinkGuestClosed();  // the second game's own Leave: its place is free at once
        return;
    }
    if (j.kind != kJoinHello) return;
    if (g_party.playerId == 0) {
        OnJoin(j, from, 0, true);
        return;
    }
    if (!g_joined) return;  // not in the party ourselves yet: it asks again
    const ULONGLONG now = GetTickCount64();
    if (g_guest.bound && g_guest.nonce != j.nonce && now - g_guest.heardMs <= kMemberSilentMs) {
        JoinPacket full = j;  // one second game per PC: the one here before is still playing
        full.kind = kJoinFull;
        full.mask = 0;
        full.count = g_party.limit;
        full.flags = JoinFlags(0);  // our edition, not the second game's
        SendGuestSocket(from, &full, sizeof(full));
        return;
    }
    if (!g_guest.bound || g_guest.nonce != j.nonce) {
        ForgetGuest();
        g_guest.bound = true;
        g_guest.nonce = j.nonce;
        LogLine("party link: the second game on this PC asks to join (nonce %08X): passing its hello on to the host", j.nonce);
    }
    g_guest.addr = from;
    g_guest.heardMs = now;
    j.flags |= kJoinViaGateway;
    SendWireMember(0, &j, sizeof(j));
}

// One datagram of the online party: a join packet (handled here), an envelope for another player (the host passes
// it on) or one for us (true: `packet` is it, its sender bound to where it came from). `viaGuest`: it came on our
// guest socket (the second game on this PC).
bool OnlineReceive(const char* buf, int n, const sockaddr_in& from, std::uint64_t steam, PartyLinkPacket& packet,
                   bool viaGuest = false) {
    std::uint32_t magic = 0;
    if (n >= 4) std::memcpy(&magic, buf, 4);
    if (magic == kJoinMagic) {
        JoinPacket j;
        if (ReadJoin(buf, n, j)) {
            if (viaGuest) GatewayOnGuestJoin(j, from);
            else OnJoin(j, from, steam, false);
        }
        return false;
    }
    if (n <= 0 || !PartyLinkDecodeOnline(g_party, buf, static_cast<std::size_t>(n), packet)) return false;
    const ULONGLONG now = GetTickCount64();
    if (g_party.playerId != 0) {  // a friend hears the host only (the host passes the other friend's on)
        if (viaGuest) {  // the second game on our PC: for us, else on to the host as it came
            if (!g_joined || !g_guest.welcomed || packet.senderId != g_guest.id || !SameAddress(g_guest.addr, from))
                return false;
            g_guest.heardMs = now;
            if (packet.recipientId == g_party.playerId) return true;
            SendWireMember(0, buf, n);
            return false;
        }
        if (!g_joined || !SameSource(g_members[0], from, steam)) return false;
        g_members[0].heardMs = now;
        if (packet.recipientId == g_party.playerId) return true;
        if (g_guest.welcomed && packet.recipientId == g_guest.id) SendGuestSocket(g_guest.addr, buf, n);  // for it
        return false;
    }
    // The host: a friend speaks only as itself (its gateway also for the second game behind it).
    Member& m = g_members[packet.senderId];
    if (!SameTransport(m, from, steam, viaGuest)) {
        if (m.bound && now - g_spoofLogMs > 10000) {
            LogLine("party link: dropped an envelope from P%u that didn't come from where P%u plays", packet.senderId + 1u,
                packet.senderId + 1u);
            g_spoofLogMs = now;
        }
        return false;
    }
    m.heardMs = now;
    if (packet.recipientId == 0) return true;
    SendWireMember(packet.recipientId, buf, n);  // for the other friend: on as it came
    return false;
}

// Every frame (co-op on or off): a friend's hello to the host, twice a second until a party host welcomes it,
// then every 2 s (the host's answers keep the party's players fresh here, and tell the host we are still there). In
// two-player co-op every 2 s too, in case the host runs a party of 3 to 5.
void PartyJoinStep() {
    const bool probing = g_probeParty && !g_party.enabled;
    if (!probing && (!PartyOnline() || g_party.playerId == 0)) return;
    if (g_useSteam) {
        const std::uint64_t host = SteamPartyPeerId();  // Join Game can name the host later
        if (host != g_members[0].steam) {
            g_joined = false;
            g_guest.welcomed = false;  // our second game asks again through us once we are back in
        }
        if (g_members[0].bound != (host != 0) || g_members[0].steam != host) ++g_members[0].generation;
        g_members[0].bound = host != 0;
        g_members[0].steam = host;
    } else if (probing) {
        if (g_members[0].bound != g_peerAddrKnown || !SameAddress(g_members[0].addr, g_peerAddress)) ++g_members[0].generation;
        g_members[0].bound = g_peerAddrKnown;
        g_members[0].addr = g_peerAddress;
    }
    const ULONGLONG now = GetTickCount64();
    // A second game asks twice a second until it is in (its gateway may only now have joined the party).
    if (!g_members[0].bound || now - g_helloMs < (g_joined || (probing && !g_isGuest) ? 2000u : 500u)) return;
    g_helloMs = now;
    JoinPacket hello {kJoinMagic, kWireProtocolVersion, kThisBuild, kJoinHello, g_joined ? g_party.playerId : g_wantId, 0, 0,
                      g_isGuest ? g_nonce : 0u, JoinFlags(0)};
    PutCode(hello);
    // Without a code (a network, an invite) the size every build reads, so an older host can answer "another version".
    SendWireMember(0, &hello, hello.code[0] ? static_cast<int>(sizeof(hello)) : kJoinBase);
}

// A friend whose host closed its party (kJoinClosed): at the title it leaves as its own Leave does (back to no role, its
// saves back), so the next invite or code can bring it into the host's new party. In a world it waits: a leave
// works at the title only. True when it left. A friend that left by itself meanwhile has no flag (ForgetSession).
bool LeaveWhenHostClosed() {
    if (!g_hostClosed || !g_hasRole || g_isGuest || NetLinkPlayerId() == 0 || !GameAtTitle()) return false;
    LogLine("party link: leaving the party because its host closed it");
    NetLinkLeave();  // clears g_hostClosed through ForgetSession
    return true;
}

// A friend in two-player co-op: the host answered our hello, so it runs the online party (3 to 6): we join it.
// Nothing has started yet (the hello is answered at the title too), so the party's players start here.
void ProbeAnswer(const char* buf, int n, const sockaddr_in& from, std::uint64_t steam) {
    JoinPacket j;
    if (!ReadJoin(buf, n, j) || !SameSource(g_members[0], from, steam)) return;
    if (j.kind == kJoinOtherBuild && j.nonce == (g_isGuest ? g_nonce : 0u)) {  // read before the stamp check: it is the host's
        if (j.version == kWireProtocolVersion) NetLinkNotePeerEdition(0, capability::EditionFromJoinFlags(j.flags));
        HostSaysOtherBuild();
        MatchesBuildStamp(j.version, j.build);
        return;
    }
    if (!MatchesBuildStamp(j.version, j.build)) return;
    if (j.kind == kJoinClosed && j.nonce == 0 && !g_isGuest) {  // our two-player host left its party (NetLinkLeave)
        if (!g_hostClosed) LogLine("party link: the host left its party: leaving it too, at the title");
        if (!g_hostClosed) g_hostClosedMs = GetTickCount64();
        g_hostClosed = true;
        return;
    }
    if (j.kind == kJoinRemoved && j.nonce == 0 && !g_isGuest) {  // we asked again after the host had removed us
        OnRemoved();
        return;
    }
    if (j.nonce != (g_isGuest ? g_nonce : 0u) || j.kind == kJoinGone || j.kind == kJoinClosed) return;  // not an answer to our own hello
    NetLinkNotePeerEdition(0, capability::EditionFromJoinFlags(j.flags));
    if (j.kind == kJoinFull) {
        if (!g_partyFull) LogLine("party link: the host's party is full");
        g_partyFull = true;
        g_fullSize = j.count;
        return;
    }
    if (j.kind == kJoinCode) {
        KeepCode(j);
        return;
    }
    if (!WelcomeOk(j)) return;
    g_party = PartyLinkConfig {};
    g_party.enabled = true;
    g_party.playerId = j.id;
    g_party.count = static_cast<std::uint8_t>(session_cap::PartyRoom(j.count, j.mask | 1u | (1u << j.id), 0));
    g_party.limit = j.count;
    g_party.wantId = g_wantId;
    g_party.session = kThisBuild;
    LogLine("party link: the host plays the online %u-player party: switching to it", j.count + 0u);
    OnJoin(j, from, steam, false);
    PartyPlayersInit();
    CharacterSkinPartyOn();
}

// One datagram from the guest socket (the second game on this PC), -1: none waiting.
int ReadGuestSocket(char* buf, int size, sockaddr_in& from) {
    if (g_guestSock == INVALID_SOCKET) return -1;
    int fromLen = sizeof(from);
    const int n = recvfrom(g_guestSock, buf, size, 0, reinterpret_cast<sockaddr*>(&from), &fromLen);
    return n == SOCKET_ERROR ? -1 : n;
}

// From the guest socket only the online party's own datagrams count: hellos and envelopes ("KH2+", "K2PL").
bool GuestDatagramOk(const char* buf, int n) {
    if (!PartyOnline() || g_isGuest || n < 4) return false;
    std::uint32_t magic;
    std::memcpy(&magic, buf, 4);
    return magic == kJoinMagic || magic == 0x4C50324Bu;
}

// Message kinds that ReadIncomingPackets routes to other modules (the four bytes are "KH2" plus a letter, little endian).
constexpr std::uint32_t kRxDebug = 0x4432484B;            // "KH2D": test command
constexpr std::uint32_t kRxClaim = 0x4532484B;            // "KH2E": the friend hit one of our enemies
constexpr std::uint32_t kRxParts = 0x6832484B;            // "KH2h": the host's part-boss part HPs
constexpr std::uint32_t kRxScriptCalls = 0x5632484B;      // "KH2V": the host's enemy script calls
constexpr std::uint32_t kRxScriptCallsCopy = 0x3232484B;  // "KH22": the same calls again, on the reliable link
constexpr std::uint32_t kRxRunningEffects = 0x3D32484B;   // "KH2=": the effects that run at the host, after a gap
constexpr std::uint32_t kRxStates = 0x5932484B;           // "KH2Y": the host's effect and rotation states
constexpr std::uint32_t kRxMotion = 0x4D32484B;           // "KH2M": Limit / spell / reaction-command motion
constexpr std::uint32_t kRxReaction = 0x4332484B;         // "KH2C": reaction command offered / used
constexpr std::uint32_t kRxGrab = 0x4232484B;             // "KH2B": an enemy grabbing our copy in the host's game
constexpr std::uint32_t kRxSharedMove = 0x5832484B;       // "KH2X": a boss move both players play
constexpr std::uint32_t kRxLimit = 0x4932484B;            // "KH2I": a player's Limit
constexpr std::uint32_t kRxLimitFiles = 0x6B32484B;       // "KH2k": a player's Limit files (limit_preload.cpp)
constexpr std::uint32_t kRxEnemyScale = 0x7332484B;  // KH2s: the host's enemy HP percent
constexpr std::uint32_t kRxTalkVote = 0x7632484B;    // "KH2v": a story talk vote (talk_vote.cpp)
constexpr std::uint32_t kRxStorySync = 0x7732484B;   // "KH2w": the host's story flags (story_sync.cpp)
constexpr std::uint32_t kRxNameTag = 0x6E32484B;     // "KH2n": a player's name (name tags)
constexpr std::uint32_t kRxLockon = 0x6C32484B;           // "KH2l": a player's target marker
constexpr std::uint32_t kRxHolds = 0x4F32484B;            // "KH2O": a Drive Form / summon holds a companion's place
constexpr std::uint32_t kRxSummon = 0x5532484B;           // "KH2U": a player's summon and its pose (summon_sync.cpp)
constexpr std::uint32_t kRxHitFx = 0x7832484B;            // "KH2x": a hit burst of a player's Limit (hit_fx_mirror.cpp)
constexpr std::uint32_t kRxLimitFigures = 0x3C32484B;     // "KH2<": what a player's Limit puts in the room besides him (summon_sync.cpp)
constexpr std::uint32_t kRxBodyFx = 0x3932484B;           // "KH29": what runs on a player's Sora and Keyblades (body_fx.cpp)
constexpr std::uint32_t kRxOwnFx = 0x3332484B;            // "KH23": the effects a player's summon, Limit or Drive runs (own_fx.cpp)
constexpr std::uint32_t kRxRideMove = 0x3432484B;         // "KH24": a player's move with its own glider (ride_moves.cpp)
constexpr std::uint32_t kRxLevelUp = 0x3832484B;          // "KH28": what a player's level-up brought it (level_ups.cpp)
constexpr std::uint32_t kRxCompanion = 0x5332484B;        // "KH2S": companion status
constexpr std::uint32_t kRxGummiMission = 0x4A32484B;     // "KH2J": a Gummi mission in the other game
constexpr std::uint32_t kRxWorldMapButtons = 0x3A32484B;  // "KH2:": the host's World Map buttons
constexpr std::uint32_t kRxGummiLobby = 0x6732484B;       // "KH2g": Gummi Menu state and Ready
constexpr std::uint32_t kRxGummiShip = 0x6632484B;        // "KH2f": a player's Gummi ship
constexpr std::uint32_t kRxGummiBlueprint = 0x6232484B;   // "KH2b": a player's blueprint
constexpr std::uint32_t kRxGummiShare = 0x2A32484B;       // "KH2*": a player's damage to the Gummi enemies (gummi_share.cpp)
constexpr std::uint32_t kRxMissionState = 0x4E32484B;     // "KH2N": the host's mission timer, counters, gauges
constexpr std::uint32_t kRxChest = 0x7432484B;            // "KH2t": a chest someone opened
constexpr std::uint32_t kRxLineup = 0x7932484B;           // "KH2y": the host's party members / a friend's Party screen choice
constexpr std::uint32_t kRxPartyVote = 0x2832484B;        // "KH2(": a friend's vote to skip, retry or load (party_vote.cpp)
constexpr std::uint32_t kRxPartyVoteCount = 0x2932484B;   // "KH2)": the host's count of those votes
constexpr std::uint32_t kRxPause = 0x6D32484B;            // "KH2m": a guest tells the host it is in its own pause window (pause_sync.cpp)
constexpr std::uint32_t kRxPartyPause = 0x6332484B;       // "KH2c": the host's party pause decision (pause_sync.cpp)
constexpr std::uint32_t kRxAllyMoves = 0x3632484B;        // "KH26": what the host's allies do (ally_moves.cpp)
constexpr std::uint32_t kRxRikuHold = 0x3732484B;         // "KH27": the player Final Xemnas holds steers Riku (riku_hold.cpp)
constexpr std::uint32_t kRxReadyMenu = 0x3532484B;        // "KH25": Ready in the menu before a fight (ready_menu.cpp)
static_assert(kRxReaction == kTagReaction && kRxGrab == kTagGrab && kRxSharedMove == kTagSharedMove,
    "pause_sync.hpp's list of the packets dropped in a guest's own window must name these tags");
constexpr std::uint32_t kRxGameOver = 0x4732484B;         // "KH2G": the host's Game Over screen and choice
constexpr std::uint32_t kRxGear = 0x7132484B;             // "KH2q": a player's equipment
constexpr std::uint32_t kRxSession = 0x6532484B;          // "KH2e": Eternal Session with another player
constexpr std::uint32_t kRxResult = 0x7232484B;           // "KH2r": the leader's Retry / Quit
constexpr std::uint32_t kRxMickey = 0x5A32484B;           // "KH2Z": Mickey's roll and rescue
constexpr std::uint32_t kRxLoadBarrier = 0x4C32484B;      // "KH2L": both games leave a load together
constexpr std::uint32_t kRxSceneSync = 0x5432484B;        // "KH2T": walk-in story scene areas
constexpr std::uint32_t kRxDialogue = 0x6432484B;         // "KH2d": dialogue
constexpr std::uint32_t kRxSharedProgress = 0x7032484B;   // "KH2p": shared progress
constexpr std::uint32_t kRxSkip = 0x4B32484B;             // "KH2K": the host skipped a cutscene
constexpr std::uint32_t kRxPartyRules = 0x7532484B;       // "KH2u": the host's party rules (party_rules.cpp)
constexpr std::uint32_t kRxRoomRolls = 0x6F32484B;        // "KH2o": the host's room script seeds (room_rolls.cpp)
constexpr std::uint32_t kRxStock = 0x6932484B;            // "KH2i": the party's shared item stock (stock_sync.cpp)
constexpr std::uint32_t kRxStatus = 0x6A32484B;           // "KH2j": a player's status block (status_rules.hpp)
constexpr std::uint32_t kRxReliable = 0x5032484B;         // "KH2P": the reliable wrapper (reliable_link.cpp)
constexpr std::uint32_t kRxDebugSelftest = 0x3132484B;    // "KH21": reliable-link selftest message (KH2COOP_DEBUG only)
constexpr std::uint32_t kRxSessionSettings = 0x7A32484B;  // "KH2z": the host's WORLD settings (session_settings.cpp)
constexpr std::uint32_t kRxEntityMade = 0x3032484B;       // "KH20": the host made an entity with a factory or a script (world_sync.cpp)
static_assert(kRxReliable == kReliableTag && kRxDebugSelftest == kReliableSelftestTag, "reliable_link.hpp tags");
static_assert(kRxStatus == status::kStatusTag, "status_rules.hpp tag");
static_assert(kRxSessionSettings == session_settings::kSessionSettingsTag, "session_settings_rules.hpp tag");

// Whatever way ReadIncomingPackets is left, the active sender goes back to the canonical peer.
struct ActivePeerReset {
    ~ActivePeerReset() {
        g_activePeer = CanonicalPeer();
        g_receiving = false;
    }
};

// What a guest accepts from another guest. Only player 1 owns the world, missions, progression and story choices, so
// those are dropped from other guests; avatar, hit, heal, pause, Limit, spell and similar messages stay
// peer-addressed, and every player's Gummi ship and blueprint are their own too.
bool GuestMayRelay(std::uint32_t magic) {
    switch (magic) {
        case kAvatarTag:
        case kHitTag:
        case kHealTag:
        case kPingTag:
        case kFeatureTag:
        case kRxGummiMission:
        case kRxGummiShip:
        case kRxGummiBlueprint:
        case kRxGummiShare:
        case kRxSession:
        case kRxGear:
        case kRxMotion:
        case kRxLimit:
        case kRxLimitFiles:
        case kRxLockon:
        case kRxNameTag:  // each player's own name (name_tags.cpp)
        case kRxHolds:
        case kRxSummon:   // each player's own summon (summon_sync.cpp)
        case kRxHitFx:    // each player's own Limit's hit bursts (hit_fx_mirror.cpp)
        case kRxRideMove:
        case kRxLevelUp:  // each player's own
        case kRxLimitFigures:  // the extra figures of each player's own Limit (summon_sync.cpp)
        case kRxBodyFx:   // the effects on each player's own Sora (body_fx.cpp)
        case kRxOwnFx:    // the effects of each player's own summon, Limit or Drive (own_fx.cpp)
        case kRxMickey:
        case kRxStatus:    // each player's own status (status_rules.hpp)
        case kRxReliable:  // the inner kind is checked again after unwrapping (NetLinkDispatchInner)
            return true;
        case kRxDebugSelftest: return g_debugCmds;
        default:
            return false;
    }
}

// These older channels bind their single remote state to the canonical puppet, so another sender must not take over
// that actor's reaction, grab or shared move. The exception is a reaction command a friend used at the host,
// which reaction_sync.cpp runs against that sender's own copy. (Motion, Limit, holds, companion gains, Mickey and
// Eternal Session are per sender and are not in this list.)
bool OnlyCanonicalMayUse(std::uint32_t magic, unsigned sender) {
    const bool friendReaction = magic == kRxReaction && g_party.playerId == 0 && sender != 0;
    if (friendReaction || sender == CanonicalPeer()) return false;
    return magic == kRxReaction || magic == kRxGrab || magic == kRxSharedMove;
}

// A party datagram arrives in an envelope: check it, name the sender (g_activePeer), and leave the payload in buf with
// its size in n and its kind in magic. False = drop the datagram.
bool UnwrapPartyDatagram(char* buf, int& n, std::uint32_t& magic, const sockaddr_in& from, std::uint64_t steamFrom,
                         bool viaGuest) {
    PartyLinkPacket packet {};
    if (!OnlineReceive(buf, n, from, steamFrom, packet, viaGuest)) return false;
    g_activePeer = packet.senderId;
    g_receiving = true;
    n = static_cast<int>(packet.payloadSize);
    std::memmove(buf, packet.payload, packet.payloadSize);
    if (n < 10) return false;
    std::memcpy(&magic, buf, 4);

    const bool guestSender = g_party.playerId != 0 && packet.senderId != 0;
    if (guestSender && !GuestMayRelay(magic)) return false;
    return !OnlyCanonicalMayUse(magic, packet.senderId);
}

// One datagram from the link itself (Steam or the UDP socket). False = nothing more to read now.
bool ReadLinkDatagram(char* buf, int capacity, sockaddr_in& from, std::uint64_t& steamFrom, int& n) {
    if (g_useSteam) {
        n = SteamPartyReceiveFrom(buf, capacity, steamFrom);
        return n > 0;
    }
    int fromLen = sizeof(from);
    n = recvfrom(g_udpSocket, buf, capacity, 0, reinterpret_cast<sockaddr*>(&from), &fromLen);
    return n != SOCKET_ERROR;  // would-block: the queue is drained (or ICMP port-closed noise)
}

// The host's poses or party state reached us: a friend told "full" on the two-player link is in after all.
void NoteHostData() {
    if (places::HostDataEndsRefusal(g_party.enabled, g_hostRole)) g_partyFull = false;
}

// Lobby packets keep the link alive, but not a friend's while its host plays alone.
void NoteLobbyArrival() {
    NoteHostData();
    if (PartyHostPlaysAlone()) return;
    g_lobbyArrivalMs = GetTickCount64();
    g_lobbySeen = true;
}

// The party lobby (party_save.cpp).
void HandleLobby(char* buf, int n, const sockaddr_in& from) {
    const bool fromOtherAddress = from.sin_addr.s_addr != g_peerAddress.sin_addr.s_addr || from.sin_port != g_peerAddress.sin_port;
    // Only the leader's save from the address we were pointed at counts.
    if (!g_useSteam && !PartyOnline() && g_peerAddrKnown && !g_adoptPeer && fromOtherAddress) return;
    if (!g_useSteam && PartyLooksLikeState(buf, n)) AdoptPeerAddress(from);  // stray datagrams must not become the partner
    PartySaveOnPacket(buf, n);
    NoteLobbyArrival();
}

void HandleAvatar(const char* buf, int n, const sockaddr_in& from) {
    if (!capability::TailTolerant(n, sizeof(PoseDatagram))) {
        MatchesBuildStamp(0, 0);
        return;
    }
    PoseDatagram p;
    std::memcpy(&p, buf, sizeof(p));
    if (!MatchesBuildStamp(p.version, p.build)) return;
    if (!packet_checks::PositionOk(p.pos) || !packet_checks::YawOk(p.angle) || !packet_checks::ClipTimeOk(p.motionTime) ||
        !packet_checks::AllFiniteWithin(p.vel, 3, packet_checks::kMaxCoord)) {
        static unsigned dropped = 0;  // our own game never sends one (CleanOwnPose)
        if (++dropped <= 3 || dropped % 1000 == 0)
            LogLine("avatar link: a pose with impossible numbers dropped (seq %u, clip time %g, facing %g; %u so far)", p.seq,
                    static_cast<double>(p.motionTime), static_cast<double>(p.angle), dropped);
        return;
    }
    if (g_hostClosed && !g_hostRole && GetTickCount64() - g_hostClosedMs > kClosedWelcomeMs) {
        // Our host left its party while we were in a world, then played again with us (a two-player session sends no
        // welcome; its old socket closed at the Leave, so a pose this late is its next session's): we stay in it.
        g_hostClosed = false;
        LogLine("party link: the host plays with us again (its next session): staying in it");
    }
    AdoptPeerAddress(from);
    NoteHostData();
    ApplyRemotePose(p);
}

// A status block ("KH2j"). The sender is the envelope's (NetLinkReceivePlayerId), never a field of the payload.
void StatusOnPacket(const char* buf, int n) {
    if (n < static_cast<int>(sizeof(status::StatusBlock))) return;
    status::StatusBlock b;
    std::memcpy(&b, buf, sizeof(b));
    if (b.magic != status::kStatusTag) return;
    if (!MatchesBuildStamp(b.version, b.build)) return;
    const unsigned id = NetLinkReceivePlayerId();
    if (id >= static_cast<unsigned>(kPartyPlayerCount)) return;
    if (!status::Newer(b.statusSeq, g_statusNewest[id], g_statusNewestHave[id])) return;
    g_statusNewest[id] = b.statusSeq;
    g_statusNewestHave[id] = true;
    const status::PeerStatus old = g_peerStatus[id];
    const bool had = g_peerStatusHave[id];
    status::PeerStatus& ps = g_peerStatus[id];
    ps.level = b.level; ps.form = b.form; ps.antiForm = b.antiForm; ps.summon = b.summon; ps.limit = b.limit; ps.lucky = b.lucky;
    ps.body = b.body; ps.driveCur = b.driveCur; ps.driveMax = b.driveMax;
    ps.weapon = b.weapon; ps.armor = b.armor; ps.accessory = b.accessory;
    ps.strength = b.strength; ps.magic = b.magicStat; ps.defense = b.defense;
    ps.guard = b.guard;
    ps.statusSeq = b.statusSeq;
    ps.recvMs = NowMs();
    g_peerStatusHave[id] = true;
    if (!had || old.level != ps.level || old.form != ps.form || old.antiForm != ps.antiForm || old.summon != ps.summon ||
        old.limit != ps.limit)
        LogLine("status: P%u level %u form %u anti %u summon %u limit %u", id + 1u, ps.level, ps.form, ps.antiForm, ps.summon, ps.limit);
}

void HandlePing(const char* buf) {
    RttProbeDatagram ping;
    std::memcpy(&ping, buf, sizeof(ping));
    if (!MatchesBuildStamp(ping.version, ping.build)) return;
    if (ping.kind == 0) {  // a request: echo it back as the answer
        ping.kind = 1;
        ping.shownMs = static_cast<std::uint16_t>(Stream().DelayMs());
        SendTo(g_party.enabled ? g_activePeer : kPartyBroadcast, &ping, sizeof(ping));
    } else {  // an answer: the round trip is now minus the stamp we sent
        g_roundTripMs = static_cast<int>(NowMs() - ping.senderMs);
        const unsigned id = NetLinkReceivePlayerId();
        if (id == 0) g_hostAnswerMs = g_roundTripMs, g_hostShowsUsMs = ping.shownMs;
        if (id < kPartyPlayerCount) {
            PingOf& p = g_pingOf[id];
            const std::uint32_t now = NowMs();
            const float ms = static_cast<float>(g_roundTripMs);
            p.ms = p.at && now - p.at < kPingOldMs ? p.ms + (ms - p.ms) * 0.2f : ms;
            p.at = now ? now : 1;
        }
    }
}

// Another game is in that slot than the one we knew (it restarted, or left and joined again): what we kept about the old
// one goes, and with its caps unknown again the caps-known hooks send the host's settings and made entities once more. The
// reliable channel resets itself on the new nonce (ReliableSetPeerNonce).
void PeerIsNew(unsigned slot) {  // the capability slot, not always the player id
    const unsigned id = peer_restart::PlayerIdOf(g_party.enabled, slot, CanonicalPeer());
    LogLine("avatar link: P%u's game is a new one (restart or rejoin): starting its state over", id + 1u);
    ForgetMemberCaps(static_cast<int>(slot));
    g_mixedParty.Forget(id);
    // Here and not in PlayerGameIsNew: the host sends its set once per new caps, so a later reset would lose it.
    if (peer_restart::HostIsNew(id, g_hostRole)) SessionSettingsClear();
    PlayerGameIsNew(id);
}

void HandleFeatures(const char* buf, int n) {
    if (n < kFeatureV9Size) return;
    CapabilityDatagram feat {};  // zeroed: a datagram shorter than the v10 layout leaves caps 0, edition 0, nonce 0
    std::memcpy(&feat, buf, std::min(static_cast<std::size_t>(n), sizeof(feat)));
    if (!MatchesBuildStamp(feat.version, feat.build)) return;
    CharacterSkinPeerLook(g_party.enabled ? static_cast<int>(g_activePeer) : -1, feat.look);

    const unsigned who = g_party.enabled && g_activePeer < kPartyPlayerCount ? g_activePeer : 0;
    // Capabilities, edition and link nonce: before the same-settings early return below, which skips the rest of this
    // function for every datagram after the first.
    const bool hasTail = n >= static_cast<int>(offsetof(CapabilityDatagram, linkNonce) + sizeof(feat.linkNonce));
    if (hasTail && peer_restart::NewOccupant(g_peerNonce[who], feat.linkNonce)) PeerIsNew(who);
    const std::uint32_t oldCaps = g_peerCaps[who];
    if (hasTail) g_peerNonce[who] = feat.linkNonce;
    g_peerCaps[who] = hasTail ? feat.caps : 0;
    g_peerEdition[who] = static_cast<std::int8_t>(hasTail ? capability::EditionFromWire(feat.edition) : capability::kEditionUnknown);
    if (session_cap::InstallIdsComparable(EditionIsBeta(), g_peerEdition[who]))
        InstallCheckPeerData(static_cast<int>(peer_restart::PlayerIdOf(g_party.enabled, who, CanonicalPeer())), feat.data);
    ReliableSetPeerNonce(static_cast<int>(who), hasTail ? feat.linkNonce : 0);  // releases the queue held for this member
    if (capability::CapsBecameKnown(oldCaps, g_peerCaps[who])) {
        for (int i = 0; i < g_capsKnownHookCount; ++i) g_capsKnownHooks[i](static_cast<int>(who));
    }
    if (!g_capsLogged[who]) {
        g_capsLogged[who] = true;
        const int e = g_peerEdition[who];
        LogLine("avatar link: P%u caps 0x%X edition %s, source %08X (%s)", who + 1u, g_peerCaps[who],
            e == capability::kEditionBeta ? "beta" : (e == capability::kEditionFull ? "full" : "unknown"), feat.source,
            feat.source == kSourceId ? "the same as ours" : "another version than ours, with the same link number");
    }
    if (feat.bits == g_peerFeatureMasks[who]) return;
    g_peerFeatureMasks[who] = feat.bits;
    // The mask still tells the old features apart for the log. Which settings differ, and which value the session uses,
    // is session_settings.cpp's job now (the host's WORLD set); the notice comes from there (NetLinkRaiseSettingsNotice).
    LogLine("avatar link: peer feature mask %08x (ours %08x)", feat.bits, g_ownFeatureMask);
}

// The host: a friend heard again after a silence gets the standing state again, as a new game does.
void ServeReturnedMembers() {
    static unsigned was = 0;
    const bool party = PartyOnline();
    if (!g_hostRole || (party && g_party.playerId != 0)) {
        was = 0;
        return;
    }
    const unsigned here = peer_restart::HeardSlots(party, PartyMask(), NetLinkPeerAgeMs() < kMemberSilentMs);
    unsigned known = 0;
    for (unsigned slot = 0; slot < kPartyPlayerCount; ++slot)
        if (g_peerCaps[slot]) known |= 1u << slot;
    const unsigned back = peer_restart::CameBack(was, here, known);
    was = here;
    for (unsigned slot = 0; slot < kPartyPlayerCount; ++slot) {
        if (!((back >> slot) & 1)) continue;
        LogLine("party link: P%u is heard again: sending it what it may have missed",
            peer_restart::PlayerIdOf(party, slot, CanonicalPeer()) + 1u);
        for (int i = 0; i < g_capsKnownHookCount; ++i) g_capsKnownHooks[i](static_cast<int>(slot));
    }
}

// The mismatch notice, once the information window can show it.
void ShowSettingsNoticeWhenCalm() {
    if (!g_settingsNotice[0]) return;
    if (ChestSyncShowText(g_settingsNotice, kSettingsNoticeIcon)) {
        LogLine("notice: %s", g_settingsNotice);
        g_settingsNotice[0] = 0;
    }
}

// The friend hit our player.
void HandleHit(const char* buf) {
    HitMsg hit;
    std::memcpy(&hit, buf, sizeof(hit));
    if (!MatchesBuildStamp(hit.version, hit.build) || !IsNewHitSerial(hit.serial)) return;
    if (PauseShareInOwnWindow()) {  // our own pause window while the party plays on: our Sora is protected there
        LogLine("peer says our player was hit: %d damage (hit #%u) IGNORED: we are in our own pause window", hit.amount, hit.serial);
        return;
    }
    if (RoomFollowAtWeaponChoice()) {  // the host's game is in the fight after its own choice: none of its enemies are here
        LogLine("peer says our player was hit: %d damage (hit #%u) IGNORED: we are choosing our weapon", hit.amount, hit.serial);
        return;
    }
    LogLine("peer says our player was hit: %d damage (hit #%u, details %08X)", hit.amount, hit.serial,
        static_cast<unsigned>(hit.info));
    ProxyOnPeerHit(hit.amount, hit.source, hit.info, hit.shape);
}

// The friend healed our player (HitMsg layout).
void HandleHeal(const char* buf) {
    HitMsg heal;  // damage = the heal in % of max HP (of max MP for source 4), react = the source (1 Cure, 2 item,
                  // 3 save point, 4 an item's MP part)
    std::memcpy(&heal, buf, sizeof(heal));
    if (!MatchesBuildStamp(heal.version, heal.build) || !IsNewHitSerial(heal.serial)) return;
    // A save point heals every 5 s, also at full HP: one line in kSaveHealLogEvery, with a count.
    static unsigned s_saveHealsSeen = 0;
    if (heal.source == 3) {
        if (s_saveHealsSeen++ % kSaveHealLogEvery == 0)
            LogLine("peer healed our player: %d%% of max HP (their save point, #%u; save-point heal no. %u)", heal.amount, heal.serial,
                s_saveHealsSeen);
    } else {
        LogLine("peer healed our player: %d%% of max %s (%s, #%u)", heal.amount, heal.source == 4 ? "MP" : "HP",
            heal.source == 1 ? "Cure" : "item", heal.serial);
    }
    ProxyOnPeerHeal(heal.amount, heal.source);
}

// Test commands are accepted only when KH2COOP_DEBUG is on and they come from this PC.
bool DebugCommandAllowed(const sockaddr_in& from) { return g_debugCmds && ntohl(from.sin_addr.s_addr) == 0x7F000001; }

// "KH2D" {u32 magic, i32 who, i32 amount}: the debug commands.
void HandleDebugShort(const char* buf) {
    std::int32_t who, amount;
    std::memcpy(&who, buf + 4, 4);
    std::memcpy(&amount, buf + 8, 4);
    switch (who) {
        case 27: StoryStepDebugCupComplete(); return;
        case 35:  // seqrestart: our packets count from 1 again, as in a restarted game
            LimitShareDebugRestart();
            AllyPlaceDebugRestart();
            PartyGearDebugRestart();
            SkipShareDebugRestart();
            PauseShareDebugRestart();
            return;
        case 50: SkipShareDebugQuiet(amount != 0); return;  // skipquiet <0|1>: our cutscene-skip notices are not sent
        case 51:  // ffroom [world room door] [pass]: the game asks for that room change (default: all 0xFF, as an unset cutscene end)
            LogLine("debug command: a room request for world 0x%02X room 0x%02X door 0x%02X (skip window %s)", amount & 0xFF,
                (amount >> 8) & 0xFF, (amount >> 16) & 0xFF, ((amount >> 24) & 1) != 0 ? "opened first" : "as it is");
            RoomFollowDebugBadRequest(static_cast<std::uint8_t>(amount & 0xFF), static_cast<std::uint8_t>((amount >> 8) & 0xFF),
                                      static_cast<std::uint8_t>((amount >> 16) & 0xFF), ((amount >> 24) & 1) != 0);
            return;
        case 52: RoomFollowDebugHoldFollow(amount != 0); return;  // followhold <0|1>: our follow of the host does not start
        case 55: RikuHoldDebug(amount); return;  // rikuhold <1 grab | 2 Riku's HP to 1 | 5 we fall | 6 the Lingering Will's bow | 652-654 a command>
        case 56: NoticeDebug(amount); return;  // notice <0 short | 1 the longest>: a message at the top of the screen
        case 54: ProxyDebugItem(amount); return;  // itemuse <item> [player]: our Sora uses it, on himself or on that player's copy
        case 53: FormLookDebugDropDriveArea(); return;  // dropdrive: the game's drop(5000), as its Limit reload does
        case 36: PartyGearDebugEdit(amount); return;   // gearedit <player>
        case 41:  // partyleave: as the lobby's Leave the Party
            LogLine("debug command: leave the party");
            NetLinkLeave();
            return;
        case 49:  // partyrehost <players>: leave, then host a network party of that size on the same port, as the ONLINE
                  // menu's Host does once co-op is off (the debug channel closes with the link, so one command does both)
            LogLine("debug command: leave the party, then host a party of %d on port %d", amount, g_boundPort);
            g_debugRehostPort = g_boundPort;
            NetLinkLeave();
            if (!g_hasRole) g_debugRehostPlayers = amount;  // a refused Leave (away from the title) hosts nothing later
            else LogLine("debug command: the leave didn't happen: no new party");
            return;
        case 40: PartyRulesDebug(amount); return;      // rule <id> <value> | rule show (party_rules.cpp)
        case 39: ResultSyncDebugPick(amount); return;  // resultpick <3 Retry | 4 Quit>
        case 38: HeapGuardDebugBlock(amount & 0xFFFF, (amount >> 16) & 0x7FFF); return;  // heapblock <KB> <frames>
        case 37:  // seat <n>: this game's input seat as Add a Player gives it (-2 the keyboard, 0-3 a pad, -1 as started)
            LogLine("debug command: input seat %d", amount);
            InputAssignSeat(amount);
            return;
        case 34: LockonSyncDebugTint(amount); return;  // locktint r g b
        case 33:  // lockmarks <styles> [player]: marker styles beside our Sora
            LockonSyncDebugGallery(amount == -1 ? -1 : (amount & 0xFFFFFF) | 0xFF000000,
                                   amount == -1 ? -1 : ((amount >> 24) & 0xFF) - 1);
            return;
        case 28: ProxyDebugMotion(amount); return;        // motion <id>: copies play that motion (-1 = their own again)
        case 47: LimitShareDebugPage(amount); return;     // limitpage | limitpage mp <n|max>
        case 48: FormLookDebugLimitReload(); return;     // limitreload: the Limit-resource reload's view (form_look.cpp)
        case 21: case 22: case 23: case 24: case 25:
            SharedProgressDebug(who, amount);
            return;
        case 10:  // link <choice>: the player's choice while the other game is gone
            LogLine("debug command: link choice %d", amount);
            LinkGuardChoose(amount);
            return;
        case 11:  // double: two room requests in one frame
            LogLine("debug command: two room requests in one frame");
            RoomFollowDebugDoubleRequest();
            return;
        case 14:  // cast <slot>: our Sora casts the spell in that slot
            LogLine("debug command: cast slot %d", amount);
            MoveEchoDebugCast(amount);
            return;
        case 13:  // bosshp <hp>: every boss's HP
            LogLine("debug command: boss HP %d", amount);
            HostWorldDebugBossHp(amount);
            return;
        case 17: SpawnShareDebugBody(amount); return;  // body <object id>: that body beside the copy
        case 19:  // spawn <object id> [count]: load its files, create it in front of our Sora
            SpawnShareDebugSpawn(amount & 0xFFFF, (amount >> 16) & 0xFF);
            return;
        case 20: SpawnShareDebugBattle(amount != 0); return;  // battle <on|off>: hold the forced battle state
        case 32: AllyPlaceDebugGain(amount); return;     // companiongain <hp>
        case 31: AllyPlaceDebugHold(amount); return;     // formhold <seconds>
        case 30: LimitShareDebugAnnounce(amount); return;     // limitsync <seconds>
        case 42: LimitShareDebugUse(amount); return;          // limit <command hex>: our Sora picks that Limit
        case 43: PartySaveDebugForget(); return;              // partynosave: the leader forgets its last save
        case 45: StockSyncDebug(amount); return;              // stock show | set <cell> <n> | give <item> | global <item>
        case 44:  // prologuearm <0|1>: Skip the Prologue armed as the NEW GAME dialog arms it
            LogLine("debug command: prologuearm %d", amount);
            PrologueSkipArm(amount != 0, true);
            return;
        case 29: SpawnShareDebugFault(amount); return;        // faulttest: a fault inside our own __try
        case 18: FormSkinDebug(amount); return;              // formlook <form>
        case 16: ProxyDebugLowHp(amount); return;           // lowhp <hp>: god mode leaves our Sora at that HP
        default:
            LogLine("debug command: damage %d to %d", amount, who);
            ProxyDebugDamage(who, amount);
            return;
    }
}

// "KH2D" with 20 bytes: a warp {u32 magic, i32 12, u8 world, room, door, pad, u16 map, btl, evt, pad}, a teleport
// {u32 magic, i32 15, f32 x, y, z} (our Sora to that spot in this room) or a script signal {u32 magic, i32 21,
// i32 signal, i32 arg}.
void HandleDebugLong(const char* buf) {
    std::int32_t who;
    std::memcpy(&who, buf + 4, 4);
    if (who == 15) {
        float pos[3];
        std::memcpy(pos, buf + 8, sizeof(pos));
        ProxyDebugTeleport(pos[0], pos[1], pos[2]);
        return;
    }
    if (who == 21) {
        std::int32_t sig[2];
        std::memcpy(sig, buf + 8, sizeof(sig));
        MissionShareDebugSignal(sig[0], sig[1]);
        return;
    }
    if (who != 12) return;
    auto bytes = reinterpret_cast<const std::uint8_t*>(buf);
    std::uint16_t programs[3];
    std::memcpy(programs, buf + 12, sizeof(programs));
    LogLine("debug command: warp");
    RoomFollowDebugWarp(bytes[8], bytes[9], bytes[10], programs[0], programs[1], programs[2]);
}

// Routes one decoded message to the module that owns its kind.
void DispatchPacket(char* buf, int n, const sockaddr_in& from, std::uint32_t magic) {
    // A guest in his own pause window is protected: what would act on his frozen Sora (hits in HandleHit; reaction and
    // shared boss moves here, offers are repeated by the host) is dropped. grab_sync keeps only what ends a hold.
    if (OwnWindowDropsPacket(magic) && PauseShareInOwnWindow()) {
        static unsigned dropped = 0;
        if (dropped++ % 50 == 0) LogLine("pause sync: a packet of kind %08X dropped: we are in our own pause window (#%u)", magic, dropped);
        return;
    }
    switch (magic) {
        case kAvatarTag: HandleAvatar(buf, n, from); break;
        case kWorldTag: HostWorldOnPacket(buf, n); break;
        case kRxClaim: HostWorldOnClaim(buf, n); break;
        case kRxParts: HostWorldOnParts(buf, n); break;
        case kRxEntityMade: HostWorldOnEntityMade(buf, n); break;
        case kRxScriptCalls: EnemyReplayOnPacket(buf, n); break;
        case kRxScriptCallsCopy: EnemyReplayOnCopy(buf, n); break;
        case kRxRunningEffects: EnemyReplayOnRunning(buf, n); break;
        case kRxStates: EnemyReplayOnStatePacket(buf, n); break;
        case kRxMotion: MoveEchoOnPacket(buf, n); break;
        case kRxReaction: CommandShareOnPacket(buf, n); break;
        case kRxGrab: GrabShareOnPacket(buf, n); break;
        case kRxSharedMove: BossMoveShareOnPacket(buf, n); break;
        case kRxLimit: LimitShareOnPacket(buf, n); break;
        case kRxLimitFiles: LimitPreloadOnPacket(buf, n); break;
        case kRxLockon: LockonSyncOnPacket(buf, n); break;
        case kRxTalkVote: TalkVoteOnPacket(buf, n); break;
        case kRxStorySync: StorySyncOnPacket(buf, n); break;
        case kRxEnemyScale: EnemyScaleOnPacket(buf, n); break;
        case kRxNameTag: NameTagsOnPacket(buf, n); break;
        case kRxHolds:
        case kRxCompanion:
            AllyPlaceOnPacket(buf, n);
            break;
        case kRxSummon: SummonSyncOnPacket(buf, n); break;
        case kRxHitFx: HitFxMirrorOnPacket(buf, n); break;
        case kRxOwnFx: OwnFxOnPacket(buf, n); break;
        case kRxLimitFigures: LimitFiguresOnPacket(buf, n); break;
        case kRxBodyFx: BodyFxOnPacket(buf, n); break;
        case kRxRideMove: RideMovesOnPacket(buf, n); break;
        case kRxLevelUp: LevelUpsOnPacket(buf, n); break;
        case kRxGummiMission:
        case kRxWorldMapButtons:
            SceneGuardOnPacket(buf, n);
            break;
        case kRxGummiLobby: GummiLobbyOnPacket(buf, n); break;
        case kRxGummiShip:
        case kRxGummiBlueprint:
            GummiFlyOnPacket(buf, n);
            break;
        case kRxGummiShare: GummiShareOnPacket(buf, n); break;
        case kRxMissionState: MissionShareOnPacket(buf, n); break;
        case kRxChest: ChestSyncOnPacket(buf, n); break;
        case kRxLineup: PartyLineupOnPacket(buf, n); break;
        case kPingTag:
            if (capability::TailTolerant(n, sizeof(RttProbeDatagram))) HandlePing(buf);
            break;
        case kFeatureTag:
            if (capability::TailTolerant(n, kFeatureV9Size)) HandleFeatures(buf, n);
            break;
        case kRxPause:
        case kRxPartyPause: PauseShareOnPacket(buf, n); break;
        case kRxPartyVote:
        case kRxPartyVoteCount: PartyVoteOnPacket(buf, n); break;
        case kRxReadyMenu: ReadyMenuOnPacket(buf, n); break;
        case kRxAllyMoves: AllyMovesOnPacket(buf, n); break;
        case kRxRikuHold: RikuHoldOnPacket(buf, n); break;
        case kRxGameOver: DefeatShareOnPacket(buf, n); break;
        case kRxGear: PartyGearOnPacket(buf, n); break;
        case kRxStatus: StatusOnPacket(buf, n); break;
        case kRxSessionSettings: SessionSettingsOnPacket(reinterpret_cast<const unsigned char*>(buf), n); break;
        case kRxSession: EternalSessionOnPacket(buf, n); break;
        case kRxResult: ResultSyncOnPacket(buf, n); break;
        case kRxMickey: RescueShareOnPacket(buf, n); break;
        case kRxLoadBarrier: LoadGateOnPacket(buf, n); break;
        case kRxSceneSync: StoryStepOnPacket(buf, n); break;
        case kRxDialogue: DialogueSyncOnPacket(buf, n); break;
        case kRxSharedProgress: SharedProgressOnPacket(buf, n); break;
        case kRxSkip: SkipShareOnPacket(buf, n); break;
        case kRxPartyRules: PartyRulesOnPacket(buf, n); break;
        case kRxRoomRolls: RoomRollsOnPacket(buf, n); break;
        case kRxStock: StockSyncOnPacket(buf, n); break;
        case kRxReliable: ReliableOnPacket(reinterpret_cast<const unsigned char*>(buf), n, static_cast<int>(g_activePeer)); break;
        case kRxDebugSelftest:
            if (g_debugCmds) ReliableSelftestOnPacket(buf, n, static_cast<int>(g_activePeer));
            break;
        case kRxDebug:
            if (n == 12 && DebugCommandAllowed(from)) HandleDebugShort(buf);
            else if (n == 20 && DebugCommandAllowed(from)) HandleDebugLong(buf);
            break;
        case kHitTag:
            if (capability::TailTolerant(n, sizeof(HitMsg))) HandleHit(buf);
            break;
        case kHealTag:
            if (capability::TailTolerant(n, sizeof(HitMsg))) HandleHeal(buf);
            break;
        default:
            if (g_unknownTags.FirstTime(magic)) {
                char t[5];
                capability::TagText(magic, t);
                LogLine("avatar link: unknown packet kind %s from P%u ignored", t, NetLinkReceivePlayerId() + 1u);
            }
            break;
    }
}

bool AnswerLanQuery(const char* data, int n, const sockaddr_in& from);

void ReadIncomingPackets() {
    ActivePeerReset restoreOnExit;
    char buf[1500];
    int guestBudget = 256;  // the second game's datagrams first, with their own bound, then the link's
    // Bounded per call so a flood cannot hold the game thread (five players: the host takes up to 16 envelopes per
    // broadcast tick).
    for (int linkBudget = 1024; linkBudget > 0;) {
        sockaddr_in from {};  // stays zeroed on the Steam transport
        std::uint64_t steamFrom = 0;
        int n = guestBudget > 0 ? ReadGuestSocket(buf, sizeof(buf), from) : -1;
        const bool viaGuest = n >= 0;
        if (viaGuest) {
            --guestBudget;
            if (!GuestDatagramOk(buf, n)) continue;
        } else {
            guestBudget = 0;
            --linkBudget;
            if (!ReadLinkDatagram(buf, static_cast<int>(sizeof(buf)), from, steamFrom, n)) return;
        }
        // A network search (9 bytes, before the size check): a host playing with its party answers it too.
        if (!viaGuest && !g_useSteam && AnswerLanQuery(buf, n, from)) continue;
        if (n < 10) continue;
        std::uint32_t magic;
        std::memcpy(&magic, buf, 4);
        g_activePeer = CanonicalPeer();
        g_receiving = false;

        if (magic == kJoinMagic && !g_party.enabled) {
            if (g_probeParty) ProbeAnswer(buf, n, from, steamFrom);
            else if (!viaGuest && !TakeFriendJoin(buf, n, from, steamFrom)) TwoPlayerAnswerHello(buf, n, from);
            continue;
        }
        // A third source on a two-player link is dropped, never this PC's own test commands
        if (!viaGuest && !session_cap::SourceLockSkips(magic == kRxDebug, DebugCommandAllowed(from)) && !PartnerSourceAllowed(from)) continue;
        if (g_party.enabled && magic != kRxDebug && !UnwrapPartyDatagram(buf, n, magic, from, steamFrom, viaGuest))
            continue;
        if (magic == kLobbyMagic) {
            HandleLobby(buf, n, from);
            continue;
        }
        DispatchPacket(buf, n, from, magic);
    }
}

}  // namespace

// The payload of a reliable wrapper, handled as coming from `fromMember` (the original sender, also after a relay). It
// gets the checks the envelope path applies, then goes to the module that owns its kind.
// Kinds that read the sender's ADDRESS (hello/join, pose = AdoptPeerAddress, ping, lobby, debug commands) are never
// wrapped: a wrapped payload reaches the switch with an empty address. Capability datagrams are broadcast and carry the
// nonce this function's callers depend on, so they are never wrapped either. They are dropped here as a guard.
void NetLinkDispatchInner(const void* inner, int n, unsigned fromMember) {
    if (!inner || n < 10 || n > static_cast<int>(kReliableMaxInner)) return;
    char buf[kReliableMaxInner];
    std::memcpy(buf, inner, static_cast<std::size_t>(n));
    std::uint32_t magic = 0;
    std::memcpy(&magic, buf, 4);
    if (magic == kRxReliable) return;  // no wrapper inside a wrapper
    if (magic == kAvatarTag || magic == kPingTag || magic == kFeatureTag || magic == kRxDebug || magic == kJoinMagic || magic == kLobbyMagic)
        return;  // address-reading kinds are never wrapped (see above)
    g_activePeer = fromMember;
    const bool guestSender = g_party.playerId != 0 && fromMember != 0;
    if (guestSender && !GuestMayRelay(magic)) return;
    if (OnlyCanonicalMayUse(magic, fromMember)) return;
    DispatchPacket(buf, n, sockaddr_in {}, magic);
}

// "KH2COOP_WORLD_SYNC" -> "Co-op settings differ - World Sync" (+ " and N more"): a WORLD setting that could not follow the
// host. The window's font has letters, digits and . - ! ? ' only.
void NetLinkRaiseSettingsNotice(const char* key, int more) {
    if (!key) return;
    char name[40];
    std::size_t len = 0;
    bool wordStart = true;
    for (const char* k = std::strncmp(key, "KH2COOP_", 8) == 0 ? key + 8 : key; *k && len + 1 < sizeof(name); ++k) {
        const char c = *k;
        if (c == '_') {
            name[len++] = ' ';
            wordStart = true;
        } else {
            name[len++] = wordStart ? c : static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
            wordStart = false;
        }
    }
    name[len] = 0;
    if (more > 0)
        std::snprintf(g_settingsNotice, sizeof(g_settingsNotice), "Co-op settings differ - %s and %d more", name, more);
    else
        std::snprintf(g_settingsNotice, sizeof(g_settingsNotice), "Co-op settings differ - %s", name);
}

std::uint16_t NetLinkWireVersion() { return kWireProtocolVersion; }

bool NetLinkPeerHasCap(int memberId, std::uint32_t cap) {
    if (memberId < 0 || memberId >= kPartyPlayerCount) return false;
    return capability::HasCap(g_peerCaps[memberId], cap);
}

const status::PeerStatus* NetLinkPeerStatus(int memberId) {
    if (memberId < 0 || memberId >= kPartyPlayerCount || !g_peerStatusHave[memberId]) return nullptr;
    return &g_peerStatus[memberId];
}

bool NetLinkBuildOwnStatus(status::StatusBlock& out) { return BuildOwnStatus(out); }

int NetLinkPeerEdition(int memberId) {
    if (memberId < 0 || memberId >= kPartyPlayerCount) return capability::kEditionUnknown;
    return g_peerEdition[memberId];
}

// The join flags' write: only while the slot is unknown, so the capability datagram always wins.
void NetLinkNotePeerEdition(int memberId, int edition) {
    if (memberId < 0 || memberId >= kPartyPlayerCount) return;
    if (g_peerEdition[memberId] == -1 && (edition == capability::kEditionFull || edition == capability::kEditionBeta))
        g_peerEdition[memberId] = static_cast<std::int8_t>(edition);
}

void NetLinkRegisterCapsKnown(void (*hook)(int memberId)) {
    if (!hook) return;
    if (g_capsKnownHookCount >= kMaxCapsHooks) {
        LogLine("avatar link: capability hook refused (at most %d)", kMaxCapsHooks);
        return;
    }
    g_capsKnownHooks[g_capsKnownHookCount++] = hook;
}

namespace {

// Every co-op module, once (their hooks go in here, for both roles).
void ModulesInit(bool host) {
    // Feature modules, in the order they depend on each other.
    RoomFollowInit(host);
    LoadGateInit(host);
    for (int i = 0; i < static_cast<int>(sizeof(kFeatureSwitches) / sizeof(kFeatureSwitches[0])); ++i)
        if (SettingInt(kFeatureSwitches[i].key, kFeatureSwitches[i].dflt) == 1) g_ownFeatureMask |= 1u << i;
    SessionSettingsInit();
    HostWorldInit(host);
    StoryStepInit(host);  // after HostWorldInit: spawn sync checks GroupTrigger's bytes before we hook it
    PauseShareInit();
    ReadyMenuInit();
    LiveMenuInit();
    PartyVoteInit();
    GummiLobbyInit(host);
    GummiFlyInit();
    KnockDownInit();
    CornerMapInit();
    EffectPoolInit();
    AllyHealInit(host);
    DefeatShareInit(host);
    ResultSyncInit(host);
    PartyGearInit();
    RescueShareInit(host);
    EntryStepInit(host);
    CrownMarkInit(host);
    ExtraCopiesInit();
    SkipShareInit(host);
    DialogueSyncInit(host);
    SharedProgressInit(host);
    MoveEchoInit(host);
    LinkGuardInit(host);
}

// Every co-op module takes a new role (only while co-op is off: the title screen).
void ModulesSetRole(bool host) {
    FollowSetRole(host);
    LoadGateSetRole(host);
    HostWorldSetRole(host);  // and its sub-modules
    StoryStepSetRole(host);
    GummiLobbySetRole(host);
    DownedSetRole(host);
    AllyHealSetRole(host);
    DefeatShareSetRole(host);
    ResultSyncSetRole(host);
    PartyGearSetRole(host);
    RescueShareSetRole(host);
    EntryStepSetRole(host);
    CrownSetRole(host);
    ExtraCopiesSetRole(host);  // after the party size and our player id are settled
    SkipShareSetRole(host);
    DialogueSyncSetRole(host);
    SharedProgressSetRole(host);
    MoveEchoSetRole(host);
    LinkGuardSetRole(host);
    PauseShareSetRole();
    PartyVoteSetRole();
}

// The plain UDP link: a non-blocking socket bound to `port` on `bindIp`. False (no socket) when it can't listen.
bool OpenSocket(const char* bindIp, int port) {
    static bool started = false;
    if (!started) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
        started = true;
    }
    g_udpSocket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_udpSocket == INVALID_SOCKET) return false;
    u_long nonBlocking = 1;
    ioctlsocket(g_udpSocket, FIONBIO, &nonBlocking);
    // Without this, an ICMP "port unreachable" (peer not started yet) makes recvfrom fail with WSAECONNRESET
    // until the next send.
    BOOL reportReset = FALSE;
    DWORD ignored = 0;
    constexpr DWORD kIoctlSuppressUdpResetReports = 0x9800000C;  // SIO_UDP_CONNRESET
    WSAIoctl(g_udpSocket, kIoctlSuppressUdpResetReports, &reportReset, sizeof(reportReset), nullptr, 0, &ignored, nullptr, nullptr);
    // A stall of this game (a room load) must not drop the others' packets: a six-player host takes five friends' poses and
    // passes on 25 envelopes a tick, more than the default buffer holds through a load (the second game's socket below has 1 MB
    // for the same reason).
    int buffer = 1 << 20;
    setsockopt(g_udpSocket, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buffer), sizeof(buffer));
    setsockopt(g_udpSocket, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&buffer), sizeof(buffer));
    int granted = 0, grantedSize = sizeof(granted);
    getsockopt(g_udpSocket, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<char*>(&granted), &grantedSize);
    sockaddr_in local {};
    local.sin_family = AF_INET;
    local.sin_port = htons(static_cast<u_short>(port));
    inet_pton(AF_INET, bindIp, &local.sin_addr);
    LogLine("avatar link: receive buffer %d KB", granted / 1024);
    if (bind(g_udpSocket, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) == SOCKET_ERROR) {
        LogLine("avatar link: cannot listen on %s:%d (error %d)", bindIp, port, WSAGetLastError());
        FlushSimQueueFor(false);
        closesocket(g_udpSocket);
        g_udpSocket = INVALID_SOCKET;
        return false;
    }
    sockaddr_in bound {};
    int boundLen = sizeof(bound);
    g_boundPort = getsockname(g_udpSocket, reinterpret_cast<sockaddr*>(&bound), &boundLen) == 0 ? ntohs(bound.sin_port) : port;
    return true;
}

// The guest socket (a gateway): loopback only, the first free port of 27721-27728. Its own WSAStartup: a Steam role
// never opens the UDP link socket. Off in a second game itself (it can't be a gateway).
void OpenGuestSocket() {
    if (g_guestSock != INVALID_SOCKET || g_isGuest || SettingInt("KH2COOP_TEST_SPAWN_GUEST", 0) != 1) return;  // no menu opens a second game
    static bool started = false;
    if (!started) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            LogLine("party link: no guest socket (WSAStartup failed): a second game on this PC can't join through us");
            return;
        }
        started = true;
    }
    for (int port = kGuestFirstPort; port < kGuestFirstPort + kGuestPorts; ++port) {
        SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET) break;
        u_long nonBlocking = 1;
        ioctlsocket(s, FIONBIO, &nonBlocking);
        BOOL reportReset = FALSE;  // a closed second game must not make recvfrom fail (SIO_UDP_CONNRESET)
        DWORD ignored = 0;
        WSAIoctl(s, 0x9800000C, &reportReset, sizeof(reportReset), nullptr, 0, &ignored, nullptr, nullptr);
        int buffer = 1 << 20;  // a stall of this game (a room load) must not drop the second game's packets
        setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buffer), sizeof(buffer));
        sockaddr_in local {};
        local.sin_family = AF_INET;
        local.sin_port = htons(static_cast<u_short>(port));
        local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(s, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) == 0) {
            g_guestSock = s;
            g_guestPort = port;
            LogLine("party link: guest socket 127.0.0.1:%d (a second game on this PC joins the party through this game)", port);
            return;
        }
        closesocket(s);
    }
    LogLine("party link: no free guest port in %d-%d: a second game on this PC can't join through us", kGuestFirstPort,
        kGuestFirstPort + kGuestPorts - 1);
}

// The gateway leaves: its second game hears it at once (it asks again until we are in a party), then the socket goes.
void CloseGuestSocket() {
    if (g_guestSock == INVALID_SOCKET) return;
    sockaddr_in to {};
    std::uint32_t nonce = 0;
    if (g_guest.bound) to = g_guest.addr, nonce = g_guest.nonce;
    for (unsigned id = 1; id < kPartyPlayerCount && !nonce; ++id)
        if (g_members[id].bound && g_members[id].local) to = g_members[id].addr, nonce = g_members[id].nonce;
    if (nonce) {
        JoinPacket gone {kJoinMagic, kWireProtocolVersion, kThisBuild, kJoinGone, 0, 0, 0, nonce, JoinFlags(0)};
        for (int i = 0; i < 3; ++i) SendGuestSocket(to, &gone, sizeof(gone));
        LogLine("party link: told the second game on this PC that we left the party");
    }
    FlushSimQueueFor(true);  // the "gone" notices above leave now, not after the socket is closed
    closesocket(g_guestSock);
    g_guestSock = INVALID_SOCKET;
    g_guestPort = 0;
    ForgetGuest();
}

// A game asking "who hosts a party here?" (lan_find.cpp): a host with a free place answers on the link socket, at its
// title or while it plays with the party (NetLinkFrame's packet reader asks this too). True: it was such a question
// (answered or not), nothing else to do.
bool AnswerLanQuery(const char* data, int n, const sockaddr_in& from) {
    std::uint32_t magic = 0;
    if (n != static_cast<int>(sizeof(LanQuery))) return false;
    std::memcpy(&magic, data, 4);
    if (magic != kLanQueryMagic) return false;
    if (!party_door::LocalAddress(ntohl(from.sin_addr.s_addr))) return true;  // from outside: it learns nothing
    if (!reach::AnswerLanSearch(g_hasRole, g_hostRole, g_useSteam, GameAtTitle(), PartySaveHostAlone())) return true;
    const unsigned size = g_party.enabled ? g_party.limit : 2;
    unsigned players = 1;
    // Kept places count (place_rules.hpp), but not the one kept for the game that asks: it may come back.
    bool own = false;
    if (g_party.enabled) {
        for (unsigned id = 1; id < g_party.count && id < kPartyPlayerCount; ++id) {
            const places::Place place = PlaceOf(id);
            if (!places::Taken(place)) continue;
            const Member& m = g_members[id];
            if (!own && place == places::Place::Held && !m.guest && !m.local && m.addr.sin_addr.s_addr == from.sin_addr.s_addr)
                own = true;
            else
                ++players;
        }
    } else if (g_peerAddrKnown) {
        const std::uint64_t quiet = g_partnerHeardMs ? GetTickCount64() - g_partnerHeardMs : NetLinkPeerAgeMs();
        const places::Place place = places::AfterQuiet(quiet);
        if (place == places::Place::Live || (place == places::Place::Held && from.sin_addr.s_addr != g_peerAddress.sin_addr.s_addr))
            players = 2;
    }
    if (players >= size) return true;  // full: not listed
    LanAnswer answer {};
    answer.magic = kLanAnswerMagic;
    answer.version = kLanVersion;
    answer.build = kThisBuild;
    answer.port = static_cast<std::uint16_t>(g_boundPort);
    answer.players = static_cast<std::uint8_t>(players);
    answer.size = static_cast<std::uint8_t>(size);
    answer.edition = EditionIsBeta() ? 1 : 0;
    static const std::uint32_t game = GetCurrentProcessId() * 2654435761u ^ GetTickCount();
    answer.game = game;
    if (!NameTagsOwnRealName(answer.name, sizeof(answer.name))) std::snprintf(answer.name, sizeof(answer.name), "Player");
    PartyLooks(answer.looks);
    LanQuery query {};
    std::memcpy(&query, data, sizeof(query));
    const std::size_t bytes = query.build == kThisBuild ? sizeof(answer) : kLanOldAnswer;
    sendto(g_udpSocket, reinterpret_cast<const char*>(&answer), static_cast<int>(bytes), 0, reinterpret_cast<const sockaddr*>(&from), sizeof(from));
    static int logged = 0;
    char ip[24] = {};
    inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
    if (logged++ < 8) LogLine("avatar link: a game at %s:%u asked who hosts: answered (%u of %u players)", ip, ntohs(from.sin_port), players, size);
    return true;
}

// The link's per-session state back to its startup values (no peers, no streams), for a new role.
void ForgetSession() {
    ++g_peerGeneration;  // a datagram held back for the old peer must not reach the next
    g_delayCount = 0;  // a queued datagram never fires into the next link
    g_peerAddress = sockaddr_in {};
    g_peerAddrKnown = false;
    g_adoptPeer = false;
    g_partnerHeardMs = 0;
    for (auto& m : g_members) FreeMember(m);
    ReliableForgetMember(kReliablePeer);
    ReliableRepickNonce();  // a new session: wrappers meant for the old one are stale
    g_velHave = false;  // the own-velocity history belongs to the old session
    g_statusLastHave = false;
    g_statusSentMs = 0;
    for (auto& s : g_streams) s = PeerStream {};
    g_joined = false;
    g_otherBuildAtMs = g_otherBuildToldMs = 0;  // another host now: no old 'another version' note
    g_hostClosed = false;
    g_partyMask = 0;
    g_helloMs = 0;
    g_partyFull = false;
    g_refusedToldCount = 0;
    for (sockaddr_in& r : g_removed) r = sockaddr_in {};
    g_partyKept = false;
    g_probeParty = false;
    g_wantId = 0;
    ForgetGuest();
    g_gatewayGone = false;
    g_lobbySeen = false;
    g_lobbyArrivalMs = 0;
    g_featureSends = 0;
    g_unknownTags.Reset();
    ForgetPeerFeatures();  // the next peers' announcements are logged (same features / SETTINGS DIFFER)
    SessionSettingsClear();  // the host's WORLD set ends with the session: our own settings again
    g_settingsNotice[0] = 0;
    g_mixedParty = {};
    g_mixedNoticeWaiting = false;
    g_buildMismatchLogged = false;
    g_roundTripMs = g_hostAnswerMs = -1;
    for (PingOf& p : g_pingOf) p = {};
}

}  // namespace

namespace {

void ReadPlaybackDelay() {
    g_playbackDelayMs = SettingInt("KH2COOP_INTERP_MS", -1);
    if (g_playbackDelayMs == 100) g_playbackDelayMs = -1;  // an old default that is still in people's settings files
}

// No role at launch (KH2 started on its own, or the second game on this PC): nothing connects yet. The title's ONLINE
// menu hosts or joins (NetLinkStart); the second game joins through KH2COOP_VIA.
void StartWithoutRole() {
    ReadPlaybackDelay();
    g_debugCmds = SettingInt("KH2COOP_DEBUG", 0) == 1;
    g_hostRole = true;
    g_party = PartyLinkConfig {};
    g_activePeer = CanonicalPeer();
    ModulesInit(true);
    g_modulesReady = true;
    // Invites and Public Parties work before a role is picked; never in a second game (one Steam account, two games:
    // its Steam link would answer for the first game's account).
    if (!g_isGuest) SteamPartyIdle();
    if (g_isGuest)
        LogLine("avatar link v%u source %08X: the second game on this PC: it joins the party through the first game at %s "
            "(no Steam link in this game); edition %s", kWireProtocolVersion, kSourceId, g_via[0] ? g_via : "(no KH2COOP_VIA)",
            EditionText());
    else LogLine("avatar link v%u source %08X: no role yet: the title's ONLINE menu hosts or joins; edition %s", kWireProtocolVersion, kSourceId,
        EditionText());
}

// PEER names a Steam target. Forms: "steam" (wait: the host for a friend, the friend for Join Game), "steam:<SteamID64>"
// (send straight to that ID) and "steam:code:<CODE>" (the host's lobby code, steam_link.hpp: wait until the lobby
// search finds the host). False when the text is none of them.
bool SetUpSteamPeer(const char* peer, std::uint64_t& steamPeer) {
    const char* rest = peer + 5;
    const bool byCode = _strnicmp(rest, ":code:", 6) == 0 && peer[11] != 0;
    if (byCode) SteamPartySetCode(peer + 11);
    if (rest[0] == ':' && !byCode) steamPeer = std::strtoull(peer + 6, nullptr, 10);
    const bool bareColon = rest[0] == ':' && rest[1] == 0;  // "steam:" alone means "steam"
    if (!byCode && rest[0] != 0 && !steamPeer && !bareColon) {
        LogLine("avatar link: PEER must be steam or steam:<SteamID64>, got \"%s\"", peer);
        return false;
    }
    g_useSteam = true;
    return true;
}

// PEER is "ip:port": remember the address. False when it does not parse.
bool SetUpFixedPeer(char* peer, bool& loopbackPeer) {
    char* split = std::strrchr(peer, ':');
    if (split == nullptr) {
        LogLine("avatar link: PEER must be ip:port or auto, got \"%s\"", peer);
        return false;
    }
    const int port = std::atoi(split + 1);
    *split = '\0';
    g_peerAddress.sin_family = AF_INET;
    g_peerAddress.sin_port = htons(static_cast<u_short>(port));
    const int parsed = inet_pton(AF_INET, peer, &g_peerAddress.sin_addr);
    if (parsed != 1) {
        LogLine("avatar link: bad peer address \"%s\"", peer);
        return false;
    }
    g_peerAddrKnown = true;
    const std::uint32_t firstOctet = ntohl(g_peerAddress.sin_addr.s_addr) >> 24;
    loopbackPeer = firstOctet == 127;
    return true;
}

// KH2COOP_NET_SIM=latency,jitter,loss: the packet simulator.
void ReadNetworkSimulator() {
    char text[64] = {};
    if (!SettingText("KH2COOP_NET_SIM", text, sizeof(text))) return;
    g_simCfg = net_sim::Parse(text);
    g_netSimOn = net_sim::On(g_simCfg);
    g_simRng = net_sim::Rng(GetCurrentProcessId());
    g_simLogMs = NowMs();
}

bool g_inviteStarted = false;  // a friend role that started by itself: the title opens the lobby (NetLinkTakeInviteStart)
std::uint64_t g_rejoinAt = 0;  // Rejoin Last Party started the role then; 0 once the leader is heard

rejoin::Last SavedParty() {
    char value[64] = {};
    const rejoin::Last last = SavedPlayerSetting("ONLINE_LAST", value, sizeof(value)) ? rejoin::Parse(value) : rejoin::Last{};
    if (last.kind == rejoin::Kind::None || !rejoin::Expired(last.at, static_cast<std::uint64_t>(std::time(nullptr)))) return last;
    if (SetPlayerSettingText("ONLINE_LAST", "")) LogLine("avatar link: the last party is older than a day: forgotten");
    return {};
}

// Decide host or friend and the party state that goes with it. The host owns the world; the friend follows.
bool ChooseRole() {
    char role[16] = {};
    const bool named = SettingText("KH2COOP_ROLE", role, sizeof(role));
    bool host = named ? _stricmp(role, "host") == 0 : g_adoptPeer;
    g_hostRole = host;
    if (PartyOnline() && !host) {
        // A friend starts as plain two-player co-op and only becomes a party member when a party host (3 to 5)
        // welcomes it (PartyJoinStep).
        g_wantId = g_party.wantId;
        g_party = PartyLinkConfig {};
    }
    if (PartyOnline()) {
        g_party.playerId = 0;
        LogLine("party link: online %u-player party, the host (P1): friends join us (they need no setting)", g_party.limit + 0u);
    }
    g_probeParty = !host && !g_party.enabled;
    if (g_probeParty && !g_wantId) {
        const int want = SettingInt("KH2COOP_PLAYER_ID", 0);
        if (want > 0 && want < kPartyPlayerCount)
            g_wantId = static_cast<std::uint8_t>(want);  // the host checks it against its party size
    }
    g_activePeer = CanonicalPeer();
    LogLine("avatar link: role %s", host ? "HOST" : "FRIEND");
    return host;
}

}  // namespace

void NetLinkInit() {
    SavedParty();  // an old one leaves the settings file even when nobody opens the ONLINE menu
    if (BetaBuild())
        LogLine("beta build: sessions are capped at %u players", SessionPlayerCap());
    // Optional party identity (the online party's host, KH2COOP_PLAYERS).
    const auto partyResult = PartyLinkLoadConfig(g_party, kThisBuild);
    if (partyResult == PartyLinkConfigResult::Invalid) {
        LogLine("party link: invalid optional party identity; link disabled");
        return;
    }
    int listenPort = SettingInt("KH2COOP_LISTEN", 0);
    char peer[64] = {};
    if (!SettingText("KH2COOP_BIND", g_bindIp, sizeof(g_bindIp))) strcpy_s(g_bindIp, "0.0.0.0");
    // The second game on its PC (second_game.cpp) takes no role at launch: at its title it joins through KH2COOP_VIA.
    g_isGuest = SettingInt("KH2COOP_GUEST", 0) == 1;
    if (g_isGuest) {
        if (!SettingText("KH2COOP_VIA", g_via, sizeof(g_via))) g_via[0] = 0;
        g_nonce = (GetCurrentProcessId() * 2654435761u) ^ static_cast<std::uint32_t>(GetTickCount64()) ^ 0x5A5A0000u;
        if (!g_nonce) g_nonce = 1;
    }
    if (g_isGuest || !PartnerSetting(peer, sizeof(peer))) {
        StartWithoutRole();
        return;
    }

    // Work out who we talk to: Steam, an address learnt from the first packet, or a fixed ip:port.
    bool loopbackPeer = false;
    std::uint64_t steamPeer = 0;
    if (_strnicmp(peer, "steam", 5) == 0) {
        if (!SetUpSteamPeer(peer, steamPeer)) return;
    } else if (listenPort <= 0) {
        return;
    } else if (_stricmp(peer, "auto") == 0) {
        g_adoptPeer = true;  // host: the friend's address comes from its first packet
    } else if (!SetUpFixedPeer(peer, loopbackPeer)) {
        return;
    }

    // Listen on loopback for a game on one PC (no firewall prompt), on every interface otherwise.
    // KH2COOP_BIND overrides.
    char bindIp[32] = {};
    if (!SettingText("KH2COOP_BIND", bindIp, sizeof(bindIp))) strcpy_s(bindIp, loopbackPeer ? "127.0.0.1" : "0.0.0.0");

    ReadNetworkSimulator();
    ReadPlaybackDelay();
    g_debugCmds = SettingInt("KH2COOP_DEBUG", 0) == 1;

    const bool host = ChooseRole();
    // Without KH2COOP_PEER the friend role came from Steam's command line (an invite that started the game).
    char named[64] = {};
    if (!host && !SettingText("KH2COOP_PEER", named, sizeof(named))) g_inviteStarted = true;
    ModulesInit(host);
    g_modulesReady = true;

    if (g_useSteam) {
        g_hasRole = true;
        SteamPartyInit(host, steamPeer, PartyOnline() && host ? g_party.limit - 1 : 1);
        const char* target = steamPeer ? "sending to the Steam ID in PEER"
                             : host    ? "waiting for a Steam friend to join"
                                       : "waiting for Join Game";
        LogLine("avatar link v%u source %08X: over Steam, %s; playback delay %d ms; edition %s", kWireProtocolVersion, kSourceId, target,
            Stream().DelayMs(), EditionText());
        if (PartyOnline() || !host) OpenGuestSocket();  // a second game on this PC can join through us
        return;
    }

    // Plain UDP: a non-blocking socket bound to our listen port.
    if (!OpenSocket(bindIp, listenPort)) return;
    g_hasRole = true;
    if (PartyOnline() || !host) OpenGuestSocket();
    LogLine("avatar link v%u source %08X: listening on %s:%d, %s; playback delay %d ms%s; edition %s", kWireProtocolVersion, kSourceId, bindIp,
        listenPort, g_adoptPeer ? "waiting for the friend's first packet" : "sending to the peer", Stream().DelayMs(),
        "", EditionText());
    if (g_peerAddrKnown) LogLine("avatar link: peer %s:%d", peer, ntohs(g_peerAddress.sin_port));
    if (g_netSimOn)
        LogLine("avatar link: simulator on: latency %d ms, jitter %d ms, loss %d%%, burst %d", g_simCfg.delayMs,
            g_simCfg.jitterMs, g_simCfg.lossPct, g_simCfg.burstLen);
}

void NetLinkSendHeal(int percent, int source) {
    NetLinkSendHealTo(CanonicalPeer(), percent, source);
}
void NetLinkSendHealTo(unsigned playerId, int percent, int source) {
    if (!HasOpenLink()) return;
    HitMsg heal {kHealTag, kWireProtocolVersion, kThisBuild, ++g_hitCounter, percent, source, 0, {}};
    for (int i = 0; i < kHitSendCopies; ++i) SendTo(g_party.enabled ? playerId : kPartyBroadcast, &heal, sizeof(heal));
    const char* what = source == 1 ? "Cure" : source == 3 ? "save point" : "item";
    // save-point heals repeat every 5 s: one line in kSaveHealLogEvery, counted per recipient
    static unsigned s_saveHealsSent[kPartyPlayerCount] = {};
    unsigned& saveHealsSent = s_saveHealsSent[playerId < kPartyPlayerCount ? playerId : 0];
    if (source != 3 || saveHealsSent++ % kSaveHealLogEvery == 0)
        LogLine("heal for player %u: %d%% of max %s sent (%s, #%u)", playerId + 1, percent, source == 4 ? "MP" : "HP", what,
            heal.serial);
}

void NetLinkSendHit(int damage, int react, int info, const HitShape* shape) {
    NetLinkSendHitTo(CanonicalPeer(), damage, react, info, shape);
}
void NetLinkSendHitTo(unsigned playerId, int damage, int react, int info, const HitShape* shape) {
    if (!HasOpenLink()) return;
    HitMsg hit {kHitTag, kWireProtocolVersion, kThisBuild, ++g_hitCounter, damage, react, info, shape ? *shape : HitShape {}};
    const unsigned recipient = g_party.enabled ? playerId : kPartyBroadcast;
    // Sent several times: UDP may drop one copy.
    for (int i = 0; i < kHitSendCopies; ++i) SendTo(recipient, &hit, sizeof(hit));
    LogLine("hit on the copy of player %u: %d damage sent (hit #%u, details %08X)", playerId + 1, damage, hit.serial,
        static_cast<unsigned>(info));
}

bool NetLinkIsHost() { return g_hostRole; }
bool NetLinkHasRole() { return g_hasRole; }

namespace {

// No role (or a network role) at the title: Steam keeps running for invites and Public Parties. An invite accepted
// with no role starts the friend role at once; in a network party it is turned down (leave that party first).
void NoRoleSteamFrame() {
    if (g_isGuest || !g_modulesReady || (g_hasRole && g_useSteam)) return;
    if (!g_hasRole) SteamPartyFrame(false);
    // A role starts only at the title: an invite accepted in a game waits there (up to 2 minutes, SteamPartyTakeJoin).
    if (!GameAtTitle()) return;
    std::uint64_t host = 0;
    if (!SteamPartyTakeJoin(host)) return;
    if (g_hasRole) {
        LogLine("avatar link: a Steam invite from %llu turned down: this game is in a network party (leave it in ONLINE first)",
            static_cast<unsigned long long>(host));
        InfoPanelNotice(L"You are in a network party. Leave it at the title (ONLINE), then accept again.", 8000);
        return;
    }
    NetLinkStartParams p;
    p.steam = true;
    p.steamPeer = host;
    if (NetLinkStart(p)) {
        g_inviteStarted = true;
        LogLine("avatar link: joining the friend who invited us (a Steam invite / Join Game)");
    }
}

// The second game on this PC, at its title with no role: it joins through the first game (KH2COOP_VIA), every 2 s until
// a start works; after its own Leave only when asked again (NetLinkGuestJoinAgain). The title opens the lobby.
void GuestAutoStart() {
    if (!g_isGuest || !g_guestAuto || !g_via[0] || g_hasRole || !g_modulesReady || CoopOn() || !GameAtTitle()) return;
    const ULONGLONG now = GetTickCount64();
    if (now - g_viaTryMs < 2000) return;
    g_viaTryMs = now;
    NetLinkStartParams p;
    p.guest = true;
    std::snprintf(p.address, sizeof(p.address), "%s", g_via);
    p.listenPort = SettingInt("KH2COOP_LISTEN", 0);  // 0: any free port
    if (NetLinkStart(p)) {
        g_inviteStarted = true;
        LogLine("avatar link: joining the party through the first game on this PC (%s)", g_via);
    }
}
}  // namespace

bool NetLinkTakeInviteStart() {
    const bool started = g_inviteStarted;
    g_inviteStarted = false;
    return started;
}

bool NetLinkStart(const NetLinkStartParams& p) {
    if (!g_modulesReady || g_hasRole) return false;
    if (CoopOn() || !GameAtTitle()) {  // every module's SetRole expects the title
        LogLine("avatar link: can't start a role %s (only at the title)", CoopOn() ? "while co-op is on" : "away from the title");
        return false;
    }
    ForgetSession();
    g_removedUs = false;
    g_rejoinAt = 0;
    // The party: the host is the online party's hub (P1); a friend starts as in two-player co-op and
    // becomes a party member when a party host welcomes it (PartyJoinStep), as from KH2COOP_PEER.
    g_party = PartyLinkConfig {};
    if (p.host) {
        const unsigned limit = session_cap::ClampHostPlayers(static_cast<unsigned>((std::max)(p.players, 2)), SessionPlayerCap());
        g_party.enabled = true;
        g_party.count = static_cast<std::uint8_t>(session_cap::PartyRoom(limit, 1, 0));
        g_party.limit = static_cast<std::uint8_t>(limit);
        g_party.playerId = 0;
        g_party.session = kThisBuild;
    }
    g_hostRole = p.host;
    g_probeParty = !p.host;
    g_activePeer = CanonicalPeer();

    bool ok = true;
    if (g_isGuest && (p.host || p.steam || !p.guest)) {  // one Steam account: only the first game hosts or uses Steam
        LogLine("avatar link: the second game on this PC only joins through the first game");
        ok = false;
    } else if (p.steam) {
        g_useSteam = true;
        const bool byCode = !p.host && p.code[0];
        if (byCode) SteamPartySetCode(p.code, p.steamPeer);
        if (!p.host && p.lobby) SteamPartySetLobby(p.lobby);
        SteamPartyInit(p.host, byCode ? 0 : p.steamPeer, p.host ? g_party.limit - 1 : 1);
        if (p.host) SteamPartySetPublic(p.publicLobby);
    } else {
        bool loopback = false;
        if (p.host) {
            g_adoptPeer = true;  // the friend's address comes from its first packet (a party host binds each in OnJoin)
        } else {
            char address[64] = {};
            strcpy_s(address, p.address);
            char* colon = std::strrchr(address, ':');
            g_peerAddress.sin_family = AF_INET;
            g_peerAddress.sin_port = htons(static_cast<u_short>(colon ? std::atoi(colon + 1) : 27701));
            if (colon) *colon = '\0';
            ok = inet_pton(AF_INET, address, &g_peerAddress.sin_addr) == 1;
            if (!ok) LogLine("avatar link: bad host address \"%s\"", p.address);
            g_peerAddrKnown = ok;
            loopback = ok && (ntohl(g_peerAddress.sin_addr.s_addr) >> 24) == 127;
        }
        const char* bindIp = loopback && std::strcmp(g_bindIp, "0.0.0.0") == 0 ? "127.0.0.1" : g_bindIp;
        if (p.guest) bindIp = "127.0.0.1";  // the second game talks to this PC only
        const int port = p.listenPort > 0 ? p.listenPort : p.guest ? 0 : 27701;
        ok = ok && OpenSocket(bindIp, port);
        // A friend needs no fixed port (the host learns it from the first packet): another game on this PC may hold it.
        if (!ok && !p.host && g_peerAddrKnown && OpenSocket(bindIp, 0)) {
            LogLine("avatar link: port %d is taken; this friend game listens on port %d instead", port, g_boundPort);
            ok = true;
        }
    }
    if (!ok) {  // back to no role
        ForgetSession();
        g_useSteam = false;
        g_hostRole = true;
        g_party = PartyLinkConfig {};
        g_activePeer = CanonicalPeer();
        return false;
    }
    ModulesSetRole(p.host);
    PartySaveSetRole(p.host);
    CharacterSkinSetParty(PartyOnline());  // a friend becomes a party member when the host welcomes it (ProbeAnswer)
    g_hasRole = true;
    if (!p.guest && (PartyOnline() || !p.host)) OpenGuestSocket();  // a second game on this PC can join through us
    LogLine("avatar link: role %s over %s (from the title's ONLINE menu)%s", p.host ? "HOST" : "FRIEND",
        p.steam ? "Steam" : p.guest ? "this PC (the second game, through the first game)" : "the network (Radmin VPN / LAN)",
        PartyOnline() ? ", a party of three to six" : "");
    return true;
}

void NetLinkLeave() {
    if (!g_hasRole) return;
    if (!GameAtTitle()) {
        LogLine("avatar link: can't leave away from the title (only at the title)");
        return;
    }
    // Back at the title after the party played, co-op is still on (only LOAD / NEW GAME on the title switch it off), and a leave
    // "while co-op is on" is refused. So at the title the leave switches co-op off too, at the next frame as every switch does;
    // until then the per-frame co-op code finds no link, as a host waiting alone does.
    if (CoopOn()) AskCoop(false, "the party was left at the title");
    if (PartyOnline() && g_party.playerId == 0) {  // the party host: tell every friend, a few times (a lost datagram)
        JoinPacket closed {kJoinMagic, kWireProtocolVersion, kThisBuild, kJoinClosed, 0, 0, 0, 0, JoinFlags(0)};
        unsigned told = 0;
        for (unsigned k = 1; k < g_party.count && k < kPartyPlayerCount; ++k) {
            const Member& m = g_members[k];
            if (!m.bound || m.guest || m.local || !MemberAlive(k)) continue;  // a second game hears kJoinGone below
            for (int copies = 0; copies < 3; ++copies) SendWireMember(k, &closed, sizeof(closed));
            ++told;
        }
        if (told) LogLine("party link: left the party: %u friend(s) told it is closed", told);
    } else if (!g_hostRole && (PartyOnline() ? g_members[0].bound : g_useSteam || g_peerAddrKnown)) {
        // A friend: the host hears it at once and keeps no place for us (a second game tells its first game).
        JoinPacket gone {kJoinMagic, kWireProtocolVersion, kThisBuild, kJoinGone, 0, 0, 0, g_isGuest ? g_nonce : 0u, JoinFlags(0)};
        for (int copies = 0; copies < 3; ++copies) {
            if (PartyOnline()) SendWireMember(0, &gone, sizeof(gone));
            else SendNowTo(kPartyBroadcast, &gone, sizeof(gone));
        }
        LogLine("party link: left the party: the host is told");
    } else if (!PartyOnline() && g_hostRole && !g_isGuest && HasPeerAddress()) {
        // Two-player co-op: the friend in the world keeps its role too, and an invite only rebinds its host. Its two-player link
        // reads join packets in ProbeAnswer.
        JoinPacket closed {kJoinMagic, kWireProtocolVersion, kThisBuild, kJoinClosed, 0, 0, 0, 0, JoinFlags(0)};
        for (int copies = 0; copies < 3; ++copies) SendNowTo(kPartyBroadcast, &closed, sizeof(closed));
        LogLine("party link: left the party: 1 friend(s) told it is closed (two-player co-op)");
    }
    CloseGuestSocket();  // our second game hears it first
    if (g_isGuest) g_guestAuto = false;  // the second game's own Leave: it joins again only when asked (ONLINE menu)
    FlushSimQueueFor(false);  // the "closed" notices leave now (also before the Steam leave below)
    if (g_udpSocket != INVALID_SOCKET) {
        closesocket(g_udpSocket);
        g_udpSocket = INVALID_SOCKET;
    }
    if (g_useSteam) SteamPartyLeave();     // back to the Steam idle link (invites, Public Parties)
    else if (!g_isGuest) SteamPartyIdle();  // a network party (from the menu or a launcher's PEER): Steam too from now on
    g_useSteam = false;
    ForgetSession();
    g_hostRole = true;
    g_party = PartyLinkConfig {};
    g_activePeer = CanonicalPeer();
    ModulesSetRole(true);
    PartySaveLeave();
    CharacterSkinSetParty(false);
    g_hasRole = false;
    g_rejoinAt = 0;
    LogLine("avatar link: left: no role (the title's ONLINE menu hosts or joins again)");
}
bool NetLinkRejoinAvailable() { return !g_isGuest && !g_hasRole && SavedParty().kind != rejoin::Kind::None; }
bool NetLinkRejoinOnSteam(char* host, int size) {
    const rejoin::Last last = SavedParty();
    if (size > 0) host[0] = 0;
    if (last.kind == rejoin::Kind::Net) return false;
    // Steam says "[unknown]" for an account it has not met since it started, and steam_link "?" for one without a name.
    if (last.host && SteamPartyName(last.host, host, size) && (!std::strcmp(host, "[unknown]") || !std::strcmp(host, "?"))) host[0] = 0;
    return true;
}
bool NetLinkRejoinLast() {
    const rejoin::Last last = SavedParty();
    if (g_isGuest || last.kind == rejoin::Kind::None) return false;
    NetLinkStartParams p;
    p.steam = last.kind != rejoin::Kind::Net;
    p.steamPeer = last.host;
    strcpy_s(p.code, last.code);
    strcpy_s(p.address, last.address);
    p.listenPort = SettingInt("KH2COOP_LISTEN", 27701);
    if (!NetLinkStart(p)) return false;
    g_rejoinAt = GetTickCount64();
    LogLine("avatar link: rejoining the last party (%s)",
        last.kind == rejoin::Kind::Code ? "by its code" : last.kind == rejoin::Kind::Steam ? "by the host's Steam ID" : "by its address");
    return true;
}
bool NetLinkRejoinNotFound() { return g_hasRole && !g_hostRole && rejoin::NotFound(g_rejoinAt, GetTickCount64()); }
void NetLinkRememberParty() {
    g_rejoinAt = 0;
    g_partyKept = true;
    char address[32] = {};
    if (!g_useSteam && g_peerAddrKnown) {
        char ip[24] = {};
        inet_ntop(AF_INET, &g_peerAddress.sin_addr, ip, sizeof(ip));
        sprintf_s(address, "%s:%d", ip, ntohs(g_peerAddress.sin_port));
    }
    rejoin::Last last = rejoin::Choose(g_isGuest, g_useSteam, SteamPartyToldCode(), g_useSteam ? SteamPartyPeerId() : 0, address);
    last.at = static_cast<std::uint64_t>(std::time(nullptr));
    char value[64] = {};
    if (rejoin::Format(last, value, sizeof(value)) && SetPlayerSettingText("ONLINE_LAST", value))
        LogLine("avatar link: this party is kept for Rejoin Last Party");
}
unsigned NetLinkPlayerCount() { return g_party.enabled ? g_party.count : 2; }
unsigned NetLinkPartyLimit() { return g_party.enabled ? g_party.limit : 2; }
unsigned NetLinkPlayerId() { return g_party.enabled ? g_party.playerId : (g_hostRole ? 0 : 1); }
unsigned NetLinkReceivePlayerId() { return g_receiving ? g_activePeer : CanonicalPeer(); }
void NetLinkNoteWorldArrival(std::uint32_t sentAtMs) {
    const unsigned id = NetLinkReceivePlayerId();
    if (id >= kPartyPlayerCount) return;
    PeerStream& s = g_streams[id];
    const std::uint32_t now = NowMs();
    s.worldOffsets[s.worldOffsetNext] = static_cast<std::int32_t>(now - sentAtMs);
    s.worldOffsetNext = (s.worldOffsetNext + 1) % 128;
    if (s.worldOffsetCount < 128) ++s.worldOffsetCount;
    if (!s.worldSeen || static_cast<std::int32_t>(sentAtMs - s.worldNewestSentMs) > 0) s.worldNewestSentMs = sentAtMs;
    s.worldSeen = true;
    s.worldLastArrivalMs = now;
    ++s.worldPackets;
}
void NetLinkSendRawTo(unsigned playerId,const void* data,int len) {
    if(HasOpenLink() && playerId<NetLinkPlayerCount() && playerId!=NetLinkPlayerId())SendTo(g_party.enabled ? playerId : kPartyBroadcast,data,len);
}

void NetLinkSendRaw(const void* data, int len) {
    if (HasOpenLink()) BroadcastDatagram(data, len);
}

std::uint32_t NetLinkPlaybackSenderMs() { return ComputePlaybackClock(); }  // the sender-clock time being shown now
std::uint32_t NetLinkPlaybackSenderMsOf(unsigned playerId) {
    if (playerId >= kPartyPlayerCount) return 0;
    const PeerStream& s = g_streams[playerId];
    if (s.offsetCount == 0) return 0;
    std::int32_t offset = s.offsets[0];
    for (int i = 1; i < s.offsetCount; ++i) offset = (std::min)(offset, s.offsets[i]);
    return NowMs() - static_cast<std::uint32_t>(offset) - static_cast<std::uint32_t>(s.DelayMs());
}
bool NetLinkPlaybackOffsetOf(unsigned playerId, std::int32_t& offsetMs) {  // the offset NetLinkPlaybackSenderMsOf subtracts
    if (playerId >= kPartyPlayerCount) return false;
    const PeerStream& s = g_streams[playerId];
    if (s.offsetCount == 0) return false;
    offsetMs = s.offsets[0];
    for (int i = 1; i < s.offsetCount; ++i) offsetMs = (std::min)(offsetMs, s.offsets[i]);
    return true;
}
int NetLinkInterpMs() { return Stream().DelayMs(); }  // playback delay in ms
int NetLinkHitLagMs() { return g_hostAnswerMs < 0 ? NetLinkInterpMs() : g_hostShowsUsMs + g_hostAnswerMs; }
std::uint32_t NetLinkNowMs() { return NowMs(); }  // our link clock
std::uint32_t NetLinkBuild() { return kThisBuild; }  // this DLL's build id
std::uint32_t NetLinkPeerAgeMs() {
    const std::uint32_t avatar = Stream().remote.started ? NowMs() - Stream().lastArrivalMs : 0xFFFFFFFFu;
    const std::uint32_t lobby = g_lobbySeen ? static_cast<std::uint32_t>(GetTickCount64() - g_lobbyArrivalMs) : 0xFFFFFFFFu;
    return avatar < lobby ? avatar : lobby;
}
std::uint32_t NetLinkPartyAgeMs() {
    if (!PartyOnline() || g_party.playerId != 0) return NetLinkPeerAgeMs();
    // The online party's host: the freshest friend. One friend leaving must not stop everyone else's game, and reading one
    // fixed friend would show "Connection lost" for that one and miss the others.
    std::uint32_t best = 0xFFFFFFFFu;
    const std::uint32_t now = NowMs();
    for (unsigned id = 1; id < g_party.count && id < kPartyPlayerCount; ++id) {
        const PeerStream& s = g_streams[id];
        if (s.remote.started && now - s.lastArrivalMs < best) best = now - s.lastArrivalMs;
    }
    const std::uint32_t lobby = g_lobbySeen ? static_cast<std::uint32_t>(GetTickCount64() - g_lobbyArrivalMs) : 0xFFFFFFFFu;
    return best < lobby ? best : lobby;
}
// The second game on this PC (second_game.cpp).
int NetLinkGuestPort() { return PartyOnline() && (g_party.playerId == 0 || g_joined) ? g_guestPort : 0; }
int NetLinkGuestPlayerId() {
    if (!PartyOnline()) return -1;
    if (g_party.playerId != 0) return g_joined && g_guest.welcomed ? g_guest.id : -1;
    for (unsigned id = 1; id < g_party.count && id < kPartyPlayerCount; ++id)
        if (g_members[id].guest && g_members[id].local && MemberAlive(id)) return static_cast<int>(id);
    return -1;
}
namespace {
// The players in the online party as we know it; the host also counts the places it keeps.
unsigned TakenPlaces() {
    const std::uint8_t mask = PartyMask() & AllPlayers();
    unsigned in = 0;
    for (unsigned id = 0; id < kPartyPlayerCount; ++id)
        in += (mask >> id) & 1u || (g_party.playerId == 0 && id != 0 && id < g_party.count && places::Taken(PlaceOf(id)));
    return in;
}
}  // namespace
unsigned NetLinkPartyFreePlaces() {
    if (!PartyOnline() || (g_party.playerId != 0 && !g_joined)) return 0;
    const unsigned in = TakenPlaces();
    return g_party.limit > in ? g_party.limit - in : 0;
}
unsigned NetLinkLowestLimit() { return session_cap::LowestLimit(PartyOnline() ? TakenPlaces() : 2, SessionPlayerCap()); }
const char* NetLinkWhyEnded() { return g_removedUs ? "The host removed you from the party." : "The host closed the party."; }
int NetLinkRemovedNotice(void* out, int size) {
    const JoinPacket removed = RemovedPacket();
    if (size < static_cast<int>(sizeof(removed))) return 0;
    std::memcpy(out, &removed, sizeof(removed));
    return static_cast<int>(sizeof(removed));
}
unsigned NetLinkRemovableMask() {
    if (!PartyOnline() || g_party.playerId != 0) return 0;
    unsigned mask = 0;
    for (unsigned k = 1; k < kPartyPlayerCount; ++k)
        if (g_members[k].bound && !g_members[k].guest && MemberAlive(k)) mask |= 1u << k;
    return mask;
}
bool NetLinkRemovePlayer(unsigned playerId) {
    if (playerId >= kPartyPlayerCount || !(NetLinkRemovableMask() & (1u << playerId))) return false;
    Member& m = g_members[playerId];
    const Member who = m;
    LogLine("party link: our player removes P%u from the party", playerId + 1);
    for (int copies = 0; copies < 3; ++copies) TellRemoved(who);
    if (g_useSteam) {
        SteamPartyRemovePlayer(who.steam);
    } else {
        g_removed[g_removedNext] = who.addr;
        g_removedNext = (g_removedNext + 1) % static_cast<int>(sizeof(g_removed) / sizeof(g_removed[0]));
    }
    ForgetGuestsOf(playerId);
    FreeMember(m);
    PlayerGameIsNew(playerId);
    return true;
}

bool NetLinkSetPartyLimit(unsigned players) {
    if (!g_hasRole || !PartyOnline() || g_party.playerId != 0) return false;
    const unsigned limit = session_cap::LimitFor(players, TakenPlaces(), SessionPlayerCap());
    if (limit == g_party.limit) return false;
    g_party.limit = static_cast<std::uint8_t>(limit);
    const unsigned room = session_cap::PartyRoom(limit, PartyMask(), g_party.count);
    if (room != g_party.count) {
        g_party.count = static_cast<std::uint8_t>(room);
        PartyPlayersGrow();
    }
    g_refusedToldCount = 0;  // who found it full may ask again
    if (g_useSteam) SteamPartySetFriends(static_cast<int>(limit) - 1);
    LogLine("party link: our party takes %u players now", limit);
    return true;
}
unsigned NetLinkKeptPlaces() {
    if (!g_hasRole || !g_hostRole) return 0;
    if (PartyOnline()) {
        unsigned kept = 0;
        for (unsigned id = 1; id < g_party.count && id < kPartyPlayerCount; ++id) kept += PlaceOf(id) == places::Place::Held ? 1u : 0u;
        return kept;
    }
    if (g_useSteam) return SteamPartyKeptPlaces();
    return places::Of(g_adoptPeer && g_peerAddrKnown, g_partnerHeardMs, GetTickCount64()) == places::Place::Held ? 1 : 0;
}
bool NetLinkIsGuest() { return g_isGuest; }
bool NetLinkPartyFull() { return g_partyFull; }
unsigned NetLinkFullSize() { return g_fullSize; }
bool NetLinkReadHello(const void* data, int len, char (&code)[8]) {
    JoinPacket j;
    if (!ReadJoin(data, len, j) || j.kind != kJoinHello || (j.flags & kJoinViaGateway)) return false;
    std::snprintf(code, sizeof(code), "%s", j.code);
    return true;
}
void NetLinkTellFull(std::uint64_t steam, const void* hello, int len) {
    JoinPacket j;
    if (!ReadJoin(hello, len, j)) return;
    const unsigned size = g_party.enabled ? g_party.limit : 2;
    JoinPacket answer {kJoinMagic, kWireProtocolVersion, kThisBuild, kJoinFull, 0, 0, static_cast<std::uint8_t>(size), j.nonce, JoinFlags(0)};
    SteamPartySendTo(steam, &answer, kJoinBase);
    NoteRefused(steam, steam, size);
}
void NetLinkTellClosed(std::uint64_t steam) {
    const JoinPacket closed {kJoinMagic, kWireProtocolVersion, kThisBuild, kJoinClosed, 0, 0, 0, 0, JoinFlags(0)};
    for (int copies = 0; copies < 3; ++copies) SteamPartySendTo(steam, &closed, kJoinBase);
}
// Only reads the editions (NetLinkPeerEdition holds them). Our own slot is our own edition. In the plain two-player link
// the single peer is slot 0. A player whose edition is still unknown counts as maybe beta where it says so.
int NetLinkEditionOf(int playerId) {
    if (playerId == static_cast<int>(NetLinkPlayerId())) return EditionIsBeta() ? capability::kEditionBeta : capability::kEditionFull;
    return NetLinkPeerEdition(PartyOnline() ? playerId : 0);
}
bool NetLinkPeerIsBeta(int playerId) { return NetLinkEditionOf(playerId) == capability::kEditionBeta; }
namespace {
// The players present now: the online party's mask, else us and the two-player peer when it is there.
unsigned PresentPlayers() {
    if (PartyOnline()) return PartyMask() | (1u << g_party.playerId);
    return (1u << NetLinkPlayerId()) | (HasPeerAddress() ? 1u << (NetLinkPlayerId() ^ 1u) : 0u);
}
}  // namespace
bool NetLinkPartyHasBeta() {
    const unsigned present = PresentPlayers();
    for (int id = 0; id < kPartyPlayerCount; ++id)
        if ((present & (1u << id)) && capability::EditionMayBeBeta(NetLinkEditionOf(id))) return true;
    return false;
}
bool NetLinkPartyHasKnownBeta() {
    // The two-player link keeps the address of a friend who closed, so there silence says it left.
    if (!PartyOnline() && NetLinkPeerAgeMs() >= kMemberSilentMs) return false;
    const unsigned present = PresentPlayers();
    for (int id = 0; id < kPartyPlayerCount; ++id)
        if ((present & (1u << id)) && NetLinkPeerIsBeta(id)) return true;
    return false;
}
bool NetLinkHostIsBeta() {
    if (NetLinkPlayerId() == 0) return EditionIsBeta();
    return NetLinkPeerEdition(0) == capability::kEditionBeta;
}
bool NetLinkHostHasOtherBuild() { return g_otherBuildAtMs && GetTickCount64() - g_otherBuildAtMs < 10000; }
bool NetLinkGuestGatewayGone() { return g_isGuest && g_gatewayGone; }
void NetLinkGuestClosed() {
    if (g_isGuest || !PartyOnline()) return;
    if (g_party.playerId == 0) {  // the host: our own second game is a member of ours
        for (unsigned k = 1; k < g_party.count && k < kPartyPlayerCount; ++k) {
            Member& m = g_members[k];
            if (!m.bound || !m.guest || !m.local) continue;
            LogLine("party link: the second game on our PC closed: its place P%u is free", k + 1);
            FreeMember(m);
            PlayerGameIsNew(k);
        }
        return;
    }
    if (!g_guest.bound) return;  // a friend: forget it here, and tell the host (it frees the place)
    const std::uint32_t nonce = g_guest.nonce;
    ForgetGuest();
    LogLine("party link: the second game on this PC closed: forgotten, the host is told");
    if (!g_joined) return;
    JoinPacket gone {kJoinMagic, kWireProtocolVersion, kThisBuild, kJoinGone, 0, 0, 0, nonce, JoinFlags(kJoinViaGateway)};
    for (int copies = 0; copies < 3; ++copies) SendWireMember(0, &gone, sizeof(gone));  // a lost datagram: 10 s as before
}

void NetLinkGuestJoinAgain() {
    if (!g_isGuest) return;
    g_guestAuto = true;
    g_viaTryMs = 0;
}

bool NetLinkLobbyUp() { return HasOpenLink(); }
bool NetLinkPartyOnline() { return PartyOnline(); }
unsigned NetLinkPartyMask() { return PartyMask(); }
bool NetLinkIsSteam() { return g_useSteam; }

namespace {

// Spread between the fastest and slowest clock offsets seen on the main peer's stream.
// Measurement only (KH2COOP_STARVE_LOG=0 turns it off): once per frame, for each sender whose world stream is running,
// whether its newest sample is behind the playback clock; one summary line per sender every 30 s.
constexpr std::uint64_t kStreamLogEveryMs = 30000;
std::uint64_t g_streamLogAtMs = 0;
void StepDelays() {
    static std::uint32_t last = 0;
    const std::uint32_t now = NowMs();
    g_ourFrameMs = last ? static_cast<int>(now - last) : 0;
    last = now;
    static int logs = 0;
    for (unsigned id = 0; id < kPartyPlayerCount; ++id) {
        playback_delay::Delay& d = g_streams[id].delay;
        const float before = d.second;
        d.Step(g_ourFrameMs);
        if (d.second > before + 15.0f && logs++ < 40)
            LogLine("avatar link: P%u is shown up to %.0f ms late from now on (frames came %.0f and %.0f ms late)", id + 1,
                d.second + playback_delay::kSpare, d.longest, d.second);
    }
}
void NoteWorldStarve() {
    static const bool on = SettingInt("KH2COOP_STARVE_LOG", 1) == 1;
    if (!on) return;
    const std::uint32_t now = NowMs();
    for (unsigned id = 0; id < kPartyPlayerCount; ++id) {
        PeerStream& s = g_streams[id];
        if (!s.worldSeen || s.offsetCount == 0 || now - s.worldLastArrivalMs > 2000) continue;  // no world stream running
        s.worldStarve.Note(latency::NewestBehind(s.worldNewestSentMs, NetLinkPlaybackSenderMsOf(id)));
    }
    if (g_streamLogAtMs == 0) g_streamLogAtMs = now;
    if (!latency::SummaryDue(now, g_streamLogAtMs, kStreamLogEveryMs)) return;
    g_streamLogAtMs = now;
    for (unsigned id = 0; id < kPartyPlayerCount; ++id) {
        PeerStream& s = g_streams[id];
        if (s.worldPackets == s.worldPacketsAtLine && s.worldStarve.frames == 0) continue;
        const std::uint32_t tenths = s.worldStarve.TenthPercent();
        int poseSpread = 0;
        if (s.offsetCount > 0) poseSpread = latency::OffsetSpread(s.offsets, s.offsetCount);
        LogLine("avatar link: world stream P%u: spread=%d pose_spread=%d behind=%u.%u%% frames=%u packets=%u delay=%d",
            id + 1, latency::OffsetSpread(s.worldOffsets, s.worldOffsetCount), poseSpread, tenths / 10, tenths % 10,
            s.worldStarve.frames, s.worldPackets - s.worldPacketsAtLine, s.DelayMs());
        s.worldPacketsAtLine = s.worldPackets;
        s.worldStarve.Reset();
    }
    if (g_hostAnswerMs >= 0) LogLine("avatar link: the host shows us %d ms late, its answer took %d ms", g_hostShowsUsMs, g_hostAnswerMs);
}

std::int32_t MainStreamOffsetSpread() {
    const PeerStream& s = Stream();
    if (s.offsetCount == 0) return 0;
    std::int32_t lowest = s.offsets[0], highest = lowest;
    for (int i = 1; i < s.offsetCount; ++i) {
        lowest = (std::min)(lowest, s.offsets[i]);
        highest = (std::max)(highest, s.offsets[i]);
    }
    return highest - lowest;
}

}  // namespace

void NetLinkDiag(LinkDiag& out) {
    const PeerStream& s = Stream();
    out = LinkDiag {g_hostRole, g_useSteam, HasOpenLink() && HasPeerAddress(), g_avatarSeq, s.remote.received, s.remote.lost, s.remote.late,
                    static_cast<int>(MainStreamOffsetSpread()), s.DelayMs(), g_roundTripMs, NetLinkPeerAgeMs(),
                    s.remote.last.world, s.remote.last.room};
}

bool NetLinkPeerNow(PeerPose& out) {  // the main peer's latest pose; false when it is stale or unknown
    return NetLinkPlayerNow(CanonicalPeer(), out);
}
bool NetLinkPeerRecent(PeerPose& out, unsigned maxAgeMs) { return NetLinkPlayerRecent(CanonicalPeer(), out, maxAgeMs); }
bool NetLinkPlayerNow(unsigned playerId, PeerPose& out) { return NetLinkPlayerRecent(playerId, out, 500); }
bool NetLinkPeerSpot(std::uint8_t& world, std::uint8_t& room, std::uint16_t (&programs)[3], unsigned maxAgeMs) {
    const unsigned id = CanonicalPeer();
    if (id >= NetLinkPlayerCount() || id == NetLinkPlayerId()) return false;
    const PeerStream& stream = g_streams[id];
    if (!stream.remote.started || NowMs() - stream.lastArrivalMs > maxAgeMs) return false;
    const PoseDatagram& p = stream.remote.last;
    world = p.world;
    room = p.room;
    for (int k = 0; k < 3; ++k) programs[k] = p.programs[k];
    return true;
}
bool NetLinkPlayerMotionTime(unsigned playerId, std::uint32_t& motion, float& time) {
    if (playerId >= NetLinkPlayerCount() || playerId == NetLinkPlayerId()) return false;
    const PeerStream& stream = g_streams[playerId];
    if (!stream.remote.started || NowMs() - stream.lastArrivalMs > 500) return false;
    motion = stream.remote.last.motion;
    time = stream.remote.last.motionTime;
    return true;
}
bool NetLinkPlayerPlays(unsigned playerId) {
    PeerPose pose{};
    return NetLinkPlayerRecent(playerId, pose, kPresentPoseMs) && presence::InGame(pose.world);
}

int NetLinkPingOf(unsigned playerId) {
    if (playerId >= kPartyPlayerCount) return -1;
    const PingOf& p = g_pingOf[playerId];
    return p.at && NowMs() - p.at < kPingOldMs ? static_cast<int>(p.ms + 0.5f) : -1;
}

unsigned NetLinkPlayersInGame() {
    unsigned mask = 0;
    for (unsigned id = 0; id < NetLinkPlayerCount() && id < kPartyPlayerCount; ++id) {
        PeerPose pose{};
        if (NetLinkPlayerRecent(id, pose, presence::kAwayMs) && presence::InGame(pose.world)) mask |= 1u << id;
    }
    return mask;
}

bool NetLinkPlayerRecent(unsigned playerId, PeerPose& out, unsigned maxAgeMs) {
    if (playerId >= NetLinkPlayerCount() || playerId == NetLinkPlayerId()) return false;
    const PeerStream& stream = g_streams[playerId];
    if (!stream.remote.started || NowMs() - stream.lastArrivalMs > maxAgeMs) return false;
    const PoseDatagram& p = stream.remote.last;
    const auto has = [&p](unsigned bit) { return (p.flags & bit) != 0; };
    out = PeerPose {p.world, p.room, has(kFlagActor), has(kFlagAir), {p.pos[0], p.pos[1], p.pos[2]}, p.angle, p.motion,
                    has(kFlagDowned), p.hp, has(kFlagOtherBank), has(kFlagGetUp), p.maxHp, p.body, p.form, has(kFlagCaptured), p.mp,
                    p.maxMp, p.keyblade,
                    copy_clock::AgedTime(p.motionTime, static_cast<int>(NowMs() - stream.lastArrivalMs))};  // the party path: packet + age
    out.vel[0] = p.vel[0]; out.vel[1] = p.vel[1]; out.vel[2] = p.vel[2];
    out.grounded = board_ride::OnGround(p.grounded);
    out.rides = board_ride::Rides(p.grounded);
    out.eventRuns = board_ride::EventRuns(p.grounded);
    out.onBody = board_ride::OnBody(p.grounded);
    out.hiddenHeld = board_ride::HiddenWhileHeld(p.grounded);
    out.inScene = has(kFlagScene);
    return true;
}

namespace {

constexpr std::uint32_t kMagicSkipScene = 0x4B32484B;     // "KH2K": the host skipped a cutscene-only scene
constexpr std::uint32_t kMagicFlyShip = 0x6632484B;       // "KH2f": the other player's Gummi ship
constexpr std::uint32_t kMagicFlyBlueprint = 0x6232484B;  // "KH2b": its blueprint
constexpr std::uint32_t kMagicGummiMenu = 0x6732484B;     // "KH2g": the Gummi Menu after a mission

bool IsLobbyOnlyMagic(std::uint32_t magic) {
    return magic == kLobbyMagic || magic == kMagicFlyShip || magic == kMagicFlyBlueprint || magic == kMagicGummiMenu ||
           magic == kRxGummiShare || magic == kMagicSkipScene || magic == kRxReliable;
}

// One datagram while co-op is off (the title screen, a normal game, a Gummi Ship mission or the Gummi Menu after one).
// Avatar packets are thrown away. Kept: the party's lobby packets (party_save.cpp), the other players' Gummi ship
// packets (gummi_fly.cpp, gummi_share.cpp), the Gummi Menu state (gummi_lobby.cpp) and the cutscene skips (skip_sync.cpp), also in the
// must-arrive wrapper: a friend in a film scene has co-op off, and the host's skip has to reach it there. The host shows
// as joinable while the lobby is on. In a party each datagram names its sender: the Gummi modules hear who sent it
// (NetLinkReceivePlayerId).
void HandleLobbyOnlyDatagram(const char* data, int n, const sockaddr_in* from) {
    if (n < 10) return;
    std::uint32_t magic;
    std::memcpy(&magic, data, 4);
    // Any datagram of the partner's keeps its place, also one this path throws away.
    if (from && g_peerAddrKnown && SameAddress(g_peerAddress, *from)) g_partnerHeardMs = GetTickCount64();
    if (!IsLobbyOnlyMagic(magic)) return;
    if (from && g_peerAddrKnown && !g_adoptPeer &&
        (from->sin_addr.s_addr != g_peerAddress.sin_addr.s_addr || from->sin_port != g_peerAddress.sin_port))
        return;  // not from the partner's address
    if (from && !PartnerSourceAllowed(*from)) return;  // the partner's address is not for the taking
    if (magic == kMagicSkipScene) {
        SkipShareOnPacket(data, n);
        return;
    }
    if (magic == kRxReliable) {  // any other message stays unacked and comes again once co-op is on
        const auto* wrapper = reinterpret_cast<const unsigned char*>(data);
        const std::uint32_t kind = ReliableInnerKind(wrapper, n, NetLinkBuild());
        if (kind == 0 || kind == kMagicSkipScene) ReliableOnPacket(wrapper, n, static_cast<int>(g_activePeer));
        return;
    }
    if (magic == kMagicFlyShip || magic == kMagicFlyBlueprint) {
        GummiFlyOnPacket(data, n);
        return;
    }
    if (magic == kRxGummiShare) {
        GummiShareOnPacket(data, n);
        return;
    }
    if (magic == kMagicGummiMenu) {
        GummiLobbyOnPacket(data, n);
        return;
    }
    if (from && PartyLooksLikeState(data, n)) AdoptPeerAddress(*from);
    PartySaveOnPacket(data, n);
    NoteLobbyArrival();
}

// A decoded party packet, handled as coming from its sender.
void HandlePartyLobbyPacket(const PartyLinkPacket& packet) {
    g_activePeer = packet.senderId;
    g_receiving = true;
    HandleLobbyOnlyDatagram(reinterpret_cast<const char*>(packet.payload), static_cast<int>(packet.payloadSize), nullptr);
    g_activePeer = CanonicalPeer();
    g_receiving = false;
}

// A join-probe answer (a plain two-player link only listens for it while it is probing). True when the datagram was one.
bool TakeJoinAnswer(const char* data, int n, const sockaddr_in& from, std::uint64_t steam) {
    std::uint32_t magic = 0;
    if (n >= 4) std::memcpy(&magic, data, 4);
    if (magic != kJoinMagic || g_party.enabled) return false;
    if (g_probeParty) ProbeAnswer(data, n, from, steam);
    else if (!TakeFriendJoin(data, n, from, steam)) TwoPlayerAnswerHello(data, n, from);
    return true;
}

// The second game on this PC talks to us on the guest socket: its hellos and lobby packets.
void DrainGuestSocketLobby(char* buf, int cap) {
    sockaddr_in gfrom {};
    int got;
    for (int budget = 256; budget > 0; --budget) {
        got = ReadGuestSocket(buf, cap, gfrom);
        if (got < 0) break;
        if (!GuestDatagramOk(buf, got)) continue;
        PartyLinkPacket packet {};
        if (OnlineReceive(buf, got, gfrom, 0, packet, true)) HandlePartyLobbyPacket(packet);
    }
}

// Debug partyrehost: the Leave is done; once co-op is off at the title, host the party again as the ONLINE menu does.
void DebugRehostStep() {
    if (!g_debugRehostPlayers || g_hasRole || CoopOn() || !GameAtTitle()) return;
    NetLinkStartParams p;
    p.host = true;
    p.players = g_debugRehostPlayers;
    p.listenPort = g_debugRehostPort ? g_debugRehostPort : 27701;
    g_debugRehostPlayers = 0;
    LogLine("debug command: hosting a party of %d again on port %d: %s", p.players, p.listenPort,
        NetLinkStart(p) ? "started" : "refused");
}

}  // namespace

void NetLinkIgnore() {
    g_featureSends = 0;
    if (LeaveWhenHostClosed()) return;  // co-op off at the title: the host closed its party
    NoRoleSteamFrame();
    GuestAutoStart();
    DebugRehostStep();
    if (!HasOpenLink()) return;
    char buf[1500];
    GuestHousekeeping();
    // The title with co-op off is where every join hello / welcome is sent: the simulator's queue leaves here too
    // (it only left from NetLinkFrame before, so under loss nobody ever joined).
    if (g_netSimOn) ReleaseDueSimDatagrams();
    // Last, after whatever this function reads: acks already waiting settle their messages before any give-up or resend.
    struct ReliableAfterReading {
        ~ReliableAfterReading() { ReliableFrame(GetTickCount64()); }
    } reliableAfterReading;
    if (g_useSteam) {
        SteamPartyFrame(PartyLobbyWanted());
        PartyJoinStep();
        DrainGuestSocketLobby(buf, sizeof(buf));
        std::uint64_t steamFrom = 0;
        for (int budget = 1024; budget > 0; --budget) {
            const int n = SteamPartyReceiveFrom(buf, sizeof(buf), steamFrom);
            if (n <= 0) break;
            if (TakeJoinAnswer(buf, n, sockaddr_in {}, steamFrom)) continue;
            if (!PartyOnline()) {
                HandleLobbyOnlyDatagram(buf, n, nullptr);
                continue;
            }
            PartyLinkPacket packet {};
            if (OnlineReceive(buf, n, sockaddr_in {}, steamFrom, packet)) HandlePartyLobbyPacket(packet);
        }
        return;
    }
    DrainGuestSocketLobby(buf, sizeof(buf));
    PartyJoinStep();
    for (int budget = 1024; budget > 0; --budget) {
        sockaddr_in from {};
        int fromLen = sizeof(from);
        const int n = recvfrom(g_udpSocket, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &fromLen);
        if (n == SOCKET_ERROR) break;
        // KH2COOP_DEBUG=1, sent from this PC: debug commands work with co-op off too.
        if ((n == 12 || n == 20) && DebugCommandAllowed(from)) {
            std::uint32_t magic = 0;
            std::memcpy(&magic, buf, 4);
            if (magic == kRxDebug) {
                if (n == 12) HandleDebugShort(buf);
                else HandleDebugLong(buf);
                continue;
            }
        }
        if (AnswerLanQuery(buf, n, from)) continue;
        if (TakeJoinAnswer(buf, n, from, 0)) continue;
        if (!g_party.enabled) {
            HandleLobbyOnlyDatagram(buf, n, &from);
            continue;
        }
        PartyLinkPacket packet {};
        if (OnlineReceive(buf, n, from, 0, packet)) HandlePartyLobbyPacket(packet);
    }
}

namespace {

// Our feature bits and look go out every 2 s, and every 0.1 s for the first 20 sends after co-op comes on.
void SendFeaturesWhenDue() {
    const bool due = g_frameCount % 120 == 0 || (g_featureSends < 20 && g_frameCount % 6 == 0);
    if (!due) return;
    // The look is read here so that a save point pick goes out at once.
    const std::uint8_t look = static_cast<std::uint8_t>(CharacterSkinNextOwnLook());
    CapabilityDatagram features {kFeatureTag, kWireProtocolVersion, kThisBuild, g_ownFeatureMask, look, InstallDataId(),
        capability::kOwnCaps, static_cast<std::uint8_t>(EditionIsBeta() ? capability::kEditionBeta : capability::kEditionFull),
        ReliableOwnNonce(), kSourceId};
    BroadcastDatagram(&features, sizeof(features));
    ++g_featureSends;
}

void MixedPartyNoticeStep() {
    if (g_partyFull) return;  // turned away: we are in no party
    const unsigned present = PresentPlayers();
    unsigned full = 0, beta = 0;
    for (int id = 0; id < kPartyPlayerCount; ++id) {
        const int e = NetLinkEditionOf(id);
        if (e == capability::kEditionFull) full |= 1u << id;
        if (e == capability::kEditionBeta) beta |= 1u << id;
    }
    if (g_mixedParty.Step(present, full, beta)) g_mixedNoticeWaiting = true;
    const char* const text = EditionIsBeta() ? kMixedNoticeBeta : kMixedNotice;
    if (g_mixedNoticeWaiting && ChestSyncShowText(text, kSettingsNoticeIcon)) {
        g_mixedNoticeWaiting = false;
        LogLine("notice: %s", text);
    }
}

// Twice a second: a ping, for the round trip shown in the diagnostic panel.
void SendPingWhenDue() {
    if (g_frameCount % 30 != 15) return;
    RttProbeDatagram ping {kPingTag, kWireProtocolVersion, kThisBuild, 0, NowMs(), 0};
    BroadcastDatagram(&ping, sizeof(ping));
}

// Hand the puppet(s) the playback pose every frame while the data is fresh. After 2 s of silence nothing is fed, so the
// puppet's own staleness rule takes over.
void FeedPuppets() {
    if (!g_party.enabled) {
        if (Stream().historyCount > 0 && NowMs() - Stream().lastArrivalMs < 2000) ProxyOnPeerPose(PeerPoseForPlayback());
        return;
    }
    for (unsigned id = 0; id < kPartyPlayerCount; ++id) {
        if (id == g_party.playerId) continue;
        g_activePeer = id;
        const bool fresh = Stream().historyCount > 0 && NowMs() - Stream().lastArrivalMs < 2000;
        if (fresh) PartyPlayersOnPose(id, PeerPoseForPlayback());
    }
    g_activePeer = CanonicalPeer();
}

// The one-line link summary written about every 10 s.
void LogLinkSummary() {
    const PoseDatagram& last = Stream().remote.last;
    const std::int32_t spread = MainStreamOffsetSpread();
    LogLine("avatar link: sent %u, received %u in order, gaps %u, late %u, delay spread %d ms%s | peer world 0x%02X room "
        "0x%02X pos (%.0f, %.0f, %.0f) angle %.2f motion %u",
        g_avatarSeq, Stream().remote.received, Stream().remote.lost, Stream().remote.late, spread,
        HasPeerAddress() ? "" : " (friend not found yet)", last.world, last.room, last.pos[0], last.pos[1], last.pos[2],
        last.angle, last.motion);
    if (g_netSimOn && g_delayDropped) LogLine("avatar link: simulator dropped %u of our packets so far", g_delayDropped);
}

}  // namespace

void NetLinkFrame() {
    if (LeaveWhenHostClosed()) return;  // back at the title after playing (co-op still on): the host closed its party
    if (!HasOpenLink()) return;
    if (g_useSteam) SteamPartyFrame(true);
    GuestHousekeeping();
    PartyJoinStep();
    PublishOwnPose();
    SendStatusWhenDue();
    SendFeaturesWhenDue();
    SendPingWhenDue();
    if (g_netSimOn) ReleaseDueSimDatagrams();
    StepDelays();
    ReadIncomingPackets();
    ReliableFrame(GetTickCount64());  // after the reading: acks already waiting settle their messages first
    ServeReturnedMembers();
    ShowSettingsNoticeWhenCalm();
    MixedPartyNoticeStep();
    FeedPuppets();
    NoteWorldStarve();
    if (++g_frameCount % 600 == 0) LogLinkSummary();
}

}  // namespace kh2coop
