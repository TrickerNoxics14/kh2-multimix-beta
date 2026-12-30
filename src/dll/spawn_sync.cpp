// Enemy spawning for a pair of linked game instances.
//
// Each side loads the same room data, so a spawn record means the same thing (same serial) on both machines.
//  - Host side: after the game's own per-frame spawn task, every friend's position is checked against our enemy
//    groups' trigger volumes; a group whose volume holds a friend is started via the game's trigger routine.
//  - Friend side: while host data for our room is fresh, the game's own group starts are swallowed. In their
//    place, each enemy the host reports that has a record here but no live actor with that serial is spawned
//    from our copy of the record, placed where the host's enemy stands. Host objects with no record at all are
//    created with the game's actor factory once their files are loaded. World sync links the created actors to
//    the host's objects.
// Nothing in this file touches the network.

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>

#include "avatar_link.hpp"
#include "budget_rules.hpp"
#include "common.hpp"
#include "file_release_rules.hpp"
#include "form_look.hpp"
#include "grab_sync.hpp"
#include "limit_run.hpp"
#include "puppet.hpp"
#include "spawn_hold_rules.hpp"
#include "spawn_wait_rules.hpp"
#include "spawn_sync.hpp"
#include "stand_in.hpp"
#include "board_ride.hpp"
#include "summon_rules.hpp"
#include "summon_sync.hpp"
#include "entity_id_rules.hpp"
#include "world_sync.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

using Ptr = std::uintptr_t;

// ============================================================================================================
// Where things live in the game executable (offsets from the image base)
// ============================================================================================================

namespace rva {
// functions
constexpr Ptr SpawnTask = 0x3A4F90;
constexpr Ptr GroupSpawnEnemies = 0x3FE6F0;
constexpr Ptr kGroupTrigger = static_cast<Ptr>(::kh2coop::offsets::kGroupTrigger);
constexpr Ptr SpawnEntityAt = 0x3FE650;
constexpr Ptr SpawnBlocked = 0x3ABC80;
constexpr Ptr ActorMayTrigger = 0x3BA720;
constexpr Ptr kFindBySerial = static_cast<Ptr>(::kh2coop::offsets::kFindBySerial);
constexpr Ptr DecodeHandle = 0x4AD270;
constexpr Ptr kFactory = static_cast<Ptr>(::kh2coop::offsets::kFactory);
constexpr Ptr ObjectPreload = 0x3E0460;
constexpr Ptr kStartLoads = static_cast<Ptr>(::kh2coop::offsets::kStartLoads);
constexpr Ptr ObjectLoaded = 0x3E6100;
constexpr Ptr kObjectEntry = static_cast<Ptr>(::kh2coop::offsets::kObjectEntry);
constexpr Ptr kBudgetUsed = static_cast<Ptr>(::kh2coop::offsets::kBudgetUsed);   // float: the actor factory's budget in use
constexpr Ptr BudgetLimit = 0x2A0F7DC;  // float: the budget the room's script set (reset value 10000)
constexpr Ptr ObjectWeightAt = 0x54;    // byte in the object's row (the entry exe+0x3DFEB0 returns): its factory weight
constexpr Ptr ForceBattle = 0x3AB690;
constexpr Ptr SetBattle = 0x3AB6B0;
// The game's own crowd spawners: their call sites of the actor factory, and the 1000 Heartless crowd's "make room"
// (removes one of its crowd before spawning again; only the crowd calls it).
constexpr Ptr CrowdHeartlessMakeSite = 0x41EAAE;  // after the factory call in exe+0x41EA20 (from the crowd, exe+0x4270B0)
constexpr Ptr CrowdClimbMakeSite = 0x42627F;      // after the factory call in exe+0x425ED0 (M_EX660_CROWD's update)
constexpr Ptr CrowdMakeRoom = 0x41F730;
// functions used only by the test commands
constexpr Ptr kFindMotion = static_cast<Ptr>(::kh2coop::offsets::kFindMotion);
constexpr Ptr MotionSet = 0x3C86A0;
constexpr Ptr FaultLeaf = 0x2C2830;
constexpr Ptr FaultFramed = 0x3CA700;
// data
constexpr Ptr kNow = static_cast<Ptr>(::kh2coop::offsets::kNow);      // byte world, byte room
constexpr Ptr kForm = static_cast<Ptr>(::kh2coop::offsets::kForm);        // byte: our Sora's Drive Form, 0 none (form_look.cpp's 'our form byte')
constexpr Ptr kCurrentLimit = static_cast<Ptr>(::kh2coop::offsets::kCurrentLimit);   // pointer to the live Limit object, 0 none (limit_sync.cpp); +4 handle of its BAR, +0x54 flags (bit 2 = ended)
constexpr Ptr kSummonState = static_cast<Ptr>(::kh2coop::offsets::kSummonState);     // u32: our summon, 0 none, 1 appearing, 2 out, 3 leaving (summon_sync.cpp)
constexpr Ptr kInField = static_cast<Ptr>(::kh2coop::offsets::kInField);        // byte, zero while a room is loading
constexpr Ptr SpawnActor = 0x2A10420;    // pointer to the actor the spawn step tests against
constexpr Ptr kGroups = static_cast<Ptr>(::kh2coop::offsets::kGroups);    // array of 16-byte entries
constexpr Ptr kGroupCount = static_cast<Ptr>(::kh2coop::offsets::kGroupCount);    // u32
constexpr Ptr kAntiInBattle = static_cast<Ptr>(::kh2coop::offsets::kAntiInBattle);   // u32
constexpr Ptr kListHead = static_cast<Ptr>(::kh2coop::offsets::kListHead);      // pointer to our Sora
constexpr Ptr FileListHead = 0x29F33C8;  // pointer to the first loaded-file entry
constexpr Ptr TypeGroups = 0x5C8500;     // 25 x i32
}  // namespace rva

// ============================================================================================================
// Code bytes expected at those functions (a mismatch means another game build)
// ============================================================================================================

namespace sig {
const std::uint8_t SpawnTask[] = {0x48, 0x83, 0xEC, 0x38, 0xF3, 0x0F, 0x10, 0x05, 0xE4, 0xEA, 0x27, 0x00};
const std::uint8_t GroupSpawnEnemies[] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x08, 0x48,
                                          0x89, 0x70, 0x10, 0x48, 0x89, 0x78, 0x18, 0x55};
const std::uint8_t kGroupTrigger[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x40};
const std::uint8_t SpawnEntityAt[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74,
                                      0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20, 0xF3};
const std::uint8_t SpawnBlocked[] = {0x48, 0x83, 0xEC, 0x28, 0x8B, 0x05, 0x76, 0x57, 0x66, 0x02};
const std::uint8_t ActorMayTrigger[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9};
const std::uint8_t kFindBySerial[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x85, 0xC9, 0xBB, 0x70};
const std::uint8_t DecodeHandle[] = {0x85, 0xC9, 0x75, 0x03, 0x33, 0xC0, 0xC3};
const std::uint8_t kFactory[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x40};
const std::uint8_t ObjectPreload[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74,
                                      0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x20};
const std::uint8_t kStartLoads[] = {0x40, 0x56, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0x5C, 0x24, 0x30};
const std::uint8_t ObjectLoaded[] = {0x48, 0x83, 0xEC, 0x28, 0xE8, 0x57, 0xA0,
                                     0xFF, 0xFF, 0xA9, 0xF3, 0xFF, 0xFF, 0xFF};
const std::uint8_t kObjectEntry[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0xC1, 0x8B, 0xD1};
const std::uint8_t ForceBattle[] = {0x48, 0x83, 0xEC, 0x28, 0xB9, 0x06, 0x00, 0x00, 0x00, 0xE8};
const std::uint8_t SetBattle[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0xD9, 0x85, 0xC9};
const std::uint8_t CrowdMakeRoom[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0xB9, 0x01, 0x00, 0x00, 0x00};
}  // namespace sig

// ============================================================================================================
// Calling into the game
// ============================================================================================================

using SpawnTaskFn = void (*)(void*, void*);
using GroupSpawnFn = void (*)(Ptr);
using GroupTriggerFn = bool (*)(Ptr group, Ptr box);
using SpawnEntityFn = Ptr (*)(Ptr record, Ptr group, float* pos);
using SpawnBlockedFn = bool (*)();
using MayTriggerFn = bool (*)(Ptr actor);
using FindBySerialFn = Ptr (*)(std::uint32_t serial);
using DecodeHandleFn = Ptr (*)(std::uint32_t handle);
using FactoryFn = Ptr (*)(std::uint32_t objId, float* pos, float yaw);
using PreloadFn = void (*)(std::uint32_t objId, std::int32_t slot, std::int32_t kind);
using FilePassFn = void (*)(Ptr task);
using LoadedFn = bool (*)(std::uint32_t objId, Ptr row);
using EntryFn = Ptr (*)(std::uint32_t objId);
using ForceBattleFn = void (*)();
using SetBattleFn = void (*)(std::int32_t state);
using BoxContainsFn = bool (*)(Ptr box, const float* pos);
using MotionFindFn = int (*)(Ptr controller, int motion);
using MotionSetFn = void (*)(Ptr controller, int motion, float a, float b);
using FaultLeafFn = void (*)(Ptr);
using FaultFramedFn = Ptr (*)(Ptr, const char*);

template <class Fn>
Fn Game(Ptr offset) {
    return reinterpret_cast<Fn>(GameBase() + offset);
}

template <class T>
T Read(Ptr address) {
    return *reinterpret_cast<const volatile T*>(address);
}

template <class T>
T ReadExe(Ptr offset) {
    return Read<T>(GameBase() + offset);
}

// ============================================================================================================
// Layout of the game's structures
// ============================================================================================================

// One slot of the group table.
struct GroupSlot {
    char name[4];
    std::uint32_t flags;  // bit 0 set: slot unused (the pointer may be junk)
    Ptr group;
};
static_assert(sizeof(GroupSlot) == 16, "group table slots are 16 bytes");

constexpr std::uint32_t kGroupSlotsMax = 64;

namespace GroupAt {
constexpr Ptr Flags = 0x04;
constexpr Ptr Desc = 0x08;
constexpr Ptr Box = 0x10;
constexpr Ptr Cooldown = 0x20;
}  // namespace GroupAt
constexpr std::uint32_t kFlagFinished = 1;
constexpr std::uint32_t kFlagStarted = 8;

namespace BoxAt {
constexpr Ptr Next = 0x58;
}

namespace DescAt {
constexpr Ptr Kind = 0x00;
constexpr Ptr Id = 0x02;
constexpr Ptr Records = 0x04;
constexpr Ptr FirstRecord = 0x2C;
}  // namespace DescAt
constexpr Ptr kRecordStride = 0x40;
constexpr std::uint8_t kKindEnemy = 2;
// Only a guard against a corrupt count: the descriptor's count is the real one. Do not lower it to 64, since Phil's
// pots (HE00_MS104A) are records 65..89 of group 509.
constexpr unsigned kRecordsMax = 1024;

namespace RecordAt {
constexpr Ptr Object = 0x00;
constexpr Ptr Serial = 0x1E;
}  // namespace RecordAt

