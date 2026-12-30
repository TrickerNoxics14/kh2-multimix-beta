// Keeps two things identical in both games of a party: cutscenes that start when Sora walks into a
// trigger box, and the way a story fight is closed.
//
// Cutscene boxes. The game stores them as spawn groups of descriptor type 3; the area settings table maps
// a group to a scene name. Whoever is the host lets the game handle the box normally and, once the scene has
// started, broadcasts a FIRE. A friend never starts a box scene by itself while a host is around: it parks
// the group and sends ASK packets. If the host answers (or if there is no host) the friend starts the scene
// with the game's original routine.
//
// Fight endings. The mission script reaches the game's four ending commands through a function table; the
// table entries are replaced by wrappers. The host's ending goes through immediately and is announced (END).
// A friend's ending is parked while ENDASK packets go out, until the host replies; it runs on its own only
// when the host has gone (fight_end_rules.hpp). A
// failed mission is only ever decided by the host's game.
//
// Talk scenes. A Talk's script calls the story signal exe+0x3AABE0(sig, arg); when the room's signal table
// has a row for it with an event id, the game starts that event in place. The host notes
// such a signal (before it runs: the row; after: the event that started) and broadcasts a SIGNAL while its scene runs.
// A friend in the same room and programs whose own table has the same row runs the signal once it is free (no load,
// menu, cutscene, Talk or mirrored Talk window); the row is one-shot, so the scene never runs twice there.
// KH2COOP_TALK_SIGNAL_SYNC: 1 on (the default), 2 the host only logs, 0 off (no hook then).
//
// Every message is the same 36 byte packet. It is sent several times in a row because nothing confirms
// delivery.

#include <windows.h>

#include <cstdint>
#include <cstring>

#include "avatar_link.hpp"
#include "desync_log.hpp"
#include "common.hpp"
#include "diag_hud.hpp"
#include "dialogue_sync.hpp"
#include "fight_end_rules.hpp"
#include "follow.hpp"
#include "link_watch.hpp"
#include "mission_sync.hpp"
#include "reliable_link.hpp"
#include "scene_guard.hpp"
#include "scene_sync.hpp"
#include "story_rules.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

using Addr = std::uintptr_t;
using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

// ===== Game memory facts (offsets from the executable base) =====

constexpr Addr kNow = static_cast<Addr>(::kh2coop::offsets::kNow);      // world, room, three program ids
constexpr Addr kInField = static_cast<Addr>(::kh2coop::offsets::kInField);      // 0 while a room is being loaded
constexpr Addr kSettings = static_cast<Addr>(::kh2coop::offsets::kSettings);         // settings rows that name a scene
constexpr int kAreaRows = 16;
constexpr Addr kAreaRowBytes = 0x60;
constexpr Addr kAreaRowScene = 0x10;           // u32 scene name in a row
constexpr Addr kGroupFlagsAt = 4;              // spawn group: flags, bit 0 set once it ran
constexpr Addr kGroupDescAt = 8;               // spawn group: pointer to its descriptor
constexpr Addr kGroupBoxAt = 0x10;             // spawn group: pointer to the first trigger box
constexpr u8 kWalkInType = 3;                  // descriptor type of a box that plays a scene
constexpr Addr kDescIdAt = 2;                  // descriptor: u16 group id
constexpr Addr kDescSettingsAt = 0x1C;         // descriptor: u32 settings id
constexpr Addr kMission = static_cast<Addr>(::kh2coop::offsets::kMission);        // pointer to the running mission object
constexpr Addr kMissionStateAt = 4;            // mission object: u32 state bits
constexpr u32 kMissionIdleBits = 0x14;         // when either bit is set the mission is not running
constexpr Addr kMissionLock = 0x2A10500;       // u32: bit 0 = the script's "lock": no player can act or be hurt
constexpr Addr kMissionNameAt = 0x40;          // mission object: 32 character name
constexpr Addr kSceneCommandTable = 0x757250;       // trap 4 commands, one 16 byte row each
constexpr Addr kCupByte = 0x7435D0;            // only read by the cup diagnostic

constexpr Addr kGroupTrigger = static_cast<Addr>(::kh2coop::offsets::kGroupTrigger);
constexpr Addr kHookCheckRva = 0x3FF000;
constexpr Addr kHookTaskRva = 0x3F4860;

const u8 kTriggerBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x40};
const u8 kCheckBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x57};
const u8 kTaskBytes[] = {0x48, 0x83, 0xEC, 0x28, 0xE8};

constexpr Addr kHookSignalRva = 0x3AABE0;      // the story signal (sig, arg)
const u8 kSignalBytes[] = {0x40, 0x55, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x28};
constexpr Addr kEventObject = static_cast<Addr>(::kh2coop::offsets::kEventObject);          // the current event object (0x3AC350 sets it; 0 = none)
constexpr Addr kScenePhase = 0xB65210;         // u32: 3 while a story cutscene plays
constexpr Addr kOpenMenu = 0x7435D0;           // u8: 0xFF = no menu
constexpr Addr kGameFlags = static_cast<Addr>(::kh2coop::offsets::kWorldModeWord);         // u32 game-mode flags; the mission task (exe+0x3F4860) runs its scripts only while bit 5 is clear
constexpr Addr kHintWindowTask = static_cast<Addr>(::kh2coop::offsets::kVarBusyC);  // pointer to the tutorial window's own task, 0 = no window
constexpr u16 kPadConfirm = 0x4000;
constexpr Addr kAreaRowOff = 0x38;             // a row's byte: nonzero = the row does nothing

// ===== Wire format and timing =====

constexpr u32 kTag = 0x5432484B;  // spells "KH2T" in memory
constexpr u16 kProto = 4;  // 4: the 36 byte packet with SIGNAL

// kMsgNoFight (host -> friends): the host's answer to an ENDASK it cannot honour: subject = the end slot,
// extra = fight_end::kReason*, the spot = the spot the friend asked from. The friend drops its hold on it.
// kMsgRan (host -> friends): the host's answer to an ASK for a box it has behind it: subject = the group.
enum Msg : u8 { kMsgAsk = 1, kMsgFire = 2, kMsgEndAsk = 3, kMsgEnd = 4, kMsgSignal = 5, kMsgNoFight = 6, kMsgRan = 7 };

constexpr int kFireHoldFrames = 6;                // how many frames a FIRE or END keeps going out at first
constexpr u64 kNoteResendEvery = 15;           // after that burst, frames between two more copies
constexpr u64 kNoteResendFor = 600;            // ... for about 10 s, so a friend that lost the burst still gets it
constexpr u64 kAskPeriod = 15;                 // frames between two ASKs for the same group
constexpr ULONGLONG kSignalBusyMs = 3000;      // a running Talk signal keeps story flags waiting this long
constexpr ULONGLONG kPermitLifeMs = 20000;     // a granted scene has this long to start (a friend may be mid-load)
constexpr ULONGLONG kSceneWaitsTellMs = 8000;  // our menu holds up a scene: the notice stays at most this long per order
constexpr ULONGLONG kEndNagMs = 250;           // spacing of ENDASK packets
constexpr ULONGLONG kElsewhereMs = 1000;       // friend: the host's pose must read "another spot" this long before a hold drops
constexpr ULONGLONG kNoFightLogMs = 2000;      // one "no fight here" log line per this long
constexpr u32 kPeerRecentWindowMs = 2000;
constexpr u16 kNoArea = 0xFFFF;

constexpr int kEndSlots = 4;
constexpr int kSlotFailed = 3;

#pragma pack(push, 1)
struct WirePacket {
    u32 tag;
    u16 proto;
    u32 buildId;
    u8 type;
    u8 worldId;
    u8 roomId;
    u8 spare;
    u16 prog[3];
    u16 subject;   // group id for ASK/FIRE, end slot for ENDASK/END, SIGNAL: bit 0 = the host's scene still plays
    u16 serial;
    u32 extra;     // settings id for ASK/FIRE, ending argument for ENDASK/END, SIGNAL: the row's event (scene)
    std::int32_t sig;  // SIGNAL: the story signal and its argument
    std::int32_t arg;
};
#pragma pack(pop)
static_assert(sizeof(WirePacket) == 36, "scene sync packet layout");
static_assert(sizeof(WirePacket) <= kReliableMaxInner, "scene sync packet rides the reliable channel");

// Where the party is: world, room and the three active program ids.
struct Spot {
    u8 world;
    u8 room;
    u16 programs[3];
};
static_assert(sizeof(Spot) == 8, "spot layout");

struct EndKind {
    const char* label;
    int cmdNo;        // row number in the command table
    Addr origRva;     // the routine that row must point to before we replace it
};

const EndKind kEndKinds[kEndSlots] = {
    {"mission complete", 3, 0x4334C0},
    {"mission end (kind 0x10)", 16, 0x4334D0},
    {"end without banner (trigger 0xF)", 22, 0x4334F0},
    {"mission failed", 11, 0x4334E0},
};

// ===== Run-time state =====

using TriggerFn = bool(__fastcall*)(Addr group, Addr box);
using CheckFn = void(__fastcall*)(Addr group, const float* pos);
using EndFn = void(__fastcall*)(u64* args);
using TaskFn = void(__fastcall*)();
using SignalFn = u64(__fastcall*)(int sig, int arg);

