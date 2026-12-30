// Following the host from room to room.
//
// On the friend's side, whenever the host settles in a room, we ask the game's own room-change routine to load that
// same room (with the same map/battle/event programs). Two rules hold on both sides: only one room change may be
// under way at a time, and the friend can also run a "door lock" that turns down any room change the friend's own
// game starts unless it leads to the host's room.

#include "follow.hpp"
#include "form_look.hpp"

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "desync_log.hpp"
#include "fight_end_rules.hpp"
#include "game_over.hpp"
#include "latency_rules.hpp"
#include "link_watch.hpp"
#include "live_menu.hpp"
#include "load_follow_rules.hpp"
#include "mission_sync.hpp"
#include "ready_menu.hpp"
#include "scene_guard.hpp"
#include "scene_sync.hpp"
#include "story_rules.hpp"
#include "shared_progress.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

// ---- addresses inside the game (relative to the exe base) ----
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;    // u8 world, room, door, pad; then u16 map, btl, evt
constexpr std::uintptr_t kRvaRoomChangeFn = 0x152990;     // the game's room-change routine
constexpr std::uintptr_t kInField = ::kh2coop::offsets::kInField;       // reads 0 for as long as a room is loading
constexpr std::uintptr_t kRvaMenuId = 0x7435D0;           // 0xFF means no menu is open
constexpr std::uintptr_t kRvaFreezeFlags = 0x2A171E8;     // nonzero while entities are frozen
constexpr std::uintptr_t kListHead = ::kh2coop::offsets::kListHead;    // pointer to Sora's actor
constexpr std::uintptr_t kRvaSceneKind = 0xB65210;        // equals 3 during a story cutscene
constexpr std::uintptr_t kRvaSoraHealth = 0x2A23598;
constexpr std::uintptr_t kLoadTask = ::kh2coop::offsets::kLoadTask;
constexpr std::uintptr_t kRvaChestPopupPtr = 0xABC3C0;    // pointer to the open-chest item popup, or null
constexpr std::uintptr_t kRvaTutorialTask = ::kh2coop::offsets::kVarBusyC;  // the tutorial window's task, 0 = none
constexpr std::uintptr_t kActorPosOffset = 0x670;         // three floats (x, y, z) inside the actor structure

constexpr std::uint8_t kRoomChangeSignature[20] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10,
                                                   0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x20};

// ---- durations, counted in game frames (60 a second) ----
constexpr std::uint64_t kLogEveryFrames = 60;
constexpr std::uint64_t kWaitLogEveryFrames = 300;
constexpr std::uint64_t kSkipPassFrames = 900;
constexpr std::uint64_t kPopupGraceFrames = 600;
constexpr std::uint64_t kWarpGiveUpFrames = 900;
constexpr std::uint64_t kOwnStepLifeFrames = 900;
constexpr std::uint64_t kAheadLifeFrames = 600;
constexpr std::uint64_t kHostStaleFrames = 120;
constexpr std::uint64_t kHostQuietFrames = 30;
constexpr std::uint64_t kFollowTimeoutFrames = 900;
constexpr int kTrailCapacity = 16;
constexpr int kAheadCapacity = 4;

constexpr const char* kPopupReasonText = "our item window is up";

// The game's area table (exe+0x2A112D0) has one entry per world, 19 of them (0x00-0x12, filled by the loop at
// exe+0x3AB200). The loader (exe+0x3AB260) indexes it with the request's world byte unchecked: a world of 0x13 or more
// reads past the table and the load task crashes on it (at exe+0x3AB272 or elsewhere in the same task).
constexpr std::uint8_t kWorldCount = 0x13;

#pragma pack(push, 1)
struct Location {
    std::uint8_t world;
    std::uint8_t room;
    std::uint8_t door;
    std::uint8_t pad;
    std::uint16_t map;  // 0xFFFF means "whatever the save uses"
    std::uint16_t btl;
    std::uint16_t evt;
    std::uint8_t spare[6];
};
#pragma pack(pop)
static_assert(sizeof(Location) == 16, "Location must stay 16 bytes");

using RoomChangeFn = void(__fastcall*)(const Location* where, std::uint32_t fade, int mode, std::uint8_t flag,
                                       int extra);

// One room-change call, with every argument, kept so it can be replayed.
struct SavedMove {
    Location where;
    std::uint32_t fade;
    int mode;
    std::uint8_t flag;
    int extra;
};

struct Refusal {
    SavedMove move;
    std::uint64_t at;
    std::uint8_t homeWorld;
    std::uint8_t homeRoom;
    bool live;
};

struct RoomId {
    std::uint8_t world;
    std::uint8_t room;
};

struct Issued {
    std::uint8_t world;
    std::uint8_t room;
    std::uint64_t at;
    bool live;
};

// ---- module state ----
RoomChangeFn g_callGame = nullptr;
bool g_doorLock = false;
bool g_isFriend = false;
bool g_wantFollow = false;   // setting on and the game's bytes match (decided in RoomFollowInit)
bool g_talkHoldOn = true;  // KH2COOP_TALK_HOLD=0: the program reload never waits for a pending Talk scene
bool g_debugHoldFollow = false;  // debug command followhold: our own follow does not start a room change
bool g_wantLock = false;     // door lock requested and the hook is installed or about to be
bool g_hookInstalled = false;
bool g_logScenes = false;
load_follow::FollowRecord g_followRecord;  // what this game last followed (barrier load number, pose follow)
load_follow::OwedLoad g_owedLoad;          // the host's reload we have not made yet
load_follow::OvertakenLoad g_overtaken;    // the host loaded our room again, or the next one, before ours was up
std::uint64_t g_now = 0;     // frame counter

std::uint32_t g_refusedCount = 0;
std::uint64_t g_refusedLogAt = 0;
Refusal g_refusal = {};

RoomId g_recentRooms[kTrailCapacity] = {};
int g_trailLen = 0;
std::uint32_t g_trailPassCount = 0;

std::uint64_t g_skipPassUntil = 0;
std::uint32_t g_skipPassCount = 0;
bool g_skipRoomLoaded = false;
std::uint32_t g_saveLoadPassCount = 0;
std::uint32_t g_continuePassCount = 0;

Issued g_issued = {};
std::uint32_t g_roomChanges = 0;  // room changes handed to the game so far (RoomFollowRoomChanges)
std::uint32_t g_droppedCount = 0;
std::uint64_t g_droppedLogAt = 0;

bool g_frozenByTitleExit = false;
std::uint32_t g_frozenCount = 0;
std::uint64_t g_frozenLogAt = 0;

std::uint64_t g_heldStepAt = 0;     // when our game's own story step was held back (0: none)
std::uint32_t g_heldStepLoads = 0;  // g_roomChanges then: any room change since ends the hold
SavedMove g_heldStep = {};          // the move held back: it runs if the host goes away

Location g_warpTarget = {};
bool g_warpWaiting = false;
std::uint64_t g_warpAskedAt = 0;

std::uint8_t g_hostWorldId = 0xFF;
std::uint8_t g_hostRoomId = 0xFF;
std::uint8_t g_hostDoorId = 0;
std::uint16_t g_hostProg[3] = {0xFFFF, 0xFFFF, 0xFFFF};
bool g_hostActorSeen = false;
std::uint64_t g_hostSettledAt = 0;
std::uint64_t g_hostHeardAt = 0;
bool g_hostCannotStep = false;  // the host's last packet: in a menu, tutorial window or scene

bool g_followBusy = false;
bool g_followLoadBegan = false;
std::uint8_t g_followWorld = 0;
std::uint8_t g_followRoom = 0;
std::uint16_t g_followProg[3] = {0, 0, 0};
std::uint64_t g_followAskedAt = 0;

bool g_resignedUntilHostMoves = false;
std::uint64_t g_waitLogAt = 0;

std::uint8_t g_lastWorld = 0xFF;
std::uint8_t g_lastRoom = 0xFF;
std::uint16_t g_lastProg[3] = {0xFFFF, 0xFFFF, 0xFFFF};
std::uint64_t g_ownStepAt = 0;
std::uint16_t g_leftProg[kAheadCapacity][3] = {};
int g_leftCount = 0;
std::uint64_t g_leftAt = 0;
bool g_leftNoticeShown = false;

std::uint64_t g_popupSeenAt = 0;
std::uint64_t g_frozenAt = 0;  // the last frame the entities were frozen

// ---- reading the game ----
template <typename T>
T Peek(std::uintptr_t rva) {
    return *reinterpret_cast<volatile const T*>(GameBase() + rva);
}

bool EqualTriple(const std::uint16_t* x, const std::uint16_t* y) {
    return x[0] == y[0] && x[1] == y[1] && x[2] == y[2];
}

