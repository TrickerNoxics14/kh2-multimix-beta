// Mission mirroring for story fights and minigame missions.
//
// The host's game is the authority: every frame it describes the running mission (clock, three counters, three
// gauges) in one small datagram. The friend's game pushes those numbers into its own mission object through the
// engine's setter routines and swallows its own scripts' attempts to change them. Team minigames are the exception:
// there the friend reports what it added (orbs, hits, damage) to the host, who applies it, so the single shared
// goal reflects every player. Score-attack minigames (BEST_MISSIONS: Mushroom XIII, the skateboards, the 100 Acre
// Wood; each player keeps an own score and the best one counts) are the other exception: each player's
// counters run in their own game, each friend reports its own values, and the host's counters hold the party's best,
// so its result (and the shared ending, scene_sync.cpp) is the best run's. A label shows the other number. Only
// counters that count up are each player's own (the score, the saved record; every score game's
// counter 0 climbs); a count-down counter and every gauge (Spooky Cave's courage) stay the host's, as in team
// missions, but a friend's gauge changes are not added to the host's (five players would drain one Pooh 5x as fast).
//
// Nothing is hooked here. Memory is read and written directly. Callers: world_sync.cpp (per-frame tick),
// avatar_link.cpp (incoming datagrams), world_census.cpp (script call thunks), scene_sync.cpp (ownership query).

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "desync_log.hpp"
#include "mission_rules.hpp"
#include "mission_sync.hpp"
#include "peer_restart_rules.hpp"
#include "world_census.hpp"
#include "world_sync.hpp"
#include "name_tags.hpp"
#include "sender_rules.hpp"
#include "offsets.hpp"