// A scene the other side wants us to start.
struct Permit {
    Spot spot;
    u16 group;
    ULONGLONG stamp;
    bool live;
};
// The last scene the host started, being announced.
struct FireNote {
    Spot spot;
    u16 group;
    u32 settings;
    u16 serial;
    bool live;
    Addr event;  // the running scene: the note is repeated while it plays
    u32 loads;  // RoomFollowRoomChanges() when the box ran
};
// An ending the other side asked us to run.
struct EndDirective {
    Spot spot;
    int which;
    u32 arg;
    bool live;
    int owner;  // host side: the player id of the friend whose game asked for it (desync log owner)
};
// A friend's own ending, parked until the host answers.
struct EndHold {
    Spot spot;
    int which;
    u32 arg;
    ULONGLONG stamp;
    ULONGLONG lastNag;
    bool live;
    u32 loads;  // RoomFollowRoomChanges() when it was parked
};
// The last ending the host performed, being announced.
struct EndNote {
    Spot spot;
    int which;
    u32 arg;
    u16 serial;
    bool live;
    u32 loads;  // RoomFollowRoomChanges() when the ending ran
    bool forFriend;  // a friend's game reached it first; our own script may still call it
};

// A walk-in box that ran in this run of the room (host: ours; friend: the one the host has behind it).
struct RanBox {
    Spot spot;
    u16 group;
    bool live;
    u32 loads;  // RoomFollowRoomChanges() then
    u64 frame;
};
constexpr int kRanBoxes = 8;
RanBox gRan[kRanBoxes] = {};
int gRanNext = 0;
RanBox gBehind = {};  // friend: the box the host told us to leave alone

bool gActive = false;
bool gIsHost = false;
bool gHostDecides = false;
u64 gFrame = 0;
TriggerFn gOrigTrigger = nullptr;
CheckFn gOrigCheck = nullptr;
bool gEndsShared = false;
EndFn gOrigEnd[kEndSlots] = {};
TaskFn gOrigTask = nullptr;
bool gBypassWrappers = false;

Permit gPermit = {};
FireNote gFireNote = {};
int gFireRepeatsLeft = 0;
u64 gFireNoteFrame = 0;  // host: frame the FIRE note was made (its copies go out for kNoteResendFor)
u64 gEndNoteFrame = 0;   // host: the same for the END note
u16 gSerial = 0;
u16 gParkedArea = kNoArea;
u64 gLastAskFrame = 0;
u16 gLastFireSerial = 0;
bool gSeenFire = false;
u32 gCountParked = 0;
u32 gCountRuns = 0;
u32 gCountAsks = 0;

EndDirective gDirective = {};
// Friend: the host's "no fight here" for the spot of our held ending.
struct NoFightReply {
    Spot spot;
    int which;
    u32 reason;
    bool live;
};
NoFightReply gNoFight = {};
ULONGLONG gElsewhereSince = 0;  // friend: when the host's pose first read "another spot" for the held ending (G4)
EndHold gHold = {};
Spot gClosedAt = {};
bool gClosedKnown = false;
u32 gClosedLoads = 0;  // RoomFollowRoomChanges() when gClosedAt ended
EndNote gEndNote = {};
int gEndRepeatsLeft = 0;
u16 gLastEndSerial = 0;
bool gSeenEnd = false;

// Talk scenes: the host's note of a signal that started an event, and a friend's order to start it too.
struct TalkNote {
    Spot spot;
    int sig;
    int arg;
    u32 event;
    Addr eventObj;  // the event object it started: while it is the current one, the scene plays
    u16 serial;
    bool live;
    bool ended;
};
struct TalkDirective {
    Spot spot;
    int sig;
    int arg;
    u32 event;
    u16 serial;
    ULONGLONG stamp;
    bool live;
};
SignalFn gOrigSignal = nullptr;
int gTalkMode = 0;  // KH2COOP_TALK_SIGNAL_SYNC: 1 on, 2 log only, 0 off
TalkNote gTalkNote = {};
int gTalkRepeatsLeft = 0;
TalkDirective gTalkDirective = {};
u16 gLastTalkSerial = 0;
bool gSeenTalk = false;
int gTriggerDepth = 0;   // inside our GroupTrigger: a walk-in box's signal is FIRE's, not a Talk's
bool gReplaying = false; // the friend runs the host's signal
u32 gCountTalks = 0, gCountTalkRuns = 0;
ULONGLONG gSignalRunningTick = 0;  // friend: when a Talk packet with the running bit last arrived (story_sync.cpp's busy gate)

u64 gFailLogFrame = 0;
u64 gEndAskLogFrame = 0;
u64 gAskLogFrame = 0;

// ===== Small helpers =====

template <typename T>
T Peek(Addr where) {
    return *reinterpret_cast<const volatile T*>(where);
}

Spot CurrentSpot() {
    const Addr block = GameBase() + kNow;
    Spot s;
    s.world = Peek<u8>(block);
    s.room = Peek<u8>(block + 1);
    for (int k = 0; k < 3; ++k) s.programs[k] = Peek<u16>(block + 4 + 2 * k);
    return s;
}

bool SpotsMatch(const Spot& x, const Spot& y) {
    if (x.world != y.world || x.room != y.room) return false;
    for (int k = 0; k < 3; ++k) {
        if (x.programs[k] != y.programs[k]) return false;
    }
    return true;
}

Spot SpotOf(const WirePacket& pk) {
    Spot s;
    s.world = pk.worldId;
    s.room = pk.roomId;
    for (int k = 0; k < 3; ++k) s.programs[k] = pk.prog[k];
    return s;
}

// True while some friend has been heard from recently (used on the host side).
bool FriendHeardRecently() { return NetLinkPartyAgeMs() < kPeerRecentWindowMs; }

// Friend: nobody to wait for.
bool HostAway() { return fight_end::HostAway(NetLinkPartyAgeMs(), LinkGuardHostAtTitle(), SceneGuardPeerInMission()); }

bool RoomLoading() { return Peek<u8>(GameBase() + kInField) == 0; }

bool SameRun(bool live, u32 loadsThen) { return story_rules::SameRun(live, loadsThen, RoomFollowRoomChanges()); }

Addr GroupDesc(Addr group) { return Peek<Addr>(group + kGroupDescAt); }
u16 ReadGroupIdValue(Addr group) { return Peek<u16>(GroupDesc(group) + kDescIdAt); }
u32 ReadGroupFlags(Addr group) { return Peek<u32>(GroupDesc(group) + kDescSettingsAt); }
bool GroupDone(Addr group) { return (Peek<u32>(group + kGroupFlagsAt) & 1u) != 0; }

// Looks a scene name up in the settings table. A row naming the same group beats everything; failing that
// the last row for this settings id whose group is negative (meaning "any group") is used.
u32 SceneForSettings(u32 settingsId, int groupId) {
    const Addr first = GameBase() + kSettings;
    Addr exact = 0;
    Addr wildcard = 0;
    for (int r = 0; r < kAreaRows; ++r) {
        const Addr row = first + static_cast<Addr>(r) * kAreaRowBytes;
        if (Peek<std::int32_t>(row) != static_cast<std::int32_t>(settingsId)) continue;
        const std::int32_t rowGroup = Peek<std::int32_t>(row + 4);
        if (rowGroup == groupId) {
            exact = row;
            break;
        }
        if (rowGroup < 0) wildcard = row;
    }
    const Addr chosen = exact ? exact : wildcard;
    return chosen ? Peek<u32>(chosen + kAreaRowScene) : 0;
}

bool FindWalkInScene(Addr group, u32* scene) {
    const Addr desc = GroupDesc(group);
    if (desc == 0) return false;
    if (Peek<u8>(desc) != kWalkInType) return false;
    const u32 found = SceneForSettings(ReadGroupFlags(group), ReadGroupIdValue(group));
    if (found == 0) return false;
    *scene = found;
    return true;
}

void BuildPacket(WirePacket& pk, u8 type, const Spot& spot, u16 subject, u32 extra, u16 serial) {
    std::memset(&pk, 0, sizeof pk);
    pk.tag = kTag;
    pk.proto = kProto;
    pk.buildId = NetLinkBuild();
    pk.type = type;
    pk.worldId = spot.world;
    pk.roomId = spot.room;
    pk.spare = 0;
    for (int k = 0; k < 3; ++k) pk.prog[k] = spot.programs[k];
    pk.subject = subject;
    pk.serial = serial;
    pk.extra = extra;
}

// The old send: one datagram to the party. The periodic copy a note keeps sending while its scene plays (a friend who
// enters the room late) and the heartbeats use it: they serve a late reader, not loss.
void SendPacketUnreliable(u8 type, const Spot& spot, u16 subject, u32 extra, u16 serial) {
    WirePacket pk;
    BuildPacket(pk, type, spot, subject, extra, serial);
    NetLinkSendRaw(&pk, static_cast<int>(sizeof pk));
}