void CopyTriple(std::uint16_t* dst, const std::uint16_t* src) {
    dst[0] = src[0];
    dst[1] = src[1];
    dst[2] = src[2];
}

std::uint8_t CurWorld() { return Peek<std::uint8_t>(kNow); }
std::uint8_t CurRoom() { return Peek<std::uint8_t>(kNow + 1); }
std::uint16_t CurMap() { return Peek<std::uint16_t>(kNow + 4); }
std::uint16_t CurBtl() { return Peek<std::uint16_t>(kNow + 6); }
std::uint16_t CurEvt() { return Peek<std::uint16_t>(kNow + 8); }

Location CurrentLocation() {
    Location loc = {};
    loc.door = Peek<std::uint8_t>(kNow + 2);
    loc.world = CurWorld();
    loc.room = CurRoom();
    loc.map = CurMap();
    loc.btl = CurBtl();
    loc.evt = CurEvt();
    return loc;
}

RoomChangeFn RawRoomChange() { return reinterpret_cast<RoomChangeFn>(GameBase() + kRvaRoomChangeFn); }

bool ProgramsDifferFromHost() {
    return CurMap() != g_hostProg[0] || CurBtl() != g_hostProg[1] || CurEvt() != g_hostProg[2];
}

bool FieldReady() { return Peek<std::uint8_t>(kInField) != 0; }

// ---- the host's recent rooms ----
int FindInTrail(std::uint8_t world, std::uint8_t room) {
    for (int i = 0; i < g_trailLen; ++i) {
        if (g_recentRooms[i].world == world && g_recentRooms[i].room == room) return i;
    }
    return -1;
}

// Forget the entry at `idx` and everything older than it.
void ForgetTrailUpTo(int idx) {
    const int count = idx + 1;
    for (int i = count; i < g_trailLen; ++i) g_recentRooms[i - count] = g_recentRooms[i];
    g_trailLen -= count;
}

void RememberHostRoom(std::uint8_t world, std::uint8_t room) {
    if (world == 0xFF) return;
    if (FindInTrail(world, room) >= 0) return;
    if (g_trailLen == kTrailCapacity) ForgetTrailUpTo(0);
    g_recentRooms[g_trailLen++] = RoomId{world, room};
}

// ---- guards ----
bool TitleExitBlocks(const Location* where) {
    if (!g_frozenByTitleExit) return false;
    ++g_frozenCount;
    if (g_now - g_frozenLogAt > kLogEveryFrames) {
        LogLine("follow: no room change to world 0x%02X room 0x%02X: leaving to the title screen (%u held so far)",
            where->world, where->room, g_frozenCount);
        g_frozenLogAt = g_now;
    }
    return true;
}

bool RoomChangeUnderway() {
    return load_follow::RequestUnderway(g_issued.live, g_now - g_issued.at, Peek<std::uintptr_t>(kLoadTask) != 0);
}

bool ChestPopupShowing() {
    const std::uintptr_t popup = Peek<std::uintptr_t>(kRvaChestPopupPtr);
    if (popup == 0) return false;
    const volatile std::uint32_t* words = reinterpret_cast<const volatile std::uint32_t*>(popup);
    if (words[0x20 / 4] == 0) return true;
    return words[0x30 / 4] != words[0x34 / 4];
}

// How long the entity freeze flag has been set in this room (0 when it is clear). A freeze with no scene and no menu
// can stay set for a long time and every follow would wait on it, so the wait is bounded (load_follow::Decide). A room
// load starts the count over: counted on from the last room's scene, the next room's scene would be cut short in its
// first frames.
load_follow::Lasting g_freeze;
std::uint32_t FrozenMs() {
    return g_freeze.Ms(Peek<std::uint32_t>(kRvaFreezeFlags) != 0 && FieldReady(), GetTickCount64(), MenuIsOpen());
}

constexpr const char* kSceneStartText = "our own scene is starting";
load_follow::Lasting g_sceneStart;
bool OwnSceneStarting() {
    const std::int32_t state = Peek<std::int32_t>(kRvaSceneKind);
    const std::uint32_t ms = g_sceneStart.Ms(load_follow::SceneStarting(state) && FieldReady(), GetTickCount64(), MenuIsOpen());
    return load_follow::SceneStartHolds(state, ms);
}

load_follow::LoadInputs FreezeInputs(bool sameRoom, bool samePrograms, bool hostLoadIsNew) {
    load_follow::LoadInputs in = {};
    in.sameRoom = sameRoom;
    in.samePrograms = samePrograms;
    in.hostLoadIsNew = hostLoadIsNew;
    in.weAreFrozen = Peek<std::uint32_t>(kRvaFreezeFlags) != 0;
    in.frozenByHostScene = SceneSyncTalkPending();
    in.frozenMs = in.weAreFrozen ? FrozenMs() : 0;
    return in;
}

void CountFrame() {
    ++g_now;
    if (Peek<std::uint32_t>(kRvaFreezeFlags) != 0) g_frozenAt = g_now;
}

bool StepHeld();

// Why the game cannot take a room change right now, or null when it can. A follow that must load (forFollow) goes on past
// a freeze that is not the host's scene once it has lasted kMaxOwnFreezeWaitMs; `ownCutsceneHolds` keeps the pose path
// from cutting a story cutscene of ours short (a barrier load, which the host started, does). Neither leaves one that is only
// starting.
const char* WhyUnsafe(bool forFollow = false, bool ownCutsceneHolds = false) {
    if (g_frozenByTitleExit) return "leaving to the title screen";
    if (!FieldReady()) return "room loading";
    if (Peek<std::uint8_t>(kRvaMenuId) != 0xFF) return "menu open";
    if (forFollow && OwnSceneStarting()) return kSceneStartText;
    if (Peek<std::uint32_t>(kRvaFreezeFlags) != 0) {
        const bool overridden = forFollow && !(ownCutsceneHolds && Peek<std::int32_t>(kRvaSceneKind) == 3) &&
                                load_follow::Decide(FreezeInputs(false, false, true)) == load_follow::Act::Reload;
        if (!overridden) return "entities frozen (cutscene?)";
    }
    if (load_follow::ResultMenuComing(MissionShareFinishedHere(), StepHeld(), Peek<std::uint32_t>(kRvaFreezeFlags) != 0, FrozenMs(),
                                      g_now - g_frozenAt))
        return "a finished mission's menu is opening";
    if (Peek<std::uintptr_t>(kListHead) == 0) return "no Sora";
    if (Peek<std::uint32_t>(kRvaSoraHealth) == 0) return "Sora is down";
    if (CurWorld() == 0xFF) return "title screen";
    if (ChestPopupShowing()) {
        if (g_popupSeenAt == 0) g_popupSeenAt = g_now;
        if (g_now - g_popupSeenAt < kPopupGraceFrames) return kPopupReasonText;
    } else {
        g_popupSeenAt = 0;
    }
    return nullptr;
}

// Each player picks their own Dream weapon (Sora's growth): in the Station of Awakening (02/20) with its weapon layout
// (map program 1) a pick plays event 311a/311 and that game moves on to programs 154 (MS302, the Dusks), then on
// through the Dive (02/21, 02/22). A friend that follows the host from the weapons never gets its own pick. So:
//  - while our own pick (Twilight Town flag 0x848, set by it) is still to come, we don't follow the host anywhere;
//    our own game goes on after our pick, which the door lock lets through where the host has been;
//  - once we have picked, we don't follow a host still on the weapon layout back to it (it would offer us the
//    weapons again); the host comes on after its own pick.
constexpr std::uintptr_t kRvaTwilightFlags = 0x9A98B0 + 0x1C90 + 0x20 * 2;  // the save's story flags of world 2
bool OurDivePickMade() {
    const unsigned bit = 0x848 - 0x800;
    return (Peek<std::uint8_t>(kRvaTwilightFlags + bit / 8) & (1u << (bit % 8))) != 0;
}
// 1: our own pick comes first; 2: the host is still at its pick, which we've made; 0: follow as usual.
int DivePickHold(std::uint8_t world, std::uint8_t room, std::uint16_t hostMap) {
    const load_follow::PickSpot us{CurWorld(), CurRoom(), CurMap(), OurDivePickMade()};
    return static_cast<int>(load_follow::DivePickHold(us, world, room, hostMap));
}
constexpr const char* kOwnPickText = "our own Dream weapon pick comes first";
constexpr const char* kHostPickText = "we took our Dream weapon; the host is still at its own pick";
ULONGLONG g_pickLogAt = 0;
void NotePickWait(int hold) {
    if (g_pickLogAt != 0 && g_now - g_pickLogAt < 600) return;
    g_pickLogAt = g_now;
    LogLine("follow: %s",
        hold == 1 ? "the host went on; we stay until we take our own Dream weapon"
                  : "the host is still at its Dream weapon pick; we took ours and wait here for it");
}