namespace kh2coop {

namespace {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using i32 = std::int32_t;
using u64 = std::uint64_t;
using uptr = std::uintptr_t;

// Engine addresses, as offsets from the module base.
namespace rva {
constexpr uptr kNow = static_cast<uptr>(::kh2coop::offsets::kNow);       // u8 world, u8 room, then three u16 program ids starting at +4
constexpr uptr kInField = static_cast<uptr>(::kh2coop::offsets::kInField);   // u8, reads zero while a room is still loading
constexpr uptr kMission = static_cast<uptr>(::kh2coop::offsets::kMission); // pointer to the live mission object (null when idle)
constexpr uptr clock = 0xABB850;       // mission clock block
constexpr uptr setCounter = 0x3FA230;
constexpr uptr setGauge = 0x3FA310;
constexpr uptr scriptSignal = 0x3AABE0;
}  // namespace rva

// Layout of the mission object.
namespace mobj {
constexpr uptr flags = 0x4;
constexpr uptr fileName = 0x40;
constexpr uptr counterBase = 0x160;
constexpr uptr counterSize = 0x50;
constexpr uptr gaugeBase = 0x250;
constexpr uptr gaugeSize = 0x48;
constexpr uptr modelRow = 0x918;       // on a script actor: pointer to its model table row
constexpr u32 flagSettersLocked = 4;
constexpr u32 flagFinished = 4 | 0x10;
}  // namespace mobj

// Layout of one counter or gauge record inside the mission object.
namespace rec {
constexpr uptr status = 0x18;
constexpr uptr cap = 0x24;
constexpr uptr raw = 0x38;
}  // namespace rec

// Layout of the mission clock block.
namespace clk {
constexpr uptr frames = 0x0;  // stands still while a pause bit is set
constexpr uptr pauseBits = 0x4;
constexpr uptr startStamp = 0x8;
constexpr uptr length = 0xC;
constexpr uptr now = 0x10;
constexpr uptr state = 0x14;
constexpr uptr mode = 0x18;
constexpr u32 pauseForMission = 2;
}  // namespace clk

// Wire format and tuning values.
namespace wire {
constexpr u32 tag = 0x4E32484B;
constexpr u16 proto = 1;
}  // namespace wire

namespace tune {
constexpr int clockToleranceFrames = 15;
constexpr int clockMismatchLimit = 60;
constexpr u64 statsEveryMs = 10000;
constexpr int hostChangeLogCap = 300;
constexpr float gaugeLogThreshold = 0.05f;
constexpr int teamLogCap = 40;
constexpr int heldLogCap = 30;
constexpr int changeLogCap = 40;
constexpr int moveLogCap = 20;
constexpr int faultLogCap = 5;
constexpr u32 seqReorderWindow = 600;
constexpr u32 contribIdWindow = 100000;
constexpr int contribRepeats = 3;           // each contribution is sent this many times (datagrams may drop)
constexpr int idleStateEvery = 30;          // frames between state datagrams while no mission runs
constexpr unsigned teamPartMaxLen = 63;
}  // namespace tune

// Script argument tags (high half of a 64-bit script value).
constexpr u32 kScriptIntTag = 0x544E4940;
constexpr u32 kScriptFloatTag = 0x544C4640;

constexpr const char* kBuiltinBestList = "KINOKO,_SKATE_,PO0";
// TT06_/TT07_: the Twilight Town jobs, in the story (WORK) and played again later.
constexpr const char* kBuiltinTeamList =
    "TT06_WORK_,TT06_BAGGAGE_,TT06_LETTER_,TT06_PERFORM_,TT07_WORK_,TT07_CLEAN_,TT07_POSTER_,TT07_WORM_,"
    "LM0,PO0,AL13_TRAP,_SKATE_,KINOKO,EH22_MS,TT04_MS00,TT04_MS01,TT04_MS02";

#pragma pack(push, 1)
struct SlotImage {
    u32 status;
    u32 bits;   // int for counters, IEEE float bits for gauges
    i32 cap;
};

// Host to friend, once per frame.
struct StateDatagram {
    u32 tag;
    u16 proto;
    u32 buildId;
    u32 seq;
    u8 worldId;
    u8 roomId;
    u16 progIds[3];
    u8 hasMission;
    u8 clockMode;
    u32 missionFlags;
    u32 nameHash;
    u32 clockPause;
    i32 clockLength;
    i32 clockNow;
    i32 clockState;
    SlotImage counters[3];
    SlotImage gauges[3];
};

// Friend to host, team minigames only.
struct ContribDatagram {
    u32 tag;
    u16 proto;
    u32 buildId;
    u32 senderId;
    u32 serial;
    u8 worldId;
    u8 roomId;
    u16 progIds[3];
    u32 nameHash;
    u8 isGauge;
    u8 slotNo;
    i32 countDelta;
    float gaugeDelta;
};
#pragma pack(pop)

static_assert(sizeof(SlotImage) == 12, "slot image must be 12 bytes");
static_assert(sizeof(StateDatagram) == 120, "state datagram must stay 120 bytes");
static_assert(sizeof(ContribDatagram) == 40, "contribution datagram must stay 40 bytes");
static_assert(sizeof(ContribDatagram) != sizeof(StateDatagram), "receivers tell the two datagrams apart by length");

struct Spot {
    u8 world;
    u8 room;
    u16 progs[3];
};

struct Remembered {
    u32 bits;  // ours as the last copy left it
    bool known;
    u32 applied;  // the host's number that copy was for
};

struct SenderSlot {
    u32 sender;
    u32 serial;
};

// ---- runtime state ----
bool syncEnabled = false;
bool isHost = false;
u64 frameNo = 0;

uptr loggedMissionPtr = 0;
u32 loggedNameHash = 0;
u64 lastStatsAt = 0;

struct HostSide {
    u32 seq = 0;
    StateDatagram lastSent = {};
    bool haveLast = false;
    int changeLines = 0;
    SenderSlot senders[8] = {};
};
HostSide hostSide;

struct FriendSide {
    StateDatagram pkt = {};
    bool havePkt = false;
    u64 pktAt = 0;
    u32 lastSeq = 0;
    bool owning = false;
    uptr ownedPtr = 0;
    u32 ownedHash = 0;
    Remembered seen[2][3] = {};
    u32 warnedBits = 0;
    bool clockWarned = false;
    int clockMismatchRun = 0;
    u32 applied = 0;
    u32 localEdits = 0;
    u32 held = 0;
    u32 clockMoves = 0;
    u32 clockPauseCopies = 0;
    int heldLogs = 0;
    int editLogs = 0;
    int moveLogs = 0;
};
FriendSide friendSide;

struct TeamSide {
    u32 serial = 0;
    u32 sent = 0;
    u32 added = 0;
    u32 dropped = 0;
    u32 boundHeld = 0;
    int logs = 0;
};
TeamSide teamSide;

bool teamEnabled = true;
char teamList[256] = {};
char bestList[256] = {};
bool bestEnabled = true;

// Score-attack ("best") missions: every player's own counters, the party's best counts (header comment).
constexpr u8 kOwnCount = 2;        // ContribDatagram.isGauge: an absolute own counter value (countDelta)
constexpr u64 kOwnFreshMs = 5000;  // a friend's own value older than this no longer counts
constexpr int kBestLogCap = 60;
constexpr int kLabelSlot = 8;      // name_tags screen text slot (4-63 free)
struct BestSide {
    u32 hash = 0;                  // the mission these values belong to
    bool v0Known[3] = {};
    i32 v0[3] = {};                // each counter's value when the mission was first seen
    int dir[3] = {};               // +1 higher is better, -1 lower is better, 0 not known yet
    i32 hostOwn[3] = {};           // host: our own run's value of each counter
    i32 lastWritten[3] = {};       // host: the counter as we last saw or set it (a change since is the game's own)
    int leader[3] = {};            // host: -1 our own run leads, else the friend slot that leads (logged on change)
    u32 absSet = 0;                // host: bit k = our own script set counter k outright this frame
    struct Friend { u32 sender; i32 own[3]; bool has[3]; u64 at; } friends[8] = {};
    i32 ownSet[3] = {};            // friend: the value our own script last set outright (set_count), held
    bool ownSetKnown[3] = {};
    i32 sentOwn[3] = {};           // friend: our own values as last sent
    bool sentKnown[3] = {};
    u64 sentAt = 0;
    int logs = 0;
    bool label = false;
};
BestSide bestSide;
u32 selfId = 0;

// Test hook: a script signal to fire on the next frame.
volatile int pendingSignal = -1;
volatile int pendingSignalArg = 0;

// ---- raw memory ----
template <typename T>
T Peek(uptr addr) {
    return *reinterpret_cast<volatile const T*>(addr);
}

template <typename T>
void Poke(uptr addr, T v) {
    *reinterpret_cast<volatile T*>(addr) = v;
}

// The running script belongs to an actor (a mission's own script belongs to none).
bool ActorScriptRuns() {
    const uptr thread = Peek<uptr>(GameBase() + ::kh2coop::offsets::kScriptThread);
    return thread && Peek<uptr>(thread + 0x60) != 0;
}

uptr LiveMission() { return Peek<uptr>(GameBase() + rva::kMission); }

Spot CurrentSpot() {
    const uptr base = GameBase() + rva::kNow;
    Spot s;
    s.world = Peek<u8>(base);
    s.room = Peek<u8>(base + 1);
    for (int k = 0; k < 3; ++k) s.progs[k] = Peek<u16>(base + 4 + 2 * k);
    return s;
}

bool SpotMatches(const Spot& s, u8 world, u8 room, const u16* progs) {
    if (s.world != world || s.room != room) return false;
    return std::memcmp(s.progs, progs, sizeof(s.progs)) == 0;
}

bool ReadFileName(uptr mission, char* dst) {
    __try {
        std::memcpy(dst, reinterpret_cast<const void*>(mission + mobj::fileName), 32);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Printable copy of the mission's file name (empty if unreadable). dst must hold 33 bytes.
void FileNameText(uptr mission, char dst[33]) {
    char tmp[33];
    std::memset(tmp, 0, sizeof(tmp));
    if (!ReadFileName(mission, tmp)) tmp[0] = 0;
    tmp[32] = 0;
    int len = 0;
    while (len < 32 && tmp[len] != 0) {
        const unsigned ch = static_cast<unsigned char>(tmp[len]);
        dst[len] = (ch >= 0x20 && ch <= 0x7E) ? static_cast<char>(ch) : '?';
        ++len;
    }
    dst[len] = 0;
}

// 32-bit FNV-1a of the file name after its last '/', so localized folders hash alike.
u32 FileNameHash(uptr mission) {
    char text[33];
    FileNameText(mission, text);
    const char* slash = std::strrchr(text, '/');
    const char* leaf = slash ? slash + 1 : text;
    u32 acc = 2166136261u;
    for (; *leaf; ++leaf) {
        acc = (acc ^ static_cast<u8>(*leaf)) * 16777619u;
    }
    return acc;
}

uptr CounterAt(uptr mission, int k) { return mission + mobj::counterBase + static_cast<uptr>(k) * mobj::counterSize; }
uptr GaugeAt(uptr mission, int k) { return mission + mobj::gaugeBase + static_cast<uptr>(k) * mobj::gaugeSize; }

SlotImage SnapshotSlot(uptr rec_) {
    SlotImage img;
    img.status = Peek<u32>(rec_ + rec::status);
    img.bits = Peek<u32>(rec_ + rec::raw);
    img.cap = Peek<i32>(rec_ + rec::cap);
    return img;
}

// A record is live when bit 0 is set and bit 4 is clear.
bool IsLive(u32 status) { return (status & 0x11) == 0x01; }

float AsFloat(u32 bits) {
    float out;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

const char* FormatValue(bool isGauge, u32 bits, char* buf, int cap) {
    if (isGauge) {
        std::snprintf(buf, cap, "%.3f", static_cast<double>(AsFloat(bits)));
    } else {
        std::snprintf(buf, cap, "%d", static_cast<i32>(bits));
    }
    return static_cast<const char*>(buf);
}

void EngineSetCounter(uptr rec_, i32 v) {
    using Fn = void(__fastcall*)(uptr, i32);
    reinterpret_cast<Fn>(GameBase() + rva::setCounter)(rec_, v);
}

void EngineSetGauge(uptr rec_, float v) {
    using Fn = void(__fastcall*)(uptr, float);
    reinterpret_cast<Fn>(GameBase() + rva::setGauge)(rec_, v);
}

// ---- classifying the running mission ----

// True when the mission's file name contains one of the comma-separated tokens of the team list.
bool IsTeamMission(uptr mission) {
    if (!teamEnabled || !mission || teamList[0] == 0) return false;
    char fileName[33];
    FileNameText(mission, fileName);
    for (const char* cursor = teamList; *cursor;) {
        const size_t tokenLen = std::strcspn(cursor, ",");
        if (tokenLen != 0) {
            char token[64];
            const size_t use = tokenLen > tune::teamPartMaxLen ? tune::teamPartMaxLen : tokenLen;
            std::memcpy(token, cursor, use);
            token[use] = 0;
            if (std::strstr(fileName, token) != nullptr) return true;
        }
        cursor += tokenLen;
        if (*cursor == 0) break;
        ++cursor;
    }
    return false;
}

bool NameInList(uptr mission, const char* list) {
    if (!mission || !list || list[0] == 0) return false;
    char fileName[33];
    FileNameText(mission, fileName);
    for (const char* cursor = list; *cursor;) {
        const size_t tokenLen = std::strcspn(cursor, ",");
        if (tokenLen != 0) {
            char token[64];
            const size_t use = tokenLen > tune::teamPartMaxLen ? tune::teamPartMaxLen : tokenLen;
            std::memcpy(token, cursor, use);
            token[use] = 0;
            if (std::strstr(fileName, token) != nullptr) return true;
        }
        cursor += tokenLen;
        if (*cursor == 0) break;
        ++cursor;
    }
    return false;
}

// A score-attack minigame: every player's own score, the party's best counts.
bool IsBestMission(uptr mission) { return bestEnabled && NameInList(mission, bestList); }

bool FileNameHas(uptr mission, const char* needle) {
    char fileName[33];
    FileNameText(mission, fileName);
    return std::strstr(fileName, needle) != nullptr;
}

// A mission in which each player's game counts by itself what its player picks up or fires (mission_rules::kOwnCounts): a friend's
// part is sent to the host (HandleOurOwnEdit) and the host adds it. Before that a friend's pots, morale orbs and toys counted
// for nobody: the host's number replaced them.
bool HasOwnCounts(uptr mission) {
    if (!syncEnabled || !mission) return false;
    char fileName[33];
    FileNameText(mission, fileName);
    return mission_rules::HasOwnCounts(fileName);
}

// The TWTNW ship fight: gauge assignments there are reported as team deltas. Ignores the team switch.
bool IsShipFight(uptr mission) { return FileNameHas(mission, "EH22_MS"); }

// ---- who runs the mission on this machine ----
// lagToo: also while the host is silent but not gone (mission_rules::HostKeepsRun).
bool HostRunsMissionHere(bool lagToo = false) {
    if (!syncEnabled || isHost || !friendSide.havePkt) return false;
    const u32 age = static_cast<u32>(GetTickCount64() - friendSide.pktAt);
    if (lagToo ? !mission_rules::HostKeepsRun(age) : !mission_rules::CopiesHost(age)) return false;
    const StateDatagram& pk = friendSide.pkt;
    if (!pk.hasMission || (pk.missionFlags & 0x14) != 0) return false;
    if (!Peek<u8>(GameBase() + rva::kInField)) return false;
    const Spot spot = CurrentSpot();
    if (!SpotMatches(spot, pk.worldId, pk.roomId, pk.progIds)) return false;
    const uptr mission = LiveMission();
    if (!mission) return false;
    return FileNameHash(mission) == pk.nameHash && !MissionShareOwnRound();
}

// ---- diagnostics ----
char LiveGlyph(uptr rec_) { return IsLive(Peek<u32>(rec_ + rec::status)) ? 'x' : '-'; }

void NoteMissionChange(uptr mission) {
    const u32 hash = mission ? FileNameHash(mission) : 0;
    if (mission == loggedMissionPtr && hash == loggedNameHash) return;
    loggedMissionPtr = mission;
    loggedNameHash = hash;
    if (!mission) return;
    char name[33];
    FileNameText(mission, name);
    char usage[48];
    const char c0 = LiveGlyph(CounterAt(mission, 0));
    const char c1 = LiveGlyph(CounterAt(mission, 1));
    const char c2 = LiveGlyph(CounterAt(mission, 2));
    const char g0 = LiveGlyph(GaugeAt(mission, 0));
    const char g1 = LiveGlyph(GaugeAt(mission, 1));
    const char g2 = LiveGlyph(GaugeAt(mission, 2));
    std::snprintf(usage, sizeof(usage), "counters %c%c%c, gauges %c%c%c", c0, c1, c2, g0, g1, g2);
    const Spot spot = CurrentSpot();
    LogLine("mission sync: mission '%s' in 0x%02X/0x%02X programs %u/%u/%u (%s)%s", name, spot.world, spot.room,
        spot.progs[0], spot.progs[1], spot.progs[2], usage,
        isHost ? "; sending its timer, counters and gauges to the friend's game" : "");
}

void NoteHostDeltas(const StateDatagram& cur) {
    const StateDatagram& old = hostSide.lastSent;
    const bool comparable = hostSide.haveLast && old.hasMission && cur.hasMission && old.nameHash == cur.nameHash;
    if (!comparable) hostSide.changeLines = 0;
    int k = 0;
    while (comparable && k < 3 && hostSide.changeLines < tune::hostChangeLogCap) {
        if (IsLive(old.counters[k].status) && IsLive(cur.counters[k].status) &&
            old.counters[k].bits != cur.counters[k].bits) {
            LogLine("mission sync: counter %d %d -> %d", k, static_cast<i32>(old.counters[k].bits),
                static_cast<i32>(cur.counters[k].bits));
            ++hostSide.changeLines;
        }
        if (IsLive(old.gauges[k].status) && IsLive(cur.gauges[k].status)) {
            const float was = AsFloat(old.gauges[k].bits);
            const float is = AsFloat(cur.gauges[k].bits);
            if (std::fabs(is - was) >= tune::gaugeLogThreshold) {
                LogLine("mission sync: gauge %d %.3f -> %.3f (%+.3f)", k, static_cast<double>(was),
                    static_cast<double>(is), static_cast<double>(is - was));
                ++hostSide.changeLines;
            }
        }
        ++k;
    }
    hostSide.lastSent = cur;
    hostSide.haveLast = true;
}

// ---- decoding script call arguments ----
u32 ScriptTag(u64 v) { return static_cast<u32>(v >> 32); }
u32 ScriptLow(u64 v) { return static_cast<u32>(v); }

// Mission value calls that the friend suppresses; the name is only used for logging.
const char* HeldCallName(int idx) {
    struct Entry {
        int index;
        const char* label;
    };
    static const Entry kHeld[] = {
        {5, "set_count"},        {6, "increment_count"}, {8, "set_gauge"},
        {9, "add_gauge"},        {10, "set_gauge_ratio"}, {20, "decrement_count"},
        {41, "add_count"},       {48, "set_count_figure_num"},
    };
    for (const Entry& e : kHeld) {
        if (e.index == idx) return e.label;
    }
    return nullptr;
}

// Writes a short rendering of a script value into out; returns the number of characters stored.
int RenderScriptValue(u64 v, char* out, int cap) {
    const u32 tag = ScriptTag(v);
    int written;
    if (tag == kScriptFloatTag) {
        written = std::snprintf(out, cap, "%.4g", static_cast<double>(AsFloat(ScriptLow(v))));
    } else if (tag == kScriptIntTag) {
        written = std::snprintf(out, cap, "%d", static_cast<i32>(ScriptLow(v)));
    } else {
        written = std::snprintf(out, cap, "0x%llX", static_cast<unsigned long long>(v));
    }
    if (written < 0) return 0;
    return written < cap ? written : cap - 1;
}

i32 ScriptAsInt(u64 v) {
    const u32 tag = ScriptTag(v);
    if (tag == kScriptFloatTag) return static_cast<i32>(AsFloat(ScriptLow(v)));
    if (tag == kScriptIntTag || tag == 0) return static_cast<i32>(ScriptLow(v));
    return -1;
}

float ScriptAsFloat(u64 v) {
    if (ScriptTag(v) != kScriptFloatTag) return static_cast<float>(static_cast<i32>(ScriptLow(v)));
    return AsFloat(ScriptLow(v));
}

const char* ActorModelName(uptr actor) {
    if (!actor) return "-";
    __try {
        const uptr row = Peek<uptr>(actor + mobj::modelRow);
        if (!IsObjectEntry(row)) return "?";
        return reinterpret_cast<const char*>(row + 8);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return "?";
    }
}

// ---- friend: reporting our own additive changes to the host ----
void ReportToHost(uptr mission, bool isGauge, int slotNo, i32 countDelta, float gaugeDelta, const char* cause) {
    if (slotNo < 0 || slotNo > 2) return;
    if (isGauge ? gaugeDelta == 0.0f : countDelta == 0) return;
    ContribDatagram dg = {};
    dg.tag = wire::tag;
    dg.proto = wire::proto;
    dg.buildId = NetLinkBuild();
    dg.senderId = selfId;
    dg.serial = ++teamSide.serial;
    const Spot spot = CurrentSpot();
    dg.worldId = spot.world;
    dg.roomId = spot.room;
    std::memcpy(dg.progIds, spot.progs, sizeof(dg.progIds));
    dg.nameHash = FileNameHash(mission);
    dg.isGauge = isGauge ? 1 : 0;
    dg.slotNo = static_cast<u8>(slotNo);
    dg.countDelta = countDelta;
    dg.gaugeDelta = gaugeDelta;
    for (int rep = 0; rep < tune::contribRepeats; ++rep) NetLinkSendRaw(&dg, static_cast<int>(sizeof(dg)));
    ++teamSide.sent;
    if (teamSide.logs++ >= tune::teamLogCap) return;
    if (isGauge) {
        LogLine("mission sync: team: our gauge %d %+.3f (by %s) sent to the host's game", slotNo,
            static_cast<double>(gaugeDelta), cause);
    } else {
        LogLine("mission sync: team: our counter %d %+d (by %s) sent to the host's game", slotNo, countDelta, cause);
    }
}

bool ActorIsHostBound(uptr actor) {
    if (!actor) return false;
    std::uint16_t inst = 0;
    return HostWorldBoundTo(actor, &inst) != 0;
}

// Turns one suppressed script call into a contribution for the host (team minigames).
void ForwardScriptCall(int idx, const u64* args) {
    const uptr mission = LiveMission();
    if (!IsTeamMission(mission)) {
        // Settles whether such an addition is lost: the host's "counter N a -> b" lines show whether it counted it.
        static char logged[33];
        char name[33] = "";
        if (mission) FileNameText(mission, name);
        if ((idx == 6 || idx == 41) && mission_rules::FirstForName(logged, name))
            LogLine("mission sync: team: our %s's addition isn't sent to the host (%s is not a team minigame)",
                ActorModelName(ScriptCensusScriptActor()), name);
        return;
    }
    const bool isGauge = (idx == 8 || idx == 9 || idx == 10);
    const int slotNo = ScriptAsInt(args[0]);
    i32 countDelta = 0;
    float gaugeDelta = 0.0f;
    switch (idx) {
        case 6:
            countDelta = 1;
            break;
        case 20:
            countDelta = -1;
            break;
        case 41:
            countDelta = ScriptAsInt(args[1]);
            break;
        case 9:
            gaugeDelta = ScriptAsFloat(args[1]);
            break;
        case 8:
        case 10: {
            if (!IsShipFight(mission) || slotNo < 0 || slotNo > 2) return;
            const uptr gaugeRec = GaugeAt(mission, slotNo);
            float goal = ScriptAsFloat(args[1]);
            const float present = Peek<float>(gaugeRec + rec::raw);
            if (idx == 10) goal *= Peek<float>(gaugeRec + rec::cap);
            gaugeDelta = goal - present;
            if (!(std::fabs(gaugeDelta) > 0.001f)) return;
            break;
        }
        default:
            return;  // absolute counter sets stay with the host
    }
    const uptr actor = ScriptCensusScriptActor();
    if (ActorIsHostBound(actor)) {
        ++teamSide.dropped;
        if (teamSide.logs++ < tune::teamLogCap) {
            LogLine("mission sync: team: our %s's call isn't sent (an enemy bound to the host's: its game counts it)",
                ActorModelName(actor));
        }
        return;
    }
    ReportToHost(mission, isGauge, slotNo, countDelta, gaugeDelta, ActorModelName(actor));
}

bool ForwardScriptCallSafe(int idx, const u64* args) {
    __try {
        ForwardScriptCall(idx, args);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Friend: should a signal sent by a host-bound enemy be swallowed? True means yes.
bool SwallowBoundSignal(const u64* args) {
    if (!teamEnabled || !HostRunsMissionHere(true)) return false;
    if (!IsTeamMission(LiveMission())) return false;
    const uptr actor = ScriptCensusScriptActor();
    if (!ActorIsHostBound(actor)) return false;
    ++teamSide.boundHeld;
    if (teamSide.logs < tune::teamLogCap) {
        ++teamSide.logs;
        char text[32];
        RenderScriptValue(args ? args[0] : 0, text, sizeof(text));
        LogLine("mission sync: team: signal %s from our %s held (bound to the host's: its signal there counts)", text,
            ActorModelName(actor));
    }
    return true;
}

// ---- friend: pushing the host's numbers into our mission ----

// Notes a value that changed in our game without the host's say-so, and sends the host what our player picked up or fired.
void HandleOurOwnEdit(const SlotImage& hostImg, const SlotImage& ourImg, const Remembered& mem, bool isGauge, int k,
                      const char* what) {
    ++friendSide.localEdits;
    const i32 count = isGauge ? 0 : static_cast<i32>(ourImg.bits) - static_cast<i32>(mem.bits);
    const float gauge = isGauge ? AsFloat(ourImg.bits) - AsFloat(mem.bits) : 0.0f;
    char fileName[33];
    FileNameText(LiveMission(), fileName);
    if (const mission_rules::OwnCount* own =
            mission_rules::OwnCountOf(fileName, isGauge, k, isGauge ? gauge : static_cast<float>(count)))
        ReportToHost(LiveMission(), isGauge, k, count, gauge, own->what);
    if (friendSide.editLogs++ < tune::changeLogCap) {
        char s1[32], s2[32], s3[32];
        LogLine("mission sync: our game changed %s %d from %s to %s by itself; the host's %s replaces it", what, k,
            FormatValue(isGauge, mem.bits, s1, sizeof(s1)), FormatValue(isGauge, ourImg.bits, s2, sizeof(s2)),
            FormatValue(isGauge, hostImg.bits, s3, sizeof(s3)));
    }
}

// Desync log: one compared value (a counter, a gauge or the clock's pause bit); the host owns it. differs is the state
// BEFORE our apply: the apply corrects it at once, so only a value our game keeps rewriting outlives the grace.
void NoteMission(const char* key, bool differs, const char* ours, const char* theirs) {
    std::uint32_t age = 0;
    if (DesyncDiffers(desync::Domain::Mission, key, differs && DesyncGateOpen(false), DesyncRoomInstance(), age))
        DesyncNote(desync::Domain::Mission, key, ours, theirs, 0, age);
}

void MirrorSlot(uptr target, const SlotImage& hostImg, bool isGauge, int k) {
    const int row = isGauge ? 1 : 0;
    const u32 warnBit = 1u << (row * 3 + k);
    const char* what = isGauge ? "gauge" : "counter";
    const SlotImage ourImg = SnapshotSlot(target);
    const bool hostLive = IsLive(hostImg.status);
    const bool ourLive = IsLive(ourImg.status);
    Remembered& mem = friendSide.seen[row][k];

    if (hostLive != ourLive) {
        if ((friendSide.warnedBits & warnBit) == 0) {
            friendSide.warnedBits |= warnBit;
            LogLine("mission sync: %s %d is %s in the host's game but %s in ours (flags 0x%X / 0x%X): left as it is", what,
                k, hostLive ? "in use" : "not in use", ourLive ? "in use" : "not", hostImg.status, ourImg.status);
        }
        mem.known = false;
        return;
    }
    if (!hostLive) return;

    {
        char key[16], o[32] = "", h[32] = "";
        std::snprintf(key, sizeof key, "%s%d", what, k);
        const bool differs = mission_rules::SlotDiffers(mem.known, mem.applied, ourImg.bits, hostImg.bits);
        if (differs) {
            FormatValue(isGauge, ourImg.bits, o, sizeof(o));
            FormatValue(isGauge, hostImg.bits, h, sizeof(h));
        }
        NoteMission(key, differs, o, h);
    }

    const mission_rules::Copy copy = mission_rules::PlanCopy(mem.known, mem.bits, ourImg.bits, hostImg.bits);
    if (copy.ownEdit) HandleOurOwnEdit(hostImg, ourImg, mem, isGauge, k, what);
    mem.applied = hostImg.bits;
    if (!copy.write) {
        mem.bits = ourImg.bits;
        mem.known = true;
        return;
    }

    if (ourImg.cap != hostImg.cap && (friendSide.warnedBits & (warnBit << 8)) == 0) {
        friendSide.warnedBits |= warnBit << 8;
        LogLine("mission sync: %s %d's maximum is %d in the host's game but %d in ours", what, k, hostImg.cap,
            ourImg.cap);
    }

    if (isGauge) {
        if (!std::isfinite(AsFloat(hostImg.bits))) return;
        EngineSetGauge(target, AsFloat(hostImg.bits));
    } else {
        EngineSetCounter(target, static_cast<i32>(hostImg.bits));
    }
    mem.bits = Peek<u32>(target + rec::raw);
    mem.known = true;
    ++friendSide.applied;
    if (mem.bits != hostImg.bits && (friendSide.warnedBits & (warnBit << 16)) == 0) {
        friendSide.warnedBits |= warnBit << 16;  // MS108 counter 0 stayed 0 against the host's 3: who wins is unknown
        LogLine("mission sync: %s %d: the game's setter did not take the host's value: wrote 0x%X, reads 0x%X (status 0x%X, "
            "maximum %d, host status 0x%X)", what, k, hostImg.bits, mem.bits, ourImg.status, ourImg.cap, hostImg.status);
    }
}

void MirrorClock() {
    const uptr block = GameBase() + rva::clock;
    const StateDatagram& hp = friendSide.pkt;

    const u32 ourPause = Peek<u32>(block + clk::pauseBits);
    const u32 wantBit = hp.clockPause & clk::pauseForMission;
    NoteMission("clock", wantBit != (ourPause & clk::pauseForMission), (ourPause & clk::pauseForMission) ? "paused" : "running",
                wantBit ? "paused" : "running");
    if (wantBit != (ourPause & clk::pauseForMission)) {
        Poke<u32>(block + clk::pauseBits, (ourPause & ~clk::pauseForMission) | wantBit);
        ++friendSide.clockPauseCopies;
    }

    const i32 ourState = Peek<i32>(block + clk::state);
    const i32 ourLength = Peek<i32>(block + clk::length);
    const u8 ourMode = Peek<u8>(block + clk::mode);

    const bool comparable = hp.clockState == 2 && ourState == 2 && ourMode == hp.clockMode && ourLength == hp.clockLength;
    if (!comparable) {
        if (hp.clockState == 2 || ourState == 2) {
            ++friendSide.clockMismatchRun;
        } else {
            friendSide.clockMismatchRun = 0;
        }
        if (friendSide.clockMismatchRun >= tune::clockMismatchLimit && !friendSide.clockWarned) {
            friendSide.clockWarned = true;
            LogLine("mission sync: the timers differ: the host's state %d mode %u %d frames (now %d), ours state %d mode "
                "%u %d frames (now %d); not moved",
                hp.clockState, static_cast<unsigned>(hp.clockMode), hp.clockLength, hp.clockNow, ourState,
                static_cast<unsigned>(ourMode), ourLength, Peek<i32>(block + clk::now));
        }
        return;
    }
    friendSide.clockMismatchRun = 0;

    const bool down = ourMode == 1;
    const i32 stamp = Peek<i32>(block + clk::startStamp);
    const i32 frames = Peek<i32>(block + clk::frames);
    const i32 start = mission_rules::ClockStart(down, stamp, ourLength, frames, hp.clockNow, tune::clockToleranceFrames);
    if (start == stamp) return;
    const i32 gap = hp.clockNow - mission_rules::ClockSays(down, stamp, ourLength, frames);
    Poke<i32>(block + clk::startStamp, start);
    ++friendSide.clockMoves;
    if (friendSide.moveLogs++ < tune::moveLogCap) {
        LogLine("mission sync: our timer was %d frames off the host's (%d): moved", gap, hp.clockNow);
    }
}

void ResetBestFor(u32 hash);
void ShowBestLabel(const char* what, i32 value, bool show);
void FriendBestTick(uptr mission);

void FriendTick() {
    if (!HostRunsMissionHere()) {
        if (friendSide.owning) {
            LogLine("mission sync: the host's game no longer owns the mission here (ended, left, or no word)");
        }
        friendSide.owning = false;
        if (!HostRunsMissionHere(true)) friendSide.ownedPtr = 0;  // the next one is a new run
        ShowBestLabel("", 0, false);
        const uptr own = Peek<u8>(GameBase() + rva::kInField) ? LiveMission() : 0;
        if (bestSide.hash && !mission_rules::KeepsOwnRun(own != 0, own ? FileNameHash(own) : 0, bestSide.hash))
            ResetBestFor(0);
        return;
    }
    const uptr mission = LiveMission();
    const bool newOwnership =
        !friendSide.owning || mission != friendSide.ownedPtr || friendSide.pkt.nameHash != friendSide.ownedHash;
    if (newOwnership) {
        // After a mere lag the last copies are kept, so what our game added meanwhile still counts as ours.
        const bool resumed = mission == friendSide.ownedPtr && friendSide.pkt.nameHash == friendSide.ownedHash;
        friendSide.owning = true;
        friendSide.ownedPtr = mission;
        friendSide.ownedHash = friendSide.pkt.nameHash;
        if (!resumed) std::memset(friendSide.seen, 0, sizeof(friendSide.seen));
        friendSide.warnedBits = 0;
        friendSide.clockWarned = false;
        friendSide.clockMismatchRun = 0;
        friendSide.heldLogs = 0;
        friendSide.editLogs = 0;
        friendSide.moveLogs = 0;
        char name[33];
        FileNameText(mission, name);
        LogLine("mission sync: the host's game owns mission '%s' here: its timer, counters and gauges count in ours", name);
    }
    if ((Peek<u32>(mission + mobj::flags) & mobj::flagSettersLocked) != 0) return;
    if (IsBestMission(mission)) {
        FriendBestTick(mission);  // our own counters (the party's best counts in the host's game)
    } else {
        if (bestSide.hash) ResetBestFor(0);
        for (int k = 0; k < 3; ++k) MirrorSlot(CounterAt(mission, k), friendSide.pkt.counters[k], false, k);
    }
    for (int k = 0; k < 3; ++k) MirrorSlot(GaugeAt(mission, k), friendSide.pkt.gauges[k], true, k);
    MirrorClock();
}

// ---- score-attack missions: the party's best ----
bool IsCounterCall(int index) { return index == 5 || index == 6 || index == 20 || index == 41 || index == 48; }

void ResetBestFor(u32 hash) {
    if (bestSide.label) ScreenTextClear(kLabelSlot);
    bestSide = BestSide{};
    bestSide.hash = hash;
}

// Better of two counter values in that counter's direction (higher, or lower for a count-down).
i32 Better(int k, i32 a, i32 b) { return bestSide.dir[k] < 0 ? (a < b ? a : b) : (a > b ? a : b); }

// Learns a counter's direction from the first value that moves away from its start.
void NoteDirection(int k, i32 delta) {
    // From a script's own addition (+1, -1, +n), never from a value: between two runs the game leaves the last run's
    // score in the counter and sets it back to 0 at the start, which would read as counting down.
    if (k < 0 || k > 2 || bestSide.dir[k] != 0 || delta == 0) return;
    bestSide.dir[k] = delta > 0 ? 1 : -1;
    if (bestSide.logs++ < kBestLogCap)
        LogLine("mission sync: best: counter %d counts %s: %s", k, bestSide.dir[k] > 0 ? "up" : "down",
            bestSide.dir[k] > 0 ? "each player's own score, the party's highest counts" : "the host's alone");
}

// The counter shown in the label: the first one in use.
int LabelCounter(uptr mission) {
    for (int k = 0; k < 3; ++k)
        if (IsLive(Peek<u32>(CounterAt(mission, k) + rec::status))) return k;
    return -1;
}

void ShowBestLabel(const char* what, i32 value, bool show) {
    if (!show) {
        if (bestSide.label) ScreenTextClear(kLabelSlot);
        bestSide.label = false;
        return;
    }
    char line[40];
    std::snprintf(line, sizeof(line), "%s %d", what, value);
    ScreenTextSet(kLabelSlot, line, 256, 62, 0x80F0E6C8u, 0x14, 2);
    bestSide.label = true;
}

// Host: one counter of a score-attack mission. Our own run's value is kept apart (hostOwn): our script's additions
// land there (MissionShareHolds hands them over as `add`, at once, so a script that reads the count right after its
// own addition sees it), any other change to the counter (a set by our script, the game's own code) is taken as ours
// too, and the counter itself shows the party's best, so the number on screen never jumps back down when we score
// while a friend leads. Count-downs and
// counters nobody has moved yet are ours alone.
void HostBestSlot(uptr mission, int k, i32 add) {
    const uptr r = CounterAt(mission, k);
    if (!IsLive(Peek<u32>(r + rec::status))) return;
    const i32 cur = Peek<i32>(r + rec::raw);
    if (!bestSide.v0Known[k]) {
        bestSide.v0Known[k] = true;
        bestSide.v0[k] = cur;
        bestSide.hostOwn[k] = cur;
        bestSide.lastWritten[k] = cur;
        bestSide.leader[k] = -1;
    }
    if (bestSide.absSet & (1u << k)) {
        bestSide.hostOwn[k] = cur;  // our script set it outright (a new run, a Retry): the friends' last run is over
        bestSide.absSet &= ~(1u << k);
        for (auto& fr : bestSide.friends) fr.has[k] = false;
    } else if (cur != bestSide.lastWritten[k]) {
        // the game's own change (a skateboard's trick points are written by the game, not by a script call): ours,
        // and it tells the direction too, unless it is a reset to 0 (a new run)
        const i32 diff = cur - bestSide.lastWritten[k];
        bestSide.hostOwn[k] += diff;
        if (cur != 0) NoteDirection(k, diff);
    }
    bestSide.hostOwn[k] += add;
    const i32 own = bestSide.hostOwn[k];
    i32 best = own;
    int from = -1;
    const u64 now = GetTickCount64();
    for (int f = 0; f < 8; ++f) {
        const auto& fr = bestSide.friends[f];
        if (!fr.sender || !fr.has[k] || now - fr.at > kOwnFreshMs) continue;
        const i32 b = Better(k, best, fr.own[k]);
        if (b != best) from = f;
        best = b;
    }
    if (bestSide.dir[k] <= 0) {
        best = own;
        from = -1;
    }
    if (best != cur) EngineSetCounter(r, best);
    bestSide.lastWritten[k] = Peek<i32>(r + rec::raw);
    if (from != bestSide.leader[k]) {
        bestSide.leader[k] = from;
        if (bestSide.logs++ < kBestLogCap)
            LogLine("mission sync: best: counter %d shows %d: %s (ours %d)", k, bestSide.lastWritten[k],
                from >= 0 ? "a friend's run leads" : "our own run leads", own);
    }
}

// Host, each frame of a score-attack mission: every counter shows the party's best (HostBestSlot).
void HostBestTick(uptr mission) {
    const u32 hash = FileNameHash(mission);
    if (hash != bestSide.hash) {
        ResetBestFor(hash);
        char name[33];
        FileNameText(mission, name);
        LogLine("mission sync: best: '%s' is a score-attack minigame: each player plays their own run, the party's best "
            "score counts here", name);
    }
    if ((Peek<u32>(mission + mobj::flags) & mobj::flagSettersLocked) != 0) return;
    for (int k = 0; k < 3; ++k) HostBestSlot(mission, k, 0);
    bestSide.absSet = 0;
    const int labelK = LabelCounter(mission);
    const bool show = labelK >= 0 && bestSide.dir[labelK] > 0 && bestSide.hostOwn[labelK] != bestSide.lastWritten[labelK];
    ShowBestLabel("Yours", labelK >= 0 ? bestSide.hostOwn[labelK] : 0, show);
}

// Host: our script's own addition to a score-attack counter (held: it goes to our own run, HostBestSlot). False when
// it should run as it is (another mission, a count-down, not a plain addition).
bool HostBestTakesAdd(int index, const u64* args) {
    const uptr mission = LiveMission();
    if (!mission || !IsBestMission(mission) || FileNameHash(mission) != bestSide.hash) return false;
    if ((Peek<u32>(mission + mobj::flags) & mobj::flagSettersLocked) != 0) return false;
    const int k = ScriptAsInt(args[0]);
    if (k < 0 || k > 2 || bestSide.dir[k] < 0) return false;
    if (!bestSide.v0Known[k]) HostBestSlot(mission, k, 0);  // first sight: our own run starts from the counter
    if (!bestSide.v0Known[k]) return false;
    const i32 add = index == 6 ? 1 : index == 20 ? -1 : ScriptAsInt(args[1]);
    NoteDirection(k, add);
    if (bestSide.dir[k] < 0) return false;  // a count-down: runs as it is (the host's alone)
    HostBestSlot(mission, k, add);
    return true;
}

// Friend, each frame of a score-attack mission: our counters are our own run's (not the host's); we report them to
// the host whenever they change (and every second), and show the party's best (the host's counter) in the label.
void FriendBestTick(uptr mission) {
    const u32 hash = FileNameHash(mission);
    if (hash != bestSide.hash) {
        ResetBestFor(hash);
        char name[33];
        FileNameText(mission, name);
        LogLine("mission sync: best: '%s' is a score-attack minigame: our own run here, our score goes to the host's "
            "game, where the party's best counts", name);
    }
    const u64 now = GetTickCount64();
    const bool resend = now - bestSide.sentAt >= 1000;
    const int labelK = LabelCounter(mission);
    bool any = false;
    for (int k = 0; k < 3; ++k) {
        const uptr r = CounterAt(mission, k);
        if (!IsLive(Peek<u32>(r + rec::status))) continue;
        const i32 own = Peek<i32>(r + rec::raw);
        // Not ours until our own game adds to it, by a script call (MissionShareHolds) or by its own code (the
        // skateboards' trick points, which the host's value would otherwise overwrite every frame); a counter only
        // ever set, like the saved record, stays the host's (or the friend's HI SCORE would differ from the host's),
        // and so does a count-down.
        if (bestSide.dir[k] == 0) {
            const Remembered& mem = friendSide.seen[0][k];  // the value as our last copy of the host's left it
            const i32 diff = own - static_cast<i32>(mem.bits);
            if (mem.known && diff != 0 && own != 0) {
                NoteDirection(k, diff);
                if (bestSide.dir[k] > 0) {
                    const i32 start = bestSide.ownSetKnown[k] ? bestSide.ownSet[k] : 0;
                    EngineSetCounter(r, start + diff);  // our run: our own start plus what our game added
                    if (bestSide.logs++ < kBestLogCap)
                        LogLine("mission sync: best: our game added %d to counter %d by itself: our own run from %d", diff,
                            k, start + diff);
                    continue;  // reported from the next frame on
                }
            }
        }
        if (bestSide.dir[k] <= 0) {
            MirrorSlot(r, friendSide.pkt.counters[k], false, k);
            continue;
        }
        if (!bestSide.sentKnown[k] || own != bestSide.sentOwn[k] || resend) {
            ContribDatagram dg = {};
            dg.tag = wire::tag;
            dg.proto = wire::proto;
            dg.buildId = NetLinkBuild();
            dg.senderId = selfId;
            dg.serial = ++teamSide.serial;
            const Spot spot = CurrentSpot();
            dg.worldId = spot.world;
            dg.roomId = spot.room;
            std::memcpy(dg.progIds, spot.progs, sizeof(dg.progIds));
            dg.nameHash = hash;
            dg.isGauge = kOwnCount;
            dg.slotNo = static_cast<u8>(k);
            dg.countDelta = own;
            dg.gaugeDelta = static_cast<float>(bestSide.dir[k]);  // the counter's direction (our own additions)
            const int reps = (!bestSide.sentKnown[k] || own != bestSide.sentOwn[k]) ? tune::contribRepeats : 1;
            for (int rep = 0; rep < reps; ++rep) NetLinkSendRaw(&dg, static_cast<int>(sizeof(dg)));
            if (bestSide.sentKnown[k] && own != bestSide.sentOwn[k] && bestSide.logs++ < kBestLogCap)
                LogLine("mission sync: best: our own counter %d %d -> %d: sent to the host's game", k,
                    bestSide.sentOwn[k], own);
            bestSide.sentOwn[k] = own;
            bestSide.sentKnown[k] = true;
            any = true;
        }
        if (k == labelK && bestSide.dir[k] > 0) {
            const SlotImage& host = friendSide.pkt.counters[k];
            const i32 best = IsLive(host.status) ? static_cast<i32>(host.bits) : own;
            ShowBestLabel("Party best", best, best != own);
        }
    }
    if (any && resend) bestSide.sentAt = now;
    if (labelK < 0) ShowBestLabel("", 0, false);
}

// Host: a friend's own value in a score-attack mission (an absolute count, not a delta).
void TakeOwnValue(const ContribDatagram& dg, u32 sender) {
    const uptr mission = LiveMission();
    if (!mission || !IsBestMission(mission) || FileNameHash(mission) != dg.nameHash || dg.slotNo > 2) return;
    if (!SpotMatches(CurrentSpot(), dg.worldId, dg.roomId, dg.progIds)) return;
    if (bestSide.hash != dg.nameHash) return;  // our own tick hasn't seen the mission yet
    int pick = -1;
    for (int f = 0; f < 8 && pick < 0; ++f)
        if (bestSide.friends[f].sender == sender) pick = f;
    for (int f = 0; f < 8 && pick < 0; ++f)
        if (bestSide.friends[f].sender == 0) pick = f;
    if (pick < 0) return;
    auto& fr = bestSide.friends[pick];
    fr.sender = sender;
    fr.own[dg.slotNo] = sender_rules::ClampCountDelta(dg.countDelta);
    fr.has[dg.slotNo] = true;
    fr.at = GetTickCount64();
    NoteDirection(dg.slotNo, dg.gaugeDelta > 0.0f ? 1 : dg.gaugeDelta < 0.0f ? -1 : 0);
}

// ---- host: describing the mission to the friend ----
bool CaptureState(StateDatagram& dg, uptr mission) {
    __try {
        if (mission) {
            dg.hasMission = 1;
            dg.missionFlags = Peek<u32>(mission + mobj::flags);
            dg.nameHash = FileNameHash(mission);
            for (int k = 0; k < 3; ++k) {
                dg.counters[k] = SnapshotSlot(CounterAt(mission, k));
                dg.gauges[k] = SnapshotSlot(GaugeAt(mission, k));
            }
        }
        const uptr block = GameBase() + rva::clock;
        dg.clockPause = Peek<u32>(block + clk::pauseBits);
        dg.clockLength = Peek<i32>(block + clk::length);
        dg.clockNow = Peek<i32>(block + clk::now);
        dg.clockState = Peek<i32>(block + clk::state);
        dg.clockMode = Peek<u8>(block + clk::mode);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void HostTick() {
    const uptr mission = LiveMission();
    if (!mission && frameNo % tune::idleStateEvery != 0) return;
    StateDatagram dg = {};
    dg.tag = wire::tag;
    dg.proto = wire::proto;
    dg.buildId = NetLinkBuild();
    dg.seq = ++hostSide.seq;
    const Spot spot = CurrentSpot();
    dg.worldId = spot.world;
    dg.roomId = spot.room;
    std::memcpy(dg.progIds, spot.progs, sizeof(dg.progIds));
    if (mission && IsBestMission(mission)) {
        HostBestTick(mission);
    } else if (bestSide.hash) {
        ResetBestFor(0);
    }
    if (!CaptureState(dg, mission)) return;
    NetLinkSendRaw(&dg, static_cast<int>(sizeof(dg)));
    NoteHostDeltas(dg);
}

// ---- host: applying a friend's contribution ----
void CountDrop(const char* fmt, const char* a = nullptr, unsigned b = 0) {
    ++teamSide.dropped;
    if (teamSide.logs >= tune::teamLogCap) return;
    ++teamSide.logs;
    if (a) {
        LogLine(fmt, a, b);
    } else {
        LogLine("%s", fmt);
    }
}

SenderSlot* FindSenderSlot(u32 sender) {
    SenderSlot* table = hostSide.senders;
    for (int k = 7; k >= 0; --k) {
        if (table[k].sender == sender) return &table[k];
    }
    SenderSlot* pick = nullptr;
    for (int k = 7; k >= 0 && !pick; --k) {
        if (table[k].sender == 0) pick = &table[k];
    }
    if (!pick) pick = &table[sender % 8];
    pick->sender = sender;
    pick->serial = 0;
    return pick;
}

// `sender` is the envelope's sender (who really sent it): the dedupe is keyed on it, not on the id the payload claims.
void ApplyContribution(const ContribDatagram& dg, u32 sender) {
    SenderSlot* entry = FindSenderSlot(sender);

    if (dg.serial <= entry->serial && entry->serial - dg.serial < tune::contribIdWindow) return;
    entry->serial = dg.serial;

    const uptr mission = LiveMission();
    bool acceptable = mission && Peek<u8>(GameBase() + rva::kInField);
    if (acceptable) {
        const Spot spot = CurrentSpot();
        acceptable = SpotMatches(spot, dg.worldId, dg.roomId, dg.progIds) && FileNameHash(mission) == dg.nameHash &&
                     (Peek<u32>(mission + mobj::flags) & mobj::flagFinished) == 0 &&
                     (IsTeamMission(mission) || HasOwnCounts(mission)) &&
                     dg.slotNo < 3;
    }
    if (!acceptable) {
        CountDrop("mission sync: team: a friend's contribution for another mission or room: dropped");
        return;
    }

    const bool isGauge = dg.isGauge != 0;
    const uptr target = isGauge ? GaugeAt(mission, dg.slotNo) : CounterAt(mission, dg.slotNo);
    if (!IsLive(Peek<u32>(target + rec::status))) {
        CountDrop("mission sync: team: the friend's %s %u isn't in use here: dropped", isGauge ? "gauge" : "counter",
                  static_cast<unsigned>(dg.slotNo));
        return;
    }

    // A count moves by a bounded amount and a gauge by a finite one: a friend's wild value never reaches the engine.
    if (isGauge && !sender_rules::GaugeDeltaOk(dg.gaugeDelta)) {
        CountDrop("mission sync: team: a friend's gauge change is not a sane number: dropped");
        return;
    }
    if (isGauge) {
        const float before = Peek<float>(target + rec::raw);
        EngineSetGauge(target, before + dg.gaugeDelta);
        if (teamSide.logs < tune::teamLogCap) {
            ++teamSide.logs;
            LogLine("mission sync: team: a friend's gauge %u %+.3f: %.3f -> %.3f", static_cast<unsigned>(dg.slotNo),
                static_cast<double>(dg.gaugeDelta), static_cast<double>(before),
                static_cast<double>(Peek<float>(target + rec::raw)));
        }
    } else {
        const i32 before = Peek<i32>(target + rec::raw);
        const i32 delta = sender_rules::ClampCountDelta(dg.countDelta);
        EngineSetCounter(target, sender_rules::AddCount(before, delta));
        if (teamSide.logs < tune::teamLogCap) {
            ++teamSide.logs;
            LogLine("mission sync: team: a friend's counter %u %+d: %d -> %d", static_cast<unsigned>(dg.slotNo),
                delta, before, Peek<i32>(target + rec::raw));
        }
    }
    ++teamSide.added;
}

bool ApplyContributionSafe(const ContribDatagram& dg, u32 sender) {
    __try {
        ApplyContribution(dg, sender);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---- per-frame work, each piece under SEH ----
bool FireScriptSignalSafe(int sig, int arg) {
    __try {
        using Fn = void(__fastcall*)(int, int);
        reinterpret_cast<Fn>(GameBase() + rva::scriptSignal)(sig, arg);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool RunFrameSafe() {
    __try {
        const uptr mission = Peek<u8>(GameBase() + rva::kInField) ? LiveMission() : 0;
        NoteMissionChange(mission);
        if (isHost) {
            HostTick();
        } else {
            FriendTick();
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace

void MissionShareSetRole(bool host) {
    if (!syncEnabled) return;
    isHost = host;
    frameNo = 0;
    hostSide = HostSide{};
    loggedMissionPtr = 0;
    loggedNameHash = 0;
    lastStatsAt = 0;
    friendSide = FriendSide{};
    teamSide = TeamSide{};  // selfId (this process's identity) is deliberately kept
    bestSide = BestSide{};
}

// That player's game is a new one and numbers its events from 1 again.
void MissionShareOnPeerRestart(unsigned playerId) {
    if (playerId == 0) {
        if (!isHost) friendSide.havePkt = false;
        return;
    }
    for (SenderSlot& s : hostSide.senders)
        if (s.sender == playerId) peer_restart::PeerRestarted(s.serial);
}

void MissionShareInit(bool host) {
    isHost = host;
    syncEnabled = SettingInt("KH2COOP_MISSION_SYNC", 1) == 1;
    if (!syncEnabled) {
        LogLine("mission sync: off (MISSION_SYNC=0)");
    } else if (host) {
        LogLine("mission sync: on (host): our missions' timer, counters and gauges are sent to the friend's game");
    } else {
        LogLine("mission sync: on (friend): the host's mission timer, counters and gauges count in our game");
    }

    if (!SettingText("KH2COOP_TEAM_MISSIONS", teamList, sizeof(teamList))) {
        std::snprintf(teamList, sizeof(teamList), "%s", kBuiltinTeamList);
    }
    teamEnabled = syncEnabled && teamList[0] != 0 && std::strcmp(teamList, "0") != 0;

    selfId = static_cast<u32>(GetTickCount64() * 2654435761u) ^ static_cast<u32>(GetCurrentProcessId());
    if (selfId == 0) selfId = 1;

    if (syncEnabled) LogLine("mission sync: team minigames %s", teamEnabled ? teamList : "off (TEAM_MISSIONS=0)");
    if (!SettingText("KH2COOP_BEST_MISSIONS", bestList, sizeof(bestList))) {
        std::snprintf(bestList, sizeof(bestList), "%s", kBuiltinBestList);
    }
    bestEnabled = syncEnabled && bestList[0] != 0 && std::strcmp(bestList, "0") != 0;
    if (syncEnabled)
        LogLine("mission sync: score-attack minigames (each player's own run, the party's best counts) %s",
            bestEnabled ? bestList : "off (BEST_MISSIONS=0)");

    MissionShareSetRole(host);
}

void MissionShareFrame() {
    if (!syncEnabled) return;
    ++frameNo;

    if (pendingSignal >= 0) {
        const int sig = pendingSignal;
        const int arg = pendingSignalArg;
        pendingSignal = -1;
        if (FireScriptSignalSafe(sig, arg)) {
            LogLine("debug command: script signal %d (arg %d) sent in our game", sig, arg);
        } else {
            LogLine("debug command: script signal %d: exception", sig);
        }
    }

    if (!RunFrameSafe()) {
        static int faults = 0;
        if (faults++ < tune::faultLogCap) LogLine("mission sync: exception in the frame update");
    }

    const u64 tickNow = GetTickCount64();
    if (isHost) {
        const bool due = tickNow - lastStatsAt >= tune::statsEveryMs;
        if (due && (teamSide.added || teamSide.dropped)) {
            lastStatsAt = tickNow;
            LogLine("mission sync: team: friends' contributions added %u, dropped %u", teamSide.added, teamSide.dropped);
        }
        return;
    }
    if (tickNow - lastStatsAt < tune::statsEveryMs) return;
    const bool anything = friendSide.applied || friendSide.held || friendSide.clockMoves || teamSide.boundHeld;
    if (!anything) return;
    lastStatsAt = tickNow;
    LogLine("mission sync: host values set %u, our own changes replaced %u, our value calls held %u, timer moved %u, "
        "timer pauses copied %u, team contributions sent %u (not sent %u), signals of bound objects held %u",
        friendSide.applied, friendSide.localEdits, friendSide.held, friendSide.clockMoves, friendSide.clockPauseCopies,
        teamSide.sent, teamSide.dropped, teamSide.boundHeld);
}

void MissionShareOnPacket(const char* buf, int n) {
    if (!syncEnabled) return;

    if (n == static_cast<int>(sizeof(ContribDatagram))) {
        if (!isHost) return;
        ContribDatagram dg;
        std::memcpy(&dg, buf, sizeof(dg));
        if (dg.proto != wire::proto || dg.buildId != NetLinkBuild()) return;
        // Who really sent it: the envelope, not dg.senderId (a friend's own pick: two friends could share one, or send 0,
        // the table's "unused slot", and then repeat or replace another friend's contributions).
        const unsigned sender = NetLinkReceivePlayerId();
        if (!sender_rules::ContribSenderOk(sender, NetLinkPlayerCount())) return;
        if (dg.isGauge == kOwnCount) {
            __try {
                TakeOwnValue(dg, sender);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                static int faults = 0;
                if (faults++ < tune::faultLogCap) LogLine("mission sync: best: exception taking a friend's own value");
            }
            return;
        }
        if (!ApplyContributionSafe(dg, sender)) {
            static int faults = 0;
            if (faults++ < tune::faultLogCap) {
                LogLine("mission sync: team: exception adding a friend's contribution");
            }
        }
        return;
    }

    if (isHost || n != static_cast<int>(sizeof(StateDatagram))) return;
    StateDatagram dg;
    std::memcpy(&dg, buf, sizeof(dg));
    if (dg.proto != wire::proto || dg.buildId != NetLinkBuild()) return;
    if (friendSide.havePkt && dg.seq <= friendSide.lastSeq && friendSide.lastSeq - dg.seq < tune::seqReorderWindow) {
        return;
    }
    friendSide.lastSeq = dg.seq;
    friendSide.pkt = dg;
    friendSide.havePkt = true;
    friendSide.pktAt = GetTickCount64();
}

bool MissionShareHostOwnsHere() { return HostRunsMissionHere(true); }

// Settles whether a friend's own play can finish a score run before the host's: clock left here means it can.
void MissionShareNoteFriendEnd(const char* ending) {
    const uptr mission = LiveMission();
    if (!syncEnabled || !mission || !IsBestMission(mission)) return;
    const uptr block = GameBase() + rva::clock;
    LogLine("mission sync: best: a friend's run ended first (%s) and ends ours: our clock %d of %d frames, state %d",
        ending, Peek<i32>(block + clk::now), Peek<i32>(block + clk::length), Peek<i32>(block + clk::state));
}

bool MissionShareOwnRound() {
    const uptr mission = LiveMission();
    if (!mission) return false;
    char fileName[33];
    FileNameText(mission, fileName);
    return mission_rules::IsOwnRound(fileName);
}

// Any game: a mission or minigame object is live in our game now (exe+0x2A0FF68).
bool MissionShareRunningHere() { return LiveMission() != 0; }

bool MissionShareFinishedHere() {
    const uptr mission = LiveMission();
    return mission != 0 && (Peek<u32>(mission + mobj::flags) & mobj::flagFinished) != 0;
}

bool MissionShareRunHere() {
    const uptr mission = LiveMission();
    if (!mission) return false;
    StateDatagram dg = {};
    if (IsTeamMission(mission) || IsBestMission(mission) || !CaptureState(dg, mission)) return true;
    return mission_rules::IsRun(dg.clockState, {dg.counters[0].bits, dg.counters[1].bits, dg.counters[2].bits,
                                                dg.gauges[0].bits, dg.gauges[1].bits, dg.gauges[2].bits});
}

bool MissionShareHolds(int table, int index, const std::uint64_t* args) {
    if (!syncEnabled) return false;
    const bool followsHost = !isHost && friendSide.havePkt &&
                             mission_rules::HostKeepsRun(static_cast<u32>(GetTickCount64() - friendSide.pktAt));
    if (mission_rules::LeavesControlsOff(followsHost, table, index, ActorScriptRuns())) {
        LogLine("mission sync: this mission keeps the controls off after its first scene, until its boss's own scene ends: "
            "that scene runs in the host's game, so here the controls come back at once");
        return true;
    }
    if (table == 4 && IsCounterCall(index) && bestSide.hash != 0) {
        // score-attack: counter calls run in every game (each player's own run)
        const int slot = ScriptAsInt(args[0]);
        // set_count (48 sets how many digits show, not the value)
        if (isHost && index == 5 && slot >= 0 && slot < 3) bestSide.absSet |= 1u << slot;
        if (!isHost && slot >= 0 && slot < 3 && IsBestMission(LiveMission())) {
            if (index == 5) {
                bestSide.ownSet[slot] = ScriptAsInt(args[1]);
                bestSide.ownSetKnown[slot] = true;
                if (bestSide.dir[slot] <= 0) return HostRunsMissionHere(true);  // not ours yet: the host's value stays
                return false;
            }
            if (index == 6 || index == 20 || index == 41) {
                const i32 add = index == 6 ? 1 : index == 20 ? -1 : ScriptAsInt(args[1]);
                if (bestSide.dir[slot] == 0 && add != 0) {
                    NoteDirection(slot, add);
                    if (bestSide.dir[slot] > 0) {
                        // ours from now on: our run starts from our own script's last set (0 for a fresh run), not
                        // from the host's value we showed until now
                        const uptr r = CounterAt(LiveMission(), slot);
                        EngineSetCounter(r, bestSide.ownSetKnown[slot] ? bestSide.ownSet[slot] : 0);
                    }
                }
                if (bestSide.dir[slot] < 0) {
                    // a count-down: the host's (held as in team missions)
                } else {
                    return false;  // our own run
                }
            }
        }
        if (isHost && (index == 6 || index == 20 || index == 41)) {
            bool taken = false;
            __try {
                taken = HostBestTakesAdd(index, args);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                taken = false;  // the call runs as it is
                static int faults = 0;
                if (faults++ < tune::faultLogCap) LogLine("mission sync: best: exception taking our script's addition");
            }
            if (taken) return true;
        }
        const bool countDown = slot >= 0 && slot < 3 && bestSide.dir[slot] < 0;
        if (isHost || (IsBestMission(LiveMission()) && !countDown)) return false;
    }
    if (isHost) return false;
    if (table == 1 && index == 41) return SwallowBoundSignal(args);
    if (table != 4) return false;
    const char* callName = HeldCallName(index);
    if (!callName || !HostRunsMissionHere(true)) return false;

    ++friendSide.held;
    if (friendSide.heldLogs < tune::heldLogCap) {
        ++friendSide.heldLogs;
        char text[64];
        int used = RenderScriptValue(args[0], text, sizeof(text));
        if (index != 6 && index != 20) {
            used += std::snprintf(text + used, sizeof(text) - used, ", ");
            RenderScriptValue(args[1], text + used, static_cast<int>(sizeof(text)) - used);
        }
        LogLine("mission sync: our script's mission_%s(%s) by %s held: the host's values count here", callName, text,
            ActorModelName(ScriptCensusScriptActor()));
    }

    if (teamEnabled && !IsBestMission(LiveMission()) && !ForwardScriptCallSafe(index, args)) {
        static int faults = 0;
        if (faults++ < tune::faultLogCap) LogLine("mission sync: team: exception sending our contribution");
    }
    return true;
}

bool MissionShareCovers(int table, int index) {
    if (table != 4) return false;
    switch (index) {
        case 3: case 11: case 16: case 22:   // mission endings (scene_sync.cpp)
        case 12: case 21: case 26: case 29:  // value getters
            return true;
        default:
            return HeldCallName(index) != nullptr;
    }
}

void MissionShareCommandStarted(int command) {
    constexpr int kOwnCommand = 31;
    __try {
        const uptr mission = LiveMission();
        if (!mission || (Peek<u32>(mission + 4) & 1)) return;  // bit 0: its clock and counts are on the screen
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    const bool sent = FireScriptSignalSafe(kOwnCommand, command);
    LogLine("mission sync: another player's command %d started this mission: its clock and counts %s", command,
        sent ? "come up here too" : "could not be shown (exception)");
}

void MissionShareDebugSignal(int signal, int arg) {
    pendingSignalArg = arg;
    pendingSignal = signal;
}

}  // namespace kh2coop