// The must-arrive first send: a friend's ASK / ENDASK goes to the host, the host's FIRE / END to every friend, each as
// one reliable packet. Other types (NOFIGHT answers) stay a plain datagram.
void SendPacket(u8 type, const Spot& spot, u16 subject, u32 extra, u16 serial) {
    WirePacket pk;
    BuildPacket(pk, type, spot, subject, extra, serial);
    if (type == kMsgAsk || type == kMsgEndAsk)
        ReliableSendNoted("scene", 0, &pk, static_cast<int>(sizeof pk));
    else if (type == kMsgFire || type == kMsgEnd)
        ReliableBroadcast("scene", &pk, static_cast<int>(sizeof pk));
    else
        NetLinkSendRaw(&pk, static_cast<int>(sizeof pk));
}

// Turns the four bytes of a scene name into printable text.
void SceneText(u32 scene, char (&out)[5]) {
    for (int k = 0; k < 4; ++k) {
        const unsigned char ch = static_cast<unsigned char>((scene >> (8 * k)) & 0xFFu);
        out[k] = (ch != 0 && (ch < 0x20 || ch > 0x7E)) ? '?' : static_cast<char>(ch);
    }
    out[4] = 0;
}

bool MissionActive() {
    const Addr obj = Peek<Addr>(GameBase() + kMission);
    if (obj == 0) return false;
    return (Peek<u32>(obj + kMissionStateAt) & kMissionIdleBits) == 0;
}

// The game is not running mission code now, so we must not either.
bool GameBusy() {
    const Addr base = GameBase();
    return RoomLoading() || Peek<u8>(base + kOpenMenu) != 0xFF || Peek<Addr>(base + kEventObject) != 0 ||
        Peek<u32>(base + kScenePhase) == 3;
}

// Calls the game's original ending command for a slot without going through our wrapper.
void RunOriginalEnd(int slot, u32 arg) {
    u64 block[8] = {};
    block[0] = arg;
    gBypassWrappers = true;
    gOrigEnd[slot](block);
    gBypassWrappers = false;
}

// ===== Cutscene boxes =====

bool ProbeWalkIn(Addr group, u32* scene) {
    bool found = false;
    __try {
        found = gActive && FindWalkInScene(group, scene);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        found = false;
    }
    return found;
}

struct WalkIn {
    u16 id;
    u32 settings;
    Spot spot;
    char text[5];
    bool permitted;  // the other side already told us to start this one
};

bool HostWalkIn(Addr group, Addr box, const WalkIn& w) {
    const bool outcome = gOrigTrigger(group, box);
    if (!GroupDone(group)) return outcome;

    gPermit.live = false;
    ++gCountRuns;
    gFireNote.spot = w.spot;
    gFireNote.group = w.id;
    gFireNote.settings = w.settings;
    gFireNote.serial = ++gSerial;
    gFireNote.live = true;
    gFireNote.event = Peek<Addr>(GameBase() + kEventObject);
    gFireNote.loads = RoomFollowRoomChanges();
    gFireNoteFrame = gFrame;
    gFireRepeatsLeft = FriendHeardRecently() ? kFireHoldFrames : 0;
    gRan[gRanNext] = RanBox{w.spot, w.id, true, RoomFollowRoomChanges(), gFrame};
    gRanNext = (gRanNext + 1) % kRanBoxes;
    LogLine("scene sync: walk-in area %u (settings %u, scene '%s') runs %s; %s", w.id, w.settings, w.text,
        w.permitted ? "for the friend" : "(our Sora walked in)",
        gFireRepeatsLeft > 0 ? "telling the friend's game to run it too" : "no friend connected");
    return outcome;
}

bool FriendWalkIn(Addr group, Addr box, const WalkIn& w) {
    if (w.permitted || HostAway()) {
        if (w.permitted) gPermit.live = false;
        gParkedArea = kNoArea;
        ++gCountRuns;
        LogLine("scene sync: walk-in area %u (settings %u, scene '%s') runs %s", w.id, w.settings, w.text,
            w.permitted ? "now (the host's game runs it too)" : "(no host connected)");
        return gOrigTrigger(group, box);
    }
    if (gBehind.group == w.id && SameRun(gBehind.live, gBehind.loads) && SpotsMatch(gBehind.spot, w.spot)) return false;

    // Not allowed yet: keep the box closed and ask the host.
    if (gParkedArea != w.id) {
        gParkedArea = w.id;
        gLastAskFrame = 0;
        ++gCountParked;
        LogLine("scene sync: our Sora walked into area %u (settings %u, scene '%s') in 0x%02X/0x%02X programs "
            "%u/%u/%u: held for the host's story decision",
            w.id, w.settings, w.text, w.spot.world, w.spot.room, w.spot.programs[0], w.spot.programs[1],
            w.spot.programs[2]);
    }
    const bool askDue = gLastAskFrame == 0 || gFrame - gLastAskFrame >= kAskPeriod;
    if (!gHostDecides && askDue) {
        const bool firstAsk = gLastAskFrame == 0;  // the first ask is reliable; the periodic re-ask stays a datagram
        gLastAskFrame = gFrame;
        ++gCountAsks;
        if (firstAsk) SendPacket(kMsgAsk, w.spot, w.id, w.settings, 0);
        else SendPacketUnreliable(kMsgAsk, w.spot, w.id, w.settings, 0);
    }
    return false;
}

bool EventRuns() { return Peek<Addr>(GameBase() + kEventObject) != 0 || Peek<u32>(GameBase() + kScenePhase) == 3; }

// A friend: the host's Sora is not where this scene started any more.
bool HostMovedOn(const Spot& spot) {
    Spot host;
    return !gIsHost && NetLinkPeerSpot(host.world, host.room, host.programs, kPeerRecentWindowMs) && !SpotsMatch(host, spot);
}

bool OnGroupTriggerBody(Addr group, Addr box) {
    u32 scene = 0;
    if (!ProbeWalkIn(group, &scene)) return gOrigTrigger(group, box);

    WalkIn w;
    w.id = ReadGroupIdValue(group);
    w.settings = ReadGroupFlags(group);
    w.spot = CurrentSpot();
    SceneText(scene, w.text);
    w.permitted = gPermit.live && gPermit.group == w.id && SpotsMatch(gPermit.spot, w.spot);

    // Nothing starts behind our menu (live_menu.cpp runs the field there): the field stops with the scene half started, and
    // the others wait at its end until we close the menu. Nor does the party's scene start on top of a room change already
    // asked for or of another scene (a Talk scene can have waited behind the same menu), nor when the host has gone on: we
    // follow him then. The game tries the box again every frame.
    const bool runs = gIsHost || w.permitted || HostAway();
    const bool notNow = w.permitted && (RoomFollowRoomChangeStarting() || EventRuns() || HostMovedOn(w.spot));
    if (runs && (MenuIsOpen() || notNow)) return false;

    return gIsHost ? HostWalkIn(group, box, w) : FriendWalkIn(group, box, w);
}

bool __fastcall OnGroupTrigger(Addr group, Addr box) {
    ++gTriggerDepth;  // the box's own story signal (type 3) runs inside: FIRE covers it, the Talk hook leaves it
    const bool outcome = OnGroupTriggerBody(group, box);
    --gTriggerDepth;
    return outcome;
}

// Every frame, not only when the game checks its boxes: behind some menus it checks none.
void ExpirePermit() {
    if (!gPermit.live || GetTickCount64() - gPermit.stamp <= kPermitLifeMs) return;
    LogLine("scene sync: area %u wasn't run within %llu s; dropped", gPermit.group,
        static_cast<unsigned long long>(kPermitLifeMs / 1000));
    gSeenFire = story_rules::StillSeen(gSeenFire, true);
    gPermit.live = false;
}

// Body of the group check hook that may fault; the caller guards it.
void StartPermittedScene(Addr group) {
    if (GroupDone(group)) return;
    if (GroupDesc(group) == 0) return;
    if (ReadGroupIdValue(group) != gPermit.group) return;
    if (!SpotsMatch(gPermit.spot, CurrentSpot())) return;
    u32 scene = 0;
    if (!FindWalkInScene(group, &scene)) return;
    OnGroupTrigger(group, Peek<Addr>(group + kGroupBoxAt));
}

void __fastcall OnGroupCheck(Addr group, const float* pos) {
    gOrigCheck(group, pos);
    if (!gPermit.live) return;
    __try {
        StartPermittedScene(group);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        gPermit.live = false;
        gTriggerDepth = 0;
        LogLine("scene sync: exception while running an area for the other player; dropped");
    }
}

// ===== Talk scenes =====

// The room's signal table row for (sig, arg) as the game's exe+0x3F6070 finds it: the first row with this sig and arg,
// else the last one of this sig where either arg is negative (any).
Addr SignalRow(int sig, int arg) {
    const Addr first = GameBase() + kSettings;
    Addr any = 0;
    for (int r = 0; r < kAreaRows; ++r) {
        const Addr row = first + static_cast<Addr>(r) * kAreaRowBytes;
        if (Peek<std::int32_t>(row) != sig) continue;
        const std::int32_t rowArg = Peek<std::int32_t>(row + 4);
        if (rowArg == arg) return row;
        if (arg < 0 || rowArg < 0) any = row;
    }
    return any;
}