bool HostIsHere() {
    return g_hostActorSeen && g_hostWorldId != 0xFF && (g_now - g_hostHeardAt < kHostStaleFrames);
}

bool HostStillOnOldPrograms() {
    for (int i = 0; i < g_leftCount; ++i) {
        if (EqualTriple(g_hostProg, g_leftProg[i])) return true;
    }
    return false;
}

// If our own game changes programs within the room it is already in, remember that it was our own doing.
void NoteOwnProgramStep(const Location* where) {
    if (where->world != CurWorld() || where->room != CurRoom()) return;
    if (where->map == CurMap() && where->btl == CurBtl() && where->evt == CurEvt()) return;
    if (GameOverScreenUp()) return;
    g_ownStepAt = g_now;
}

// ---- sending a room change to the game ----
// A request that names no real place: a world byte of 0xFF (or any past the game's last world) or a room of 0xFF. The
// game itself sends one when a cutscene's end jump takes a destination nobody wrote (type 3 reads exe+0x717028, which
// only a door box writes: a friend that came by our follow never fired the box), and the loader behind it crashes on
// it. Such a request is never handed to the game.
bool NoDestination(const Location* where) { return where->world >= kWorldCount || where->room == 0xFF; }

std::uint32_t g_noDestCount = 0;

void LogNoDestination(const Location* where, const char* what) {
    ++g_noDestCount;
    if (g_noDestCount <= 20 || g_noDestCount % 100 == 0)
        LogLine("follow: no destination: the request for world 0x%02X room 0x%02X door 0x%02X (programs %u/%u/%u) names no "
            "room; %s (%u so far)",
            where->world, where->room, where->door, where->map, where->btl, where->evt, what, g_noDestCount);
}

void IssueRoomChange(const Location* where, std::uint32_t fade, int mode, std::uint8_t flag, int extra) {
    if (NoDestination(where)) {  // ours too (a follow of a bad host packet, a replayed move, a late Continue)
        LogNoDestination(where, "not asked of the game");
        return;
    }
    if (TitleExitBlocks(where)) return;
    g_issued = Issued{where->world, where->room, g_now, true};
    ++g_roomChanges;
    SharedProgressBeforeTransition();
    g_callGame(where, fade, mode, flag, extra);
}

// Testing only (KH2COOP_DEBUG=1 + KH2COOP_TEST_HOST_CONTINUE_LATE=frames): the host's own room change from its Game
// Over screen (its Continue) starts that many frames late, the way a slower host PC's does, so the friends ask for
// their Continue while the host is still in the old room.
// KH2COOP_TEST_HOST_STEP_LATE=frames does the same to its story step at the end of a scene (the room again, no
// programs named): the friends then always ask before they hear of the host's load, which is otherwise a matter of a
// few ms.
int g_testContinueLate = -1, g_testStepLate = 0;
SavedMove g_lateMove = {};
std::uint64_t g_lateAt = 0;
bool g_lateLive = false;
std::uint64_t g_lateIssuedAt = 0;

bool DelayHostContinueForTest(const Location* where, std::uint32_t fade, int mode, std::uint8_t flag, int extra) {
    if (g_testContinueLate < 0) {
        const bool debug = SettingInt("KH2COOP_DEBUG", 0) == 1;
        g_testContinueLate = debug ? SettingInt("KH2COOP_TEST_HOST_CONTINUE_LATE", 0) : 0;
        g_testStepLate = debug ? SettingInt("KH2COOP_TEST_HOST_STEP_LATE", 0) : 0;
    }
    const bool step = g_testStepLate > 0 && where->world == CurWorld() && where->room == CurRoom() && where->map == 0xFFFF &&
                      where->btl == 0xFFFF && where->evt == 0xFFFF;
    const int late = step ? g_testStepLate : g_testContinueLate;
    if (g_isFriend || late <= 0 || (!step && (!DefeatContinuePickedRecently() || DefeatLoadScreenOpen()))) return false;
    if (g_lateLive) return true;  // the game asking again: the one stored goes later
    if (g_lateIssuedAt != 0 && g_now - g_lateIssuedAt < 300) return false;  // after ours went: as usual
    g_lateMove = SavedMove{*where, fade, mode, flag, extra};
    g_lateAt = g_now + static_cast<std::uint64_t>(late);
    g_lateLive = true;
    LogLine("follow: bench: our %s to world 0x%02X room 0x%02X starts %d frames late (KH2COOP_TEST_HOST_%s_LATE)",
        step ? "story step" : "Continue", where->world, where->room, late, step ? "STEP" : "CONTINUE");
    return true;
}

void RunLateContinueForTest() {
    if (!g_lateLive || g_now < g_lateAt) return;
    g_lateLive = false;
    g_lateIssuedAt = g_now;
    LogLine("follow: bench: our late Continue or story step to world 0x%02X room 0x%02X now", g_lateMove.where.world,
        g_lateMove.where.room);
    IssueRoomChange(&g_lateMove.where, g_lateMove.fade, g_lateMove.mode, g_lateMove.flag, g_lateMove.extra);
}

void StoreRefusal(const Location* where, std::uint32_t fade, int mode, std::uint8_t flag, int extra) {
    g_refusal.move = SavedMove{*where, fade, mode, flag, extra};
    g_refusal.at = g_now;
    g_refusal.homeWorld = CurWorld();
    g_refusal.homeRoom = CurRoom();
    g_refusal.live = true;
}

void IssueSavedMove() {
    IssueRoomChange(&g_refusal.move.where, g_refusal.move.fade, g_refusal.move.mode, g_refusal.move.flag,
                    g_refusal.move.extra);
}

// Every frame: the move is stored for every way of doing it later (the host's arrival, its load, its skip).
void ExpireRefusal() {
    if (!g_refusal.live) return;
    const bool inHomeRoom = CurWorld() == g_refusal.homeWorld && CurRoom() == g_refusal.homeRoom;
    if (!load_follow::RefusalStillFits(inHomeRoom, g_now - g_refusal.at, Peek<std::uint32_t>(kRvaFreezeFlags) != 0))
        g_refusal.live = false;
}

// The host arrived somewhere. If it is where our turned-down move was heading, do that move now.
// Returns true when that room change is taken care of (done now or already underway).
bool ReplayTurnedDownMove(std::uint8_t world, std::uint8_t room) {
    if (!g_refusal.live) return false;
    if (g_refusal.move.where.world != world || g_refusal.move.where.room != room) return false;
    // Not behind our menu (MenuIsOpen): the move stays stored, and once the menu closes following the host
    // takes us there anyway (the ordinary follow waits for the menu too, WhyUnsafe).
    if (MenuIsOpen()) return false;
    g_refusal.live = false;
    if (RoomChangeUnderway()) {
        LogLine("follow: the host goes to world 0x%02X room 0x%02X too; our refused move isn't needed (a room change is "
            "already on its way)",
            world, room);
        return g_issued.world == world && g_issued.room == room;
    }
    LogLine("follow: the host goes to world 0x%02X room 0x%02X too: doing our own refused move now (%llu frames late)", world,
        room, static_cast<unsigned long long>(g_now - g_refusal.at));
    IssueSavedMove();
    return true;
}

// ---- diagnostic log of every room change the game asks for ----
void DescribeGameRequest(const Location* where, std::uint32_t fade, int mode, std::uint8_t flag, int extra) {
    char callers[200];
    CallStackText(callers, sizeof(callers), 1);
    float xyz[3] = {0.0f, 0.0f, 0.0f};
    const std::uintptr_t actor = Peek<std::uintptr_t>(kListHead);
    if (actor != 0) {
        const volatile float* src = reinterpret_cast<const volatile float*>(actor + kActorPosOffset);
        xyz[0] = src[0];
        xyz[1] = src[1];
        xyz[2] = src[2];
    }
    LogLine("scene log: the game asks for world 0x%02X room 0x%02X door 0x%02X programs %u/%u/%u (fade %u mode %d flag %u "
        "extra %d); we are in 0x%02X/0x%02X programs %u/%u/%u, frozen 0x%X, menu 0x%02X, Sora (%.0f, %.0f, %.0f); from %s",
        where->world, where->room, where->door, where->map, where->btl, where->evt, fade, mode,
        static_cast<unsigned>(flag), extra, CurWorld(), CurRoom(), CurMap(), CurBtl(), CurEvt(),
        Peek<std::uint32_t>(kRvaFreezeFlags), Peek<std::uint8_t>(kRvaMenuId), xyz[0], xyz[1], xyz[2], callers);
}