namespace FileAt {
constexpr Ptr Users = 0x02;
constexpr Ptr Name = 0x04;
constexpr Ptr Group = 0x48;
constexpr Ptr Place = 0x58;  // where the file's bytes are (what a handle in an object decodes to)
constexpr Ptr Next = 0x70;
}  // namespace FileAt
constexpr int kFileWalkLimit = 4096;

namespace ActorAt {
constexpr Ptr State = 0x120;
constexpr Ptr MotionCtl = 0x158;
constexpr Ptr Motion = 0x180;
constexpr Ptr Team = static_cast<Ptr>(::kh2coop::actor_field::kTeam);
constexpr Ptr Pos = 0x670;
constexpr Ptr Angle = 0x68C;
constexpr Ptr Model = 0x918;
constexpr Ptr Flags = 0x9B8;
constexpr Ptr SizeClass = 0xA90;
}  // namespace ActorAt

// ============================================================================================================
// Module state
// ============================================================================================================

struct Switches {
    bool on = false;
    bool host = false;
    bool factoryBytes = false;
    bool loadBytes = false;
    bool entryBytes = false;
    bool rowBytes = false;
    bool battleBytes = false;
    bool factoryActive = false;
    bool factoryWanted = false;  // MAKE_UNMATCHED setting, read once at init
    bool crowdHold = false;      // HOLD_OWN_CROWD setting (default on): the friend's own crowd waits for the host's
    bool trace = false;          // KH2COOP_SPAWN_TRACE=1 (test only): dump the group table once per room, see TraceSpawnTable
    bool waitDiag = true;        // KH2COOP_SPAWN_WAIT_DIAG (default on): per-object wait line and one file walk per object per tick
    bool holdDiag = true;        // KH2COOP_SPAWN_HOLD_DIAG (default on): log-only report of a long file hold and who holds it
    bool budgetLog = true;       // KH2COOP_BUDGET_LOG (default on): log used / limit / weight on a refused spawn test, and the host's budget
};
Switches g_sw;

SpawnTaskFn g_origSpawnTask = nullptr;
GroupSpawnFn g_origGroupSpawn = nullptr;
using CrowdMakeRoomFn = void(__fastcall*)();
CrowdMakeRoomFn g_origCrowdMakeRoom = nullptr;

struct Tally {
    std::uint32_t friendTriggers = 0;
    std::uint32_t suppressed = 0;
    std::uint32_t spawns = 0;
    std::uint32_t noRecord = 0;
    std::uint32_t makes = 0;
    std::uint32_t makeFails = 0;
    std::uint32_t loads = 0;
    std::uint32_t holdLogs = 0;
    std::uint32_t settleLogs = 0;  // "our form or summon just changed" waits (own log limit, apart from holdLogs)
    std::uint32_t gateLogs = 0;    // waits for another mod load (own log limit)
    std::uint32_t longHoldLogs = 0;     // "still waits" lines
    std::uint32_t staleLimitHolds = 0;  // holds whose holder is a Limit object that outlived its end flag
    std::uint32_t holdListFull = 0;     // holds not tracked because the list was full
    std::uint32_t crowdMakesHeld = 0;  // the game's own crowd spawners' makes refused
    std::uint32_t crowdRoomHeld = 0;   // the crowd's "make room" removals skipped
};
Tally g_tally;
std::uint64_t g_tick = 0;  // spawn task runs since the last role change

// Bookkeeping that is thrown away when the room (or the host's room instance) changes.
struct SpawnedSerial {
    std::uint64_t stamp;
    std::uint16_t hostSerial;
    std::uint16_t hostNet;  // the host's number of the enemy it was for
    bool refused;           // the game made nothing
};
struct MadeObject {
    std::uint64_t stamp;
    std::uint16_t net;
    bool refused;
};
struct LoadRequest {
    std::uint64_t stamp;
    std::uint32_t obj;
    bool late;
};
struct HeldLoad {
    std::uint64_t stamp;
    std::uint32_t obj;
    std::uint64_t sinceMs = 0;     // wall clock when the hold began
    std::uint64_t lastDiagMs = 0;  // hold age at the last "still waits" line, 0 = none yet
    bool staleNoted = false;
    std::uint64_t lastWaitLineMs = 0;  // hold age at the last per-object wait line of a non-enemy caller
    bool haveWaitLine = false;
};

constexpr int kCapLogged = 32;
constexpr int kCapSpawned = 128;
constexpr int kCapMade = 192;
constexpr int kCapLoading = 32;
constexpr int kCapHeld = 16;

struct RoomLists {
    std::uint32_t epoch = 0xFFFFFFFFu;
    Ptr logged[kCapLogged];
    int loggedN = 0;
    SpawnedSerial spawned[kCapSpawned];
    int spawnedN = 0;
    MadeObject made[kCapMade];
    int madeN = 0;
    LoadRequest loading[kCapLoading];
    int loadingN = 0;
    HeldLoad held[kCapHeld];
    int heldN = 0;
    bool traceDone = false;  // the spawn trace was printed for this room

    void Clear() {
        traceDone = false;
        loggedN = 0;
        spawnedN = 0;
        madeN = 0;
        loadingN = 0;
        heldN = 0;
        resetWaitBook = true;
    }
    bool resetWaitBook = false;  // a new room: CreateUnmatched forgets its wait clocks on the next run
};
RoomLists g_room;

// What the main step was busy with, so an exception can be reported.
struct StepInfo {
    const char* what = "";
    std::uint16_t serial = 0;
    std::uint32_t obj = 0;
};
StepInfo g_step;

std::uint64_t g_blockedLogAt = 0;

// Requests from the test command channel, and their progress.
struct BenchState {
    volatile int fault = -1;
    int battle = -1;
    bool battleHeld = false;
    std::uint32_t spawnObj = 0;  // object id + 1, 0 = nothing asked
    bool spawnFresh = false;
    bool spawnReload = false;
    int spawnCount = 1;
    bool spawnPreload = false;  // "spawn <obj> 0": only bring the object's files in (through NeedFiles), make nothing
    std::uint64_t spawnStart = 0;
    std::uint32_t bodyObj = 0;  // encoded request + 1, 0 = nothing asked
    std::uint64_t bodyReportAt = 0;
    std::uint64_t bodyMotionAt = 0;
    Ptr bodyActor = 0;
};
BenchState g_bench;

struct WatchedGlobal {
    const char* label;
    Ptr offset;
};
constexpr int kWatchedN = 6;
const WatchedGlobal kWatched[kWatchedN] = {
    {"player", 0x2A105D0},
    {"Sora list head", 0x2A171C8},
    {"camera target", 0x718CB0},
    {"spawn actor", 0x2A10420},
    {"player controller", 0x2A10620},
    {"form player", 0x2AE9A28},
};
Ptr g_watchedBefore[kWatchedN];

// ============================================================================================================
// Little helpers
// ============================================================================================================

template <std::size_t N>
bool MemoryMatchesBytes(Ptr offset, const std::uint8_t (&expected)[N], const char* label) {
    if (kh2coop::ExeCodeIs(offset, expected, N)) return true;
    LogLine("spawn sync: %s bytes differ (different game build?)", label);
    return false;
}

std::uint8_t WorldNow() { return ReadExe<std::uint8_t>(rva::kNow); }
std::uint8_t RoomNow() { return ReadExe<std::uint8_t>(rva::kNow + 1); }
bool RoomIsLive() { return ReadExe<std::uint8_t>(rva::kInField) != 0; }

Ptr ResolveHandle(std::uint32_t handle) { return Game<DecodeHandleFn>(rva::DecodeHandle)(handle); }

Ptr DescOf(Ptr group) { return Read<Ptr>(group + GroupAt::Desc); }

unsigned GroupNumber(Ptr group) {
    const Ptr desc = DescOf(group);
    if (desc == 0) return 0u;
    return Read<std::uint16_t>(desc + DescAt::Id);
}

std::uint32_t GroupSlotLimit() {
    const std::uint32_t reported = ReadExe<std::uint32_t>(rva::kGroupCount);
    return reported < kGroupSlotsMax ? reported : kGroupSlotsMax;
}

const GroupSlot* GroupSlots() { return reinterpret_cast<const GroupSlot*>(GameBase() + rva::kGroups); }

// Forget the per-room lists once the world sync epoch has moved on.
void SyncEpoch() {
    const std::uint32_t current = HostWorldEpoch();
    if (current == g_room.epoch) return;
    g_room.epoch = current;
    g_room.Clear();
}

// True only the first time a group shows up in this room, so its log line prints once. A full list treats
// every group as unseen.
bool NotLoggedYet(Ptr group) {
    for (int i = 0; i < g_room.loggedN; ++i) {
        if (g_room.logged[i] == group) return false;
    }
    if (g_room.loggedN < kCapLogged) g_room.logged[g_room.loggedN++] = group;
    return true;
}

// Why the game would not start a spawn right now; null when it would.
const char* SpawnBlockReason() {
    if (!RoomIsLive() || WorldNow() == 0xFF) return "not in the field";
    const Ptr actor = ReadExe<Ptr>(rva::SpawnActor);
    if (actor == 0) return "no player actor";
    if (!Game<MayTriggerFn>(rva::ActorMayTrigger)(actor))
        return "our Sora can't trigger (+0x120 bits 0x10080000 or not listed)";
    if (Read<std::uint32_t>(actor + ActorAt::Flags) & 4) return "our Sora is down";
    if (Game<SpawnBlockedFn>(rva::SpawnBlocked)()) return "spawning blocked (event?)";
    return nullptr;
}

// A banner plays over the running room ("MISSION START" and the like: the scenes named re_...). The host's room makes
// its crowd before it, so ours is made during it too, or it would come seconds late.
bool BannerRuns() {
    if (!RoomIsLive() || WorldNow() == 0xFF || ReadExe<Ptr>(rva::SpawnActor) == 0 || ReadExe<int>(offsets::kSceneState) == 0) return false;
    const char* name = reinterpret_cast<const char*>(GameBase() + offsets::kSceneName);
    return name[0] == 'r' && name[1] == 'e' && name[2] == '_';
}