// The signals the game sends to the world map or a game screen (shops, synthesis...) before its table is read.
bool SignalOpensScreen(int sig) {
    switch (sig) {
        case 0x13: case 0x83: case 0x84: case 0x85: case 0x8A:
        case 0x16: case 0x46: case 0x4F: case 0x57: case 0x58: case 0x59: case 0x62: case 0x64: case 0x65: case 0x76:
        case 0x81:
            return true;
        default:
            return sig >= 0x66 && sig <= 0x75;
    }
}

void SendTalkPacket(bool running) {
    WirePacket pk;
    std::memset(&pk, 0, sizeof pk);
    pk.tag = kTag;
    pk.proto = kProto;
    pk.buildId = NetLinkBuild();
    pk.type = kMsgSignal;
    pk.worldId = gTalkNote.spot.world;
    pk.roomId = gTalkNote.spot.room;
    for (int k = 0; k < 3; ++k) pk.prog[k] = gTalkNote.spot.programs[k];
    pk.subject = running ? 1 : 0;
    pk.serial = gTalkNote.serial;
    pk.extra = gTalkNote.event;
    pk.sig = gTalkNote.sig;
    pk.arg = gTalkNote.arg;
    if (running) NetLinkSendRaw(&pk, static_cast<int>(sizeof pk));    // the per-frame "running" copies stay unreliable
    else ReliableBroadcast("scene-end", &pk, static_cast<int>(sizeof pk));         // "scene ended" must arrive: once, reliable
}

// Host: a signal whose row names an event ran; did the event start (a new current event object)?
void HostTalkRan(int sig, int arg, u32 event, Addr before, const Spot& spot) {
    const Addr now = Peek<Addr>(GameBase() + kEventObject);
    char text[5];
    SceneText(event, text);
    if (now == 0 || now == before) {
        LogLine("scene sync: signal %d (arg %d) has the room's row for scene '%s', but no scene started: left to story "
                "sync", sig, arg, text);
        return;
    }
    ++gCountTalks;
    gTalkNote.spot = spot;
    gTalkNote.sig = sig;
    gTalkNote.arg = arg;
    gTalkNote.event = event;
    gTalkNote.eventObj = now;
    gTalkNote.serial = ++gSerial;
    gTalkNote.ended = false;
    gTalkNote.live = gTalkMode == 1;
    gTalkRepeatsLeft = gTalkNote.live && FriendHeardRecently() ? kFireHoldFrames : 0;
    LogLine("scene sync: our signal %d (arg %d) started scene '%s' here in 0x%02X/0x%02X programs %u/%u/%u; %s", sig, arg,
        text, spot.world, spot.room, spot.programs[0], spot.programs[1], spot.programs[2],
        gTalkMode != 1 ? "log only (TALK_SIGNAL_SYNC=2): the friends aren't told"
        : gTalkRepeatsLeft > 0 ? "telling the friend's game" : "no friend connected");
}

story_rules::CommandWord gCommandWord;