// ---- door lock decisions (friend only), tried in this order by the hook ----
bool DropWhileBusy(const Location* where, std::uint32_t fade, int mode, std::uint8_t flag, int extra) {
    if (!(RoomChangeUnderway() && FieldReady())) return false;
    ++g_droppedCount;
    const bool sameGoal = where->world == g_issued.world && where->room == g_issued.room;
    if (g_doorLock && !sameGoal) StoreRefusal(where, fade, mode, flag, extra);
    if (g_now - g_droppedLogAt > kLogEveryFrames) {
        LogLine("follow: dropped our game's own move to world 0x%02X room 0x%02X (programs %u/%u/%u): a move to "
            "0x%02X/0x%02X was asked for %llu frames ago and its load hasn't started (load task %s; %u dropped so "
            "far)",
            where->world, where->room, where->map, where->btl, where->evt, g_issued.world, g_issued.room,
            static_cast<unsigned long long>(g_now - g_issued.at),
            Peek<std::uintptr_t>(kLoadTask) != 0 ? "waiting" : "none", g_droppedCount);
        g_droppedLogAt = g_now;
    }
    return true;
}

bool StepHeld() { return g_heldStepAt != 0 && g_heldStepLoads == g_roomChanges; }

// Story steps are the host's: our game's own move to other programs (or a scene's end jump that names none) in the room
// we share with it waits for the host's step (following then loads it). Our own Dream weapon pick is excepted.
bool HoldOwnStoryStep(const Location* where) {
    if (where->world != CurWorld() || where->room != CurRoom()) return false;
    const load_follow::PickSpot us{CurWorld(), CurRoom(), CurMap(), OurDivePickMade()};
    if (load_follow::OwnPickStep(us, g_hostWorldId, g_hostRoomId, g_hostProg[0])) return false;
    if (where->world != g_hostWorldId || where->room != g_hostRoomId) return false;
    if (g_now - g_hostHeardAt >= kHostStaleFrames || GameOverScreenUp()) return false;
    const std::uint16_t want[3] = {where->map, where->btl, where->evt};
    const std::uint16_t ours[3] = {CurMap(), CurBtl(), CurEvt()};
    return load_follow::StepsAheadOfHost(want, ours, g_hostProg, Peek<std::uint32_t>(kRvaFreezeFlags) != 0,
                                         g_leftAt != 0 && HostStillOnOldPrograms());
}

bool PassBecauseHostSkipped(const Location* where) {
    if (g_now >= g_skipPassUntil) return false;
    ++g_skipPassCount;
    LogLine("follow: door lock: our own move to world 0x%02X room 0x%02X allowed: the host skipped this cutscene chain "
        "(%u allowed so far)",
        where->world, where->room, g_skipPassCount);
    return true;
}

bool PassBecauseSaveLoad(const Location* where) {
    if (!DefeatLoadScreenOpen()) return false;
    ++g_saveLoadPassCount;
    LogLine("follow: door lock: our save load to world 0x%02X room 0x%02X door 0x%02X allowed: picked on the Game Over "
        "load screen; we follow the host to 0x%02X/0x%02X once it's loaded (%u allowed so far)",
        where->world, where->room, where->door, g_hostWorldId, g_hostRoomId, g_saveLoadPassCount);
    return true;
}

// Our own Continue at Game Over (Load has PassBecauseSaveLoad). It goes to our save's Continue point, which need not be
// the host's room, and the host's own Continue can start later than ours (a slower PC). Refused, it would be done only
// if the host then reported exactly that room within kRefusedLifeFrames, so a friend would stay at Game Over.
// Following the host takes us on from there once we are in.
// Once the Continue's own move is let through, only a move to that same place passes again in the pick's window (the
// game asking again); any other move of ours there is the door lock's as usual.
constexpr unsigned long long kContinuePassMs = 5000;  // game_over.cpp's window for a Continue pick (kContinueMoveMs)
unsigned long long g_continuePassedAt = 0;
std::uint8_t g_continuePassedWorld = 0, g_continuePassedRoom = 0;

// True when this move may be the Continue's (a pick within the window, and either none let through yet or this same
// place); records the first one. Also called for a Continue that goes to the host's room or ours, which needs no pass,
// so a later move of ours in the window doesn't take the pass.
bool TakeContinueMove(const Location* where) {
    if (!DefeatContinuePickedRecently() || DefeatLoadScreenOpen()) return false;
    const unsigned long long now = GetTickCount64();
    const bool passedOne = g_continuePassedAt != 0 && now - g_continuePassedAt < kContinuePassMs;
    if (passedOne) return where->world == g_continuePassedWorld && where->room == g_continuePassedRoom;
    g_continuePassedAt = now;
    g_continuePassedWorld = where->world;
    g_continuePassedRoom = where->room;
    return true;
}

bool PassBecauseContinue(const Location* where) {
    if (!TakeContinueMove(where)) return false;
    ++g_continuePassCount;
    LogLine("follow: door lock: our Continue to world 0x%02X room 0x%02X door 0x%02X allowed (picked at Game Over); we "
        "follow the host to 0x%02X/0x%02X once it's loaded (%u allowed so far)",
        where->world, where->room, where->door, g_hostWorldId, g_hostRoomId, g_continuePassCount);
    return true;
}

bool PassBecauseHostWentThere(const Location* where) {
    const int pos = FindInTrail(where->world, where->room);
    if (pos < 0) return false;
    ForgetTrailUpTo(pos);
    ++g_trailPassCount;
    LogLine("follow: door lock: our own move to world 0x%02X room 0x%02X allowed: the host went through it on its way "
        "to 0x%02X/0x%02X (%u allowed so far)",
        where->world, where->room, g_hostWorldId, g_hostRoomId, g_trailPassCount);
    return true;
}

// The game's own request names no place (NoDestination): it is never passed on, whatever else would have let it through
// (the skip window, a missing door lock, the host's role). A friend that knows where the host is goes there instead
// (ONE request: not while another is on its way or a room is loading, F57); otherwise the request is dropped and the
// ordinary follow takes the friend to the host once it is calm.
// The substitute request needs neither NoteOwnProgramStep (it only acts on a program step inside the room we stand in;
// this goes to ANOTHER room, the first test above has dropped the same-room case) nor TakeContinueMove (not a Continue pick).
bool TurnDownNoDestination(const Location* where, std::uint32_t fade, int mode, std::uint8_t flag, int extra) {
    if (!NoDestination(where)) return false;
    Location host = {};
    host.world = g_hostWorldId;
    host.room = g_hostRoomId;
    host.door = g_hostDoorId;
    host.map = g_hostProg[0];
    host.btl = g_hostProg[1];
    host.evt = g_hostProg[2];
    const bool hostKnown = g_isFriend && HostIsHere() && !NoDestination(&host);
    if (hostKnown && host.world == CurWorld() && host.room == CurRoom()) {
        // already in the host's room: a room change to it would only reload the room we stand in
        LogNoDestination(where, "dropped (we are already in the host's room)");
    } else if (hostKnown && FieldReady() && !RoomChangeUnderway()) {
        LogNoDestination(where, "going to the host's room instead");
        LogLine("follow: no destination: going to the host's room 0x%02X/0x%02X (door 0x%02X, programs %u/%u/%u) instead",
            host.world, host.room, host.door, host.map, host.btl, host.evt);
        IssueRoomChange(&host, fade, mode, flag, extra);
    } else {
        LogNoDestination(where, hostKnown ? "dropped (a room is loading or a room change is on its way)"
                                          : "dropped (the host's room isn't known here)");
    }
    return true;
}

// ---- Latency measurements: log lines only, no behaviour change ----
bool g_latencyLog = true;
latency::FollowLatency g_followLat;
latency::RequestNote g_lastRequest;
std::uint64_t LatencyNowMs() { return NetLinkNowMs(); }
void NoteRequest(const Location* where) {
    if (g_latencyLog && where != nullptr) g_lastRequest.Note(where->world, where->room, LatencyNowMs());
}
void NoteNews(std::uint8_t world, std::uint8_t room, latency::FollowPath via) {
    if (g_latencyLog) g_followLat.Learn(world, room, via, LatencyNowMs());
}
void NoteDeferral(const char* reason) {
    if (g_latencyLog) g_followLat.Defer(reason);
}
void LogFollowStart(std::uint8_t world, std::uint8_t room, latency::FollowPath path) {
    if (!g_latencyLog) return;
    const latency::FollowLatency::Started s = g_followLat.Start(world, room, LatencyNowMs());
    LogLine("follow latency: friend ms=%lld path=%s first=%s world=0x%02X room=0x%02X deferred=%u reason=\"%s\"",
        s.known ? static_cast<long long>(s.ms) : -1LL, latency::PathName(path), latency::PathName(s.learnedVia), world, room,
        s.deferrals, s.reason != nullptr ? s.reason : "none");
}