// Runs fn under a structured-exception guard; true when it faulted.
bool FaultedIn(void (*fn)()) {
    __try {
        fn();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
    return false;
}

// ============================================================================================================
// Host side: a friend standing in one of our groups' boxes
// ============================================================================================================

// Checks one friend's position against the enemy groups' boxes and starts every group that contains it, the
// same way it would start if our own Sora stood there.
void StartGroupsAround(const PeerPose& peer, unsigned player, const char* blockedWhy) {
    float probe[4] = {peer.pos[0], peer.pos[1], peer.pos[2], 1.0f};
    const GroupSlot* slots = GroupSlots();
    const std::uint32_t limit = GroupSlotLimit();

    for (std::uint32_t i = 0; i < limit; ++i) {
        const GroupSlot* slot = slots + i;
        if (slot->flags & 1) continue;
        const Ptr group = slot->group;
        if (group == 0) continue;
        if (Read<std::uint32_t>(group + GroupAt::Flags) & (kFlagFinished | kFlagStarted)) continue;
        const Ptr desc = DescOf(group);
        if (desc == 0 || Read<std::uint8_t>(desc + DescAt::Kind) != kKindEnemy) continue;

        for (Ptr box = Read<Ptr>(group + GroupAt::Box); box != 0;
             box = ResolveHandle(Read<std::uint32_t>(box + BoxAt::Next))) {
            const auto vtable = Read<const Ptr*>(box);
            if (!reinterpret_cast<BoxContainsFn>(vtable[1])(box, probe)) continue;

            if (blockedWhy != nullptr) {
                const std::uint64_t now = GetTickCount64();
                if (now - g_blockedLogAt > 2000) {
                    g_blockedLogAt = now;
                    const Ptr actor = ReadExe<Ptr>(rva::SpawnActor);
                    LogLine("spawn: player %u is in group %.4s id %u's box but our game can't spawn now: %s (our Sora +0x120 = 0x%X, group cooldown %.1f)",
                        player + 1, slot->name, GroupNumber(group), blockedWhy,
                        actor ? Read<std::uint32_t>(actor + ActorAt::State) : 0u,
                        static_cast<double>(Read<float>(group + GroupAt::Cooldown)));
                }
                break;
            }
            *reinterpret_cast<std::uint32_t*>(group + GroupAt::Flags) |= kFlagStarted;
            if (NotLoggedYet(group)) {
                ++g_tally.friendTriggers;
                LogLine("spawn: player %u at (%.0f, %.0f, %.0f) is in group %.4s id %u's box; triggering it", player + 1,
                    static_cast<double>(probe[0]), static_cast<double>(probe[1]), static_cast<double>(probe[2]),
                    slot->name, GroupNumber(group));
            }
            if (Game<GroupTriggerFn>(rva::kGroupTrigger)(group, box)) break;
        }
    }
}

// Host: go through every friend that is in our room and let each one start groups.
void HostStartsGroups() {
    bool prepared = false;
    const char* blockedWhy = nullptr;
    for (unsigned player = 0; player < NetLinkPlayerCount(); ++player) {
        PeerPose peer;
        if (!NetLinkPlayerNow(player, peer) || !peer.hasActor) continue;
        if (peer.world != WorldNow() || peer.room != RoomNow()) continue;
        if (!prepared) {
            blockedWhy = SpawnBlockReason();
            SyncEpoch();
            prepared = true;
        }
        StartGroupsAround(peer, player, blockedWhy);
    }
}

// ============================================================================================================
// Loading the files of objects this room never loaded
// ============================================================================================================

enum class FileWaitState { Ready, Waiting, Late, NoRow };

// Types whose preload can relocate files even with bit 30 set: 7, 22 and 24.
constexpr std::uint32_t kRelocatingTypes = (1u << 7) | (1u << 22) | (1u << 24);
constexpr unsigned kTypeCount = 25;
constexpr std::int32_t kGroupCeiling = 10000;

// When preloading this object would shuffle a file an actor is still reading, returns that file's name and
// writes its group; otherwise returns null. askGroup -1 = the game's own ask, tested against the type's group; an
// explicit group (a friend's summon stand-in kept in our Drive Form) is the floor instead.
// A look group's file is free to move unless one of our own actors holds it: the loader shares files by name, so our
// Drive body can wear one a friend's look loaded, and moving it leaves Sora's +0xA88 model pointer stale (crash
// exe+0x1A86C5). The wait has no give-up, since a timeout would bring the crash back; a diag line is logged after 30 s.
struct OwnLookPin {
    Ptr file = 0;
    std::uint64_t sinceMs = 0;
    std::uint64_t lastLogMs = 0;
    bool diagLogged = false;
    std::uint32_t obj = 0;
    int group = 0;
    char name[40] = {};
};
OwnLookPin g_ownLookPin;
unsigned g_ownLookPinWaits = 0;

// Notes (after the file walk, outside the __try) that this load waits for / no longer waits for an own-held look-group file.
void NoteOwnLookPin(std::uint32_t objId, Ptr file, int group, const char* name, bool blocked) {
    OwnLookPin& pin = g_ownLookPin;
    const std::uint64_t now = GetTickCount64();
    if (!blocked) {
        if (pin.file != 0) {
            LogLine("spawn: object %#x's load goes on: our own body no longer holds look-group file %.40s (group %d), waited %llu ms",
                pin.obj, pin.name, pin.group, static_cast<unsigned long long>(now - pin.sinceMs));
            pin = OwnLookPin{};
        }
        return;
    }
    if (pin.file != file) {
        pin = OwnLookPin{};
        pin.file = file;
        pin.sinceMs = pin.lastLogMs = now;
        pin.obj = objId;
        pin.group = group;
        std::snprintf(pin.name, sizeof pin.name, "%s", name);
        ++g_ownLookPinWaits;
        if (kh2coop::file_release::ShouldLogGuard(g_ownLookPinWaits))
            LogLine("spawn: object %#x's load waits: our own body holds look-group file %.40s (group %d); moving it would leave the body's "
                "model pointer stale (six12a P4 crash exe+0x1A86C5; wait #%u)", objId, name, group, g_ownLookPinWaits);
        return;
    }
    if (kh2coop::summon::PinWaitDiagDue(now - pin.sinceMs, pin.diagLogged)) {
        pin.diagLogged = true;
        LogLine("spawn: object %#x's load has waited %llu s for our own body's look-group file %.40s (group %d): the wait has no give-up "
            "on purpose", objId, static_cast<unsigned long long>((now - pin.sinceMs) / 1000), pin.name, pin.group);
    }
}

const char* BlockingFileWalk(std::uint32_t objId, int* groupOut, int askGroup) {
    if (!g_sw.entryBytes) return nullptr;
    const char* found = nullptr;
    bool ownLookWait = false;
    Ptr ownLookFile = 0;
    __try {
        const Ptr entry = Game<EntryFn>(rva::kObjectEntry)(objId);
        const unsigned type = entry != 0 ? Read<std::uint8_t>(entry + 4) : 0u;
        if (entry == 0 || type >= kTypeCount) return nullptr;
        const bool bit30 = (objId & 0x40000000u) != 0;
        if (bit30 && ((kRelocatingTypes >> type) & 1u) == 0) return nullptr;
        const int floorGroup = kh2coop::summon::StandInFloor(askGroup, ReadExe<std::int32_t>(rva::TypeGroups + type * 4));

        Ptr file = ReadExe<Ptr>(rva::FileListHead);
        for (int left = kFileWalkLimit; file != 0 && left > 0; --left) {
            const int fileGroup = Read<std::int32_t>(file + FileAt::Group);
            const unsigned users = Read<std::uint8_t>(file + FileAt::Users);
            if (fileGroup > floorGroup && fileGroup < kGroupCeiling && users != 0) {
                const bool lookGroup = FormSkinFollowsGroup(fileGroup);
                bool ownHolds = false;
                if (lookGroup) {
                    Ptr holder = 0;
                    ownHolds = FormLookOwnHoldsFile(file, &holder);
                }
                if (kh2coop::summon::LoadBlockedByFile(floorGroup, fileGroup, users, lookGroup, ownHolds)) {
                    *groupOut = fileGroup;
                    found = reinterpret_cast<const char*>(file + FileAt::Name);
                    ownLookWait = lookGroup;
                    ownLookFile = file;
                    break;
                }
            }
            file = ResolveHandle(Read<std::uint32_t>(file + FileAt::Next));
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *groupOut = 0;
        return "(the file list could not be read)";
    }
    if (ownLookWait) NoteOwnLookPin(objId, ownLookFile, *groupOut, found, true);
    else if (g_ownLookPin.file != 0 && g_ownLookPin.obj == objId && found == nullptr) NoteOwnLookPin(objId, 0, 0, "", false);
    return found;
}

// The verdict for one object and ask group cannot change within one spawn task run, so the file list is walked once
// per tick, not once per waiting enemy (KH2COOP_SPAWN_WAIT_DIAG=0 walks on every call). NoteOwnLookPin, the walk's
// side effect, is idempotent within a tick.
kh2coop::spawn_wait::VerdictCache g_verdictCache;
unsigned g_walksSaved = 0;
const char* BlockingFile(std::uint32_t objId, int* groupOut, int askGroup = -1) {
    if (!g_sw.waitDiag) return BlockingFileWalk(objId, groupOut, askGroup);
    g_verdictCache.BeginTick(g_tick);
    const char* cachedName = nullptr;
    int cachedGroup = 0;
    if (g_verdictCache.Lookup(objId, askGroup, &cachedGroup, &cachedName)) {
        *groupOut = cachedGroup;
        ++g_walksSaved;
        return cachedName;
    }
    const char* name = BlockingFileWalk(objId, groupOut, askGroup);
    g_verdictCache.Store(objId, askGroup, name != nullptr ? *groupOut : 0, name);
    return name;
}

// How many host enemies wait on each object's files: one line per object (first after 2 s, then every 10 s).
kh2coop::spawn_wait::WaitBook g_waitBook;
unsigned g_waitLines = 0;
// Only a load really held (HeldLoadIndex >= 0) is blamed on our form or summon; any other wait is "a load under way".
int HeldLoadIndex(std::uint32_t objId);
const char* WaitHolderName(std::uint32_t objId) {
    if (HeldLoadIndex(objId) < 0) return "a load under way";
    kh2coop::spawn_hold::Facts facts;
    __try {
        facts.summonState = ReadExe<std::uint32_t>(rva::kSummonState);
        facts.form = ReadExe<std::uint8_t>(rva::kForm);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return "unknown (the state could not be read)";
    }
    return kh2coop::spawn_hold::HolderName(kh2coop::spawn_hold::ClassifyHolder(facts));
}

// The game re-lays the Drive area when our Drive Form starts and ends (drop(5000) from exe+0x40D108 about 0.5 s after
// the start, from exe+0x3E772E at the end), and likewise for our summon (start exe+0x3DE715, party reload about 0.1 s
// after the state reads 0). A load sent then can crash the loader (exe+0x3A62C4), so none goes out for 1.5 s after
// either changes; wall-clock time, so a stall only lengthens it (summon_sync.cpp DriveAreaOurs uses the same window).
constexpr std::uint64_t kOwnFormSettleMs = kh2coop::summon::kFormSettleMs;
std::uint8_t g_ownFormSeen = 0;
std::uint32_t g_ownSummonSeen = 0;
bool g_ownAreaNoted = false;  // the first tick only notes the state (a session starting in a form is no change)
std::uint64_t g_ownFormChangedMs = 0;
const char* g_ownAreaChange = "";
std::uint64_t g_settleLoggedAt = 0;
// The last NeedFiles call sent nothing and its object has no request yet (held, settling, or another load under way).
// SpawnShareNeedFiles returns 3 then, so a summon stand-in looks at the room again before it goes out.
bool g_needNotSent = false;
std::uint32_t g_gateLoggedObj = 0;

void NoteOwnForm() {
    const std::uint8_t form = ReadExe<std::uint8_t>(rva::kForm);
    const std::uint32_t summon = ReadExe<std::uint32_t>(rva::kSummonState);
    const bool formChanged = form != g_ownFormSeen;
    const bool summonChanged = summon != g_ownSummonSeen;
    g_ownFormSeen = form;
    g_ownSummonSeen = summon;
    if (!g_ownAreaNoted) {
        g_ownAreaNoted = true;
        return;
    }
    if (!formChanged && !summonChanged) return;
    g_ownFormChangedMs = GetTickCount64();
    g_ownAreaChange = formChanged ? "our Drive Form" : "our summon";
}

// Milliseconds since our form or summon changed while that is under kOwnFormSettleMs, else -1.
long long OwnFormSettlingMs() {
    if (g_ownFormChangedMs == 0) return -1;
    const std::uint64_t since = GetTickCount64() - g_ownFormChangedMs;
    return since < kOwnFormSettleMs ? static_cast<long long>(since) : -1;
}

// Index of the (last) pending load for this object, or -1.
int PendingLoadIndex(std::uint32_t objId) {
    for (int i = g_room.loadingN - 1; i >= 0; --i) {
        if (g_room.loading[i].obj == objId) return i;
    }
    return -1;
}

int HeldLoadIndex(std::uint32_t objId) {
    for (int i = 0; i < g_room.heldN; ++i) {
        if (g_room.held[i].obj == objId) return i;
    }
    return -1;
}

// Log only: every 30 s per held object, names the file, its user count and the holder, and notes once when the holder
// is a Limit object that outlived its end flag (a stuck one keeps its BAR's user count at 1). It never releases the
// file or touches the Limit object, which keeps raw pointers into the BAR; the file is walked only when a line is due.
limit_run::EndTracker g_holdLimitEnd;
void NoteLongHold(HeldLoad& held, std::uint32_t objId) {
    if (!g_sw.holdDiag) return;
    const std::uint64_t now = GetTickCount64();
    const std::uint64_t heldMs = now >= held.sinceMs ? now - held.sinceMs : 0;
    limit_run::Verdict verdict = limit_run::Verdict::Inactive;
    Ptr limit = 0;
    __try {
        limit = ReadExe<Ptr>(rva::kCurrentLimit);
        verdict = limit_run::OwnLimitVerdict(limit, limit ? Read<std::uint32_t>(limit + 0x54) : 0, true, now, g_holdLimitEnd);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ++g_tally.longHoldLogs;  // a faulted read is counted, never silent
        limit = 0;
    }
    const bool endOutlived = verdict == limit_run::Verdict::Outlived;
    const bool diagDue = kh2coop::spawn_hold::DiagDue(heldMs, held.lastDiagMs);
    if (!diagDue && (held.staleNoted || heldMs < kh2coop::spawn_hold::kFirstDiagMs || !endOutlived)) return;

    int group = 0;
    const char* name = BlockingFile(objId, &group, -1);
    if (name == nullptr) return;  // the file was freed this very frame: the hold ends on its own
    kh2coop::spawn_hold::Facts facts;
    unsigned users = 0;
    __try {
        const Ptr file = reinterpret_cast<Ptr>(name) - FileAt::Name;
        users = Read<std::uint8_t>(file + FileAt::Users);
        facts.filePlace = Read<Ptr>(file + FileAt::Place);
        facts.limitObject = limit;
        if (limit) {
            const std::uint32_t handle = Read<std::uint32_t>(limit + 4);
            facts.limitHandlePlace = handle ? ResolveHandle(handle) : 0;
        }
        facts.summonState = ReadExe<std::uint32_t>(rva::kSummonState);
        facts.form = ReadExe<std::uint8_t>(rva::kForm);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ++g_tally.longHoldLogs;
        return;
    }
    const auto holder = kh2coop::spawn_hold::ClassifyHolder(facts);
    if (diagDue) {
        held.lastDiagMs = heldMs;
        if (++g_tally.longHoldLogs <= 200) {
            const std::uint64_t endSeen = g_holdLimitEnd.endSeenMs.load(std::memory_order_relaxed);
            LogLine("spawn: object %#x still waits %llu s: file %.40s (group %d, users %u) is held by %s%s (log only)",
                objId, static_cast<unsigned long long>(heldMs / 1000), name, group, users,
                kh2coop::spawn_hold::HolderName(holder),
                holder == kh2coop::spawn_hold::Holder::LimitObject && endSeen != 0 && now >= endSeen
                    ? (endOutlived ? "; its end flag has been up for over 3 s" : "; its end flag is up") : "");
        }
    }
    if (kh2coop::spawn_hold::StaleLimitNoteDue(holder, endOutlived, heldMs, held.staleNoted)) {
        held.staleNoted = true;
        ++g_tally.staleLimitHolds;
        const std::uint64_t endSeen = g_holdLimitEnd.endSeenMs.load(std::memory_order_relaxed);
        LogLine("spawn: object %#x waits for %.40s, held only by the Limit object %p that outlived its end flag by %llu ms: the wait "
                "stays (releasing it would move the file under the object's pointers); the object stays stuck (total %u)",
            objId, name, reinterpret_cast<void*>(limit),
            static_cast<unsigned long long>(endSeen != 0 && now >= endSeen ? now - endSeen : 0), g_tally.staleLimitHolds);
    }
}

// Every hold over 2 s gets a line naming its object, whoever asked (summon stand-in, Limit object, look load), then
// one every 10 s. Host enemies (kind nullptr) are reported by CreateUnmatched instead.
void NoteHoldWait(HeldLoad& held, std::uint32_t objId, const char* kind) {
    if (kind == nullptr || !g_sw.waitDiag) return;
    const std::uint64_t now = GetTickCount64();
    const std::uint64_t heldMs = now >= held.sinceMs ? now - held.sinceMs : 0;
    if (!kh2coop::spawn_wait::LineDue(heldMs, held.lastWaitLineMs, held.haveWaitLine)) return;
    held.haveWaitLine = true;
    held.lastWaitLineMs = heldMs;
    if (++g_waitLines > 300) return;
    LogLine("spawn: object %#x (%s) waits for its files for %llu s: held by %s (the wait has no give-up on purpose)",
        objId, kind, static_cast<unsigned long long>(heldMs / 1000), WaitHolderName(objId));
}

// The host's game can know an object that ours has no row for (another mod's object table; the beta lacks some of the full
// version's). The game's file check and its factory read the row without a test, so such an object is never handed to them.
bool ObjectUnknownHere(std::uint32_t objId) {
    if (!g_sw.rowBytes || Game<EntryFn>(rva::kObjectEntry)(objId) != 0) return false;
    static std::uint32_t said[16];
    static int saidN = 0;
    for (int i = 0; i < saidN; ++i) {
        if (said[i] == objId) return true;
    }
    if (saidN < 16) {
        said[saidN++] = objId;
        LogLine("spawn: this game has no object %#x: we play on without it", objId);
    }
    return true;
}

// Makes sure an object's files are loaded or on their way. Waiting: ask again next frame. Late: the allowed
// wait is over. NoRow: never coming.
// kind names the caller in a long hold's wait line; nullptr = host enemies, whose line CreateUnmatched writes.
FileWaitState NeedFiles(std::uint32_t objId, std::uint64_t graceFrames, int askGroup = -1, const char* kind = "a load") {
    g_needNotSent = false;
    if (ObjectUnknownHere(objId)) return FileWaitState::NoRow;
    if (!g_sw.loadBytes || Game<LoadedFn>(rva::ObjectLoaded)(objId, 0)) return FileWaitState::Ready;

    const int pending = PendingLoadIndex(objId);
    if (pending >= 0) {
        LoadRequest& request = g_room.loading[pending];
        const std::uint64_t elapsed = g_tick - request.stamp;
        if (elapsed < graceFrames) return FileWaitState::Waiting;
        if (!request.late) {
            request.late = true;
            LogLine("spawn: object %#x's files still aren't all loaded after %llu frames", objId,
                static_cast<unsigned long long>(elapsed));
        }
        return FileWaitState::Late;
    }

    if (g_room.loadingN >= kCapLoading) return FileWaitState::Late;

    const int heldAt = HeldLoadIndex(objId);
    int culpritGroup = 0;
    const char* culprit = BlockingFile(objId, &culpritGroup, askGroup);
    if (culprit != nullptr) {
        if (heldAt < 0 && g_room.heldN < kCapHeld) {
            g_room.held[g_room.heldN++] = {g_tick, objId, GetTickCount64(), 0, false};
            if (++g_tally.holdLogs <= 40)
                LogLine("spawn: object %#x's files would move %.40s (group %d, in use): they wait until it's free",
                    objId, culprit, culpritGroup);
        }
        if (heldAt >= 0) {
            NoteLongHold(g_room.held[heldAt], objId);
            NoteHoldWait(g_room.held[heldAt], objId, kind);
        }
        else if (heldAt < 0 && g_room.heldN >= kCapHeld && ++g_tally.holdListFull <= 3)
            LogLine("spawn: object %#x's files would move %.40s (group %d, in use) but the hold list is full (%d): it waits untracked",
                objId, culprit, culpritGroup, kCapHeld);
        g_needNotSent = true;
        return FileWaitState::Waiting;
    }
    const long long settling = OwnFormSettlingMs();
    if (settling >= 0) {
        if (g_settleLoggedAt != g_ownFormChangedMs) {  // once per change, whichever object asks first
            g_settleLoggedAt = g_ownFormChangedMs;
            if (++g_tally.settleLogs <= 40)
                LogLine("spawn: object %#x's files wait: %s changed %lld ms ago and the game lays the Drive area out again "
                    "then", objId, g_ownAreaChange, settling);
        }
        g_needNotSent = true;
        return FileWaitState::Waiting;
    }
    // One mod load at a time (form_look.cpp ModLoadGateOpen): two sent in one tick crashed the loader (exe+0x3A62C4).
    // Checked before a held load is let go, so its "loading them now" line marks when it really goes out.
    if (!ModLoadGateOpen()) {
        if (g_gateLoggedObj != objId) {
            g_gateLoggedObj = objId;
            if (++g_tally.gateLogs <= 40)
                LogLine("spawn: object %#x's files wait: the loader is busy or another file load just went out",
                    objId);
        }
        g_needNotSent = true;
        return FileWaitState::Waiting;
    }
    if (heldAt >= 0) {
        if (g_tally.holdLogs <= 40)
            LogLine("spawn: object %#x's files waited %llu frames for the files in their way; loading them now", objId,
                static_cast<unsigned long long>(g_tick - g_room.held[heldAt].stamp));
        g_room.held[heldAt] = g_room.held[--g_room.heldN];
    }

    g_room.loading[g_room.loadingN++] = {g_tick, objId, false};
    Game<PreloadFn>(rva::ObjectPreload)(objId, askGroup, 0x1E);  // (-1 = the object's type group; FUN_1403e0660's second argument is the group)
    Game<FilePassFn>(rva::kStartLoads)(0);
    ModLoadSent();
    if (g_gateLoggedObj == objId) g_gateLoggedObj = 0;
    if (++g_tally.loads <= 60) {
        if (askGroup != -1)  // a friend's stand-in kept in our Drive Form asks above the files in use
            LogLine("spawn: object %#x's files aren't loaded here: loading them in group %d (above the Drive area's files in use)",
                objId, askGroup);
        else
            LogLine("spawn: object %#x's files aren't loaded here: loading them", objId);
    }
    return FileWaitState::Waiting;
}

// Removes the pending load requests for an object (a repeated test command starts afresh). Entries are
// removed by moving the last one into the hole, and the moved entry is not looked at again this pass.
void DropPendingLoads(std::uint32_t objId) {
    int total = g_room.loadingN;
    int i = 0;
    while (i < total) {
        if (g_room.loading[i].obj == objId) g_room.loading[i] = g_room.loading[--total];
        ++i;
    }
    g_room.loadingN = total;
}

// ============================================================================================================
// Friend side: bring in what the host has
// ============================================================================================================

constexpr std::uint64_t kRetryAfter = 300;
constexpr int kTriesPerTick = 4;

SpawnedSerial* SpawnedEntry(std::uint16_t serial) {
    for (int i = 0; i < g_room.spawnedN; ++i) {
        if (g_room.spawned[i].hostSerial == serial) return &g_room.spawned[i];
    }
    return nullptr;
}

// Finds our own copy of the host's spawn record among the enemy groups. groupEntry is the low byte of the host's group
// number: the same serial and object in another group is not the one (kGroupEntryUnknown = any group does).
bool LocateRecord(std::uint16_t serial, std::uint32_t objId, std::uint8_t groupEntry, Ptr* groupOut, Ptr* recordOut) {
    const GroupSlot* slots = GroupSlots();
    const std::uint32_t limit = GroupSlotLimit();
    for (std::uint32_t i = 0; i < limit; ++i) {
        if (slots[i].flags & 1) continue;
        const Ptr group = slots[i].group;
        const Ptr desc = group != 0 ? DescOf(group) : 0;
        if (desc == 0 || Read<std::uint8_t>(desc + DescAt::Kind) != kKindEnemy) continue;
        const unsigned recordCount = Read<std::uint16_t>(desc + DescAt::Records);
        for (unsigned k = 0; k < recordCount && k < kRecordsMax; ++k) {
            const Ptr record = desc + DescAt::FirstRecord + k * kRecordStride;
            if (kh2coop::entity_id::RecordIdMatches(Read<std::uint32_t>(record + RecordAt::Object), Read<std::uint16_t>(record + RecordAt::Serial),
                    static_cast<std::uint8_t>(GroupNumber(group) & 0xFFu), objId, serial, groupEntry)) {
                *groupOut = group;
                *recordOut = record;
                return true;
            }
        }
    }
    return false;
}

// Test only (KH2COOP_SPAWN_TRACE=1, default off): why can LocateRecord not find the host's serials? Prints every slot
// of the group table (read-only) and, for each host object in `list`, where in the table a record with its serial
// really is. Everything is read inside one structured-exception guard; a fault ends the dump with one line. No C++
// objects in here (a __try rule), and the caller prints nothing else.
void TraceSpawnTableBody(const HostEnemy* list, int total) {
    const GroupSlot* slots = GroupSlots();
    const std::uint32_t limit = GroupSlotLimit();
    LogLine("spawn trace: room %02X/%02X, %u slots in the group table, %d host objects with a serial (host list)",
        static_cast<unsigned>(WorldNow()), static_cast<unsigned>(RoomNow()), limit, total);
    for (std::uint32_t i = 0; i < limit; ++i) {
        const GroupSlot* slot = slots + i;
        if (slot->flags & 1) {
            LogLine("spawn trace: slot %u %.4s slot-flags 0x%X (unused)", i, slot->name, slot->flags);
            continue;
        }
        const Ptr group = slot->group;
        const Ptr desc = group != 0 ? DescOf(group) : 0;
        if (desc == 0) {
            LogLine("spawn trace: slot %u %.4s slot-flags 0x%X group %p, no descriptor", i, slot->name, slot->flags,
                reinterpret_cast<void*>(group));
            continue;
        }
        const unsigned kind = Read<std::uint8_t>(desc + DescAt::Kind);
        const unsigned count = Read<std::uint16_t>(desc + DescAt::Records);
        const unsigned shown = count < kRecordsMax ? count : kRecordsMax;
        unsigned first = 0, last = 0, lowest = 0xFFFFu, highest = 0;
        for (unsigned k = 0; k < shown; ++k) {
            const unsigned serial = Read<std::uint16_t>(desc + DescAt::FirstRecord + k * kRecordStride + RecordAt::Serial);
            if (k == 0) first = serial;
            last = serial;
            if (serial < lowest) lowest = serial;
            if (serial > highest) highest = serial;
        }
        LogLine("spawn trace: slot %u %.4s slot-flags 0x%X group id %u kind %u group-flags 0x%X records %u (cap %u) serial first %u last %u min %u max %u",
            i, slot->name, slot->flags, GroupNumber(group), kind, Read<std::uint32_t>(group + GroupAt::Flags), count,
            static_cast<unsigned>(kRecordsMax), first, last, count ? lowest : 0u, highest);
        if (count > kRecordsMax)
            LogLine("spawn trace: slot %u %.4s has %u records, only the first %u are read (the rest are not dumped)", i, slot->name, count, static_cast<unsigned>(kRecordsMax));
    }
    const int shownHosts = total < 32 ? total : 32;
    for (int h = 0; h < shownHosts; ++h) {
        const unsigned serial = list[h].serial;
        bool found = false;
        for (std::uint32_t i = 0; i < limit; ++i) {
            const GroupSlot* slot = slots + i;
            if (slot->flags & 1 || slot->group == 0) continue;
            const Ptr desc = DescOf(slot->group);
            if (desc == 0) continue;
            const unsigned count = Read<std::uint16_t>(desc + DescAt::Records);
            const unsigned shown = count < kRecordsMax ? count : kRecordsMax;
            for (unsigned k = 0; k < shown; ++k) {
                const Ptr record = desc + DescAt::FirstRecord + k * kRecordStride;
                if (Read<std::uint16_t>(record + RecordAt::Serial) != serial) continue;
                found = true;
                LogLine("spawn trace: host serial %u (object %#x) -> slot %u group id %u kind %u record index %u object %#x (lookup would %s)",
                    serial, list[h].objId, i, GroupNumber(slot->group), static_cast<unsigned>(Read<std::uint8_t>(desc + DescAt::Kind)), k,
                    Read<std::uint32_t>(record + RecordAt::Object),
                    (Read<std::uint8_t>(desc + DescAt::Kind) == kKindEnemy && k < kRecordsMax &&
                     Read<std::uint32_t>(record + RecordAt::Object) == list[h].objId) ? "find it" : "miss it");
            }
        }
        if (!found)
            LogLine("spawn trace: host serial %u (object %#x) -> no record with that serial in any slot (all kinds, all indexes)", serial,
                list[h].objId);
    }
    if (total > shownHosts)
        LogLine("spawn trace: host list has %d objects with a serial, only the first %d are listed above", total, shownHosts);
}

void TraceSpawnTable(const HostEnemy* list, int total) {
    __try {
        TraceSpawnTableBody(list, total);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("spawn trace: faulted while reading the group table (stopped)");
    }
}

// Slot in the made-object list for this net id (the last match), or null.
MadeObject* MadeEntry(std::uint16_t netId) {
    MadeObject* found = nullptr;
    for (int i = 0; i < g_room.madeN; ++i) {
        if (g_room.made[i].net == netId) found = &g_room.made[i];
    }
    return found;
}

// Gets a slot for a new made object: a free one, else one of an enemy the host no longer has, else the oldest if it is past its
// retry time, else null.
MadeObject* ClaimMadeSlot() {
    if (g_room.madeN < kCapMade) return &g_room.made[g_room.madeN++];
    MadeObject* const gone = &g_room.made[entity_id::PlaceToGiveUp(g_room.madeN, [](int i) { return HostWorldListsMade(g_room.made[i].net); })];
    if (!HostWorldListsMade(gone->net)) return gone;
    MadeObject* oldest = &g_room.made[0];
    for (int i = 1; i < g_room.madeN; ++i) {
        if (g_room.made[i].stamp < oldest->stamp) oldest = &g_room.made[i];
    }
    if (g_tick - oldest->stamp < kRetryAfter) return nullptr;
    return oldest;
}

// Host objects that no spawn record accounts for are created with the game's factory as soon as their files
// are in. `tries` is how many spawns this tick already used up.
void CreateUnmatched(int tries) {
    g_step.what = "host unmatched";
    HostEnemy unmatched[64];
    const int total = HostWorldHostUnmatched(unmatched, 64);
    if (g_room.resetWaitBook) {
        g_room.resetWaitBook = false;
        g_waitBook = kh2coop::spawn_wait::WaitBook{};
    }
    g_waitBook.BeginTick(g_tick);
    for (int i = 0; i < total && tries < kTriesPerTick; ++i) {
        const HostEnemy& host = unmatched[i];

        MadeObject* slot = MadeEntry(host.id.serial);
        if (slot != nullptr && g_tick - slot->stamp < kh2coop::spawn_wait::WaitAfter(slot->refused, kRetryAfter)) continue;

        g_step.obj = host.objId;
        g_step.what = "object files";
        const FileWaitState files = NeedFiles(host.objId, 180, -1, nullptr);
        if (files == FileWaitState::NoRow) continue;
        if (files == FileWaitState::Waiting) {
            if (g_sw.waitDiag) g_waitBook.Note(host.objId, GetTickCount64());
            continue;
        }

        if (slot == nullptr) {
            slot = ClaimMadeSlot();
            if (slot == nullptr) continue;
            slot->net = host.id.serial;
            slot->refused = false;
        }
        slot->stamp = g_tick;

        g_step.serial = 0;
        g_step.obj = host.objId;
        g_step.what = "make (game factory)";
        float at[4] = {host.pos[0], host.pos[1], host.pos[2], 1.0f};
        const Ptr actor = Game<FactoryFn>(rva::kFactory)(host.objId, at, host.angle);
        ++tries;
        const bool again = slot->refused && actor == 0;
        slot->refused = actor == 0;
        if (again) continue;   // told and counted once per object
        if (actor != 0) {
            ++g_tally.makes;
            HostWorldMadeFor(actor, host.id, host.arg);
        } else {
            ++g_tally.makeFails;
        }
        if (g_tally.makes + g_tally.makeFails <= 60)
            LogLine("spawn: the host's object #%u (object %#x, no spawn record) has no match here: %s at (%.0f, %.0f, %.0f), numbers %d %d",
                static_cast<unsigned>(host.id.serial), host.objId, actor ? "made" : "FAILED to make it",
                static_cast<double>(host.pos[0]), static_cast<double>(host.pos[1]), static_cast<double>(host.pos[2]), host.arg[0], host.arg[1]);
    }
    if (g_sw.waitDiag) {
        kh2coop::spawn_wait::WaitLine lines[4];
        const int due = g_waitBook.EndTick(GetTickCount64(), lines, 4);
        for (int k = 0; k < due; ++k) {
            if (++g_waitLines > 300) break;  // bounded: the book's own rate is 1 per object per 10 s
            LogLine("spawn: %u host enemies of object %#x wait for its files for %llu s: held by %s; they show on this game the moment the "
                    "files are in (the wait has no give-up on purpose; %s; file walks saved %u)",
                lines[k].count, lines[k].obj, static_cast<unsigned long long>(lines[k].waitedMs / 1000), WaitHolderName(lines[k].obj),
                HeldLoadIndex(lines[k].obj) >= 0 ? "held" : "load under way", g_walksSaved);
        }
    }
}

void FriendSpawnsHostEnemies() {
    g_step.what = "context";
    if (HostWorldHostPresent() == false) return;
    SyncEpoch();
    // A host's boss holds our Sora: its script makes objects in that very state (the Twilight Thorn's orb), so those are
    // made here too. The enemy groups wait for the let go.
    const bool blocked = SpawnBlockReason() != nullptr;
    if (blocked && !(GrabShareOurSoraHeld() && RoomIsLive() && WorldNow() != 0xFF) && !BannerRuns()) return;

    g_step.what = "host list";
    HostEnemy hostList[64];
    const int total = blocked ? 0 : HostWorldHostEnemies(hostList, 64);
    int tries = 0;
    for (int i = 0; i < total && tries < kTriesPerTick; ++i) {
        const HostEnemy& host = hostList[i];
        SpawnedSerial* entry = SpawnedEntry(host.serial);
        if (entry != nullptr && !kh2coop::spawn_wait::MayMake(g_tick - entry->stamp,
                kh2coop::spawn_wait::WaitAfter(entry->refused, kRetryAfter), entry->hostNet, host.netKey)) continue;

        g_step.serial = host.serial;
        g_step.obj = host.objId;
        g_step.what = "find by serial";
        if (Game<FindBySerialFn>(rva::kFindBySerial)(host.serial) != 0) continue;

        if (entry == nullptr) {
            if (g_room.spawnedN >= kCapSpawned) continue;
            entry = &g_room.spawned[g_room.spawnedN++];
            entry->hostSerial = host.serial;
            entry->refused = false;
        } else if (entry->hostNet != host.netKey) {
            entry->refused = false;
        }
        entry->stamp = g_tick;
        entry->hostNet = host.netKey;

        g_step.what = "find record";
        Ptr group = 0;
        Ptr record = 0;
        if (!LocateRecord(host.serial, host.objId, host.id.groupEntry, &group, &record)) {
            if (g_sw.trace && !g_room.traceDone) {
                g_room.traceDone = true;
                g_step.what = "spawn trace";
                TraceSpawnTable(hostList, total);
            }
            if (g_tally.noRecord < 20)
                LogLine("spawn: the host has an enemy with serial %u (object %#x) that isn't in our enemy groups; left to world sync",
                    static_cast<unsigned>(host.serial), host.objId);
            ++g_tally.noRecord;
            continue;
        }

        float at[4] = {host.pos[0], host.pos[1], host.pos[2], 0.0f};
        g_step.what = "spawn at (game)";
        const Ptr created = Game<SpawnEntityFn>(rva::SpawnEntityAt)(record, group, at);
        ++tries;
        const bool again = entry->refused && created == 0;
        entry->refused = created == 0;
        if (again) continue;   // told once per enemy, not twice a second
        ++g_tally.spawns;
        LogLine("spawn: host enemy serial %u (group id %u) %s at (%.0f, %.0f, %.0f)", static_cast<unsigned>(host.serial),
            GroupNumber(group), created ? "spawned here" : "refused here (the room is full): asked again until it fits",
            static_cast<double>(host.pos[0]), static_cast<double>(host.pos[1]), static_cast<double>(host.pos[2]));
    }
    if (g_sw.factoryActive) CreateUnmatched(tries);
}

// ============================================================================================================
// Test commands (test sessions only)
// ============================================================================================================

const char* ModelName(Ptr actor) {
    const Ptr row = actor != 0 ? Read<Ptr>(actor + ActorAt::Model) : 0;
    return IsObjectEntry(row) ? reinterpret_cast<const char*>(row + 8) : "?";
}

// Describes a pointer for the body test's log.
const char* DescribePointer(Ptr value, Ptr newBody, char* out, std::size_t outSize) {
    if (value == 0) return "0";
    if (value == newBody) return "THE NEW BODY";
    if (value == ReadExe<Ptr>(rva::kListHead) && value == g_watchedBefore[1]) return "our Sora";
    if (value == ProxyCloneActor()) return "the copy";
    std::snprintf(out, outSize, "exe+0x%llX (%.24s)", static_cast<unsigned long long>(value - GameBase()),
                  ModelName(value));
    return out;
}

// Body test, part 1: look at the motions of a freshly made cutscene body.
void BodyProbeMotions() {
    g_bench.bodyMotionAt = 0;
    const Ptr body = g_bench.bodyActor;
    const Ptr controller = body + ActorAt::MotionCtl;  // embedded in the actor itself
    const auto motionFind = Game<MotionFindFn>(rva::kFindMotion);
    const int m0 = motionFind(controller, 0);
    const int m1 = motionFind(controller, 1);
    const int m4 = motionFind(controller, 4);
    LogLine("body test: motions on %.24s (motion controller +0x158): 0 -> %d, 1 -> %d, 4 -> %d; playing 0",
        ModelName(body), m0, m1, m4);
    Game<MotionSetFn>(rva::MotionSet)(controller, 0, 0.0f, 0.0f);
    LogLine("body test: motion now %d", Read<std::int32_t>(body + ActorAt::Motion));
}

// Body test, part 2: what the new body did to the game's globals.
void BodyReport() {
    g_bench.bodyReportAt = 0;
    const Ptr body = g_bench.bodyActor;
    LogLine("body test: 2 s later: the new body %.24s at (%.0f, %.0f, %.0f), motion %d, team %u, +0x120 0x%08X",
        ModelName(body), static_cast<double>(Read<float>(body + ActorAt::Pos)),
        static_cast<double>(Read<float>(body + ActorAt::Pos + 4)),
        static_cast<double>(Read<float>(body + ActorAt::Pos + 8)), Read<std::int32_t>(body + ActorAt::Motion),
        Read<std::uint32_t>(body + ActorAt::Team), Read<std::uint32_t>(body + ActorAt::State));
    for (int i = 0; i < kWatchedN; ++i) {
        char nowText[64], thenText[64];
        const Ptr nowValue = ReadExe<Ptr>(kWatched[i].offset);
        LogLine("body test:   %s = %s (before the body: %s)", kWatched[i].label,
            DescribePointer(nowValue, body, nowText, sizeof nowText),
            DescribePointer(g_watchedBefore[i], body, thenText, sizeof thenText));
    }
}

// Body test, part 3: take the pending request and make the body.
void BodyMake() {
    const std::uint32_t request = g_bench.bodyObj - 1;
    const std::uint32_t objId = request & 0xFFFF;
    const bool putBack = ((request >> 16) & 1) != 0;
    const bool asScene = ((request >> 17) & 1) != 0;
    const bool besideOurs = ((request >> 18) & 1) != 0;
    g_bench.bodyObj = 0;

    Ptr anchor = besideOurs ? 0 : ProxyCloneActor();
    if (anchor == 0) anchor = ReadExe<Ptr>(rva::kListHead);
    if (anchor == 0) return;

    for (int i = 0; i < kWatchedN; ++i) g_watchedBefore[i] = ReadExe<Ptr>(kWatched[i].offset);

    float at[4] = {Read<float>(anchor + ActorAt::Pos) + 150.0f, Read<float>(anchor + ActorAt::Pos + 4),
                   Read<float>(anchor + ActorAt::Pos + 8), 1.0f};
    LogLine("body test: making object %#x%s beside %s at (%.0f, %.0f, %.0f)%s", objId,
        asScene ? " as a cutscene actor" : "", anchor == ProxyCloneActor() ? "the copy" : "our Sora",
        static_cast<double>(at[0]), static_cast<double>(at[1]), static_cast<double>(at[2]),
        putBack ? ", pointers it takes set back" : "");

    const std::uint32_t factoryId = asScene ? (objId | 0x40000000u) : objId;
    const Ptr body = Game<FactoryFn>(rva::kFactory)(factoryId, at, 0.0f);
    g_bench.bodyActor = body;
    if (body == 0) {
        LogLine("body test: the factory made nothing");
        return;
    }
    const Ptr base = GameBase();
    LogLine("body test: made %.24s at exe+0x%llX (class exe+0x%llX, team %u, size class: next +0xA90 %p)",
        ModelName(body), static_cast<unsigned long long>(body - base),
        static_cast<unsigned long long>(Read<Ptr>(body) - base), Read<std::uint32_t>(body + ActorAt::Team),
        reinterpret_cast<void*>(Read<Ptr>(body + ActorAt::SizeClass)));

    for (int i = 0; i < kWatchedN; ++i) {
        const Ptr nowValue = ReadExe<Ptr>(kWatched[i].offset);
        if (nowValue == g_watchedBefore[i]) continue;
        char thenText[64], nowText[64];
        LogLine("body test:   %s changed: %s -> %s%s", kWatched[i].label,
            DescribePointer(g_watchedBefore[i], body, thenText, sizeof thenText),
            DescribePointer(nowValue, body, nowText, sizeof nowText), putBack ? " (set back)" : "");
        if (putBack) *reinterpret_cast<Ptr*>(base + kWatched[i].offset) = g_watchedBefore[i];
    }
    g_bench.bodyReportAt = g_tick + 120;
    if (asScene) g_bench.bodyMotionAt = g_tick + 60;
}

void BodyTestStep() {
    if (g_bench.bodyMotionAt != 0 && g_tick >= g_bench.bodyMotionAt) BodyProbeMotions();
    if (g_bench.bodyReportAt != 0 && g_tick >= g_bench.bodyReportAt) BodyReport();
    if (g_bench.bodyObj == 0) return;
    BodyMake();
}

// The factory's budget as the game holds it. A fault gives NaN (logged as "unreadable", never read as "full"), and a
// weight of -1 means the object's row could not be read.
void ReadBudgetNumbers(float* used, float* limit) {
    *used = *limit = std::numeric_limits<float>::quiet_NaN();
    __try {
        *used = *reinterpret_cast<const volatile float*>(GameBase() + rva::kBudgetUsed);
        *limit = *reinterpret_cast<const volatile float*>(GameBase() + rva::BudgetLimit);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *used = *limit = std::numeric_limits<float>::quiet_NaN();
    }
}

int FactoryWeightOf(std::uint32_t objId) {
    if (!g_sw.entryBytes) return -1;
    __try {
        const Ptr entry = Game<EntryFn>(rva::kObjectEntry)(objId);  // the game's own lookup, as the factory does (not a table walk)
        return entry != 0 ? static_cast<int>(Read<std::uint8_t>(entry + rva::ObjectWeightAt)) : -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

void SpawnTestStep() {
    const std::uint32_t objId = g_bench.spawnObj - 1;
    if (g_bench.spawnFresh) {
        g_bench.spawnFresh = false;
        g_bench.spawnStart = g_tick;
    }
    const Ptr sora = ReadExe<Ptr>(rva::kListHead);
    if (!RoomIsLive() || sora == 0) {
        if (g_tick - g_bench.spawnStart > 600) {
            LogLine("spawn test: object %#x: not in the field with our Sora for 10 s; nothing made", objId);
            g_bench.spawnObj = 0;
        }
        return;
    }
    SyncEpoch();
    if (g_bench.spawnReload) {
        g_bench.spawnReload = false;
        DropPendingLoads(objId);
    }
    const FileWaitState status = NeedFiles(objId, 600);
    if (status == FileWaitState::Waiting) return;
    g_bench.spawnObj = 0;
    if (status == FileWaitState::NoRow) {
        LogLine("spawn test: object %#x: not in this game's object table; nothing made", objId);
        return;
    }
    if (status == FileWaitState::Late) {
        LogLine("spawn test: object %#x: its files didn't load in 10 s; nothing made", objId);
        return;
    }
    if (g_bench.spawnPreload) {
        g_bench.spawnPreload = false;
        LogLine("spawn test: object %#x preloaded (%llu frames after the command); nothing made", objId,
            static_cast<unsigned long long>(g_tick - g_bench.spawnStart));
        return;
    }
    LogLine("spawn test: object %#x's files are in (%llu frames after the command); making %d in front of our Sora", objId,
        static_cast<unsigned long long>(g_tick - g_bench.spawnStart), g_bench.spawnCount);

    const float soraX = Read<float>(sora + ActorAt::Pos);
    const float soraY = Read<float>(sora + ActorAt::Pos + 4);
    const float soraZ = Read<float>(sora + ActorAt::Pos + 8);
    const float heading = Read<float>(sora + ActorAt::Angle);
    const float aheadX = std::sin(heading), aheadZ = std::cos(heading);
    const float sideX = std::cos(heading), sideZ = -std::sin(heading);
    const int count = g_bench.spawnCount;
    if (g_sw.budgetLog) {
        float used = 0.0f, limit = 0.0f;
        ReadBudgetNumbers(&used, &limit);
        const int weight = FactoryWeightOf(objId);
        LogLine("spawn test: factory budget before: used %.0f of %.0f, object %#x weighs %d, room for %d more",
            static_cast<double>(used), static_cast<double>(limit), objId, weight, kh2coop::budget_rules::Room(used, limit, weight));
    }
    for (int n = 0; n < count; ++n) {
        const float offset = (static_cast<float>(n) - (count - 1) * 0.5f) * 150.0f;
        float at[4] = {soraX + aheadX * 300.0f + sideX * offset, soraY, soraZ + aheadZ * 300.0f + sideZ * offset,
                       1.0f};
        const Ptr body = Game<FactoryFn>(rva::kFactory)(objId, at, heading + 3.14159265f);
        char failed[200] = "FAILED (the factory made nothing: budget full?)";
        if (!body && g_sw.budgetLog) {  // the numbers decide whether "budget full" is true
            float used = 0.0f, limit = 0.0f;
            ReadBudgetNumbers(&used, &limit);
            kh2coop::budget_rules::FormatFailure(failed, sizeof failed, used, limit, FactoryWeightOf(objId));
        }
        LogLine("spawn test: object %#x %d/%d: %s at (%.0f, %.0f, %.0f)%s%.24s", objId, n + 1, count,
            body ? "made" : failed, static_cast<double>(at[0]),
            static_cast<double>(at[1]), static_cast<double>(at[2]), body ? ", " : "", body ? ModelName(body) : "");
    }
}

}  // namespace

bool SpawnShareBattleTest() { return g_bench.battleHeld; }

namespace {

void BattleTestStep() {
    if (g_bench.battle >= 0) {
        if (!RoomIsLive()) return;
        const std::uint32_t was = ReadExe<std::uint32_t>(rva::kAntiInBattle);
        const bool wantOn = g_bench.battle == 1;
        if (wantOn) {
            if (was != 2) Game<ForceBattleFn>(rva::ForceBattle)();
        } else if (was == 2) {
            Game<SetBattleFn>(rva::SetBattle)(0);
        }
        g_bench.battleHeld = wantOn;
        LogLine("battle test: %s (state %u -> %u)", g_bench.battleHeld ? "forced on" : "off", was,
            ReadExe<std::uint32_t>(rva::kAntiInBattle));
        g_bench.battle = -1;
        return;
    }
    if (!g_bench.battleHeld) return;
    const std::uint32_t state = ReadExe<std::uint32_t>(rva::kAntiInBattle);
    if (state == 2) return;
    g_bench.battleHeld = false;
    LogLine("battle test: the game dropped the forced state (now %u, room %02X/%02X)", state,
        static_cast<unsigned>(WorldNow()), static_cast<unsigned>(RoomNow()));
}

__declspec(noinline) void FaultTestStep(int mode) {
    LogLine("fault test %d: a fault inside our __try on the game thread now", mode);
    __try {
        switch (mode) {
            case 1:
                Game<FaultLeafFn>(rva::FaultLeaf)(0x10);
                break;
            case 2:
                Game<FaultFramedFn>(rva::FaultFramed)(0x10, "fault");
                break;
            default: {
                const int value = *reinterpret_cast<volatile int*>(0x10);
                LogLine("fault test: the read gave %d (no fault?)", value);
                break;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("fault test %d: caught by our __except, the game goes on", mode);
    }
}

// faulttest 3: a fault in our own code that no __try takes. The game ends, and the crash logger (crash_log.cpp
// VehCrashFilter) has to report it; tools/test_own_fault_logged.py checks that.
__declspec(noinline) void FaultTestUnguarded() {
    LogLine("fault test 3: a fault in our own code with no __try around it, on the game thread now (the game ends)");
    const int value = *reinterpret_cast<volatile int*>(0x10);
    LogLine("fault test: the read gave %d (no fault?)", value);
}

void ProtectedBattleTest() {
    if (!FaultedIn(&BattleTestStep)) return;
    g_bench.battle = -1;
    g_bench.battleHeld = false;
    LogLine("battle test: exception");
}

void ProtectedSpawnTest() {
    if (!FaultedIn(&SpawnTestStep)) return;
    g_bench.spawnObj = 0;
    LogLine("spawn test: exception");
}

void ProtectedBodyTest() {
    if (!FaultedIn(&BodyTestStep)) return;
    g_bench.bodyReportAt = 0;
    g_bench.bodyMotionAt = 0;
    LogLine("body test: exception");
}

void MainStepByRole() {
    if (g_sw.host)
        HostStartsGroups();
    else
        FriendSpawnsHostEnemies();
}

void ProtectedMainStep() {
    if (!FaultedIn(&MainStepByRole)) return;
    static int reports = 0;
    if (reports++ < 20)
        LogLine("spawn sync: exception in the spawn task (step: %s, enemy serial %u object %#x, world %02X room %02X)",
            g_step.what, static_cast<unsigned>(g_step.serial), g_step.obj, static_cast<unsigned>(WorldNow()),
            static_cast<unsigned>(RoomNow()));
}

// ============================================================================================================
// Hooks
// ============================================================================================================

// Friend: in the 1000 Heartless and the Land of Dragons climb, a crowd object tops up its own crowd every frame
// through the actor factory, outside the groups GroupSpawnDetour holds, and fills the budget the host's copies need.
// Held, it gets 0 as when the budget is full (both callers handle that) and its "make room" removal is skipped (it
// could remove one of our copies). The hold lasts 5 s after the host's world was last here, to ride out packet stalls.
constexpr std::uint64_t kCrowdHoldGraceMs = 5000;
std::uint64_t g_crowdHostSeenMs = 0;
std::uint32_t g_crowdHostSeenEpoch = 0xFFFFFFFFu;
std::uint32_t g_crowdLoggedEpoch = 0xFFFFFFFFu;

// Notes on every spawn task run when the host's world was last here. Do not time it from the crowd's own calls: a full
// crowd stops calling and would get no grace when the host's packets pause.
void NoteCrowdHostPresence() {
    if (g_sw.host || !HostWorldHostPresent()) return;
    g_crowdHostSeenMs = GetTickCount64();
    g_crowdHostSeenEpoch = HostWorldEpoch();
}

// Holds only with the factory path on: without it (MAKE_UNMATCHED=0 or unexpected factory bytes) no copies are made
// and the friend would have no crowd at all.
bool CrowdHeldNow() {
    if (!g_sw.on || g_sw.host || !g_sw.crowdHold || !g_sw.factoryActive) return false;
    NoteCrowdHostPresence();
    if (g_crowdHostSeenEpoch != HostWorldEpoch() || GetTickCount64() - g_crowdHostSeenMs > kCrowdHoldGraceMs) return false;
    if (g_crowdLoggedEpoch != g_crowdHostSeenEpoch) {
        g_crowdLoggedEpoch = g_crowdHostSeenEpoch;
        LogLine("spawn: our own crowd spawner waits: the host's crowd comes over as copies");
    }
    return true;
}

void __fastcall CrowdMakeRoomDetour() {
    if (CrowdHeldNow()) {
        ++g_tally.crowdRoomHeld;
        return;
    }
    g_origCrowdMakeRoom();
}

void SpawnTaskDetour(void* a, void* b) {
    g_origSpawnTask(a, b);
    if (!g_sw.on) return;
    NoteOwnForm();
    NoteCrowdHostPresence();

    if (g_bench.fault >= 0) {
        const int mode = g_bench.fault;
        g_bench.fault = -1;
        if (mode == 3)
            FaultTestUnguarded();
        else
            FaultTestStep(mode);
    }

    SubstituteSpawnStep();
    BoardRideSpawnStep();
    SummonSyncSpawnStep();
    FormSkinSpawnStep();

    if (g_bench.battle >= 0 || g_bench.battleHeld) ProtectedBattleTest();
    if (g_bench.spawnObj != 0) ProtectedSpawnTest();
    if (g_bench.bodyObj || g_bench.bodyReportAt || g_bench.bodyMotionAt) ProtectedBodyTest();

    ++g_tick;
    g_step.what = g_sw.host ? "host triggers" : "";
    g_step.serial = 0;
    g_step.obj = 0;
    ProtectedMainStep();
}

// Friend: while the host is here, its game decides which groups start, so ours do nothing.
void GroupSpawnDetour(Ptr group) {
    if (g_sw.on && !g_sw.host && HostWorldHostPresent()) {
        ++g_tally.suppressed;
        SyncEpoch();
        if (NotLoggedYet(group))
            LogLine("spawn: our group id %u was triggered; the host's game spawns it instead", GroupNumber(group));
        return;
    }
    g_origGroupSpawn(group);
}

}  // namespace

// ============================================================================================================
// Exported functions
// ============================================================================================================

void SpawnShareInit(bool host) {
    if (SettingInt("KH2COOP_SPAWN_SYNC", 1) != 1) {
        LogLine("spawn sync: off (SPAWN_SYNC=0)");
        return;
    }
    g_sw.host = host;

    bool hooked = MemoryMatchesBytes(rva::kGroupTrigger, sig::kGroupTrigger, "kGroupTrigger") &&
                  MemoryMatchesBytes(rva::SpawnEntityAt, sig::SpawnEntityAt, "SpawnEntityAt") &&
                  MemoryMatchesBytes(rva::SpawnBlocked, sig::SpawnBlocked, "SpawnBlocked") &&
                  MemoryMatchesBytes(rva::ActorMayTrigger, sig::ActorMayTrigger, "ActorMayTrigger") &&
                  MemoryMatchesBytes(rva::kFindBySerial, sig::kFindBySerial, "kFindBySerial") &&
                  MemoryMatchesBytes(rva::DecodeHandle, sig::DecodeHandle, "DecodeHandle") &&
                  InstallHook(rva::SpawnTask, sig::SpawnTask, sizeof sig::SpawnTask,
                               reinterpret_cast<void*>(&SpawnTaskDetour), reinterpret_cast<void**>(&g_origSpawnTask),
                               "SpawnTask");
    if (hooked) {
        // Both roles get this hook; for the host it just passes the call through.
        hooked = InstallHook(rva::GroupSpawnEnemies, sig::GroupSpawnEnemies, sizeof sig::GroupSpawnEnemies,
                              reinterpret_cast<void*>(&GroupSpawnDetour),
                              reinterpret_cast<void**>(&g_origGroupSpawn), "GroupSpawnEnemies");
    }
    g_sw.on = hooked;
    g_sw.crowdHold = hooked && SettingInt("KH2COOP_HOLD_OWN_CROWD", 1) == 1 &&
                     InstallHook(rva::CrowdMakeRoom, sig::CrowdMakeRoom, sizeof sig::CrowdMakeRoom,
                                 reinterpret_cast<void*>(&CrowdMakeRoomDetour),
                                 reinterpret_cast<void**>(&g_origCrowdMakeRoom), "crowd make room (1000 Heartless)");

    g_sw.factoryBytes = MemoryMatchesBytes(rva::kFactory, sig::kFactory, "kFactory");
    g_sw.loadBytes = MemoryMatchesBytes(rva::ObjectPreload, sig::ObjectPreload, "ObjectPreload") &&
                     MemoryMatchesBytes(rva::ObjectLoaded, sig::ObjectLoaded, "ObjectLoaded") &&
                     MemoryMatchesBytes(rva::kStartLoads, sig::kStartLoads, "kStartLoads");
    g_sw.rowBytes = MemoryMatchesBytes(rva::kObjectEntry, sig::kObjectEntry, "kObjectEntry");
    g_sw.entryBytes = SettingInt("KH2COOP_LOAD_HOLD", 1) == 1 && g_sw.rowBytes;
    if (g_sw.loadBytes && g_sw.entryBytes)
        LogLine("spawn sync: a load outside a room change waits while it would move a file in use");
    g_sw.battleBytes = MemoryMatchesBytes(rva::ForceBattle, sig::ForceBattle, "ForceBattle") &&
                       MemoryMatchesBytes(rva::SetBattle, sig::SetBattle, "SetBattle");

    g_sw.factoryWanted = SettingInt("KH2COOP_MAKE_UNMATCHED", 1) == 1;
    g_sw.budgetLog = SettingInt("KH2COOP_BUDGET_LOG", 1) == 1;
    g_sw.holdDiag = SettingInt("KH2COOP_SPAWN_HOLD_DIAG", 1) == 1;
    g_sw.waitDiag = SettingInt("KH2COOP_SPAWN_WAIT_DIAG", 1) == 1;
    g_sw.trace = SettingInt("KH2COOP_SPAWN_TRACE", 0) == 1;
    if (g_sw.trace) LogLine("spawn sync: spawn trace ON (KH2COOP_SPAWN_TRACE=1, bench only)");

    SpawnShareSetRole(host);

    if (g_sw.factoryActive) LogLine("spawn sync: host objects with no spawn record and no match here are made here too");

    const char* summary = "on (friend: while the host is here, enemies come from the host's game)";
    if (host) summary = "on (host: the friend's position triggers our enemy groups too)";
    if (!hooked) summary = "OFF (hooks failed)";
    LogLine("spawn sync: %s", summary);
}

// The role changed (title screen, co-op toggled): record it, recompute what depends on it, restart the counters.
void SpawnShareSetRole(bool host) {
    if (!g_sw.on) return;
    g_sw.host = host;
    g_sw.factoryActive = !host && g_sw.factoryWanted && g_sw.factoryBytes;

    g_tick = 0;
    g_tally = Tally{};
    g_crowdHostSeenMs = 0;
    g_crowdHostSeenEpoch = 0xFFFFFFFFu;
    g_crowdLoggedEpoch = 0xFFFFFFFFu;
    g_room.epoch = 0xFFFFFFFFu;
    g_room.Clear();
    g_step = StepInfo{};
    g_blockedLogAt = 0;
}

void SpawnShareFrame() {
    static std::uint64_t lastReportTick = 0;
    if (!g_sw.on || g_tick == 0 || g_tick % 600 != 0) return;
    if (lastReportTick == g_tick) return;
    lastReportTick = g_tick;
    if (g_sw.host) {
        LogLine("spawn: groups triggered by the friend so far: %u", g_tally.friendTriggers);
        if (g_sw.budgetLog && RoomIsLive()) {  // the host's own budget, logged once per 10 s
            float used = 0.0f, limit = 0.0f;
            ReadBudgetNumbers(&used, &limit);
            LogLine("spawn: host actor budget used %.0f of %.0f (world %02X room %02X; the room's script sets the limit, 10000 when it sets none)",
                static_cast<double>(used), static_cast<double>(limit), static_cast<unsigned>(WorldNow()), static_cast<unsigned>(RoomNow()));
        }
    } else {
        LogLine("spawn: host enemies spawned here %u, own group spawns skipped %u, missing records %u, host objects made here %u (failed %u), "
            "own crowd makes held %u, crowd removals held %u",
            g_tally.spawns, g_tally.suppressed, g_tally.noRecord, g_tally.makes, g_tally.makeFails, g_tally.crowdMakesHeld,
            g_tally.crowdRoomHeld);
    }
}

bool SpawnShareHoldsCrowdMake(std::uintptr_t callSite) {
    if (callSite != rva::CrowdHeartlessMakeSite && callSite != rva::CrowdClimbMakeSite) return false;
    if (!CrowdHeldNow()) return false;
    ++g_tally.crowdMakesHeld;
    return true;
}

bool SpawnShareFactoryOk() { return g_sw.on && g_sw.factoryBytes; }

// The group (low byte of its number) whose records contain this spawn record, found by scanning the group table: an
// actor keeps its record at +0x9F0 and a controller at +0x9E8 with no known link to its group.
// kGroupEntryUnknown when no group holds it or a read faulted. The number matches across PCs because both run this
// same scan over the same room file.
static std::uint8_t GroupOfRecordBody(Ptr record) {
    const GroupSlot* slots = GroupSlots();
    const std::uint32_t limit = GroupSlotLimit();
    for (std::uint32_t i = 0; i < limit; ++i) {
        if (slots[i].flags & 1) continue;
        const Ptr group = slots[i].group;
        const Ptr desc = group != 0 ? DescOf(group) : 0;
        if (desc == 0) continue;
        const Ptr first = desc + DescAt::FirstRecord;
        unsigned count = Read<std::uint16_t>(desc + DescAt::Records);
        if (count > kRecordsMax) count = kRecordsMax;
        if (record >= first && record < first + static_cast<Ptr>(count) * kRecordStride && (record - first) % kRecordStride == 0)
            return static_cast<std::uint8_t>(GroupNumber(group) & 0xFFu);
    }
    return kh2coop::entity_id::kGroupEntryUnknown;
}

std::uint8_t SpawnShareGroupOfRecord(std::uintptr_t record) {
    if (record == 0) return kh2coop::entity_id::kGroupEntryUnknown;
    __try {
        return GroupOfRecordBody(record);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return kh2coop::entity_id::kGroupEntryUnknown;
    }
}

bool SpawnShareHasRecord(std::uint16_t serial, std::uint32_t objId, std::uint8_t groupEntry) {
    Ptr group = 0, record = 0;
    __try {
        return LocateRecord(serial, objId, groupEntry, &group, &record);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SpawnOwnAreaSettling() {
    long long settling = -1;
    __try {
        NoteOwnForm();
        settling = OwnFormSettlingMs();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    static std::uint64_t said = 0;
    static unsigned lines = 0;
    if (settling >= 0 && said != g_ownFormChangedMs && lines < 40) {  // once per change
        said = g_ownFormChangedMs;
        ++lines;
        LogLine("file loads: a form look's files wait: %s changed %lld ms ago and the game lays the Drive area out again "
            "then", g_ownAreaChange, settling);
    }
    return settling >= 0;
}

int SpawnShareNeedFiles(std::uint32_t objId, std::uint64_t graceFrames, bool fresh, int askGroup) {
    if (!g_sw.on || !g_sw.loadBytes) return 2;  // no loader we trust: NeedFiles would say Ready without loading
    SyncEpoch();  // a new room: the old room's pending and held loads are gone
    // A new ask (another summon) starts its wait afresh: the room's list still holds the earlier request, whose wait has
    // run out, so NeedFiles would call it late.
    if (fresh) DropPendingLoads(objId);
    switch (NeedFiles(objId, graceFrames, askGroup, "summon stand-in / Limit object")) {
        case FileWaitState::Ready: return 0;
        case FileWaitState::Waiting: return g_needNotSent ? 3 : 1;
        default: return 2;
    }
}

void SpawnShareDebugBody(int objId) {
    if (!g_sw.on || !g_sw.factoryBytes) {
        LogLine("debug command: body %#x: spawn sync is off or the factory didn't match at start",
            static_cast<unsigned>(objId));
        return;
    }
    g_bench.bodyObj = static_cast<std::uint32_t>(objId) + 1;
    LogLine("debug command: body %#x", static_cast<unsigned>(objId));
}

void SpawnShareDebugSpawn(int objId, int count) {
    if (!g_sw.on || !g_sw.factoryBytes || !g_sw.loadBytes) {
        LogLine("debug command: spawn %#x: spawn sync is off, or the factory or file loading didn't match at start",
            static_cast<unsigned>(objId));
        return;
    }
    int clamped = count;
    if (clamped > 8) clamped = 8;
    if (clamped < 1) clamped = 1;
    g_bench.spawnPreload = count == 0;  // count 0 = preload only
    g_bench.spawnCount = clamped;
    g_bench.spawnFresh = true;
    g_bench.spawnReload = true;
    g_bench.spawnObj = static_cast<std::uint32_t>(objId) + 1;
    LogLine("debug command: spawn %#x x%d%s", static_cast<unsigned>(objId), g_bench.spawnCount,
        g_bench.spawnPreload ? " (preload only)" : "");
}

void SpawnShareDebugBattle(bool on) {
    if (!g_sw.on || !g_sw.battleBytes) {
        LogLine("debug command: battle %s: spawn sync is off or the battle state calls didn't match at start",
            on ? "on" : "off");
        return;
    }
    g_bench.battle = on ? 1 : 0;
    LogLine("debug command: battle %s", on ? "on" : "off");
}

void SpawnShareDebugFault(int mode) {
    const bool inRange = mode >= 0 && mode <= 3;  // 3: our own fault with no __try (the game ends)
    g_bench.fault = inRange ? mode : 0;
    LogLine("debug command: faulttest %d (on the next spawn task run)", static_cast<int>(g_bench.fault));
}

}  // namespace kh2coop
