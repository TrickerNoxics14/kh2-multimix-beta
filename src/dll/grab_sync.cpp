// Grab mirroring for remote players' Sora copies.
//
// Enemy and field-object scripts run only on the host. Whenever one of them grabs, hooks, films or flashes the host's
// copy of a remote player, the host packs that call into a small "KH2B" packet and ships it to the player's own game,
// which plays it on the real Sora. While the copy stays held, the host also streams where it is drawn, and once the
// copy has been free for a few frames it sends a "let go". Environment switches: KH2COOP_GRAB_SYNC (1 enables),
// KH2COOP_GRAB_TRACE and KH2COOP_GRAB_HOLD_CAMERA.

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "aggro.hpp"
#include "avatar_link.hpp"
#include "common.hpp"
#include "desync_log.hpp"
#include "grab_orphan_rules.hpp"
#include "grab_sync.hpp"
#include "motion_mirror.hpp"
#include "party_link.hpp"
#include "party_players.hpp"
#include "pause_sync.hpp"
#include "peer_restart_rules.hpp"
#include "puppet.hpp"
#include "reaction_rules.hpp"
#include "reaction_sync.hpp"
#include "reliable_link.hpp"
#include "riku_hold.hpp"
#include "stand_in.hpp"
#include "world_census.hpp"
#include "world_sync.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

using U8 = std::uint8_t;
using U16 = std::uint16_t;
using U32 = std::uint32_t;
using U64 = std::uint64_t;
using UPtr = std::uintptr_t;
using I32 = std::int32_t;

// ======================================================================== packet layout

constexpr U32 PACKET_MAGIC = 0x4232484B;
constexpr U16 PACKET_VERSION = 6;
constexpr int RECORDS_MAX = 15;  // 11 + 15 * 73 = 1106 bytes: one reliable packet (kReliableMaxInner = 1176)

using namespace kh2coop::grab_orphan;  // OpKind (and the pure grab rules)
const char* const OP_LABEL[OP_TOTAL] = {
    "?",          "idle",          "grab motion", "place",       "facing",      "attach",
    "detach",     "move to space", "scene camera", "screen",     "let go",      "camera reset",
    "arena place", "held place",   "player call", "scope",        "fall motion", "ride",
    "fly",        "jump",
};

#pragma pack(push, 1)
struct Record {
    U32 seq;
    U8 kind;
    U16 netId;
    U16 instance;
    I32 argA;
    I32 argB;
    float vec[4];
    char tag[4];
    U64 rawArg;
    U32 extra[7];
};
struct Preamble {
    U32 magic;
    U16 version;
    U32 build;
    U8 count;
};
#pragma pack(pop)
static_assert(sizeof(Record) == 73, "a grab record must stay 73 bytes");
static_assert(sizeof(Preamble) == 11, "a grab packet preamble must stay 11 bytes");
static_assert(sizeof(Preamble) + RECORDS_MAX * sizeof(Record) <= kReliableMaxInner, "a grab packet rides the reliable channel");

// ======================================================================== game memory

namespace rva {
constexpr UPtr kListHead = static_cast<UPtr>(::kh2coop::offsets::kListHead);     // holds the actor pointer of our own Sora
constexpr UPtr kPlayer = static_cast<UPtr>(::kh2coop::offsets::kPlayer);   // the "player" the scripts act on (a copy while a boss script runs)
constexpr UPtr HANDLES = 0x2B0D720;      // table of 8-byte entries
constexpr UPtr kNow = static_cast<UPtr>(::kh2coop::offsets::kNow);          // 16-bit room number

constexpr UPtr STOP_ACTION = 0x3BFB70;
constexpr UPtr RESUME_BODY = 0x3B6750;  // (actor, why): takes one reason to stand still away
constexpr UPtr SET_ACTION = 0x3B4DA0;
constexpr UPtr CAPTURE = 0x3C6CC0;
constexpr UPtr SET_POS = 0x3B6100;        // what trap_obj_reset_pos runs: no blending from the old place
constexpr UPtr SET_POS_TRANS = 0x3B6510;  // what trap_obj_set_pos_trans runs
constexpr UPtr SET_DIR = 0x3B6420;
constexpr UPtr MOVER = 0x3B7CA0;  // (actor, out): turns the actor by its motion's last step and returns the way it goes
constexpr UPtr ATTACH = 0x3D9FE0;
constexpr UPtr kDetach = static_cast<UPtr>(::kh2coop::offsets::kDetach);
constexpr UPtr MOVE_SPACE = 0x3B9AC0;
constexpr UPtr CAMERA_START = 0x3DB2F0;
constexpr UPtr PLACE = 0x3B64D0;
constexpr UPtr JUMP = 0x3CBB00;  // (actor, velocity): the action "jump", what method_obj_jump runs before its motion
constexpr UPtr FLY = 0x421CE0;  // (actor, direction, speed): the action "fly", what trap_obj_fly runs
constexpr UPtr FLY_TO_JUMP = 0x3B8150;  // (actor): from flying into a fall, what trap_obj_fly_to_jump runs
}  // namespace rva

namespace field {
constexpr UPtr TEAM = static_cast<UPtr>(::kh2coop::actor_field::kTeam);
constexpr UPtr MODEL_ROW = 0x918;
constexpr UPtr ACTION = 0xC;  // u32: which action (0 idle, 3 attached, 5 fly) the actor is in
constexpr UPtr HOOK = 0xD48;
constexpr UPtr FLAGS = 0x18C;
constexpr UPtr FALL_MOTION = 0x118;  // i32: what trap_obj_set_fall_motion writes
constexpr UPtr ATTACH_REF = 0x6A0;
constexpr UPtr MOTION = 0x180;
constexpr UPtr CLOCK = 0x19C;
constexpr UPtr TRIGGERS = 0x2AD;
constexpr UPtr MOTION_FILE = 0x2B8;
constexpr UPtr WORLD_MATRIX = 0x40;
constexpr UPtr PLACE_VEC = 0x640 + 0x30;
constexpr UPtr MOTION_STEP = 0x254;  // four floats: how far the motion's last frame goes, x, y, z and turn
constexpr UPtr CAPTURE_BLOCK = 0x158;
constexpr U32 GRAB_MOTION_BIT = 1u << 14;
}  // namespace field

using FnStop = void(__fastcall*)(UPtr);
using FnSetAction = void(__fastcall*)(UPtr, I32);
using FnCapture = I32(__fastcall*)(UPtr, UPtr, I32, float);
using FnVec = void(__fastcall*)(UPtr, float*);
using FnAttach = UPtr(__fastcall*)(UPtr, UPtr, I32, I32);
using FnDetach = void(__fastcall*)(UPtr);
using FnFly = void(__fastcall*)(UPtr, float*, float);
using FnMoveSpace = void(__fastcall*)(UPtr, float, bool);
using FnCameraStart = void(__fastcall*)(UPtr, const char*, UPtr);
using FnScript = void(__fastcall*)(U64*);

template <typename Fn>
Fn CallableAt(UPtr offset) {
    return reinterpret_cast<Fn>(offset + GameBase());
}

// ======================================================================== tuning

constexpr U64 FREE_FRAMES_BEFORE_RELEASE = 10;
constexpr U64 HOLD_FRAMES_LIMIT = 60 * 30;
constexpr U64 PLACE_STREAM_STEP = 2;
constexpr float PLACE_TOLERANCE = 60.0f;
constexpr int HOLD_SLOTS = kPartyPlayerCount - 1;  // one per other player's copy (all grabbed at once)
constexpr int OUTBOX_SLOTS = 32;
// One read can deliver a whole reliable window of full grab packets (a friend back from a load); held places come on top.
constexpr int INBOX_SLOTS = reliable::kMaxInFlight * RECORDS_MAX + 32;
constexpr int VICTIM_SLOTS = 8;
constexpr int ATTACHED_SLOTS = 4;
constexpr int DEST_SLOTS = 8;
constexpr int RESEND_LIMIT = 3;
constexpr U64 STATS_STEP = 1800;
constexpr unsigned LOG_PER_ROOM = 80;
constexpr unsigned FLASH_LOG_LIMIT = 10;
constexpr U64 TRACE_STEP = 6;
constexpr unsigned TRACE_LINE_LIMIT = 600;
constexpr U64 REFUSAL_MEMORY = 120;

constexpr int NOT_REMOTE = -2;

// ======================================================================== state

struct Pending {
    Record rec;
    int tries;
    int dest;
};
struct Hold {
    UPtr copy;
    int dest;
    UPtr grabber;
    U64 startFrame;
    U64 lastSendFrame;
    U64 freeSince;
};
struct FilmLink {
    UPtr by;
    int dest;
    grab_orphan::Shot shot;  // does it still run there?
};
struct GrabVictimSlot {
    UPtr grabber;
    bool onCopy;
    int dest;  // remote player id of the hooked copy, as RemotePlayerOf reports it
    U32 seq;   // when it last hooked that player (st_victimSeq): the latest hooker of a player is its holder
};
// A player turned into a die or a card (Luxord, the Gamblers). The game gives them a new body, so the hold on the old one is
// over. In the host's game the old body is the friend's copy: it is let go half a second later, after the script's own next
// calls, while the stand-in hides it.
struct Captured {
    UPtr by;    // whose script did it: its capture end is theirs (0 = nobody)
    UPtr copy;  // still to be let go (0 = done)
    U64 frame;
};
struct AttachedRef {
    U16 netId;
    U16 instance;
};

bool st_enabled = false;
bool st_isHost = false;
bool st_traceOn = false;
bool st_traceWanted = false;  // the setting itself; st_traceOn is only ever true on the host
bool st_holdCamera = true;

U64 st_frame = 0;
U64 st_statsFrame = 0;

// host side
U32 st_nextSeq = 1;
Pending st_outbox[OUTBOX_SLOTS];
U32 st_outboxHead = 0;
Hold st_holds[HOLD_SLOTS];
FilmLink st_films[HOLD_SLOTS];
GrabVictimSlot st_victims[VICTIM_SLOTS];
Captured st_captured[8];  // by player id + 1 (-1: the one other player)
constexpr U64 CAPTURED_LET_GO = 30;
struct JustHeld {
    UPtr enemy;
    UPtr player;
    U64 frame;
} st_justHeld[8];
U32 st_justHeldNext = 0;
constexpr U64 FOLLOW_ON = 90;  // GrabShareJustHeldBy: what a script does right after its hold is still about that player
U32 st_victimHead = 0;
U32 st_victimSeq = 0;
U32 st_victimRoomKey = 0;
UPtr st_scopeRunningBy = 0;     // GrabShareScopeBusy: the boss whose scope runs (also one aimed at our own Sora)
U64 st_arenaFrame = 0;
UPtr st_arenaScript = 0;
unsigned st_flashLogged = 0;
grab_orphan::ScreenWhite st_screen;  // this game's whiteout state
unsigned st_traceLogged = 0;

// friend side
U32 st_lastSeq = 0;
peer_restart::RecentSeqs st_seen;  // the reliable records already taken
Record st_inbox[INBOX_SLOTS];
int st_inboxLen = 0;
AttachedRef st_attachedRefs[ATTACHED_SLOTS];
grab_orphan::FallMotion st_fall;
grab_orphan::Endings st_endings;  // the host's last ends: a late resent start of one is left out
grab_orphan::PassThrough st_pass;
grab_orphan::HeldFollow st_follow;
unsigned st_holdMoves = 0;  // of this hold: how often our Sora had to be moved, and how far off it was
float st_holdFarthest = 0.0f;
bool st_riding = false;  // the host's ride attached our Sora to our copy of the object
U64 st_rideFrame = 0;     // when the last ride or fly began
U32 st_flyAction = 0;     // our Sora's +0xC right after the host's fly; 0 = none to undo
U64 st_captureFrame = 0;
U64 st_placedFrame = 0;  // the host's script placed our Sora then
UPtr st_capturedSora = 0;
U64 st_releaseFrame = 0;
U64 st_refusedFrame = 0;
U64 st_stuckCheckFrame = 0;
int st_orphanMode = 1;       // KH2COOP_GRAB_ORPHAN_FIX: 1 act, 2 log only, 0 off
U32 st_orphanActs = 0;       // times the bank-pointer rule released our Sora
int st_unstickStage = 0;