// The story signal: a pass-through; on the host, a Talk's signal that starts an event in place is noted.
u64 __fastcall OnStorySignal(int sig, int arg) {
    if (gCommandWord.Again(sig, arg, gFrame)) {
        static unsigned logged = 0;
        if (logged++ < 5) LogLine("scene sync: our command %d was said again by a friend's copy: left out", arg);
        return 0;
    }
    if (!gIsHost || gTalkMode == 0 || gReplaying || gTriggerDepth > 0) return gOrigSignal(sig, arg);
    bool candidate = false;
    u32 event = 0;
    Addr before = 0;
    Spot spot = {};
    __try {
        if (!SignalOpensScreen(sig) && !RoomLoading() && Peek<u32>(GameBase() + kScenePhase) != 3 && !MissionActive()) {
            const Addr row = SignalRow(sig, arg);
            if (row && Peek<u8>(row + kAreaRowOff) == 0) {
                event = Peek<u32>(row + kAreaRowScene);
                candidate = event != 0 && !RoomFollowAtWeaponChoice();
                before = Peek<Addr>(GameBase() + kEventObject);
                spot = CurrentSpot();
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        candidate = false;
    }
    const u64 result = gOrigSignal(sig, arg);
    if (candidate) {
        __try {
            HostTalkRan(sig, arg, event, before, spot);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            gTalkNote.live = false;
        }
    }
    return result;
}

// Host, each frame: a burst, then a copy every kNoteResendEvery frames while our scene plays; when it ends, one
// reliable packet that says so (a friend that hasn't started it by then doesn't start it alone).
void HostTalkFrame() {
    if (!gTalkNote.live) return;
    const bool running = Peek<Addr>(GameBase() + kEventObject) == gTalkNote.eventObj;
    if (!running) {
        gTalkNote.ended = true;
        if (FriendHeardRecently()) SendTalkPacket(false);
        gTalkNote.live = false;
        return;
    }
    const bool resend = gFrame % kNoteResendEvery == 0 && FriendHeardRecently();  // as long as it plays: a long load
    if (gTalkRepeatsLeft > 0 || resend) {
        if (gTalkRepeatsLeft > 0) --gTalkRepeatsLeft;
        SendTalkPacket(true);
    }
}

// Friend, each frame: start the host's Talk scene once we are free, if our room still has its row.
void FriendTalkFrame() {
    TalkDirective& d = gTalkDirective;
    if (!d.live) return;
    char text[5];
    SceneText(d.event, text);
    if (!SpotsMatch(d.spot, CurrentSpot())) {
        gSeenTalk = story_rules::StillSeen(gSeenTalk, true);
        d.live = false;
        LogLine("scene sync: the host's Talk scene '%s': we left the room before it could start: not run here", text);
        return;
    }
    if (GetTickCount64() - d.stamp > kPermitLifeMs) {
        gSeenTalk = story_rules::StillSeen(gSeenTalk, true);
        d.live = false;
        LogLine("scene sync: the host's Talk scene '%s' couldn't start here within %llu s; dropped", text,
            static_cast<unsigned long long>(kPermitLifeMs / 1000));
        return;
    }
    const Addr exe = GameBase();
    if (RoomLoading() || Peek<u32>(exe + kScenePhase) == 3 || Peek<Addr>(exe + kEventObject) != 0 ||
        Peek<u8>(exe + kOpenMenu) != 0xFF || DialogueSyncMirrorOpen() || Peek<Addr>(exe + kHintWindowTask) != 0 ||
        RoomFollowRoomChangeStarting())
        return;  // a load or one on its way, a cutscene, a Talk, a menu, the mirrored Talk window, the tutorial window: later
    const Addr row = SignalRow(d.sig, d.arg);
    if (!row || Peek<u32>(row + kAreaRowScene) != d.event || Peek<u8>(row + kAreaRowOff) != 0) {
        d.live = false;
        LogLine("scene sync: the host's Talk scene '%s' (signal %d): our room has no row for it (it ran here already, or "
                "our story is elsewhere): not run here", text, d.sig);
        return;
    }
    d.live = false;
    gReplaying = true;
    gOrigSignal(d.sig, d.arg);
    gReplaying = false;
    ++gCountTalkRuns;
    LogLine("scene sync: the host's Talk scene '%s' (signal %d, arg %d): %s", text, d.sig, d.arg,
        Peek<Addr>(exe + kEventObject) != 0 ? "started here too" : "the signal ran here, but no scene started");
}

void FriendTalkFrameSafe() {
    __try {
        FriendTalkFrame();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        gReplaying = false;
        gTalkDirective.live = false;
        LogLine("scene sync: exception while starting the host's Talk scene; dropped");
    }
}

void HostTalkFrameSafe() {
    __try {
        HostTalkFrame();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        gTalkNote.live = false;
    }
}

// ===== Fight endings =====

// Host: says "no fight here" to a friend's ENDASK we cannot honour. The friend drops its hold on it.
// It is a broadcast: the receive path (DispatchPacket -> StoryStepOnPacket) carries no sender player id, only a
// sockaddr that nothing maps back to a member, so the host cannot address the asking friend alone (NetLinkSendRawTo
// needs the id). Other friends ignore the reply: FriendOnNoFight only acts on a hold of the same spot and slot.
void SendNoFight(const Spot& askedFrom, int slot, u32 reason) {
    static ULONGLONG logged = 0;
    SendPacket(kMsgNoFight, askedFrom, static_cast<u16>(slot), reason, 0);
    const ULONGLONG now = GetTickCount64();
    if (now - logged >= kNoFightLogMs) {
        logged = now;
        LogLine("scene sync: told the friend there is no fight to end here (%s) for its %s in 0x%02X/0x%02X programs "
            "%u/%u/%u", reason == fight_end::kReasonNoMission ? "no mission running" : "we are elsewhere",
            kEndKinds[slot].label, askedFrom.world, askedFrom.room, askedFrom.programs[0], askedFrom.programs[1],
            askedFrom.programs[2]);
    }
}

// Carries out an ending the other game asked for, if we are still in the same place.
void ApplyDirective(const Spot& here) {
    if (!gDirective.live) return;
    const EndDirective d = gDirective;
    gDirective.live = false;
    if (!SpotsMatch(d.spot, here)) {
        if (gIsHost) SendNoFight(d.spot, d.which, fight_end::kReasonElsewhere);  // a queued ask the host's room outran
        else gSeenEnd = story_rules::StillSeen(gSeenEnd, true);
        return;
    }

    RunOriginalEnd(d.which, d.arg);
    if (gIsHost) {
        gEndNote.spot = here;
        gEndNote.which = d.which;
        gEndNote.arg = d.arg;
        gEndNote.serial = ++gSerial;
        gEndNote.live = true;
        gEndNote.loads = RoomFollowRoomChanges();
        gEndNote.forFriend = true;
        gEndNoteFrame = gFrame;
        gEndRepeatsLeft = kFireHoldFrames;
        LogLine("scene sync: ended the fight for the friend: %s (argument %u); telling the friend's game",
            kEndKinds[d.which].label, d.arg);
        return;
    }
    const bool hadOwn = gHold.live;
    gHold.live = false;
    gClosedAt = here;
    gClosedKnown = true;
    gClosedLoads = RoomFollowRoomChanges();
    LogLine("scene sync: ended the fight as the host's game did: %s (argument %u)%s", kEndKinds[d.which].label,
        d.arg, hadOwn ? "; our held ending dropped" : "");
}

// Handles a friend's parked ending. Returns true when the mission task must be skipped this frame.
bool ServiceHold(const Spot& here) {
    if (gIsHost || !gHold.live) return false;

    const ULONGLONG tick = GetTickCount64();
    if (!SpotsMatch(gHold.spot, here) || !SameRun(gHold.live, gHold.loads)) {
        gHold.live = false;
        return false;
    }
    // The host answers every ask: "no fight here" or a host standing in another spot ends the hold. The
    // mission scripts go on then; nothing of the host's fight is ended here.
    fight_end::HoldInputs hi = {};
    hi.noFightReply = gNoFight.live && gNoFight.which == gHold.which && SpotsMatch(gNoFight.spot, gHold.spot);
    u8 hostWorld = 0, hostRoom = 0;
    u16 hostPrograms[3] = {};
    hi.hostSpotKnown = NetLinkPeerSpot(hostWorld, hostRoom, hostPrograms, kPeerRecentWindowMs);
    if (hi.hostSpotKnown) {
        Spot hostSpot;
        hostSpot.world = hostWorld;
        hostSpot.room = hostRoom;
        for (int k = 0; k < 3; ++k) hostSpot.programs[k] = hostPrograms[k];
        hi.hostSpotMatches = SpotsMatch(hostSpot, gHold.spot);
    }
    hi.hostAway = HostAway();
    fight_end::HoldVerdict verdict = fight_end::JudgeHold(hi);
    // The host's pose can read odd for a moment around a load: "elsewhere" counts after kElsewhereMs of it.
    if (verdict == fight_end::HoldVerdict::DropElsewhere) {
        if (!gElsewhereSince) gElsewhereSince = tick;
        if (tick - gElsewhereSince < kElsewhereMs) verdict = fight_end::HoldVerdict::Keep;
    } else {
        gElsewhereSince = 0;
    }
    if (verdict == fight_end::HoldVerdict::DropNoFight || verdict == fight_end::HoldVerdict::DropElsewhere) {
        gElsewhereSince = 0;
        const EndHold h = gHold;
        gHold.live = false;
        gNoFight.live = false;
        LogLine("scene sync: our held ending (%s, argument %u) is dropped: %s; nothing is ended here, mission scripts go on",
            kEndKinds[h.which].label, h.arg,
            verdict == fight_end::HoldVerdict::DropNoFight ? "the host's game said there is no fight to end here"
                                                          : "the host's game is in another room or program");
        return false;
    }
    // The fight is the host's: a friend's own ending runs only when the host is not in the game (fight_end_rules.hpp).
    // The host's END drops the hold in ApplyDirective, so it never reaches this line.
    if (verdict == fight_end::HoldVerdict::RunOwn) {
        const EndHold h = gHold;
        gHold.live = false;
        LogLine("scene sync: the host is not in the game: our own ending runs (%s, argument %u)", kEndKinds[h.which].label,
            h.arg);
        RunOriginalEnd(h.which, h.arg);
        gClosedAt = here;
        gClosedKnown = true;
        gClosedLoads = RoomFollowRoomChanges();
        return false;
    }
    if (tick - gHold.lastNag >= kEndNagMs) {
        const bool firstAsk = gHold.lastNag == 0;  // the first ENDASK is reliable; the nag stays a datagram
        gHold.lastNag = tick;
        if (firstAsk) SendPacket(kMsgEndAsk, gHold.spot, static_cast<u16>(gHold.which), gHold.arg, 0);
        else SendPacketUnreliable(kMsgEndAsk, gHold.spot, static_cast<u16>(gHold.which), gHold.arg, 0);
    }
    return true;
}

u32 gTaskCalls = 0;  // calls of OnMissionTask, ever (the watcher below counts them per second)

// Host: an ending the friend's game asked for (gDirective) that OnMissionTask has not applied for 500 ms. Logs once per
// second while it waits, with the mission task's call count over the last second (the Seifer instrumentation), and
// feeds the desync log (key end:<slot>). Called every frame.
void WatchWaitingEnding() {
    static ULONGLONG since = 0, lastLine = 0, rolledAt = 0;
    static u32 callsAtRoll = 0, callsLastSecond = 0;
    static bool open = false;
    static char key[16] = "";
    static int owner = 0;
    const ULONGLONG now = GetTickCount64();
    if (now - rolledAt >= 1000) {
        callsLastSecond = gTaskCalls - callsAtRoll;
        callsAtRoll = gTaskCalls;
        rolledAt = now;
    }
    const bool waiting = gIsHost && gDirective.live;
    if (!waiting) since = 0;
    else if (!since) since = now;
    const u32 waited = waiting ? static_cast<u32>(now - since) : 0;
    if (waiting && waited >= 500 && now - lastLine >= 1000) {
        lastLine = now;
        const Addr mobj = Peek<Addr>(GameBase() + kMission);
        LogLine("scene sync: a friend's ending has waited %u ms for our mission task (%u task calls in the last second)"
            " [mission object %s, state bits 0x%X, running %d, game flags 0x%X (bit 5 = the task runs no scripts), event %s, "
            "scene phase %u, menu 0x%02X]", waited, callsLastSecond, mobj ? "present" : "absent",
            mobj ? Peek<u32>(mobj + kMissionStateAt) : 0u, MissionActive() ? 1 : 0, Peek<u32>(GameBase() + kGameFlags),
            Peek<Addr>(GameBase() + kEventObject) ? "running" : "none", Peek<u32>(GameBase() + kScenePhase),
            Peek<u8>(GameBase() + kOpenMenu));
    }
    if (waiting) {
        char next[16];
        std::snprintf(next, sizeof next, "end:%d", gDirective.which);
        if (open && std::strcmp(next, key) != 0) {  // another ending while one is open: close the old key first
            u32 closeAge = 0;
            DesyncDiffers(desync::Domain::Scene, key, false, DesyncRoomInstance(), closeAge);
            open = false;
        }
        std::memcpy(key, next, sizeof key);
        owner = gDirective.owner;
    }
    const bool differs = waiting && DesyncGateOpen(true);
    if (!differs && !open) return;
    open = differs;
    u32 age = 0;
    if (DesyncDiffers(desync::Domain::Scene, key, differs, DesyncRoomInstance(), age)) {
        DesyncNote(desync::Domain::Scene, key, "pending", "ended", owner, age);
    }
}

// The game's tutorial window ("Press A successively", the Seifer duels) pauses our whole game, the mission task included,
// until our own player presses confirm. Another player's ending must not wait for that, so we press it for them, once
// every kHintPressEvery frames until the last window of the queue is gone. Both roles.
void CloseHintWindowForEnding() {
    static u64 pressedAt = 0;
    static u32 presses = 0;
    const bool up = Peek<Addr>(GameBase() + kHintWindowTask) != 0;
    if (!fight_end::HintWindowInTheWay(gDirective.live, up)) {
        if (presses != 0) LogLine("scene sync: the tutorial window is closed after %u presses: the ending goes on", presses);
        presses = 0;
        pressedAt = 0;
        return;
    }
    if (pressedAt != 0 && gFrame - pressedAt < fight_end::kHintPressEvery) return;
    if (presses++ == 0) LogLine("scene sync: another player ended the fight while our tutorial window is up: closing it");
    pressedAt = gFrame;
    PadInject(kPadConfirm, 3);
}

void __fastcall OnMissionTask() {
    ++gTaskCalls;
    bool skip = false;
    __try {
        const Spot here = CurrentSpot();
        ApplyDirective(here);
        skip = ServiceHold(here);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        gDirective.live = false;
        gHold.live = false;
        gBypassWrappers = false;
        LogLine("scene sync: exception in the mission task; ending orders dropped");
        skip = false;
    }
    if (skip) return;
    gOrigTask();
}

void HostEnding(int slot, u64* args, u32 arg, const Spot& here) {
    const bool ended = SameRun(gEndNote.live, gEndNote.loads) && SpotsMatch(gEndNote.spot, here);
    if (fight_end::OwnEndingIsSecond(ended && gEndNote.forFriend, MissionActive(), gFrame - gEndNoteFrame)) {
        LogLine("scene sync: our mission script asked for %s (argument %u) %llu frames after we ended the fight for a friend: left out",
            kEndKinds[slot].label, arg, static_cast<unsigned long long>(gFrame - gEndNoteFrame));
        return;
    }
    gOrigEnd[slot](args);
    if (ended) return;

    gEndNote.spot = here;
    gEndNote.which = slot;
    gEndNote.arg = arg;
    gEndNote.serial = ++gSerial;
    gEndNote.live = true;
    gEndNote.loads = RoomFollowRoomChanges();
    gEndNote.forFriend = false;
    gEndNoteFrame = gFrame;
    gEndRepeatsLeft = FriendHeardRecently() ? kFireHoldFrames : 0;
    LogLine("scene sync: our mission script ended the fight: %s (argument %u) in 0x%02X/0x%02X programs "
        "%u/%u/%u; %s",
        kEndKinds[slot].label, arg, here.world, here.room, here.programs[0], here.programs[1], here.programs[2],
        gEndRepeatsLeft > 0 ? "telling the friend's game to end it the same way" : "no friend connected");
}

void FriendEnding(int slot, u64* args, u32 arg, const Spot& here) {
    const char* label = kEndKinds[slot].label;

    if (SameRun(gClosedKnown, gClosedLoads) && SpotsMatch(gClosedAt, here)) {
        LogLine("scene sync: our mission script asked for %s (argument %u) after the host's ending: left out",
            label, arg);
        return;
    }
    if (slot == kSlotFailed) {
        if (!MissionShareHostOwnsHere()) {
            LogLine("scene sync: our mission script failed the mission; no host mission here: it runs");
            gOrigEnd[slot](args);
            return;
        }
        // The script locks every player just before it fails the mission, and only the mission's end takes that away again:
        // a friend whose failure didn't count stood still for the rest of the fight (Pete at Olympus: 60 s).
        *reinterpret_cast<u32*>(GameBase() + kMissionLock) &= ~1u;
        if (gFailLogFrame == 0 || gFrame - gFailLogFrame > 120) {
            gFailLogFrame = gFrame;
            LogLine("scene sync: our mission script failed the mission in 0x%02X/0x%02X programs %u/%u/%u while "
                "the host's game owns it: left out (the host's failure decides)",
                here.world, here.room, here.programs[0], here.programs[1], here.programs[2]);
        }
        return;
    }
    if (SameRun(gHold.live, gHold.loads)) return;

    gHold.spot = here;
    gHold.which = slot;
    gHold.arg = arg;
    gHold.stamp = GetTickCount64();
    gHold.lastNag = 0;
    gHold.live = true;
    gHold.loads = RoomFollowRoomChanges();
    gElsewhereSince = 0;
    LogLine("scene sync: our mission script ended the fight: %s (argument %u) in 0x%02X/0x%02X programs "
        "%u/%u/%u: held, mission scripts paused; asking the host's game to end it for both",
        label, arg, here.world, here.room, here.programs[0], here.programs[1], here.programs[2]);
}

void OnEndCommand(int slot, u64* args) {
    if (gBypassWrappers || !gEndsShared || !CoopOn() || MissionShareOwnRound()) {
        gOrigEnd[slot](args);
        return;
    }
    const u32 arg = static_cast<u32>(args[0]);
    const Spot here = CurrentSpot();
    if (gIsHost) {
        HostEnding(slot, args, arg, here);
    } else {
        FriendEnding(slot, args, arg, here);
    }
}

template <int N>
void __fastcall EndThunk(u64* args) {
    OnEndCommand(N, args);
}

void* const kThunks[kEndSlots] = {
    reinterpret_cast<void*>(&EndThunk<0>),
    reinterpret_cast<void*>(&EndThunk<1>),
    reinterpret_cast<void*>(&EndThunk<2>),
    reinterpret_cast<void*>(&EndThunk<3>),
};

bool InstallEndThunks() {
    Addr* const rows = reinterpret_cast<Addr*>(GameBase() + kSceneCommandTable);
    for (int s = 0; s < kEndSlots; ++s) {
        if (rows[kEndKinds[s].cmdNo * 2] != GameBase() + kEndKinds[s].origRva) {
            LogLine("scene sync: mission command #%d isn't the expected one (different game build?); fight endings "
                "not shared",
                kEndKinds[s].cmdNo);
            return false;
        }
    }
    for (int s = 0; s < kEndSlots; ++s) {
        Addr* const cell = rows + kEndKinds[s].cmdNo * 2;
        gOrigEnd[s] = reinterpret_cast<EndFn>(*cell);
        DWORD prevProt = 0;
        if (!VirtualProtect(cell, sizeof(Addr), PAGE_READWRITE, &prevProt)) return false;
        *cell = reinterpret_cast<Addr>(kThunks[s]);
        DWORD scratch = 0;
        VirtualProtect(cell, sizeof(Addr), prevProt, &scratch);
    }
    return true;
}

// ===== Per-frame pieces =====

// A scene of the party waits for our menu to close (OnGroupTriggerBody, FriendTalkFrame): say so while it does. Only over a
// menu the player can leave: the full menu, a shop, the save screen (not a Game Over, a result list or an item window).
void TellSceneWaits() {
    static bool said = false;
    const u8 menu = Peek<u8>(GameBase() + kOpenMenu);
    const ULONGLONG now = GetTickCount64();
    const bool waits = (menu == 10 || menu == 5 || menu == 1) &&
        ((gPermit.live && now - gPermit.stamp < kSceneWaitsTellMs) ||
         (gTalkDirective.live && now - gTalkDirective.stamp < kSceneWaitsTellMs));
    if (waits)
        InfoPanelNotice(gIsHost ? L"A friend is at the next story scene. Close your menu to start it."
                                : L"The Host started a story scene. Close your menu to see it.", 500);
    if (waits && !said) LogLine("scene sync: a scene waits for our menu 0x%02X to close: told our player", menu);
    said = waits;
}

void DropStateForNewRoom() {
    if (gIsHost && gTalkNote.live && !gTalkNote.ended) {
        // Our Talk's scene ends with a room load: say so before the note goes: a friend still busy in
        // the old room would get no 'ended' packet and could start the scene alone later.
        SendTalkPacket(false);
    }
    // A friend's orders the load takes away unused (a host never reads these).
    gSeenFire = story_rules::StillSeen(gSeenFire, gPermit.live);
    gSeenTalk = story_rules::StillSeen(gSeenTalk, gTalkDirective.live);
    gSeenEnd = story_rules::StillSeen(gSeenEnd, gDirective.live);
    gFireNote.live = false;
    for (RanBox& r : gRan) r.live = false;
    gBehind.live = false;
    gPermit.live = false;
    gFireRepeatsLeft = 0;
    gEndNote.live = false;
    gClosedKnown = false;
    gDirective.live = false;
    gHold.live = false;
    gNoFight.live = false;
    gEndRepeatsLeft = 0;
    gTalkNote.live = false;
    gTalkRepeatsLeft = 0;
    gTalkDirective.live = false;
    gTriggerDepth = 0;
}

void ForgetEverything() {
    gPermit = {};
    gFireNote = {};
    for (RanBox& r : gRan) r = {};
    gBehind = {};
    gFireRepeatsLeft = 0;
    gSerial = 0;
    gParkedArea = kNoArea;
    gLastAskFrame = 0;
    gLastFireSerial = 0;
    gSeenFire = false;
    gCountParked = 0;
    gDirective = {};
    gHold = {};
    gNoFight = {};
    gElsewhereSince = 0;
    gClosedAt = {};
    gClosedKnown = false;
    gEndNote = {};
    gEndRepeatsLeft = 0;
    gLastEndSerial = 0;
    gSeenEnd = false;
    gTalkNote = {};
    gTalkRepeatsLeft = 0;
    gTalkDirective = {};
    gSignalRunningTick = 0;
    gLastTalkSerial = 0;
    gSeenTalk = false;
    gReplaying = false;
}

// ===== Incoming packets =====

// Host side: the friend's mission ended first and it asks us to end ours.
void HostOnEndAsk(const WirePacket& pk, const Spot& there, const Spot& here) {
    if (pk.subject == kSlotFailed) return;
    fight_end::AskInputs ai;
    ai.endNoteLiveHere = SameRun(gEndNote.live, gEndNote.loads) && SpotsMatch(gEndNote.spot, there);
    ai.directiveQueued = gDirective.live;
    ai.sameSpot = SpotsMatch(there, here);
    ai.missionActive = MissionActive();
    const fight_end::Answer answer = fight_end::AnswerEndAsk(ai);
    if (ai.endNoteLiveHere) {  // the END it waits for is being announced: say it again
        if (gEndRepeatsLeft == 0) gEndRepeatsLeft = kFireHoldFrames;
        return;
    }
    if (answer == fight_end::Answer::AlreadyQueued) return;

    const char* label = kEndKinds[pk.subject].label;
    if (fight_end::IsRefusal(answer)) {
        SendNoFight(there, pk.subject, fight_end::ReasonOf(answer));  // F1: every ask gets an answer
        if (gFrame - gEndAskLogFrame > 120) {
            gEndAskLogFrame = gFrame;
            LogLine("scene sync: the friend's fight ended (%s), but we're in 0x%02X/0x%02X programs "
                "%u/%u/%u%s: not ended here",
                label, here.world, here.room, here.programs[0], here.programs[1], here.programs[2],
                SpotsMatch(there, here) ? " with no mission running" : "");
        }
        return;
    }
    MissionShareNoteFriendEnd(label);
    gDirective.spot = there;
    gDirective.which = pk.subject;
    gDirective.arg = pk.extra;
    gDirective.owner = static_cast<int>(NetLinkReceivePlayerId());
    gDirective.live = true;
    LogLine("scene sync: the friend's fight ended first (%s, argument %u): ending ours the same way", label,
        pk.extra);
}

// Friend side: the host cannot end the fight we asked about (no mission there, or it stands in another spot).
void FriendOnNoFight(const WirePacket& pk, const Spot& there) {
    if (!gHold.live || pk.subject != gHold.which || !SpotsMatch(there, gHold.spot)) return;
    gNoFight.spot = there;
    gNoFight.which = pk.subject;
    gNoFight.reason = pk.extra;
    gNoFight.live = true;
}

// Friend side: the host announces that its fight ended.
void FriendOnEnd(const WirePacket& pk, const Spot& there, const Spot& here) {
    if (gSeenEnd && pk.serial == gLastEndSerial) return;

    const char* label = kEndKinds[pk.subject].label;
    const bool apart = !SpotsMatch(there, here);
    if (apart || (SameRun(gClosedKnown, gClosedLoads) && SpotsMatch(gClosedAt, here))) {
        static u16 skippedLogged = 0;  // the host sends each note many times: one line per note
        if (skippedLogged == pk.serial) return;
        skippedLogged = pk.serial;
        LogLine("scene sync: the host's fight ended (%s) in 0x%02X/0x%02X programs %u/%u/%u; %s", label, pk.worldId,
            pk.roomId, pk.prog[0], pk.prog[1], pk.prog[2],
            apart ? "we're elsewhere: not ended here" : "ours already ended");
        return;
    }
    gDirective.spot = there;
    gDirective.which = pk.subject;
    gDirective.arg = pk.extra;
    gDirective.live = true;
    gSeenEnd = true;
    gLastEndSerial = pk.serial;
    LogLine("scene sync: the host's fight ended (%s, argument %u): ending ours the same way", label, pk.extra);
}

void HostOnAsk(const WirePacket& pk, const Spot& there, const Spot& here) {
    const RanBox* ran = nullptr;
    for (const RanBox& r : gRan)
        if (r.group == pk.subject && SameRun(r.live, r.loads) && SpotsMatch(r.spot, there)) ran = &r;
    const bool noted =
        SameRun(gFireNote.live, gFireNote.loads) && gFireNote.group == pk.subject && SpotsMatch(gFireNote.spot, there);
    const Addr base = GameBase();
    const bool plays = Peek<Addr>(base + kEventObject) != 0 || Peek<u32>(base + kScenePhase) == 3;
    switch (story_rules::JudgeWalkInAsk(ran != nullptr, noted, plays, ran ? gFrame - ran->frame : 0, kNoteResendFor)) {
    case story_rules::WalkInAsk::Again:
        if (gFireRepeatsLeft == 0) gFireRepeatsLeft = kFireHoldFrames;
        return;
    case story_rules::WalkInAsk::Behind:
        SendPacketUnreliable(kMsgRan, there, pk.subject, pk.extra, 0);  // the friend asks again if this is lost
        return;
    case story_rules::WalkInAsk::Run:
        break;
    }
    if (gHostDecides) return;
    if (gPermit.live && gPermit.group == pk.subject && SpotsMatch(gPermit.spot, there)) return;
    if (!SpotsMatch(there, here) || RoomLoading()) {
        if (gFrame - gAskLogFrame > 120) {
            gAskLogFrame = gFrame;
            LogLine("scene sync: the friend asks for area %u in 0x%02X/0x%02X programs %u/%u/%u, but we're in "
                "0x%02X/0x%02X programs %u/%u/%u%s: not run",
                pk.subject, pk.worldId, pk.roomId, pk.prog[0], pk.prog[1], pk.prog[2], here.world, here.room,
                here.programs[0], here.programs[1], here.programs[2], RoomLoading() ? " (loading)" : "");
        }
        return;
    }
    gPermit.spot = there;
    gPermit.group = pk.subject;
    gPermit.stamp = GetTickCount64();
    gPermit.live = true;
    LogLine("scene sync: the friend walked into area %u (settings %u): running it here", pk.subject, pk.extra);
}

void FriendOnFire(const WirePacket& pk, const Spot& there, const Spot& here) {
    if (gSeenFire && pk.serial == gLastFireSerial) return;
    if (!SpotsMatch(there, here)) {
        static u16 apartLogged = 0;  // the host sends each note many times: one line per note
        if (apartLogged == pk.serial) return;
        apartLogged = pk.serial;
        LogLine("scene sync: the host's game ran area %u in 0x%02X/0x%02X programs %u/%u/%u; we're in "
            "0x%02X/0x%02X programs %u/%u/%u: not run here",
            pk.subject, pk.worldId, pk.roomId, pk.prog[0], pk.prog[1], pk.prog[2], here.world, here.room,
            here.programs[0], here.programs[1], here.programs[2]);
        return;
    }
    gPermit.spot = there;
    gPermit.group = pk.subject;
    gPermit.stamp = GetTickCount64();
    gPermit.live = true;
    gSeenFire = true;
    gLastFireSerial = pk.serial;
    LogLine("scene sync: the host's game ran area %u (settings %u): running it here too", pk.subject, pk.extra);
}

// The host has this box behind it: our Sora walks through, and we stop asking.
void FriendOnRan(const WirePacket& pk, const Spot& there, const Spot& here) {
    if (!SpotsMatch(there, here)) return;
    if (gBehind.group == pk.subject && SameRun(gBehind.live, gBehind.loads) && SpotsMatch(gBehind.spot, here)) return;
    gBehind = RanBox{here, pk.subject, true, RoomFollowRoomChanges(), gFrame};
    if (gParkedArea == pk.subject) gParkedArea = kNoArea;
    LogLine("scene sync: the host already ran area %u here: the box lets go", pk.subject);
}

// Friend side: the host's Talk started a scene (SIGNAL), or its scene ended.
void FriendOnSignal(const WirePacket& pk, const Spot& there, const Spot& here) {
    const bool running = (pk.subject & 1u) != 0;
    if (running) gSignalRunningTick = GetTickCount64();
    char text[5];
    SceneText(pk.extra, text);
    if (gSeenTalk && pk.serial == gLastTalkSerial) {
        if (!running && gTalkDirective.live && gTalkDirective.serial == pk.serial) {
            gTalkDirective.live = false;
            LogLine("scene sync: the host's Talk scene '%s' ended before ours could start: not run here", text);
        }
        return;
    }
    if (!running) return;  // the host's scene is over: one we never took isn't started now
    if (!SpotsMatch(there, here)) {
        // Not taken: a later copy (one every 15 frames while the host's scene plays) may find us in the room after a
        // load, so the serial is not marked seen here.
        static u16 apartLogged = 0;
        if (apartLogged == pk.serial) return;
        apartLogged = pk.serial;
        LogLine("scene sync: the host's Talk started scene '%s' in 0x%02X/0x%02X programs %u/%u/%u; we're in "
                "0x%02X/0x%02X programs %u/%u/%u: not run here (yet)",
            text, pk.worldId, pk.roomId, pk.prog[0], pk.prog[1], pk.prog[2], here.world, here.room, here.programs[0],
            here.programs[1], here.programs[2]);
        return;
    }
    gSeenTalk = true;
    gLastTalkSerial = pk.serial;
    gTalkDirective.spot = there;
    gTalkDirective.sig = pk.sig;
    gTalkDirective.arg = pk.arg;
    gTalkDirective.event = pk.extra;
    gTalkDirective.serial = pk.serial;
    gTalkDirective.stamp = GetTickCount64();
    gTalkDirective.live = true;
    LogLine("scene sync: the host's Talk started scene '%s' (signal %d, arg %d): starting it here once we're free", text,
        pk.sig, pk.arg);
}

}  // namespace

// ===== Public entry points =====

void StoryStepInit(bool host) {
    if (SettingInt("KH2COOP_SCENE_SYNC", 1) != 1) {
        LogLine("scene sync: off (SCENE_SYNC=0)");
        return;
    }
    gHostDecides = SettingInt("KH2COOP_HOST_ONLY_SCENES", 0) == 1;
    if (gHostDecides) LogLine("scene sync: only the host can initiate walk-in story scenes");

    const bool boxHooks =
        InstallHook(kGroupTrigger, kTriggerBytes, sizeof kTriggerBytes, reinterpret_cast<void*>(&OnGroupTrigger),
                     reinterpret_cast<void**>(&gOrigTrigger), "GroupTrigger (scene sync)") &&
        InstallHook(kHookCheckRva, kCheckBytes, sizeof kCheckBytes, reinterpret_cast<void*>(&OnGroupCheck),
                     reinterpret_cast<void**>(&gOrigCheck), "GroupCheck (scene sync)");
    gActive = boxHooks;

    const char* summary = "OFF (hooks failed)";
    if (gActive) {
        summary = host ? "on (host): walk-in story scenes start in both games, whoever walks in"
                       : "on (friend): our walk-in story scenes wait for the host's game";
    }
    LogLine("scene sync: %s", summary);
    if (!gActive) return;

    gTalkMode = SettingInt("KH2COOP_TALK_SIGNAL_SYNC", 1);  // on by default
    if (gTalkMode != 0 &&
        !InstallHook(kHookSignalRva, kSignalBytes, sizeof kSignalBytes, reinterpret_cast<void*>(&OnStorySignal),
                     reinterpret_cast<void**>(&gOrigSignal), "StorySignal (scene sync)"))
        gTalkMode = 0;
    LogLine("scene sync: Talk-started scenes %s", gTalkMode == 1 ? "shared (the host's Talk starts them in a friend's game "
        "in the same room)" : gTalkMode == 2 ? "logged only (TALK_SIGNAL_SYNC=2: the host notes them, sends nothing)"
        : "not shared");

    gEndsShared = InstallHook(kHookTaskRva, kTaskBytes, sizeof kTaskBytes, reinterpret_cast<void*>(&OnMissionTask),
                               reinterpret_cast<void**>(&gOrigTask), "MissionTask (scene sync)") &&
                  InstallEndThunks();
    LogLine("scene sync: story fight endings %s",
        gEndsShared ? "shared (whoever's mission ends first ends it in both games)" : "NOT shared");
    StoryStepSetRole(host);
}

// A scene is starting or playing here, or the host just announced one: story flags must not be added now (story_sync.cpp
// keeps its long wait), and the follow reload waits for it (SceneSyncTalkPending).
bool SceneSyncSceneBusy() {
    const bool ev = Peek<Addr>(GameBase() + kEventObject) != 0;  // a running event object counts even when scene sync is off
    if (!gActive) return ev;
    if (gTalkDirective.live || gPermit.live || gDirective.live) return true;
    if (gSignalRunningTick != 0 && GetTickCount64() - gSignalRunningTick < kSignalBusyMs) return true;
    return ev;
}

// A Talk scene the host started is waiting to start here (follow.cpp holds its program reload for it, at most 5 s: the
// friend's own spot must still be the host's old one for the scene to run).
bool SceneSyncTalkPending() { return gActive && gTalkDirective.live; }

// Serial of the Talk directive (0 when none): follow.cpp restarts its hold timer when it changes.
std::uint32_t SceneSyncTalkSerial() { return gActive && gTalkDirective.live ? static_cast<std::uint32_t>(gTalkDirective.serial) : 0; }

// A new host numbers its notes from 1 again: one could carry the number of the last one we took.
void StoryStepOnHostRestart() {
    gSeenFire = gSeenTalk = gSeenEnd = false;
    gTalkDirective.live = false;
}

void StoryStepSetRole(bool host) {
    if (!gActive) return;
    gIsHost = host;
    // Anything parked, granted, announced or ordered belonged to the previous party.
    ForgetEverything();
}

void StoryStepFrame() {
    if (!gActive) return;
    ++gFrame;

    if (RoomLoading()) DropStateForNewRoom();
    const bool hintUp = Peek<Addr>(GameBase() + kHintWindowTask) != 0;
    gPermit.stamp = story_rules::PermitStamp(gPermit.stamp, GetTickCount64(), hintUp);
    gTalkDirective.stamp = story_rules::PermitStamp(gTalkDirective.stamp, GetTickCount64(), hintUp);
    ExpirePermit();
    WatchWaitingEnding();
    CloseHintWindowForEnding();

    if (gIsHost) {
        // A burst first, then a copy every kNoteResendEvery frames for kNoteResendFor (the friend drops repeats of a
        // serial it has seen; a note is dropped on a room load).
        const auto resendDue = [](u64 madeAt) {
            return gFrame - madeAt <= kNoteResendFor && gFrame % kNoteResendEvery == 0 && FriendHeardRecently();
        };
        // The burst is ONE reliable broadcast (the counters are set to 0 after it); the periodic copy while the scene
        // plays stays a datagram (it serves a friend who enters the room late, not loss).
        // A walk-in scene is told as long as it plays, as a Talk scene is: a friend can be in a menu for longer than that.
        const bool plays = gFireNote.event != 0 && Peek<Addr>(GameBase() + kEventObject) == gFireNote.event;
        if (gFireNote.live && (gFireRepeatsLeft > 0 || resendDue(plays ? gFrame : gFireNoteFrame))) {
            const bool burst = gFireRepeatsLeft > 0;
            gFireRepeatsLeft = 0;
            if (burst) SendPacket(kMsgFire, gFireNote.spot, gFireNote.group, gFireNote.settings, gFireNote.serial);
            else SendPacketUnreliable(kMsgFire, gFireNote.spot, gFireNote.group, gFireNote.settings, gFireNote.serial);
        }
        if (gEndNote.live && (gEndRepeatsLeft > 0 || resendDue(gEndNoteFrame))) {
            const bool burst = gEndRepeatsLeft > 0;
            gEndRepeatsLeft = 0;
            if (burst) SendPacket(kMsgEnd, gEndNote.spot, static_cast<u16>(gEndNote.which), gEndNote.arg, gEndNote.serial);
            else SendPacketUnreliable(kMsgEnd, gEndNote.spot, static_cast<u16>(gEndNote.which), gEndNote.arg, gEndNote.serial);
        }
    } else if (gParkedArea != kNoArea && gFrame - gLastAskFrame > 2 * kAskPeriod) {
        LogLine("scene sync: we left area %u before the host's game answered", gParkedArea);
        gParkedArea = kNoArea;
    }
    if (gTalkMode != 0) {
        if (gIsHost) HostTalkFrameSafe();
        else FriendTalkFrameSafe();
    }
    TellSceneWaits();

    if (gFrame % 3600 == 0 && (gCountRuns || gCountParked)) {
        LogLine("scene sync: areas run %u, held %u, asks sent %u; Talk scenes noted %u, run for the host %u", gCountRuns,
            gCountParked, gCountAsks, gCountTalks, gCountTalkRuns);
    }
}

void StoryStepOnPacket(const char* buf, int n) {
    if (!gActive) return;
    if (n != static_cast<int>(sizeof(WirePacket))) return;
    WirePacket pk;
    std::memcpy(&pk, buf, sizeof pk);
    if (pk.proto != kProto) return;
    if (pk.buildId != NetLinkBuild()) return;

    const Spot there = SpotOf(pk);
    const Spot here = CurrentSpot();

    const bool order = pk.type == kMsgFire || pk.type == kMsgSignal || pk.type == kMsgEnd;
    const bool cancel = pk.type == kMsgSignal && (pk.subject & 1u) == 0;
    if (!gIsHost && order && story_rules::HostOrderWaits(RoomLoading(), cancel)) return;

    if (pk.type == kMsgEndAsk || pk.type == kMsgEnd) {
        if (!gEndsShared || pk.subject >= kEndSlots) return;
        if (gIsHost && pk.type == kMsgEndAsk) {
            HostOnEndAsk(pk, there, here);
        } else if (!gIsHost && pk.type == kMsgEnd) {
            FriendOnEnd(pk, there, here);
        }
        return;
    }

    if (pk.type == kMsgNoFight) {
        if (!gIsHost && gEndsShared && pk.subject < kEndSlots) FriendOnNoFight(pk, there);
        return;
    }

    if (gIsHost && pk.type == kMsgAsk) {
        HostOnAsk(pk, there, here);
    } else if (!gIsHost && pk.type == kMsgFire) {
        FriendOnFire(pk, there, here);
    } else if (!gIsHost && pk.type == kMsgRan) {
        FriendOnRan(pk, there, here);
    } else if (!gIsHost && pk.type == kMsgSignal && gTalkMode != 0) {
        FriendOnSignal(pk, there, here);
    }
}

void StoryStepDebugCupComplete() {
    if (!gIsHost || !gEndsShared || !CoopOn()) return;
    if (SettingInt("KH2COOP_CUP_TEST", 0) != 1 || SettingInt("KH2COOP_SAVE_GUARD", 0) != 1) return;
    const Addr obj = Peek<Addr>(GameBase() + kMission);
    if (!obj) return;
    const Spot here = CurrentSpot();
    if (here.world != 6) return;
    char title[33] = {};
    std::memcpy(title, reinterpret_cast<const void*>(obj + kMissionNameAt), 32);
    if (!std::strstr(title, "HE_COL_") || Peek<u8>(GameBase() + kCupByte) != 0xFF) return;
    gDirective.spot = here;
    gDirective.which = 0;
    gDirective.arg = 10;
    gDirective.live = true;
    LogLine("cup exit diagnostic: queue native mission-complete(10) for %s; no game save", title);
}

}  // namespace kh2coop