void __fastcall HookRoomChange(const Location* where, std::uint32_t fade, int mode, std::uint8_t flag, int extra) {
    if (g_logScenes) DescribeGameRequest(where, fade, mode, flag, extra);
    if (TurnDownNoDestination(where, fade, mode, flag, extra)) return;
    NoteRequest(where);
    // A friend with no door lock behaves as if nothing were hooked: the call goes straight through.
    if (g_isFriend && !g_doorLock) {
        IssueRoomChange(where, fade, mode, flag, extra);
        return;
    }
    if (TitleExitBlocks(where)) return;
    if (DelayHostContinueForTest(where, fade, mode, flag, extra)) return;

    // Never start a second room change before the first one's load has begun; the room would be torn down twice.
    if (DropWhileBusy(where, fade, mode, flag, extra)) return;

    if (g_isFriend && HoldOwnStoryStep(where) && !PassBecauseHostSkipped(where) && !PassBecauseSaveLoad(where) &&
        !PassBecauseContinue(where)) {
        g_heldStep = SavedMove{*where, fade, mode, flag, extra};
        if (!StepHeld()) {  // the first ask starts the wait; one line each
            g_heldStepAt = g_now;
            g_heldStepLoads = g_roomChanges;
            LogLine("follow: story step held: our game asked for programs %u/%u/%u in 0x%02X/0x%02X (fade 0x%X extra %d, "
                "frozen 0x%X); the host is still on %u/%u/%u: waiting up to %llu s of its play for its step", where->map, where->btl,
                where->evt, where->world, where->room, fade, extra, Peek<std::uint32_t>(kRvaFreezeFlags), g_hostProg[0],
                g_hostProg[1], g_hostProg[2],
                static_cast<unsigned long long>(load_follow::kHeldStepWaitFrames / 60));
        }
        return;
    }

    const bool toThisRoom = where->world == CurWorld() && where->room == CurRoom();
    const bool toHostRoom = where->world == g_hostWorldId && where->room == g_hostRoomId;
    if (!g_doorLock || !HostIsHere() || toThisRoom || toHostRoom) {
        if (g_isFriend && g_doorLock) TakeContinueMove(where);  // a Continue straight to the host's room: noted
        NoteOwnProgramStep(where);
        IssueRoomChange(where, fade, mode, flag, extra);
        return;
    }
    if (PassBecauseHostSkipped(where) || PassBecauseSaveLoad(where) || PassBecauseContinue(where) ||
        PassBecauseHostWentThere(where)) {
        IssueRoomChange(where, fade, mode, flag, extra);
        return;
    }
    ++g_refusedCount;
    StoreRefusal(where, fade, mode, flag, extra);
    if (g_now - g_refusedLogAt > kLogEveryFrames) {
        LogLine("follow: door lock: refused our own move to world 0x%02X room 0x%02X door 0x%02X (programs %u/%u/%u, fade "
            "%u mode %d flag %u extra %d; host is in 0x%02X/0x%02X; %u refused so far)",
            where->world, where->room, where->door, where->map, where->btl, where->evt, fade, mode,
            static_cast<unsigned>(flag), extra, g_hostWorldId, g_hostRoomId, g_refusedCount);
        g_refusedLogAt = g_now;
    }
}

// Starts the test warp that was asked for, once the game can take it.
void RunPendingWarp() {
    if (!g_warpWaiting) return;
    const char* blocker = WhyUnsafe();
    if (blocker == kPopupReasonText) blocker = nullptr;
    if (blocker == nullptr && RoomChangeUnderway()) blocker = "another room change is on its way";
    if (blocker != nullptr) {
        if (g_now - g_warpAskedAt > kWarpGiveUpFrames) {
            LogLine("follow: debug warp NOT done: still not safe after 15 s (%s)", blocker);
            g_warpWaiting = false;
        }
        return;
    }
    g_warpWaiting = false;
    const Location target = g_warpTarget;
    if (NoDestination(&target)) {  // the debug command line refuses these too; the game's loader would crash on one
        LogNoDestination(&target, "debug warp not done");
        return;
    }
    NoteRequest(&target);  // this call goes round the hook (g_callGame)
    const RoomChangeFn call = g_callGame != nullptr ? g_callGame : RawRoomChange();
    g_issued = Issued{target.world, target.room, g_now, true};
    ++g_roomChanges;
    NoteOwnProgramStep(&target);
    call(&target, 1, 0, 0, 0);
    LogLine("follow: debug warp: asked for world 0x%02X room 0x%02X door 0x%02X programs %u/%u/%u (%llu frames after the "
        "command)",
        target.world, target.room, target.door, target.map, target.btl, target.evt,
        static_cast<unsigned long long>(g_now - g_warpAskedAt));
}

void SetHost(std::uint8_t world, std::uint8_t room, std::uint8_t door, const std::uint16_t* programs, bool hasActor) {
    g_hostWorldId = world;
    g_hostRoomId = room;
    g_hostDoorId = door;
    CopyTriple(g_hostProg, programs);
    g_hostActorSeen = hasActor;
}

// Watches for program changes inside the room we are in and decides whether our own game caused them.
void WatchProgramSteps(std::uint8_t world, std::uint8_t room) {
    const std::uint16_t cur[3] = {CurMap(), CurBtl(), CurEvt()};
    const bool changedRoom = world != g_lastWorld || room != g_lastRoom;
    const bool leftStale = g_leftAt != 0 && g_now - g_leftAt >= kAheadLifeFrames;
    if (changedRoom || leftStale) {
        g_leftAt = 0;
        g_leftCount = 0;
    }
    const bool programsChanged = !changedRoom && g_lastProg[0] != 0xFFFF && !EqualTriple(cur, g_lastProg);
    if (programsChanged) {
        const bool byUs = g_ownStepAt != 0 && g_now - g_ownStepAt < kOwnStepLifeFrames && !g_followBusy;
        if (byUs) {
            if (g_leftCount == kAheadCapacity) {
                for (int i = 1; i < kAheadCapacity; ++i) CopyTriple(g_leftProg[i - 1], g_leftProg[i]);
                --g_leftCount;
            }
            CopyTriple(g_leftProg[g_leftCount], g_lastProg);
            ++g_leftCount;
            g_leftAt = g_now;
            g_leftNoticeShown = false;
        } else {
            g_leftAt = 0;
            g_leftCount = 0;
        }
        g_ownStepAt = 0;
    }
    if (changedRoom) g_ownStepAt = 0;
    g_lastWorld = world;
    g_lastRoom = room;
    CopyTriple(g_lastProg, cur);
}

void BeginFollow(std::uint8_t world, std::uint8_t room, std::uint8_t door, const std::uint16_t* programs,
                 latency::FollowPath path) {
    // A stale file pointer here crashes the next teardown; both follow paths (barrier, pose) tear the room down
    FormLookHealStaleFiles("room follow");
    LogFollowStart(world, room, path);
    Location target = {};
    target.world = world;
    target.room = room;
    target.door = door;
    target.map = programs[0];
    target.btl = programs[1];
    target.evt = programs[2];
    IssueRoomChange(&target, 1, 0, 0, 0);
    g_followBusy = true;
    g_followLoadBegan = false;
    g_followWorld = world;
    g_followRoom = room;
    CopyTriple(g_followProg, programs);
    g_followAskedAt = g_now;
}

// While a follow request is out: watch for the arrival, or give up waiting.
void ServiceFollowRequest(std::uint8_t world, std::uint8_t room, bool inField) {
    if (!inField) g_followLoadBegan = true;
    if (g_followLoadBegan && world == g_followWorld && room == g_followRoom && inField) {
        const std::uint16_t cur[3] = {CurMap(), CurBtl(), CurEvt()};
        LogLine("follow: arrived in world 0x%02X room 0x%02X, programs map %u btl %u evt %u (%llu frames after the "
            "request)",
            world, room, cur[0], cur[1], cur[2], static_cast<unsigned long long>(g_now - g_followAskedAt));
        if (!EqualTriple(cur, g_followProg)) {
            LogLine("follow: our game loaded other programs than the host's (map %u btl %u evt %u); not retrying until "
                "the host moves",
                g_followProg[0], g_followProg[1], g_followProg[2]);
            g_resignedUntilHostMoves = true;
        }
        g_followBusy = false;
    } else if (g_now - g_followAskedAt > kFollowTimeoutFrames) {
        LogLine("follow: request for world 0x%02X room 0x%02X timed out (now 0x%02X/0x%02X); will retry", g_followWorld,
            g_followRoom, world, room);
        g_followBusy = false;
    }
}