// statistics
unsigned st_nGrabs = 0;
unsigned st_nSent = 0;
unsigned st_nHeldBack = 0;
unsigned st_nRun = 0;
unsigned st_nSkipped = 0;
unsigned st_nPlaceSent = 0;
unsigned st_nPlaceMoved = 0;
unsigned st_nPlaceKept = 0;
unsigned st_nArena = 0;
unsigned st_nPlayerCalls = 0;

// ======================================================================== basic helpers

template <typename T>
T ReadAt(UPtr addr) {
    const volatile T* src = reinterpret_cast<const volatile T*>(addr);
    return *src;
}

const char* PlayerLabel(int dest) {
    static char ring[4][16];
    static unsigned cursor = 0;
    if (dest < 0) return "the friend";
    char* out = ring[cursor++ & 3];
    std::snprintf(out, 16, "player %d", dest + 1);
    return out;
}

// Turns a script handle (top bit set, 6-bit table index, 25-bit offset) into an address, or 0.
UPtr ResolveHandle(U32 handle) {
    if ((handle & 0x80000000u) == 0) return 0;
    const unsigned tableIdx = (handle >> 25) & 0x3F;
    const UPtr base = ReadAt<UPtr>(GameBase() + rva::HANDLES + 8 * tableIdx);
    if (base == 0 || base == ~static_cast<UPtr>(0)) return 0;
    return base | (handle & 0x1FFFFFF);
}