// The host is away (the fight and walk-in code's rule): nothing of ours waits for it, so the held step runs.
void RunOwnHeldStep() {
    const Location& where = g_heldStep.where;
    // We have left the room it was asked from (at the title the last room's words still stand).
    if (g_frozenByTitleExit || GameAtTitle() || where.world != CurWorld() || where.room != CurRoom()) {
        g_heldStepAt = 0;
        return;
    }
    const bool soraDown = Peek<std::uintptr_t>(kListHead) != 0 && Peek<std::uint32_t>(kRvaSoraHealth) == 0;
    if (!FieldReady() || RoomChangeUnderway() || MenuIsOpen() || GameOverScreenUp() || soraDown) return;
    g_heldStepAt = 0;
    LogLine("follow: story step held: the host is at its title or gone: running our own step in 0x%02X/0x%02X (programs "
        "%u/%u/%u)", where.world, where.room, where.map, where.btl, where.evt);
    IssueRoomChange(&where, g_heldStep.fade, g_heldStep.mode, g_heldStep.flag, g_heldStep.extra);
}

}  // namespace

void RoomFollowInit(bool host) {
    g_logScenes = SettingInt("KH2COOP_SCENE_LOG", 1) == 1;
    g_latencyLog = SettingInt("KH2COOP_LATENCY_LOG", 1) == 1;
    const bool signatureMatches = kh2coop::ExeCodeIs(kRvaRoomChangeFn, kRoomChangeSignature, sizeof(kRoomChangeSignature));

    g_wantFollow = SettingInt("KH2COOP_FOLLOW", 1) == 1;
    g_talkHoldOn = SettingInt("KH2COOP_TALK_HOLD", 1) != 0;
    if (g_wantFollow && !signatureMatches) {
        LogLine("follow: RequestTransition bytes differ (different game build?); room following OFF");
        g_wantFollow = false;
    }
    g_wantLock = g_wantFollow && SettingInt("KH2COOP_LOCK_DOORS", 1) == 1;

    // A single hook serves both roles. It writes the scene log, and on the friend it can turn doors down (g_doorLock,
    // set by FollowSetRole). It also turns down a request that names no place (TurnDownNoDestination: the loader crashes
    // on one), so it is installed whenever the game's bytes match, with the scene log and the door lock switched off too.
    if (signatureMatches) {
        const bool ok = InstallHook(kRvaRoomChangeFn, kRoomChangeSignature, sizeof(kRoomChangeSignature),
                                     reinterpret_cast<void*>(&HookRoomChange), reinterpret_cast<void**>(&g_callGame),
                                     "RequestTransition (scene log, door lock)");
        if (ok) {
            g_hookInstalled = true;
        } else {
            g_logScenes = false;
            g_wantLock = false;
        }
    }
    if (!g_hookInstalled && g_wantFollow) g_callGame = RawRoomChange();
    FollowSetRole(host);
}

void FollowSetRole(bool host) {
    g_isFriend = !host && g_wantFollow;
    g_doorLock = g_isFriend && g_wantLock;
    LogLine("follow: %s", host ? "host: the friend's game follows us" : (g_isFriend ? "friend" : "off"));
    if (g_isFriend) {
        LogLine("follow: on: this game loads the host's room when the host changes rooms; door lock %s",
            g_doorLock ? "on (only the host's room can be loaded)" : "off");
    }

    // Wipe everything learned so far: no host is known and nothing is pending or turned down.
    g_hostHeardAt = 0;
    g_hostCannotStep = false;
    g_hostWorldId = 0xFF;
    g_hostRoomId = 0xFF;
    g_hostDoorId = 0;
    g_hostProg[0] = g_hostProg[1] = g_hostProg[2] = 0xFFFF;
    g_hostActorSeen = false;
    g_hostSettledAt = 0;
    g_refusal = {};
    g_trailLen = 0;
    g_skipPassUntil = 0;
    g_skipRoomLoaded = false;
    g_issued = {};
    g_followBusy = false;
    g_followLoadBegan = false;
    g_followWorld = 0;
    g_followRoom = 0;
    g_followProg[0] = g_followProg[1] = g_followProg[2] = 0;
    g_followAskedAt = 0;
    g_followRecord = {};  // another host counts its loads from its own numbers
    g_owedLoad = {};
    g_overtaken = {};
    g_heldStepAt = 0;
    g_resignedUntilHostMoves = false;
    g_lastWorld = 0xFF;
    g_lastRoom = 0xFF;
    g_lastProg[0] = g_lastProg[1] = g_lastProg[2] = 0xFFFF;
    g_ownStepAt = 0;
    g_leftCount = 0;
    g_leftAt = 0;
    g_leftNoticeShown = false;
    g_popupSeenAt = 0;
    g_warpWaiting = false;
}

void RoomFollowOnHostLocation(std::uint8_t world, std::uint8_t room, std::uint8_t door, const std::uint16_t programs[3],
                          bool hasActor, bool cannotStep) {
    if (!g_isFriend) return;
    g_hostHeardAt = g_now;
    g_hostCannotStep = cannotStep;
    const bool roomMoved = world != g_hostWorldId || room != g_hostRoomId;
    const bool anythingNew = roomMoved || hasActor != g_hostActorSeen || !EqualTriple(programs, g_hostProg);
    if (!anythingNew) return;
    if (roomMoved) {
        RememberHostRoom(world, room);
        NoteNews(world, room, latency::FollowPath::Pose);
    }
    SetHost(world, room, door, programs, hasActor);
    g_hostSettledAt = g_now;
    g_resignedUntilHostMoves = false;
    ReplayTurnedDownMove(world, room);
}