// Script actor argument: a handle to a record whose +4 word is the actor's own handle.
UPtr ActorFromArg(U64 arg) {
    __try {
        const UPtr record = ResolveHandle(static_cast<U32>(arg));
        if (record == 0) return 0;
        return ResolveHandle(ReadAt<U32>(record + 4));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

const char* ModelName(UPtr actor) {
    __try {
        UPtr row = 0;
        if (actor != 0) row = ReadAt<UPtr>(actor + field::MODEL_ROW);
        return IsObjectEntry(row) ? reinterpret_cast<const char*>(row + 8) : "?";
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return "?";
    }
}

// Is it a body the host's game runs for everybody (enemies, field objects, story helpers)? A null actor (a script call with no
// script actor, e.g. at every real Limit start) is none, without the access violation the __except below used to swallow and
// log (Task 8r: "fault 0xC0000005 at kh2coop.dll+0x402C0 ... taken by our own __except" on the release DLL 7822e35a24ee).
bool HostRunsIt(UPtr actor) {
    if (actor == 0) return false;
    __try {
        return HostWorldRuns(actor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool FetchVector(U64 arg, float* out) {
    __try {
        const UPtr src = ResolveHandle(static_cast<U32>(arg));
        if (src == 0) return false;
        std::memcpy(out, reinterpret_cast<const void*>(src), 16);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool FetchTag(U64 arg, char* out) {
    __try {
        const UPtr src = ResolveHandle(static_cast<U32>(arg));
        if (src == 0) return false;
        for (int k = 0; k < 4; ++k) {
            const char c = ReadAt<char>(src + k);
            out[k] = c;
            if (c == 0) break;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Held means: a hook is set, the grab-motion flag is up, or something is attached to it.
bool IsHeld(UPtr actor) {
    __try {
        return ReadAt<U64>(actor + field::HOOK) != 0 ||
               (ReadAt<U32>(actor + field::FLAGS) & field::GRAB_MOTION_BIT) != 0 ||
               ResolveHandle(ReadAt<U32>(actor + field::ATTACH_REF)) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int MainRemotePlayer() { return PartyPlayersEnabled() ? PartyPlayersCanonicalPeer() : -1; }

// Which remote player an actor is the copy of (their link id), or NOT_REMOTE.
int RemotePlayerOf(UPtr actor) {
    if (actor == 0) return NOT_REMOTE;
    if (actor == ProxyCloneActor()) return MainRemotePlayer();
    if (PartyPlayersEnabled()) {
        const int peer = PartyPeerForActor(actor);
        if (peer >= 0) return peer;
    }
    return NOT_REMOTE;
}

// Our field Sora; 0 for the few frames the game's list head is another object (a story cutscene's start, a Game Over).
// ProxyIsFieldPlayer passes Sora's looks, his Drive Forms and Mickey.
UPtr OwnSora() {
    const UPtr actor = ReadAt<UPtr>(GameBase() + rva::kListHead);
    return actor != 0 && ProxyIsFieldPlayer(actor) ? actor : 0;
}

U32 CurrentRoomKey() { return ReadAt<U16>(GameBase() + rva::kNow) | 0x10000u; }

// Repeating log lines get a budget that restarts in every room.
bool LogAllowed() {
    static U32 loggedRoom = 0;
    static unsigned spent = 0;
    const U32 now = CurrentRoomKey();
    if (now != loggedRoom) {
        loggedRoom = now;
        spent = 0;
    }
    return spent++ < LOG_PER_ROOM;
}

Hold* HoldForCopy(UPtr copy) {
    if (copy == 0) return nullptr;
    for (int k = 0; k < HOLD_SLOTS; ++k)
        if (st_holds[k].copy == copy) return &st_holds[k];
    return nullptr;
}

// The player whose reaction command this boss carries out, 0 = none.
UPtr CommandPlayerOf(UPtr boss) {
    const UPtr starting = ThreatCommandUser(boss);
    return starting != 0 ? starting : CommandShareHeldBy(boss);
}

bool AnyHoldActive() {
    for (int k = 0; k < HOLD_SLOTS; ++k)
        if (st_holds[k].copy != 0) return true;
    return false;
}

// The one active hold, or null when there are none or several.
Hold* SoleHold() {
    Hold* only = nullptr;
    for (int k = 0; k < HOLD_SLOTS; ++k) {
        if (st_holds[k].copy == 0) continue;
        if (only != nullptr) return nullptr;
        only = &st_holds[k];
    }
    return only;
}

// ======================================================================== host: outbox

void PushOutbox(const Record& rec, int dest) {
    // The copy of a place nobody has taken stands hidden in the room, and an enemy can still catch it: nobody to tell.
    if (dest >= 0 && NetLinkPartyOnline() && !(NetLinkPartyMask() & (1u << dest))) return;
    Pending& slot = st_outbox[st_outboxHead % OUTBOX_SLOTS];
    slot.rec = rec;
    slot.tries = 0;
    slot.dest = dest;
    st_outboxHead += 1;
}

void SendRecord(Record rec, int dest, Hold* owner = nullptr) {
    rec.seq = st_nextSeq++;
    PushOutbox(rec, dest);
    ++st_nSent;
    if (owner != nullptr) {
        owner->lastSendFrame = st_frame;
        return;
    }
    for (int k = 0; k < HOLD_SLOTS; ++k) {
        Hold& h = st_holds[k];
        if (h.copy != 0 && (dest < 0 || h.dest == dest)) h.lastSendFrame = st_frame;
    }
}

// Streams the drawn position of a held copy: row 3 of its world matrix.
void SendHeldPosition(const Hold& h) {
    Record rec = {};
    __try {
        const UPtr rowAddr = h.copy + field::WORLD_MATRIX + 12 * sizeof(float);
        std::memcpy(rec.vec, reinterpret_cast<const void*>(rowAddr), sizeof(rec.vec));
        rec.argA = grab_orphan::FallsOnItsOwn((ReadAt<U32>(h.copy + field::FLAGS) & field::GRAB_MOTION_BIT) != 0,
            ReadAt<I32>(h.copy + field::MOTION)) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    rec.kind = OP_HELD_PLACE;
    rec.seq = st_nextSeq++;
    PushOutbox(rec, h.dest);
    ++st_nPlaceSent;
}

// First destination that still has something of this class to send and has not been served in this flush, or -2. The
// classes: the held-position stream (OP_HELD_PLACE: unreliable, resent up to RESEND_LIMIT times) and every other record
// (must-arrive: one reliable packet, sent once).
int PickDestination(const bool* served, bool held) {
    for (int k = 0; k < OUTBOX_SLOTS; ++k) {
        const Pending& p = st_outbox[(st_outboxHead + k) % OUTBOX_SLOTS];
        if (p.rec.seq == 0 || p.tries >= RESEND_LIMIT) continue;
        if ((p.rec.kind == OP_HELD_PLACE) != held) continue;
        if (p.dest < -1 || p.dest > 6) continue;
        if (served[p.dest + 1]) continue;
        return p.dest;
    }
    return -2;
}

// `picked` receives the outbox entries copied in (the caller marks the must-arrive ones sent once the channel took them).
int FillPacket(char* packet, int dest, bool held, Pending** picked) {
    int filled = 0;
    for (int k = 0; k < OUTBOX_SLOTS && filled < RECORDS_MAX; ++k) {
        Pending& p = st_outbox[(st_outboxHead + k) % OUTBOX_SLOTS];
        if (p.rec.seq == 0 || p.tries >= RESEND_LIMIT || p.dest != dest) continue;
        if ((p.rec.kind == OP_HELD_PLACE) != held) continue;
        std::memcpy(packet + sizeof(Preamble) + filled * sizeof(Record), &p.rec, sizeof(Record));
        if (held) ++p.tries;
        picked[filled] = &p;
        ++filled;
    }
    return filled;
}

// Must-arrive records go out once per destination on the reliable channel (first); the held-position stream goes out as
// a datagram, resent up to RESEND_LIMIT times.
void FlushOutbox() {
    char packet[sizeof(Preamble) + RECORDS_MAX * sizeof(Record)];
    for (int cls = 0; cls < 2; ++cls) {
        const bool held = cls == 1;
        bool served[DEST_SLOTS] = {};
        for (int pass = 0; pass < DEST_SLOTS; ++pass) {
            const int dest = PickDestination(served, held);
            if (dest == -2) break;
            served[dest + 1] = true;

            Pending* picked[RECORDS_MAX];
            const int filled = FillPacket(packet, dest, held, picked);
            Preamble pre;
            pre.magic = PACKET_MAGIC;
            pre.version = PACKET_VERSION;
            pre.build = NetLinkBuild();
            pre.count = static_cast<U8>(filled);
            std::memcpy(packet, &pre, sizeof(Preamble));
            const int total = static_cast<int>(sizeof(Preamble)) + filled * static_cast<int>(sizeof(Record));
            if (held) {
                if (dest >= 0) NetLinkSendRawTo(static_cast<unsigned>(dest), packet, total);
                else NetLinkSendRaw(packet, total);
            } else {
                // Only a send the channel queued marks the records sent: a refusal leaves tries alone, so the next flush retries.
                const bool queued = dest >= 0 ? ReliableSendNoted("grab", dest, packet, total) : ReliableBroadcast("grab", packet, total);
                if (queued)
                    for (int k = 0; k < filled; ++k) picked[k]->tries = RESEND_LIMIT;  // the reliable channel resends it: sent once
            }
        }
    }
}

// ======================================================================== host: holds, victims, tracing

Hold* BeginHold(UPtr grabber, UPtr copy, int dest) {
    if (Hold* existing = HoldForCopy(copy)) return existing;
    Hold* freeSlot = nullptr;
    for (int k = 0; k < HOLD_SLOTS && freeSlot == nullptr; ++k)
        if (st_holds[k].copy == 0) freeSlot = &st_holds[k];
    if (freeSlot == nullptr) return nullptr;
    freeSlot->copy = copy;
    freeSlot->dest = dest;
    freeSlot->grabber = grabber;
    freeSlot->startFrame = st_frame;
    freeSlot->lastSendFrame = st_frame;
    freeSlot->freeSince = 0;
    ++st_nGrabs;
    if (LogAllowed()) {
        LogLine("grab sync: %s grabs %s's Sora copy (#%u): the grab goes to their game, "
            "its camera and flashes stay out of ours",
            ModelName(grabber), PlayerLabel(dest), st_nGrabs);
    }
    ThreatBossActedOn(grabber, copy, "grabbed");
    return freeSlot;
}

void ForgetVictimsOnNewRoom() {
    const U32 now = CurrentRoomKey();
    if (now == st_victimRoomKey) return;
    st_victimRoomKey = now;
    std::memset(st_victims, 0, sizeof(st_victims));
    std::memset(st_captured, 0, sizeof(st_captured));
    std::memset(st_justHeld, 0, sizeof(st_justHeld));
    // The game reuses actor addresses from one room load to the next, so the camera links and the
    // running-scope boss (also keyed by enemy address) must not outlive the room either: a later enemy at the same
    // address would inherit them (its camera reset swallowed or sent, its aggro frozen for up to 75 s).
    std::memset(st_films, 0, sizeof(st_films));
    st_scopeRunningBy = 0;
}

bool VictimQualifies(UPtr grabber, UPtr actor, bool viaHook) {
    __try {
        if (ReadAt<U32>(grabber + field::TEAM) != 2) return false;
        if (!viaHook && ReadAt<U64>(actor + field::HOOK) == 0) return false;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Records which player an enemy has hooked (our Sora or a remote copy) so the objects it spawns follow that player.
void RecordVictim(UPtr grabber, UPtr actor, bool viaHook = false) {
    const UPtr mine = OwnSora();
    const int dest = (actor == mine) ? NOT_REMOTE : RemotePlayerOf(actor);
    if (grabber == 0 || actor == 0) return;
    if (actor != mine && dest == NOT_REMOTE) return;
    if (!VictimQualifies(grabber, actor, viaHook)) return;
    ForgetVictimsOnNewRoom();
    const bool onCopy = actor != mine;
    GrabVictimSlot* entry = nullptr;
    for (int k = 0; k < VICTIM_SLOTS; ++k)
        if (st_victims[k].grabber == grabber) entry = &st_victims[k];
    if (entry != nullptr && entry->onCopy == onCopy && (!onCopy || entry->dest == dest)) {
        entry->seq = ++st_victimSeq;  // hooked the same player again: it is that player's latest hooker now
        return;
    }
    if (entry == nullptr) entry = &st_victims[st_victimHead++ % VICTIM_SLOTS];
    entry->grabber = grabber;
    entry->onCopy = onCopy;
    entry->dest = dest;
    entry->seq = ++st_victimSeq;
    char whom[32] = "our Sora";
    if (onCopy) std::snprintf(whom, sizeof whom, "%s's copy", PlayerLabel(dest));
    LogLine("grab sync: %s hooked %s: the objects it made follow that player now", ModelName(grabber), whom);
}

// The actor a victim entry refers to at this moment (0 when that player's actor no longer exists).
UPtr VictimToActor(const GrabVictimSlot& v) {
    if (!v.onCopy) return OwnSora();
    if (v.dest == MainRemotePlayer()) return ProxyCloneActor();
    if (v.dest < 0) return 0;
    return PartyPlayerForPeer(static_cast<unsigned>(v.dest));
}

void DescribeActor(char* out, size_t cap, UPtr actor) {
    const UPtr mat = actor + field::WORLD_MATRIX;
    const UPtr pl = actor + field::PLACE_VEC;
    const I32 motion = ReadAt<I32>(actor + field::MOTION);
    const float clock = ReadAt<float>(actor + field::CLOCK);
    const U8 triggers = ReadAt<U8>(actor + field::TRIGGERS);
    const float dx = ReadAt<float>(mat + 12 * 4);
    const float dy = ReadAt<float>(mat + 13 * 4);
    const float dz = ReadAt<float>(mat + 14 * 4);
    const float px = ReadAt<float>(pl);
    const float py = ReadAt<float>(pl + 4);
    const float pz = ReadAt<float>(pl + 8);
    std::snprintf(out, cap, "motion %d clock %.1f triggers 0x%02X drawn (%.0f, %.0f, %.0f) place (%.0f, %.0f, %.0f)",
                  motion, clock, triggers, dx, dy, dz, px, py, pz);
}

bool DescribeHold(const Hold& h, char* grabberOut, char* copyOut, size_t cap) {
    __try {
        if (h.grabber != 0) DescribeActor(grabberOut, cap, h.grabber);
        if (h.copy != 0) DescribeActor(copyOut, cap, h.copy);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void TraceHold(const Hold& h) {
    if (!st_traceOn) return;
    if ((st_frame - h.startFrame) % TRACE_STEP != 0) return;
    if (st_traceLogged >= TRACE_LINE_LIMIT) return;
    char grabberText[160] = "-";
    char copyText[160] = "-";
    if (!DescribeHold(h, grabberText, copyText, sizeof(grabberText))) return;
    ++st_traceLogged;
    LogLine("grab trace: frame %llu of a grab of %s's copy | %s: %s | copy: %s",
        static_cast<unsigned long long>(st_frame - h.startFrame), PlayerLabel(h.dest), ModelName(h.grabber),
        grabberText, copyText);
}

// ======================================================================== host: player-form calls and arena moves

// The friend becomes a die or a card: their hold ends here, before the call that makes the new body. While it went on, their
// game pulled the card back to the held copy's place, and the copy stayed in the grab's motion for up to 30 s.
void EndHoldForCapture(int dest, UPtr by) {
    for (Hold& h : st_holds) {
        if (h.copy == 0 || h.dest != dest) continue;
        Record letGo = {};
        letGo.kind = OP_RELEASE;
        SendRecord(letGo, dest);
        ThreatBossActedOn(h.grabber, h.copy, "captured");  // its next calls (trap_player_card) are about them too
        LogLine("grab sync: %s is turned into something else: the hold on their Sora ends", PlayerLabel(dest));
        h = Hold{};
    }
    if (dest + 1 >= 0 && dest + 1 < 8) st_captured[dest + 1] = Captured{by, ReadAt<UPtr>(GameBase() + rva::kPlayer), st_frame};
}

// The remote player this actor's script turned into a die or a card, or NOT_REMOTE.
int CapturedBy(UPtr by) {
    if (by != 0)
        for (int k = 0; k < 8; ++k)
            if (st_captured[k].by == by) return k - 1;
    return NOT_REMOTE;
}

// Not from inside a script: the thread on the copy may be the one that runs.
void LetCapturedCopiesGo() {
    for (Captured& c : st_captured) {
        if (c.copy == 0 || st_frame - c.frame < CAPTURED_LET_GO) continue;
        const UPtr copy = c.copy;
        c.copy = 0;
        __try {
            if (ReadAt<UPtr>(GameBase() + ::kh2coop::offsets::kScriptThread) != 0) {
                c.copy = copy;
                continue;
            }
            if (RemotePlayerOf(copy) == NOT_REMOTE) continue;
            const bool hooked = ReadAt<U64>(copy + field::HOOK) != 0;
            if (hooked) CallableAt<FnStop>(::kh2coop::offsets::kReleaseHook)(copy);
            const bool held = IsHeld(copy);
            if (held) {
                CallableAt<FnStop>(rva::STOP_ACTION)(copy);
                CallableAt<FnSetAction>(rva::SET_ACTION)(copy, 0);
                ProxySetMotion(copy, 0);
            }
            StandInFadeIn(copy);
            LogLine("grab sync: the copy of the player who is a die or a card now is let go (script thread %d, grab motion %d, still held %d)",
                hooked ? 1 : 0, held ? 1 : 0, IsHeld(copy) ? 1 : 0);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
}

// Die / card / capture-form calls made while the game's "player" is a remote copy: sent on, not run here.
bool SendPlayerCallInstead(int table, int index, const U64* args) {
    int dest = RemotePlayerOf(ReadAt<UPtr>(GameBase() + rva::kPlayer));
    const UPtr caller = ScriptCensusScriptActor();
    const bool captureEnd = table == 1 && index == 243;
    if (captureEnd && dest == NOT_REMOTE && !SubstituteWeAreCaptured()) dest = CapturedBy(caller);
    if (dest == NOT_REMOTE) return false;
    if (table == 1 && index == 242) EndHoldForCapture(dest, caller);
    if (captureEnd && dest + 1 >= 0 && dest + 1 < 8) st_captured[dest + 1].by = 0;
    Record rec = {};
    rec.kind = OP_PLAYER_CALL;
    rec.argA = table;
    rec.argB = index;
    if (caller != 0) {
        U16 inst = 0;
        rec.netId = HostWorldNetIdOf(caller, &inst);
        rec.instance = inst;
    }
    int argCount;
    if (table == 1) {
        argCount = (index == 242) ? 1 : 0;
    } else if (index == 28) {
        argCount = 4;
    } else {
        argCount = (index == 30) ? 7 : 0;
    }
    for (int k = 0; k < argCount; ++k) rec.extra[k] = static_cast<U32>(args[k]);
    SendRecord(rec, dest);
    ++st_nHeldBack;
    ++st_nPlayerCalls;
    LogLine("grab sync: %s's %s(%u, ...) with the copy as the player: not run in our game, "
        "sent to the friend for its Sora (%u so far)",
        ModelName(caller), ScriptCensusTrapName(table, index), rec.extra[0], st_nPlayerCalls);
    return true;
}

bool MoveOwnSora(UPtr sora, float* pos) {
    __try {
        CallableAt<FnVec>(rva::PLACE)(sora, pos);
        CallableAt<FnStop>(rva::STOP_ACTION)(sora);
        CallableAt<FnSetAction>(rva::SET_ACTION)(sora, 0);
        ProxySetMotion(sora, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// A room-part swap (36 or 37) followed immediately by a Sora placement (148) from the same script relocates the player.
void WatchArenaCall(int index, const U64* args) {
    const UPtr caller = ScriptCensusScriptActor();
    if (!HostRunsIt(caller)) return;
    if (index != 148) {
        st_arenaFrame = st_frame;
        st_arenaScript = caller;
        return;
    }
    if (st_arenaFrame == 0) return;
    if (caller != st_arenaScript) return;
    if (st_frame - st_arenaFrame > 1) return;
    const UPtr target = ActorFromArg(args[0]);
    const UPtr mine = OwnSora();
    const bool targetIsCopy = RemotePlayerOf(target) != NOT_REMOTE;
    if (target == 0 || mine == 0) return;
    if (!targetIsCopy && target != mine) return;
    Record rec = {};
    if (!FetchVector(args[1], rec.vec)) return;
    for (int k = 0; k < 4; ++k) {
        if (std::isnan(rec.vec[k])) rec.vec[k] = 0.0f;
    }
    ++st_nArena;
    U16 inst = 0;
    rec.netId = HostWorldNetIdOf(caller, &inst);
    rec.instance = inst;
    rec.kind = OP_ARENA_PLACE;
    SendRecord(rec, -1);
    if (!targetIsCopy) {
        LogLine("grab sync: %s changed the arena and placed our Sora at (%.0f, %.0f, %.0f): "
            "sent to the friend for its Sora (%u so far)",
            ModelName(caller), rec.vec[0], rec.vec[1], rec.vec[2], st_nArena);
        return;
    }
    MoveOwnSora(mine, rec.vec);
    LogLine("grab sync: %s changed the arena and placed the friend's copy at (%.0f, %.0f, %.0f): "
        "our Sora placed there too, sent to the friend for its Sora (%u so far)",
        ModelName(caller), rec.vec[0], rec.vec[1], rec.vec[2], st_nArena);
}

// ======================================================================== friend: replaying host calls

// Sanity gate: a NaN, or a jump over 3000 from the last good place, is not followed (it would draw the copy off the
// map). KH2COOP_RC_PLACE_GATE=0 switches it off.
bool HeldPlaceAllowed(const Record& rec, bool haveOwn, const float (&own)[3]) {
    static rc_rules::HeldPlaceGate gate;
    static unsigned nRejected = 0;
    static U64 gateCapture = 0;
    const bool gateOn = SessionSettingInt("KH2COOP_RC_PLACE_GATE", 1) != 0;
    if (!gateOn) return true;
    if (gateCapture != st_captureFrame) {  // a new hold: nothing to compare with yet
        gateCapture = st_captureFrame;
        gate.Reset();
    }
    const float here[3] = {rec.vec[0], rec.vec[1], rec.vec[2]};
    const int before = gate.Rejects();
    if (!gate.Allow(here, haveOwn, own)) {
        ++nRejected;
        if (nRejected <= 20 || gate.StuckNow())
            LogLine("grab sync: the host's held place (%.0f, %.0f, %.0f) is not usable (NaN, or a jump over 3000 from the "
                "last good one or from our Sora): not followed (%u so far)", rec.vec[0], rec.vec[1], rec.vec[2], nRejected);
        if (gate.StuckNow())
            LogLine("grab sync: the held place was rejected %d times in a row: stuck; a place held for %d rejects in a row "
                "is taken as the new baseline", rc_rules::kHeldPlaceStuckAfter, rc_rules::kHeldPlaceRecoverAfter);
        return false;
    }
    if (before >= rc_rules::kHeldPlaceRecoverAfter - 1)
        LogLine("grab sync: the host's held place (%.0f, %.0f, %.0f) held for %d rejects in a row: taken as the new "
            "baseline", rec.vec[0], rec.vec[1], rec.vec[2], rc_rules::kHeldPlaceRecoverAfter);
    return true;
}

// Pulls our Sora to the drawn position of the host's held copy once it is farther away than PLACE_TOLERANCE.
void FollowHeldPosition(UPtr sora, const Record& rec) {
    if (sora == 0) return;
    if (st_captureFrame <= st_releaseFrame) return;
    __try {
        static int told = 0;
        if (grab_orphan::FallNow(told, rec.argA == 1, (ReadAt<U32>(sora + field::FLAGS) & field::GRAB_MOTION_BIT) != 0)) {
            ProxySetMotion(sora, grab_orphan::kFallMotion);
            LogLine("grab sync: the host's held copy falls in its own motion now: our Sora too");
        }
        if (grab_orphan::OwnMotionLeads(st_placedFrame, st_captureFrame, st_frame)) return;
        if (!grab_orphan::MayFollowHeldPlace(ResolveHandle(ReadAt<U32>(sora + field::ATTACH_REF)) != 0)) return;
        const UPtr mat = sora + field::WORLD_MATRIX;
        float off[3], own[3];
        for (int k = 0; k < 3; ++k) own[k] = ReadAt<float>(mat + (12 + k) * 4);
        for (int k = 0; k < 3; ++k) off[k] = rec.vec[k] - own[k];
        if (!HeldPlaceAllowed(rec, true, own)) return;
        const float dist = std::sqrt(off[0] * off[0] + off[1] * off[1] + off[2] * off[2]);
        const UPtr pl = sora + field::PLACE_VEC;
        if (st_follow.hold != st_captureFrame) {
            st_holdMoves = 0;
            st_holdFarthest = 0.0f;
        }
        const float held[3] = {rec.vec[0], rec.vec[1], rec.vec[2]};
        const grab_orphan::HeldStep step =
            grab_orphan::FollowStep(st_follow, st_captureFrame, held, dist, PLACE_TOLERANCE, st_frame);
        if (step == grab_orphan::HeldStep::Keep || step == grab_orphan::HeldStep::Lead) {
            st_pass.placeFrame = st_frame;
            ++st_nPlaceKept;
            if (step == grab_orphan::HeldStep::Keep) return;
            float* place = reinterpret_cast<float*>(pl);
            place[0] += off[0] * grab_orphan::kLeadShare;
            place[2] += off[2] * grab_orphan::kLeadShare;
            return;
        }
        if (step == grab_orphan::HeldStep::PutThrough || st_pass.sora != 0)
            grab_orphan::PassStart(st_pass, sora, ReadAt<U32>(sora + ::kh2coop::actor_field::kActorHandle),
                *reinterpret_cast<std::uint8_t*>(sora + field::FLAGS), st_frame);
        float target[4] = {ReadAt<float>(pl) + off[0], ReadAt<float>(pl + 4) + off[1],
                           ReadAt<float>(pl + 8) + off[2], ReadAt<float>(pl + 12)};
        CallableAt<FnVec>(rva::SET_POS)(sora, target);
        st_holdFarthest = (std::max)(st_holdFarthest, dist);
        ++st_nPlaceMoved;
        if (st_holdMoves++ < 5) {
            LogLine("grab sync: our Sora drawn %.0f from the host's held copy: moved to (%.0f, %.0f, %.0f)%s "
                "(%u moves, %u close enough)",
                dist, rec.vec[0], rec.vec[1], rec.vec[2], st_pass.sora ? ", through what stands there" : "", st_nPlaceMoved, st_nPlaceKept);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void StopPassing(const char* why) {
    __try {
        const UPtr sora = OwnSora();
        grab_orphan::PassStop(st_pass, sora, sora ? ReadAt<U32>(sora + ::kh2coop::actor_field::kActorHandle) : 0,
            sora ? reinterpret_cast<std::uint8_t*>(sora + field::FLAGS) : nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        st_pass = {};
    }
    LogLine("grab sync: our Sora followed the host's held copy (%u moves, the farthest %.0f): solid again, %s", st_holdMoves,
        st_holdFarthest, why);
    st_holdMoves = 0;
    st_holdFarthest = 0.0f;
}

// Result: 0 ran, 1 our game cannot be captured right now, 2 exception.
int RunHostPlayerCall(const Record& rec, FnScript fn, const char* label) {
    U64 argv[16] = {};
    for (int k = 0; k < 7; ++k) argv[k] = rec.extra[k];
    __try {
        if (rec.argA == 1 && rec.argB == 242) {
            U64 probe[16] = {};
            const auto canCapture = reinterpret_cast<FnScript>(ScriptCensusTrapReal(1, 355));
            if (canCapture != nullptr) canCapture(probe);
            if (canCapture != nullptr && static_cast<U32>(probe[0]) == 0) {
                st_refusedFrame = st_frame;
                ++st_nSkipped;
                LogLine("grab sync: the host's %s(%u) not run: our game says our Sora can't be captured now", label,
                    rec.extra[0]);
                return 1;
            }
            st_refusedFrame = 0;
            SubstituteOurCapture();
        }
        fn(argv);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 2;
    }
    return 0;
}

void ReplayPlayerCall(const Record& rec) {
    const auto fn = reinterpret_cast<FnScript>(ScriptCensusTrapReal(rec.argA, rec.argB));
    const char* label = ScriptCensusTrapName(rec.argA, rec.argB);
    if (fn == nullptr) {
        ++st_nSkipped;
        LogLine("grab sync: the host's %s not run: no such call in our game", label);
        return;
    }
    if (rec.argA == 1 && rec.argB == 243) {
        if (!SubstituteWeAreCaptured()) {
            ++st_nSkipped;
            LogLine("grab sync: the host's %s not run: our Sora isn't captured any more", label);
            return;
        }
    }
    const bool formState = rec.argA == 6 && (rec.argB == 27 || rec.argB == 29);
    if (formState && st_refusedFrame != 0 && st_frame - st_refusedFrame < REFUSAL_MEMORY) {
        ++st_nSkipped;
        LogLine("grab sync: the host's %s not run: our game refused the capture before it", label);
        return;
    }
    const int outcome = RunHostPlayerCall(rec, fn, label);
    if (outcome == 1) return;
    if (outcome == 2) {
        ++st_nSkipped;
        LogLine("grab sync: the host's %s on our Sora failed (exception)", label);
        return;
    }
    ++st_nRun;
    const char* winner = rec.netId != 0 ? ModelName(HostWorldBoundActor(rec.netId, rec.instance)) : "?";
    LogLine("grab sync: ran the host's %s(%u, %u, ...) on our Sora (the copy lost to %s in the host's game)", label,
        rec.extra[0], rec.extra[1], winner);
}

void NoteAttachedGrabber(const Record& rec) {
    AttachedRef* target = nullptr;
    for (int k = 0; k < ATTACHED_SLOTS && target == nullptr; ++k) {
        if (st_attachedRefs[k].netId == rec.netId && st_attachedRefs[k].instance == rec.instance)
            target = &st_attachedRefs[k];
    }
    for (int k = 0; k < ATTACHED_SLOTS && target == nullptr; ++k) {
        if (st_attachedRefs[k].netId == 0) target = &st_attachedRefs[k];
    }
    if (target == nullptr) target = &st_attachedRefs[0];
    target->netId = rec.netId;
    target->instance = rec.instance;
}

// STOP_ACTION (exe+0x3BFB70) is only a list test (Ghidra, F99), so the first call changes nothing; SET_ACTION 0 does the work.
void SetOwnSoraIdle(UPtr sora) {
    CallableAt<FnStop>(rva::STOP_ACTION)(sora);
    CallableAt<FnSetAction>(rva::SET_ACTION)(sora, 0);
}

// The action it is in now is one of the flying ones, "hit while flying" included (trap_obj_is_fly's first test).
bool ActionFlies(UPtr sora) {
    const UPtr action = ResolveHandle(ReadAt<U32>(sora + field::ACTION));
    return action != 0 && (ReadAt<U32>(action + 0xC) & 2) != 0;
}

// Detach (or let go): frees our Sora; a let go also detaches every remembered grabber still stuck to it.
void FreeOwnSora(const Record& rec, UPtr sora) {
    st_riding = false;
    if (ResolveHandle(ReadAt<U32>(sora + field::ATTACH_REF)) != 0) CallableAt<FnDetach>(rva::kDetach)(sora);
    if (rec.kind != OP_RELEASE) return;
    if (grab_orphan::PassEnds(st_pass, true, st_frame)) StopPassing("let go");
    I32 fall = 0;
    if (grab_orphan::RestoreFallMotion(st_fall, ReadAt<I32>(sora + field::FALL_MOTION), fall))
        *reinterpret_cast<I32*>(sora + field::FALL_MOTION) = fall;
    switch (grab_orphan::EndOfFly(st_flyAction, ReadAt<U32>(sora + field::ACTION), ActionFlies(sora))) {
        case grab_orphan::FlyEnd::Idle: SetOwnSoraIdle(sora); break;
        case grab_orphan::FlyEnd::Drop:
            CallableAt<FnDetach>(rva::FLY_TO_JUMP)(sora);
            LogLine("grab sync: our Sora was hit out of the host's fly before the let go: falls now");
            break;
        case grab_orphan::FlyEnd::Nothing: break;
    }
    st_flyAction = 0;
    st_stuckCheckFrame = st_frame + 1;
    st_releaseFrame = st_frame;
    st_unstickStage = 0;
    for (int k = 0; k < ATTACHED_SLOTS; ++k) {
        AttachedRef& ref = st_attachedRefs[k];
        UPtr grabber = 0;
        if (ref.netId != 0) grabber = HostWorldBoundActor(ref.netId, ref.instance);
        if (grabber != 0 && ResolveHandle(ReadAt<U32>(grabber + field::ATTACH_REF)) == sora) {
            CallableAt<FnDetach>(rva::kDetach)(grabber);
            if (LogAllowed()) LogLine("grab sync: our %s was still on our Sora at the let go: detached", ModelName(grabber));
        }
        ref = AttachedRef{};
    }
}

// Plays one host record on our Sora. Result: 0 exception, 1 ran, 2 nothing to run for this kind.
int PlayRecord(const Record& rec, UPtr sora, UPtr by, float& spaceDist) {
    __try {
        switch (rec.kind) {
            case OP_IDLE:
                SetOwnSoraIdle(sora);
                break;
            case OP_CAPTURE: {
                float blend = 0.0f;
                std::memcpy(&blend, &rec.argB, sizeof(blend));
                CallableAt<FnCapture>(rva::CAPTURE)(by + field::CAPTURE_BLOCK, sora, rec.argA, blend);
                st_captureFrame = st_frame;
                st_capturedSora = sora;
                break;
            }
            case OP_POS:
            case OP_DIR: {
                float vec[4];
                std::memcpy(vec, rec.vec, sizeof(vec));
                CallableAt<FnVec>(rec.kind == OP_DIR ? rva::SET_DIR : rec.argA == 1 ? rva::SET_POS_TRANS : rva::SET_POS)(sora, vec);
                if (rec.kind == OP_POS) st_placedFrame = st_frame;
                break;
            }
            case OP_ARENA_PLACE: {
                float vec[4];
                std::memcpy(vec, rec.vec, sizeof(vec));
                CallableAt<FnVec>(rva::PLACE)(sora, vec);
                // The script starts the standing motion too. Without it a player thrown into the air at that moment kept the
                // throw's motion on the ground, where nothing ends it: 30 s without control, until the next hit (Xigbar).
                SetOwnSoraIdle(sora);
                ProxySetMotion(sora, 0);
                break;
            }
            case OP_ATTACH:
                CallableAt<FnAttach>(rva::ATTACH)(by, sora, rec.argA, rec.argB);
                NoteAttachedGrabber(rec);
                break;
            case OP_RIDE:
                if (ResolveHandle(ReadAt<U32>(sora + field::ATTACH_REF)) != 0) {  // a second ride: free him first
                    if (LogAllowed()) LogLine("grab sync: a ride while our Sora is already attached: freed first");
                    CallableAt<FnDetach>(rva::kDetach)(sora);
                }
                CallableAt<FnAttach>(rva::ATTACH)(sora, by, rec.argA, rec.argB);
                st_riding = true;
                st_rideFrame = st_frame;
                break;
            case OP_FLY: {
                float vec[4], speed = 0.0f;
                std::memcpy(vec, rec.vec, sizeof(vec));
                std::memcpy(&speed, &rec.argA, sizeof(speed));
                CallableAt<FnFly>(rva::FLY)(sora, vec, speed);
                st_flyAction = ReadAt<U32>(sora + field::ACTION);
                st_rideFrame = st_frame;
                break;
            }
            case OP_JUMP: {  // its fall and land motions are the ones our Sora has anyway (motion + 1, + 2)
                float vec[4];
                std::memcpy(vec, rec.vec, sizeof(vec));
                CallableAt<FnVec>(rva::JUMP)(sora, vec);
                ProxySetMotion(sora, rec.argA);
                break;
            }
            case OP_FALL_MOTION: {
                I32* fall = reinterpret_cast<I32*>(sora + field::FALL_MOTION);
                grab_orphan::ChangeFallMotion(st_fall, *fall, rec.argA);
                *fall = rec.argA;
                break;
            }
            case OP_DETACH:
            case OP_RELEASE:
                FreeOwnSora(rec, sora);
                break;
            case OP_MOVE_SPACE:
                std::memcpy(&spaceDist, &rec.argA, sizeof(spaceDist));
                CallableAt<FnMoveSpace>(rva::MOVE_SPACE)(sora, spaceDist, rec.argB != 0);
                break;
            case OP_CAMERA: {
                char shot[8] = {};
                std::memcpy(shot, rec.tag, 4);
                UPtr focus = 0;
                if (rec.argB == 1) {
                    focus = sora;
                } else if (rec.argB == 2) {
                    focus = by;
                }
                CallableAt<FnCameraStart>(rva::CAMERA_START)(by, shot, focus);
                break;
            }
            case OP_CAMERA_RESET: {
                const int callIndex = (rec.argA == 223) ? 223 : 295;
                const auto fn = reinterpret_cast<FnScript>(ScriptCensusTrapReal(1, callIndex));
                U64 argv[16] = {};
                argv[0] = static_cast<U64>(rec.argB);
                if (fn != nullptr) fn(argv);
                break;
            }
            case OP_SCREEN: {
                if (rec.argA == 31) {
                    grab_orphan::Whiteout(st_screen, true);
                } else if (!grab_orphan::KeepWhitein(st_screen, true)) {
                    break;  // we never got its whiteout
                }
                const auto fn = reinterpret_cast<FnScript>(ScriptCensusTrapReal(0, rec.argA));
                U64 argv[16] = {};
                argv[0] = rec.rawArg;
                if (fn != nullptr) fn(argv);
                break;
            }
            default:
                return 2;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return 1;
}

// ======================================================================== Data Xigbar's scope

// His sniper view is the camera's scope mode: trap_camera_begin_scope(boss, drop) -> exe+0x1778D0(boss
// actor, drop): the camera (exe+0x718C60) goes to mode 7 (+0x48), the boss pointer to exe+0xABE5D0, the drop (200, how
// far below the boss the eye sits) to +0xABE5D8, defaults zoom +0xABE5DC 0.5 and closeup +0xABE5E0 10; the look-at
// point is a copy at exe+0x71A668 (trap_camera_set_scope_target_pos copies it, so the script sets it every frame); the
// camera tick (exe+0x1779C0) puts the eye on the line from the boss to that point; trap_camera_end_scope (1/283) ends
// mode 7. The game's script runs it in the host's game only, also when he aims at a friend. So the host sends the begin,
// zoom, closeup and end to the player he aims at (and keeps its own camera, as for grab cameras); that
// game runs the scope with its own copy of the boss, aimed at its own Sora every frame. The scope's crosshair picture
// is the host script's own (trap_picture_*): it is left out.
namespace scope {
constexpr UPtr BEGIN = 0x1778D0;
constexpr std::uint8_t BEGIN_BYTES[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x30, 0xF3, 0x0F, 0x10, 0x05};
constexpr UPtr POS = 0x3B5B40;  // (actor) -> its place (4 floats), as the scope tick reads the boss's
constexpr std::uint8_t POS_BYTES[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0xE8};
constexpr UPtr MODE = 0x718CA8, ZOOM = 0xABE5DC, CLOSEUP = 0xABE5E0, TARGET = 0x71A668;
constexpr int BEGIN_CALL = 281, END_CALL = 283, ZOOM_CALL = 312, CLOSEUP_CALL = 313, TARGET_CALL = 314;
constexpr U64 MAX_FRAMES = 60 * 75;  // no end from the host this long: ended here (his sniper phase is ~56 s)
}  // namespace scope

bool st_scopeOn = false;
UPtr st_scopeBoss = 0;  // our copy of the boss whose scope runs here
U16 st_scopeNet = 0, st_scopeInst = 0;
U64 st_scopeFrame = 0;
int st_scopeFuncs = -1;  // the game's functions are as expected: -1 not checked yet

bool ScopeFunctionsOk() {
    if (st_scopeFuncs < 0) {
        const auto same = [](UPtr rva, const std::uint8_t* b, std::size_t n) {
            return kh2coop::ExeCodeIs(rva, b, n);
        };
        st_scopeFuncs = same(scope::BEGIN, scope::BEGIN_BYTES, sizeof(scope::BEGIN_BYTES)) &&
                        same(scope::POS, scope::POS_BYTES, sizeof(scope::POS_BYTES));
        if (!st_scopeFuncs) LogLine("grab sync: the scope camera's functions differ here: a boss's scope view isn't shown");
    }
    return st_scopeFuncs == 1;
}

void ScopeAimAtOurSora() {
    const UPtr sora = OwnSora();
    if (!sora) return;
    const float* p = CallableAt<const float*(__fastcall*)(UPtr)>(scope::POS)(sora);
    if (!p) return;
    float* target = reinterpret_cast<float*>(GameBase() + scope::TARGET);
    target[0] = p[0];
    target[1] = p[1];
    target[2] = p[2];
    target[3] = 1.0f;
}

void ScopeEnd(const char* why) {
    if (!st_scopeOn) return;
    st_scopeOn = false;
    st_scopeBoss = 0;
    __try {
        if (ReadAt<U32>(GameBase() + scope::MODE) == 7) {
            const auto fn = reinterpret_cast<FnScript>(ScriptCensusTrapReal(1, scope::END_CALL));
            U64 argv[16] = {};
            if (fn != nullptr) fn(argv);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    LogLine("grab sync: the boss's scope view on our screen ended (%s)", why);
}

void ReplayScope(const Record& rec) {
    float value = 0.0f;
    std::memcpy(&value, &rec.vec[0], sizeof(value));
    __try {
        if (rec.argA == scope::BEGIN_CALL) {
            if (st_scopeOn) ScopeEnd("a new one began");
            const UPtr by = rec.netId != 0 ? HostWorldBoundActor(rec.netId, rec.instance) : 0;
            // Only over the normal camera (0 idle, 1 follow, 2): not over a grab or scene camera, which it would replace
            // for good.
            const U32 mode = ReadAt<U32>(GameBase() + scope::MODE);
            if (mode > 2) {
                LogLine("grab sync: the host's boss aims its scope at us, but our camera is busy (mode %u): not shown", mode);
                return;
            }
            if (!by || !OwnSora() || !ScopeFunctionsOk()) {
                LogLine("grab sync: the host's boss aims its scope at us, but %s: not shown",
                    !by ? "we have no copy of it" : !OwnSora() ? "our Sora isn't here" : "the functions differ");
                return;
            }
            CallableAt<void(__fastcall*)(UPtr, float)>(scope::BEGIN)(by, value);
            st_scopeOn = true;
            st_scopeBoss = by;
            st_scopeNet = rec.netId;
            st_scopeInst = rec.instance;
            st_scopeFrame = st_frame;
            ScopeAimAtOurSora();
            ++st_nRun;
            LogLine("grab sync: %s aims its scope at us: its sniper view runs on our screen", ModelName(by));
        } else if (!st_scopeOn) {
            return;
        } else if (rec.argA == scope::ZOOM_CALL) {
            *reinterpret_cast<float*>(GameBase() + scope::ZOOM) = value;
        } else if (rec.argA == scope::CLOSEUP_CALL) {
            *reinterpret_cast<float*>(GameBase() + scope::CLOSEUP) = value;
        } else if (rec.argA == scope::END_CALL) {
            ScopeEnd("the host's boss ended it");
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("grab sync: exception running the boss's scope view");
        st_scopeOn = true;  // so the end below runs
        ScopeEnd("an exception");
    }
}

// Every frame while the scope runs here: aimed at our Sora; ended when the camera left it, the boss or our Sora is
// gone (its pointer sits in the camera's scope state), or the host's end didn't come.
void ScopeFrame() {
    if (!st_scopeOn) return;
    __try {
        if (ReadAt<U32>(GameBase() + scope::MODE) != 7) {
            st_scopeOn = false;
            st_scopeBoss = 0;
            LogLine("grab sync: the scope view on our screen was ended by the game");
        } else if (!OwnSora() || HostWorldBoundActor(st_scopeNet, st_scopeInst) != st_scopeBoss) {
            ScopeEnd("the boss or our Sora is gone");
        } else if (st_frame - st_scopeFrame > scope::MAX_FRAMES) {
            ScopeEnd("no end from the host for 75 s");
        } else {
            ScopeAimAtOurSora();
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        st_scopeOn = true;
        ScopeEnd("an exception");  // its own __try; never left in mode 7 with nothing watching
    }
}

void ReplayRecord(const Record& rec) {
    if (!grab_orphan::TakeInOrder(st_endings, rec.kind, rec.argA, rec.argB, rec.seq, GetTickCount64())) {
        ++st_nSkipped;
        LogLine("grab sync: the host's %s (%d, %d) not run: it came after its end",
            rec.kind < OP_TOTAL ? OP_LABEL[rec.kind] : "?", rec.argA, rec.argB);
        return;
    }
    const UPtr sora = OwnSora();
    if (rec.kind == OP_SCOPE) {
        ReplayScope(rec);
        return;
    }
    if (rec.kind == OP_HELD_PLACE) {
        FollowHeldPosition(sora, rec);
        return;
    }
    if (rec.kind == OP_PLAYER_CALL) {
        ReplayPlayerCall(rec);
        return;
    }
    UPtr by = 0;
    if (rec.netId != 0) by = HostWorldBoundActor(rec.netId, rec.instance);
    const bool requiresGrabber = rec.kind == OP_CAPTURE || rec.kind == OP_ATTACH || rec.kind == OP_RIDE || rec.kind == OP_CAMERA;
    const char* label = rec.kind < OP_TOTAL ? OP_LABEL[rec.kind] : "?";
    const bool blocked = sora == 0 || (requiresGrabber && (by == 0 || !HostWorldSkipsBrain(by)));
    if (blocked) {
        ++st_nSkipped;
        if (LogAllowed()) {
            const char* why = (sora == 0) ? "no Sora of ours" : "no enemy of ours bound to the grabber";
            LogLine("grab sync: the host's %s (host#%u) not run: %s", label, rec.netId, why);
        }
        return;
    }
    constexpr bool MUTED = true;
    constexpr bool UNMUTED = false;
    // With 3+ players the other friends must see our grab motions: the capture is reported to them (never
    // to the host, which already played it on our copy).
    const bool captureToPeers = rec.kind == OP_CAPTURE && NetLinkPlayerCount() > 2;
    MoveEchoMute(MUTED);
    if (captureToPeers) MoveEchoCaptureToPeers(true);
    float spaceDist = 0.0f;
    const int outcome = PlayRecord(rec, sora, by, spaceDist);
    if (captureToPeers) MoveEchoCaptureToPeers(false);
    MoveEchoMute(UNMUTED);
    if (outcome == 2) return;
    if (outcome == 0) {
        ++st_nSkipped;
        LogLine("grab sync: the host's %s on our Sora failed (exception)", label);
        return;
    }
    ++st_nRun;
    if (!LogsEachRecord(rec.kind) || !LogAllowed()) return;
    if (rec.kind == OP_MOVE_SPACE) {
        LogLine("grab sync: ran the host's %s on our Sora (%.0f, %d)", label, spaceDist, rec.argB);
        return;
    }
    LogLine("grab sync: ran the host's %s on our Sora%s%s (%d, %d)", label, by != 0 ? " with our " : "",
        by != 0 ? ModelName(by) : "", rec.argA, rec.argB);
}

// After a let go: when our Sora is still playing the grab motion, set it idle once and look again later.
void UnstickOwnSora() {
    const UPtr sora = OwnSora();
    if (sora == 0) return;
    const bool inGrab = (ReadAt<U32>(sora + field::FLAGS) & field::GRAB_MOTION_BIT) != 0;
    const int driveForm = ProxyDriveForm();
    const char* moment = (st_unstickStage == 1) ? "half a second after set idle" : "at the let go";
    const int attachedNow = ResolveHandle(ReadAt<U32>(sora + field::ATTACH_REF)) != 0 ? 1 : 0;
    const int hookedNow = ReadAt<U64>(sora + field::HOOK) != 0 ? 1 : 0;
    const I32 motionNow = ReadAt<I32>(sora + field::MOTION);
    const char* motionFile = ReadAt<UPtr>(sora + field::MOTION_FILE) != 0 ? "a grabber's" : "its own";
    LogLine("grab sync: our Sora %s: grab motion %d, attached %d, hook %d, motion %d, motion file %s, Drive Form %d",
        moment, inGrab ? 1 : 0, attachedNow, hookedNow, motionNow, motionFile, driveForm);
    // A short capture leaves bit 14 clear while the grabber's motion file (+0x2B8) is still set and the motion is the
    // grabber's, which would leave our Sora frozen. Bit 14 or a bank pointer in the grab motion range
    // counts, unless our own Limit / reaction command or an attachment legitimately holds a bank.
    const UPtr bankPtr = ReadAt<UPtr>(sora + field::MOTION_FILE);
    const bool ownBank = ProxyOurLimitActive() || ProxyLimitCommand();
    const kh2coop::grab_orphan::Verdict verdict = kh2coop::grab_orphan::OrphanVerdict(
        inGrab, bankPtr, motionNow, ownBank, attachedNow != 0, st_captureFrame > st_releaseFrame);
    const bool act = kh2coop::grab_orphan::ShouldAct(st_orphanMode, verdict, inGrab);
    if (kh2coop::grab_orphan::ShouldLogNew(st_orphanMode, verdict, inGrab)) {
        LogLine("grab sync: our Sora kept the grabber's motion %d (bank %d, grab bit 0, %s) %s: %s (acted %u times)",
            motionNow, bankPtr != 0 ? 1 : 0, ownBank ? "own Limit running" : "no own Limit", moment,
            verdict == kh2coop::grab_orphan::Verdict::Stuck ? (act ? "released" : "would release, log only") : "no bank, not acted",
            st_orphanActs + (act ? 1u : 0u));
    }
    if (!act) {
        st_unstickStage = 0;
        return;
    }
    if (st_unstickStage != 0) {
        LogLine("grab sync: our Sora is STILL in the grab motion; nothing more to try");
        st_unstickStage = 0;
        return;
    }
    if (!inGrab) ++st_orphanActs;
    SetOwnSoraIdle(sora);
    ProxySetMotion(sora, 0);
    st_unstickStage = 1;
    st_stuckCheckFrame = st_frame + 30;
    LogLine("grab sync: our Sora is still in the grab motion though the host's copy is free: "
        "set idle (as trap_obj_idle) and its idle motion");
}

bool UnstickOwnSoraSafely() {
    __try {
        UnstickOwnSora();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ======================================================================== per-frame work

void UpdateHold(Hold& h) {
    if (h.copy == 0) return;
    if (h.dest == MainRemotePlayer() && ProxyCloneActor() != 0) h.copy = ProxyCloneActor();
    TraceHold(h);
    const bool stillThere = RemotePlayerOf(h.copy) == h.dest;
    const bool heldNow = stillThere && IsHeld(h.copy);
    if (heldNow && st_frame % PLACE_STREAM_STEP == 0) SendHeldPosition(h);
    if (heldNow) {
        if (h.freeSince != 0 && LogAllowed()) {
            LogLine("grab sync: %s's copy was free for %llu frames, then held again (let go after %llu)",
                PlayerLabel(h.dest), static_cast<unsigned long long>(st_frame - h.freeSince),
                static_cast<unsigned long long>(FREE_FRAMES_BEFORE_RELEASE));
        }
        h.freeSince = 0;
    } else if (h.freeSince == 0) {
        h.freeSince = st_frame;
    }
    const bool settled = h.freeSince != 0 && st_frame - h.freeSince >= FREE_FRAMES_BEFORE_RELEASE &&
                         st_frame - h.lastSendFrame >= FREE_FRAMES_BEFORE_RELEASE;
    const bool tooLong = st_frame - h.startFrame > HOLD_FRAMES_LIMIT && !RikuHoldKeeps(h.copy);
    if (!(settled || tooLong || !stillThere)) return;
    Record letGo = {};
    letGo.kind = OP_RELEASE;
    SendRecord(letGo, h.dest);
    ThreatBossActedOn(h.grabber, h.copy, "let go of");
    if (LogAllowed()) {
        LogLine("grab sync: %s's copy is free again after %.1f s: 'let go' sent to them "
            "(held places sent so far %u)",
            PlayerLabel(h.dest), (st_frame - h.startFrame) / 60.0, st_nPlaceSent);
    }
    h = Hold{};
}

// Nobody else can free our Sora when the host is gone in the middle of a ride or a fly.
void WatchRide() {
    if (!st_riding && st_flyAction == 0) return;
    __try {
        const UPtr sora = OwnSora();
        if (sora == 0) return;  // a load: the new Sora is not attached
        if (ResolveHandle(ReadAt<U32>(sora + field::ATTACH_REF)) == 0) st_riding = false;
        if (!st_riding && st_flyAction == 0) return;
        const U64 limit = RikuHoldHoldsUs() ? ~0ull : HOLD_FRAMES_LIMIT;
        if (!grab_orphan::RideEndsHere(st_isHost, NetLinkPartyAgeMs(), st_frame - st_rideFrame, limit)) return;
        LogLine("grab sync: the ride on our Sora ended here: no let go from the host");
        Record letGo = {};
        letGo.kind = OP_RELEASE;
        FreeOwnSora(letGo, sora);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        st_riding = false;
        st_flyAction = 0;
        LogLine("grab sync: exception ending the ride on our Sora");
    }
}

// The shots handed to friends: do they still run there (their avatar packets say so)?
void WatchShots() {
    for (FilmLink& film : st_films) {
        if (film.by == 0 || film.shot.startMs == 0) continue;
        PeerPose pose{};
        const bool heard = film.dest >= 0 ? NetLinkPlayerRecent(static_cast<unsigned>(film.dest), pose, 2000)
                                          : NetLinkPeerRecent(pose, 2000);
        grab_orphan::ShotGoesOn(film.shot, heard && pose.eventRuns, GetTickCount64());
    }
}

void RunHostFrame() {
    for (int k = 0; k < HOLD_SLOTS; ++k) UpdateHold(st_holds[k]);
    WatchShots();
    LetCapturedCopiesGo();
    FlushOutbox();
}

void RunFriendFrame() {
    if (PauseShareInOwnWindow()) return;  // our Sora is frozen there: what waits runs when the window closes
    for (int k = 0; k < st_inboxLen; ++k) ReplayRecord(st_inbox[k]);
    st_inboxLen = 0;
    if (st_stuckCheckFrame == 0 || st_frame < st_stuckCheckFrame) return;
    st_stuckCheckFrame = 0;
    if (!UnstickOwnSoraSafely()) LogLine("grab sync: exception checking our Sora after the let go");
}

// ======================================================================== host: routing script calls

bool RouteScreenFlash(int index, const U64* args) {
    const bool whiteout = index == 31;
    const UPtr caller = ScriptCensusScriptActor();
    const bool routed = st_isHost && HostRunsIt(caller);
    bool held = false;
    if (routed) {
        Record rec = {};
        rec.kind = OP_SCREEN;
        rec.argA = index;
        rec.rawArg = args[0];
        const UPtr player = CommandPlayerOf(caller);
        const bool ours = player != 0 && player == OwnSora();  // our own command on it: a friend's old hold has no part in it
        Hold* hold = ours ? nullptr : grab_orphan::HoldToFilm(st_holds, caller, player);
        if (hold == nullptr && !ours) hold = SoleHold();
        // A whiteout during a grab is the grabbed player's alone. A whitein goes to everybody: each game keeps it only
        // if its screen is white, wherever the whiteout went.
        if (!(ours && whiteout)) SendRecord(rec, whiteout && hold != nullptr ? hold->dest : -1, hold);
        held = whiteout && st_holdCamera && !ours && AnyHoldActive();
        if (!AnyHoldActive() && st_flashLogged++ < FLASH_LOG_LIMIT) {
            LogLine("grab sync: %s's screen %s sent to every friend", ModelName(caller),
                whiteout ? "whiteout" : "whitein");
        }
    }
    if (whiteout) {
        grab_orphan::Whiteout(st_screen, !held);
    } else {
        const bool keep = grab_orphan::KeepWhitein(st_screen, routed && st_holdCamera && AnyHoldActive());
        held = routed && !keep;
    }
    if (held) ++st_nHeldBack;
    return held;
}

bool RouteCameraReset(int index, const U64* args) {
    ForgetVictimsOnNewRoom();  // drop camera links of the previous room first
    const UPtr caller = ScriptCensusScriptActor();
    FilmLink* link = nullptr;
    for (int k = 0; k < HOLD_SLOTS; ++k)
        if (st_films[k].by != 0 && st_films[k].by == caller) link = &st_films[k];
    if (link == nullptr) return false;
    Record rec = {};
    U16 inst = 0;
    rec.netId = HostWorldNetIdOf(link->by, &inst);
    rec.instance = inst;
    rec.kind = OP_CAMERA_RESET;
    rec.argA = index;
    rec.argB = index == 223 && static_cast<U32>(args[0]) != 0 ? 1 : 0;  // trap_camera_cancel's: back behind the player
    SendRecord(rec, link->dest);
    if (LogAllowed()) {
        LogLine("grab sync: %s's camera reset sent to %s%s", ModelName(link->by), PlayerLabel(link->dest),
            st_holdCamera ? " (not run in our game)" : "");
    }
    *link = FilmLink{};
    if (!st_holdCamera) return false;
    ++st_nHeldBack;
    return true;
}

void RememberFilming(UPtr grabber, int dest) {
    ForgetVictimsOnNewRoom();  // drop camera links of the previous room first
    FilmLink* link = nullptr;
    for (int k = 0; k < HOLD_SLOTS; ++k)
        if (st_films[k].by == grabber) link = &st_films[k];
    for (int k = 0; k < HOLD_SLOTS && link == nullptr; ++k)
        if (st_films[k].by == 0) link = &st_films[k];
    if (link != nullptr) *link = FilmLink{grabber, dest, {GetTickCount64(), false}};
}

// The host: Data Xigbar's scope while he aims at another player (see "Data Xigbar's scope" above).
int st_scopeDest = -1;
UPtr st_scopeCaller = 0;
ULONGLONG st_scopeRunningSince = 0;  // (st_scopeRunningBy is declared at the top, next to the room key)
bool RouteScope(int index, const U64* args) {
    ForgetVictimsOnNewRoom();  // a scope boss of the previous room must not match a reused address
    const UPtr caller = ScriptCensusScriptActor();
    if (index == scope::BEGIN_CALL && HostRunsIt(caller)) {
        st_scopeRunningBy = caller;
        st_scopeRunningSince = GetTickCount64();
    }
    if (index == scope::END_CALL && caller == st_scopeRunningBy) st_scopeRunningBy = 0;
    if (index == scope::BEGIN_CALL) {
        if (st_scopeDest >= 0) {  // a begin without an end (a phase cut short): the old view ends first
            Record end = {};
            U16 inst = 0;
            end.netId = HostWorldNetIdOf(st_scopeCaller, &inst);
            end.instance = inst;
            end.kind = OP_SCOPE;
            end.argA = scope::END_CALL;
            SendRecord(end, st_scopeDest);
        }
        st_scopeDest = -1;
        st_scopeCaller = 0;
        if (!HostRunsIt(caller)) return false;
        const int pick = ThreatTargetOf(caller);  // 1 our Sora, else that player's id + 1
        if (pick < 2) return false;               // aimed at us: our own game's view
        st_scopeDest = pick - 1;
        st_scopeCaller = caller;
    }
    if (st_scopeDest < 0 || caller != st_scopeCaller) return false;
    if (index != scope::TARGET_CALL) {  // the look-at point is the aimed-at game's own Sora there
        Record rec = {};
        U16 inst = 0;
        rec.netId = HostWorldNetIdOf(caller, &inst);
        rec.instance = inst;
        rec.kind = OP_SCOPE;
        rec.argA = index;
        const U64 raw = args[index == scope::BEGIN_CALL ? 1 : 0];
        std::memcpy(&rec.vec[0], &raw, sizeof(float));  // the float argument (its low dword)
        SendRecord(rec, st_scopeDest);
        if (index != scope::ZOOM_CALL)
            LogLine("grab sync: %s's scope %s sent to %s%s", ModelName(caller),
                index == scope::BEGIN_CALL ? "begin (its sniper view)" : index == scope::END_CALL ? "end" : "closeup",
                PlayerLabel(st_scopeDest), st_holdCamera ? " (not run in our game)" : "");
    }
    if (index == scope::END_CALL) {
        st_scopeDest = -1;
        st_scopeCaller = 0;
    }
    if (!st_holdCamera) return false;
    ++st_nHeldBack;
    return true;  // our own camera stays ours
}

bool RouteGrabCall(int index, const U64* args) {
    const int copyArg = CopyArgIndex(index);
    if (copyArg == -3) return false;
    const UPtr caller = ScriptCensusScriptActor();
    if (!HostRunsIt(caller)) return false;
    const bool ride = index == 18 && grab_orphan::AttachOp(RemotePlayerOf(ActorFromArg(args[0])) != NOT_REMOTE,
                                         RemotePlayerOf(ActorFromArg(args[1])) != NOT_REMOTE) == OP_RIDE;
    UPtr grabber = (copyArg >= 1 || index == 164) ? ActorFromArg(args[0]) : caller;
    if (ride) grabber = ActorFromArg(args[1]);
    const UPtr player = CommandPlayerOf(caller);
    // His laser barrage is each game's own, whomever he threw a moment before.
    const bool ours = (player != 0 && player == OwnSora()) || RikuHoldOwnMove(caller);
    if (ours)  // the next camera reset is ours, not that of the friend it filmed before
        for (FilmLink& film : st_films)
            if (film.by == caller) film = FilmLink{};
    Hold* running = ours ? nullptr : grab_orphan::HoldToFilm(st_holds, caller, player);
    const bool filmsOwnGrab = copyArg == 2 && running != nullptr && ActorFromArg(args[0]) == caller &&
                              (ActorFromArg(args[2]) == caller || ActorFromArg(args[2]) == 0);
    UPtr copy = 0;
    int dest = -1;
    if (filmsOwnGrab) {
        copy = running->copy;
        dest = running->dest;
    } else if (copyArg < 0) {
        if (ours) return false;  // it films our own command, not the friend it held a moment ago
        Hold* known = grab_orphan::HoldToFilm(st_holds, grabber, grabber == caller ? player : UPtr{0});
        if (known == nullptr) known = SoleHold();
        if (known == nullptr && !AnyHoldActive()) return false;
        if (known != nullptr) {
            copy = known->copy;
            dest = known->dest;
        }
    } else {
        copy = ActorFromArg(args[ride ? 0 : copyArg]);
        dest = RemotePlayerOf(copy);
        if (dest == NOT_REMOTE) return false;
    }

    Record rec = {};
    U16 inst = 0;
    rec.netId = HostWorldNetIdOf(grabber, &inst);
    rec.instance = inst;
    bool holdBack = false;
    if (index == 74) {
        rec.kind = OP_IDLE;
    } else if (index == 29 || index == 18) {
        rec.kind = (index == 29) ? OP_CAPTURE : ride ? OP_RIDE : OP_ATTACH;
        rec.argA = static_cast<I32>(args[2]);
        rec.argB = static_cast<I32>(args[3]);
    } else if (index == 153 || index == 217 || index == 79) {
        rec.kind = (index == 79) ? OP_DIR : OP_POS;
        rec.argA = index == 217 ? 1 : 0;
        if (!FetchVector(args[1], rec.vec)) return false;
    } else if (index == 58 || index == 55) {
        rec.kind = index == 58 ? OP_FLY : OP_JUMP;
        if (!FetchVector(args[1], rec.vec)) return false;
        for (float& v : rec.vec)
            if (std::isnan(v)) v = 0.0f;  // as the game's own calls do
        rec.argA = static_cast<I32>(args[2]);
    } else if (index == 102) {
        rec.kind = OP_DETACH;
    } else if (index == 179) {
        rec.kind = OP_FALL_MOTION;
        rec.argA = static_cast<I32>(args[1]);
    } else if (index == 220) {
        rec.kind = OP_MOVE_SPACE;
        rec.argA = static_cast<I32>(args[1]);
        rec.argB = (static_cast<U32>(args[2]) != 0) ? 1 : 0;
    } else {
        // 157, 219 and 164: a scene camera shot
        rec.kind = OP_CAMERA;
        if (copyArg == 2) {
            const UPtr third = ActorFromArg(args[2]);
            if (third == copy) {
                rec.argB = 1;
            } else {
                rec.argB = (third != 0) ? 2 : 0;
            }
        }
        if (!FetchTag(args[1], rec.tag)) return false;
        holdBack = st_holdCamera;
    }

    Hold* owner = nullptr;
    // A detach or a fall motion change grabs nobody: it starts no hold.
    if (copy != 0)
        owner = (rec.kind == OP_DETACH || rec.kind == OP_FALL_MOTION) ? HoldForCopy(copy) : BeginHold(grabber, copy, dest);
    if (rec.kind == OP_CAMERA) RememberFilming(grabber, dest);
    SendRecord(rec, dest, owner);
    if (holdBack) ++st_nHeldBack;
    if (LogsEachRecord(rec.kind) && LogAllowed()) {
        LogLine("grab sync: %s's %s on %s's copy sent to them%s", ModelName(grabber), OP_LABEL[rec.kind],
            PlayerLabel(dest), holdBack ? " (not run in our game)" : "");
    }
    return holdBack;
}

}  // namespace

// ======================================================================== exported entry points

// puppet.cpp's no-clip watchdog: our own Sora's idle, the way UnstickOwnSora sets it (STOP_ACTION, SET_ACTION 0),
// under a fault guard. The caller adds ProxySetMotion(sora, 0). False = the game's call faulted.
bool GrabIdleOwnSora(std::uintptr_t sora) {
    __try {
        SetOwnSoraIdle(sora);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Every frame, co-op on or off (AlwaysOnFrames): a scope running here is watched, and ended when co-op went off, we host
// now, or the link is gone (it holds a raw pointer to our copy of the boss, and GrabShareFrame runs only
// while co-op is on and the host world is enabled).
void GrabShareScopeWatch() {
    WatchRide();
    if (!st_scopeOn) return;
    if (!CoopOn() || st_isHost || !st_enabled) {
        ScopeEnd(!CoopOn() ? "co-op is off" : "we host now");
        return;
    }
    ScopeFrame();
}

bool GrabShareScopeBusy(std::uintptr_t boss) {
    ForgetVictimsOnNewRoom();  // no aggro freeze from a scope that ran in the previous room
    return boss != 0 && boss == st_scopeRunningBy && GetTickCount64() - st_scopeRunningSince < 75000;
}

void GrabShareForgetActor(std::uintptr_t actor) {
    if (grab_orphan::ForgetGrabber(st_films, st_victims, st_scopeRunningBy, static_cast<UPtr>(actor)))
        LogLine("grab sync: a freed actor's camera link or running scope dropped");
}

// The party link says player `id`'s game restarted. Our grab stream comes from the host only (player 0): its records count from
// 1 again, and the ones still in the inbox are from the game that is gone.
void GrabShareOnPeerRestart(unsigned id) {
    if (id != 0 || st_isHost) return;
    peer_restart::PeerRestarted(st_lastSeq);
    st_seen = {};
    st_endings = {};
    st_inboxLen = 0;
}

void GrabShareSetRole(bool host) {
    if (st_scopeOn) ScopeEnd("the role changed");
    st_scopeDest = -1;
    st_scopeCaller = 0;
    st_scopeRunningBy = 0;
    if (!st_enabled) return;
    st_isHost = host;
    st_traceOn = host && st_traceWanted;
    st_frame = 0;
    st_statsFrame = 0;
    st_nextSeq = 1;
    std::memset(st_outbox, 0, sizeof st_outbox);
    st_outboxHead = 0;
    std::memset(st_holds, 0, sizeof st_holds);
    std::memset(st_films, 0, sizeof st_films);
    std::memset(st_victims, 0, sizeof st_victims);
    std::memset(st_captured, 0, sizeof st_captured);
    std::memset(st_justHeld, 0, sizeof st_justHeld);
    st_victimHead = 0;
    st_victimRoomKey = 0;
    st_arenaFrame = 0;
    st_arenaScript = 0;
    st_flashLogged = 0;
    st_screen = {};
    st_traceLogged = 0;
    st_lastSeq = 0;
    st_seen = {};
    std::memset(st_inbox, 0, sizeof st_inbox);
    st_inboxLen = 0;
    std::memset(st_attachedRefs, 0, sizeof st_attachedRefs);
    if (st_pass.sora != 0) StopPassing("the session starts over");
    st_fall = {};
    st_flyAction = 0;
    st_endings = {};
    st_captureFrame = st_placedFrame = 0;
    st_capturedSora = 0;
    st_releaseFrame = 0;
    st_refusedFrame = 0;
    st_stuckCheckFrame = 0;
    st_unstickStage = 0;
    st_nGrabs = st_nSent = st_nHeldBack = st_nRun = st_nSkipped = 0;
    st_nPlaceSent = st_nPlaceMoved = st_nPlaceKept = st_nArena = st_nPlayerCalls = 0;
}

// Our records run before the game moves its actors, the host's script runs after it. So the step a grab motion sets up at
// its clock 0 (Final Xemnas's throw: a turn of 0.2) is replaced by the next one in the host's game before anybody uses it,
// and would turn our Sora out of the facing the grab gave it, with the shot's camera after it.
namespace {
using FnMover = void*(__fastcall*)(UPtr, float*);
FnMover st_moverReal = nullptr;

void* __fastcall OnMover(UPtr actor, float* out) {
    if (actor != 0 && actor == st_capturedSora && st_captureFrame == st_frame)
        std::memset(reinterpret_cast<void*>(actor + field::MOTION_STEP), 0, 4 * sizeof(float));
    return st_moverReal(actor, out);
}
}  // namespace

void GrabShareInit(bool host) {
    st_isHost = host;
    st_enabled = SettingInt("KH2COOP_GRAB_SYNC", 1) == 1;
    st_traceWanted = SettingInt("KH2COOP_GRAB_TRACE", 0) == 1;
    st_orphanMode = SettingInt("KH2COOP_GRAB_ORPHAN_FIX", 1);
    st_holdCamera = SettingInt("KH2COOP_GRAB_HOLD_CAMERA", 1) == 1;
    GrabShareSetRole(host);
    if (!st_enabled) return;
    constexpr std::uint8_t kMoverSig[] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x08, 0x48, 0x89, 0x78, 0x10, 0x55};
    if (!st_moverReal) InstallHook(rva::MOVER, kMoverSig, sizeof kMoverSig, reinterpret_cast<void*>(&OnMover), reinterpret_cast<void**>(&st_moverReal), "the grabs' mover");
    const char* mode = host ? "an enemy's grab of the friend's copy goes to the friend's game"
                            : "the host's enemies' grabs of our copy play on our Sora";
    LogLine("grab sync: on (%s)", mode);
}

void GrabShareFrame() {
    if (!st_enabled) return;
    ++st_frame;
    if (grab_orphan::PassEnds(st_pass, false, st_frame)) StopPassing("no held place came");
    if (st_isHost) {
        RunHostFrame();
    } else {
        RunFriendFrame();
    }
    const bool anyActivity = st_nSent != 0 || st_nRun != 0 || st_nSkipped != 0;
    if (st_frame - st_statsFrame >= STATS_STEP && anyActivity) {
        st_statsFrame = st_frame;
        LogLine("grab sync: so far %u grabs of the copy, %u calls sent (%u not run in our game); "
            "%u run on our Sora, %u not run",
            st_nGrabs, st_nSent, st_nHeldBack, st_nRun, st_nSkipped);
    }
}

void GrabShareOnPacket(const char* buf, int n) {
    if (!st_enabled || st_isHost) return;
    if (n < static_cast<int>(sizeof(Preamble))) return;
    Preamble pre;
    std::memcpy(&pre, buf, sizeof(pre));
    if (pre.version != PACKET_VERSION || pre.build != NetLinkBuild()) return;
    const int expected = static_cast<int>(sizeof(Preamble)) + pre.count * static_cast<int>(sizeof(Record));
    if (n != expected) return;
    for (int k = 0; k < pre.count; ++k) {
        Record rec;
        std::memcpy(&rec, buf + sizeof(Preamble) + k * sizeof(Record), sizeof(rec));
        if (!grab_orphan::CleanRecord(rec)) {
            static U32 logged = 0;  // one line per kind; bit 0: a kind we don't know
            const U32 bit = 1u << (rec.kind < OP_TOTAL ? rec.kind : 0);
            if ((logged & bit) == 0) {
                logged |= bit;
                LogLine("grab sync: refused the host's %s (%d, %d): not a call our game may run for it",
                    rec.kind < OP_TOTAL ? OP_LABEL[rec.kind] : "record", rec.argA, rec.argB);
            }
            continue;
        }
        if (PauseShareInOwnWindow()) {
            st_inboxLen = KeepForAfterWindow(st_inbox, st_inboxLen, INBOX_SLOTS, rec);
            continue;
        }
        // A number far below the newest: the host restarted. A full inbox: leave the
        // record out and keep `st_lastSeq`, so its repeat can still enter.
        if (rec.kind == OP_HELD_PLACE) {
            if (peer_restart::JudgeSeq(st_lastSeq, rec.seq, st_inboxLen >= INBOX_SLOTS) != peer_restart::SeqVerdict::Take) continue;
            // By seq like the must-arrive records, so the replay order is the host's order whichever arrived first (JudgeSeq
            // already checked the room).
            st_inboxLen = peer_restart::InsertBySeq(st_inbox, st_inboxLen, INBOX_SLOTS, rec);
            continue;
        }
        // Every other kind came on the reliable channel: no JudgeSeq (it would drop a let-go that arrives after a later
        // position); it goes in by its number. A full inbox is a bug, not a normal loss.
        const std::uint64_t now = GetTickCount64();
        if (st_seen.Repeat(rec.seq, now)) continue;
        const int before = st_inboxLen;
        st_inboxLen = peer_restart::InsertBySeq(st_inbox, st_inboxLen, INBOX_SLOTS, rec);
        if (st_inboxLen != before) st_seen.Add(rec.seq, now);
        else {
            LogLine("grab sync: inbox full: record %u (%s) dropped", rec.seq, rec.kind < OP_TOTAL ? OP_LABEL[rec.kind] : "?");
            DesyncNote(desync::Domain::Link, "grab:inbox", "queued", "dropped", static_cast<int>(NetLinkPlayerId()), 0);
        }
    }
}

bool GrabShareShotRuns(int table, int index) {
    if (!((table == 1 && index == 34) || (table == 4 && index == 2))) return false;  // trap_event_is_exec, both of its entries
    if (!st_enabled || !st_isHost || !st_holdCamera || !CoopOn()) return false;
    const UPtr caller = ScriptCensusScriptActor();
    if (caller == 0) return false;
    for (const FilmLink& film : st_films)
        if (film.by == caller && film.shot.startMs != 0) return true;
    return false;
}

bool GrabShareOnBody(int table, int index, const std::uint64_t* args) {
    if (table != 1 || index != 254 || !st_enabled || !CoopOn()) return false;  // trap_obj_is_ride
    const UPtr actor = ActorFromArg(args[0]);
    const int player = RemotePlayerOf(actor);
    if (player == NOT_REMOTE) return false;
    PeerPose pose{};
    const bool heard = player >= 0 ? NetLinkPlayerRecent(static_cast<unsigned>(player), pose, 2000) : NetLinkPeerRecent(pose, 2000);
    if (!heard || !pose.onBody) return false;
    static std::uint64_t st_saidMs = 0;
    if (GetTickCount64() - st_saidMs > 10000) {
        st_saidMs = GetTickCount64();
        LogLine("grab sync: %s asks whether %s stands on a moving body: yes, their game says", ModelName(ScriptCensusScriptActor()), PlayerLabel(player));
    }
    return true;
}

void GrabShareAfterStopAll(int table, int index, const std::uint64_t* args) {
    if (table != 6 || index != 46 || !st_enabled || !st_isHost || !CoopOn()) return;  // trap_obj_rc_stop_all(player, why, speed, itself)
    const UPtr user = ActorFromArg(args[0]);
    const auto resume = CallableAt<void(__fastcall*)(UPtr, std::uint32_t)>(rva::RESUME_BODY);
    int others = 0;
    const auto playOn = [&](UPtr body) {
        if (body == 0 || body == user) return;
        resume(body, static_cast<std::uint32_t>(args[1]));
        ++others;
    };
    playOn(OwnSora());
    playOn(ProxyCloneActor());
    for (unsigned k = 0; k < PartyPlayersExtraCount(); ++k)
        playOn(PartyPlayerForPeer(static_cast<unsigned>(PartyPlayersExtraPeer(k))));
    LogLine("grab sync: %s stops everybody for its scene with %s: %d other players play on", ModelName(ScriptCensusScriptActor()),
        user == OwnSora() ? "our Sora" : PlayerLabel(RemotePlayerOf(user)), others);
}

bool GrabShareHolds(int table, int index, const std::uint64_t* args) {
    if (!st_enabled || !CoopOn()) return false;
    if (table == 0 && (index == 31 || index == 32)) return RouteScreenFlash(index, args);  // a friend's: noted only
    if (!st_isHost) return false;

    if (IsPlayerFormEntry(table, index)) {
        const bool sentOn = SendPlayerCallInstead(table, index, args);
        if (!sentOn && table == 1 && index == 242) SubstituteOurCapture();
        if (!sentOn && table == 1 && index == 243 && !SubstituteWeAreCaptured()) {
            LogLine("grab sync: %s's capture end on our Sora left out: it isn't captured any more",
                ModelName(ScriptCensusScriptActor()));
            return true;
        }
        return sentOn;
    }
    if (table != 1) return false;
    if (index == 36 || index == 37 || index == 148) {
        WatchArenaCall(index, args);
        return false;
    }
    if (index == 295 || index == 223) return RouteCameraReset(index, args);
    if (index == scope::BEGIN_CALL || index == scope::END_CALL || index == scope::ZOOM_CALL ||
        index == scope::CLOSEUP_CALL || index == scope::TARGET_CALL)
        return RouteScope(index, args);
    if (index == 29) RecordVictim(ActorFromArg(args[0]), ActorFromArg(args[1]));
    if (index == 112) RecordVictim(ScriptCensusScriptActor(), ActorFromArg(args[0]), true);
    return RouteGrabCall(index, args);
}

bool GrabShareActorHeld(std::uintptr_t actor) {
    if (!st_enabled || !st_isHost || actor == 0) return false;
    if (HoldForCopy(actor) == nullptr) return false;
    return IsHeld(actor);
}

void GrabShareLetGo(std::uintptr_t copy) {
    Hold* const h = st_enabled && st_isHost ? HoldForCopy(copy) : nullptr;
    if (!h) return;
    Record letGo = {};
    letGo.kind = OP_RELEASE;
    SendRecord(letGo, h->dest);
    *h = Hold{};
}

bool GrabShareScriptHolds(std::uintptr_t player) {
    if (player == 0) return false;
    __try {
        return ReadAt<U64>(player + field::HOOK) != 0 || (ReadAt<U32>(player + field::FLAGS) & field::GRAB_MOTION_BIT) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool GrabShareCopyHeld() { return GrabShareActorHeld(ProxyCloneActor()); }

bool GrabShareOurSoraHeld() {
    if (!st_enabled || st_isHost) return false;
    return st_captureFrame > st_releaseFrame && (st_frame - st_captureFrame < HOLD_FRAMES_LIMIT || RikuHoldHoldsUs());
}

namespace {

UPtr LookUpHookedActor(UPtr grabber, bool requireLive) {
    __try {
        ForgetVictimsOnNewRoom();
        for (int k = 0; k < VICTIM_SLOTS; ++k) {
            const GrabVictimSlot& v = st_victims[k];
            if (v.grabber != grabber) continue;
            const UPtr victim = VictimToActor(v);
            if (!requireLive) return victim;
            if (victim != 0 && ReadAt<U64>(victim + field::HOOK) != 0) return victim;
            return 0;
        }
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// The enemy that hooked this player most recently in this room, while the player is still hooked; 0 otherwise. The
// hook field only says that somebody holds them: an earlier hooker's entry stays (another Samurai that dueled them
// before), so the latest hooker is the holder.
UPtr LookUpHolder(UPtr player) {
    __try {
        ForgetVictimsOnNewRoom();
        if (player == 0 || ReadAt<U64>(player + field::HOOK) == 0) return 0;
        UPtr holder = 0;
        U32 latest = 0;
        for (int k = 0; k < VICTIM_SLOTS; ++k) {
            const GrabVictimSlot& v = st_victims[k];
            if (v.grabber == 0 || v.seq <= latest || VictimToActor(v) != player) continue;
            latest = v.seq;
            holder = v.grabber;
        }
        return holder;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

}  // namespace

std::uintptr_t GrabShareHookedActor(std::uintptr_t grabber, bool live) {
    if (!st_enabled || !st_isHost || grabber == 0) return 0;
    return LookUpHookedActor(grabber, live);
}

std::uintptr_t GrabShareHolderOf(std::uintptr_t player) {
    if (!st_enabled || !st_isHost) return 0;
    return LookUpHolder(player);
}

void GrabShareNoteHeld(std::uintptr_t enemy, std::uintptr_t player) {
    JustHeld* e = nullptr;
    for (JustHeld& k : st_justHeld)
        if (k.enemy == enemy) e = &k;
    if (e == nullptr) e = &st_justHeld[st_justHeldNext++ % 8];
    *e = JustHeld{enemy, player, st_frame};
}

std::uintptr_t GrabShareJustHeldBy(std::uintptr_t enemy) {
    if (!st_enabled || !st_isHost || enemy == 0) return 0;
    for (const JustHeld& k : st_justHeld) {
        if (k.enemy != enemy || st_frame - k.frame > FOLLOW_ON) continue;
        return k.player == OwnSora() || RemotePlayerOf(k.player) != NOT_REMOTE ? k.player : 0;
    }
    return 0;
}

bool GrabShareHoldsPlayer(std::uintptr_t enemy) { return GrabShareHookedActor(enemy, true) != 0; }

std::uintptr_t GrabShareCaptiveOf(std::uintptr_t enemy) {
    const UPtr hooked = GrabShareHookedActor(enemy, true);  // 0 for a friend, and while the module is off
    if (hooked != 0 && LookUpHolder(hooked) == enemy) return hooked;
    if (!st_enabled || !st_isHost || enemy == 0) return 0;
    for (const Hold& h : st_holds)
        if (h.copy != 0 && h.grabber == enemy && IsHeld(h.copy)) return h.copy;
    return 0;
}

}  // namespace kh2coop