void RoomFollowFrame() {
    CountFrame();
    (void)FrozenMs();  // keeps the start times exact even when nothing asks
    (void)OwnSceneStarting();
    if (!FieldReady()) {
        g_issued.live = false;
        g_skipRoomLoaded = true;
        g_owedLoad.OurRoomLoads();
    }
    g_overtaken.Frame(FieldReady());
    RunPendingWarp();
    RunLateContinueForTest();
    if (!g_isFriend) return;
    ExpireRefusal();
    const bool hostHeard = g_now - g_hostHeardAt < kHostStaleFrames;
    g_heldStepAt = load_follow::WaitStart(g_heldStepAt, g_now, g_hostCannotStep, hostHeard);
    g_leftAt = load_follow::WaitStart(g_leftAt, g_now, g_hostCannotStep, hostHeard);

    const std::uint8_t world = CurWorld();
    const std::uint8_t room = CurRoom();
    const bool inField = FieldReady();
    const bool inHostRoom = world == g_hostWorldId && room == g_hostRoomId;

    // Once we are in the host's room with the host's programs, the skip allowance is over.
    if (g_now < g_skipPassUntil && g_skipRoomLoaded && inField && inHostRoom && !ProgramsDifferFromHost()) {
        g_skipPassUntil = 0;
        LogLine("follow: in the host's room after its skip: door lock back on");
    }

    if (inField && g_trailLen > 0) {
        if (inHostRoom) {
            g_trailLen = 0;
        } else {
            const int pos = FindInTrail(world, room);
            if (pos >= 0) ForgetTrailUpTo(pos);
        }
    }

    if (inField) WatchProgramSteps(world, room);

    // Desync log: we stand in another room than the host and no follow is under way or held back for a reason.
    // Nothing is evaluated (no key, no gate, no scan) while we are in the host's room and no difference is open.
    static bool roomDesyncOpen = false;
    if ((inField && !inHostRoom) || roomDesyncOpen) {
        const bool differs = inField && !inHostRoom && HostIsHere() && !g_followBusy && !g_debugHoldFollow &&
                             !g_resignedUntilHostMoves && !RoomChangeUnderway() && DesyncDataGateOpen();
        roomDesyncOpen = differs;
        char key[8];
        std::snprintf(key, sizeof key, "P%u", NetLinkPlayerId() + 1u);
        std::uint32_t age = 0;
        if (DesyncDiffers(desync::Domain::Room, key, differs, DesyncRoomInstance(), age)) {
            char o[12], h[12];
            std::snprintf(o, sizeof o, "%02X/%02X", world, room);
            std::snprintf(h, sizeof h, "%02X/%02X", g_hostWorldId, g_hostRoomId);
            DesyncNote(desync::Domain::Room, key, o, h, static_cast<int>(NetLinkPlayerId()), age);
        }
    }

    if (g_followBusy) {
        ServiceFollowRequest(world, room, inField);
        return;
    }

    if (g_debugHoldFollow) return;  // testing: stays where it is, so a request can land while we are apart from the host
    // A held story step the host never made: load the host's state, even one last heard a while ago.
    bool giveUp = false;
    if (StepHeld()) {
        const bool hostAway =
            fight_end::HostAway(NetLinkPartyAgeMs(), LinkGuardHostAtTitle(), SceneGuardPeerInMission());
        const load_follow::HeldStep held =
            load_follow::JudgeHeldStep(hostAway, g_hostWorldId != 0xFF, g_now - g_heldStepAt);
        if (held == load_follow::HeldStep::RunOwn) {
            RunOwnHeldStep();
            return;
        }
        giveUp = held == load_follow::HeldStep::LoadHost;
    }
    if (!giveUp && (!HostIsHere() || g_now - g_hostSettledAt < kHostQuietFrames)) {
        NoteDeferral("the host's pose isn't settled yet (30 quiet frames)");
        return;
    }

    if (g_overtaken.landed && inHostRoom && !ProgramsDifferFromHost()) g_overtaken = {};  // we stand in the host's step after all
    if (!giveUp && !g_owedLoad.owed && inHostRoom &&
        (g_resignedUntilHostMoves || g_hostProg[0] == 0xFFFF || !ProgramsDifferFromHost()))
        return;
    if (inHostRoom && g_leftAt != 0 && g_now - g_leftAt < kAheadLifeFrames && HostStillOnOldPrograms()) {
        if (!g_leftNoticeShown) {
            LogLine("follow: our game stepped on from programs %u/%u/%u to %u/%u/%u here; the host is still on the old ones: "
                "waiting up to %llu s for it to step on too",
                g_hostProg[0], g_hostProg[1], g_hostProg[2], g_lastProg[0], g_lastProg[1], g_lastProg[2],
                static_cast<unsigned long long>(kAheadLifeFrames / 60));
            g_leftNoticeShown = true;
        }
        return;
    }
    if (RoomChangeUnderway()) {
        NoteDeferral("another room change is on its way");
        return;
    }
    // The host's Talk scene is about to start here: loading the host's new programs now would move us off the spot the
    // scene needs and it would never run (the "scene never ran, flags late" pair). Wait for it, at most 5 s.
    {
        static std::uint64_t talkHoldSince = 0;
        static bool talkHoldCapLogged = false;
        static std::uint32_t talkHoldSerial = 0;
        const std::uint32_t serial = SceneSyncTalkSerial();
        if (serial != talkHoldSerial) {  // a new Talk scene: the old timer (left by skipped frames) no longer counts
            talkHoldSerial = serial;
            talkHoldSince = 0;
            talkHoldCapLogged = false;
        }
        const bool pending = g_talkHoldOn && SceneSyncTalkPending();
        const std::uint32_t heldMs = talkHoldSince ? static_cast<std::uint32_t>((g_now - talkHoldSince) * 1000 / 60) : 0;
        if (!pending) {
            talkHoldSince = 0;
            talkHoldCapLogged = false;
        } else if (story_rules::TalkHold(true, heldMs)) {
            if (!talkHoldSince) {
                talkHoldSince = g_now;
                LogLine("follow: the host's Talk scene is about to start here: not loading the host's programs yet (waits "
                    "at most %u s)", story_rules::kTalkHoldCapMs / 1000);
            }
            NoteDeferral("the host's Talk scene is about to start here");
            return;
        } else if (!talkHoldCapLogged) {
            talkHoldCapLogged = true;
            LogLine("follow: the host's Talk scene still hasn't started after %u s: following the host's programs now",
                story_rules::kTalkHoldCapMs / 1000);
        }
    }
    if (const int hold = DivePickHold(g_hostWorldId, g_hostRoomId, g_hostProg[0])) {
        NotePickWait(hold);
        NoteDeferral(hold == 1 ? kOwnPickText : kHostPickText);
        return;
    }
    // With a step held, our cutscene is over (it asked for what comes next): its freeze no longer protects it. Nor does it
    // protect the scene of a step the host only passed through.
    const char* blocker = WhyUnsafe(true, !StepHeld() && !g_overtaken.landed);
    if (blocker != nullptr) {
        NoteDeferral(blocker);
        if (g_now - g_waitLogAt > kWaitLogEveryFrames) {
            LogLine("follow: host is in 0x%02X/0x%02X (programs %u/%u/%u), waiting: %s", g_hostWorldId, g_hostRoomId,
                g_hostProg[0], g_hostProg[1], g_hostProg[2], blocker);
            g_waitLogAt = g_now;
        }
        return;
    }

    if (giveUp)
        LogLine("follow: story step held: the host has not stepped after %llu s: reloading its room and programs",
            static_cast<unsigned long long>(load_follow::kHeldStepWaitFrames / 60));
    if (g_owedLoad.owed && inHostRoom && !ProgramsDifferFromHost())
        LogLine("follow: the host reloaded this room while we could not follow: reloading it now");
    LogLine("follow: host is in world 0x%02X room 0x%02X (door 0x%02X, programs map %u btl %u evt %u); we are in 0x%02X/0x%02X "
        "(programs %u/%u/%u) -> loading it (our scene state %d, frozen for %u ms)",
        g_hostWorldId, g_hostRoomId, g_hostDoorId, g_hostProg[0], g_hostProg[1], g_hostProg[2], world, room, CurMap(),
        CurBtl(), CurEvt(), Peek<std::int32_t>(kRvaSceneKind), FrozenMs());
    g_followRecord.havePose = true;
    g_followRecord.poseWorld = g_hostWorldId;
    g_followRecord.poseRoom = g_hostRoomId;
    g_followRecord.poseAtMs = LatencyNowMs();
    BeginFollow(g_hostWorldId, g_hostRoomId, g_hostDoorId, g_hostProg, latency::FollowPath::Pose);
}

void FollowSoloFrame() {
    CountFrame();
    if (!FieldReady()) g_issued.live = false;
    RunPendingWarp();
    RunLateContinueForTest();
}

void RoomFollowHostSkipped() {
    if (!g_isFriend) return;
    const bool windowWasClosed = g_now >= g_skipPassUntil;
    g_skipPassUntil = g_now + kSkipPassFrames;
    if (windowWasClosed) {
        g_skipRoomLoaded = false;
        LogLine("follow: the host skipped a cutscene: our own moves pass the door lock until we're in its room");
    }
    // Not behind our menu (MenuIsOpen; a skip can come while our own scene's pause is up): the move stays stored
    // and following the host takes us there once the menu closes.
    if (g_refusal.live && !RoomChangeUnderway() && MenuIsOpen()) {
        LogLine("follow: the host skipped while our menu is open: our refused move waits for it to close");
    } else if (g_refusal.live && !RoomChangeUnderway()) {
        g_refusal.live = false;
        LogLine("follow: doing our refused move to world 0x%02X room 0x%02X now (the host skipped)",
            g_refusal.move.where.world, g_refusal.move.where.room);
        IssueSavedMove();
    }
}

bool FollowGameCannotStep() {
    return load_follow::CannotStep(Peek<std::uint8_t>(kRvaMenuId), Peek<std::uintptr_t>(kRvaTutorialTask) != 0,
                                   Peek<std::int32_t>(kRvaSceneKind));
}

// Join where I am (party_save.cpp LiveJoinBlocker): our game is calm by the follow checks (no room loading, no menu,
// no frozen entities, Sora up, in a room). `why` gets the reason when it isn't.
bool GameCalm(const char** why) {
    const char* blocker = WhyUnsafe();
    if (why) *why = blocker;
    return blocker == nullptr;
}

bool WorldBehindMenu() { return MenuIsOpen() && !LiveMenuRuns(); }

bool MenuIsOpen() {
    __try {
        return Peek<std::uint8_t>(kRvaMenuId) != 0xFF;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool RoomFollowReloadRoom(const char** why) {
    const char* blocker = WhyUnsafe();
    if (blocker == nullptr && Peek<std::int32_t>(kRvaSceneKind) == 3) blocker = "in a cutscene";
    if (blocker == nullptr && RoomChangeUnderway()) blocker = "another room change is on its way";
    *why = blocker;
    if (blocker != nullptr) return false;
    const Location here = CurrentLocation();
    const RoomChangeFn call = g_callGame != nullptr ? g_callGame : RawRoomChange();
    g_issued = Issued{here.world, here.room, g_now, true};
    ++g_roomChanges;
    NoteRequest(&here);  // this call goes round the hook (g_callGame)
    call(&here, 1, 0, 0, 0);
    LogLine("follow: reloading our room 0x%02X/0x%02X (door 0x%02X, programs %u/%u/%u)", here.world, here.room, here.door,
        here.map, here.btl, here.evt);
    return true;
}

bool RoomFollowRoomChangeStarting() { return RoomChangeUnderway(); }

bool RoomFollowAtWeaponChoice() { return load_follow::AtWeaponChoice(CurWorld(), CurRoom(), CurMap()); }

// In the host's room, or on our way into it (a follow running): where the host's door box destination belongs to us too.
bool RoomFollowWithHost() {
    if (!g_isFriend) return false;
    if (g_followBusy) return true;
    return HostIsHere() && CurWorld() == g_hostWorldId && CurRoom() == g_hostRoomId;
}

void RoomFollowDebugHoldFollow(bool hold) {
    g_debugHoldFollow = hold;
    LogLine("follow: debug: our own follow of the host is %s", hold ? "held (we stay where we are)" : "free again");
}

void RoomFollowHoldRoomChanges(bool hold) {
    if (hold == g_frozenByTitleExit) return;
    g_frozenByTitleExit = hold;
    if (hold) {
        LogLine("follow: no room change may start until we've left for the title screen");
    } else {
        LogLine("follow: room changes allowed again (%u held)", g_frozenCount);
    }
    g_frozenCount = 0;
}

void RoomFollowDebugDoubleRequest() {
    if (g_callGame == nullptr) {
        LogLine("follow: debug double request: RequestTransition isn't hooked in this game (SCENE_LOG=0?); not done");
        return;
    }
    const char* blocker = WhyUnsafe();
    if (blocker == nullptr && RoomChangeUnderway()) blocker = "a room change is on its way";
    if (blocker != nullptr) {
        LogLine("follow: debug double request: not now (%s)", blocker);
        return;
    }
    const Location here = CurrentLocation();
    const RoomChangeFn raw = RawRoomChange();
    LogLine("follow: debug double request: asking for our room 0x%02X/0x%02X twice in one frame", here.world, here.room);
    raw(&here, 1, 0, 0, 0);
    raw(&here, 1, 0, 0, 0);
}

void RoomFollowDebugBadRequest(std::uint8_t world, std::uint8_t room, std::uint8_t door, bool skipPass) {
    if (g_callGame == nullptr) {
        LogLine("follow: debug bad request: RequestTransition isn't hooked in this game (SCENE_LOG=0?); not done");
        return;
    }
    if (skipPass) RoomFollowHostSkipped();
    // What a cutscene's end asks for when its jump takes the door box's destination and nobody wrote it: the scene log's
    // own words, world/room/door 0xFF and no programs (0xFFFF), fade 0x80000001, mode 0.
    Location bad = {};
    bad.world = world;
    bad.room = room;
    bad.door = door;
    bad.pad = 0xFF;
    bad.map = bad.btl = bad.evt = 0xFFFF;
    LogLine("follow: debug bad request: the game asks for world 0x%02X room 0x%02X door 0x%02X (skip window %s)", world, room,
        door, skipPass ? "opened" : "as it is");
    RawRoomChange()(&bad, 0x80000001u, 0, 0, 0);  // the patched entry: through HookRoomChange like the game's own call
}

void RoomFollowDebugWarp(std::uint8_t world, std::uint8_t room, std::uint8_t door, std::uint16_t map, std::uint16_t btl,
                     std::uint16_t evt) {
    g_warpTarget = {};
    g_warpTarget.world = world;
    g_warpTarget.room = room;
    g_warpTarget.door = door;
    g_warpTarget.map = map;
    g_warpTarget.btl = btl;
    g_warpTarget.evt = evt;
    g_warpWaiting = true;
    g_warpAskedAt = g_now;
    LogLine("follow: debug warp to world 0x%02X room 0x%02X door 0x%02X programs %u/%u/%u: as soon as it's safe%s", world, room,
        door, map, btl, evt, g_isFriend ? " (friend side: following the host takes us back to its room)" : "");
}

std::uint32_t RoomFollowRoomChanges() { return g_roomChanges; }

bool RoomFollowLoadIsNew(std::uint16_t loadNumber, std::uint8_t world, std::uint8_t room) {
    const bool isNew = load_follow::HostLoadIsNew(g_followRecord, loadNumber, world, room, LatencyNowMs());
    if (!isNew) RoomFollowNoteLoad(loadNumber);  // the pose follow already did this load: adopt its number
    return isNew;
}

void RoomFollowNoteLoad(std::uint16_t loadNumber) {
    g_followRecord.haveLoad = true;
    g_followRecord.loadNumber = loadNumber;
}

static int LoadNowBody(std::uint8_t world, std::uint8_t room, std::uint8_t door, const std::uint16_t programs[3],
                       bool hostLoadIsNew, const char** why) {
    *why = nullptr;
    if (!g_isFriend) {
        *why = "room following is off";
        return 0;
    }
    if (world != g_hostWorldId || room != g_hostRoomId) {
        RememberHostRoom(world, room);
        NoteNews(world, room, latency::FollowPath::Barrier);
    }
    g_hostHeardAt = g_now;
    SetHost(world, room, door, programs, g_hostActorSeen);
    g_hostSettledAt = g_now;
    g_resignedUntilHostMoves = false;

    if (ReplayTurnedDownMove(world, room)) return 1;

    const bool alreadyThere = world == CurWorld() && room == CurRoom();
    if (!FieldReady()) {
        g_overtaken.Heard();
        if (alreadyThere) return 1;
        *why = "our game is loading another room";
        return 0;
    }
    if (RoomChangeUnderway()) {
        // Behind our menu it can wait for minutes: the host goes in without us, unless that menu closes for everybody now.
        const bool menuStays = Peek<std::uint8_t>(kRvaMenuId) != 0xFF && !ReadyMenuClosing();
        g_overtaken.Heard();
        if (g_issued.world == world && g_issued.room == room && !menuStays) return 1;
        *why = menuStays ? "menu open" : "another room change is on its way";
        return 0;
    }
    if (g_followBusy) {
        *why = "a follow request is still running";
        return 0;
    }
    const bool samePrograms = programs[0] == 0xFFFF || !ProgramsDifferFromHost();
    const int hold = DivePickHold(world, room, programs[0]);
    load_follow::LoadInputs in = FreezeInputs(alreadyThere, samePrograms, hostLoadIsNew);
    in.pick = static_cast<load_follow::PickHold>(hold);
    const load_follow::Act act = load_follow::Decide(in);
    g_owedLoad.Heard(act, hostLoadIsNew);
    switch (act) {
        case load_follow::Act::AlreadyThere:
            return 2;
        case load_follow::Act::Held:
            NotePickWait(hold);
            *why = hold == 1 ? kOwnPickText : kHostPickText;
            return 0;
        case load_follow::Act::Wait:
            *why = "entities frozen (cutscene?)";
            return 3;
        case load_follow::Act::Reload:
            if (alreadyThere && samePrograms) {
                LogLine("follow: the host reloads world 0x%02X room 0x%02X (programs %u/%u/%u) and we're in it with the same "
                    "programs: reloading it too",
                    world, room, programs[0], programs[1], programs[2]);
            }
            break;
    }
    *why = WhyUnsafe(true);
    if (*why != nullptr) {
        if (Peek<std::uint32_t>(kRvaFreezeFlags) != 0 || *why == kSceneStartText) return 3;
        return *why == kPopupReasonText ? 4 : 0;
    }
    LogLine("follow: the host started loading world 0x%02X room 0x%02X (door 0x%02X, programs %u/%u/%u): loading it now (our "
        "scene state %d, frozen for %u ms)",
        world, room, door, programs[0], programs[1], programs[2], Peek<std::int32_t>(kRvaSceneKind), FrozenMs());
    BeginFollow(world, room, door, programs, latency::FollowPath::Barrier);
    return 1;
}

// The barrier's call: what kept us from following (a reason in *why) is kept for the latency line.
int RoomFollowLoadNow(std::uint8_t world, std::uint8_t room, std::uint8_t door, const std::uint16_t programs[3],
                  bool hostLoadIsNew, const char** why) {
    const int outcome = LoadNowBody(world, room, door, programs, hostLoadIsNew, why);
    if (*why != nullptr) NoteDeferral(*why);
    return outcome;
}

void RoomFollowFreezeState(bool* frozen, bool* byHostScene, std::uint32_t* frozenMs) {
    const load_follow::LoadInputs in = FreezeInputs(false, false, true);
    *frozen = in.weAreFrozen;
    *byHostScene = in.frozenByHostScene;
    *frozenMs = in.frozenMs;
}

bool RoomFollowRequestAgeMs(std::uint8_t world, std::uint8_t room, std::uint64_t maxAgeMs, std::uint64_t* ms) {
    return g_lastRequest.MsSince(world, room, LatencyNowMs(), maxAgeMs, ms);
}

}  // namespace kh2coop
