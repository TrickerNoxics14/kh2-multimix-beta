// Drive Form looks for the remote players' copies.
//
// Trigger: every pose packet carries the object id of the peer's player body (avatar_link.cpp), which changes when their
// form does. FormSkinFrame maps it to the wanted look and the spawn step (game thread) applies it. Boss captures are
// stand_in.cpp's.
//
// Applying a look: every form model shares Sora's skeleton, so the copy keeps its actor and only what it shows is
// swapped, following the game's own actor setup (exe+0x3B3200):
//   - exe+0x3E63D0(set, objId, entry) refills the resource set at actor+0x910. It releases the old files and takes the
//     new ones: model file at +0x920, then +0x928, motions at +0x930;
//   - the model (exe+0x3E62E0(set), stored at +0xA88) makes a render instance through its vtable +0x40, allocated with
//     exe+0x9BA920, which goes to actor+0x7B0. The texture (exe+0x3E6310(set), at +0x7E0) is bound with exe+0x1A4BB0,
//     then exe+0x1A4E30 and the shadow / level-of-detail step exe+0x3CD820;
//   - the motion context (actor+0x158) is pointed at the new motions (+0x930), as exe+0x3DA940 does, and the puppet
//     replays the peer's current motion.
//
// Files: exe+0x3E0160 says whether the form's files are loaded. If not, they are requested as the Drive does it:
// exe+0x3E0660(objId, group, 4, 7) queues them and exe+0x39D460(0) lays the file heap out and starts the reads (0 = do
// not wait).
// Groups: the copy alternates between 5050 and 5060 (weapons take +1 and +2). Those are in the Drive's area (groups
// 5000-5099, a fixed 3 MB, exe+0x39DC50) but clear of our own Drive's 5000-5002. The player area (2300) is resized at
// every room load, so files there would shift every later area. Old files are dropped by group + 10000 (exe+0x39CCA0)
// and freed by the next layout: the file heap is a fixed 30 MB (exe+0xBF33C0-0x29F33C0), a form takes about 2.5 MB.
// A file already in the list keeps its group when requested again (exe+0x39E000).
// Loader safety: request, layout and release only while no read is in flight, by the game's own wait test
// (exe+0x39E340: exe+0x2A0D628 == 0, exe+0x1DC340() == 0, no listed file of a group below 10000 in state 1 or 2). A
// layout during a read clears the read's in-flight flag.
// Our own Drive or Revert drops every group from 5000 up (exe+0x39CCA0(5000), hooked); the worn look's files are put back
// into our group. A later layout may move them and the game's pointer fix-ups do not reach the copy, so each move is
// recorded (exe+0x39E690) and, once all have moved (exe+0x39E340), the set is repointed and the look applied again.
// Without this the copy's next motion step calls into a moved motion object: a pure virtual call that ends the game with
// 0xC0000409, past our crash logger.
// A file another actor uses is not released with ours. The old render instance is kept rather than freed.

#include "form_look.hpp"
#include "drive_start.hpp"

#include <windows.h>
#include <intrin.h>

#include <cstdint>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#include "body_fx.hpp"
#include "common.hpp"
#include "file_heap.hpp"
#include "file_release_rules.hpp"
#include "follow.hpp"
#include "freed_actor_rules.hpp"
#include "layout_gate_rules.hpp"
#include "pose_reset_rules.hpp"
#include "character_skin.hpp"
#include "copy_keyblade.hpp"
#include "chest_sync.hpp"
#include "puppet.hpp"
#include "party_link.hpp"
#include "party_players.hpp"
#include "avatar_link.hpp"
#include "diag_hud.hpp"
#include "heap_guard.hpp"
#include "spawn_sync.hpp"
#include "drive_area_room.hpp"
#include "file_census.hpp"
#include "form_look_retry.hpp"
#include "two_looks_rules.hpp"
#include "look_wait_rules.hpp"
#include "look_gate_rules.hpp"
#include "summon_rules.hpp"
#include "drop_release_rules.hpp"
#include "look_slot_rules.hpp"
#include "look_ask_rules.hpp"
#include "instance_list_rules.hpp"
#include "own_summon_rules.hpp"
#include "slot_follow_rules.hpp"
#include "actor_roots.hpp"
#include "body_motion.hpp"
#include "held_reader_rules.hpp"
#include "hold_files_rules.hpp"
#include "load_pressure_rules.hpp"
#include "weapon_slot_rules.hpp"
#include "blade_end_rules.hpp"
#include "hit_hold_rules.hpp"
#include "ai_follow.hpp"
#include "ai_stop_rules.hpp"
#include "fx_range.hpp"
#include "summon_sync.hpp"
#include "motion_mirror.hpp"
#include "model_heap_rules.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kFormBodyObject = 0x405190;    // (form) -> u16 object id of that form's body
constexpr std::uintptr_t kObjectEntry = ::kh2coop::offsets::kObjectEntry;   // (objId) -> the object's entry
constexpr std::uintptr_t kObjectFileStatus = 0x3E0160;    // (objId, entry) -> state bit per file; (bits & ~0xC) == 0: not loaded
constexpr std::uintptr_t kAskFiles = ::kh2coop::offsets::kAskFiles;      // (objId, group, 4, 7): the request the Drive makes
constexpr std::uintptr_t kStartLoads = ::kh2coop::offsets::kStartLoads;    // (task or 0): lays the areas out and starts the reads
constexpr std::uint8_t kStartLoadsBytes[] = {0x40, 0x56, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0x5C, 0x24, 0x30};
constexpr std::uintptr_t kLayout = 0x39D590;
constexpr std::uint8_t kLayoutBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18};
constexpr std::uintptr_t kRenderQueue = 0x1A0460;
constexpr std::uint8_t kRenderQueueBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x0F, 0xB6, 0xD9};
constexpr std::uintptr_t kWorldDraw = 0x19F170;     // (): draws this frame's instance lists (exe+0x1633F0)
constexpr std::uint8_t kWorldDrawBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10};
constexpr std::uintptr_t kDrawLists[] = {0xAC1C70, 0xAC1C78, 0xAC1C80, 0xAC1C90};  // entry: +0 instance, +0x20 next
constexpr std::uintptr_t kDrawJobs = 0xAC1C68, kDrawJobCount = 0xAC1C54;  // shadow jobs: 0x748 each
constexpr std::uintptr_t kRelocateFile = 0x39E690;     // (entry): puts a loaded file at its new address, or starts its read
constexpr std::uint8_t kRelocateFileBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0xF6, 0x41, 0x44, 0x01};
constexpr std::uintptr_t kWaitForLoads = 0x39E340;      // (task): waits for the reads; exe+0x39D460(task) calls it once its
                                                    // moves are done and before any actor update reads a moved file
constexpr std::uint8_t kWaitForLoadsBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9};
constexpr std::uintptr_t kFileListHead = 0x29F33C8;      // head of the file list; the next entry is exe+0x4AD270 of (+0x70)
constexpr std::uintptr_t kResolveHandle = 0x4AD270;
constexpr std::uintptr_t kReaderActive = 0x2A0D628;   // u64, non-zero while the file reader is working (exe+0x3A0A30)
constexpr std::uintptr_t kLoaderBusyProbe = 0x1DC340;   // () -> non-zero while busy (second test of exe+0x39E340)
constexpr std::uintptr_t kDriveTask = 0x40D000;     // (request, task): our Drive form change, a fiber task; request+8 = form 0-6
constexpr std::uint8_t kDriveTaskBytes[] = {0x40, 0x55, 0x41, 0x54, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x70, 0x8B, 0x41, 0x08, 0x0F, 0x57, 0xC0};
constexpr std::uintptr_t kTaskYield = 0x150060;     // (task, 0): the fiber waits one frame (the Drive's own loops use it)
constexpr std::uintptr_t kDropGroups = 0x39CCA0;          // (group): drops every group >= group + 10000 (5000 is the Drive's)
constexpr std::uint8_t kDropGroupsBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89};
constexpr std::uintptr_t kModelRelease = 0x3B43C0;  // (actor): an ending actor's set and render instance (exe+0x3B4E80)
constexpr std::uint8_t kModelReleaseBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xF9};
constexpr std::uintptr_t kListHead = ::kh2coop::offsets::kListHead;     // actor list head (our Sora first); the next actor is decode(+0xA90)
constexpr std::uintptr_t kActorNextLink = 0xA90;
constexpr int kLetGoGroup = 10000;                // from here on: files nobody holds any more (group + 10000 at the drop)
constexpr int kLookGroups[2] = {5050, 5060};      // used alternately; each group also covers +1 and +2 for the weapons
constexpr std::uintptr_t kNegativeHeapFloor = 0x29F33F0;  // lowest address of the layout's from-the-end (negative group) files
constexpr std::uintptr_t kFileHeapStart = 0xBF33C0;  // the file heap's first byte (exe+0xBF33C0 .. exe+0x29F33C0)
constexpr std::uintptr_t kFileHeapTop = 0x749740;    // u64: the heap's top now (the game's top blocks come off it)
constexpr std::uintptr_t kAreaReserves = 0x29FB42C;  // u32 x6: the layout's areas' reservations (drive_area_room.hpp)
constexpr std::uint64_t kFileWaitTimeoutMs = 15000;
constexpr int kMaxFollowedForm = 6;             // forms 1-6: Valor, Wisdom, Limit, Master, Final, Anti
constexpr std::uintptr_t kRefillSet = 0x3E63D0;       // (set, objId, entry)
constexpr std::uintptr_t kSetToModel = 0x3E62E0;      // (set) -> model
constexpr std::uintptr_t kSetToTexture = 0x3E6310;    // (set) -> texture
constexpr std::uintptr_t kInstanceAllocator = 0x9BA920;    // allocator used to create a render instance
constexpr std::uintptr_t kBindInstanceTexture = 0x1A4BB0;   // (instance, texture)
constexpr std::uintptr_t kFinishInstance = 0x1A4E30;  // (instance)
constexpr std::uintptr_t kShadowLodStep = 0x3CD820;    // (actor)
constexpr std::uintptr_t kSetOffset = 0x910, kSetObjectOffset = 0x914, kSetMotionsOffset = 0x930;
constexpr std::uintptr_t kEffects = ::kh2coop::offsets::kEffects;       // effect groups: first effect at +0x18, next group = handle(+0x28)
constexpr std::uintptr_t kEffectHardStop = 0x2BE8A0;    // (effect instance): immediate stop (+0xC |= 0x10001, deletes its
                                                    // The live effect instances: the first at *this, next = handle(+0x40). An instance: +0x08 its
                                                    // kind (4 = an object effect with no data of its own), +0x0C flags (0x10000 = ended or stopped), +0x10 its pack (the
                                                    // effect manager in its actor, at actor + 0x80), +0x20 its data (a raw pointer into the file it came from; its particle
                                                    // system copies it to +0x98 and reads it every frame: exe+0x2C1610), +0x30 its particle system.
constexpr std::uintptr_t kEffectInstances = 0xB1D988;
constexpr std::uintptr_t kEffectFadeOut = 0x2BE8E0;    // (effect instance): its particle system (+0x30) stops spawning
                                                    // (+0x91 = 1) and the remainder fades; does not check for null
constexpr std::uintptr_t kPlayer = ::kh2coop::offsets::kPlayer;       // the player's actor (our Sora or its form body)
constexpr std::uintptr_t kWeaponOffsets[2] = {0xD60, 0xD68};  // the weapon actors of an actor
constexpr std::uintptr_t kStartMotion = 0x3C86A0;     // (motion controller, motion, start, blend)
constexpr std::uintptr_t kFindMotion = ::kh2coop::offsets::kFindMotion;     // (motion controller, motion) -> its index in the set, < 0 none
constexpr std::uintptr_t kPlayMotionAt = 0x3C8CD0;    // (motion controller, index, start, blend): set at once; < 0 clears
constexpr std::uintptr_t kWeaponObject = ::kh2coop::offsets::kWeaponObject;  // (entry, slot) -> the weapon object for that slot, 0 when none
constexpr std::uintptr_t kAlloc = ::kh2coop::offsets::kAlloc;         // (size) -> memory from the game's actor allocator
constexpr std::uintptr_t kNewWeapon = ::kh2coop::offsets::kNewWeapon;     // (mem, weapon entry, owner, weapon kind, slot, group)
constexpr std::uintptr_t kMotionSync = ::kh2coop::offsets::kMotionSync;    // (controller, owner+0x188), as exe+0x3D7C70 calls it
constexpr std::uintptr_t kReleaseFile = ::kh2coop::offsets::kReleaseFile;   // (address): decrements that file's user count
constexpr std::uintptr_t kDeleteGroup=0x39D010;
constexpr std::uint8_t kDeleteGroupBytes[]{0x48,0x89,0x5C,0x24,0x10,0x56,0x48,0x83,0xEC,0x20};
using PFN_DeleteGroup=void(__fastcall*)(int);
PFN_DeleteGroup g_realDeleteGroup=nullptr;
constexpr std::uintptr_t kInstanceOffset = 0x7B0, kModelOffset = 0xA88, kTextureOffset = 0x7E0, kMotionContextOffset = 0x158, kFlagsOffset9B8 = 0x9B8;

// Everything kept for ONE look (one copy wearing one form). g_looks[0] is the canonical copy's, g_looks[1] an extra
// player's; L() is the look the code runs for.
constexpr int kWornSlotCount = 12; // body, both weapons, and the cached normal weapon motions for Revert
struct TakenBladeSlotKeep { std::uintptr_t copy, weapon, endedBlade; ULONGLONG until; };
struct WeaponPointerSnapshot { std::uintptr_t* field; std::uintptr_t value,resource,offset; bool place; };  // place: a file-slot field (+0x920/+0x928/+0x930) naming a file's start
struct LookState {
    std::uint32_t requestedObject = 0;           // object id the copy should look like, 0 when nothing is requested
    std::uint32_t lastPickedLook = 0;      // look most recently chosen from the peer's body
    bool waitsForBody = false;             // the peer's Drive has begun, its body is still the old one: files yes, look not yet
    std::uint32_t filesPending = 0;       // object id whose files we requested and still wait for, 0 for none
    std::uint64_t filesPendingSince = 0;
    std::uint32_t filesPendingAskState = 0;   // the files' state when we asked (0 = not recorded)
    std::uint32_t filesPendingLastState = 0;  // ... and when the wait last looked
    std::uint32_t shownObject = 0;       // object id the copy currently looks like
    std::uintptr_t knownCopy = 0;      // copy whose base object id we have recorded
    std::uintptr_t target = 0;     // the extra remote player's copy while the look is on it, else 0 (the canonical copy)
    int targetPeer = -1;
    std::uint32_t targetMotion = 0;
    std::uint32_t baseObject = 0;   // the copy's object id before any change
    std::uint32_t bladeWaiting = 0, bladeFor = 0, bladeGivenUp = 0, lastBlade = 0;
    std::uint64_t bladeSince = 0;
    bool wornFileMoved = false;        // a file the copy's look points into was moved; the look is applied again at the next
                                       // safe moment (the game's load wait or our spawn step)
    std::uintptr_t wornEntries[kWornSlotCount] = {}, wornAddresses[kWornSlotCount] = {};
    char wornName[kWornSlotCount][40] = {};  // each worn file's name when it was found (a freed entry's own name is gone)
    std::uintptr_t baseWeaponMotions = 0;  // the copy's Keyblade's base motion file (W_EX010.mset), restored at the Revert
    std::uintptr_t extraBlade = 0;       // the second Keyblade we built on the copy (copy+0xD68), 0 for none
    std::uint32_t extraBladeHandle = 0;  // its own handle, taken when built: the address alone can be a reused block
    std::uint64_t exceptionRetryAt = 0;   // after a caught fault in the look ask, the earliest next try (0 none)
    std::uint32_t exceptionRetryObj = 0;  // ... and the object it counts for
    unsigned exceptionRetries = 0;
    std::uint64_t reapplyAt = 0;      // when to put the copy's form look back on after our own Drive / Revert, 0 none
    std::uint64_t plainSince = 0;     // when the copy went plain for a shuffle, for the plain-look gap log (0 none)
    TakenBladeSlotKeep takenBladeSlotKeep{};
    WeaponPointerSnapshot weaponPointers[4096]{};
    unsigned weaponPointerCount = 0;
    bool weaponPointerSnapshot = false;
    // Per look: two looks refuse and re-ask different forms at once, and one shared set made them flip each other's gates.
    std::uint32_t heapRefusedLook = 0;     // the object HeapTooFullFor refused for room (logged once), 0 none
    std::uint64_t heapRetryAt = 0;         // when a refused ask is looked at again
    kh2coop::LookReask reask;              // the re-ask back-off of a failed look
    std::uint64_t effectListAt = 0;        // diagnostics: when to list the copy's effects after a look change, 0 for none
    std::uintptr_t lookCopy = 0;           // the copy the last real look change was on (ListCopyAfterLookChange)
    std::uint64_t askAuditAt = 0;          // when the wait branch last audited its ask's file-list entries (4 Hz)
    std::uint32_t pickedObject = 0;        // the Drive object pickedAt runs for (a retry of it keeps the clock)
    std::uint64_t pickedAt = 0;            // when the peer's current Drive look was picked (0 = the plain look)
    std::uint64_t reconcileAt = 0;         // when the reconcile net last asked again
    int reconcileTries = 0;                // ... and how often for this pick
    bool needBase = false;                 // two looks: both group slots are taken, so this look goes back to its base body first
    std::uint32_t needBaseFor = 0;         // ... the form it wants next (logged once)
};
LookState g_looks[2];
LookState* g_curLook = &g_looks[0];
inline LookState& L() { return *g_curLook; }
// Look 0 may be lent to a waiting extra friend (KH2COOP_LOOK0_LEND); counters for the log lines.
bool g_look0LendOn = false;
bool g_look0LendFix = true;  // KH2COOP_LOOK0_LEND_FIX=0 = keep the stale waits and the look 1 wording
unsigned g_look0Lends = 0, g_look0GiveBacks = 0, g_look0CanonWaits = 0;
constexpr int kLookCount = 2;
inline int CurLookIndex() { return static_cast<int>(g_curLook - g_looks); }
// The weapon-pointer snapshot of a layout (every actor's pointers into the files) lives in look 0 only.
inline LookState& SnapLook() { return g_looks[0]; }
// Runs body(k) with L() set to look k; L() is put back on every way out (a fault included).
template <typename Body>
void OnLook(int k, Body&& body) {
    LookState* const saved = g_curLook;
    g_curLook = &g_looks[k];
    __try {
        body(k);
    } __finally {
        g_curLook = saved;
    }
}
// ... for every look.
template <typename Body>
void EachLook(Body&& body) {
    for (int k = 0; k < kLookCount; ++k) OnLook(k, body);
}
// The ' [look 1]' tag log lines carry.
inline const char* LookTag() {
    static const char* const tags[2] = {" [look 0]", " [look 1]"};
    return tags[CurLookIndex() & 1];
}
bool g_lookOn = false;              // set at the first frame
int g_forcedForm = -1;              // form requested by the test command, -1 for none
kh2coop::LookTotals g_lookTotals;      // outcomes of the looks asked for, running totals
std::uint32_t g_groupObject[2] = {0, 0};  // per group slot: object id whose files we requested into it, 0 for none
std::uint64_t g_groupAskedAt[2] = {0, 0}; // when g_groupObject[slot] was set (tick ms)
// Per group slot, the looks that asked or joined it (bit k = look k), cleared with g_groupObject[slot]. A let-go of the
// slot exempts THESE looks' copies from the holder test, not whichever look happens to be ambient.
unsigned g_groupOwnerMask[2] = {0, 0};
unsigned g_letGoOwnerActed = 0, g_letGoUsedFile = 0, g_letGoKeptUsed = 0;  // tripwire counters (log lines carry them)
unsigned g_staleSlotsFreed = 0;           // table entries whose files were gone, zeroed (running total)
unsigned g_staleSlotTimeoutFreed = 0;     // entries zeroed by the 15 s time-out backstop
std::uint64_t g_postReleaseAt = 0;        // our release wait ended, the real drop is still to come (0 none)
bool g_postReleaseDropSeen = false;       // ... and the game's drop (<= 5050) ran since
std::uint64_t g_reaskWaitEnd = 0;         // when the release wait ended and the re-ask timers (reapplyAt) were set (0 none)
std::uint64_t g_reaskLastDropAt = 0;      // ... and the game's latest drop(<= 5050) since, which the re-ask is anchored on (0 none yet)
unsigned g_reaskDropAnchors = 0;          // ... how often a drop moved a re-ask timer (log counter)
unsigned g_postReleaseHolds = 0;          // times a look was held back by that guard
std::uintptr_t FormTarget() {
    if (L().target && PartyPlayersEnabled() && PartyPlayerForPeer(static_cast<unsigned>(L().targetPeer)) == L().target)
        return L().target;
    if (g_curLook != &g_looks[0]) return 0;  // the second look is on its extra copy or on none
    return ProxyResourceCloneActor();
}
// The object `copy` shows for `object` (a form body or the base body) in its player's look: the extra player's while the
// look is on their copy, else the canonical player's. It goes by player id because with 3-4 players the two-player
// peer's look is never set. In a two-player game an id past the party falls back to the peer's look.
std::uint32_t LookFor(std::uint32_t object, std::uintptr_t copy) {
    const int peer = L().target && L().target == copy ? L().targetPeer : PartyPlayersCanonicalPeer();
    return CharacterSkinObjectForPlayer(object, static_cast<unsigned>(peer));
}
std::uint32_t g_formBodies[11] = {};  // object ids of forms 1-10 in the game's state now (ReadFormBodies)
bool g_dropPending[2] = {false, false};  // release that slot as soon as the loader is idle
// A let-go that waits because the layout would move a file one of OUR actors holds (see ClearLookSlot).
ULONGLONG g_letGoWaitSince[2] = {0, 0}, g_letGoWaitNext[2] = {0, 0};
unsigned g_askWaits[2] = {0, 0};  // asks that returned "asked" because a slot's let-go waits
unsigned g_letGoWaits[2] = {0, 0};
// Waiting for the copy's second Keyblade asked on its own (body files already in). A look whose Keyblade never comes is
// applied without it (L().bladeGivenUp). L().bladeSince times the whole wait for L().bladeFor, the loader's wait too.
// L().lastBlade: the weapon object the last second Keyblade was built from (a layout repair rebuilds that one).
void ForgetBladeWait() {  // a room change or the look moving to another copy
    L().bladeWaiting = L().bladeFor = L().bladeGivenUp = L().lastBlade = 0;
    L().bladeSince = 0;
}
// An ended actor is deleted a few frames later and is updated until then (the second Keyblade at a Revert: its
// controller reads, releases and moves its motion file in one call, exe+0x3C7B89). So after ending one our files stay
// untouched (no drop, no request) until the blades leave the actor list: floor 150 ms and 4 frames, cap 500 ms
// (hold_files_rules.hpp).
struct HoldBlade { std::uintptr_t actor, instance; std::uint32_t object; bool alive; };
std::uint64_t g_holdSince = 0;  // when the newest hold was set, 0 none
unsigned g_holdFrameNo = 0, g_holdFrameAtSet = 0;  // game frames (HookWorldDraw) now / when it was set
HoldBlade g_holdBlades[kh2coop::hold_files::kTrackedBlades]{};
unsigned g_holdBladeCount = 0;
bool g_holdOverflow = false;       // more blades than tracked: the cap decides
bool g_holdBladesAlive = true;     // the tracked blades, read once per frame (HoldFrameUpdate)
bool g_holdEarlyLogged = false;
bool g_holdCapLogged = false;      // the "still alive at the cap" line was written for this hold
void NoteSlowLoad(const char* what, std::uint64_t ms, bool always);  // defined with the ended-Keyblade hold below
// slackMs: extra time after the hold. No actor walk here (HoldFrameUpdate did it).
bool FilesHeld(std::uint64_t slackMs = 0) {
    return !kh2coop::hold_files::HoldOver(GetTickCount64(), g_holdSince, slackMs, true, g_holdBladesAlive,
                                          g_holdFrameNo - g_holdFrameAtSet);
}
void HoldFrameUpdate();  // once per frame from HookWorldDraw (defined after InActorList)
bool g_loaderBusyNoted = false;
using PFN_DropGroups = void(__fastcall*)(int);
PFN_DropGroups g_realDropGroups = nullptr;
using PFN_RelocateFile = void(__fastcall*)(std::uintptr_t);
PFN_RelocateFile g_origPlaceFile = nullptr, g_origLoadWait = nullptr, g_realStartLoads = nullptr;
using PFN_Layout = void(__fastcall*)();
PFN_Layout g_realLayout = nullptr;
using PFN_RenderQueue = unsigned(__fastcall*)(unsigned char);
PFN_RenderQueue g_realRenderQueue = nullptr;
struct HeldLookActor { std::uintptr_t actor; std::uint32_t handle; bool shown; bool flash = false; };
// Room for six players: five copies with two weapons each, their summons and our second Keyblade.
constexpr unsigned kHeldLookMax = 32;
HeldLookActor g_heldLook[kHeldLookMax]{};
unsigned g_heldLookCount = 0;
bool IsWornEntry(std::uintptr_t entry);
bool g_newLookFilesRead = false;  // new look files are being read and the copies run on (HookStartLoads)
bool g_repairingLook = false;
std::uint64_t g_heldLookSince = 0;
// The file-list entries the copy's look points into (+0x920 model, +0x928, +0x930 motions) and their addresses when the
// look was applied; a layout that moves them leaves the copy on the old addresses. Slot [3] is the motion file of the
// copy's Keyblade (weapon+0x158), [4..6] the second Keyblade's set files, [7] its motion file.
// Second Keyblades we ended that the game has not deleted yet (20-50 ms later). The delete unlinks the render instance
// (+0x7B0) from its model's instance list (model +0xA88, in the model's file; exe+0x3B43C0 -> vtable +0x48 ->
// exe+0x1A5020), so a drop or layout that takes the model's file makes it walk off the list (exe+0x1A50DD). Their files
// are kept across the drop (OnLookDrop), the instance follows its model when the file moves (OnPlaceFileCall), and
// HookModelRelease puts it back on the list, because a moved model's list comes out empty.
struct DyingBlade { std::uintptr_t actor, instance, model, files[5]; ULONGLONG endedAt; std::uint32_t object;
                    std::uintptr_t modelFile; };
constexpr unsigned kDyingBlades = 8;
DyingBlade g_dyingBlades[kDyingBlades]{};
// The Drive's white shine on a copy whose look doesn't change (see GlowOnlyFrame): the peer's form change is noted and
// those effects are faded in three passes after it.
std::uint64_t g_releaseAt = 0;      // when the copy was sent back to its base look for a file-heap shuffle, 0 none pending
bool g_resetOwned = false;          // the shuffle's drop takes our groups: forget that we own them
int g_glowForm = 0;                 // the peer's form (1-6) seen last, 0 none
int g_glowPass = 3;                 // next pass to run, 3 = none pending
std::uint64_t g_glowPassAt[3] = {};
// Real look changes (each ends the old body's effects), counted per copy, so a change on one copy does not cancel the
// other copy's Drive-shine passes.
std::uint32_t g_lookChanges = 0;        // the canonical copy's
std::uint32_t g_targetLookChanges[2] = {0, 0};  // the look target's (L().target), per look so two borrowers don't cancel each other's shine-stop passes
std::uint32_t g_glowLookChanges = 0;  // g_lookChanges when the passes were set up
std::uintptr_t g_ourBodySeen = 0;       // diagnostics: our player's actor as last seen (a Drive replaces it)
std::uint64_t g_ourWeaponLogAt = 0;   // diagnostics: when to log our new body's weapons, 0 for none

// One volatile load of a `Value` from game memory.
template <typename Value>
Value Read(std::uintptr_t address) {
    const volatile Value* source = reinterpret_cast<const volatile Value*>(address);
    return *source;
}

// A game function at exe base + rva, as the pointer type `Signature`.
template <typename Signature>
Signature Fn(std::uintptr_t rva) {
    return reinterpret_cast<Signature>(GameBase() + rva);
}

using VoidOnPointer = void(__fastcall*)(std::uintptr_t);

// Resolves a game handle (actor, resource or effect group link) to its pointer.
std::uintptr_t ByHandle(std::uint32_t handle) {
    return Fn<std::uintptr_t(__fastcall*)(std::uint32_t)>(kResolveHandle)(handle);
}

// The actor after a in the actor list.
std::uintptr_t NextActor(std::uintptr_t a) {
    return ByHandle(Read<std::uint32_t>(a + kActorNextLink));
}

// True for a body with weapon actors at +0xD60/+0xD68: its object entry (+0x918) is type 0 (Sora, forms, copies, looks)
// or type 1 (party members). On other actors those words are something else: a weapon actor is only 0xC10 bytes (built
// by exe+0x3D7C70), so its +0xD60 is past its end and following it faults.
bool HoldsWeaponSlots(std::uintptr_t actor) {
    const std::uintptr_t row = Read<std::uintptr_t>(actor + 0x918);
    if (!IsObjectEntry(row)) return false;
    const std::uint8_t type = Read<std::uint8_t>(row + 4);
    return type == 0 || type == 1;
}

// Calls visit(effect) for every effect of every effect group. The following link is read before the visit, so a visit
// may stop the effect it is given.
template <typename Visit>
void ForEachEffect(Visit&& visit) {
    std::uintptr_t group = Read<std::uintptr_t>(GameBase() + kEffects);
    for (int g = 0; group && g < 4096; ++g) {
        std::uintptr_t effect = Read<std::uintptr_t>(group + 0x18);
        for (int k = 0; effect && k < 4096; ++k) {
            const std::uintptr_t following = ByHandle(Read<std::uint32_t>(effect + 0x74));
            visit(effect);
            effect = following;
        }
        group = ByHandle(Read<std::uint32_t>(group + 0x28));
    }
}

// The Drive Forms' body ids depend on the game's state: the prologue's Valor is 0x323, the field's 0x55, and Halloween
// Town (0x3e6..), Christmas Town (0x956..) and Space Paranoids (0x669..) have their own. So the table is read again
// after a room change and when a body matches no form (once per body until the next read).
bool g_formBodiesStale = true;
std::uint32_t g_formMisses[4] = {};  // bodies that matched no form since the last read
unsigned g_formMissNext = 0;

void ReadFormBodies(const char* why) {
    std::uint32_t fresh[11] = {};
    for (int slot = 1; slot <= 10; ++slot) fresh[slot] = CharacterBaseForm(slot);
    const bool changed = std::memcmp(fresh, g_formBodies, sizeof(fresh)) != 0;
    std::memcpy(g_formBodies, fresh, sizeof(fresh));
    g_formBodiesStale = false;
    for (auto& miss : g_formMisses) miss = 0;
    if (changed)
        LogLine("form look: form objects 1-10 (%s): %#x %#x %#x %#x %#x %#x %#x %#x %#x %#x", why, fresh[1], fresh[2],
            fresh[3], fresh[4], fresh[5], fresh[6], fresh[7], fresh[8], fresh[9], fresh[10]);
}

// The object id of a Drive Form's body (1-10) in the game's state now.
std::uint32_t ObjectForForm(int formIndex) {
    if (g_formBodies[1] == 0) ReadFormBodies("first use");
    else if (g_formBodiesStale) ReadFormBodies("the room changed");
    const bool inRange = formIndex >= 1 && formIndex <= 10;
    return inRange ? g_formBodies[formIndex] : 0;
}

// Which Drive Form (1-10) an object is the body of, 0 when none.
int FormIndexOf(std::uint32_t object) {
    const std::uint32_t body = CharacterBaseObject(object);
    if (body == 0) return 0;
    const auto lookUp = [body]() {
        int found = 0;
        for (int slot = 1; slot <= 10 && found == 0; ++slot) {
            if (ObjectForForm(slot) == body) found = slot;
        }
        return found;
    };
    int form = lookUp();
    if (form != 0) return form;
    bool triedAlready = false;
    for (const std::uint32_t miss : g_formMisses) triedAlready = triedAlready || miss == body;
    if (triedAlready) return 0;
    ReadFormBodies("a body matched no form");
    form = lookUp();
    if (form == 0) g_formMisses[g_formMissNext++ % 4] = body;
    return form;
}

// One log line per look outcome, with running totals (tools/test_chaos_endurance.py reads the rate).
void NoteLookOutcome(kh2coop::LookOutcome outcome, std::uint32_t obj, const char* extra = "") {
    kh2coop::NoteLookOutcome(g_lookTotals, outcome);
    const unsigned* n = g_lookTotals.n;
    LogLine("form look outcome: %s (object %#x, form %d)%s: totals shown=%u room-refused=%u files-timed-out=%u no-entry=%u "
        "swap-failed=%u blade-given-up=%u gate-ended=%u%s", kh2coop::LookOutcomeName(outcome), obj, FormIndexOf(obj), extra, n[0], n[1],
        n[2], n[3], n[4], n[5], n[6], LookTag());
}

// The display name stored inside a file-list entry (text begins 8 bytes in).
const char* FileNameOfEntry(std::uintptr_t fileEntry) {
    const std::uintptr_t textAt = fileEntry + 8;
    return reinterpret_cast<const char*>(textAt);
}

// The resource list entry after `res`.
std::uintptr_t FollowResLink(std::uintptr_t res) {
    const std::uint32_t link = Read<std::uint32_t>(res + 0x70);
    return ByHandle(link);
}

// A file entry the game still has: in the resource list and loaded (state 3). An entry freed by a layout (a dropped
// group) is freed memory (0xEFACCAFE...): its name, place and size mean nothing.
bool LiveResource(std::uintptr_t r) {
    if (!r) return false;
    for (std::uintptr_t e = Read<std::uintptr_t>(GameBase() + kFileListHead); e; e = FollowResLink(e))
        if (e == r) return Read<std::uint8_t>(r + 1) == 3;
    return false;
}

void ClearTimedEffectSlot(std::uintptr_t inst, std::uintptr_t owner);  // defined below, with the stops

// Lists, and with `stop` fades out, the effects owned by the copy (+0x50). At a body swap the game carries the old
// body's effects over (exe+0x2C4480) except those whose definition (+0x48) has bit 0x200 at +0x10, which end with the
// old body. The copy never changes body, so such effects (the Drive's white shine) would last the whole form.
void DuplicateBodyEffects(std::uintptr_t copy, bool stop) {
    int total = 0, endWithBody = 0, faded = 0;
    ForEachEffect([&](std::uintptr_t fx) {
        if (Read<std::uintptr_t>(fx + 0x50) != copy) return;
        ++total;
        const std::uintptr_t def = Read<std::uintptr_t>(fx + 0x48);
        const std::uintptr_t inst = Read<std::uintptr_t>(fx + 0x40);
        const std::uint32_t defFlags = def ? Read<std::uint32_t>(def + 0x10) : 0;
        const std::uint32_t instFlags = inst ? Read<std::uint32_t>(inst + 0xC) : 0;
        const bool endsWithBody = (defFlags & 0x200) != 0;
        const bool alive = inst && !(instFlags & 0x100000);
        endWithBody += endsWithBody ? 1 : 0;
        if (total <= 16) {
            const char* note = !endsWithBody ? ""
                               : (stop && alive) ? " (ends with the old body: fades out)"
                                                 : " (ends with the old body)";
            LogLine("form look:   copy effect %p def %p flags %#x, instance %p flags %#x%s", reinterpret_cast<void*>(fx),
                reinterpret_cast<void*>(def), defFlags, reinterpret_cast<void*>(inst), instFlags, note);
        }
        const bool fadeIt = stop && endsWithBody && alive && Read<std::uintptr_t>(inst + 0x30) != 0;
        if (!fadeIt) return;
        Fn<VoidOnPointer>(kEffectFadeOut)(inst);
        ClearTimedEffectSlot(inst, copy);
        ++faded;
    });
    LogLine("form look: the copy's effects: %d, %d of the kind that ends with the old body, %d fading out", total, endWithBody,
        faded);
}

bool ReadableRange(std::uintptr_t p, std::size_t n);

// The game's dead queue (exe+0x2A171D8, a raw pointer, linked through +0xA90 like the active list) holds actors taken off
// the active list but not yet destroyed: they still hold their files. Every walk for holders goes through
// ForEachActorRoot (tested by tools/test_actor_roots.cpp): the active list, then the queue.
constexpr std::uintptr_t kDeadQueueHead = 0x2A171D8;
unsigned g_deadWalks = 0, g_deadWalksHit = 0, g_deadVisited = 0, g_deadBroken = 0, g_deadNotedTotal = 0;
void NoteDeadQueueWalk(const char* site, const kh2coop::actor_roots::Stats& st) {
    ++g_deadWalks;
    if (st.deadBroken && kh2coop::file_release::ShouldLogGuard(++g_deadBroken))
        LogLine("actor walk (%s): the dead queue walk stopped on an unreadable or repeated entry after %d actors (#%u)", site,
                st.dead, g_deadBroken);
    if (st.dead <= 0) return;
    g_deadVisited += static_cast<unsigned>(st.dead);
    if (kh2coop::file_release::ShouldLogGuard(++g_deadWalksHit))
        LogLine("actor walk (%s): %d actor(s) on the game's dead queue (ended, destroyed next frame) were visited too; %u of %u walks "
                "found some (#%u)", site, st.dead, g_deadWalksHit, g_deadWalks, g_deadWalksHit);
}
// noinline: the walk's arrays must not sit in the frame of OnPlaceFileCall, which the game re-enters per file.
template <class Visit>
__declspec(noinline) kh2coop::actor_roots::Stats ForEachActorRoot(const char* site, int budget, Visit&& visit) {
    const std::uintptr_t base = GameBase();
    const kh2coop::actor_roots::Stats st = kh2coop::actor_roots::WalkActorRoots(
        Read<std::uint64_t>(base + kListHead), Read<std::uint64_t>(base + kDeadQueueHead), true, budget,
        [](std::uint64_t a) { return static_cast<std::uint64_t>(NextActor(static_cast<std::uintptr_t>(a))); },
        [](std::uint64_t a) { return ReadableRange(static_cast<std::uintptr_t>(a), 0xD80); }, visit);
    NoteDeadQueueWalk(site, st);
    return st;
}
// The queue's length, for the move lines. noinline for the same reason: the walk holds a 4 KB array.
__declspec(noinline) int DeadQueueLength() {
    return kh2coop::actor_roots::WalkActorRoots(
        0, Read<std::uint64_t>(GameBase() + kDeadQueueHead), true, 1,
        [](std::uint64_t a) { return static_cast<std::uint64_t>(NextActor(static_cast<std::uintptr_t>(a))); },
        [](std::uint64_t a) { return ReadableRange(static_cast<std::uintptr_t>(a), 0xD80); }, [](std::uint64_t, bool) { return true; }).dead;
}

// A weapon keeps its trail effect at +0xC00 and stops it again when it ends (exe+0x3EF4D0 -> exe+0x2BE8A0). An effect we
// stop is freed soon after and that second stop would read freed memory, so the owner forgets it.
void ForgetStopped(std::uintptr_t owner, std::uintptr_t inst) {
    if (owner && ReadableRange(owner + 0xC00, 8) && Read<std::uintptr_t>(owner + 0xC00) == inst)
        *reinterpret_cast<std::uintptr_t*>(owner + 0xC00) = 0;
}

// A player-type actor's update (exe+0x3D68B0) keeps one timed effect at +0xD38 (countdown at +0xD40). When it ends, or
// +0x18C bit 14 is set, it fades that instance (exe+0x2BE8F0, no check on its particle system) and clears the slot. So
// after every fade or stop of ours, clear the slot of whoever holds that instance. Only if it equals the instance:
// enemies keep the attacker handle at +0xD38 (exe+0x411300).
constexpr std::uintptr_t kTimedEffectSlot = 0xD38;
constexpr int kTimedSlotLogMax = 8;
int g_timedSlotLogged = 0;

void ClearTimedEffectSlot(std::uintptr_t inst, std::uintptr_t owner) {
    if (!inst) return;
    int cleared = 0;
    auto clearIf = [&](std::uintptr_t actor) {
        if (!actor || !ReadableRange(actor + kTimedEffectSlot, 8)) return;
        auto* slot = reinterpret_cast<std::uintptr_t*>(actor + kTimedEffectSlot);
        if (*slot != inst) return;
        *slot = 0;
        if (++cleared, g_timedSlotLogged < kTimedSlotLogMax) {
            ++g_timedSlotLogged;
            LogLine("form look: cleared the timed-effect slot (+0xD38) of actor %p: instance %p was stopped by us",
                reinterpret_cast<void*>(actor), reinterpret_cast<void*>(inst));
        }
    };
    clearIf(owner);  // the usual holder
    // The dead queue too: an actor that ended this frame still has its slot read until it is destroyed.
    ForEachActorRoot("timed-effect-slot", 512, [&](std::uintptr_t a, bool) {
        if (a != owner) clearIf(a);
        return true;
    });
}

// Hard-stops every effect of `owner` (+0x50) that has a particle system (instance +0x30), fading ones too (+0xC holds
// 0x10001): they still read their definition from the file. For the second Keyblade we end or whose files move.
int StopEffectsOwnedBy(std::uintptr_t owner) {
    int affected = 0;
    ForEachEffect([&](std::uintptr_t fx) {
        const std::uintptr_t inst = Read<std::uintptr_t>(fx + 0x40);
        const bool ours = Read<std::uintptr_t>(fx + 0x50) == owner;
        if (!ours || !inst || !Read<std::uintptr_t>(inst + 0x30)) return;
        Fn<VoidOnPointer>(kEffectHardStop)(inst);
        ForgetStopped(owner, inst);
        ClearTimedEffectSlot(inst, owner);
        ++affected;
    });
    return affected;
}

// Calls visit(instance) for every live effect instance (kEffectInstances). The next link is read before the visit, so
// a visit may stop the instance it is given.
template <typename Visit>
void ForEachEffectInstance(Visit&& visit) {
    std::uintptr_t inst = Read<std::uintptr_t>(GameBase() + kEffectInstances);
    for (int k = 0; inst && k < 4096; ++k) {
        const std::uint32_t nextHandle = Read<std::uint32_t>(inst + 0x40);
        const std::uintptr_t following = nextHandle ? ByHandle(nextHandle) : 0;
        visit(inst);
        inst = following;
    }
}

// An effect instance that still reads data in [from, from + size): not kind 4, with a particle system and its data
// (+0x20) in the range. An ended one (+0xC 0x10001) still reads until a hard stop clears +0x30.
bool InstanceReadsRange(std::uintptr_t inst, std::uintptr_t from, std::uintptr_t size) {
    if (Read<std::uint32_t>(inst + 8) == 4) return false;
    const std::uintptr_t data = Read<std::uintptr_t>(inst + 0x20);
    return data >= from && data - from < size && Read<std::uintptr_t>(inst + 0x30) != 0;
}

// Stops at once every effect reading a file that is about to move, ANY relocating file: those with their definition
// (+0x48) in [from, from + size) and every live instance with its data (+0x20) there. The game's own move
// (exe+0x39E690) patches some pointers into a file (exe+0x12DF90) but not these, the effect step would read the old
// place (exe+0x4B0242, exe+0x2C164B), and the readers need not be owned (+0x50) by the actor whose file moves.
int StopEffectsInRange(std::uintptr_t from, std::uintptr_t size, const char* file) {
    int hits = 0;
    ForEachEffect([&](std::uintptr_t fx) {
        const std::uintptr_t def = Read<std::uintptr_t>(fx + 0x48);
        const std::uintptr_t inst = Read<std::uintptr_t>(fx + 0x40);
        const bool inRange = def >= from && def < from + size;
        if (!inRange || !inst || !Read<std::uintptr_t>(inst + 0x30)) return;
        Fn<VoidOnPointer>(kEffectHardStop)(inst);
        const std::uintptr_t owner = Read<std::uintptr_t>(fx + 0x50);
        ForgetStopped(owner, inst);
        ClearTimedEffectSlot(inst, owner);
        if (++hits <= 4)
            LogLine("form look:   effect %p (owner %p) reads %.40s, about to move: stopped", reinterpret_cast<void*>(fx),
                reinterpret_cast<void*>(owner), file);
    });
    ForEachEffectInstance([&](std::uintptr_t inst) {
        if (!InstanceReadsRange(inst, from, size)) return;
        Fn<VoidOnPointer>(kEffectHardStop)(inst);
        const std::uintptr_t pack = Read<std::uintptr_t>(inst + 0x10);
        const std::uintptr_t owner = pack > 0x80 ? pack - 0x80 : 0;  // the pack lives at actor + 0x80
        ForgetStopped(owner, inst);
        ClearTimedEffectSlot(inst, owner);
        if (++hits <= 6)
            LogLine("form look:   effect instance %p (actor %p) has its data in %.40s, about to move: stopped",
                reinterpret_cast<void*>(inst), reinterpret_cast<void*>(owner), file);
    });
    return hits;
}

// The live effect instances that still read data in [from, from + size) (after a move: the file's old place).
int InstancesReadingRange(std::uintptr_t from, std::uintptr_t size) {
    int n = 0;
    ForEachEffectInstance([&](std::uintptr_t inst) {
        if (InstanceReadsRange(inst, from, size)) ++n;
    });
    return n;
}

// The name of the loaded file that starts at `place`: "-" for no place, "?" when no file does.
const char* FileNameAt(std::uintptr_t address) {
    if (address == 0) return "-";
    for (std::uintptr_t res = Read<std::uintptr_t>(GameBase() + kFileListHead); res != 0; res = FollowResLink(res)) {
        if (Read<std::uintptr_t>(res + 0x58) != address) continue;
        return reinterpret_cast<const char*>(res + 4);
    }
    return "?";
}

// Diagnostics: logs an actor's weapon actors, their objects and the files their resource sets hold.
void TraceWeaponSlots(std::uintptr_t holder, const char* label) {
    const std::uint32_t ownObject = Read<std::uint32_t>(holder + kSetObjectOffset);
    LogLine("form look: %s (object %#x) weapons:", label, ownObject);
    for (int slot = 0; slot < 2; ++slot) {
        const std::uintptr_t weapon = Read<std::uintptr_t>(holder + kWeaponOffsets[slot]);
        if (weapon == 0) {
            LogLine("form look:   weapon %d: none", slot);
            continue;
        }
        const auto fileAtOffset = [weapon](std::uintptr_t offset) { return FileNameAt(Read<std::uintptr_t>(weapon + offset)); };
        const char* const first = fileAtOffset(0x920);
        const char* const second = fileAtOffset(0x928);
        const char* const third = fileAtOffset(0x930);
        const char* const motions = fileAtOffset(kMotionContextOffset);
        const std::uint32_t weaponObject = Read<std::uint32_t>(weapon + kSetObjectOffset);
        const std::uintptr_t owner = Read<std::uintptr_t>(weapon + 0xBF8);
        const std::uint32_t flags = Read<std::uint32_t>(weapon + 0x124);
        LogLine("form look:   weapon %d %p: object %#x, files %.40s | %.40s | %.40s, motions in use %.40s, owner %p, "
            "flags +0x124 %#x", slot, reinterpret_cast<void*>(weapon), weaponObject, first, second, third, motions,
            reinterpret_cast<void*>(owner), flags);
    }
}

// Starts the game's layout pass and file reads without waiting. If it moves the copy's files, the move hook records that
// and the spawn step applies the look again.
unsigned g_layoutCount = 0;  // layouts run
int g_ownLayoutDepth = 0;  // > 0 while a layout started by BeginLookLoads runs (HookLayout checks the loader then)
void BeginLookLoads() {
    // CountedCall uses __try/__finally: with /EHsc a fault caught further out would leak the depth, and every later
    // game-started layout would look like ours.
    kh2coop::layout_gate::CountedCall(g_ownLayoutDepth, [] { Fn<VoidOnPointer>(kStartLoads)(0); });
}

// True while the loader has nothing in flight (the check of exe+0x39E340); the heap may only be laid out then.
bool IsLoaderQuiet() {
    if (Read<std::uint64_t>(GameBase() + kReaderActive) != 0) return false;
    if (Fn<std::uint8_t(__fastcall*)()>(kLoaderBusyProbe)() != 0) return false;
    for (std::uintptr_t res = Read<std::uintptr_t>(GameBase() + kFileListHead); res != 0; res = FollowResLink(res)) {
        const std::uint8_t state = Read<std::uint8_t>(res + 1);
        const int group = Read<int>(res + 0x48);
        const bool inFlight = state != 0 && state != 3;
        if (group < 10000 && inFlight) return false;
    }
    return true;
}

// An open menu reads files of its own (groups 5100 up: the Journal's texts and pictures, a page's models) through plain
// pointers nothing puts right. A file that comes or goes in front of them moves them, and behind a live menu the field asks
// for a friend's Drive Form or the host's enemies as always.
bool MenuFilesInUse() {
    if (!MenuIsOpen()) return false;
    for (std::uintptr_t res = Read<std::uintptr_t>(GameBase() + kFileListHead); res != 0; res = FollowResLink(res)) {
        const int group = Read<int>(res + 0x48);
        if (group >= 5100 && group < 10000) return true;
    }
    return false;
}

// The last file load the mod sent (GetTickCount64), see ModLoadGateOpen.
constexpr std::uint64_t kModLoadGapMs = 250;
std::uint64_t g_modLoadSentMs = 0;
unsigned g_modLoadSentLogs = 0;
}  // namespace

// Every load the mod sends waits for this: two loads in one tick run the second layout over the first one's reads
// (loader fault exe+0x3A62C4). Needs the loader quiet, no ended Keyblade waiting for deletion, no open menu with files behind
// the mod's, and kModLoadGapMs since the last mod load (a load just sent may not read as busy yet).
bool ModLoadGateOpen() {
    const std::uint64_t now = GetTickCount64();
    if (g_modLoadSentMs != 0 && now < g_modLoadSentMs + kModLoadGapMs) return false;
    if (FilesHeld() || MenuFilesInUse()) return false;
    return IsLoaderQuiet();
}

bool CopyWearsFormLook();  // defined below

void ModLoadSent() {
    g_modLoadSentMs = GetTickCount64();
    if (g_modLoadSentLogs < 12) {
        ++g_modLoadSentLogs;
        LogLine("file loads: a mod load went out; the loader reads %s right after it",
            IsLoaderQuiet() ? "quiet" : "busy");
    }
}

void ModLoadStart() {
    BeginLookLoads();
    ModLoadSent();
}

namespace {

void SetLookShown(std::uintptr_t actor, bool shown) {
    const auto handler = Fn<std::uintptr_t(__fastcall*)(std::uint32_t)>(kResolveHandle)(Read<std::uint32_t>(actor));
    const auto vtable = Read<std::uintptr_t>(handler);
    const auto method = Read<std::uintptr_t>(vtable + (shown ? 0x88 : 0x80));
    reinterpret_cast<void(__fastcall*)(std::uintptr_t, std::uintptr_t)>(method)(handler, actor);
}

// The render queue (exe+0x1A0460, once a frame) of the frame that first holds an actor can still carry its bindings into
// files the layout is moving (renderer faults exe+0x1A50DD, exe+0x1A52E0), so that queue and one more are reset
// undrawn. Later frames queue nothing of a held actor and are drawn. HookPresent does not show the undrawn frames.
// Test setting KH2COOP_TEST_RENDER_SKIPS: skipped queues per hold.
unsigned RenderSkipsPerHold() {
    static const int n = SettingInt("KH2COOP_TEST_RENDER_SKIPS", 2);
    return n > 0 && n <= 600 ? static_cast<unsigned>(n) : 2u;
}
unsigned g_renderSkipsOwed = 0, g_renderSkipsThisHold = 0;
unsigned g_presentsHeldThisHold = 0;  // of those, frames not shown (HookPresent)

void HoldLookActor(std::uintptr_t actor) {
    if (!actor) return;
    for (unsigned i = 0; i < g_heldLookCount; ++i) if (g_heldLook[i].actor == actor) return;
    if (g_heldLookCount == kHeldLookMax) {
        static unsigned logged = 0;
        if (logged++ < 5) LogLine("form look: the held-actor list is full (%u): actor %p not held", kHeldLookMax,
                                  reinterpret_cast<void*>(actor));
        return;
    }
    // A refused actor has neither the hold nor the hit guard.
    static unsigned refused = 0;
    if (freed_actor::IsDying(Read<unsigned>(actor + 0x120))) {
        if (++refused <= 8) LogLine("form look: actor %p not held: it is flagged dead (no hold, no hit guard; total %u)",
                                    reinterpret_cast<void*>(actor), refused);
        return;
    }
    const auto handle = Fn<std::uint32_t(__fastcall*)(std::uintptr_t)>(0x4AD240)(actor);
    if (Fn<std::uintptr_t(__fastcall*)(std::uint32_t)>(kResolveHandle)(handle) != actor) {
        if (++refused <= 8) LogLine("form look: actor %p not held: its handle does not resolve to it (no hold, no hit guard; "
                                    "total %u)", reinterpret_cast<void*>(actor), refused);
        return;
    }
    // The game's body hide/show (exe+0x404C60/0x404C70) owns visibility bit 0x100. Actors already hidden stay hidden.
    const bool shown = !(Read<unsigned>(actor + 0x124) & 0x100);
    if (shown) SetLookShown(actor, false);
    // The hide only reaches the draw through the render step (exe+0x3CC3D0: draw node +0x7B0, +0x118 bit 0x4 = drawn),
    // which already ran this frame, so clear the bit here too.
    *reinterpret_cast<unsigned*>(actor + 0x8C8) &= ~4u;
    g_heldLook[g_heldLookCount++] = {actor, handle, shown};
    g_renderSkipsOwed = RenderSkipsPerHold();
}

bool HeldActor(std::uintptr_t actor) {
    for (unsigned i = 0; i < g_heldLookCount; ++i)
        if (g_heldLook[i].actor == actor) return true;
    return false;
}

// exe+0x3B50F0(actor, bone, out) gives a bone matrix through the actor's model (exe+0x1A7AF0); spec 0x4000 is the actor's
// own matrix and place (+0x40, +0x670), no model. Effects ask their owner's bone every frame (exe+0x2C42F6 -> 0x2C6103),
// which would read a held actor's moving model (exe+0x1A7B9A), so a held actor's bones are its own place. Its effects
// are not stopped instead: the game keeps effect pointers in unknown places.
constexpr std::uintptr_t kActorBone = 0x3B50F0;
constexpr std::uint8_t kActorBoneBytes[] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x08, 0x48,
                                            0x89, 0x70, 0x10, 0x48, 0x89, 0x78, 0x18, 0x55};
using PFN_ActorBone = float(__fastcall*)(std::uintptr_t, std::uint64_t, std::uintptr_t);
PFN_ActorBone g_realActorBone = nullptr;
// A weapon bone (0x4003..0x4008) of a two-weapon body reads the owner's slot (+0xD60 / +0xD68) with no null check
// (exe+0x3B5D57), and an ended weapon's teardown zeroes its slot even if a successor is in it (weapon_slot_rules.hpp).
// Second line behind the walk put-back (FormSkinAfterActorUpdate): an empty slot's bone is the actor's own place.
unsigned g_boneSlotGuardActs = 0;  // >0 = the walk put-back missed a case
bool g_inWalkPutBack = false;  // set while FormSkinAfterActorUpdate runs, so PutBackSecondBladeOfLook counts its put-backs
unsigned g_walkPutBacks = 0, g_walkPutBackChecks = 0;
float __fastcall HookActorBone(std::uintptr_t actor, std::uint64_t spec, std::uintptr_t out) {
    if (g_heldLookCount && !(spec & 0x4000) && HeldActor(actor)) {
        static unsigned logged = 0;
        if (logged++ < 10)
            LogLine("form look: a bone of the held actor %p asked for while its files move: its own place instead",
                reinterpret_cast<void*>(actor));
        return g_realActorBone(actor, 0x4000, out);
    }
    if (kh2coop::weapon_slot::IsWeaponBoneSpec(spec)) {  // one compare for every other bone
        const std::uint32_t flags = Read<std::uint32_t>(actor + 0x6C8);
        const std::uint64_t slot = (flags & kh2coop::weapon_slot::kTwoWeaponFlag)
                                       ? Read<std::uint64_t>(actor + kWeaponOffsets[kh2coop::weapon_slot::SlotOfSpec(spec)])
                                       : 1;
        if (kh2coop::weapon_slot::BoneGuard(spec, flags, slot) == kh2coop::weapon_slot::BoneAction::OwnPlace) {
            ++g_boneSlotGuardActs;
            if (g_boneSlotGuardActs <= 10)
                LogLine("form look: BONE SLOT GUARD: bone %#llx of actor %p asked for while its weapon slot %u is empty (exe+0x3B5D57): "
                    "its own place instead (%u so far; the walk put-back missed this one)", static_cast<unsigned long long>(spec),
                    reinterpret_cast<void*>(actor), kh2coop::weapon_slot::SlotOfSpec(spec), g_boneSlotGuardActs);
            return g_realActorBone(actor, 0x4000, out);
        }
    }
    return g_realActorBone(actor, spec, out);
}

bool InActorList(std::uintptr_t actor);
bool BladeIsOurs(std::uintptr_t blade, std::uint32_t handle);
bool ExtraBladeIsOurs();
void PutBackOurSecondBlade();

void HoldRemoteLooks() {
    const bool first = !g_heldLookCount;
    PutBackOurSecondBlade();  // before the slots are read
    // Our second Keyblade also when out of its copy's slot: an ended Keyblade's teardown empties the slot, which may hold
    // the successor by then, and that one would be drawn through a re-read model file (exe+0x1AF8E8).
    for (int k = 0; k < kLookCount; ++k)
        if (g_looks[k].extraBlade && BladeIsOurs(g_looks[k].extraBlade, g_looks[k].extraBladeHandle)) HoldLookActor(g_looks[k].extraBlade);
    auto hold = [](std::uintptr_t actor) {
        if (!actor) return;
        HoldLookActor(actor);
        for (auto slot : kWeaponOffsets) HoldLookActor(Read<std::uintptr_t>(actor + slot));
    };
    hold(ProxyResourceCloneActor());
    for (unsigned peer = 0; peer < kPartyPlayerCount; ++peer) hold(PartyPlayerForPeer(peer));
    // Other players' summons shown here (summon_sync.cpp): a layout can move their model files too.
    std::uintptr_t summons[kStandInsAtMost]{};
    const unsigned summonCount = SummonSyncStandInActors(summons, kStandInsAtMost);
    for (unsigned i = 0; i < summonCount; ++i) HoldLookActor(summons[i]);
    if (first && g_heldLookCount) {
        g_heldLookSince = GetTickCount64();
        LogLine("form look: holding %u remote body/weapon actors for resource relocation", g_heldLookCount);
    }
}

// The world draw (exe+0x19F170) reads each queued entry's instance model (+0x20, then +0x8) before drawing it
// (exe+0x19F5E0, exe+0x19FB90). Entries a held actor queued earlier in the frame may point at a model file being re-read,
// so they are taken out of this frame's lists and out of the shadow jobs (exe+0xAC1C68, 0x748 each: +0x0 zero-ended
// caster array, +0x8 instance drawn; exe+0x1AF5C0 reads a caster's model). A job drawing a held instance is cleared the
// way the draw clears a done one.
using PFN_WorldDraw = void(__fastcall*)();
PFN_WorldDraw g_realWorldDraw = nullptr;
unsigned g_heldDrawsDropped = 0;

// An ended Keyblade not yet deleted (DyingBlade) is left out of the draw too: its model and texture stay bound at the old
// places when a layout moves them (exe+0x19E6C0). Taken once per frame (StillDying walks the actor list).
bool StillDying(DyingBlade& d);
std::uintptr_t g_dyingInstances[kDyingBlades]{};
unsigned g_dyingInstanceCount = 0;

// The held actors' render instances, taken once per frame, only from blocks that still carry the handle we took: a freed
// and re-used one would give an instance word from another actor's data.
std::uintptr_t g_heldInstances[kHeldLookMax]{};
unsigned g_heldInstanceCount = 0;
void RefreshHeldInstances() {
    g_heldInstanceCount = 0;
    for (unsigned i = 0; i < g_heldLookCount; ++i) {
        const HeldLookActor& held = g_heldLook[i];
        // Resolving reads only the handle table: the game's encoder (exe+0x4AD240) would read a possibly freed block and
        // may register a handle for it. A fault skips only this entry.
        __try {
            if (!kh2coop::blade_end::HeldStillOurs(held.handle, held.handle ? ByHandle(held.handle) : 0, held.actor)) continue;
            const std::uintptr_t instance = Read<std::uintptr_t>(held.actor + kInstanceOffset);
            if (instance) g_heldInstances[g_heldInstanceCount++] = instance;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
}

bool HeldInstance(std::uintptr_t instance) {
    for (unsigned i = 0; i < g_heldInstanceCount && instance; ++i)
        if (g_heldInstances[i] == instance) return true;
    for (unsigned i = 0; i < g_dyingInstanceCount && instance; ++i)
        if (g_dyingInstances[i] == instance) return true;
    return false;
}

void LeftOut(const char* what, std::uintptr_t instance) {
    if (g_heldDrawsDropped++ < 16)
        LogLine("form look: a held actor's %s of instance %p left out of this frame", what, reinterpret_cast<void*>(instance));
}

void __fastcall HookWorldDraw() {
    HoldFrameUpdate();
    g_dyingInstanceCount = 0;
    RefreshHeldInstances();
    __try {
        for (auto& d : g_dyingBlades)
            if (StillDying(d) && d.instance) g_dyingInstances[g_dyingInstanceCount++] = d.instance;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_dyingInstanceCount = 0;
    }
    if (g_heldLookCount || g_dyingInstanceCount) {
        __try {
            for (std::uintptr_t head : kDrawLists) {
                auto* link = reinterpret_cast<std::uintptr_t*>(GameBase() + head);
                for (int n = 0; *link && n < 8192; ++n) {
                    const std::uintptr_t entry = *link, instance = Read<std::uintptr_t>(entry);
                    if (!HeldInstance(instance)) {
                        link = reinterpret_cast<std::uintptr_t*>(entry + 0x20);
                        continue;
                    }
                    *link = Read<std::uintptr_t>(entry + 0x20);
                    LeftOut("draw", instance);
                }
            }
            const std::uintptr_t jobs = Read<std::uintptr_t>(GameBase() + kDrawJobs);
            const unsigned count = Read<unsigned>(GameBase() + kDrawJobCount);
            for (unsigned j = 0; jobs && j < count && j < 4096; ++j) {
                auto* job = reinterpret_cast<std::uintptr_t*>(jobs + j * 0x748ull);
                if (HeldInstance(job[1])) {
                    LeftOut("shadow job", job[1]);
                    job[0] = job[1] = job[2] = 0;
                    continue;
                }
                auto* casters = reinterpret_cast<std::uintptr_t*>(job[0]);
                if (!job[1] || !casters) continue;
                unsigned kept = 0, k = 0;
                for (; k < 4096 && casters[k]; ++k) {
                    const std::uintptr_t instance = Read<std::uintptr_t>(casters[k]);
                    if (HeldInstance(instance)) {
                        LeftOut("shadow", instance);
                        continue;
                    }
                    casters[kept++] = casters[k];
                }
                if (kept != k) casters[kept] = 0;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    g_realWorldDraw();
}

std::uintptr_t EntryStartingAt(std::uintptr_t place);
// A held actor skips the update, so also the pose step (exe+0x3C6AA0) that points its instance's motion word
// (instance+0x28) at the current motion. After a layout moved its motion file the word names old data, and a cross-fade
// clones it through file bytes as a vtable. Clearing ctrl+0x168 bit 1 ("the instance holds a pose") makes the game skip
// the clone and rebuild the pose. Call for every released actor and after a Keyblade's motion set changes.
unsigned g_poseResets = 0, g_poseStale = 0;
struct PoseWords { std::uint32_t flags; std::uintptr_t instance, word, current, set; };
bool ReadPoseWords(std::uintptr_t actor, PoseWords& w) {
    __try {
        w.flags = Read<std::uint32_t>(actor + kh2coop::pose_reset::kActorFlagsOffset);
        w.instance = Read<std::uintptr_t>(actor + kInstanceOffset);
        w.current = Read<std::uintptr_t>(actor + kMotionContextOffset + 0x18);
        w.set = Read<std::uintptr_t>(actor + kMotionContextOffset);
        w.word = (w.instance > 0x10000 && !(w.instance & 7)) ? Read<std::uintptr_t>(w.instance + 0x28) : 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool WritePoseFlag(std::uintptr_t actor, std::uint32_t flags) {
    __try {
        *reinterpret_cast<volatile std::uint32_t*>(actor + kh2coop::pose_reset::kActorFlagsOffset) = flags;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// The set's list entry, size and name, all inside one __try: 'set' comes from an actor that may be stale.
bool ReadSetInfo(std::uintptr_t set, std::uint64_t& size, char (&name)[41]) {
    size = 0;
    name[0] = '-'; name[1] = 0;
    if (!set) return true;
    __try {
        const std::uintptr_t entry = EntryStartingAt(set);
        size = entry ? Read<std::uint64_t>(entry + 0x50) : 0;
        const char* n = FileNameAt(set);
        unsigned i = 0;
        for (; i < 40 && n[i]; ++i) name[i] = n[i];
        name[i] = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        size = 0;
        return false;
    }
}
void ResetPoseFlag(std::uintptr_t actor, const char* why) {
    if (!actor) return;
    PoseWords w{};
    const bool read = ReadPoseWords(actor, w);
    const std::uint32_t flags = w.flags;
    const std::uintptr_t instance = w.instance, word = w.word, current = w.current, set = w.set;
    if (!read) {
        static unsigned unreadable = 0;
        if (file_release::ShouldLogGuard(++unreadable))
            LogLine("form look: pose flag (%s): actor %p not readable (total %u)", why, reinterpret_cast<void*>(actor), unreadable);
        return;
    }
    std::uint64_t size = 0;
    char setName[41];
    if (!ReadSetInfo(set, size, setName)) {
        static unsigned setFaults = 0;
        if (file_release::ShouldLogGuard(++setFaults))
            LogLine("form look: pose flag (%s): actor %p motion set %p not readable (total %u)", why, reinterpret_cast<void*>(actor),
                    reinterpret_cast<void*>(set), setFaults);
        std::snprintf(setName, sizeof setName, "?");
    }
    const auto kind = kh2coop::pose_reset::ClassifyInstanceWord(word, current, set, size);
    const auto action = kh2coop::pose_reset::PoseFlagAction(true, flags);
    const bool stale = kh2coop::pose_reset::WordIsStale(kind);
    if (stale) ++g_poseStale;
    bool cleared = false;
    if (action == kh2coop::pose_reset::Action::Clear && WritePoseFlag(actor, kh2coop::pose_reset::ClearedFlags(flags))) {
        cleared = true;
        ++g_poseResets;
    }
    if ((cleared || stale) && file_release::ShouldLogGuard(g_poseResets + g_poseStale))
        LogLine("form look: pose flag (%s): actor %p %s (flags %#x), render instance %p motion word %p [%s] vs +0x170 %p, own motion set %s "
                "(cleared %u, stale words %u)", why, reinterpret_cast<void*>(actor), cleared ? "cleared" : "left",
                flags, reinterpret_cast<void*>(instance), reinterpret_cast<void*>(word),
                kind == kh2coop::pose_reset::Word::Fresh ? "fresh" : kind == kh2coop::pose_reset::Word::Empty ? "empty" :
                kind == kh2coop::pose_reset::Word::DiffersInOwnFile ? "stale: differs, in its own file" : "STALE: outside its file",
                reinterpret_cast<void*>(current), setName, g_poseResets, g_poseStale);
}

void ReleaseRemoteLooks() {
    // Before the actors run again, since held ones missed their pose steps. Only live, same actors: in a long hold one
    // can be freed or its slot re-used.
    static unsigned poseSkipped = 0;
    for (unsigned i = 0; i < g_heldLookCount; ++i) {
        const auto& held = g_heldLook[i];
        bool alive = false;
        __try {
            alive = Fn<std::uintptr_t(__fastcall*)(std::uint32_t)>(kResolveHandle)(held.handle) == held.actor &&
                    !freed_actor::IsDying(Read<unsigned>(held.actor + 0x120));
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            alive = false;
        }
        if (alive) ResetPoseFlag(held.actor, "release");
        else if (file_release::ShouldLogGuard(++poseSkipped))
            LogLine("form look: pose flag (release): actor %p is gone or dead, left alone (skipped %u)",
                    reinterpret_cast<void*>(held.actor), poseSkipped);
    }
    for (unsigned i = 0; i < g_heldLookCount; ++i) {
        const auto& held = g_heldLook[i];
        if (held.shown && Fn<std::uintptr_t(__fastcall*)(std::uint32_t)>(kResolveHandle)(held.handle) == held.actor &&
            !freed_actor::IsDying(Read<unsigned>(held.actor + 0x120))) {
            SetLookShown(held.actor, true);
            if (held.flash) Fn<void(__fastcall*)(std::uintptr_t)>(::kh2coop::offsets::kWeaponFlash)(held.actor);
        }
    }
    if (g_heldLookCount) LogLine("form look: relocated resources ready; released %u actors after %llu ms (%u frames "
                            "not drawn, %u of them not shown: the last picture stayed)", g_heldLookCount,
                            GetTickCount64() - g_heldLookSince, g_renderSkipsThisHold, g_presentsHeldThisHold);
    if (g_heldLookCount) NoteSlowLoad("a hold of the copies", GetTickCount64() - g_heldLookSince, false);
    g_heldLookCount = 0;
    g_renderSkipsThisHold = 0;
    g_presentsHeldThisHold = 0;
}

// A frame whose 3D queue was reset is not shown, or it would be black. The game presents once per frame through
// exe+0x1231E0(renderer), the only Present1 caller; left out, the window keeps the last frame. The hold lasts until a
// whole frame was drawn (the game thread ran a queue and reset none), ended by its present (exe+0x1283F9). Presents
// before that are left out, the frame pacer thread's (exe+0x1287D0) too, and frames with no queue (a held present does
// not wait for the screen, so the next loop may run no logic step). It ends after kPresentHoldMaxMs at most.
constexpr std::uintptr_t kPresent = 0x1231E0;
constexpr std::uint8_t kPresentBytes[] = {0x4C, 0x8B, 0xDC, 0x56, 0x57, 0x41, 0x56,
                                          0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00};
using PFN_Present = void(__fastcall*)(void*);
PFN_Present g_realPresent = nullptr;
constexpr std::uint64_t kPresentHoldMaxMs = 500;
volatile LONG g_presentHold = 0;     // a queue was reset: presents are left out until a whole frame is drawn again
volatile LONG g_frameReset = 0;      // this frame (since the game thread's last present): a queue reset
volatile LONG g_frameDrawn = 0;      // ... and a queue executed
DWORD g_renderThread = 0;            // the thread that runs the render queue (the game's)
std::uint64_t g_presentHoldSince = 0;
unsigned g_presentsHeldTotal = 0, g_presentHoldsLapsed = 0;

void __fastcall HookPresent(void* renderer) {
    const bool gameThread = GetCurrentThreadId() == g_renderThread;
    if (g_presentHold) {
        const bool lapsed = GetTickCount64() - g_presentHoldSince > kPresentHoldMaxMs;
        const bool whole = gameThread && g_frameDrawn && !g_frameReset;
        if (!lapsed && !whole) {
            if (gameThread) {
                ++g_presentsHeldThisHold;
                ++g_presentsHeldTotal;
                InterlockedExchange(&g_frameReset, 0);
                InterlockedExchange(&g_frameDrawn, 0);
            }
            return;
        }
        InterlockedExchange(&g_presentHold, 0);
        if (lapsed && !whole && g_presentHoldsLapsed++ < 5)
            LogLine("form look: a held present lapsed after %llu ms: shown", kPresentHoldMaxMs);
    }
    if (gameThread) {
        InterlockedExchange(&g_frameReset, 0);
        InterlockedExchange(&g_frameDrawn, 0);
    }
    g_realPresent(renderer);
}

unsigned __fastcall HookRenderQueue(unsigned char execute) {
    // Native 1A0460(0) resets the command stream without running it; (1) runs it through 1AE4A0 first.
    if (g_renderSkipsOwed) {
        --g_renderSkipsOwed;
        ++g_renderSkipsThisHold;
        if (g_realPresent) {
            g_renderThread = GetCurrentThreadId();
            g_presentHoldSince = GetTickCount64();  // the limit counts from the last reset
            InterlockedExchange(&g_frameReset, 1);
            InterlockedExchange(&g_presentHold, 1);
        }
        return g_realRenderQueue(0);
    }
    if (execute && g_presentHold && GetCurrentThreadId() == g_renderThread) InterlockedExchange(&g_frameDrawn, 1);
    return g_realRenderQueue(execute);
}

bool RemoteActorUsesResource(std::uintptr_t actor, std::uintptr_t resource);
bool IsAnyLookCopy(std::uintptr_t actor);
// Who holds a file, by identity. Look copies (with their Keyblades) are repaired after a layout; only other actors (our
// body, companions, summons, other players) must not see a file move under them. An actor uses a file through its model,
// +0x928 or motion pointer, its motion controller, or either Keyblade's (a Keyblade's motion set is reached through its
// controller alone, else exe+0x3C8B06 faults). `exempt` = the copies of the looks that own the slot, never holders of
// their own files.
struct FileHolders {
    bool own = false, lookCopy = false;
    std::uintptr_t firstOwn = 0, firstLook = 0;
};
// keepUsed (only the two ClearLookSlot walks, never the ask gate or FormLookOwnHoldsFile) makes an exempt copy that still
// plays from the file a look-copy holder, so it is kept (file_release_rules.hpp ExemptHolderKind).
FileHolders HoldersOfFile(std::uintptr_t file, const std::uint64_t* lookIds, std::size_t nIds, const std::uint64_t* exempt, std::size_t nExempt,
                          bool keepUsed = false) {
    FileHolders h;
    if (Read<std::uintptr_t>(file + 0x58) == 0) return h;
    bool onlyQueued = false;
    // Dead-queue actors still hold their files, so the ask gate must wait for them too.
    const kh2coop::actor_roots::Stats walk = ForEachActorRoot("holders", 512, [&](std::uintptr_t actor, bool onDead) {
        kh2coop::file_release::HolderKind kind = kh2coop::file_release::HolderKindOf(actor, exempt, nExempt, lookIds, nIds);
        if (kind == kh2coop::file_release::HolderKind::Skip && keepUsed)
            kind = kh2coop::file_release::ExemptHolderKind(kind, true, IsAnyLookCopy(actor) && RemoteActorUsesResource(actor, file));
        if (kind == kh2coop::file_release::HolderKind::Skip) return true;
        if (kind == kh2coop::file_release::HolderKind::LookCopy ? h.lookCopy : h.own) return true;  // the class is known already
        if (!RemoteActorUsesResource(actor, file)) return true;
        if (kind == kh2coop::file_release::HolderKind::LookCopy) { h.lookCopy = true; h.firstLook = actor; }
        else { h.own = true; h.firstOwn = actor; onlyQueued = onDead; }
        return !(h.own && h.lookCopy);
    });
    if (onlyQueued) {
        static unsigned queuedHolders = 0;
        if (kh2coop::file_release::ShouldLogGuard(++queuedHolders))
            LogLine("form look: %.40s is held only by an own actor on the game's dead queue exe+0x%llX (ended, destroyed next frame): "
                    "counted as an own holder (#%u)", reinterpret_cast<const char*>(file + 4),
                    static_cast<unsigned long long>(h.firstOwn - GameBase()), queuedHolders);
    }
    if (walk.activeTruncated) {  // the walk ran out of budget: the answer may miss a holder; log only
        static unsigned truncated = 0;
        if (kh2coop::file_release::ShouldLogPinFailsafe(++truncated))
            LogLine("form look: HoldersOfFile stopped after 512 actors with more in the list (file %.40s, own %s, look copy %s, #%u)",
                reinterpret_cast<const char*>(file + 4), h.own ? "yes" : "no", h.lookCopy ? "yes" : "no", truncated);
    }
    return h;
}
// Every live look's copy, its two Keyblades and its extra Keyblade (the identities the pin treats as look-class).
std::size_t LookCopyIdentities(std::uint64_t (&ids)[2 * 4]) {
    std::size_t n = 0;
    for (int k = 0; k < kLookCount; ++k) {
        if (!IsAnyLookCopy(g_looks[k].knownCopy) || !g_looks[k].knownCopy) continue;
        const std::uintptr_t copy = g_looks[k].knownCopy;
        ids[n++] = copy;
        ids[n++] = Read<std::uintptr_t>(copy + kWeaponOffsets[0]);
        ids[n++] = Read<std::uintptr_t>(copy + kWeaponOffsets[1]);
        ids[n++] = g_looks[k].extraBlade;
    }
    return n;
}

// Research log: the Drive area's files (groups 5000-5099) and how much room the file heap has left.
void TraceDriveArea(const char* moment) {
    unsigned files = 0, loadedFiles = 0;
    unsigned long long bytes = 0;
    std::uintptr_t heapTop = 0;
    for (std::uintptr_t res = Read<std::uintptr_t>(GameBase() + kFileListHead); res != 0; res = FollowResLink(res)) {
        const int group = Read<int>(res + 0x48);
        const std::uintptr_t fileEnd = Read<std::uintptr_t>(res + 0x58) + Read<std::uint64_t>(res + 0x50);
        const bool heapGroup = group >= 0 && group < 10000;
        if (heapGroup && fileEnd > heapTop) heapTop = fileEnd;
        const bool driveGroup = group >= 5000 && group < 5100;
        if (!driveGroup) continue;
        ++files;
        bytes += Read<std::uint64_t>(res + 0x50);
        if (Read<std::uint8_t>(res + 1) == 3) ++loadedFiles;
    }
    // The last layout's limit (exe+0x29F33F0) goes stale once a top block comes or goes, so room is measured against the
    // heap's top now (FileHeapRoom).
    const std::uintptr_t negBottom = Read<std::uintptr_t>(GameBase() + kNegativeHeapFloor);
    long long room = 0;
    int blocks = 0;
    const bool roomKnown = FileHeapRoom(room, blocks);
    LogLine("form look: Drive area %s: %u files, %llu bytes (area 0x300000), %u loaded; files end at %p, the last "
        "layout's limit %p; room above the files now %lld KB%s (%d top blocks out)", moment, files, bytes, loadedFiles,
        reinterpret_cast<void*>(heapTop), reinterpret_cast<void*>(negBottom), roomKnown ? room >> 10 : 0,
        roomKnown ? "" : " (heap not readable)", blocks);
}

// Look 0 always has the canonical copy; look 1 only while on an extra copy. A look without a copy wants no slot and
// counts as base body (its shownObject can be stale).
bool LookHasCopy(int k) { return k == 0 || g_looks[k].target != 0; }
void LiveLookWants(kh2coop::LookWants (&w)[2]) {
    for (int k = 0; k < 2; ++k) {
        w[k] = kh2coop::LiveWants(LookHasCopy(k), {g_looks[k].shownObject, g_looks[k].filesPending, g_looks[k].requestedObject});
        static bool counted[2];
        if (!LookHasCopy(k) && !counted[k] && FormIndexOf(g_looks[k].shownObject) != 0) {
            counted[k] = true;  // once per game: the log shows that a look had no copy but still wore a form
            LogLine("form look: look %d has no copy but still wears object %u (ignored for slots and room)", k,
                static_cast<unsigned>(g_looks[k].shownObject));
        }
    }
}

// A slot is wanted while ANY live look wears it, waits for it or asked it. Not just the worn one: our own ask's layout
// can re-apply the worn look while the asked look's files are still loading.
bool SlotWanted(int slot) {
    kh2coop::LookWants w[2];
    LiveLookWants(w);
    return kh2coop::SlotWantedByLooks(slot, g_groupObject, w, 2);
}

bool WeaponUsesResource(std::uintptr_t actor, std::uintptr_t resource);
// Releases the files in group slot `slot` that nothing uses: group + 10000, freed by the next layout. Only while the
// loader is idle, else g_dropPending is set and retried. Files another actor uses stay in our group (the next Drive drop
// takes them), and so do those of the copy's Keyblades, which may be built from any loaded files.
// Returns false while postponed: a caller that wants to ask new files into the slot must wait too, or they would land
// next to the old kept ones.
unsigned SlotEntryCount(int slot);  // defined below
bool ClearLookSlot(int slot) {
    g_dropPending[slot] = false;
    if (g_groupObject[slot] == 0) {
        g_letGoWaitSince[slot] = 0;
        g_letGoWaits[slot] = 0;
        g_askWaits[slot] = 0;
        return true;
    }
    const bool mustWait = !ModLoadGateOpen() || FilesHeld();  // one load at a time
    if (mustWait) {
        g_dropPending[slot] = true;
        return false;
    }
    // Retried every spawn step while it waits: the actor walk below runs at most every 250 ms.
    if (g_letGoWaitSince[slot] != 0 && GetTickCount64() < g_letGoWaitNext[slot]) {
        g_dropPending[slot] = true;
        return false;
    }
    const int firstGroup = kLookGroups[slot];
    const unsigned entriesAtLetGo = SlotEntryCount(slot);  // list entries still in the slot's three groups
    PutBackOurSecondBlade();  // a second Keyblade out of its slot would lose its files here
    const std::uintptr_t copy = FormTarget();
    // Exempt as holders: the copies of the looks that asked or joined this slot, not the ambient look's. The retry and
    // the shuffle loop run with look 0 ambient while the slot can be look 1's, and freeing a file look 0 plays crashes.
    std::uint64_t lookCopies[2] = {0, 0};
    for (int k = 0; k < kLookCount; ++k) lookCopies[k] = g_looks[k].knownCopy;
    std::uint64_t exempt[2] = {0, 0};
    const std::size_t nExempt = kh2coop::file_release::SlotExemptCopies(g_groupOwnerMask[slot], lookCopies, static_cast<std::size_t>(kLookCount),
                                                                       static_cast<std::size_t>(CurLookIndex()), true, exempt);
    std::uintptr_t blades[6] = {0, 0, 0, 0, 0, 0};  // the ambient copy's Keyblades plus every owner look's
    std::size_t nBlades = 0;
    if (copy) {
        blades[nBlades++] = Read<std::uintptr_t>(copy + kWeaponOffsets[0]);
        blades[nBlades++] = Read<std::uintptr_t>(copy + kWeaponOffsets[1]);
    }
    if (g_groupOwnerMask[slot] != 0) {
        for (int k = 0; k < kLookCount; ++k) {
            const std::uintptr_t ownerCopy = g_looks[k].knownCopy;
            if ((g_groupOwnerMask[slot] & (1u << k)) == 0 || !ownerCopy || ownerCopy == copy || !IsAnyLookCopy(ownerCopy)) continue;
            blades[nBlades++] = Read<std::uintptr_t>(ownerCopy + kWeaponOffsets[0]);
            blades[nBlades++] = Read<std::uintptr_t>(ownerCopy + kWeaponOffsets[1]);
        }
    }
    const auto bladesUse = [&](std::uintptr_t file) {
        for (std::size_t i = 0; i < nBlades; ++i)
            if (WeaponUsesResource(blades[i], file)) return true;
        return false;
    };
    // Tripwire: the ambient look does not own the slot, so the owners' copies are exempt. Rate-limited.
    if (g_groupOwnerMask[slot] != 0 && (g_groupOwnerMask[slot] & (1u << CurLookIndex())) == 0) {
        ++g_letGoOwnerActed;
        if (kh2coop::file_release::ShouldLogLetGoOwner(g_letGoOwnerActed))
            LogLine("form look: let go of slot %d ran with look %d ambient, owner looks mask 0x%X: the exempt copies are the owners' (%u of them, "
                "first %p), not look %d's copy %p (#%u)", slot, CurLookIndex(), g_groupOwnerMask[slot], static_cast<unsigned>(nExempt),
                reinterpret_cast<void*>(nExempt ? exempt[0] : 0), CurLookIndex(), reinterpret_cast<void*>(L().knownCopy), g_letGoOwnerActed);
    }
    // An ended second Keyblade not yet deleted (its pointers are zeroed, so the copy checks miss it) is still drawn and
    // updated: its files stay.
    const auto endedBladeUses = [](std::uintptr_t file) {
        bool uses = false;
        for (DyingBlade& dead : g_dyingBlades) {
            if (!StillDying(dead)) continue;
            for (const std::uintptr_t held : dead.files) uses = uses || held == file;
        }
        return uses;
    };
    // The layout this starts packs the heap down, so every file above a freed one MOVES, kept or not. A kept file one of
    // OUR actors holds would move under its motion controller before it is repaired (exe+0x3A6425), so nothing is let go
    // while a freed file lies below such a file. One classification serves the pin and the keep decision so they match.
    std::uint64_t lookIds[2 * 4];
    const std::size_t nLookIds = LookCopyIdentities(lookIds);
    // The verdict comes from an uncapped walk (scan); `capped` (first 32 slot files, first 32 outside ones) only logs
    // when the two differ.
    kh2coop::file_release::PinScan scan, capped;
    kh2coop::file_release::PinFile pinFiles[32];  // the first 32 slot files, reused by the release loop below
    std::uintptr_t pinFileEntries[32];
    std::size_t nPin = 0, nSlotSeen = 0;
    std::uintptr_t firstOwnHolder = 0, firstLookHolder = 0, firstHeld = 0;
    std::uintptr_t firstLookOnly = 0;
    for (std::uintptr_t file = Read<std::uintptr_t>(GameBase() + kFileListHead); file; file = FollowResLink(file)) {
        const int group = Read<int>(file + 0x48);
        if (group < firstGroup || group >= firstGroup + 3) continue;
        const FileHolders h = HoldersOfFile(file, lookIds, nLookIds, exempt, nExempt, true);  // true: keep what an exempt copy plays
        const kh2coop::file_release::PinFile pf{Read<std::uintptr_t>(file + 0x58), h.own, h.lookCopy,
                          bladesUse(file) || endedBladeUses(file)};
        scan.AddSlot(pf, true);
        if (nSlotSeen < 32) {
            capped.AddSlot(pf, true);
            pinFiles[nPin] = pf;
            pinFileEntries[nPin++] = file;
        }
        ++nSlotSeen;
        if (h.own && !firstOwnHolder) firstOwnHolder = h.firstOwn;
        if (h.lookCopy && !firstLookHolder) firstLookHolder = h.firstLook;
        if (h.own && !firstHeld) firstHeld = file;
        if (h.lookCopy && !h.own && !firstLookOnly) firstLookOnly = file;
    }
    // The walk above sees only this slot's groups, and our own body can wear files another look loaded (exe+0x3CC10D).
    // So also walk every other loaded heap file above the lowest one freed: an own holder makes it held.
    std::size_t nOutside = 0, nCappedOutside = 0;
    std::uintptr_t firstOutside = 0;
    const std::uint64_t minFreed = scan.minFreed;
    for (std::uintptr_t file = minFreed ? Read<std::uintptr_t>(GameBase() + kFileListHead) : 0;
         file; file = FollowResLink(file)) {
        const std::uint64_t place = Read<std::uintptr_t>(file + 0x58);
        if (!kh2coop::file_release::PinWalkWantsFile(Read<int>(file + 0x48), firstGroup, Read<std::uint8_t>(file + 1) == 3, place,
                                                     minFreed))
            continue;
        const FileHolders h = HoldersOfFile(file, lookIds, nLookIds, exempt, nExempt, true);  // true: keep what an exempt copy plays
        if (!h.own) continue;
        scan.AddOutside(place);
        if (nCappedOutside < 32 && capped.minFreed != 0 && place > capped.minFreed) {
            capped.AddOutside(place);
            ++nCappedOutside;
        }
        ++nOutside;
        if (!firstOutside) firstOutside = file;
        if (!firstOwnHolder) firstOwnHolder = h.firstOwn;
        if (!firstHeld) firstHeld = file;
    }
    const std::size_t nFreed = scan.nFreed, nHeld = scan.nHeld;
    if (nSlotSeen > 32) {  // more slot files than the capped view holds
        static unsigned sBig = 0;
        if (kh2coop::file_release::ShouldLogPinFailsafe(++sBig))
            LogLine("form look: let go of slot %d: the pin walk saw %u slot files (the pre-1.368 cap was 32), %u freed, %u held, "
                "%u held outside the slot (#%u)", slot, static_cast<unsigned>(nSlotSeen), static_cast<unsigned>(nFreed),
                static_cast<unsigned>(nHeld), static_cast<unsigned>(nOutside), sBig);
    }
    if (scan.Verdict() == kh2coop::file_release::LetGoVerdict::Wait) {
        if (capped.Verdict() == kh2coop::file_release::LetGoVerdict::Release) {  // only the uncapped walk found it
            static unsigned sFailsafe = 0;
            if (kh2coop::file_release::ShouldLogPinFailsafe(++sFailsafe))
                LogLine("form look: let go of slot %d WAITS because of a file beyond the old 32-entry cap (the old walk would have "
                    "released): %u slot files seen, %u freed (lowest place %p), %u held (highest place %p), %u held outside the slot "
                    "(#%u)", slot, static_cast<unsigned>(nSlotSeen), static_cast<unsigned>(nFreed),
                    reinterpret_cast<void*>(scan.minFreed), static_cast<unsigned>(nHeld), reinterpret_cast<void*>(scan.maxHeld),
                    static_cast<unsigned>(nOutside), sFailsafe);
        }
        const ULONGLONG now = GetTickCount64();
        if (g_letGoWaitSince[slot] == 0) g_letGoWaitSince[slot] = now;
        g_letGoWaitNext[slot] = now + 250;
        g_dropPending[slot] = true;
        if (kh2coop::file_release::ShouldLogLetGoWait(++g_letGoWaits[slot]))
            LogLine("form look: let go of object %#x's files (slot %d) WAITS: %u file(s) would be freed below %u file(s) our own "
                "actors use (first %.40s): the layout would move them under our body (waiting %llu ms, wait #%u; "
                "held by: own actors %s %p, look copies %s %p; held outside the slot: %u file(s), first %.40s group %d"
                ")", g_groupObject[slot], slot,
                static_cast<unsigned>(nFreed), static_cast<unsigned>(nHeld),
                firstHeld ? reinterpret_cast<const char*>(firstHeld + 4) : "?", now - g_letGoWaitSince[slot],
                g_letGoWaits[slot], firstOwnHolder ? "yes" : "no", reinterpret_cast<void*>(firstOwnHolder),
                firstLookHolder ? "yes" : "no", reinterpret_cast<void*>(firstLookHolder), static_cast<unsigned>(nOutside),
                firstOutside ? reinterpret_cast<const char*>(firstOutside + 4) : "-", firstOutside ? Read<int>(firstOutside + 0x48) : 0);
        return false;
    }
    if (g_letGoWaitSince[slot] != 0)
        LogLine("form look: let go of slot %d goes on after waiting %llu ms", slot,
            GetTickCount64() - g_letGoWaitSince[slot]);
    // Log only: a look copy shares a file the layout moves; the look move repairs it.
    if (scan.nLookCopyOnly != 0 && scan.nFreed != 0) {
        static unsigned sGoesOn = 0;
        if (scan.OldPinWouldWait() && kh2coop::file_release::ShouldLogSlotWait(++sGoesOn))
            LogLine("form look: let go of slot %d goes on: %u file(s) are used only by a look copy or its Keyblade (first %.40s, "
                "%p), repaired by the look move; %u file(s) freed (#%u)", slot,
                static_cast<unsigned>(scan.nLookCopyOnly), firstLookOnly ? reinterpret_cast<const char*>(firstLookOnly + 4) : "?",
                reinterpret_cast<void*>(firstLookHolder), static_cast<unsigned>(nFreed), sGoesOn);
    }
    g_letGoWaitSince[slot] = 0;
    g_letGoWaits[slot] = 0;
    g_askWaits[slot] = 0;
    unsigned released = 0, kept = 0, keptForLook = 0, keptUsedByExempt = 0;
    unsigned long long keptForLookBytes = 0;
    std::size_t entryAt = 0;
    for (std::uintptr_t file = Read<std::uintptr_t>(GameBase() + kFileListHead); file; file = FollowResLink(file)) {
        const int group = Read<int>(file + 0x48);
        if (group < firstGroup || group >= firstGroup + 3) continue;
        const char* const name = reinterpret_cast<const char*>(file + 4);
        // the same holders the pin used; a file past the pin's 32 is looked at again
        bool shared;
        if (entryAt < nPin && pinFileEntries[entryAt] == file) {
            shared = pinFiles[entryAt].ownHolder || pinFiles[entryAt].lookCopyHolder;
            if (!pinFiles[entryAt].ownHolder && pinFiles[entryAt].lookCopyHolder) {
                ++keptForLook;
                keptForLookBytes += Read<std::uint64_t>(file + 0x50);
            }
            ++entryAt;
        } else {
            const FileHolders h = HoldersOfFile(file, lookIds, nLookIds, exempt, nExempt, true);  // true: keep what an exempt copy plays
            shared = h.own || h.lookCopy;
        }
        if (shared) {
            kept += 1;
            LogLine("form look:   %.40s: used by another actor or its Keyblade, kept", name);
            // the keep came from an EXEMPT copy (the owner look's copy, sharing the file by name)
            for (std::size_t i = 0; i < nExempt; ++i) {
                if (!IsAnyLookCopy(exempt[i]) || !RemoteActorUsesResource(exempt[i], file)) continue;
                ++keptUsedByExempt;
                ++g_letGoKeptUsed;
                if (kh2coop::file_release::ShouldLogLetGoKeep(g_letGoKeptUsed))
                    LogLine("form look: let go of slot %d KEEPS %.40s: the exempt copy %p still uses it (look %d ambient, owner mask 0x%X, "
                        "#%u)", slot, name, reinterpret_cast<void*>(exempt[i]), CurLookIndex(), g_groupOwnerMask[slot],
                        g_letGoKeptUsed);
                break;
            }
        } else if (bladesUse(file)) {
            kept += 1;
            LogLine("form look:   %.40s: the copy's Keyblade uses it, kept", name);
        } else if (endedBladeUses(file)) {
            kept += 1;
            LogLine("form look:   %.40s: an ended Keyblade the game hasn't deleted yet uses it, kept", name);
        } else {
            // Tripwire: an exempt copy still plays from the file we free (a stale pointer after the layout).
            for (std::size_t i = 0; i < nExempt; ++i) {
                if (!IsAnyLookCopy(exempt[i]) || !RemoteActorUsesResource(exempt[i], file)) continue;
                ++g_letGoUsedFile;
                if (kh2coop::file_release::ShouldLogLetGoOwner(g_letGoUsedFile))
                    LogLine("form look: LET-GO OF A USED FILE: slot %d frees %.40s which the exempt copy %p still uses (look %d ambient, owner "
                        "mask 0x%X, #%u)", slot, name, reinterpret_cast<void*>(exempt[i]), CurLookIndex(), g_groupOwnerMask[slot],
                        g_letGoUsedFile);
            }
            *reinterpret_cast<int*>(file + 0x48) = group + 10000;
            ++released;
            LogLine("form look:   %.40s: let go", name);
        }
    }
    const std::uint32_t formerObject = g_groupObject[slot];
    // Publish the slot as free before the layout: its completion can rebuild the look, which must not release it again.
    g_groupObject[slot] = 0;
    g_groupOwnerMask[slot] = 0;
    // No files, nothing kept or freed: no layout, so the ask that follows lays out once, not twice in a tick (faults).
    if (kh2coop::layout_gate::LetGoNeedsLayout(true, entriesAtLetGo, kept, released)) {
        BeginLookLoads();
        ModLoadSent();
    } else {
        static unsigned emptyLetGos = 0;
        ++emptyLetGos;
        if (emptyLetGos <= 5 || emptyLetGos % 20 == 0)
            LogLine("form look: let go of slot %d's table entry (object %#x): no file in its groups, nothing kept or freed: no layout "
                "(the ask's own layout repacks; #%u)", slot, formerObject, emptyLetGos);
    }
    LogLine("form look: let go of object %#x's files (%u in group %d, %u kept)", formerObject, released, firstGroup, kept);
    if (keptForLook != 0)  // they stay in this group until its next let-go, a room change or a drop
        LogLine("form look: %u file(s) kept in group %d for a look copy only (orphaned until the next let-go / drop); "
            "%u of the kept files are used by an exempt copy; the kept files hold %llu bytes (no drain: the orphan stays until "
            "the slot is asked and let go again)", keptForLook, firstGroup, keptUsedByExempt, keptForLookBytes);
    TraceDriveArea("after letting go");
    return true;
}

// True if a layout already ran in this ask step (the let-go's, or a stand-in SummonSyncLookAsking took away) and the
// mod-load gate is not open yet: a second layout in one tick faults (exe+0x1E0D90). The slot is already free, so the
// retry asks at once.
bool AskWaitsAfterLayout(unsigned layoutsAtStepStart, int slot, std::uint32_t obj, const char* what) {
    const unsigned ran = g_layoutCount - layoutsAtStepStart;
    if (!kh2coop::layout_gate::AskMustWait(true, ran, ModLoadGateOpen())) return false;
    static unsigned waits = 0;
    ++waits;
    if (waits <= 10 || waits % 20 == 0)
        LogLine("form look:%s object %#x (%s): %u layout(s) ran in this step (the slot %d let-go or a stand-in taken away); the ask waits "
            "for the gate instead of laying out again in the same tick (#%u)", LookTag(), obj, what, ran, slot, waits);
    return true;
}

// Says why an ask returned "asked" while the slot's let-go waits. First time, then every 20th.
void NoteAskWaitsForLetGo(int slot, std::uint32_t obj, const char* what) {
    if (slot < 0 || slot > 1) return;
    const ULONGLONG since = g_letGoWaitSince[slot];
    if (since == 0 && !g_dropPending[slot]) return;
    if (kh2coop::file_release::ShouldLogSlotWait(++g_askWaits[slot]))
        LogLine("form look:%s object %#x (%s) waits for slot %d's let-go%s since %llu ms (ask #%u)", LookTag(), obj,
            what, slot, since ? " (pinned by the layout move rule)" : " (loader busy)",
            since ? GetTickCount64() - since : 0ULL, g_askWaits[slot]);
}

// The copy can share our Drive files without its own group, so live references are protected on Drive/Revert even when
// g_groupObject is empty, or the game frees the copy's motion file.
bool WeaponUsesResource(std::uintptr_t actor,std::uintptr_t resource);
bool ResourceContains(std::uintptr_t resource,std::uintptr_t pointer);
bool ApplyWornLook(std::uint32_t obj, bool again);
// Set by ReleaseForShuffle around its loop: ApplyWornLook leaves the slot let-go to the caller.
bool g_deferLetGo = false, g_letGoDeferred = false;
// Copies leave their form looks BEFORE our own drop(5000) (Drive task, Limit reload, a stand-in's area drop) and are
// asked again after the layout (reapplyAt), because keeping the look's files across the drop is not safe.
// The release wait ended: every look is asked again at a default time until the game's drop moves it (OnLookDrop).
void ArmLookReask(std::uint64_t now) {
    g_reaskWaitEnd = now;
    g_reaskLastDropAt = 0;
    for (int k = 0; k < kLookCount; ++k) g_looks[k].reapplyAt = drop_release::ReaskAt(now, 0, drop_release::kReaskSettleDefaultMs);
}
unsigned g_dropReleases = 0, g_dropsWithLookWorn = 0, g_dropGaps = 0, g_dropsLowWithLook = 0;
unsigned long long g_dropGapTotalMs = 0, g_dropGapMaxMs = 0;
std::uintptr_t ExeImageSize() {
    __try {
        const std::uintptr_t base = GameBase();
        return Read<std::uint32_t>(base + Read<std::uint32_t>(base + 0x3C) + 0x50);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0x3000000;
    }
}
bool InActorList(std::uintptr_t actor) {
    std::uintptr_t a = Read<std::uintptr_t>(GameBase() + kListHead);
    for (int n = 0; a && n < 512; ++n, a = Fn<std::uintptr_t(__fastcall*)(std::uint32_t)>(kResolveHandle)(
                                           Read<std::uint32_t>(a + kActorNextLink)))
        if (a == actor) return true;
    return false;
}

// Facts for blade_end_rules.hpp about a blade we built. Being on the list is not identity (a freed address is re-used):
// the blade's handle must still resolve to it.
kh2coop::blade_end::Facts BladeFacts(std::uintptr_t blade, std::uint32_t handle, std::uintptr_t copy) {
    kh2coop::blade_end::Facts f{};
    f.storedHandle = handle;
    f.blade = blade;
    f.resolved = handle ? ByHandle(handle) : 0;
    f.inActorList = blade && f.resolved == blade && InActorList(blade);
    if (!f.inActorList) return f;  // not the blade: its words are not read
    f.endedFlag = freed_actor::IsDying(Read<std::uint32_t>(blade + 0x120));
    f.ownedByCopy = copy && Read<std::uintptr_t>(blade + 0xBF8) == copy;
    const std::uintptr_t handler = ByHandle(Read<std::uint32_t>(blade));
    const std::uintptr_t handlerTable = handler ? Read<std::uintptr_t>(handler) : 0;
    f.handlerOk = handlerTable && Read<std::uintptr_t>(handlerTable + 0x38);
    return f;
}
bool BladeIsOurs(std::uintptr_t blade, std::uint32_t handle) {
    return kh2coop::blade_end::SameBlade(BladeFacts(blade, handle, 0));
}
bool ExtraBladeIsOurs() { return BladeIsOurs(L().extraBlade, L().extraBladeHandle); }

// The blades an ended-Keyblade hold was set for, read from the actor list without touching the DyingBlade records (which
// keep files across the drop). A read fault counts as alive.
HoldBlade HoldIdent(std::uintptr_t blade) {
    return {blade, Read<std::uintptr_t>(blade + kInstanceOffset), Read<std::uint32_t>(blade + kSetObjectOffset), true};
}
bool HoldBladeAlive(const HoldBlade& b) {
    bool fault = false, onList = false, sameInstance = false, sameObject = false;
    __try {
        onList = InActorList(b.actor);
        if (onList) {
            sameInstance = Read<std::uintptr_t>(b.actor + kInstanceOffset) == b.instance;
            sameObject = Read<std::uint32_t>(b.actor + kSetObjectOffset) == b.object;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        fault = true;
    }
    return kh2coop::hold_files::BladeAlive(fault, onList, sameInstance, sameObject);
}
// Under PC memory pressure every wait on the loader stretches. This notes it for slow reads, from the PC's free commit
// against its 10-minute high. Log only: no wait changes.
kh2coop::load_pressure::Tracker g_loadPressure;
unsigned PcFreeCommitMb() {
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    if (!GlobalMemoryStatusEx(&memory)) return 0;
    return static_cast<unsigned>(memory.ullAvailPageFile >> 20);
}
void SampleLoadPressure(std::uint64_t now) {  // called every frame: the syscall runs once per 10 s
    static std::uint64_t lastSample = 0;
    if (now - lastSample < kh2coop::load_pressure::kNoteGapMs) return;
    lastSample = now;
    g_loadPressure.Note(now, PcFreeCommitMb());
}
void NoteSlowLoad(const char* what, std::uint64_t ms, bool always) {
    if (!always && !kh2coop::load_pressure::SlowRead(ms)) return;
    static bool logged = false;
    static std::uint64_t lastLog = 0;
    const std::uint64_t now = GetTickCount64();
    if (!kh2coop::load_pressure::LogDue(logged, lastLog, now)) return;
    logged = true;
    lastLog = now;
    const unsigned freeMb = PcFreeCommitMb();
    const long long drop = g_loadPressure.DropMb(now, freeMb);
    LogLine("form look: load note: %s took %llu ms; PC free commit %u MB, %lld MB below its 10-minute high: %s"
        "", what, ms, freeMb, drop,
        kh2coop::load_pressure::Pressured(drop) ? "the PC is under memory pressure, slow reads are expected"
                                                : "no commit pressure seen (a busy disk can still be the cause)");
}
// Sets the hold for an ended blade; ident was read before the weapon's end.
void HoldFilesFor(const HoldBlade& ident) {
    if (!FilesHeld()) {  // the earlier hold is over: start a fresh list
        g_holdBladeCount = 0;
        g_holdOverflow = false;
    }
    if (g_holdBladeCount < kh2coop::hold_files::kTrackedBlades) g_holdBlades[g_holdBladeCount++] = ident;
    else g_holdOverflow = true;
    g_holdSince = GetTickCount64();
    g_holdFrameAtSet = g_holdFrameNo;
    g_holdBladesAlive = true;
    g_holdEarlyLogged = false;
    g_holdCapLogged = false;
}
// Past the cap the blades are still read, for the log only: the cap decides the hold.
void HoldPastCapPoll(std::uint64_t now) {
    for (unsigned i = 0; i < g_holdBladeCount; ++i) {
        HoldBlade& b = g_holdBlades[i];
        if (!b.alive) continue;
        if (!HoldBladeAlive(b)) {
            b.alive = false;
            static unsigned logged = 0;
            if (logged++ < 40)
                LogLine("form look: ended Keyblade %p (object %#x) deleted after %llu ms, %u frames (past the hold's cap"
                    ")", reinterpret_cast<void*>(b.actor), b.object,
                    now - g_holdSince, g_holdFrameNo - g_holdFrameAtSet);
        } else if (!g_holdCapLogged) {
            g_holdCapLogged = true;
            static unsigned logged = 0;
            if (logged++ < 40)
                LogLine("form look: ended Keyblade %p (object %#x) is still on the actor list at the hold's cap (%llu ms, %u frames); "
                    "the hold is over, the pin keeps its files",
                    reinterpret_cast<void*>(b.actor), b.object, now - g_holdSince, g_holdFrameNo - g_holdFrameAtSet);
            // The state the game's ready-to-free test (exe+0x3DAC30) looks at: flags (+0x120, bit 28 = ending), effect
            // instance (+0x80), record list (+0x98). Read only.
            if (logged < 41) {
                unsigned flags = 0;
                std::uintptr_t inst = 0, records = 0;
                bool fault = false;
                __try {
                    flags = Read<unsigned>(b.actor + 0x120);
                    inst = Read<std::uintptr_t>(b.actor + 0x80);
                    records = Read<std::uintptr_t>(b.actor + 0x98);
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    fault = true;
                }
                LogLine("form look: cap detail: blade %p flags 0x%X, +0x80 %p, +0x98 %p%s; PC free commit %u MB",
                    reinterpret_cast<void*>(b.actor), flags, reinterpret_cast<void*>(inst), reinterpret_cast<void*>(records),
                    fault ? " (the read faulted)" : "", PcFreeCommitMb());
            }
        }
    }
}
void HoldFrameUpdate() {
    ++g_holdFrameNo;
    SampleLoadPressure(GetTickCount64());
    if (!g_holdSince || g_holdBladeCount == 0) return;
    const std::uint64_t now = GetTickCount64();
    if (now >= g_holdSince + kh2coop::hold_files::kCapMs) {  // the cap decides from here
        if (kh2coop::hold_files::PastCapPoll(now, g_holdSince, true)) HoldPastCapPoll(now);
        return;
    }
    bool alive[kh2coop::hold_files::kTrackedBlades]{};
    for (unsigned i = 0; i < g_holdBladeCount; ++i) {
        HoldBlade& b = g_holdBlades[i];
        if (b.alive && !HoldBladeAlive(b)) {
            b.alive = false;
            static unsigned logged = 0;
            if (logged++ < 40)
                LogLine("form look: ended Keyblade %p deleted after %llu ms, %u frames (the hold was 500 ms)",
                    reinterpret_cast<void*>(b.actor), now - g_holdSince, g_holdFrameNo - g_holdFrameAtSet);
        }
        alive[i] = b.alive;
    }
    g_holdBladesAlive = kh2coop::hold_files::TrackedAlive(alive, g_holdBladeCount, g_holdOverflow);
    if (!g_holdEarlyLogged && !FilesHeld()) {
        g_holdEarlyLogged = true;
        static unsigned logged = 0;
        if (logged++ < 40)
            LogLine("form look: the ended-Keyblade file hold is over after %llu ms (old fixed hold: 500 ms + 100 ms slack in a Drive start)",
                now - g_holdSince);
    }
}

// A Keyblade we ended that the game has not deleted: on the actor list with the same instance and object, and not the
// copy's or our weapon again (addresses are re-used). No time limit: it can stay listed for seconds and still be drawn
// (exe+0x19E6C0).
bool StillDying(DyingBlade& d) {
    if (!d.actor) return false;
    bool reused = d.actor == L().extraBlade;
    for (const std::uintptr_t owner : {FormTarget(), Read<std::uintptr_t>(GameBase() + kPlayer)})
        for (const auto slot : kWeaponOffsets)
            if (owner && Read<std::uintptr_t>(owner + slot) == d.actor) reused = true;
    if (reused || !InActorList(d.actor) || Read<std::uintptr_t>(d.actor + kInstanceOffset) != d.instance ||
        Read<std::uint32_t>(d.actor + kSetObjectOffset) != d.object) {
        d = DyingBlade{};
        return false;
    }
    return true;
}

void RememberDyingBlade(std::uintptr_t w) {
    DyingBlade d{w, Read<std::uintptr_t>(w + kInstanceOffset), Read<std::uintptr_t>(w + kModelOffset), {}, GetTickCount64(),
                 Read<std::uint32_t>(w + kSetObjectOffset)};
    // Also the motions it plays (controller file, +0x158): a Revert's drop freed it while the rebuilt Keyblade needed it.
    const std::uintptr_t places[]{d.model, Read<std::uintptr_t>(w + 0x920), Read<std::uintptr_t>(w + 0x928),
                                  Read<std::uintptr_t>(w + 0x930), Read<std::uintptr_t>(w + kMotionContextOffset)};
    unsigned n = 0;
    for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r && n < 5; r = FollowResLink(r))
        for (std::uintptr_t p : places)
            if (p && ResourceContains(r, p)) {
                if (p == d.model) d.modelFile = r;
                d.files[n++] = r;
                break;
            }
    DyingBlade* slot = &g_dyingBlades[0];
    for (auto& s : g_dyingBlades) {
        if (!StillDying(s)) {
            slot = &s;
            break;
        }
        if (s.endedAt < slot->endedAt) slot = &s;
    }
    *slot = d;
    LogLine("form look: the second Keyblade's render instance %p (its model link %p, the model %p) and %u files are kept "
        "until the game deletes it", reinterpret_cast<void*>(d.instance),
        reinterpret_cast<void*>(d.instance ? Read<std::uintptr_t>(d.instance + 0x20) : 0),
        reinterpret_cast<void*>(d.model), n);
}

// The game's release of an ending actor's model (model vtable +0x48, exe+0x1A5020) unlinks the render instance from the
// instance list of the model its +0x20 links to (+0x10, next +0x8). An instance not on that list walks off its end
// (exe+0x1A50DD), so it is put back at the front first; if no model is in a loaded file it is left (a leak). Either the
// actor's +0xA88 or the instance's link can be the pointer left at a moved file's old place; the one that is still a
// model is used for both.
using PFN_ModelRelease = void(__fastcall*)(std::uintptr_t);
PFN_ModelRelease g_realModelRelease = nullptr;
unsigned g_orphanInstances = 0;

// The instance is on the model's list (+0x10, next +0x8); false if not or unreadable.
bool InModelList(std::uintptr_t instance, std::uintptr_t model) {
    bool listed = false;
    __try {
        std::uintptr_t node = model ? Read<std::uintptr_t>(model + 0x10) : 0;
        for (int steps = 0; node && steps < 4096 && !listed; ++steps) {
            listed = node == instance;
            if (!listed) node = Read<std::uintptr_t>(node + 8);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        listed = false;
    }
    return listed;
}

// A model object: in a loaded file, with a vtable whose +0x48 is the instance release (exe+0x1A5020, or a jump to it,
// exe+0x1C15F0 / exe+0x1C2420).
bool IsModel(std::uintptr_t p) {
    __try {
        bool loaded = false;
        for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r && p && !loaded; r = FollowResLink(r))
            loaded = ResourceContains(r, p) && Read<std::uint8_t>(r + 1) == 3;
        const std::uintptr_t vtable = loaded ? Read<std::uintptr_t>(p) : 0;
        if (vtable < GameBase() || vtable >= GameBase() + 0x3000000) return false;
        const std::uintptr_t release = Read<std::uintptr_t>(vtable + 0x48) - GameBase();
        return release == 0x1A5020 || release == 0x1C15F0 || release == 0x1C2420;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// File-slot census, log only. Actor +0x920 / +0x928 / +0x930 name files BY PLACE and the game's actor end releases them,
// so a slot that names no file start is a bug. Records, once per completed layout, the first layout at which each actor
// goes stale. Rules: slot_follow_rules.hpp.
const char* g_slotHook = "none";  // the last of our hooks that wrote slots: the census prints it
unsigned g_slotCensusLayouts = 0, g_slotStaleEvents = 0, g_slotEndStale = 0, g_slotCensusFaults = 0;
constexpr unsigned kCensusEntries = 16384;
unsigned g_censusFileCount = 0;      // the real length of the file list at the last collect (may exceed kCensusEntries)
unsigned g_censusFileMax = 0;        // the longest list seen: shows how close the cap is
bool g_censusTruncated = false;      // the last collect hit kCensusEntries: nobody may judge slots against a cut list
unsigned g_censusTruncLogs = 0;
kh2coop::slot_follow::Entry g_censusEntries[kCensusEntries];
struct StaleActor { std::uintptr_t actor; unsigned fields; };
StaleActor g_staleSeen[64]{};
unsigned g_staleSeenCount = 0;

// +0x160 is the read-only second motion SET (our composite for dual Roxas / Riku, or a boss's .mset pointer), not a file
// place. A moved file's controller words (+0x158 / +0x160 file starts, +0x170 / +0x178 interior) follow it with the
// slots.

// Every list entry that has a place, into g_censusEntries; returns the count. A longer list is counted to its end and
// flagged: a cut list would class every slot naming a cut entry Stale, so callers then judge nothing.
unsigned CollectSlotEntries() {
    unsigned n = 0, walked = 0;
    g_censusTruncated = false;
    g_censusFileCount = 0;
    __try {
        for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r && walked < 262144; r = FollowResLink(r), ++walked) {
            const std::uintptr_t start = Read<std::uintptr_t>(r + 0x58);
            if (!start) continue;
            if (n < kCensusEntries) g_censusEntries[n++] = {start, Read<std::uintptr_t>(r + 0x50)};
            else g_censusTruncated = true;
            ++g_censusFileCount;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (g_slotCensusFaults++ < 8) LogLine("slot census: a fault while listing the files (kept %u entries, #%u)", n, g_slotCensusFaults);
    }
    if (g_censusFileCount > g_censusFileMax) g_censusFileMax = g_censusFileCount;
    if (g_censusTruncated && g_censusTruncLogs++ < 3)
        LogLine("slot census: file list longer than %u (%u entries), census skipped", kCensusEntries, g_censusFileCount);
    return n;
}

// The name of the file whose range holds p (or its start when exact), for the log lines; "-" when none.
void SlotFileName(std::uintptr_t p, char* out, std::size_t size) {
    strncpy_s(out, size, "-", _TRUNCATE);
    if (!p) return;
    __try {
        for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r; r = FollowResLink(r)) {
            const std::uintptr_t start = Read<std::uintptr_t>(r + 0x58);
            if (kh2coop::slot_follow::EntryMatches(false, start, Read<std::uintptr_t>(r + 0x50), p)) {
                strncpy_s(out, size, reinterpret_cast<const char*>(r + 4), _TRUNCATE);
                return;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (g_slotCensusFaults++ < 8) LogLine("slot census: a fault while naming a file (#%u)", g_slotCensusFaults);
    }
}

// Bit i: slot +0x920 + 8i is non-zero and names no entry's start. Bit 3 (8): +0x158 likewise. Bit 4 (16): +0x160 is
// dangling (in the file heap, in no entry); in our composite region or outside the heap is not stale (*foreign).
unsigned SlotStaleMask(std::uintptr_t actor, const kh2coop::slot_follow::Entry* e, unsigned n, bool* foreign = nullptr) {
    unsigned mask = 0;
    for (unsigned i = 0; i < 3; ++i)
        if (kh2coop::slot_follow::Classify(e, static_cast<int>(n), Read<std::uintptr_t>(actor + 0x920 + 8 * i)) ==
            kh2coop::slot_follow::Slot::Stale)
            mask |= 1u << i;
    if (kh2coop::slot_follow::Classify(e, static_cast<int>(n), Read<std::uintptr_t>(actor + 0x158)) == kh2coop::slot_follow::Slot::Stale)
        mask |= kh2coop::slot_follow::kBitController;
    const std::uintptr_t second = Read<std::uintptr_t>(actor + 0x160);
    std::uintptr_t lo = 0, hi = 0;
    kh2coop::CompositeRegion(lo, hi);
    switch (kh2coop::slot_follow::ClassifyControllerWord(e, static_cast<int>(n), second, 0x160, lo, hi)) {
    case kh2coop::slot_follow::Word::Dangling: mask |= kh2coop::slot_follow::kBitSecondDangling; break;
    case kh2coop::slot_follow::Word::Foreign: if (foreign) *foreign = true; break;
    default: break;
    }
    return mask;
}

// Once per completed layout: every actor's slots and its weapons'. An actor already stale is not logged again.
void RunSlotCensus(const char* why) {
    const unsigned layout = ++g_slotCensusLayouts;
    const unsigned n = CollectSlotEntries();
    if (g_censusTruncated) return;  // a cut list would class slots naming the cut entries Stale: no judging
    StaleActor now[64]{};
    unsigned nowCount = 0, checked = 0, staleSlots = 0, staleControllers = 0, fresh = 0, danglingSecond = 0, foreignSecond = 0;
    const auto visit = [&](std::uintptr_t actor, bool weapon) {
        ++checked;
        bool foreign = false;
        const unsigned mask = SlotStaleMask(actor, g_censusEntries, n, &foreign);
        if (foreign) ++foreignSecond;
        if (!mask) return;
        for (unsigned i = 0; i < nowCount; ++i)
            if (now[i].actor == actor) return;  // a weapon already seen on the actor list
        if (nowCount < 64) now[nowCount++] = {actor, mask};
        for (unsigned i = 0; i < 3; ++i) staleSlots += (mask >> i) & 1;
        staleControllers += (mask >> 3) & 1;
        danglingSecond += (mask >> 4) & 1;
        bool seen = false;
        for (unsigned i = 0; i < g_staleSeenCount; ++i) seen = seen || (g_staleSeen[i].actor == actor && g_staleSeen[i].fields == mask);
        const std::uintptr_t a88 = Read<std::uintptr_t>(actor + 0xA88);
        if (seen) return;
        ++fresh;
        ++g_slotStaleEvents;
        if (g_slotStaleEvents <= 40 || g_slotStaleEvents % 10 == 0) {
            char where[48];
            SlotFileName(a88, where, sizeof where);
            LogLine("slot census: %s at layout #%u (%s): %s %p (object %#x) slots +0x920 %p +0x928 %p +0x930 %p, controller file "
                "+0x158 %p%s second set +0x160 %p%s, stale mask %#x, +0xA88 %p lies in %.40s; last slot hook: %s (#%u)",
                (mask & ~kh2coop::slot_follow::kBitSecondDangling) ? "STALE" : "DANGLING second set only", layout, why,
                weapon ? "weapon" : "actor", reinterpret_cast<void*>(actor), Read<std::uint32_t>(actor + kSetObjectOffset),
                reinterpret_cast<void*>(Read<std::uintptr_t>(actor + 0x920)), reinterpret_cast<void*>(Read<std::uintptr_t>(actor + 0x928)),
                reinterpret_cast<void*>(Read<std::uintptr_t>(actor + 0x930)), reinterpret_cast<void*>(Read<std::uintptr_t>(actor + 0x158)),
                (mask & 8) ? " STALE" : "", reinterpret_cast<void*>(Read<std::uintptr_t>(actor + 0x160)), (mask & 16) ? " DANGLING" : "", mask,
                reinterpret_cast<void*>(a88), where, g_slotHook, g_slotStaleEvents);
        }
    };
    __try {
        // Dead-queue actors hold stale words too.
        ForEachActorRoot("census", 512, [&](std::uintptr_t actor, bool) {
            if (!ReadableRange(actor, 0xD80)) return false;
            visit(actor, false);
            if (!HoldsWeaponSlots(actor)) return true;
            for (const std::uintptr_t off : kWeaponOffsets) {
                const std::uintptr_t weapon = Read<std::uintptr_t>(actor + off);
                if (weapon && ReadableRange(weapon, 0xD80)) visit(weapon, true);
            }
            return true;
        });
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (g_slotCensusFaults++ < 8) LogLine("slot census: a fault in the actor walk (#%u)", g_slotCensusFaults);
    }
    for (unsigned i = 0; i < nowCount; ++i) g_staleSeen[i] = now[i];
    g_staleSeenCount = nowCount;
    if (staleSlots || staleControllers || danglingSecond || layout <= 3 || layout % 20 == 0)
        LogLine("slot census: layout #%u (%s): %u actors looked at, %u stale slots and %u stale +0x158 files in %u actors (%u new); "
            "+0x160 second sets: %u dangling, %u in our own memory (the composite, fine); %u files (most ever %u, cap %u); last slot hook: %s; "
            "stale events so far %u, at an actor end %u", layout, why, checked, staleSlots, staleControllers, nowCount, fresh,
            danglingSecond, foreignSecond, g_censusFileCount, g_censusFileMax, kCensusEntries, g_slotHook,
            g_slotStaleEvents, g_slotEndStale);
}

// At an actor's end: each slot must name a file start. A stale one is counted, never zeroed here (the release guard skips
// it safely; zeroing would hide the bug).
void LogEndingSlots(std::uintptr_t actor) {
    if (!Read<std::uintptr_t>(actor + 0x920) && !Read<std::uintptr_t>(actor + 0x928) && !Read<std::uintptr_t>(actor + 0x930))
        return;  // nothing named: the common room-change teardown costs three reads
    const unsigned n = CollectSlotEntries();
    if (g_censusTruncated) return;
    const unsigned mask = SlotStaleMask(actor, g_censusEntries, n);
    if (!mask) return;
    // Only a stale slot or +0x158 is released at the end; a dangling +0x160 is a read hazard, counted apart.
    const unsigned endBits = kh2coop::slot_follow::kEndingBits;
    if (!(mask & endBits)) {
        static unsigned danglingEnds = 0;
        if (++danglingEnds <= 20 || danglingEnds % 10 == 0)
            LogLine("slot census: actor %p (object %#x) ends with a DANGLING +0x160 second set %p (a read hazard in the motion lookup, not a release; "
                "not an ENDING actor) (#%u)", reinterpret_cast<void*>(actor), Read<std::uint32_t>(actor + kSetObjectOffset),
                reinterpret_cast<void*>(Read<std::uintptr_t>(actor + 0x160)), danglingEnds);
        return;
    }
    ++g_slotEndStale;
    if (g_slotEndStale > 40 && g_slotEndStale % 10 != 0) return;
    const std::uintptr_t a88 = Read<std::uintptr_t>(actor + 0xA88);
    char where[48];
    SlotFileName(a88, where, sizeof where);
    LogLine("slot census: ENDING actor %p (object %#x) names places no file starts at: +0x920 %p%s +0x928 %p%s +0x930 %p%s, controller "
        "file +0x158 %p%s +0x160 %p%s; +0xA88 %p lies in %.40s; census layouts %u, last slot hook: %s, ended stale so far %u",
        reinterpret_cast<void*>(actor),
        Read<std::uint32_t>(actor + kSetObjectOffset), reinterpret_cast<void*>(Read<std::uintptr_t>(actor + 0x920)), (mask & 1) ? " STALE" : "",
        reinterpret_cast<void*>(Read<std::uintptr_t>(actor + 0x928)), (mask & 2) ? " STALE" : "",
        reinterpret_cast<void*>(Read<std::uintptr_t>(actor + 0x930)), (mask & 4) ? " STALE" : "",
        reinterpret_cast<void*>(Read<std::uintptr_t>(actor + 0x158)), (mask & 8) ? " STALE" : "",
        reinterpret_cast<void*>(Read<std::uintptr_t>(actor + 0x160)), (mask & 16) ? " DANGLING" : "",
        reinterpret_cast<void*>(a88), where, g_slotCensusLayouts, g_slotHook, g_slotEndStale);
}

// exe+0xAC7858 lists every render instance. It is walked with the validated walker (instance_list_rules.hpp): a next
// pointer that is not a plain heap address ends the walk as "damaged" instead of faulting.
constexpr std::uintptr_t kInstanceList = 0xAC7858;  // every render instance, next at +0

// A read that says "unreadable" instead of faulting; the walker turns that into a Damaged result, which the census counts.
bool SafeRead64(std::uint64_t address, std::uint64_t& out) {
    __try {
        out = *reinterpret_cast<const std::uint64_t*>(address);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct ListDamage {
    bool now = false;                      // the last full or partial walk ended damaged
    unsigned seen = 0;                     // walks that ended damaged (all callers)
    std::uint64_t prev = 0, bad = 0;       // where the last damaged walk stopped
    unsigned steps = 0;
    bool census = false;                   // a damaged walk asks for a census line
};
ListDamage g_listDamage;

// A write that says "unwritable" instead of faulting (the purge's only writes: a kept node's next word or the head).
bool SafeWrite64(std::uint64_t address, std::uint64_t value) {
    __try {
        *reinterpret_cast<std::uint64_t*>(address) = value;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void NoteListWalk(kh2coop::instance_list::End end, std::uint64_t prev, std::uint64_t bad, unsigned steps) {
    if (end == kh2coop::instance_list::End::Damaged || end == kh2coop::instance_list::End::TooLong) {
        ++g_listDamage.seen;
        if (!g_listDamage.now) g_listDamage.census = true;  // the edge: one census line at once, then once a minute
        g_listDamage.now = true;
        g_listDamage.prev = prev;
        g_listDamage.bad = bad;
        g_listDamage.steps = steps;
    } else if (end == kh2coop::instance_list::End::Ended) {
        if (g_listDamage.now) g_listDamage.census = true;  // healed
        g_listDamage.now = false;
    }
}

template <class Visit>
kh2coop::instance_list::WalkResult WalkInstanceList(Visit visit) {
    const auto r = kh2coop::instance_list::WalkList(SafeRead64, GameBase() + kInstanceList, 0, 0, 100000, visit);
    NoteListWalk(r.end, r.prev, r.bad, r.steps);
    return r;
}

enum class ListState { Yes, No, Damaged };
// Whether the instance is on the game's list. Damaged: the walk broke before the instance was found, so it is unknown.
ListState InstanceListState(std::uintptr_t instance) {
    const auto r = WalkInstanceList([&](std::uint64_t p) { return p == instance; });
    using kh2coop::instance_list::End;
    return r.end == End::Stopped ? ListState::Yes : r.end == End::Ended ? ListState::No : ListState::Damaged;
}
unsigned g_mendRefused = 0;

// Puts an ending actor's render instance back on a model's list when its link and the actor's model disagree, so the
// game's delete finds the list it unlinks from. May fault; the caller's handler swallows that.
static void MendEndingInstance(std::uintptr_t actor) {
    const std::uintptr_t model = Read<std::uintptr_t>(actor + kModelOffset);
    const std::uintptr_t instance = model ? Read<std::uintptr_t>(actor + kInstanceOffset) : 0;
    const std::uintptr_t link = instance ? Read<std::uintptr_t>(instance + 0x20) : 0;
    // a kn::ModelMulti's instance links to one of its parts, and its release (exe+0x1C2F70) hands over to that part
    const bool needsMending = model && (!InModelList(instance, link) || (link != model && IsModel(model)));
    if (!needsMending) return;
    const bool linkIsModel = IsModel(link);
    const bool actorsIsModel = IsModel(model);
    std::uintptr_t target = 0;
    if (instance) target = linkIsModel ? link : actorsIsModel ? model : 0;
    // The game's release unlinks the instance from its list and frees it; one not on the list or not ours must not reach
    // it, or the unlink writes the freed block's next into the list's tail.
    bool refusedByList = false;
    if (target &&
        !kh2coop::instance_list::MendMayRelease(InstanceListState(instance) == ListState::Yes,
                                                Read<std::uintptr_t>(instance + 0x18) == Read<std::uintptr_t>(GameBase() + kInstanceAllocator))) {
        target = 0;
        refusedByList = true;
        ++g_mendRefused;
    }
    const bool listed = target && InModelList(instance, target);
    if (target) {
        if (!listed) {
            *reinterpret_cast<std::uintptr_t*>(instance + 8) = Read<std::uintptr_t>(target + 0x10);
            *reinterpret_cast<std::uintptr_t*>(target + 0x10) = instance;
        }
        *reinterpret_cast<std::uintptr_t*>(instance + 0x20) = target;
    }
    *reinterpret_cast<std::uintptr_t*>(actor + kModelOffset) = target;
    if (g_orphanInstances++ >= 32) return;
    const char* outcome = refusedByList ? "not on the game's instance list (or not ours): left, not freed"
                          : !target ? "no model to release it from: left, not freed"
                          : listed ? "both now point at the model it is listed in"
                                   : "put back in that model's list so the game unlinks and frees it";
    LogLine("form look: ending actor %p (object %#x): render instance %p, its model %p (%s), the actor's %p (%s): %s",
        reinterpret_cast<void*>(actor), Read<std::uint32_t>(actor + kSetObjectOffset), reinterpret_cast<void*>(instance),
        reinterpret_cast<void*>(link), linkIsModel ? "a model" : "not one", reinterpret_cast<void*>(model),
        actorsIsModel ? "a model" : "not one", outcome);
}

void __fastcall HookModelRelease(std::uintptr_t actor) {
    __try {
        LogEndingSlots(actor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (g_slotCensusFaults++ < 8) LogLine("slot census: a fault reading an ending actor's slots (#%u)", g_slotCensusFaults);
    }
    __try {
        MendEndingInstance(actor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    g_realModelRelease(actor);
}

// Files our own Drive / Revert drop would take that the copy still uses: OnLookDrop puts them back into their group.
// L().extraBlade counts too: the game can take our second Keyblade off the copy (+0xD68) before we see it, and its files
// must not be dropped under the living blade.
// Every live look wears its copy's base body (no form look on any copy).
bool AllLooksOnBase() {
    for (int k = 0; k < kLookCount; ++k)
        if (LookHasCopy(k) && FormIndexOf(g_looks[k].shownObject) != 0) return false;
    return true;
}
bool CopyKeepsAcrossDrop(std::uintptr_t copy, std::uintptr_t r) {
    return copy && (WeaponUsesResource(copy,r) ||
                    WeaponUsesResource(Read<std::uintptr_t>(copy+kWeaponOffsets[0]),r) ||
                    WeaponUsesResource(Read<std::uintptr_t>(copy+kWeaponOffsets[1]),r) ||
                    WeaponUsesResource(L().extraBlade,r) ||
                    (copy==L().knownCopy && ResourceContains(r,L().baseWeaponMotions)));
}

// ... and the files of an ended second Keyblade the game has not deleted yet, which OnLookDrop keeps too.
bool DyingBladeHolds(std::uintptr_t r) {
    for (auto& d : g_dyingBlades) {
        if (!StillDying(d)) continue;
        for (const std::uintptr_t held : d.files)
            if (held == r) return true;
    }
    return false;
}

// The room left under the file heap's floor once our Drive / Limit files fill the Drive area (groups 5000-5099, a fixed
// 3 MB) in front of the files the copy keeps across our drop. The layout (exe+0x39D590) has no floor test below group
// 10000, and the game's mover (exe+0x39E690) then copies a pushed-past file onto the actor heap, corrupting it
// (exe+0x2BD67E). The whole area is reserved even when nearly empty, so its unused part is not free room. Our own files
// can exceed 3 MB (dual-wield Roxas's Limit is 3.3 MB), so count at least the biggest fill known or seen.
std::uint64_t g_ownAreaMost = 0;

void NoteOwnDriveFiles() {
    __try {
        std::uint64_t own = 0;
        int hops = 0;
        for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r && hops < 20000; r = FollowResLink(r), ++hops) {
            const int group = Read<int>(r + 0x48);
            if (group >= 5000 && group < 5050) own += Read<std::uint64_t>(r + 0x50);
        }
        if (own > g_ownAreaMost) g_ownAreaMost = own;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Some live look keeps `r` (group 5000-9999) across our drop: a copy's files, or a group slot a look still wears or waits
// for (a second look's ask is in the area before its copy points at it).
bool LooksKeepAcrossDrop(std::uintptr_t r, int group) {
    bool keeps = false;
    EachLook([&](int) {
        if (!keeps) keeps = CopyKeepsAcrossDrop(FormTarget(), r);
    });
    for (int slot = 0; !keeps && slot < 2; ++slot)
        keeps = group >= kLookGroups[slot] && group < kLookGroups[slot] + 3 && SlotWanted(slot);
    return keeps;
}

bool g_benchDrop = false;  // set when debug command 53 makes the Limit reload's drop itself: it counts as that one

drop_release::Caller DropCaller(std::uintptr_t returnAddress) {
    return g_benchDrop ? drop_release::Caller::LimitReload : drop_release::ClassifyCaller(returnAddress, GameBase(), ExeImageSize());
}

// The slot holds the files of a Drive that has begun over there: asked for early, not worn yet.
bool SlotWaitsForBody(int slot) {
    const std::uint32_t object = g_groupObject[slot];
    bool waits = false;
    if (object) EachLook([&](int) { waits = waits || (L().waitsForBody && (L().requestedObject == object || L().filesPending == object)); });
    return waits;
}

// spare < 0: that many bytes past the floor. kept: the bytes kept across the drop. False when unreadable.
bool DriveAreaFullest(long long& spare, std::uint64_t& kept) {
    __try {
        const std::uintptr_t base = GameBase();
        std::uint32_t reserves[kLayoutAreaCount];
        for (int i = 0; i < kLayoutAreaCount; ++i) reserves[i] = Read<std::uint32_t>(base + kAreaReserves + 4u * i);
        const std::uintptr_t start = FileHeapStart(), top = Read<std::uintptr_t>(base + kFileHeapTop);  // live
        if (top <= start) return false;  // a reservation of 0 is laid out as one too
        DriveAreaTally tally;
        int hops = 0;
        for (std::uintptr_t r = Read<std::uintptr_t>(base + kFileListHead); r && hops < 20000; r = FollowResLink(r), ++hops) {
            const int group = Read<int>(r + 0x48);
            const bool keptAcross = group >= 5000 && group < 10000 && (LooksKeepAcrossDrop(r, group) || DyingBladeHolds(r));
            tally.Add(group, Read<std::uint64_t>(r + 0x50), keptAcross, reserves);
        }
        if (tally.own > g_ownAreaMost) g_ownAreaMost = tally.own;
        spare = tally.Spare(top - start, reserves, OwnDriveFilesAtMost(g_ownAreaMost));
        kept = tally.kept;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The Limit object (pointer at exe+0x2A24CC0) holds a file by handle at +4; its destructor (exe+0x3D83E0) releases it by
// place (exe+0x39DA10), and releasing a place no list entry has writes through null (exe+0x39DA55). Group 5000 is shared
// with our Drive, so OnLookDrop keeps that file while the object lives, the heal clears a handle whose file is gone, and
// HookReleaseFile guards the release.
int TraceLookException(EXCEPTION_POINTERS* e, const char* where);
// Runs `body` (it may hold C++ objects: this function holds none) and logs a fault instead of letting it through.
template <typename Body>
void GuardedBody(const char* where, Body&& body) {
    __try {
        body();
    } __except (TraceLookException(GetExceptionInformation(), where)) {
    }
}
unsigned SlotEntryCount(int slot);  // defined below
// An ask whose files a drop or layout freed goes back to the settle-gated re-ask instead of waiting for the 15 s
// time-out; the reconcile net asks a look that never showed again ("LOOK MISSING reconcile").
unsigned g_askLostToDrop = 0, g_askLostAudit = 0, g_askPlainCleared = 0, g_lookMissingReconcile = 0;
constexpr std::uintptr_t kLimitObjectPtr = ::kh2coop::offsets::kCurrentLimit, kLimitFileHandle = 4;

// The file list as spans (and, when asked, the entries' addresses in the same order).
std::vector<file_release::FileSpan> SnapshotFiles(std::vector<std::uintptr_t>* entries) {
    std::vector<file_release::FileSpan> spans;
    int hops = 0;
    for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r && hops < 20000; r = FollowResLink(r), ++hops) {
        spans.push_back({Read<std::uint64_t>(r + 0x58), Read<std::uint64_t>(r + 0x50), Read<int>(r + 0x48)});
        if (entries) entries->push_back(r);
    }
    return spans;
}

std::uintptr_t LimitHeldPlace(std::uintptr_t limit) {
    const std::uint32_t handle = Read<std::uint32_t>(limit + kLimitFileHandle);
    return handle ? ByHandle(handle) : 0;
}

unsigned g_limitHoldKept = 0, g_limitHoldZeroed = 0, g_copyStale = 0;

// Every file pointer the remote copies (proxy clone and party peers) and their two Keyblades hold (containment, as in
// WeaponUsesResource). Returns the number of copies looked at.
int CollectCopyHolds(std::vector<std::uint64_t>& held) {
    int copies = 0, visited = 0;
    const std::uintptr_t clone = ProxyCloneActor();
    constexpr std::uintptr_t fields[]{0x920, 0x928, 0x930, kMotionContextOffset, kMotionContextOffset + 8,
                                      kMotionContextOffset + 0x18, kMotionContextOffset + 0x20};
    for (std::uintptr_t a = Read<std::uintptr_t>(GameBase() + kListHead); a && visited < 512; a = NextActor(a), ++visited) {
        if (a != clone && PartyPeerForActor(a) < 0) continue;
        ++copies;
        const std::uintptr_t holders[3]{a, Read<std::uintptr_t>(a + kWeaponOffsets[0]), Read<std::uintptr_t>(a + kWeaponOffsets[1])};
        for (const std::uintptr_t h : holders) {
            if (!h) continue;
            for (const std::uintptr_t f : fields)
                if (const std::uint64_t v = Read<std::uint64_t>(h + f)) held.push_back(v);
        }
    }
    return copies;
}

// Log only: every file pointer of our OWN other actors (not the player's body or Keyblades, not a copy's), such as an old
// Limit Form body or weapon that outlives a Revert while drop(5000) frees its files. `first` = the first such actor;
// returns how many held anything.
int CollectOwnLingeringHolds(std::vector<std::uint64_t>& held, std::uintptr_t& first) {
    const std::uintptr_t base = GameBase();
    const std::uintptr_t player = Read<std::uintptr_t>(base + kPlayer);
    const std::uintptr_t clone = ProxyCloneActor();
    std::vector<std::uintptr_t> skip{player};
    std::vector<std::uintptr_t> actors;
    auto addWeapons = [&](std::vector<std::uintptr_t>& v, std::uintptr_t a) {
        for (const auto slot : kWeaponOffsets)
            if (const std::uintptr_t w = Read<std::uintptr_t>(a + slot)) v.push_back(w);
    };
    if (player) addWeapons(skip, player);
    ForEachActorRoot("own-lingering", 512, [&](std::uintptr_t actor, bool) {
        if (actor == clone || PartyPeerForActor(actor) >= 0) {
            skip.push_back(actor);
            addWeapons(skip, actor);
        } else {
            actors.push_back(actor);
        }
        return true;
    });
    constexpr std::uintptr_t actorFields[]{0x920, 0x928, 0x930};
    constexpr std::uintptr_t weaponFields[]{0x158, 0x160, 0x170, 0x178};
    int holders = 0;
    for (const std::uintptr_t a : actors) {
        if (std::find(skip.begin(), skip.end(), a) != skip.end()) continue;
        const std::size_t before = held.size();
        for (const std::uintptr_t f : actorFields)
            if (const std::uint64_t v = Read<std::uint64_t>(a + f)) held.push_back(v);
        for (const std::uintptr_t f : weaponFields)
            if (const std::uint64_t v = Read<std::uint64_t>(a + f)) held.push_back(v);
        if (held.size() != before) {
            if (!holders) first = a;
            ++holders;
        }
    }
    return holders;
}
// The files (group >= from) only own lingering actors hold and no copy keeps; indexes into `spans`/`entries` come back in `out`.
std::size_t OwnLingeringFiles(int from, std::vector<file_release::FileSpan>& spans, std::vector<std::uintptr_t>& entries,
                              std::vector<std::size_t>& out, int* holders, std::uintptr_t* first, bool withCopies) {
    std::vector<std::uint64_t> own, copies;
    std::uintptr_t firstActor = 0;
    const int h = CollectOwnLingeringHolds(own, firstActor);
    if (withCopies) CollectCopyHolds(copies);
    spans = SnapshotFiles(&entries);
    out.assign(spans.size() + 1, 0);
    if (holders) *holders = h;
    if (first) *first = firstActor;
    return file_release::OwnHeldNotKept(spans.data(), spans.size(), own.data(), own.size(), copies.data(), copies.size(), from,
                                       out.data(), out.size());
}
void __fastcall OnLookDrop(int from) {
    constexpr int kKeepMax = 64;
    std::uintptr_t keep[kKeepMax]{};
    int groups[kKeepMax]{},n=0,dying=0;
    auto copy=FormTarget();
    {   // research: who calls the game's drop, and in whose Drive (it also fires in games that are not driving)
        std::uintptr_t player = 0;
        __try { player = Read<std::uintptr_t>(GameBase() + kPlayer); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        LogLine("form look: drop(%d) called from exe+0x%llX, our form byte %u, our player %p (object %#x), copy %p, "
            "copy wears %#x", from,
            static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - GameBase()),
            static_cast<unsigned>(Read<std::uint8_t>(GameBase() + 0x9ACDD4)), reinterpret_cast<void*>(player),
            player ? Read<std::uint32_t>(player + kSetObjectOffset) : 0, reinterpret_cast<void*>(copy), L().shownObject);
    }
    if (from >= 5000) {  // who called, and does a copy still wear a look now?
        const auto caller = DropCaller(reinterpret_cast<std::uintptr_t>(_ReturnAddress()));
        if (CopyWearsFormLook()) {
            ++g_dropsWithLookWorn;
            static unsigned logged = 0;
            if (logged++ < 64)
                LogLine("form look: drop(%d) from %s with a copy still wearing a look (object %#x): %s (total %u)",
                    from, drop_release::CallerName(caller), L().shownObject,
                    drop_release::CallerCanWait(caller) ? "its release did not finish, the files are kept as before"
                                                        : "the caller cannot wait: the files are kept, the held-hit guard covers the window",
                    g_dropsWithLookWorn);
        }
    }
    if (from < 5000 && CopyWearsFormLook()) {  // drop(2000) = every event / cutscene start
        static unsigned logged = 0;
        ++g_dropsLowWithLook;
        if (logged++ < 32)
            LogLine("form look: drop(%d) from exe+0x%llX takes groups 5000-9999 with a copy wearing a look (object %#x): "
                    "NOT kept, NOT released (the keep / release code runs for from >= 5000 only, total %u)", from,
                static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - GameBase()), L().shownObject,
                g_dropsLowWithLook);
    }
    SummonSyncAreaDropping(from);  // a friend's summon stand-in made from files the drop takes goes first
    int othersKept = 0, copiesSeen = 0;
    if (from >= 5000) {
        GuardedBody("keep all copies (drop)", [&] {
            std::vector<std::uint64_t> held;
            copiesSeen = CollectCopyHolds(held);
            std::vector<std::uintptr_t> entries;
            const auto spans = SnapshotFiles(&entries);
            std::vector<std::size_t> kept(spans.size() + 1);
            std::size_t dropped = 0;
            const std::size_t count = file_release::KeepSetAcrossDrop(spans.data(), spans.size(), held.data(), held.size(), from,
                                                                       kept.data(), kept.size(), dropped);
            for (std::size_t i = 0; i < count && n < kKeepMax; ++i) {
                bool have = false;
                for (int k = 0; k < n; ++k) have = have || keep[k] == entries[kept[i]];
                if (have) continue;
                keep[n] = entries[kept[i]];
                groups[n++] = spans[kept[i]].group;
                ++othersKept;
            }
            if (count > static_cast<std::size_t>(othersKept) && n >= kKeepMax)
                LogLine("form look: keep list full (%d): %u copy files NOT kept across drop(%d)", kKeepMax,
                        static_cast<unsigned>(count - othersKept), from);
        });
    }
    int keepLost = 0;  // files the 64-entry list had no room for (the first loop logs its own)
    if(from>=5000) {  // every live look's copy
        EachLook([&](int) {
            const auto lookCopy=FormTarget();
            if(!lookCopy) return;
            for(auto r=Read<std::uintptr_t>(GameBase()+kFileListHead);r;r=FollowResLink(r)) {
                int group=Read<int>(r+0x48);
                if(group<from || group>=10000) continue;
                bool already = false;
                for (int i = 0; i < n; ++i) already = already || keep[i] == r;
                if (!already && n >= kKeepMax) {
                    if (CopyKeepsAcrossDrop(lookCopy, r)) ++keepLost;
                } else if(!already && CopyKeepsAcrossDrop(lookCopy,r)) {
                    keep[n]=r;groups[n++]=group;
                }
            }
        });
    }
    if(from>=5000) {
        for(auto& d:g_dyingBlades) {
            if(!StillDying(d)) continue;
            for(auto r:d.files) {
                if(!r) continue;
                const int group=Read<int>(r+0x48);
                if(group<from || group>=10000) continue;
                bool have=false;
                for(int i=0;i<n;++i) have=have || keep[i]==r;
                if (!have && n == kKeepMax) ++keepLost;
                else if(!have) { keep[n]=r;groups[n++]=group;++dying; }
            }
        }
    }
    if (keepLost != 0) {
        static unsigned sKeepLost = 0;
        if (kh2coop::file_release::ShouldLogPinFailsafe(++sKeepLost))
            LogLine("form look: keep list full (%d): %d more file(s) of look copies / ended Keyblades NOT kept across drop(%d) (#%u)",
                kKeepMax, keepLost, from, sKeepLost);
    }
    // A friend's Drive has begun and its form's files wait here for their new body: a drop only lowers their rank (group +
    // 10000), so they keep it. Else the look comes on half a second after their own, on a copy without a motion to play.
    bool early[2] = {false, false};
    if (from >= 5000) {
        const auto caller = DropCaller(reinterpret_cast<std::uintptr_t>(_ReturnAddress()));
        GuardedBody("early look (drop)", [&] {
            long long spare = 0;
            std::uint64_t bytes = 0;
            // The Limit reload only: our own Drive needs the room for its own files, its friends' are asked for again after it.
            const bool stay = caller == drop_release::Caller::LimitReload && !g_resetOwned && DriveAreaFullest(spare, bytes) && spare >= 0;
            for (int slot = 0; slot < 2; ++slot) {
                early[slot] = from <= kLookGroups[slot] && SlotWaitsForBody(slot);
                if (!early[slot] || !stay) continue;
                int stayed = 0;
                for (auto r = Read<std::uintptr_t>(GameBase() + kFileListHead); r; r = FollowResLink(r)) {
                    const int group = Read<int>(r + 0x48);
                    if (group < kLookGroups[slot] || group >= kLookGroups[slot] + 3) continue;
                    bool have = false;
                    for (int i = 0; i < n; ++i) have = have || keep[i] == r;
                    if (have || n >= kKeepMax) continue;
                    keep[n] = r;
                    groups[n++] = group;
                    ++stayed;
                }
                LogLine("form look: drop(%d): %d files of object %#x stay, a friend's Drive is about to need them (%lld KB spare)", from,
                    stayed, g_groupObject[slot], spare >> 10);
            }
        });
    }
    std::uintptr_t limitObject = 0;
    bool limitZeroAfter = false;
    if (from >= 5000) {
        GuardedBody("limit hold (drop)", [&] {
            limitObject = Read<std::uintptr_t>(GameBase() + kLimitObjectPtr);
            if (limitObject) {
                const std::uintptr_t place = LimitHeldPlace(limitObject);
                std::vector<std::uintptr_t> entries;
                const auto spans = SnapshotFiles(&entries);
                const auto act = file_release::LimitHoldAction(true, place, spans.data(), spans.size(), from, n < kKeepMax);
                const std::size_t at = file_release::EntryAtPlace(spans.data(), spans.size(), place);
                const char* name = at != file_release::kNoEntry ? FileNameOfEntry(entries[at]) : "-";
                if (act == file_release::LimitHold::Keep) {
                    bool have = false;
                    for (int i = 0; i < n; ++i) have = have || keep[i] == entries[at];
                    if (!have) { keep[n] = entries[at]; groups[n++] = spans[at].group; }
                    ++g_limitHoldKept;
                    LogLine("form look: limit holds file %p (%.40s, group %d, running Limit object %p): kept across drop(%d) "
                            "(total %u)", reinterpret_cast<void*>(place), name, spans[at].group,
                            reinterpret_cast<void*>(limitObject), from, g_limitHoldKept);
                } else if (act == file_release::LimitHold::ZeroAfter) {
                    limitZeroAfter = true;
                } else if (act == file_release::LimitHold::ZeroNow) {
                    *reinterpret_cast<volatile std::uint32_t*>(limitObject + kLimitFileHandle) = 0;
                    ++g_limitHoldZeroed;
                    LogLine("form look: limit holds file %p that no list entry has (running Limit object %p): its handle "
                            "zeroed before drop(%d) (total %u)", reinterpret_cast<void*>(place),
                            reinterpret_cast<void*>(limitObject), from, g_limitHoldZeroed);
                }
            }
        });
    }
    g_realDropGroups(from);
    for(int i=0;i<n;++i) *reinterpret_cast<int*>(keep[i]+0x48)=groups[i];
    for (int slot = 0; slot < 2; ++slot) {
        if (!early[slot] || SlotEntryCount(slot) != 0) continue;
        bool reading = false;  // asked for and not in yet: "ask lost to drop" below sees to that
        EachLook([&](int) { reading = reading || L().filesPending == g_groupObject[slot]; });
        if (reading) continue;
        LogLine("form look: drop(%d) took the files of object %#x, which a friend's Drive is about to need: asked for again", from, g_groupObject[slot]);
        g_groupObject[slot] = 0;
        g_groupOwnerMask[slot] = 0;
        g_dropPending[slot] = false;
    }
    if (limitZeroAfter) {
        GuardedBody("limit hold (zero)", [&] {
            if (Read<std::uintptr_t>(GameBase() + kLimitObjectPtr) == limitObject) {
                *reinterpret_cast<volatile std::uint32_t*>(limitObject + kLimitFileHandle) = 0;
                ++g_limitHoldZeroed;
                LogLine("form look: limit's file could not be kept across drop(%d) (keep list full): its handle zeroed "
                        "(total %u)", from, g_limitHoldZeroed);
            }
        });
    }
    if(n) LogLine("form look: kept %d live copy files across Drive/Revert drop from %d (%d of an ended Keyblade the game "
              "has not deleted yet; %d held only by a copy other than the look's, %d copies looked at)",n,from,dying,othersKept,
              copiesSeen);
    if (g_postReleaseAt && !g_postReleaseDropSeen && from <= kLookGroups[0]) {
        g_postReleaseDropSeen = true;
        LogLine("form look: the game's drop(%d) ran %llu ms after our release wait ended: new looks may go on", from,
            GetTickCount64() - g_postReleaseAt);
    }
    if (g_reaskWaitEnd && from <= kLookGroups[0]) {  // the look comes back drop + settle after the game's drop, not a fixed hold
        const std::uint64_t now = GetTickCount64(), settle = drop_release::kReaskSettleDefaultMs;
        std::uint64_t firstDue = 0;
        for (int k = 0; k < kLookCount; ++k) {
            if (g_looks[k].reapplyAt == 0) continue;
            g_reaskLastDropAt = now;
            const std::uint64_t due = drop_release::ReaskAt(g_reaskWaitEnd, now, settle);
            if (due != g_looks[k].reapplyAt) {
                ++g_reaskDropAnchors;
                firstDue = firstDue ? firstDue : due;
            }
            g_looks[k].reapplyAt = due;
        }
        static unsigned anchorLogged = 0;
        if (firstDue && anchorLogged++ < 200)
            LogLine("form look: the game's drop(%d) ran %llu ms after our release wait: the look is asked for again in %lld ms "
                "instead of the fixed 1500 ms hold (settle %llu ms, anchor %u)", from,
                static_cast<unsigned long long>(now - g_reaskWaitEnd), static_cast<long long>(firstDue) - static_cast<long long>(now),
                static_cast<unsigned long long>(settle), g_reaskDropAnchors);
    }
    if (from >= 5000) {
        // A drop that freed the files of a look still asked for (not yet worn) would leave the wait to the 15 s time-out.
        // So clear the ask, keep the pick and set the re-ask timer: the ask then passes every normal gate.
        GuardedBody("ask lost to drop", [from] {
            const std::uint64_t now = GetTickCount64(), settle = drop_release::kReaskSettleDefaultMs;
            bool clearSlot[2] = {false, false};
            EachLook([&](int) {
                const std::uint32_t pending = L().filesPending;
                if (!pending) return;
                int owner = -1;
                for (int s = 0; s < 2; ++s)
                    if (g_groupObject[s] == pending) owner = s;
                const unsigned ownerEntries = owner >= 0 ? SlotEntryCount(owner) : 0;
                const unsigned total = owner >= 0 ? ownerEntries : SlotEntryCount(0) + SlotEntryCount(1);
                if (owner >= 0 && from > kLookGroups[owner] + 2) return;  // the drop did not reach its groups
                if (!kh2coop::look_ask::AskLostToDrop(pending, owner >= 0, ownerEntries, total)) return;
                L().filesPending = 0;
                L().requestedObject = 0;  // lastPickedLook stays: ReaskAfterOwnDriveOfLook asks it back at reapplyAt
                L().reapplyAt = std::max(L().reapplyAt, now + settle);
                if (owner >= 0) clearSlot[owner] = true;
                ++g_askLostToDrop;
                static unsigned logged = 0;
                if (logged++ < 100)
                    LogLine("form look:%s object %#x: its files went with drop(%d) before the look was worn: the ask is given "
                        "back, asked again in %llu ms through the normal gates (total %u)", LookTag(), pending, from,
                        static_cast<unsigned long long>(settle), g_askLostToDrop);
            });
            for (int s = 0; s < 2; ++s) {
                if (!clearSlot[s]) continue;
                g_groupObject[s] = 0;
                g_groupOwnerMask[s] = 0;
            }
        });
    }
    if (g_resetOwned && from <= kLookGroups[0] && AllLooksOnBase()) {  // the game's drop took our groups with its own
        g_resetOwned = false;
        g_groupObject[0] = g_groupObject[1] = 0;
        g_groupOwnerMask[0] = g_groupOwnerMask[1] = 0;
        g_dropPending[0] = g_dropPending[1] = false;
    }
}

int TraceLookException(EXCEPTION_POINTERS* e, const char* where) {
    const EXCEPTION_RECORD& fault = *e->ExceptionRecord;
    const unsigned long long offsetInExe =
        reinterpret_cast<std::uintptr_t>(fault.ExceptionAddress) - GameBase();
    // An access violation also says which address it touched and RCX.
    const bool access = fault.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && fault.NumberParameters >= 2;
    if (access && e->ContextRecord)
        LogLine("form look: exception 0x%lX at exe+0x%llX %s (%s address %#llx, rcx %#llx)", fault.ExceptionCode, offsetInExe, where,
            fault.ExceptionInformation[0] == 1 ? "write to" : fault.ExceptionInformation[0] == 8 ? "execute at" : "read of",
            static_cast<unsigned long long>(fault.ExceptionInformation[1]), static_cast<unsigned long long>(e->ContextRecord->Rcx));
    else
        LogLine("form look: exception 0x%lX at exe+0x%llX %s", fault.ExceptionCode, offsetInExe, where);
    return EXCEPTION_EXECUTE_HANDLER;
}

// Re-applies the copy's look from the new addresses when its worn files moved, before its next update. The game lays out
// inside tasks (Drive's, exe+0x40D000): exe+0x39D460(task) relocates every file (exe+0x39E690, hooked) then waits for the
// reads (exe+0x39E340, hooked: re-apply there; between moves it threw). Our own layouts do not wait and are checked from
// the spawn step.
// The resource set (copy+0x910) names the files by address (+0x10/+0x18/+0x20) and refilling it releases each by address
// (exe+0x39DA10 writes through null when none matches), so the set gets the new addresses first.
// Motion controllers (body and Keyblades, chained) point into motion files: +0 the file, +0x18 and +0x20 motions in
// progress. All must move before any controller runs. Moves are gathered first so a pointer moves only once.
void SnapshotWeaponPointers(std::uintptr_t copy) {
    PutBackOurSecondBlade();  // the copy's slots are read below
    SnapLook().weaponPointerCount=0;SnapLook().weaponPointerSnapshot=true;
    static unsigned capsHit=0;
    bool capLogged=false;
    auto capture=[&](std::uintptr_t* field,unsigned fieldOffset=0) {
        const auto value=*field;
        // A place field takes the entry that STARTS at its value: a stale entry earlier in the list can hold the range.
        // The first entry that holds it is the fallback.
        const bool exactPass=kh2coop::slot_follow::IsSlotField(fieldOffset);
        for(int pass=exactPass?0:1;pass<2;++pass) {
        bool taken=false;
        for(auto r=Read<std::uintptr_t>(GameBase()+kFileListHead);r;r=FollowResLink(r)) {
            const auto start=Read<std::uintptr_t>(r+0x58),size=Read<std::uintptr_t>(r+0x50);
            if(kh2coop::slot_follow::EntryMatches(pass==0,start,size,value)) {
                if(kh2coop::look_slot::SnapshotFull(SnapLook().weaponPointerCount,4096)) {
                    ++capsHit;
                    if(!capLogged && (capsHit<=5 || capsHit%50==0)) {
                        LogLine("form look: the layout snapshot is full (4096 pointers): later fields are NOT followed (#%u)",capsHit);
                        capLogged=true;
                    }
                    taken=true;break;
                }
                SnapLook().weaponPointers[SnapLook().weaponPointerCount++]={field,value,r,value-start,
                    kh2coop::look_slot::IsPlaceCapture(fieldOffset,value-start)};taken=true;break;
            }
        }
        if(taken)break;
        }
    };
    const std::uintptr_t weapons[]{Read<std::uintptr_t>(copy+kWeaponOffsets[0]),Read<std::uintptr_t>(copy+kWeaponOffsets[1])};
    auto captureActor=[&](std::uintptr_t actor) {
        for(unsigned off=0;off<0x60;off+=8)capture(reinterpret_cast<std::uintptr_t*>(actor+kMotionContextOffset+off));
        for(unsigned off=0x920;off<=0x930;off+=8)capture(reinterpret_cast<std::uintptr_t*>(actor+off),off);
        // 3CBFE0 calls the model's bounds interface through actor+A88; a stale MDLX address there reads another file as
        // a virtual table.
        capture(reinterpret_cast<std::uintptr_t*>(actor+0xA88));
        // Native 3B6670/2C6B30/2BD510 read the effect header, entry list and particle bundle through these three.
        capture(reinterpret_cast<std::uintptr_t*>(actor+0x80));
        capture(reinterpret_cast<std::uintptr_t*>(actor+0x88));
        capture(reinterpret_cast<std::uintptr_t*>(actor+0x90));
    };
    captureActor(copy);
    // Remote players' bodies and weapons come from the actor-list walk below, with its readable checks: a registered
    // remote actor can be one the room load just freed.
    // The replaced native weapon can stay on the actor list while its trail finishes, sharing these model files.
    unsigned captured=0;
    ForEachActorRoot("snapshot-shared",512,[&](std::uintptr_t actor,bool) {  // the dead queue too
        bool shared=false;
        for(auto w:weapons)if(w && Read<std::uintptr_t>(actor+0x920)==Read<std::uintptr_t>(w+0x920))shared=true;
        if(!shared || captured==16)return true;
        captureActor(actor);
        ++captured;
        return true;
    });
    // Every other actor's body and weapons too (Donald's and Goofy's): a moved file must take their pointers, or their
    // weapon motion step crashes (exe+0x3C6E70 / exe+0x3C859E). Only memory checked readable is touched: some list entries
    // are not full actors, and a fault inside the game's fibre is fatal and unlogged.
    auto readable=[](std::uintptr_t p,std::size_t n) {
        MEMORY_BASIC_INFORMATION mbi{};
        if(p<0x10000 || !VirtualQuery(reinterpret_cast<const void*>(p),&mbi,sizeof(mbi)))return false;
        if(mbi.State!=MEM_COMMIT || (mbi.Protect&(PAGE_NOACCESS|PAGE_GUARD)) || !(mbi.Protect&(PAGE_READONLY|PAGE_READWRITE|PAGE_EXECUTE_READ|PAGE_EXECUTE_READWRITE|PAGE_WRITECOPY)))return false;
        return p+n<=reinterpret_cast<std::uintptr_t>(mbi.BaseAddress)+mbi.RegionSize;
    };
    ForEachActorRoot("snapshot",512,[&](std::uintptr_t actor,bool) {  // the dead queue too
        if(!readable(actor,0xD80))return false;  // cannot even read its link: stop here
        captureActor(actor);
        // The AI script VM (+0x5B0) and action script (+0x390), embedded or pointed-to: their script pointer is in the
        // actor's model file and must move with it.
        for(const std::uintptr_t off:{std::uintptr_t(0x5B0),std::uintptr_t(0x390)}) {
            for(unsigned f=0;f<0x80;f+=8)capture(reinterpret_cast<std::uintptr_t*>(actor+off+f));
            const auto vm=Read<std::uintptr_t>(actor+off);
            if(vm && readable(vm,0x80))
                for(unsigned f=0;f<0x80;f+=8)capture(reinterpret_cast<std::uintptr_t*>(vm+f));
        }
        // Bodies' weapons only (HoldsWeaponSlots): a weapon actor's +0xD60 is past its end, and a readable word there
        // taken for a weapon would get rewritten.
        for (auto slot : kWeaponOffsets) {
            const auto weapon = HoldsWeaponSlots(actor) ? Read<std::uintptr_t>(actor + slot) : 0;
            if (weapon && readable(weapon,0xD80)) captureActor(weapon);
        }
        return true;
    });
    capture(&L().baseWeaponMotions);
    for (int k = 1; k < kLookCount; ++k) capture(&g_looks[k].baseWeaponMotions);  // the second look's cached base motions
}
void RestoreWeaponPointers() {
    unsigned shifted=0;
    for(unsigned i=0;i<SnapLook().weaponPointerCount;++i) {
        const auto& p=SnapLook().weaponPointers[i];
        if(*p.field!=p.value)continue; // Native code already updated it.
        if(!LiveResource(p.resource))continue; // its file was freed: writing its "new place" would plant garbage
        const auto now=Read<std::uintptr_t>(p.resource+0x58)+p.offset;
        if(now!=p.value){*p.field=now;++shifted;g_slotHook="snapshot restore";}
    }
    LogLine("weapon lifetime: restored %u cached pointers from pre-layout resource identities",shifted);
}
// The file-slot fields (+0x920/+0x928/+0x930) name files BY PLACE and only the game's release reads them (exe+0x3E63D0 ->
// exe+0x39DA10), so they can follow a layout's moves at once, before the loader is quiet; otherwise a look swap in the
// same frame releases the old places. RestoreWeaponPointers skips the changed fields.
void FollowFileSlotsEarly() {
    if (!SnapLook().weaponPointerSnapshot) return;
    unsigned followed = 0, considered = 0;
    static unsigned totalFollowed = 0, lines = 0;
    __try {
        for (unsigned i = 0; i < SnapLook().weaponPointerCount; ++i) {
            const auto& p = SnapLook().weaponPointers[i];
            if (!p.place || *p.field != p.value) continue;
            ++considered;
            const bool live = LiveResource(p.resource);
            const std::uintptr_t to = kh2coop::look_slot::FollowedPlace(
                p.place, *p.field, p.value, live, live ? Read<std::uintptr_t>(p.resource + 0x58) : 0);
            if (to) {
                *p.field = to;
                g_slotHook = "snapshot early follow";
                ++followed;
            }
        }
    } __except (TraceLookException(GetExceptionInformation(), "following the file-slot fields")) {
    }
    totalFollowed += followed;
    if (followed && (++lines <= 20 || lines % 20 == 0))
        LogLine("form look: file slots followed early: %u of %u place fields repointed to their moved files before the loader is "
                "quiet (total %u)", followed, considered, totalFollowed);
}
// The per-move walk (OnPlaceFileCall) records each word of a look holder it moved and the value written; the no-snapshot
// repair skips a word still holding it, or it would move twice. Cleared when the layout completes and on a room load;
// the value compare is the only staleness guard.
kh2coop::slot_follow::Carried g_carried[kh2coop::slot_follow::kCarriedCap];
int g_carriedN = 0;
unsigned g_carriedLost = 0, g_carriedRecorded = 0;
struct CarryStats { unsigned skipped = 0, carried = 0, notFollowed = 0; };

// A look copy (any look's) or one of its two Keyblades: the actors whose words the repair would carry.
bool IsLookHolder(std::uintptr_t actor) {
    for (int k = 0; k < kLookCount; ++k) {
        const std::uintptr_t copy = g_looks[k].knownCopy;
        if (!copy) continue;
        if (actor == copy || actor == Read<std::uintptr_t>(copy + kWeaponOffsets[0]) || actor == Read<std::uintptr_t>(copy + kWeaponOffsets[1]))
            return true;
    }
    return false;
}
void NoteCarried(std::uintptr_t actor, unsigned field, std::uintptr_t value) {
    if (!IsLookHolder(actor)) return;
    int lost = 0;
    kh2coop::slot_follow::RecordCarried(g_carried, g_carriedN, kh2coop::slot_follow::kCarriedCap, actor + field, value, lost);
    g_carriedLost += static_cast<unsigned>(lost);
    ++g_carriedRecorded;
}
void ClearCarried() { g_carriedN = 0; }

void RebaseControllers(std::uintptr_t copy, const std::uintptr_t* from, const std::uintptr_t* size,
                      const std::uintptr_t* to, int n, CarryStats& stats) {
    // Carries a pointer into the first moved range that contains it; false when no range does.
    const auto carryOver = [&](std::uintptr_t& pointer) -> bool {
        for (int range = 0; range < n; ++range) {
            if (pointer < from[range] || pointer >= from[range] + size[range]) continue;
            pointer = to[range] + (pointer - from[range]);
            return true;
        }
        return false;
    };
    carryOver(L().baseWeaponMotions);
    // Controllers to patch: the copy's own, then those of its two Keyblades when present.
    std::uintptr_t controllers[3] = {copy + kMotionContextOffset, 0, 0};
    for (int slot = 0; slot < 2; ++slot) {
        const std::uintptr_t weapon = Read<std::uintptr_t>(copy + kWeaponOffsets[slot]);
        controllers[slot + 1] = weapon ? weapon + kMotionContextOffset : 0;
    }
    int moved = 0;
    for (const std::uintptr_t controller : controllers) {
        if (controller == 0) continue;
        std::uintptr_t* words = reinterpret_cast<std::uintptr_t*>(controller);
        for (int word = 0; word < 12; ++word) {
            // words 0, 1, 3, 4 (+0x158 / +0x160 / +0x170 / +0x178) are the ones the per-move walk follows
            const bool walked = word == 0 || word == 1 || word == 3 || word == 4;
            const auto result = kh2coop::slot_follow::RepairWord(words[word], reinterpret_cast<std::uintptr_t>(&words[word]), false,
                g_carried, g_carriedN, true, from, size, to, n);
            if (result == kh2coop::slot_follow::RepairResult::SkippedFollowed) ++stats.skipped;
            else if (result == kh2coop::slot_follow::RepairResult::Carried) {
                ++moved;
                ++stats.carried;
                if (walked) ++stats.notFollowed;  // the per-move walk left it or did not see it
            }
        }
    }
    if (moved > 0) LogLine("form look:   %d motion pointers moved with their files", moved);
}

// The ranges a layout moved: where each file was, how large it is, where it sits now.
struct MovedFiles {
    std::uintptr_t from[512]{}, size[512]{}, to[512]{};
    int count = 0;
    bool HasNewPlace(std::uintptr_t place) const {
        for (int m = 0; m < count; ++m)
            if (to[m] == place) return true;
        return false;
    }
    void Add(std::uintptr_t oldPlace, std::uintptr_t length, std::uintptr_t newPlace) {
        from[count] = oldPlace;
        size[count] = length;
        to[count] = newPlace;
        ++count;
    }
    // An address inside a moved file's old place, at the same offset in its new place; 0 if no move covers it.
    std::uintptr_t Follow(std::uintptr_t p) const {
        for (int m = 0; m < count; ++m)
            if (p >= from[m] && p - from[m] < size[m]) return to[m] + (p - from[m]);
        return 0;
    }
};
// The moves of the layout being followed right now (RetargetMovedFiles), for a look swap that runs inside it.
const MovedFiles* g_layoutMoves = nullptr;

// Old render instances, freed later. Every look change or rebuild makes a new instance; if old ones are not freed, the
// instance allocator *(exe+0x9BA920) fills and the game's constructor (exe+0x1C21E0) writes through null (exe+0x14228E).
// The draw queue holds an instance for one frame (exe+0x19F170 clears it), so it is freed 2 s later from the spawn step.
// It is noted by the loaded file its model lies in plus the offset there, since that file can move meanwhile.
// The release exe+0x1A5020 (model vtable +0x48: model, allocator, instance) reads no model byte but the model list that
// instance +0x20 links to (+0x10, next +0x8), so +0x20 is pointed at the model's present place first.
// An instance whose model is gone (a reload dropped its file) is noted with resource 0 and freed through our own list.
// matrices: its +0x48 block when noted. A changed +0x48 means the game freed it and reused the memory: not ours.
struct OldInstance { std::uintptr_t instance, resource, offset, matrices; ULONGLONG due; unsigned tries = 0; };
// Nothing is freed while the loader works, and a full table leaks the instance for good; 3/4 full is logged once.
constexpr unsigned kOldInstanceSlots = 512;
constexpr std::uintptr_t kReleaseInstance = 0x1A5020;  // (model, allocator, instance); the model argument is unused
OldInstance g_oldInstances[kOldInstanceSlots]{};
unsigned g_oldInstanceCount = 0, g_oldInstancesFreed = 0, g_oldInstancesSkipped = 0;
bool g_oldInstanceFreesOff = false;  // a release faulted: none after it this session
// g_oldInstancesSkipped = leaked for good; g_oldGameFreed = the game freed it itself (no leak).
unsigned g_oldGameFreed = 0, g_oldRetries = 0, g_oldRetryFreed = 0, g_oldFreedDamaged = 0;

void KeptOldInstance(std::uintptr_t instance, const char* why) {
    if (kh2coop::instance_list::ClassifyWhy(why) == kh2coop::instance_list::WhyKind::GameFreed) {
        if (g_oldGameFreed++ < 5)
            LogLine("form look: an old render instance %p was freed by the game itself (%s; %u so far): not a leak",
                reinterpret_cast<void*>(instance), why, g_oldGameFreed);
        return;
    }
    if (g_oldInstancesSkipped++ < 20) {
        LogLine("form look: an old render instance %p is left alive (%s; %u freed, %u left so far)",
            reinterpret_cast<void*>(instance), why, g_oldInstancesFreed, g_oldInstancesSkipped);
        return;
    }
    // past the 20 lines the total still shows once a minute
    static unsigned long long lastLine = 0;
    const unsigned long long now = GetTickCount64();
    if (now >= lastLine + 60000) {
        lastLine = now;
        LogLine("form look: %u old render instances left alive so far (last: %p, %s; %u freed)", g_oldInstancesSkipped,
            reinterpret_cast<void*>(instance), why, g_oldInstancesFreed);
    }
}

// The loaded file (state 3) that holds p, or 0.
std::uintptr_t LoadedFileHolding(std::uintptr_t p) {
    for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r && p; r = FollowResLink(r))
        if (Read<std::uint8_t>(r + 1) == 3 && ResourceContains(r, p)) return r;
    return 0;
}

// `moves`: the layout that just moved files, when the instance's link may still name its model's old place.
void DeferFreeInstance(std::uintptr_t instance, const MovedFiles* moves) {
    if (!instance) return;
    std::uintptr_t model = Read<std::uintptr_t>(instance + 0x20);
    if (moves && !(IsModel(model) && InModelList(instance, model))) {
        const std::uintptr_t moved = moves->Follow(model);
        if (moved) model = moved;
    }
    // once only: a second free could hit memory the game has since given to a new instance
    for (unsigned i = 0; i < g_oldInstanceCount; ++i)
        if (g_oldInstances[i].instance == instance) return;
    if (g_oldInstanceCount == kOldInstanceSlots) {
        KeptOldInstance(instance, "too many waiting");
        return;
    }
    static bool warned = false;
    if (!warned && g_oldInstanceCount >= kOldInstanceSlots * 3 / 4) {
        warned = true;
        LogLine("form look: %u old render instances wait to be freed (of %u places; the loader has been busy)",
            g_oldInstanceCount, kOldInstanceSlots);
    }
    const bool live = IsModel(model) && InModelList(instance, model);
    const std::uintptr_t r = live ? LoadedFileHolding(model) : 0;
    // r 0: no model at the link lists the instance (gone, or moved and not followed): WhyNotFree looks again
    g_oldInstances[g_oldInstanceCount++] = {instance, r, r ? model - Read<std::uintptr_t>(r + 0x58) : 0,
                                            Read<std::uintptr_t>(instance + 0x48), GetTickCount64() + 2000};
}


// Not leaks: the instance is in use again (a later look change of that actor notes it again), or a dying Keyblade's (the
// game's delete of the blade frees it).
const char* const kWornAgain = "an actor wears it again";
const char* const kDyingBlade = "a dying Keyblade's";
unsigned g_oldInstancesInUse = 0;

// A live model whose list holds the instance: its link, else that of the instance whose list successor (+0x8) it is
// (the game's list of every instance, exe+0xAC7858, reaches all but each model list's head), else a model an actor or a
// dying Keyblade wears, else 0. Freeing through our own list is only safe while no live model lists the instance.
// `damaged`: the list walk broke before it was done; the other two searches still ran.
std::uintptr_t LiveModelListing(std::uintptr_t instance, bool& damaged) {
    damaged = false;
    const std::uintptr_t link = Read<std::uintptr_t>(instance + 0x20);
    if (IsModel(link) && InModelList(instance, link)) return link;
    std::uintptr_t found = 0;
    const auto walk = WalkInstanceList([&](std::uint64_t p) {
        std::uint64_t at8 = 0, m = 0;
        if (p == instance || !SafeRead64(p + 8, at8) || at8 != instance || !SafeRead64(p + 0x20, m)) return false;
        if (m && m != link && IsModel(static_cast<std::uintptr_t>(m)) && InModelList(instance, static_cast<std::uintptr_t>(m))) {
            found = static_cast<std::uintptr_t>(m);
            return true;
        }
        return false;
    });
    if (found) return found;
    damaged = walk.end == kh2coop::instance_list::End::Damaged || walk.end == kh2coop::instance_list::End::TooLong;
    for (std::uintptr_t a = Read<std::uintptr_t>(GameBase() + kListHead), n = 0; a && n < 4096;
         a = Fn<std::uintptr_t(__fastcall*)(std::uint32_t)>(kResolveHandle)(Read<std::uint32_t>(a + kActorNextLink)), ++n) {
        const std::uintptr_t m = Read<std::uintptr_t>(a + kModelOffset);
        if (m && m != link && IsModel(m) && InModelList(instance, m)) return m;
    }
    for (auto& d : g_dyingBlades)
        if (d.model && d.model != link && IsModel(d.model) && InModelList(instance, d.model)) return d.model;
    return 0;
}

// What every free needs: no actor wears it, no dying Keyblade keeps it, it is the model heap's and on the game's list.
const char* WhyNotFreeAny(const OldInstance& o);

// Why an old instance can't be given back now, or nullptr when it can (then `model` is the live model that lists it, or
// 0 when none does: its model is gone, and it goes back through our own list).
const char* WhyNotFree(const OldInstance& o, std::uintptr_t& model, bool& damaged) {
    model = 0;
    damaged = false;
    if (const char* why = WhyNotFreeAny(o)) return why;  // the cheap checks first
    if (o.resource && LiveResource(o.resource)) {
        const std::uintptr_t noted = Read<std::uintptr_t>(o.resource + 0x58) + o.offset;
        if (IsModel(noted) && InModelList(o.instance, noted)) model = noted;
    }
    // The noted model is gone or no longer lists it: find a live model that does (a layout relinks only an instance a model
    // lists, exe+0x1A7F50).
    if (!model) model = LiveModelListing(o.instance, damaged);
    return nullptr;
}

// WhyNotFree under a guard. An entry whose checks fault is tried again later (dropping it would leak it); the first 8
// faults are logged with code and address.
const char* WhyNotFreeGuarded(const OldInstance& o, std::uintptr_t& model, bool& damaged) {
    unsigned long code = 0;
    unsigned long long at = 0, touched = 0;
    __try {
        return WhyNotFree(o, model, damaged);
    } __except ((code = GetExceptionInformation()->ExceptionRecord->ExceptionCode,
                 at = reinterpret_cast<unsigned long long>(GetExceptionInformation()->ExceptionRecord->ExceptionAddress),
                 touched = GetExceptionInformation()->ExceptionRecord->NumberParameters >= 2
                               ? GetExceptionInformation()->ExceptionRecord->ExceptionInformation[1] : 0,
                 EXCEPTION_EXECUTE_HANDLER)) {
    }
    static unsigned faults = 0;
    if (++faults <= 8)
        LogLine("form look: the checks of old render instance %p faulted (%u so far): 0x%lX at exe+0x%llX touching %#llx, "
            "noted model %p, resource %p", reinterpret_cast<void*>(o.instance), faults, code, at - GameBase(), touched,
            reinterpret_cast<void*>(model), reinterpret_cast<void*>(o.resource));
    return kh2coop::instance_list::kWhyFaulted;
}

const char* WhyNotFreeAny(const OldInstance& o) {
    // not the instance any actor wears now, nor a dying Keyblade's (the game deletes those itself)
    for (std::uintptr_t a = Read<std::uintptr_t>(GameBase() + kListHead), n = 0; a && n < 4096;
         a = Fn<std::uintptr_t(__fastcall*)(std::uint32_t)>(kResolveHandle)(Read<std::uint32_t>(a + kActorNextLink)), ++n)
        if (Read<std::uintptr_t>(a + kInstanceOffset) == o.instance) return kWornAgain;
    for (auto& d : g_dyingBlades)
        if (d.instance == o.instance && StillDying(d)) return kDyingBlade;
    if (Read<std::uintptr_t>(o.instance + 0x48) != o.matrices) return kh2coop::instance_list::kWhyBlockChanged;
    if (Read<std::uintptr_t>(o.instance + 0x18) != Read<std::uintptr_t>(GameBase() + kInstanceAllocator))
        return "made by another allocator";
    const ListState onList = InstanceListState(o.instance);
    if (onList == ListState::Damaged) return kh2coop::instance_list::kWhyDamaged;  // unknown: not a reason to drop it
    if (onList == ListState::No) return "not on the game's instance list";
    return nullptr;
}

// One log line about the game's instance list and the old instances: once a minute, and when a walk first ends damaged or
// heals. It says where the list went bad (previous node's +0x18 / +0x20, bad value, room).
void InstanceCensus(const char* why) {
    const std::uintptr_t alloc = Read<std::uintptr_t>(GameBase() + kInstanceAllocator);
    std::uint64_t inUse = 0;
    SafeRead64(alloc + 0x50, inUse);
    unsigned retrying = 0;
    for (unsigned i = 0; i < g_oldInstanceCount; ++i)
        if (g_oldInstances[i].tries) ++retrying;
    std::uint64_t last = 0;
    unsigned staleTail = 0;  // nodes of a retired heap (+0x18 is not the live allocator) still on the list
    const auto r = WalkInstanceList([&](std::uint64_t p) {
        last = p;
        std::uint64_t at18 = 0;
        if (SafeRead64(p + 0x18, at18) && kh2coop::instance_list::StaleNode(at18, alloc)) ++staleTail;
        return false;
    });
    using kh2coop::instance_list::End;
    std::uint64_t at18 = 0, at20 = 0;
    if (r.prev) {
        SafeRead64(r.prev + 0x18, at18);
        SafeRead64(r.prev + 0x20, at20);
    }
    static ULONGLONG roomSince = 0;
    static unsigned roomKey = 0xFFFFFFFF;
    const unsigned key = Read<std::uint8_t>(GameBase() + 0x717008) << 8 | Read<std::uint8_t>(GameBase() + 0x717009);
    if (key != roomKey) {
        roomKey = key;
        roomSince = GetTickCount64();
    }
    static unsigned lines = 0;
    ++lines;
    LogLine("form look: instance census: %s: list %s, %u nodes%s, last node %p; damaged at prev %p (+0x18 %p, +0x20 %p) bad value "
        "%p; room %02X/%02X for %llu s; waiting %u (%u retrying), freed %u (%u after a retry, %u with a damaged list), gone by the "
        "game %u, leaked %u, retries %u, ending actors refused %u; model heap in use %llu bytes, stale tail nodes %u (nodes of a retired model heap still linked) (#%u)",
        why, r.end == End::Ended ? "clean" : r.end == End::Damaged ? "DAMAGED" : r.end == End::TooLong ? "TOO LONG" : "?", r.steps,
        r.end == End::Ended ? "" : " read", reinterpret_cast<void*>(last),
        r.end == End::Damaged ? reinterpret_cast<void*>(r.prev) : nullptr, reinterpret_cast<void*>(at18),
        reinterpret_cast<void*>(at20), r.end == End::Damaged ? reinterpret_cast<void*>(r.bad) : nullptr, key >> 8, key & 0xFF,
        static_cast<unsigned long long>((GetTickCount64() - roomSince) / 1000), g_oldInstanceCount, retrying, g_oldInstancesFreed,
        g_oldRetryFreed, g_oldFreedDamaged, g_oldGameFreed, g_oldInstancesSkipped, g_oldRetries, g_mendRefused,
        static_cast<unsigned long long>(inUse), staleTail, lines);
}

// Called every spawn step: the minute tick, the edge request, and the room clock.
void InstanceCensusTick() {
    static ULONGLONG next = 0;
    static unsigned edgeLines = 0;
    const ULONGLONG now = GetTickCount64();
    const bool edge = g_listDamage.census && edgeLines < 40;
    if (!edge && now < next) return;
    if (!next) { next = now + 60000; if (!edge) return; }
    if (edge) {
        ++edgeLines;
        g_listDamage.census = false;
    }
    next = now + 60000;
    __try {
        InstanceCensus(edge ? (g_listDamage.now ? "list went bad" : "list healed") : "every minute");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("form look: instance census faulted (%#lx)", GetExceptionCode());
    }
}

// An old instance left linked in the game's list (exe+0xAC7858) while its heap is retired gets its bytes reused by the
// next make into that buffer, and the list breaks. So model_heap_grow.cpp calls this with the final buffer before the
// allocator is made in it: list nodes inside [lo, hi) are unlinked while their bytes are intact, and queued old instances
// and dying Keyblades there are dropped by address (the address can later hold a live instance).
unsigned g_purgeUnlinked = 0, g_purgeDamagedWalks = 0;

void PurgeInstanceRangeImpl(std::uintptr_t lo, std::uintptr_t hi, unsigned make, const char* what) {
    namespace il = kh2coop::instance_list;
    std::uint64_t live = 0;
    SafeRead64(GameBase() + kInstanceAllocator, live);
    const il::PurgeResult r = il::PurgeRange(SafeRead64, SafeWrite64, GameBase() + kInstanceList, lo, hi, 100000);
    NoteListWalk(r.end, r.prev, r.bad, r.steps);
    unsigned queued = 0, dying = 0;
    for (unsigned i = 0; i < g_oldInstanceCount;) {
        if (il::InRange(g_oldInstances[i].instance, lo, hi)) {
            g_oldInstances[i] = g_oldInstances[--g_oldInstanceCount];
            ++queued;
        } else {
            ++i;
        }
    }
    for (DyingBlade& d : g_dyingBlades)
        if (d.instance && il::InRange(d.instance, lo, hi)) {
            d = DyingBlade{};
            ++dying;
        }
    g_purgeUnlinked += r.unlinked;
    const bool bad = r.end != il::End::Ended || r.writeFailed;
    if (r.end != il::End::Ended) ++g_purgeDamagedWalks;
    LogLine("form look: model heap make %u (%s): live allocator %p, range %p..%p: %u of %u list node(s) unlinked from the game's render instance list "
        "before the heap is made (%u kept; %u queued old instance(s) and %u dying Keyblade(s) in the range dropped; walk %s%s; "
        "%u unlinked so far, %u damaged walk(s)%s)",
        make, what, reinterpret_cast<void*>(live), reinterpret_cast<void*>(lo), reinterpret_cast<void*>(hi), r.unlinked, r.steps,
        r.kept, queued, dying,
        r.end == il::End::Ended ? "clean" : r.end == il::End::Damaged ? "DAMAGED" : "TOO LONG",
        r.end == il::End::Ended ? "" : " (damaged at make time: nothing written; the damage began before this make)",
        g_purgeUnlinked, g_purgeDamagedWalks, r.writeFailed ? ", a WRITE FAILED" : "");
    if (bad)
        LogLine("form look: model heap make %u: the list walk at make time ended %s (prev node %p, bad value %p, %u nodes read)%s",
            make, r.end == il::End::Damaged ? "DAMAGED" : r.end == il::End::TooLong ? "TOO LONG" : "clean", reinterpret_cast<void*>(r.prev),
            reinterpret_cast<void*>(r.bad), r.steps, r.writeFailed ? ", a write failed" : "");
}

// An old instance whose checks could not finish waits longer each time (no cap on the tries), keeping its place in the queue.
void RetryOldInstanceLater(OldInstance& o, const char* why) {
    const std::uint32_t wait = kh2coop::instance_list::RetryDelayMs(o.tries);
    o.due = GetTickCount64() + wait;
    ++o.tries;
    ++g_oldRetries;
    static unsigned lines = 0;
    static ULONGLONG lastLine = 0;
    const ULONGLONG now = GetTickCount64();
    if (lines < 8 || now >= lastLine + 60000) {
        ++lines;
        lastLine = now;
        LogLine("form look: the checks of old render instance %p could not finish (%s): tried again in %u s (try %u; %u retries so "
            "far)", reinterpret_cast<void*>(o.instance), why, wait / 1000, o.tries, g_oldRetries);
    }
}

void FreeOldInstances() {
    InstanceCensusTick();
    // not while the game lays its files out or reads them: models and their lists move under a native layout
    if (!g_oldInstanceCount) return;
    if (!IsLoaderQuiet()) {
        static bool overdueLogged = false;
        if (!overdueLogged && GetTickCount64() > g_oldInstances[0].due + 30000) {
            overdueLogged = true;
            LogLine("form look: %u old render instances wait for the loader to go quiet (over 30 s)", g_oldInstanceCount);
        }
        return;
    }
    static std::uintptr_t goneModelList[4]{};  // a list of our own (+0x10 head) for an instance whose model is gone
    static unsigned goneFreed = 0;
    for (unsigned i = 0; i < g_oldInstanceCount;) {
        OldInstance& o = g_oldInstances[i];
        if (GetTickCount64() < o.due) { ++i; continue; }
        std::uintptr_t model = 0;
        bool damaged = false;
        const char* why = g_oldInstanceFreesOff ? "frees are off after a fault" : WhyNotFreeGuarded(o, model, damaged);
        using kh2coop::instance_list::ListingAction;
        const ListingAction action = why ? ListingAction::Retry : kh2coop::instance_list::AfterListing(damaged, model != 0, true);
        if (why == kWornAgain || why == kDyingBlade) {
            ++g_oldInstancesInUse;
        } else if (why && kh2coop::instance_list::ClassifyWhy(why) == kh2coop::instance_list::WhyKind::Retry) {
            RetryOldInstanceLater(o, why);
            ++i;
            continue;
        } else if (why) {
            KeptOldInstance(o.instance, why);
        } else {
            const std::uintptr_t allocator = Read<std::uintptr_t>(o.instance + 0x18);
            const std::uintptr_t list = model ? model : reinterpret_cast<std::uintptr_t>(goneModelList);
            const std::uintptr_t release =
                model ? Read<std::uintptr_t>(Read<std::uintptr_t>(model) + 0x48) : GameBase() + kReleaseInstance;
            __try {
                if (!model) goneModelList[2] = o.instance;
                *reinterpret_cast<std::uintptr_t*>(o.instance + 0x20) = list;  // the live model that lists it, or our list
                reinterpret_cast<void(__fastcall*)(std::uintptr_t, std::uintptr_t, std::uintptr_t)>(release)(list, allocator,
                                                                                                             o.instance);
                goneModelList[2] = 0;
                if (o.tries) ++g_oldRetryFreed;
                if (action == ListingAction::FreeGoneDamaged) {
                    ++g_oldFreedDamaged;
                    if (g_oldFreedDamaged <= 8)
                        LogLine("form look: an old render instance %p freed with the game's instance list damaged (no live model "
                            "lists it in the part that could be read; %u so far)", reinterpret_cast<void*>(o.instance),
                            g_oldFreedDamaged);
                }
                if (!model) ++goneFreed;
                if (g_oldInstancesFreed++ < 5 || (!model && goneFreed <= 5) || g_oldInstancesFreed % 50 == 0)
                    LogLine("form look: an old render instance %p freed%s (%u freed, %u of them with the model gone, %u left "
                        "alive, %u in use again)", reinterpret_cast<void*>(o.instance), model ? "" : " (its model gone)",
                        g_oldInstancesFreed, goneFreed, g_oldInstancesSkipped, g_oldInstancesInUse);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                goneModelList[2] = 0;
                g_oldInstanceFreesOff = true;
                LogLine("form look: freeing the old render instance %p (model %p) faulted (%#lx): no more frees this "
                    "session", reinterpret_cast<void*>(o.instance), reinterpret_cast<void*>(model), GetExceptionCode());
            }
        }
        g_oldInstances[i] = g_oldInstances[--g_oldInstanceCount];
    }
}

// Every render instance the mod makes goes through here. The game's make (model vtable +0x40, exe+0x1C21E0) takes two
// blocks from a first-fit allocator with no null check: no hole means a write through 0x70 (exe+0x14228E), and a failed
// second request leaves a half-built instance on the game's list. So the holes are read first (the arithmetic of
// exe+0x19C2B0, nothing allocated) and the make is skipped unless both fit; the make runs under a guard.
enum class MakeResult { Made, NoRoom, Faulted };
struct ModelHeapRead {
    bool known = false;                // the sizes and the holes were read
    std::uint32_t size1 = 0, size2 = 0;
    int holeCount = 0, hint = -1;
    std::uint32_t largest = 0;
    std::uint64_t inUse = 0;
};
std::uintptr_t g_unsureSwapCopy = 0;  // a copy whose set could not be put back after a failed swap (ApplyWornLook trusts nothing there)
constexpr int kMaxHeapHoles = 16384;
std::uint32_t g_heapHoles[kMaxHeapHoles];

// Reads the two request sizes of the model and the allocator's holes (game thread). No C++ objects here: it holds the __try.
void ReadModelHeap(std::uintptr_t model, ModelHeapRead& out) {
    out = ModelHeapRead{};
    __try {
        const std::uintptr_t vtable = *reinterpret_cast<std::uintptr_t*>(model);
        const std::uintptr_t header = *reinterpret_cast<std::uintptr_t*>(model + 8);
        const unsigned bones = *reinterpret_cast<std::uint16_t*>(header + 0x10);
        // the two getters 1C21E0 calls on the model first (+0x58 four times, +8 once): same arguments, same order
        const int vcall58 = reinterpret_cast<int(__fastcall*)(std::uintptr_t)>(*reinterpret_cast<std::uintptr_t*>(vtable + 0x58))(model);
        const int vcall8 = reinterpret_cast<int(__fastcall*)(std::uintptr_t)>(*reinterpret_cast<std::uintptr_t*>(vtable + 8))(model);
        const std::uint64_t round16 = (static_cast<std::uint64_t>(static_cast<std::int64_t>(vcall58)) + 0xF) & ~0xFull;
        const std::uint64_t size1 = static_cast<std::uint64_t>(bones + 0x13) * 0x30 + static_cast<std::uint32_t>(vcall8 * 2) + round16;
        const std::uint64_t size2 = static_cast<std::uint64_t>(bones) * 0xC0;
        if (size1 > 0x2000000 || size2 > 0x2000000 || !bones) return;  // not a model we understand: leave it to the game
        const std::uintptr_t alloc = *reinterpret_cast<std::uintptr_t*>(GameBase() + kInstanceAllocator);
        if (!alloc) return;
        const std::uintptr_t end = *reinterpret_cast<std::uintptr_t*>(alloc + 0x48);
        const std::uintptr_t hint = *reinterpret_cast<std::uintptr_t*>(alloc + 0x58);
        out.inUse = *reinterpret_cast<std::uint64_t*>(alloc + 0x50);
        int n = 0;
        for (std::uintptr_t b = alloc + 0x60; b != end; b = *reinterpret_cast<std::uintptr_t*>(b)) {
            if (n >= kMaxHeapHoles || !b) return;  // a broken list: unknown
            const std::uint32_t next = static_cast<std::uint32_t>(*reinterpret_cast<std::uintptr_t*>(b));
            const std::uint32_t size = *reinterpret_cast<std::uint32_t*>(b + 0x10);
            const std::uint32_t hole = next - size - static_cast<std::uint32_t>(b);
            if (b == hint && hint + size < end) out.hint = n;  // the allocator's first try (its condition is need-independent)
            if (hole > out.largest) out.largest = hole;
            g_heapHoles[n++] = hole;
        }
        out.holeCount = n;
        out.size1 = static_cast<std::uint32_t>(size1);
        out.size2 = static_cast<std::uint32_t>(size2);
        out.known = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out.known = false;
    }
}

// True when the model's two requests would both get a block (or when that cannot be told: the game decides then).
bool ModelRoomFor(std::uintptr_t model, const char* what) {
    ModelHeapRead heap;
    ReadModelHeap(model, heap);
    static unsigned unknown = 0, refused = 0;
    if (!heap.known) {
        if (++unknown <= 3)
            LogLine("form look: model heap: cannot read the room for %s (model %p): the game decides (%u times)", what,
                reinterpret_cast<void*>(model), unknown);
        return true;
    }
    if (kh2coop::model_heap::FitsTwo(g_heapHoles, heap.holeCount, heap.hint, heap.size1, heap.size2)) return true;
    if (kh2coop::model_heap::ShouldLogRefusal(++refused))
        LogLine("form look: model heap: no room for %s (model %p): sizes %#x + %#x, %d holes, largest hole %#x, %llu bytes in use, "
            "%u old render instances waiting, %u left alive: not made (%u refusals)", what, reinterpret_cast<void*>(model),
            heap.size1, heap.size2, heap.holeCount, heap.largest, static_cast<unsigned long long>(heap.inUse), g_oldInstanceCount,
            g_oldInstancesSkipped, refused);
    return false;
}

// Logs the model heap's state at the game's own body makes (Drive, Revert, Limit): the first 60 calls, then every 5th.
// Read-only; no C++ objects here: it holds the __try.
void ModelHeapCensusImpl(const char* why) {
    static unsigned lines = 0;
    if (++lines > 60 && lines % 5 != 0) return;
    int holes = 0;
    std::uint32_t largest = 0;
    std::uint64_t inUse = 0, total = 0;
    bool known = false;
    __try {
        const std::uintptr_t alloc = *reinterpret_cast<std::uintptr_t*>(GameBase() + kInstanceAllocator);
        if (alloc) {
            const std::uintptr_t end = *reinterpret_cast<std::uintptr_t*>(alloc + 0x48);
            total = end - *reinterpret_cast<std::uintptr_t*>(alloc + 0x40);
            inUse = *reinterpret_cast<std::uint64_t*>(alloc + 0x50);
            known = true;
            for (std::uintptr_t b = alloc + 0x60; b != end; b = *reinterpret_cast<std::uintptr_t*>(b)) {
                if (holes >= kMaxHeapHoles || !b) { known = false; break; }
                const std::uint32_t next = static_cast<std::uint32_t>(*reinterpret_cast<std::uintptr_t*>(b));
                const std::uint32_t hole = next - *reinterpret_cast<std::uint32_t*>(b + 0x10) - static_cast<std::uint32_t>(b);
                if (hole > largest) largest = hole;
                ++holes;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        known = false;
    }
    if (!known) {
        LogLine("form look: model heap census (%s): cannot read the heap", why);
        return;
    }
    LogLine("form look: model heap census (%s): %d holes, largest hole %#x, %llu of %llu bytes in use, %u old render instances "
        "waiting, %u left alive", why, holes, largest, static_cast<unsigned long long>(inUse),
        static_cast<unsigned long long>(total), g_oldInstanceCount, g_oldInstancesSkipped);
}

// The make itself (the only raw call of the model's make in this file).
std::uintptr_t MakeInstanceRaw(std::uintptr_t model, bool& faulted) {
    using MakeInstanceFn = std::uintptr_t(__fastcall*)(std::uintptr_t, std::uintptr_t);
    faulted = false;
    const auto make = reinterpret_cast<MakeInstanceFn>(Read<std::uintptr_t>(Read<std::uintptr_t>(model) + 0x40));
    const std::uintptr_t allocator = Read<std::uintptr_t>(GameBase() + kInstanceAllocator);
    __try {
        return make(model, allocator);
    } __except (TraceLookException(GetExceptionInformation(), "making a render instance")) {
        faulted = true;
        return 0;
    }
}

// Makes a render instance of `model` for `what` (a log word). 0 with `result` NoRoom (nothing made) or Faulted (logged) or
// Made (the game's make returned null itself).
std::uintptr_t MakeInstanceGuarded(std::uintptr_t model, const char* what, MakeResult& result) {
    result = MakeResult::Made;
    if (!ModelRoomFor(model, what)) {
        result = MakeResult::NoRoom;
        return 0;
    }
    bool faulted = false;
    const std::uintptr_t instance = MakeInstanceRaw(model, faulted);
    if (faulted) {
        result = MakeResult::Faulted;
        LogLine("form look: making the render instance for %s (model %p) faulted: not made", what, reinterpret_cast<void*>(model));
    }
    return instance;
}

bool RebuildWeaponRender(std::uintptr_t weapon, const MovedFiles& moved){
    const auto model=Fn<std::uintptr_t(__fastcall*)(std::uintptr_t)>(kSetToModel)(weapon+kSetOffset);
    if(!model)return false;
    MakeResult made;
    const auto instance=MakeInstanceGuarded(model, "weapon render", made);
    if(!instance)return false;
    const auto old=Read<std::uintptr_t>(weapon+kInstanceOffset);
    *reinterpret_cast<std::uintptr_t*>(weapon+kModelOffset)=model;
    *reinterpret_cast<std::uintptr_t*>(weapon+kInstanceOffset)=instance;
    const auto texture=Fn<std::uintptr_t(__fastcall*)(std::uintptr_t)>(kSetToTexture)(weapon+kSetOffset);
    if(texture){
        Fn<void(__fastcall*)(std::uintptr_t,std::uintptr_t)>(kBindInstanceTexture)(instance,texture);
        *reinterpret_cast<std::uintptr_t*>(weapon+kTextureOffset)=texture;
        *reinterpret_cast<unsigned*>(weapon+kFlagsOffset9B8)|=2;
    }
    Fn<void(__fastcall*)(std::uintptr_t)>(kFinishInstance)(instance);
    Fn<void(__fastcall*)(std::uintptr_t)>(kShadowLodStep)(weapon);
    // The previous instance goes back 2 s later (the draw may still hold it this frame), its link following the move.
    if (old && old != instance) DeferFreeInstance(old, &moved);
    LogLine("weapon render lifetime: rebuilt actor %p instance %p -> %p from moved model %p",
        reinterpret_cast<void*>(weapon),reinterpret_cast<void*>(old),reinterpret_cast<void*>(instance),reinterpret_cast<void*>(model));
    return true;
}

bool RebuildRemoteBodyRender(std::uintptr_t actor, const MovedFiles& moved) {
    auto set = actor + kSetOffset;
    auto model = Fn<std::uintptr_t(__fastcall*)(std::uintptr_t)>(kSetToModel)(set);
    if (!model) return false;
    MakeResult made;
    auto instance = MakeInstanceGuarded(model, "remote body render", made);
    if (!instance) return false;
    const std::uintptr_t old = Read<std::uintptr_t>(actor + kInstanceOffset);
    if (old && old != instance) DeferFreeInstance(old, &moved);  // given back 2 s later, its link following the move
    *reinterpret_cast<std::uintptr_t*>(actor + kModelOffset) = model;
    *reinterpret_cast<std::uintptr_t*>(actor + kInstanceOffset) = instance;
    auto texture = Fn<std::uintptr_t(__fastcall*)(std::uintptr_t)>(kSetToTexture)(set);
    if (texture) {
        Fn<void(__fastcall*)(std::uintptr_t, std::uintptr_t)>(kBindInstanceTexture)(instance, texture);
        *reinterpret_cast<std::uintptr_t*>(actor + kTextureOffset) = texture;
        *reinterpret_cast<unsigned*>(actor + kFlagsOffset9B8) |= 2;
    }
    Fn<void(__fastcall*)(std::uintptr_t)>(kFinishInstance)(instance);
    Fn<void(__fastcall*)(std::uintptr_t)>(kShadowLodStep)(actor);
    return true;
}

// A holder (actor or weapon) keeps three file places at +0x920..+0x930; one that is a moved file's old place gets the new
// one. A slot the per-move walk already moved is not carried again: it could match another file's old place.
void RepointFileSlots(std::uintptr_t holder, const MovedFiles& moved, CarryStats& stats) {
    for (std::uintptr_t offset = 0x920; offset <= 0x930; offset += 8) {
        const auto result = kh2coop::slot_follow::RepairWord(*reinterpret_cast<std::uintptr_t*>(holder + offset), holder + offset, true,
            g_carried, g_carriedN, true, moved.from, moved.size, moved.to, moved.count);
        if (result == kh2coop::slot_follow::RepairResult::SkippedFollowed) ++stats.skipped;
        else if (result == kh2coop::slot_follow::RepairResult::Carried) {
            ++stats.carried;
            ++stats.notFollowed;  // the walk left it (another entry starts at its old place) or did not see it
        }
    }
}

// The copy's look put on again after a layout: its swap notes the old instance through these moves. The pointer to the
// moves (a local of the caller) is cleared on every way out, a fault included.
void ApplyWornLookAfterMoves(const MovedFiles& moved) {
    g_layoutMoves = &moved;
    __try {
        ApplyWornLook(L().shownObject, true);
    } __finally {
        g_layoutMoves = nullptr;
    }
}

// `actor` is the known copy of a live look (the second look's too).
bool IsAnyLookCopy(std::uintptr_t actor) {
    for (int k = 0; k < kLookCount; ++k)
        if (g_looks[k].knownCopy == actor && (k == 0 || g_looks[k].target == actor)) return true;
    return false;
}

void RetargetMovedFiles(const char* who) {
    if (!SnapLook().weaponPointerSnapshot && (!L().knownCopy || FormTarget() != L().knownCopy)) return;
    if (CurLookIndex() != 0 && (!L().knownCopy || FormTarget() != L().knownCopy)) return;  // look 1 only for its own copy
    PutBackOurSecondBlade();  // the repair reads the copy's slots; a teardown can empty slot 1 during the hold
    MovedFiles moved;
    // The worn files first: each entry that the game freed is dropped, each that sits elsewhere now is a move.
    for (int worn = 0; worn < kWornSlotCount; ++worn) {
        const std::uintptr_t entry = L().wornEntries[worn];
        if (!entry) continue;
        if (!LiveResource(entry)) {  // freed by the layout: nothing to follow
            LogLine("form look: %s: the copy's %s (worn slot %d, entry %p) was freed by the game: left out",
                who, L().wornName[worn][0] ? L().wornName[worn] : "file", worn, reinterpret_cast<void*>(entry));
            L().wornEntries[worn] = L().wornAddresses[worn] = 0;
            continue;
        }
        const std::uintptr_t nowAt = Read<std::uintptr_t>(entry + 0x58);
        if (nowAt == L().wornAddresses[worn]) continue;
        LogLine("form look: %s moved the copy's %.40s %p -> %p", who, reinterpret_cast<const char*>(entry + 4),
            reinterpret_cast<void*>(L().wornAddresses[worn]), reinterpret_cast<void*>(nowAt));
        moved.Add(L().wornAddresses[worn], Read<std::uint32_t>(entry + 0x50), nowAt);
    }
    // Pointers noted before the layout: files not yet known to have moved are added, then the pointers follow.
    const bool captured = SnapLook().weaponPointerSnapshot;
    if (captured) {
        for (unsigned i = 0; i < SnapLook().weaponPointerCount && moved.count < 512; ++i) {
            const WeaponPointerSnapshot& note = SnapLook().weaponPointers[i];
            if (!LiveResource(note.resource)) continue;  // its file was freed: no new place to move it to
            const std::uintptr_t newBase = Read<std::uintptr_t>(note.resource + 0x58);
            if (newBase + note.offset == note.value) continue;
            if (moved.HasNewPlace(newBase)) continue;
            moved.Add(note.value - note.offset, Read<std::uintptr_t>(note.resource + 0x50), newBase);
        }
        RestoreWeaponPointers();
    }
    if (moved.count == 0) {
        if (CurLookIndex() == 0) {  // the snapshot is look 0's; the look run last (0) ends it
            SnapLook().weaponPointerSnapshot = false;
            SnapLook().weaponPointerCount = 0;
        }
        return;
    }
    // The file sets of the copy and of its two Keyblades keep their files by place, so they take the new places.
    std::uintptr_t holders[3] = {L().knownCopy, 0, 0};
    if (L().knownCopy) {
        holders[1] = Read<std::uintptr_t>(L().knownCopy + kWeaponOffsets[0]);
        holders[2] = Read<std::uintptr_t>(L().knownCopy + kWeaponOffsets[1]);
    }
    if (!captured) {
        CarryStats stats;
        for (const std::uintptr_t holder : holders) {
            if (holder) RepointFileSlots(holder, moved, stats);
        }
        if (L().knownCopy) RebaseControllers(L().knownCopy, moved.from, moved.size, moved.to, moved.count, stats);
        static unsigned carryLogged = 0;
        if ((stats.skipped || stats.notFollowed || g_carriedLost) && (carryLogged++ < 20 || carryLogged % 20 == 0))
            LogLine("form look: carry once (%s): %u controller words / file slots the move walk already followed were not carried again, "
                "%u carried from the old place, %u of them words the walk should have followed (left or not seen), %u walk records "
                "lost so far (pool %d, #%u)", who, stats.skipped, stats.carried, stats.notFollowed, g_carriedLost,
                g_carriedN, carryLogged);
    }
    // The noted places become the true ones, or a later repair without a snapshot would carry words that are already final.
    for (int worn = 0; worn < kWornSlotCount; ++worn)
        if (L().wornEntries[worn] && L().wornAddresses[worn]) L().wornAddresses[worn] = Read<std::uintptr_t>(L().wornEntries[worn] + 0x58);
    if (CurLookIndex() == 0) {
        SnapLook().weaponPointerSnapshot = false;
        SnapLook().weaponPointerCount = 0;
    }
    // A valid actor +0xA88 is not enough: the render instance embeds compressed handles into the model file, and a stale one
    // writes through them. So only weapons whose model file moved are rebuilt.
    const std::uintptr_t weapons[2] = {holders[1], holders[2]};
    bool rebuild[2] = {false, false};
    for (unsigned i = 0; i < 2; ++i) {
        if (!weapons[i]) continue;
        rebuild[i] = moved.HasNewPlace(Read<std::uintptr_t>(weapons[i] + 0x920));
    }
    LogLine("form look: the look goes on again from the files' new places");
    if (L().knownCopy && FormTarget() == L().knownCopy) ApplyWornLookAfterMoves(moved);
    for (unsigned i = 0; i < 2; ++i) {
        if (!rebuild[i] || !L().knownCopy) continue;
        if (Read<std::uintptr_t>(L().knownCopy + kWeaponOffsets[i]) != weapons[i]) continue;
        if (!RebuildWeaponRender(weapons[i], moved)) LogLine("weapon render lifetime: could not rebuild moved model instance");
    }
    // The other remote players' bodies and weapons: their model choice stays the peer's own skin; only the moved
    // resources and the cached render instance are refreshed.
    for (unsigned peer = 0; peer < kPartyPlayerCount && CurLookIndex() == 0; ++peer) {  // (look 0, which runs last, does it once)
        const std::uintptr_t remote = PartyPlayerForPeer(peer);
        if (!remote || remote == L().knownCopy || IsAnyLookCopy(remote)) continue;
        if (moved.HasNewPlace(Read<std::uintptr_t>(remote + 0x920)) && !RebuildRemoteBodyRender(remote, moved))
            LogLine("weapon lifetime: could not rebuild peer %u's moved body instance", peer);
        for (unsigned slot = 0; slot < 2; ++slot) {
            const std::uintptr_t weapon = Read<std::uintptr_t>(remote + kWeaponOffsets[slot]);
            if (!weapon) continue;
            if (moved.HasNewPlace(Read<std::uintptr_t>(weapon + 0x920)) && !RebuildWeaponRender(weapon, moved))
                LogLine("weapon render lifetime: could not rebuild peer %u's moved weapon instance", peer);
        }
    }
}

// Test setting: KH2COOP_TEST_HOLD_MS keeps every hold at least that long, so long holds (125 ms and more, as on a slow
// host) can be reproduced on a fast PC.
bool HoldShorterThanTest() {
    static const int ms = SettingInt("KH2COOP_TEST_HOLD_MS", 0);
    return ms > 0 && g_heldLookCount && GetTickCount64() - g_heldLookSince < static_cast<unsigned long long>(ms);
}

bool AnyWornFileMoved() {
    for (int k = 0; k < kLookCount; ++k)
        if (g_looks[k].wornFileMoved) return true;
    return false;
}

void ReResolveFormThreads(const char* why);  // defined with the form script code
void SlotCensusIfMoved();  // defined after g_moveCount

// ---------------------------------------------------------------------------------------------------------------------------
// Our own live summon actor (exe+0x2A24EE8 / 0x2A24EF0, see own_summon_rules.hpp) keeps +0xA88 and its render command
// lists at the old place when a layout moves its model file. The per-move walk follows +0xA88, the actor is held from the
// first moved file, and its render is rebuilt once the loader is quiet (RebuildRemoteBodyRender), else a crash at
// exe+0x3CC1E9.
constexpr std::uintptr_t kSummonSlotsRva = 0x2A24EE8;  // u64[2]: our summon actors (companion_sync.cpp)
kh2coop::own_summon::Pending g_ownSummon;
unsigned g_ownSummonHeld = 0, g_ownSummonRebuilt = 0, g_ownSummonForgot = 0, g_ownSummonFaults = 0;

// Our summon actors now (0 where a slot is empty).
void OwnSummonActors(std::uintptr_t (&out)[2]) {
    out[0] = out[1] = 0;
    __try {
        out[0] = Read<std::uintptr_t>(GameBase() + kSummonSlotsRva);
        out[1] = Read<std::uintptr_t>(GameBase() + kSummonSlotsRva + 8);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = out[1] = 0;
    }
}

// The held actor's handle (0 when it was not held: dead flag, handle not resolving, list full).
std::uint32_t HoldOwnSummonActor(std::uintptr_t actor) {
    const bool first = !g_heldLookCount;
    HoldLookActor(actor);
    std::uint32_t handle = 0;
    for (unsigned i = 0; i < g_heldLookCount; ++i)
        if (g_heldLook[i].actor == actor) handle = g_heldLook[i].handle;
    if (first && g_heldLookCount) {
        g_heldLookSince = GetTickCount64();
        LogLine("form look: holding %u actor(s) for resource relocation (our own summon actor exe+0x%llX)", g_heldLookCount,
            static_cast<unsigned long long>(actor - GameBase()));
    }
    return handle;
}

bool OwnSummonStillThere(std::uintptr_t actor, std::uint32_t handle) {
    __try {
        return Fn<std::uintptr_t(__fastcall*)(std::uint32_t)>(kResolveHandle)(handle) == actor && !freed_actor::IsDying(Read<unsigned>(actor + 0x120));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// 1 rebuilt, 0 the rebuild said no, -1 a fault.
int RebuildOwnSummonGuarded(std::uintptr_t actor, const MovedFiles& moved) {
    __try {
        return RebuildRemoteBodyRender(actor, moved) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

// The loader is quiet (CompleteMovedLook): the files our summon actor holds are where the layout put them, the model pointer was
// followed at each move, and the render instance (its command lists point INTO the old file bytes) is made again from them. The hold
// ends with the others' (ReleaseRemoteLooks).
void RepairOwnSummonAfterLayout() {
    if (!g_ownSummon.actor) return;
    const auto verdict = kh2coop::own_summon::NextRepair(true, IsLoaderQuiet(), OwnSummonStillThere(g_ownSummon.actor, g_ownSummon.handle));
    using R = kh2coop::own_summon::Repair;
    if (verdict == R::Wait || verdict == R::None) return;
    if (verdict == R::Forget) {
        if (kh2coop::file_release::ShouldLogGuard(++g_ownSummonForgot))
            LogLine("own summon: actor exe+0x%llX ended before its render was rebuilt: nothing to rebuild (%d moved file(s) noted, #%u)",
                static_cast<unsigned long long>(g_ownSummon.actor - GameBase()), g_ownSummon.count, g_ownSummonForgot);
        g_ownSummon.Clear();
        return;
    }
    static MovedFiles moved;
    moved.count = 0;
    for (int i = 0; i < g_ownSummon.count && moved.count < 512; ++i)
        moved.Add(static_cast<std::uintptr_t>(g_ownSummon.from[i]), static_cast<std::uintptr_t>(g_ownSummon.size[i]),
                  static_cast<std::uintptr_t>(g_ownSummon.to[i]));
    const std::uintptr_t actor = g_ownSummon.actor;
    const int moves = g_ownSummon.count, lost = g_ownSummon.lost;
    const std::uintptr_t modelBefore = Read<std::uintptr_t>(actor + kModelOffset);
    const std::uintptr_t parked = static_cast<std::uintptr_t>(g_ownSummon.zeroedModel);
    const int rebuilt = RebuildOwnSummonGuarded(actor, moved);
    if (rebuilt > 0) ++g_ownSummonRebuilt;
    else if (rebuilt < 0) ++g_ownSummonFaults;
    if (rebuilt <= 0 && parked && Read<std::uintptr_t>(actor + kModelOffset) == 0 && IsModel(parked))
        *reinterpret_cast<std::uintptr_t*>(actor + kModelOffset) = parked;  // the rebuild could not: the followed model, now in place
    static unsigned repairLogged = 0;
    if (kh2coop::file_release::ShouldLogGuard(++repairLogged))
        LogLine("own summon: actor exe+0x%llX %s after %d moved file(s) (%d not noted): model %p -> %p, instance %p (%u rebuilt so far, #%u)",
            static_cast<unsigned long long>(actor - GameBase()),
            rebuilt > 0 ? "render rebuilt" : rebuilt == 0 ? "render NOT rebuilt (no model from its files)" : "render rebuild FAULTED",
            moves, lost, reinterpret_cast<void*>(modelBefore), reinterpret_cast<void*>(Read<std::uintptr_t>(actor + kModelOffset)),
            reinterpret_cast<void*>(Read<std::uintptr_t>(actor + kInstanceOffset)), g_ownSummonRebuilt, repairLogged);
    g_ownSummon.Clear();
}

void CompleteMovedLook() {
    if (!IsLoaderQuiet()) return;
    // Two looks: the second look is repaired first, look 0 (which owns the layout snapshot and ends it) last.
    for (int k = kLookCount - 1; k >= 0; --k) {
        OnLook(k, [](int) {
            if (L().wornFileMoved) {
                L().wornFileMoved = false;
                g_repairingLook = true;
                RetargetMovedFiles("completed native file layout and reads");
                g_repairingLook = false;
            } else if (CurLookIndex() == 0) {
                SnapLook().weaponPointerSnapshot = false;
                SnapLook().weaponPointerCount = 0;
            }
        });
    }
    ClearCarried();  // both looks are repaired: the walk's records end here
    // after every completed layout, also one that went around OnPlaceFileCall (the snapshot restore)
    ReResolveFormThreads("a completed layout");
    SlotCensusIfMoved();  // once per layout that moved files
    RepairOwnSummonAfterLayout();  // before the hold ends
    if (!AnyWornFileMoved() && IsLoaderQuiet() && !HoldShorterThanTest()) ReleaseRemoteLooks();
}

// Log only: each copy actor's render instance around a layout (its model link, whether that model lists it, the file);
// a move relinks only listed instances (exe+0x1A7F50). The first 600 lines; with KH2COOP_FORM_TRACE=1 also the Drive
// area's files, up to 3000 lines.
unsigned g_renderLogLines = 0;
bool FormTrace() {
    static const bool on = SettingInt("KH2COOP_FORM_TRACE", 0) == 1;
    return on;
}
bool RemoteActorUsesResource(std::uintptr_t actor, std::uintptr_t resource);
void LogCopyRender(const char* when) {
    const std::uintptr_t copy = FormTarget();
    if (!copy || g_renderLogLines >= (FormTrace() ? 3000u : 600u)) return;
    __try {
        const std::uintptr_t actors[]{copy, Read<std::uintptr_t>(copy + kWeaponOffsets[0]), Read<std::uintptr_t>(copy + kWeaponOffsets[1])};
        for (std::uintptr_t a : actors) {
            if (!a) continue;
            const std::uintptr_t instance = Read<std::uintptr_t>(a + kInstanceOffset), model = Read<std::uintptr_t>(a + kModelOffset);
            const std::uintptr_t link = instance ? Read<std::uintptr_t>(instance + 0x20) : 0;
            const char* file = "-";
            for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r && link; r = FollowResLink(r))
                if (ResourceContains(r, link)) { file = reinterpret_cast<const char*>(r + 4); break; }
            ++g_renderLogLines;
            LogLine("form look: %s: %s %p instance %p link %p (%s, %s, in %.40s), actor's model %p", when,
                a == copy ? "copy" : "weapon", reinterpret_cast<void*>(a), reinterpret_cast<void*>(instance),
                reinterpret_cast<void*>(link), IsModel(link) ? "a model" : "not one",
                InModelList(instance, link) ? "listed" : "NOT listed", file, reinterpret_cast<void*>(model));
        }
        if (!FormTrace() || !FormIndexOf(L().shownObject)) return;  // the files of the Drive area, while the copy wears a form
        for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r && g_renderLogLines < 3000; r = FollowResLink(r)) {
            const int group = Read<int>(r + 0x48);
            if (group < 5000 || group >= 20000 || (group >= 10000 && group < 15000)) continue;
            ++g_renderLogLines;
            LogLine("form look: %s:   %.40s group %d state %u flags %#x place %p (data at %p) size %#llx%s", when,
                reinterpret_cast<const char*>(r + 4), group, Read<std::uint8_t>(r + 1), Read<std::uint32_t>(r + 0x44),
                reinterpret_cast<void*>(Read<std::uintptr_t>(r + 0x58)), reinterpret_cast<void*>(Read<std::uintptr_t>(r + 0x60)),
                static_cast<unsigned long long>(Read<std::uint64_t>(r + 0x50)),
                RemoteActorUsesResource(copy, r) ? ", the copy's" : "");
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// A file the game marked loaded (state 3) with no place or data: the file heap was full. The game never expects that; its
// next layout (exe+0x39D89E -> exe+0x3A6A18) or an allocation from the heap's end (exe+0x39D300) crashes on it. It is put
// back to state 0, as the game's own eviction leaves a file, so it can be loaded again later.
void UnloadPlacelessFiles(const char* when) {
    static unsigned logs = 0;
    __try {
        for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r; r = FollowResLink(r)) {
            if (Read<std::uint8_t>(r + 1) != 3 || Read<std::uintptr_t>(r + 0x60) != 0 || Read<std::uintptr_t>(r + 0x58) != 0)
                continue;
            *reinterpret_cast<volatile std::uint8_t*>(r + 1) = 0;
            if (logs++ < 20)
                LogLine("form look: the file heap had no room for %.40s (group %d, %llu KB): the game marked it loaded with no "
                    "data; left unloaded (%s)",
                    reinterpret_cast<const char*>(r + 4), Read<int>(r + 0x48),
                    static_cast<unsigned long long>(Read<std::uint64_t>(r + 0x50) >> 10), when);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Read-only check: a file below group 10000 placed past the heap's floor (exe+0x29F33F0). The layout task drops it only
// at its top level (exe+0x39D460); moved first from inside another file's move (exe+0x39E690, no floor test) it lands on
// the actor heap, which starts at the floor, and crashes.
void ReportFilesPastFloor() {
    static unsigned logged = 0;
    if (logged >= 32) return;
    __try {
        const std::uintptr_t floor = Read<std::uintptr_t>(GameBase() + kNegativeHeapFloor);
        int hops = 0;
        for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r && hops < 20000 && logged < 32;
             r = FollowResLink(r), ++hops) {
            const int group = Read<int>(r + 0x48);
            const std::uintptr_t place = Read<std::uintptr_t>(r + 0x58);
            const std::uint64_t size = Read<std::uint64_t>(r + 0x50);
            // state 0 (asked, its read not started) is left there unread; 1-2 is a read into that place, 3 a loaded file
            if (group < 0 || group >= 10000 || !place || place + size <= floor || Read<std::uint8_t>(r + 1) == 0) continue;
            ++logged;
            LogLine("form look: layout: %.40s (group %d, state %u, %llu KB, from %p to %p) placed past the file heap's "
                "floor %p by %llu KB", reinterpret_cast<const char*>(r + 4), group,
                Read<std::uint8_t>(r + 1), static_cast<unsigned long long>(size >> 10),
                reinterpret_cast<void*>(Read<std::uintptr_t>(r + 0x60)), reinterpret_cast<void*>(place),
                reinterpret_cast<void*>(floor), static_cast<unsigned long long>((place + size - floor) >> 10));
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// The first live look's copy (look 0's, else the second look's): the one the layout hooks snapshot for.
std::uintptr_t FirstLookCopy() {
    std::uintptr_t first = 0;
    EachLook([&](int) {
        if (!first) first = FormTarget();
    });
    return first;
}


// The "file groups" census: one line per group-set change (>= 2 s apart) or every 20 s, at most 400 a run: bytes per file
// group, the six layout reservations and the room left.
unsigned g_censusLines = 0;
// Reads the file list into the census (no objects with destructors here: SEH). False when the list was unreadable.
bool ReadCensus(file_census::Census* c, unsigned long long* limitBytes, unsigned* limitFiles) {
    __try {
        int hops = 0;
        for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r && hops < 20000; r = FollowResLink(r), ++hops) {
            const int group = Read<int>(r + 0x48);
            const std::uint64_t size = Read<std::uint64_t>(r + 0x50);
            c->Add(group, size);
            if (group == 5000 && _strnicmp(reinterpret_cast<const char*>(r + 4), "limit/", 6) == 0) {
                *limitBytes += size;
                ++*limitFiles;
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void FileCensusMaybe() {
    static std::uint32_t lastSig = 0;
    static std::uint64_t lastMs = 0;
    const std::uint64_t now = GetTickCount64();
    file_census::Census c;
    unsigned long long limitBytes = 0;
    unsigned limitFiles = 0;
    if (!ReadCensus(&c, &limitBytes, &limitFiles)) {
        static unsigned faults = 0;
        if (faults++ < 3) LogLine("form look: file groups census faulted while reading the file list (counted, goes on)");
        return;
    }
    const std::uint32_t sig = c.Signature();
    if (!file_census::Due(sig != lastSig, lastMs, now, g_censusLines, 400)) return;
    lastSig = sig;
    lastMs = now;
    ++g_censusLines;
    std::uint32_t reserves[kLayoutAreaCount]{};
    for (int i = 0; i < kLayoutAreaCount; ++i) reserves[i] = Read<std::uint32_t>(GameBase() + kAreaReserves + 4u * i);
    long long room = 0;
    int blocks = 0;
    const bool roomKnown = FileHeapRoom(room, blocks);
    char list[600];
    c.Format(list, sizeof(list));
    LogLine("form look: file groups: %s | own 5000-5049 %llu KB (most seen %llu KB), limit_preload %u files %llu KB, menu "
            "5100-9999 %llu KB, looks 5050-5069 %llu KB | reserves %#x %#x %#x %#x %#x %#x | room %lld KB, %d top blocks | "
            "copy look busy %d",
        list, static_cast<unsigned long long>(c.BytesIn(5000, 5049) >> 10), static_cast<unsigned long long>(g_ownAreaMost >> 10),
        limitFiles, limitBytes >> 10, static_cast<unsigned long long>(c.BytesIn(5100, 9999) >> 10),
        static_cast<unsigned long long>(c.BytesIn(5050, 5069) >> 10), reserves[0], reserves[1], reserves[2], reserves[3],
        reserves[4], reserves[5], roomKnown ? room >> 10 : 0LL, blocks, FormLookCopyBusy() ? 1 : 0);
}

// Our own layouts must never start over a read in flight (every path waits on ModLoadGateOpen); if one does, log the first
// file. Game-started layouts are not checked.
void NoteOwnLayoutOverReads() {
    unsigned inFlight = 0, firstState = 0;
    char firstName[40] = "?";
    for (std::uintptr_t res = Read<std::uintptr_t>(GameBase() + kFileListHead); res != 0; res = FollowResLink(res)) {
        const std::uint8_t state = Read<std::uint8_t>(res + 1);
        const int group = Read<int>(res + 0x48);
        if (group >= 10000 || state == 0 || state == 3) continue;
        if (inFlight++ == 0) {
            firstState = state;
            const char* name = FileNameOfEntry(res);
            if (name) std::snprintf(firstName, sizeof(firstName), "%.38s", name);
        }
    }
    if (inFlight == 0) return;
    static unsigned noted = 0;
    ++noted;
    if (noted <= 20 || noted % 20 == 0)
        LogLine("form look: LAYOUT OVER A READ IN FLIGHT: %u entr%s still reading (first %s, state %u), caller %p, #%u", inFlight,
            inFlight == 1 ? "y" : "ies", firstName, firstState, _ReturnAddress(), noted);
}

void __fastcall HookLayout() {
    ++g_layoutCount;
    if (g_ownLayoutDepth > 0) NoteOwnLayoutOverReads();
    UnloadPlacelessFiles("before a layout");
    const auto copy = FirstLookCopy();
    if (copy) {
        // 39D460(task) waits for earlier reads before this layout (FUN_14039d590) only when task is non-zero. BeginLookLoads
        // passes 0, so reads can be in flight here. Note the current places now, before new ones are assigned.
        SnapshotWeaponPointers(copy);
        HoldRemoteLooks();
        LogCopyRender("before the layout");
    }
    g_realLayout();
    if (copy) LogCopyRender("after the layout");
    ReportFilesPastFloor();
    NoteOwnDriveFiles();
    FileCensusMaybe();
}

// A log of recent file moves (exe+0x39E690 copies a file to the layout's new place), so an AI script thread left pointing
// into the old place can follow it.
struct FileMove { std::uintptr_t entry, from, size, to; std::uint64_t tickMs; char name[40]; };
FileMove g_moves[256]{};
unsigned g_moveCount = 0;
unsigned g_usedMoves = 0;  // of them files somebody uses: the others were let go and only lie there until their place is needed

// The first file being read that is not a new look file nobody wears yet, 0 none: then the copies don't have to wait.
std::uintptr_t ReadTheyWaitFor() {
    for (std::uintptr_t res = Read<std::uintptr_t>(GameBase() + kFileListHead); res != 0; res = FollowResLink(res)) {
        const std::uint8_t state = Read<std::uint8_t>(res + 1);
        const int group = Read<int>(res + 0x48);
        if (state == 0 || state == 3 || group >= kLetGoGroup) continue;
        if (group < kLookGroups[0] || group > kLookGroups[1] + 2 || IsWornEntry(res)) return res;
        for (unsigned i = 0; i < SnapLook().weaponPointerCount; ++i)
            if (SnapLook().weaponPointers[i].resource == res) return res;
    }
    return 0;
}

void __fastcall HookStartLoads(std::uintptr_t task) {
    const unsigned heldBefore = g_heldLookCount, skipsBefore = g_renderSkipsOwed, movesBefore = g_usedMoves;
    const bool repairOwed = AnyWornFileMoved();
    g_realStartLoads(task);
    if (heldBefore == 0 && g_heldLookCount != 0 && !HoldShorterThanTest() && !IsLoaderQuiet()) {
        // Nothing the copies use lies elsewhere now: they may go on at once. A friend's Drive start would stand still and begin
        // late for the whole read.
        const std::uintptr_t waited = ReadTheyWaitFor();
        const unsigned moved = g_usedMoves - movesBefore;
        if (moved == 0 && !repairOwed && waited == 0) {
            for (auto& look : g_looks) look.wornFileMoved = false;  // set for every worn file the layout looked at, moved or not
            g_renderSkipsOwed = skipsBefore;
            ReleaseRemoteLooks();
            g_newLookFilesRead = true;
        } else if (static unsigned noted = 0; noted++ < 40) {
            LogLine("form look: the copies wait for the whole read: %u files in use moved (the last move %.40s), repair owed %d, read %.40s (group %d)", moved,
                moved ? g_moves[(g_moveCount - 1) % 256].name : "-", repairOwed ? 1 : 0,
                waited ? reinterpret_cast<const char*>(waited + 4) : "-", waited ? Read<int>(waited + 0x48) : 0);
        }
    }
    if (FirstLookCopy()) LogCopyRender("after the moves");
    FollowFileSlotsEarly();  // before anything this frame can release a file by its old place
    // Revert also calls 39D460(0), with no trailing wait (39E340). Repair here, before returning: at our next spawn step the
    // renderer has already read the old MDLX pointers.
    CompleteMovedLook();
}


// the slot census runs once per completed layout that moved a file, never per move
void SlotCensusIfMoved() {
    static unsigned lastMoves = 0;
    if (g_moveCount == lastMoves) return;
    lastMoves = g_moveCount;
    RunSlotCensus("after a layout");
}

bool ReadableRange(std::uintptr_t p, std::size_t n) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (p < 0x10000 || !VirtualQuery(reinterpret_cast<const void*>(p), &mbi, sizeof(mbi))) return false;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return false;
    return p + n <= reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

// Actors whose BART (+0xAB8) lies in a file being read again (OnPlaceFileCall): an empty one meanwhile.
alignas(16) std::uint8_t g_emptyBart[0x200]{};
struct RereadBart { std::uintptr_t actor, entry, offset; char name[48]; };
constexpr unsigned kRereadBarts = 32;
RereadBart g_rereadBart[kRereadBarts]{};
unsigned g_rereadBartCount = 0;

void FollowRereadBarts() {
    for (unsigned i = 0; i < g_rereadBartCount;) {
        const RereadBart b = g_rereadBart[i];
        bool keep = false;
        __try {
            if (Read<std::uintptr_t>(b.actor + 0xAB8) == reinterpret_cast<std::uintptr_t>(g_emptyBart)) {
                bool listed = false;
                for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r && !listed; r = FollowResLink(r))
                    listed = r == b.entry && _stricmp(reinterpret_cast<const char*>(r + 4), b.name) == 0;
                const std::uint8_t state = listed ? Read<std::uint8_t>(b.entry + 1) : 0;
                if (listed && (state == 1 || state == 2)) {
                    keep = true;
                } else if (listed && state == 3) {
                    const std::uintptr_t bart = Read<std::uintptr_t>(b.entry + 0x60) + b.offset;
                    *reinterpret_cast<std::uintptr_t*>(b.actor + 0xAB8) = bart;
                    LogLine("BART lifetime: %s is in again: actor exe+0x%llX's cache -> %p (count %u)", b.name,
                        static_cast<unsigned long long>(b.actor - GameBase()), reinterpret_cast<void*>(bart),
                        Read<unsigned>(bart));
                } else {
                    LogLine("BART lifetime: %s is not in (%s, state %u): actor exe+0x%llX keeps no commands", b.name,
                        listed ? "listed" : "gone", state, static_cast<unsigned long long>(b.actor - GameBase()));
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        if (keep) ++i;
        else g_rereadBart[i] = g_rereadBart[--g_rereadBartCount];
    }
}

// Stops the effects that read a worn file about to move. A fault while listing them is swallowed.
void StopReadersBeforeMove(std::uintptr_t entry, std::uintptr_t oldPlace) {
    __try {
        const int stopped = StopEffectsInRange(oldPlace, Read<std::uintptr_t>(entry + 0x50),
                                          reinterpret_cast<const char*>(entry + 4));
        if (stopped) LogLine("form look: %.40s is about to move: %d effects reading it stopped",
                         reinterpret_cast<const char*>(entry + 4), stopped);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// True when `entry` is one of the files the copy's look points into.
bool IsWornEntryOfLook(const LookState& look, std::uintptr_t entry) {
    for (int k = 0; k < kWornSlotCount; ++k) {
        if (look.wornEntries[k] == entry) return true;
    }
    return false;
}
bool IsWornEntry(std::uintptr_t entry) {  // of any live look
    for (int k = 0; k < kLookCount; ++k)
        if (IsWornEntryOfLook(g_looks[k], entry)) return true;
    return false;
}

// True when `entry` is a file of a second Keyblade we ended that the game has not deleted yet (its model's file or one
// of the files it held): OnLookDrop keeps those across a drop, so a layout can move them while its effects run.
bool IsDyingBladeFile(std::uintptr_t entry) {
    if (!entry) return false;
    for (DyingBlade& dead : g_dyingBlades) {
        if (!dead.actor) continue;
        bool holds = dead.modelFile == entry;
        for (const std::uintptr_t f : dead.files) holds = holds || f == entry;
        if (holds && StillDying(dead)) return true;
    }
    return false;
}

// OnPlaceFileCall's move notes live in static pools used as a stack: the game's place function calls itself once per file
// of a chain (exe+0x39E73B), 41+ levels deep, and notes in each frame overflow the 1 MB stack (tools/test_hook_frames.py).
// Each call takes the slice after its callers' and gives it back on return. Game thread only; a note that does not fit is
// counted and logged.
struct BartMove { std::uintptr_t actor, oldPointer, newPointer; unsigned count, flags; };
struct FxMove { std::uintptr_t actor; unsigned field; std::uintptr_t oldPointer, newPointer; kh2coop::slot_follow::NoteKind kind; };
constexpr unsigned kBartPool = 4096;  // a level notes at most 512 (the actors walked)
constexpr unsigned kFxPool = 2048;  // a level notes at most 256
BartMove g_bartPool[kBartPool]{};
FxMove g_fxPool[kFxPool]{};
unsigned g_bartUsed = 0;
unsigned g_fxUsed = 0;
unsigned g_placeDepth = 0;      // OnPlaceFileCall levels running now
unsigned g_placeDepthMost = 0;  // the deepest seen (logged from 16 on)

// AI threads whose script pointer (thread+0) lies in a file about to move. The game never repoints them, and a live one
// then runs whatever lands in the old place (crash exe+0x41C4CF for a copy). Noted before the move, written after it only
// if unchanged (ai_follow.hpp).
struct AiMove { std::uintptr_t thread, oldScript, newScript; bool limit; unsigned flags = 0; bool form = false; unsigned home = 0; };  // limit: our Limit's own thread; flags: +0x38 at the note; form: a copy's form thread
constexpr unsigned kAiPool = 2048;
AiMove g_aiPool[kAiPool]{};
unsigned g_aiUsed = 0;
constexpr std::uintptr_t kMagicList = ::kh2coop::offsets::kMagicList;  // head record; +0 a root thread's handle, +0xC the next record's handle
constexpr std::uintptr_t kAiFirstChild = 0x48, kAiNextSibling = 0x44, kAiFlags = 0x38, kAiOwner = 0x60, kAiFormThread = 0x5B0;
constexpr std::uintptr_t kLimitThreadHandle = 0x48, kLimitFlagsOffset = 0x54;  // Limit object: its script thread's handle, end flags
void StopAiThread(std::uintptr_t thread);

constexpr unsigned kAiVisitBudget = 512;  // threads one walk visits (the actors' +0x5B0 walk has its own budget)

struct AiNoteCtx {
    AiMove* moves;
    unsigned room, count, lost, visited;
    std::uintptr_t oldPlace, newPlace;
    std::uint64_t size;
    bool inLimit = false;  // the walk is inside the Limit object's thread tree
    unsigned ended = 0;  // noted threads with the ended flag (bit 1 of +0x38)
    unsigned budgetSpent = 0;  // threads the visit budget kept from being noted (logged)
    bool faulted = false;  // the walk faulted (logged)
    // which homes this walk visits, and what it saw there (per ai_follow::Home)
    unsigned homeMask = ai_follow::kHomesShipped;  // the move's walk
    bool audit = false;                            // the audit walks every home, whatever the mask says
    unsigned curHome = 0;                          // the Home of the walk now (tags the notes)
    unsigned walkedTotal = 0;                      // threads visited (never reset)
    unsigned walked[8]{};                          // threads visited per home
    unsigned lostHome[8]{};  // notes that did not fit, per home (the pool is shared)
    unsigned actRejected = 0;                      // act threads that failed ai_follow::ActThreadAccepted
    unsigned hookRejected = 0;  // +0xD48 candidates that did not look like a thread
    unsigned hookSkippedClass = 0;                 // actors of another class whose +0xD48 was NOT read
    unsigned ctrlFilePtrs = 0;  // audit: actors whose act table (+0x4A0) / current act entry (+0x4A8) lie in the old place (not repointed)
};

bool IsFormThreadAddress(std::uintptr_t thread);  // defined with g_formThreads
void FormThreadAddresses(std::uintptr_t (&out)[kPartyPlayerCount]);
void LogFormThreadsAtMove(std::uintptr_t entry, std::uintptr_t oldPlace, std::uint64_t size, const AiNoteCtx& notes);

void NoteAiThread(AiNoteCtx& c, std::uintptr_t thread, std::uint32_t flags, bool form) {
    const std::uintptr_t script = Read<std::uintptr_t>(thread);
    if (!ai_follow::InRange(script, c.oldPlace, c.size)) return;
    for (unsigned i = 0; i < c.count; ++i)
        if (c.moves[i].thread == thread) return;
    if (ai_stop::EndedFlag(flags)) ++c.ended;
    if (c.count < c.room)
        c.moves[c.count++] = {thread, script, ai_follow::Shifted(script, c.oldPlace, c.newPlace), c.inLimit, flags, form, c.curHome};
    else ++c.lost;
}

// A thread and its children (+0x48 the first child, a raw pointer; +0x44 the next sibling, a handle). An ended thread
// (bit 1 of +0x38) does not run, its children do.
void NoteAiTree(AiNoteCtx& c, std::uintptr_t thread, unsigned depth) {
    if (!thread || depth > 8 || !ReadableRange(thread, 0x68)) return;
    const std::uint32_t flags = Read<std::uint32_t>(thread + kAiFlags);
    const bool form = IsFormThreadAddress(thread);
    // A copy's form thread is noted outside the visit budget. An ended thread is noted too (ai_stop::ShouldNoteSelf): only
    // the run step (exe+0x3E1C80) skips it; the key / signal entries (exe+0x3E1840 / 0x3E1790) still build a context from its
    // script pointer.
    const ai_follow::Note verdict = ai_follow::NoteVerdict(flags, form, c.visited, kAiVisitBudget, true, true);
    if (verdict == ai_follow::Note::BudgetSpent) {
        ++c.budgetSpent;
        return;
    }
    ++c.visited;
    ++c.walkedTotal;
    if (verdict == ai_follow::Note::Yes) NoteAiThread(c, thread, flags, form);
    // the game runs an ended thread's children too (exe+0x3E1C80), so they are walked; a list cut by the budget is counted
    for (std::uintptr_t child = Read<std::uintptr_t>(thread + kAiFirstChild), steps = 0; child && steps < kAiVisitBudget;
         ++steps, child = ByHandle(Read<std::uint32_t>(child + kAiNextSibling))) {
        if (!ReadableRange(child, 0x68)) break;
        if (c.visited >= kAiVisitBudget) {
            ++c.budgetSpent;
            break;
        }
        NoteAiTree(c, child, depth + 1);
    }
}

// One home's tree, with the per-home counters (threads visited, notes lost) and the tag its notes carry.
void WalkHomeTree(AiNoteCtx& c, ai_follow::Home h, std::uintptr_t thread) {
    const unsigned w0 = c.walkedTotal, l0 = c.lost;
    c.curHome = static_cast<unsigned>(h);
    NoteAiTree(c, thread, 0);
    c.curHome = 0;
    c.walked[static_cast<unsigned>(h)] += c.walkedTotal - w0;
    c.lostHome[static_cast<unsigned>(h)] += c.lost - l0;
}

// the homes no other walk reaches (ai_follow.hpp)
void NoteAiHomes(AiNoteCtx& c) {
    using ai_follow::Home;
    const bool wantAct = ai_follow::WalksHome(c.audit, c.homeMask, Home::ActionObject);
    const bool wantHook = ai_follow::WalksHome(c.audit, c.homeMask, Home::ActorD48);
    if (wantAct || wantHook || c.audit) {
        c.visited = 0;  // own budget
        const std::uintptr_t head = Read<std::uintptr_t>(GameBase() + kListHead);
        const std::uintptr_t headVtable = head && ReadableRange(head, 8) ? Read<std::uintptr_t>(head) : 0;  // our Sora: the player class
        // the game's dead queue too: a queued actor still owns its script threads for one frame
        ForEachActorRoot("ai-homes", 512, [&](std::uintptr_t actor, bool) {
            if (!ReadableRange(actor + ai_follow::kActActorOffset - 0x10, 0x18)) return true;  // +0x4A0 / +0x4A8 / +0x4B0
            if (c.audit)
                for (const std::uintptr_t off : {static_cast<std::uintptr_t>(0x4A0), static_cast<std::uintptr_t>(0x4A8)})
                    if (ai_follow::InRange(Read<std::uintptr_t>(actor + off), c.oldPlace, c.size)) ++c.ctrlFilePtrs;
            if (wantAct) {
                const std::uintptr_t th = Read<std::uintptr_t>(actor + ai_follow::kActActorOffset);
                if (th && ReadableRange(th, 0x68)) {
                    const std::uintptr_t formThread = Read<std::uintptr_t>(actor + kAiFormThread);
                    const std::uintptr_t formScript = formThread && ReadableRange(formThread, 8) ? Read<std::uintptr_t>(formThread) : 0;
                    if (ai_follow::ActThreadAccepted(Read<std::uintptr_t>(th + kAiOwner), actor, Read<std::uintptr_t>(th), formScript))
                        WalkHomeTree(c, Home::ActionObject, th);
                    else
                        ++c.actRejected;
                }
            }
            if (wantHook) {
                if (!ai_follow::PlayerClassActor(Read<std::uintptr_t>(actor), headVtable) ||
                    !ReadableRange(actor + ai_follow::kHookActorOffset, 8)) {
                    ++c.hookSkippedClass;  // another class: its +0xD48 is not read
                    return true;
                }
                const std::uintptr_t th = Read<std::uintptr_t>(actor + ai_follow::kHookActorOffset);
                if (!th) return true;
                bool looksLikeThread = false;
                if (ReadableRange(th, 0x68)) {
                    const std::uintptr_t shared = Read<std::uintptr_t>(th + 0x58);
                    const std::uintptr_t owner = Read<std::uintptr_t>(th + kAiOwner);
                    looksLikeThread = ai_follow::HookThreadAccepted(Read<std::uint32_t>(th + kAiFlags),
                                                                    shared && ReadableRange(shared, 8) ? shared : 0,
                                                                    owner == 0 || InActorList(owner));
                }
                if (looksLikeThread) WalkHomeTree(c, Home::ActorD48, th);
                else ++c.hookRejected;
            }
            return true;
        });
    }
    if (ai_follow::WalksHome(c.audit, c.homeMask, Home::FieldObject)) {
        c.visited = 0;
        std::uintptr_t obj = Read<std::uintptr_t>(GameBase() + 0xAE9688);  // head: a raw pointer, next = a handle at +0x224
        for (unsigned steps = 0; obj && steps < 256 && ReadableRange(obj, ai_follow::kFieldThreadOffset + 8); ++steps) {
            WalkHomeTree(c, Home::FieldObject, Read<std::uintptr_t>(obj + ai_follow::kFieldThreadOffset));
            obj = ByHandle(Read<std::uint32_t>(obj + ai_follow::kFieldNextOffset));
        }
    }
    if (ai_follow::WalksHome(c.audit, c.homeMask, Home::GlobalTable)) {
        c.visited = 0;
        for (std::uint64_t i = 0; i < ai_follow::kTableSlots; ++i) {
            const std::uintptr_t slot = GameBase() + 0x2AE5D88 + i * ai_follow::kTableStride;
            if (ReadableRange(slot, 8)) WalkHomeTree(c, Home::GlobalTable, Read<std::uintptr_t>(slot));
        }
    }
    if (ai_follow::WalksHome(c.audit, c.homeMask, Home::DeferredQueue)) {
        c.visited = 0;
        std::uintptr_t th = Read<std::uintptr_t>(GameBase() + 0x2A25090);  // queued threads: link = a handle at +0x44
        for (unsigned steps = 0; th && steps < 256 && ReadableRange(th, 0x68); ++steps) {
            WalkHomeTree(c, Home::DeferredQueue, th);
            th = ByHandle(Read<std::uint32_t>(th + kAiNextSibling));
        }
    }
}

// Every root thread of the game's list and every actor's form script (+0x5B0), with their children.
void NoteAiThreads(AiNoteCtx& c) {
    __try {
        // The copies' form threads first, outside the shared visit budget: the actor loop comes last and could run out in a boss
        // room. Their ended flag is judged like any thread's.
        std::uintptr_t forms[kPartyPlayerCount]{};  // live form threads only (FormThreadLive)
        FormThreadAddresses(forms);
        for (const std::uintptr_t th : forms)
            if (th) WalkHomeTree(c, ai_follow::Home::FormThread, th);
        c.visited = 0;  // the walks below keep their own budget
        std::uintptr_t node = Read<std::uintptr_t>(GameBase() + kMagicList);
        for (unsigned steps = 0; node && steps < 256 && ReadableRange(node, 0x10); ++steps) {
            WalkHomeTree(c, ai_follow::Home::RootList, ByHandle(Read<std::uint32_t>(node)));
            node = ByHandle(Read<std::uint32_t>(node + 0xC));
        }
        // our own Limit's script thread (Limit object +0x48, owner 0) is in neither home above, and another player's Drive look
        // can move limit/us/trinity_zz.bar under the running Limit (else a crash at exe+0x41C75D)
        const std::uintptr_t limit = Read<std::uintptr_t>(GameBase() + kLimitObjectPtr);
        if (limit && ReadableRange(limit, 0x58)) {
            c.inLimit = true;
            WalkHomeTree(c, ai_follow::Home::LimitObject, ByHandle(Read<std::uint32_t>(limit + kLimitThreadHandle)));
            c.inLimit = false;
        }
        c.visited = 0;  // the +0x5B0 loop has its own budget
        ForEachActorRoot("ai-forms", 512, [&](std::uintptr_t actor, bool) {  // the dead queue too
            if (!ReadableRange(actor + kAiFormThread, 8)) return true;
            const std::uintptr_t th = Read<std::uintptr_t>(actor + kAiFormThread);
            bool walked = false;  // walked first above (its tree is not walked or counted twice)
            for (const std::uintptr_t f : forms) walked = walked || (th && f == th);
            if (!walked) WalkHomeTree(c, ai_follow::Home::FormThread, th);
            return true;
        });
        NoteAiHomes(c);  // the act thread, the hook thread, field objects, the global table, the deferred queue
    } __except (TraceLookException(GetExceptionInformation(), "noting AI threads (later notes of this move are lost)")) {
        c.faulted = true;  // the caller's "AI notes for" line logs budget and fault, once per move
    }
}

// what the notes of one home are called in the logs
const char* AiHomeText(unsigned home) {
    switch (static_cast<ai_follow::Home>(home)) {
        case ai_follow::Home::ActionObject: return ", the act thread (actor+0x4B0)";
        case ai_follow::Home::ActorD48: return ", the hook thread (actor+0xD48)";
        case ai_follow::Home::FieldObject: return ", a field object's thread";
        case ai_follow::Home::GlobalTable: return ", a global-table thread";
        case ai_follow::Home::DeferredQueue: return ", a thread queued for freeing";
        default: return "";
    }
}

// The audit after a move (the caller has a __try). It walks every home and counts a thread whose script lies in the old
// place and whose address is not among the move's notes, so overlapping moves and re-read files are judged too. The pools
// are static: this runs at every level of the nested place calls, and stack notes overflow.
AiMove g_auditScratch[256];
std::uint64_t g_auditNoted[512];
void RunAiAudit(std::uintptr_t entry, std::uintptr_t oldPlace, std::uintptr_t newPlace, std::uint64_t fileSize,
                const AiNoteCtx& move, unsigned& logged, unsigned& cleanSeen) {
    AiNoteCtx audit{g_auditScratch, 256, 0, 0, 0, oldPlace, newPlace, fileSize};
    // The audit sees EVERY thread left in the old place, in every home.
    audit.audit = true;
    audit.homeMask = ai_follow::kHomesAll;
    NoteAiThreads(audit);
    unsigned n = 0;
    for (unsigned i = 0; i < move.count && n < 512; ++i) g_auditNoted[n++] = move.moves[i].thread;
    unsigned stale = 0, staleEnded = 0, staleHome[8]{};  // our Limit's thread is stopped, never shifted: not a miss
    for (unsigned i = 0; i < audit.count; ++i) {
        const AiMove& m = audit.moves[i];
        if (m.limit || !ai_follow::AuditUnnoted(m.thread, g_auditNoted, n, m.oldScript, oldPlace, fileSize)) continue;
        ++stale;
        ++staleHome[m.home < 8 ? m.home : 0];
        if (ai_stop::EndedFlag(m.flags)) ++staleEnded;
    }
    const ai_follow::AuditVerdict verdict = ai_follow::AuditVerdictOf(stale, audit.lost);
    if (verdict == ai_follow::AuditVerdict::Clean && !ai_follow::AuditCleanLinePrints(cleanSeen++)) return;
    if (verdict != ai_follow::AuditVerdict::Clean && !fx_range::ShouldLog(logged++)) return;
    using H = ai_follow::Home;
    const auto w = [&](H h) { return audit.walked[static_cast<unsigned>(h)]; };
    const auto u = [&](H h) { return staleHome[static_cast<unsigned>(h)]; };
    LogLine("form look: AI audit after %.40s moved: %u unnoted-in-range (expected 0)%s, %u of them ended; unnoted by home: act %u, "
        "hook %u, field %u, table %u, queue %u, other %u; the audit lost %u notes; the move noted %u (lost %u); threads walked "
        "(root %u, form %u, limit %u, action %u, hook %u, field %u, table %u, queue %u); act rejected %u, hook rejected %u, hook "
        "not read on %u other-class actors; act-table / act-entry pointers in the old place: %u (OPEN: ctrl+0x110 / +0x118 are "
        "not repointed) (#%u)", reinterpret_cast<const char*>(entry + 4), stale,
        verdict == ai_follow::AuditVerdict::Blind ? " BLIND: notes were lost" : "", staleEnded, u(H::ActionObject), u(H::ActorD48),
        u(H::FieldObject), u(H::GlobalTable), u(H::DeferredQueue), u(H::RootList) + u(H::FormThread) + u(H::LimitObject),
        audit.lost, move.count, move.lost, w(H::RootList), w(H::FormThread), w(H::LimitObject), w(H::ActionObject), w(H::ActorD48),
        w(H::FieldObject), w(H::GlobalTable), w(H::DeferredQueue), audit.actRejected, audit.hookRejected, audit.hookSkippedClass,
        audit.ctrlFilePtrs, logged);
}

// Log only: after a layout, counts live effect instances with a stale particle system (handle array not matching its count
// word; the next step faults at exe+0x4B0FFF), still reading a range a move left and no move filled (an upper bound),
// kind-4 ones (never stopped by the walk) reading there, and ones with ps+0x98 != inst+0x20. A move only arms it; the walk
// runs from RunEffectAudit once no file moved for kAuditQuietMs and no placement runs.
constexpr ULONGLONG kAuditQuietMs = 150;
bool g_auditPending = false;
ULONGLONG g_auditStamp = 0;
unsigned g_auditFirstMove = 0;  // g_moveCount before the first move since the walk last ran
char g_auditFirstName[48]{}, g_auditLastName[48]{};

void ArmEffectAudit(std::uintptr_t entry) {
    if (!g_auditPending) {
        g_auditPending = true;
        g_auditFirstMove = g_moveCount - 1;  // this move is already recorded
        strncpy_s(g_auditFirstName, reinterpret_cast<const char*>(entry + 4), _TRUNCATE);
    }
    strncpy_s(g_auditLastName, reinterpret_cast<const char*>(entry + 4), _TRUNCATE);
    g_auditStamp = GetTickCount64();
}

void RunEffectAudit() {
    static unsigned logged = 0;
    g_auditPending = false;
    unsigned moved = g_moveCount - g_auditFirstMove;
    const bool truncated = moved > 256;
    if (truncated) moved = 256;
    const auto inFilled = [&](std::uintptr_t data) {
        for (unsigned k = 0; k < moved; ++k) {
            const FileMove& m = g_moves[(g_moveCount - 1 - k) % 256];
            if (fx_range::RangeHolds(data, m.to, m.size)) return true;
        }
        return false;
    };
    const auto inLeft = [&](std::uintptr_t data) {
        if (!data || inFilled(data)) return false;
        for (unsigned k = 0; k < moved; ++k) {
            const FileMove& m = g_moves[(g_moveCount - 1 - k) % 256];
            if (fx_range::StillInOldRange(data, m.from, m.size, m.to)) return true;
        }
        return false;
    };
    int total = 0, stale = 0, inOld = 0, kind4 = 0, linkOff = 0;
    std::uintptr_t firstStale = 0;
    ForEachEffectInstance([&](std::uintptr_t inst) {
        ++total;
        if (Read<std::uint32_t>(inst + 8) == 4) {
            if (inLeft(Read<std::uintptr_t>(inst + 0x20))) ++kind4;
            return;
        }
        const std::uintptr_t ps = Read<std::uintptr_t>(inst + 0x30);
        if (!ps || !ReadableRange(ps, 0xB0)) return;
        if (Read<std::uintptr_t>(ps + 0x98) != Read<std::uintptr_t>(inst + 0x20)) ++linkOff;
        if (inLeft(Read<std::uintptr_t>(inst + 0x20))) ++inOld;
        const int count = Read<int>(ps + 0x64);
        if (count <= 0) return;
        const std::uintptr_t array = Read<std::uintptr_t>(ps + 0x80);
        const bool readable = array > 4 && ReadableRange(array - 4, 8);
        if (fx_range::PsStale(count, array, readable, readable ? Read<int>(array - 4) : 0)) {
            ++stale;
            if (!firstStale) firstStale = ps;
        }
    });
    if ((stale || inOld || kind4 || linkOff) && fx_range::ShouldLog(logged++))
        LogLine("form look: effect audit after the layout moved %u files%s (first %.40s, last %.40s): %d instances, %d stale "
            "systems (first %p), %d still read a range a move left (upper bound), %d kind-4 there, %d with ps+0x98 != "
            "inst+0x20",
            moved, truncated ? " (the last 256 checked)" : "", g_auditFirstName, g_auditLastName, total, stale,
            reinterpret_cast<void*>(firstStale), inOld, kind4, linkOff);
}

// The name of the file that moved away from the place that holds `data` (the last 256 moves), for the crash log:
// "-" when none did. The entry's name is read under a guard (the entry may be freed by then).
const char* MovedFileNameFor(std::uintptr_t data, std::uintptr_t* newPlaceOut) {
    static char name[48];
    const unsigned n = g_moveCount < 256 ? g_moveCount : 256;
    for (unsigned k = 0; k < n; ++k) {
        const FileMove& m = g_moves[(g_moveCount - 1 - k) % 256];
        if (!fx_range::RangeHolds(data, m.from, m.size)) continue;
        if (newPlaceOut) *newPlaceOut = m.to + (data - m.from);
        name[0] = 0;
        __try {
            strncpy_s(name, reinterpret_cast<const char*>(m.entry + 4), _TRUNCATE);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            strcpy_s(name, "(entry gone)");
        }
        return name;
    }
    return "-";
}

// The list entries other than `entry` whose start word equals `place`: physical = +0x60 (the data lies there), else the
// planned +0x58. -1 = a fault in the list walk. *first = the first such entry.
int CountOtherEntriesAt(std::uintptr_t entry, std::uintptr_t place, bool physical, std::uintptr_t* first = nullptr) {
    int n = 0;
    if (first) *first = 0;
    __try {
        for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r; r = FollowResLink(r))
            if (kh2coop::slot_follow::EntryIsOtherAt(r == entry, Read<std::uintptr_t>(r + kh2coop::slot_follow::OtherStartField(physical)), place)) {
                if (first && !*first) *first = r;
                ++n;
            }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
    return n;
}

void __fastcall OnPlaceFileCall(std::uintptr_t entry) {
    // Before a worn file moves, the effects reading it are stopped while its data is still where they look: the layout
    // has already written the new place to +0x58, and +0x60 keeps the old place until this call (exe+0x39E690)
    // copies the data across.
    const std::uintptr_t oldPlace = entry ? Read<std::uintptr_t>(entry + 0x60) : 0;
    const auto aboutToMove = [&]() {
        return oldPlace != 0 && Read<std::uintptr_t>(entry + 0x58) != oldPlace && !(Read<std::uint32_t>(entry + 0x44) & 3);
    };
    // files we keep that live actors use: their effects must be stopped before the data moves
    bool keptByUs = false;
    if (aboutToMove()) {
        bool tracked = IsWornEntry(entry);
        for (unsigned i = 0; i < SnapLook().weaponPointerCount && !tracked; ++i)
            tracked = SnapLook().weaponPointers[i].resource == entry;
        if (tracked) HoldRemoteLooks();
        // A stand-in of another player's summon made from this file (summon_sync.cpp) is held through the move and made again,
        // or it reads its model at the old place.
        const bool standIn = SummonSyncFileMoving(reinterpret_cast<const char*>(entry + 4));
        if (standIn) HoldRemoteLooks();
        keptByUs = tracked || standIn || IsDyingBladeFile(entry);
    }
    // Companions keep an interior pointer into their BART file at +0xAB8, and a stale one reads other bytes as command ids.
    // Noted before the move so overlapping ranges cannot relocate one twice; only an unchanged, valid pointer is repaired.
    const unsigned bartBase = g_bartUsed;
    const unsigned fxBase = g_fxUsed;
    BartMove* const bartMoves = g_bartPool + bartBase;
    const unsigned bartRoom = (std::min)(512u, kBartPool - bartBase);
    unsigned bartCount = 0;
    unsigned notesLost = 0;
    const std::uintptr_t newPlace = entry ? Read<std::uintptr_t>(entry + 0x58) : 0;
    const std::uint64_t fileSize = entry ? Read<std::uint64_t>(entry + 0x50) : 0;
    const bool relocating = oldPlace && newPlace && oldPlace != newPlace && !(Read<unsigned>(entry + 0x44) & 3);
    // The same for an actor's effect instance (+0x80 the PAX, +0x88 / +0x90 its tables, pointers into the actor's .a.us).
    // Nothing else follows them unless the layout's snapshot caught them, and a stale one can restart a trail effect from
    // other data (write through null, exe+0x2C6BE7). Moved after the game's call only if still unchanged.
    FxMove* const fxMoves = g_fxPool + fxBase;
    const unsigned fxRoom = (std::min)(256u, kFxPool - fxBase);
    unsigned fxCount = 0;
    bool walkTruncated = false;  // the actor walk hit its visit budget (a dying Keyblade may lie beyond it)
    if (relocating) {
        FileMove& rec = g_moves[g_moveCount++ % 256];
        rec = {entry, oldPlace, fileSize, newPlace, GetTickCount64(), {}};
        strncpy_s(rec.name, reinterpret_cast<const char*>(entry + 4), _TRUNCATE);
        // old and new place of every moved Drive-group file, so a stale release can be matched to its move
        const int group = Read<int>(entry + 0x48);
        if (group < kLetGoGroup || keptByUs) ++g_usedMoves;
        static unsigned moveLogged = 0;
        if (group >= 5000 && group < 5100 && (moveLogged++ < 600 || moveLogged % 10 == 0))
            LogLine("file move: %.40s (group %d, size %llX) %p -> %p, dead queue %d actor(s) (#%u)", rec.name, group,
                static_cast<unsigned long long>(fileSize), reinterpret_cast<void*>(oldPlace), reinterpret_cast<void*>(newPlace),
                DeadQueueLength(), moveLogged);
        // The per-actor decision is one pure plan (slot_follow_rules.hpp PlanActorMoves, tests in tools/test_slot_follow.cpp):
        // effect pointers +0x80..+0x90, file slots +0x920..+0x930, motion controller file words +0x158 / +0x160 and interior
        // words +0x170 / +0x178. Only compares per actor; the file list is checked once, after the move.
        const kh2coop::slot_follow::MovePolicy policy{oldPlace, fileSize, newPlace, true, true, true, true};
        // Log only: a Drive-group file that our Sora's body holds moves. The pin should have waited, so no such line is expected
        // (the model +0xA88 is never followed). Group 5000 moves routinely at our own Drive start and is not watched.
        const std::uintptr_t ourSora = group >= 5050 && group < 5100 ? Read<std::uintptr_t>(GameBase() + 0x2A171C8) : 0;
        // The walk also takes actors on the game's dead queue (destroyed next frame, files still held): their words must follow.
        unsigned deadNoted = 0;
        // our own summon actors also follow their model pointer +0xA88 and are held while a file of theirs moves
        std::uintptr_t ownSummons[2];
        OwnSummonActors(ownSummons);
        std::uintptr_t ownSummonUses = 0;
        const kh2coop::actor_roots::Stats rootWalk = ForEachActorRoot("per-move", 512, [&](std::uintptr_t actor, bool onDead) {
            kh2coop::slot_follow::FieldNote notes[16];
            int lostHere = 0;
            const bool isOwnSummon = actor != 0 && (actor == ownSummons[0] || actor == ownSummons[1]);
            kh2coop::slot_follow::MovePolicy actorPolicy = policy;
            actorPolicy.model = kh2coop::own_summon::FollowsModel(true, isOwnSummon);
            const int noted = kh2coop::slot_follow::PlanActorMoves(
                [&](unsigned off) { return static_cast<std::uint64_t>(Read<std::uintptr_t>(actor + off)); }, actorPolicy, notes, 16, lostHere);
            notesLost += static_cast<unsigned>(lostHere);
            if (kh2coop::own_summon::HoldForMove(true, isOwnSummon, noted) && !ownSummonUses) ownSummonUses = actor;
            if (onDead && noted > 0) {
                deadNoted += static_cast<unsigned>(noted);
                static unsigned deadFollowLogged = 0;
                if (kh2coop::file_release::ShouldLogGuard(++deadFollowLogged))
                    LogLine("slot follow: actor exe+0x%llX is on the game's dead queue (ended, destroyed next frame): %d word(s) followed "
                            "%.40s %p -> %p, first field +0x%X (#%u)", static_cast<unsigned long long>(actor - GameBase()),
                            noted, rec.name, reinterpret_cast<void*>(oldPlace), reinterpret_cast<void*>(newPlace), notes[0].field,
                            deadFollowLogged);
            }
            if (ourSora && actor == ourSora) {
                static unsigned ownMoved = 0;
                static const unsigned fields[] = {0xA88, 0x7B0, 0x920, 0x928, 0x930, 0x158, 0x160};
                for (const unsigned off : fields) {
                    const std::uintptr_t word = Read<std::uintptr_t>(actor + off);
                    if (word < oldPlace || word - oldPlace >= fileSize) continue;
                    bool followed = false;
                    for (int k = 0; k < noted; ++k) followed = followed || notes[k].field == off;
                    if (kh2coop::file_release::ShouldLogGuard(++ownMoved))
                        LogLine("OWN BODY FILE MOVED: %.40s (group %d) %p -> %p held by our Sora exe+%llX field +0x%X (%s) (#%u)",
                            rec.name, group, reinterpret_cast<void*>(oldPlace), reinterpret_cast<void*>(newPlace),
                            static_cast<unsigned long long>(actor - GameBase()), off, followed ? "followed" : "NOT followed", ownMoved);
                }
            }
            for (int k = 0; k < noted; ++k) {
                if (fxCount < fxRoom)
                    fxMoves[fxCount++] = {actor, notes[k].field, static_cast<std::uintptr_t>(notes[k].oldValue),
                                          static_cast<std::uintptr_t>(notes[k].newValue), notes[k].kind};
                else ++notesLost;
            }
            const std::uintptr_t bart = Read<std::uintptr_t>(actor + 0xAB8);
            if (bart < oldPlace || bart - oldPlace >= fileSize) return true;
            const std::uint64_t remaining = fileSize - (bart - oldPlace);
            const unsigned rows = Read<unsigned>(bart);
            if (remaining < 0x40 || rows > (remaining - 0x40) / 0x14 || rows > 4096) return true;
            if (bartCount < bartRoom) bartMoves[bartCount++] = {actor, bart, newPlace + (bart - oldPlace), rows, Read<unsigned>(bart + 4)};
            else ++notesLost;
            return true;
        });
        walkTruncated = rootWalk.activeTruncated;
        g_deadNotedTotal += deadNoted;
        if (ownSummonUses) {  // held before the game's copy below; its render is rebuilt when the loader is quiet
            const std::uint32_t handle = HoldOwnSummonActor(ownSummonUses);
            static unsigned heldLogged = 0;
            if (handle) {
                g_ownSummon.Begin(ownSummonUses, handle);
                g_ownSummon.Add(oldPlace, fileSize, newPlace);
                ++g_ownSummonHeld;
            }
            if (kh2coop::file_release::ShouldLogGuard(++heldLogged))
                LogLine("own summon: our summon actor exe+0x%llX holds %.40s, which moves %p -> %p: its model +0xA88 is followed and the actor is %s "
                    "(#%u; held %u so far)", static_cast<unsigned long long>(ownSummonUses - GameBase()),
                    reinterpret_cast<const char*>(entry + 4), reinterpret_cast<void*>(oldPlace), reinterpret_cast<void*>(newPlace),
                    handle ? "held until its files are in" : "NOT held (dead or its handle does not resolve)", heldLogged, g_ownSummonHeld);
        }
    }
    AiNoteCtx aiNotes{g_aiPool + g_aiUsed, (std::min)(512u, kAiPool - g_aiUsed), 0, 0, 0, oldPlace, newPlace, fileSize};
    const unsigned aiBase = g_aiUsed;
    if (relocating) {
        NoteAiThreads(aiNotes);
        notesLost += aiNotes.lost;
    }
    if (notesLost) {
        static unsigned lostLogged = 0;
        if (lostLogged++ < 16)
            LogLine("form look: %u pointer notes for %.40s did not fit (level %u, notes in use %u + %u): those pointers "
                "are not moved with it", notesLost, reinterpret_cast<const char*>(entry + 4), g_placeDepth + 1,
                bartBase, fxBase);
    }
    if (aboutToMove()) {
        static unsigned untrackedStops = 0, untrackedHidden = 0;
        if (!IsWornEntry(entry) && !keptByUs) {
            // a Limit file is always logged; every line also counts the moves the log budget hid
            if (fx_range::ShouldLog(untrackedStops++) || ai_follow::AlwaysLogMove(reinterpret_cast<const char*>(entry + 4)))
                LogLine("form look: %.40s is not tracked but moves: its readers are stopped first (#%u; %u earlier "
                    "moves not logged)", reinterpret_cast<const char*>(entry + 4), untrackedStops, untrackedHidden);
            else
                ++untrackedHidden;
        }
        StopReadersBeforeMove(entry, oldPlace);
    }
    // The slice stays ours during the game's call (nested calls take notes after it). Nothing after this places a file, so the
    // notes stay intact for the repairs below.
    g_bartUsed = bartBase + bartCount;
    g_fxUsed = fxBase + fxCount;
    g_aiUsed = aiBase + aiNotes.count;
    if (++g_placeDepth > g_placeDepthMost) {
        g_placeDepthMost = g_placeDepth;
        if (g_placeDepthMost >= 16)
            LogLine("form look: the game placed files %u levels deep (one file placed inside another's placing); "
                "move notes in use %u + %u", g_placeDepthMost, g_bartUsed, g_fxUsed);
    }
    // Counted now, before the game's call: the layout has already planned every +0x58 and places files nested, so afterwards
    // +0x58 counts files still in flight. Only another entry that physically starts at the old place (+0x60) is a duplicate.
    int slotOthers = -1;  // the other entries that start at this file's old place, counted once, only if a start word needs it
    bool slotOthersBefore = false;
    if (relocating) {
        bool anyStart = false;
        for (unsigned i = 0; i < fxCount && !anyStart; ++i) anyStart = fxMoves[i].kind == kh2coop::slot_follow::NoteKind::FileStart;
        if (anyStart) {
            slotOthersBefore = true;
            slotOthers = CountOtherEntriesAt(entry, oldPlace, true);
            if (slotOthers < 0) {
                slotOthers = 1;  // cannot tell: leave the words
                static unsigned preFaults = 0;
                if (preFaults++ < 64) LogLine("slot follow: a fault while listing the files before %.40s moved: its start words are left (#%u)",
                    reinterpret_cast<const char*>(entry + 4), preFaults);
            } else {
                // proof line (first 200 moves with a start word): how many +0x58 would have counted, and which
                static unsigned diagWalks = 0, diagLogged = 0;
                if (diagWalks++ < 200) {
                    std::uintptr_t firstPlanned = 0;
                    const int planned = CountOtherEntriesAt(entry, oldPlace, false, &firstPlanned);
                    if (planned > slotOthers && (diagLogged++ < 40 || diagLogged % 20 == 0))
                        LogLine("slot follow: %.40s moves %p -> %p: %d other file(s) are PLANNED at its old place (+0x58) but %d start there "
                            "(+0x60): the old rule would have left its start words; first planned: %.40s (+0x58 %p, +0x60 %p, state %u) "
                            "(#%u)", reinterpret_cast<const char*>(entry + 4), reinterpret_cast<void*>(oldPlace),
                            reinterpret_cast<void*>(newPlace), planned, slotOthers,
                            firstPlanned ? reinterpret_cast<const char*>(firstPlanned + 4) : "-",
                            reinterpret_cast<void*>(firstPlanned ? Read<std::uintptr_t>(firstPlanned + 0x58) : 0),
                            reinterpret_cast<void*>(firstPlanned ? Read<std::uintptr_t>(firstPlanned + 0x60) : 0),
                            firstPlanned ? static_cast<unsigned>(Read<std::uint8_t>(firstPlanned + 1)) : 0u, diagLogged);
                }
            }
        }
    }
    __try {
        g_origPlaceFile(entry);
    } __finally {
        --g_placeDepth;
        g_bartUsed = bartBase;
        g_fxUsed = fxBase;
        g_aiUsed = aiBase;
    }
    // The game's effect-table cache (exe+0xB60298, keyed by the data block's address; exe+0x2C28E0 reloads only when the key
    // differs) must not hit on other data now at that address: zero it after every move. Then the log-only audit.
    if (relocating) {
        static unsigned resets = 0;
        *reinterpret_cast<std::uintptr_t*>(GameBase() + 0xB60298) = 0;
        if (fx_range::ShouldLog(resets++))
            LogLine("form look: effect table cache cleared after %.40s moved (#%u)",
                reinterpret_cast<const char*>(entry + 4), resets);
        ArmEffectAudit(entry);
    }
    // AI threads whose script lay in the old place follow it (or stop when the file was read again)
    {
        static unsigned aiNotesLogged = 0, aiNotesHoleLogged = 0, aiAuditLogged = 0;
        // What the notes found, one rate-limited line per move. Moves with a hole (visit budget spent, or a fault cut the walk)
        // have their own log budget, so ordinary "ended" lines cannot hide them.
        const bool aiHole = aiNotes.budgetSpent || aiNotes.faulted;
        if (relocating && (aiNotes.ended || aiHole) &&
            (aiHole ? fx_range::ShouldLog(aiNotesHoleLogged++) : fx_range::ShouldLog(aiNotesLogged++))) {
            // Each hole clause only when that hole fired (ai_follow::AiNotesHoles): "the visit budget was reached" is meaningful
            // only then, and this line fires on almost every _MAGF move (Wisdom threads are ended at birth).
            char holes[128];
            LogLine("form look: AI notes for %.40s: %u threads, %u of them ended (noted)%s (#%u / holes #%u)",
                reinterpret_cast<const char*>(entry + 4), aiNotes.count, aiNotes.ended, ai_follow::AiNotesHoles(holes, sizeof holes, aiNotes.budgetSpent, aiNotes.faulted),
                aiNotesLogged, aiNotesHoleLogged);
        }

        // One rate-limited line per move when the extra homes noted, rejected or lost something (shows that the act / hook
        // threads were reached).
        {
            static unsigned aiHomesLogged = 0;
            unsigned notedHome[8]{};
            for (unsigned i = 0; i < aiNotes.count; ++i) ++notedHome[aiNotes.moves[i].home < 8 ? aiNotes.moves[i].home : 0];
            using H = ai_follow::Home;
            const auto nh = [&](H h) { return notedHome[static_cast<unsigned>(h)]; };
            const auto lh = [&](H h) { return aiNotes.lostHome[static_cast<unsigned>(h)]; };
            const unsigned extraNoted = nh(H::ActionObject) + nh(H::ActorD48) + nh(H::FieldObject) + nh(H::GlobalTable) + nh(H::DeferredQueue);
            const unsigned extraLost = lh(H::ActionObject) + lh(H::ActorD48) + lh(H::FieldObject) + lh(H::GlobalTable) + lh(H::DeferredQueue);
            if (relocating && (extraNoted || extraLost || aiNotes.actRejected || aiNotes.hookRejected) &&
                fx_range::ShouldLog(aiHomesLogged++))
                LogLine("form look: AI homes for %.40s (home mask %u): noted act %u, hook %u, field %u, table %u, queue %u; "
                    "lost (pool full) act %u, hook %u, field %u, table %u, queue %u, all homes %u; rejected: act %u, hook %u; hook "
                    "not read on %u other-class actors (#%u)",
                    reinterpret_cast<const char*>(entry + 4), aiNotes.homeMask, nh(H::ActionObject), nh(H::ActorD48),
                    nh(H::FieldObject), nh(H::GlobalTable), nh(H::DeferredQueue), lh(H::ActionObject), lh(H::ActorD48),
                    lh(H::FieldObject), lh(H::GlobalTable), lh(H::DeferredQueue), aiNotes.lost, aiNotes.actRejected,
                    aiNotes.hookRejected, aiNotes.hookSkippedClass, aiHomesLogged);
        }

        static unsigned aiMovesLogged = 0, aiStopsLogged = 0, aiLimitLogged = 0;
        const bool aiReread = entry && Read<std::uint8_t>(entry + 1) == 1;
        for (unsigned i = 0; i < aiNotes.count; ++i) {
            const AiMove& m = aiNotes.moves[i];
            if (!ReadableRange(m.thread, 0x68)) continue;
            const std::uintptr_t now = Read<std::uintptr_t>(m.thread);
            if (m.limit) {  // our Limit's thread is stopped, never shifted (its neighbours are not repointed)
                if (ai_follow::LimitThreadAfterMove(m.oldScript, now) == ai_follow::Verdict::Stop) {
                    StopAiThread(m.thread);
                    if (fx_range::ShouldLog(aiLimitLogged++))
                        LogLine("form look: our Limit's script thread %p (script %p) lay in %.40s, which %s: the thread is ended, the "
                            "Limit ends with it (#%u)", reinterpret_cast<void*>(m.thread),
                            reinterpret_cast<void*>(m.oldScript), reinterpret_cast<const char*>(entry + 4),
                            aiReread ? "was read again" : "moved", aiLimitLogged);
                }
                continue;
            }
            // one verdict for every noted thread; ended ones shift like live ones (AfterMoveFor covers a re-read file)
            const ai_follow::Verdict v =
                ai_follow::AfterMoveForHome(static_cast<ai_follow::Home>(m.home), m.flags, m.form, m.oldScript, now, aiReread,
                                             true);
            if (v == ai_follow::Verdict::Shift) {
                *reinterpret_cast<std::uintptr_t*>(m.thread) = m.newScript;
                // every shift of a copy's form thread is logged; others under the rate limit
                const bool budgetOk = fx_range::ShouldLog(aiMovesLogged++);
                if (budgetOk || m.form)
                    LogLine("form look: AI thread %p script %p -> %p with %.40s%s%s%s flags %#x (#%u)",
                        reinterpret_cast<void*>(m.thread), reinterpret_cast<void*>(m.oldScript),
                        reinterpret_cast<void*>(m.newScript), reinterpret_cast<const char*>(entry + 4),
                        ai_stop::EndedFlag(m.flags) ? " (ended)" : "", m.form ? ", the copy's form thread" : "", AiHomeText(m.home),
                        m.flags, aiMovesLogged);
            } else if (v == ai_follow::Verdict::Stop) {
                StopAiThread(m.thread);
                if (aiStopsLogged++ < 16)
                    LogLine("form look: AI thread %p%s%s%s stopped: its file was read again (flags %#x)",
                        reinterpret_cast<void*>(m.thread), ai_stop::EndedFlag(m.flags) ? " (ended)" : "",
                        m.form ? ", the copy's form thread" : "", AiHomeText(m.home), m.flags);
            }
        }
        // Audit: walk every home again and count threads still in the old range that this move did not note; expected 0.
        if (relocating) {
            static unsigned aiAuditCleanSeen = 0;
            RunAiAudit(entry, oldPlace, newPlace, fileSize, aiNotes, aiAuditLogged, aiAuditCleanSeen);
        }
    }
    // one line per move of a worn _MAGF model: was the copy's form thread noted, and with what flags
    if (relocating) LogFormThreadsAtMove(entry, oldPlace, fileSize, aiNotes);
    static unsigned fxMovesLogged = 0;
    for (unsigned i = 0; i < fxCount; ++i) {
        const FxMove& fm = fxMoves[i];
        std::uintptr_t& field = *reinterpret_cast<std::uintptr_t*>(fm.actor + fm.field);
        if (field != fm.oldPointer) continue;
        if (fm.kind == kh2coop::slot_follow::NoteKind::FileStart) {  // a file slot or the controller's file word, not a pointer inside a file
            if (slotOthers < 0) {  // not counted before the call: by the planned start
                slotOthers = CountOtherEntriesAt(entry, oldPlace, false);
                if (slotOthers < 0) {
                    slotOthers = 1;  // cannot tell: leave the slots, as before
                    if (g_slotCensusFaults++ < 8) LogLine("slot follow: a fault while listing the files (#%u)", g_slotCensusFaults);
                }
            }
            static unsigned slotMovesLogged = 0, slotLeftLogged = 0;
            const bool controller = fm.field < 0x200;  // +0x158 / +0x160: the motion controller's file words
            static unsigned ctlMovesLogged = 0;
            const std::uintptr_t to = kh2coop::slot_follow::ResolveNote(
                {fm.field, fm.kind, fm.oldPointer, fm.newPointer}, field, {oldPlace, fileSize, newPlace, true, true, true}, slotOthers);
            if (to) {
                field = to;
                NoteCarried(fm.actor, fm.field, to);
                g_slotHook = controller ? "controller follow" : "move follow";
                if (controller) {
                    if (ctlMovesLogged++ < 40 || ctlMovesLogged % 20 == 0)
                        LogLine("slot follow: actor exe+0x%llX's controller file +%#x followed %.40s (%p -> %p) on its move (#%u)",
                            static_cast<unsigned long long>(fm.actor - GameBase()), fm.field, reinterpret_cast<const char*>(entry + 4),
                            reinterpret_cast<void*>(oldPlace), reinterpret_cast<void*>(to), ctlMovesLogged);
                } else if (slotMovesLogged++ < 40 || slotMovesLogged % 20 == 0) {
                    LogLine("slot follow: actor exe+0x%llX's file slot +%#x followed %.40s (%p -> %p) on its move (#%u)",
                        static_cast<unsigned long long>(fm.actor - GameBase()), fm.field, reinterpret_cast<const char*>(entry + 4),
                        reinterpret_cast<void*>(oldPlace), reinterpret_cast<void*>(to), slotMovesLogged);
                }
            } else if (slotLeftLogged++ < 20) {
                LogLine("slot follow: actor exe+0x%llX's %s +%#x holds %.40s's old place %p but %d other file(s) start there: left "
                    "(count taken %s the game's call by %s, #%u)", static_cast<unsigned long long>(fm.actor - GameBase()),
                    controller ? "controller file" : "file slot", fm.field, reinterpret_cast<const char*>(entry + 4),
                    reinterpret_cast<void*>(oldPlace), slotOthers, slotOthersBefore ? "before" : "after",
                    slotOthersBefore ? "+0x60" : "+0x58", slotLeftLogged);
            }
            continue;
        }
        field = fm.newPointer;
        if (fm.kind == kh2coop::slot_follow::NoteKind::Interior && fm.field == kModelOffset) {  // our summon's model pointer
            // A moved file has its model in place now; a file read again from disc has none until it is in, so +0xA88 is 0 meanwhile
            // (the actor's bounds step has a no-model branch; the repair after the loads puts the model back).
            const bool modelReady = IsModel(fm.newPointer);
            field = static_cast<std::uintptr_t>(kh2coop::own_summon::ModelAfterMove(fm.newPointer, modelReady));
            if (!modelReady && g_ownSummon.actor == fm.actor) g_ownSummon.zeroedModel = fm.newPointer;
            static unsigned modelFollowLogged = 0;
            if (kh2coop::file_release::ShouldLogGuard(++modelFollowLogged))
                LogLine("slot follow: own summon actor exe+0x%llX's model +0xA88 followed %.40s (%p -> %p) on its move%s (#%u)",
                    static_cast<unsigned long long>(fm.actor - GameBase()), reinterpret_cast<const char*>(entry + 4),
                    reinterpret_cast<void*>(fm.oldPointer), reinterpret_cast<void*>(fm.newPointer),
                    modelReady ? "" : ": the file is read again, the model is not in yet, +0xA88 stays 0 until it is", modelFollowLogged);
        } else if (fm.kind == kh2coop::slot_follow::NoteKind::Interior) {
            NoteCarried(fm.actor, fm.field, fm.newPointer);
            static unsigned ctlInLogged = 0;
            if (ctlInLogged++ < 40 || ctlInLogged % 20 == 0)
                LogLine("slot follow: actor exe+0x%llX's controller pointer +%#x followed %.40s (%p -> %p) on its move (#%u)",
                    static_cast<unsigned long long>(fm.actor - GameBase()), fm.field, reinterpret_cast<const char*>(entry + 4),
                    reinterpret_cast<void*>(fm.oldPointer), reinterpret_cast<void*>(fm.newPointer), ctlInLogged);
        } else if (fxMovesLogged++ < 32) {
            LogLine("form look: actor exe+0x%llX's effect pointer +%#x moved with %.40s (%p -> %p)",
                static_cast<unsigned long long>(fm.actor - GameBase()), fm.field, reinterpret_cast<const char*>(entry + 4),
                reinterpret_cast<void*>(fm.oldPointer), reinterpret_cast<void*>(fm.newPointer));
        }
    }
    // an effect still reading the old place gets whatever lands there next, and crashes: log it
    if (keptByUs && relocating) {
        static unsigned staleLogged = 0;
        __try {
            const int stale = InstancesReadingRange(oldPlace, fileSize);
            if (stale && staleLogged++ < 32)
                LogLine("form look: %d effects still read the old place of %.40s after it moved (their data is gone)",
                    stale, reinterpret_cast<const char*>(entry + 4));
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    // A file whose target is occupied is freed and read again from disc (exe+0x39E690, state 1 until in), so nothing is at its
    // new place yet and a command scan (exe+0x407EBC) would read junk. Until it is in, the actor gets an empty BART (no rows);
    // FollowRereadBarts points it back.
    const bool rereading = entry && Read<std::uint8_t>(entry + 1) == 1;
    static unsigned bartMovesLogged = 0;
    for (unsigned i = 0; i < bartCount; ++i) {
        const BartMove& bm = bartMoves[i];
        if (Read<std::uintptr_t>(bm.actor + 0xAB8) != bm.oldPointer) continue;
        if (rereading && g_rereadBartCount < kRereadBarts) {
            *reinterpret_cast<std::uintptr_t*>(bm.actor + 0xAB8) = reinterpret_cast<std::uintptr_t>(g_emptyBart);
            auto& waiting = g_rereadBart[g_rereadBartCount++];
            waiting = {bm.actor, entry, bm.oldPointer - oldPlace, {}};
            strncpy_s(waiting.name, reinterpret_cast<const char*>(entry + 4), _TRUNCATE);
            LogLine("BART lifetime: %.40s is read again from disc: actor exe+0x%llX has no commands until it is in",
                waiting.name, static_cast<unsigned long long>(bm.actor - GameBase()));
            continue;
        }
        *reinterpret_cast<std::uintptr_t*>(bm.actor + 0xAB8) = bm.newPointer;
        if (bartMovesLogged++ < 64)
            LogLine("BART lifetime: moved actor exe+0x%llX cache %p -> %p with %.40s; count %u -> %u flags %#x -> %#x",
                static_cast<unsigned long long>(bm.actor - GameBase()), reinterpret_cast<void*>(bm.oldPointer),
                reinterpret_cast<void*>(bm.newPointer), reinterpret_cast<const char*>(entry + 4), bm.count,
                Read<unsigned>(bm.newPointer), bm.flags, Read<unsigned>(bm.newPointer + 4));
    }
    // An ended Keyblade not yet deleted: its instance link follows its model, so the delete finds the model and its list. Only
    // with the model's own file: a re-read file gets its new place at once, and the next file to move can be leaving that
    // range, which would drag the model along with the wrong file.
    if (oldPlace && newPlace && oldPlace != newPlace) {
        // Its pointers into a file it keeps move too: the model (+0xA88) and file slots (+0x920 / +0x928 / +0x930), which its
        // deletion releases by place (exe+0x39DA10 writes through null when no entry is there). The snapshot covers only the
        // layouts it watches; a field already moved is left alone.
        for (DyingBlade& dead : g_dyingBlades) {
            if (!dead.actor || !entry) continue;
            bool keeps = false;
            for (const std::uintptr_t r : dead.files) keeps = keeps || r == entry;
            if (!keeps || !StillDying(dead)) continue;
            // A slot equal to this file's old place is this file's. The model pointer moves only with the model's own file and only
            // from where we last knew it (dead.model, moved by the loop below), as moved ranges can overlap.
            // One decision per word: the per-move walk already decided these slots, and deciding again moves a slot twice when two
            // files swap places (a release of the wrong file later). This loop decides only when the walk did not cover the move.
            const bool walkCovered = relocating && notesLost == 0 && !walkTruncated;
            const bool loopSlots = kh2coop::slot_follow::DyingLoopMovesSlots(true, walkCovered);
            for (const std::uintptr_t field : {std::uintptr_t(0x920), std::uintptr_t(0x928), std::uintptr_t(0x930)}) {
                std::uintptr_t& place = *reinterpret_cast<std::uintptr_t*>(dead.actor + field);
                if (place != oldPlace) continue;
                if (!loopSlots) {
                    static unsigned oneDecisionLogged = 0;
                    if (oneDecisionLogged++ < 20)
                        LogLine("slot follow: dying Keyblade exe+0x%llX's slot +%#x holds %.40s's old place %p: left to the per-move walk, "
                            "one decision per word (#%u)", static_cast<unsigned long long>(dead.actor - GameBase()),
                            static_cast<unsigned>(field), reinterpret_cast<const char*>(entry + 4), reinterpret_cast<void*>(oldPlace),
                            oneDecisionLogged);
                    continue;
                }
                static unsigned uncoveredLogged = 0;
                if (uncoveredLogged++ < 8)
                    LogLine("slot follow: dying Keyblade exe+0x%llX's slot +%#x moved by the loop: the walk did not cover this move "
                        "(%u notes lost, walk cut %d, #%u)", static_cast<unsigned long long>(dead.actor - GameBase()),
                        static_cast<unsigned>(field), notesLost, walkTruncated ? 1 : 0, uncoveredLogged);
                place = newPlace;
            }
            std::uintptr_t& model = *reinterpret_cast<std::uintptr_t*>(dead.actor + kModelOffset);
            if (entry == dead.modelFile && dead.model && model == dead.model && dead.model >= oldPlace &&
                dead.model - oldPlace < fileSize)
                model = newPlace + (dead.model - oldPlace);
            // (its effect pointers +0x80 / +0x88 / +0x90 moved above with every actor's)
        }
        for (DyingBlade& dead : g_dyingBlades) {
            if (!dead.model || entry != dead.modelFile) continue;
            if (dead.model < oldPlace || dead.model - oldPlace >= fileSize || !StillDying(dead)) continue;
            const std::uintptr_t movedModel = newPlace + (dead.model - oldPlace);
            const std::uintptr_t link = Read<std::uintptr_t>(dead.instance + 0x20);
            if (link == dead.model) *reinterpret_cast<std::uintptr_t*>(dead.instance + 0x20) = movedModel;
            LogLine("form look: an ended Keyblade's model moved with %.40s (%p -> %p): its instance's link %s",
                reinterpret_cast<const char*>(entry + 4), reinterpret_cast<void*>(dead.model),
                reinterpret_cast<void*>(movedModel),
                link == dead.model ? "follows" : link == movedModel ? "already there" : "left");
            dead.model = movedModel;
        }
    }
    if (!entry) return;
    for (int k = 0; k < kLookCount; ++k)
        if (IsWornEntryOfLook(g_looks[k], entry)) g_looks[k].wornFileMoved = true;
    if (!SnapLook().weaponPointerSnapshot) return;
    for (unsigned i = 0; i < SnapLook().weaponPointerCount; ++i) {
        if (SnapLook().weaponPointers[i].resource != entry) continue;
        g_looks[0].wornFileMoved = true;
        for (int k = 1; k < kLookCount; ++k)  // the second look repairs its copy too when it has one
            if (g_looks[k].knownCopy) g_looks[k].wornFileMoved = true;
        break;
    }
}

void __fastcall OnLoadWaitCheck(std::uintptr_t loadTask) {
    g_origLoadWait(loadTask);  // the game's own wait runs before any of ours
    const bool barts = g_rereadBartCount > 0;
    if (barts) FollowRereadBarts();
    CompleteMovedLook();
}

// The second Keyblade of a copy in a form body (Valor, Master, Final: weapon 1). The game's pick, exe+0x3E0CC0(entry, 1),
// reads our save, so each game sends its six form Keyblades (avatar_link.cpp) and copy_keyblade.cpp maps the item by the
// form body's weapon kind. Ours until the first packet, and whenever that mapping disagrees with the game's pick for our
// save (checked once per weapon kind).
int LookPlayer(std::uintptr_t copy) { return L().target && L().target == copy ? L().targetPeer : -1; }

std::uint32_t BladeObject(std::uintptr_t copy, std::uintptr_t entry) {
    const std::uint32_t ours =
        static_cast<std::uint32_t>(Fn<std::uint64_t(__fastcall*)(std::uintptr_t, int)>(kWeaponObject)(entry, 1));
    if (!CopyKeybladeOn()) return ours;  // KH2COOP_COPY_KEYBLADE=0: every copy holds our Keyblades
    struct Checked { std::uint16_t kind; bool agrees; };
    static Checked checked[64]{};
    static unsigned checkedCount = 0;
    const std::uint16_t kind = Read<std::uint16_t>(entry + 0x4E);
    const Checked* found = nullptr;
    for (unsigned k = 0; k < checkedCount; ++k)
        if (checked[k].kind == kind) found = &checked[k];
    if (!found) {
        if (checkedCount >= 64) return ours;  // more kinds than the table holds (none known): ours, unchecked
        const std::uint32_t mapped = CopyKeybladeOwnFormWeapon(entry);
        const bool agrees = mapped == ours;
        LogLine("form look: %.32s (weapon kind %u): our form Keyblade mapped %#x, the game's pick %#x%s", FileNameOfEntry(entry), kind,
            mapped, ours, agrees ? ": the copies hold their players' own" : ": they DISAGREE, the copies hold ours");
        checked[checkedCount++] = {kind, agrees};
        if (!agrees) return ours;
    } else if (!found->agrees) {
        return ours;
    }
    bool known = false;
    const std::uint32_t theirs = CopyKeybladeFormWeapon(LookPlayer(copy), entry, known);
    return known ? theirs : ours;
}

// The group (under 10000) that holds both files of weapon object `weapon` loaded (state 3), `preferred` first; -1 none.
// A file is listed once: asked again it keeps its group (exe+0x39E000), so a Keyblade our own Drive holds never appears in
// the copy's group. The game can build the weapon from any such group.
int BladeFilesGroup(std::uint32_t weapon, int preferred) {
    const std::uintptr_t weaponEntry = weapon ? Fn<std::uintptr_t(__fastcall*)(std::uint32_t)>(kObjectEntry)(weapon) : 0;
    if (!weaponEntry) return -1;
    char model[64]{}, set[64]{};
    std::snprintf(model, sizeof(model), "obj/%.32s.mdlx", reinterpret_cast<const char*>(weaponEntry + 8));
    std::snprintf(set, sizeof(set), "obj/%.32s.a.us", reinterpret_cast<const char*>(weaponEntry + 8));
    auto loadedIn = [](int group, const char* name) {
        for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r; r = FollowResLink(r))
            if (Read<std::uint8_t>(r + 1) == 3 && Read<int>(r + 0x48) == group &&
                _stricmp(reinterpret_cast<const char*>(r + 4), name) == 0)
                return true;
        return false;
    };
    if (preferred >= 0 && preferred < 10000 && loadedIn(preferred, model) && loadedIn(preferred, set)) return preferred;
    for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r; r = FollowResLink(r)) {
        const int group = Read<int>(r + 0x48);
        if (group >= 0 && group < 10000 && Read<std::uint8_t>(r + 1) == 3 &&
            _stricmp(reinterpret_cast<const char*>(r + 4), model) == 0 && loadedIn(group, set))
            return group;
    }
    return -1;
}

// Both of weapon object `weapon`'s files are listed in a live group (under 10000), loaded or on their way.
bool BladeFilesListed(std::uint32_t weapon) {
    const std::uintptr_t weaponEntry = weapon ? Fn<std::uintptr_t(__fastcall*)(std::uint32_t)>(kObjectEntry)(weapon) : 0;
    if (!weaponEntry) return false;
    char model[64]{}, set[64]{};
    std::snprintf(model, sizeof(model), "obj/%.32s.mdlx", reinterpret_cast<const char*>(weaponEntry + 8));
    std::snprintf(set, sizeof(set), "obj/%.32s.a.us", reinterpret_cast<const char*>(weaponEntry + 8));
    bool m = false, s = false;
    for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r; r = FollowResLink(r)) {
        if (Read<int>(r + 0x48) >= 10000) continue;
        const char* name = reinterpret_cast<const char*>(r + 4);
        m = m || _stricmp(name, model) == 0;
        s = s || _stricmp(name, set) == 0;
    }
    return m && s;
}

// A look's ask lays the file heap out (exe+0x3B68E0 family), which would move or re-read our running Limit's files under
// it (crash exe+0x41C75D). So asks wait while the Limit's end flag is clear and 500 ms after, at most 45 s. Use
// limit_run::LimitRunsNow, not the bare pointer exe+0x2A24CC0, which stays set up to 135 s after the end. One gate for
// every ask.
bool OwnLimitRunsNow(bool& fault) {
    __try {
        const std::uintptr_t limit = Read<std::uintptr_t>(GameBase() + kLimitObjectPtr);
        return limit && ReadableRange(limit, 0x58) && ai_follow::LimitRunning(limit, Read<std::uint32_t>(limit + kLimitFlagsOffset));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        fault = true;
        return false;
    }
}

// The wait episode lives in a State (look_gate_rules.hpp) so a look dropped while it waits can close it; a timer left over
// would open the gate at once under a later Limit. One episode per look around one shared settle clock (g_ownLimitRanAt),
// and the episode keeps its own object, because L().requestedObject changes before the drop.
kh2coop::look_gate::State g_ownLimitGate[2];
std::uint64_t g_ownLimitRanAt = 0;
kh2coop::look_gate::State& OwnGate() { return g_ownLimitGate[CurLookIndex() & 1]; }

bool OwnLimitBlocksAsk(std::uint32_t obj, const char* what) {
    static unsigned faults = 0, staleLogs = 0;
    const ULONGLONG now = GetTickCount64();
    bool fault = false;
    const bool running = OwnLimitRunsNow(fault);
    if (fault && faults++ < 4) LogLine("form look: the own-Limit gate could not read the Limit object (%u)", faults);
    kh2coop::look_gate::State& gate = OwnGate();
    const kh2coop::look_gate::Result r = kh2coop::look_gate::Ask(gate, g_ownLimitRanAt, now, running, obj, true);
    if (r.staleReset && staleLogs++ < 8)
        LogLine("form look: object %#x: the own-Limit gate dropped a wait left over from an earlier Limit (nobody asked for over %llu s"
            ")", obj, kh2coop::look_gate::kStaleGapMs / 1000);
    switch (r.act) {
        case kh2coop::look_gate::Act::OpenedAfterWait:
            if (gate.episodes <= 64)
                LogLine("form look: object %#x: %s asked now, %llu ms after our own Limit's wait began", obj, what,
                    static_cast<unsigned long long>(r.waited));
            return false;
        case kh2coop::look_gate::Act::Open: return false;
        case kh2coop::look_gate::Act::WaitStarted:
            if (gate.episodes <= 64)
                LogLine("form look: object %#x: our own Limit %s: the %s files wait until it is over (#%u)", obj,
                    running ? "runs" : "just ended", what, gate.episodes);
            return true;
        case kh2coop::look_gate::Act::GaveUp:
            LogLine("form look: object %#x: our own Limit still runs after %llu ms: the %s files are asked anyway", obj,
                static_cast<unsigned long long>(r.waited), what);
            return false;
        default: return true;
    }
}

// OwnBodyBlocksAsk's wait, kept per look so a look dropped while it waits can say so and clear the slot's `since`.
// These waits have no cap: a drop is the common end.
struct BodyWait {
    ULONGLONG since = 0;      // tick this look's wait began (0 = not waiting)
    int slot = -1;            // the group slot it asked into
    std::uint32_t obj = 0;    // the object it asked for
};
BodyWait g_bodyWait[2];
ULONGLONG g_bodySince[2] = {0, 0}, g_bodyNextWalk[2] = {0, 0};  // per group slot
unsigned g_bodyWaits[2] = {0, 0};

// A look the gates were holding is dropped (`why`): close its episode(s) and log that it was deferred and then lost.
void OwnLimitGateLookDropped(const char* why) {
    char extra[260];
    const ULONGLONG now = GetTickCount64();
    const kh2coop::look_gate::Dropped d = kh2coop::look_gate::AbandonLook(OwnGate(), now);
    if (d.deferred) {
        std::snprintf(extra, sizeof extra, ": our own Limit held its files for %llu ms and the look was dropped (%s)",
                      static_cast<unsigned long long>(d.waited), why);
        NoteLookOutcome(kh2coop::LookOutcome::GateEnded, d.obj, extra);
    }
    BodyWait& bw = g_bodyWait[CurLookIndex() & 1];
    if (bw.since) {
        const unsigned long long waited = now - bw.since;
        if (bw.slot >= 0 && bw.slot < 2 && g_bodySince[bw.slot] == bw.since) {  // the slot's wait is this look's: end it with the look
            g_bodySince[bw.slot] = 0;
            g_bodyWaits[bw.slot] = 0;
        }
        std::snprintf(extra, sizeof extra, ": our own body's files held its ask into slot %d for %llu ms and the look was dropped (%s)"
                      "", bw.slot, waited, why);
        NoteLookOutcome(kh2coop::LookOutcome::GateEnded, bw.obj, extra);
        bw = BodyWait{};
    }
}

// The pick (RequestLookFromPose) now wants `wanted`: a gate wait for another object is over. Call only when the pick
// changes: a later drop path would see only the base object.
void OwnLimitGatePickChanged(std::uint32_t wanted) {
    const BodyWait& bw = g_bodyWait[CurLookIndex() & 1];
    const bool limitOpen = kh2coop::look_gate::ShouldAbandon(OwnGate(), wanted);
    const bool bodyOpen = kh2coop::look_gate::ShouldAbandon(bw.since != 0, bw.obj, wanted);
    if (!limitOpen && !bodyOpen) return;
    char why[64];
    std::snprintf(why, sizeof why, "the peer's look is now %#x", wanted);
    OwnLimitGateLookDropped(why);
}

// Asks for a weapon object's files into `group` (our slot's +2, where the Drive's request puts a form's weapon 1), the
// way the body's request does (exe+0x3E0660, 4, 7); the caller starts the reads.
void AskBlade(std::uint32_t weapon, int group) {
    Fn<void(__fastcall*)(std::uint64_t, int, int, int)>(kAskFiles)(weapon, group, 4, 7);
}

// An ask into group G moves every loaded file of a higher group up, kept or not, which would move files under our own body.
// So an ask waits while an own-class actor holds one. No give-up timeout: giving up would crash; the peer's look is only late.
bool OwnBodyBlocksAsk(int slot, int askGroup, std::uint32_t obj, const char* what) {
    if (slot < 0 || slot > 1) return false;
    ULONGLONG (&since)[2] = g_bodySince;  // file scope: a dropped look ends its wait (OwnLimitGateLookDropped)
    ULONGLONG (&nextWalk)[2] = g_bodyNextWalk;
    unsigned (&waits)[2] = g_bodyWaits;
    BodyWait& bw = g_bodyWait[CurLookIndex() & 1];
    const ULONGLONG now = GetTickCount64();
    if (since[slot] != 0 && now < nextWalk[slot]) {  // the walk below runs at most every 250 ms while it waits
        if (!bw.since) bw = BodyWait{since[slot], slot, obj};
        return true;
    }
    std::uint64_t ids[2 * 4];
    const std::size_t nIds = LookCopyIdentities(ids);
    unsigned count = 0;
    std::uintptr_t firstFile = 0, firstHolder = 0;
    for (std::uintptr_t file = Read<std::uintptr_t>(GameBase() + kFileListHead); file && count < 32; file = FollowResLink(file)) {
        if (!kh2coop::file_release::AskMovesFile(askGroup, Read<int>(file + 0x48), Read<std::uint8_t>(file + 1) == 3,
                                                 Read<std::uintptr_t>(file + 0x58)))
            continue;
        const std::uint64_t askExempt[1]{L().knownCopy};  // only own-class holders matter here
        const FileHolders h = HoldersOfFile(file, ids, nIds, askExempt, 1);
        if (!h.own) continue;
        if (!firstFile) { firstFile = file; firstHolder = h.firstOwn; }
        ++count;
    }
    if (count == 0) {
        if (since[slot] != 0)
            LogLine("form look: object %#x: the %s ask into group %d goes on after waiting %llu ms for our own body's files", obj,
                what, askGroup, now - since[slot]);
        since[slot] = 0;
        waits[slot] = 0;
        bw = BodyWait{};
        return false;
    }
    if (since[slot] == 0) since[slot] = now;
    bw = BodyWait{since[slot], slot, obj};
    nextWalk[slot] = now + 250;
    if (kh2coop::file_release::ShouldLogSlotWait(++waits[slot]))
        LogLine("form look:%s object %#x: the %s ask into group %d WAITS: %u loaded file(s) of higher groups are used by our own actors "
            "(first %.40s group %d, held by %p): the insertion would move them under our body (waiting %llu ms, #%u)",
            LookTag(), obj, what, askGroup, count, reinterpret_cast<const char*>(firstFile + 4), Read<int>(firstFile + 0x48),
            reinterpret_cast<void*>(firstHolder), now - since[slot], waits[slot]);
    return true;
}

// List entries left in the three groups of slot `slot`, whatever their object, so a kept stand-in or Keyblade file counts
// too; the 15 s time-out covers that.
unsigned SlotEntryCount(int slot) {
    unsigned n = 0;
    for (std::uintptr_t res = Read<std::uintptr_t>(GameBase() + kFileListHead); res; res = FollowResLink(res)) {
        const int group = Read<int>(res + 0x48);
        if (group >= kLookGroups[slot] && group < kLookGroups[slot] + 3) ++n;
    }
    return n;
}
void NoteGroupObject(int slot, std::uint32_t obj) {
    // a look that asks this slot has left the other one, so drop its bit there or the let-go exempts a copy it no longer wears from
    if (slot >= 0 && slot < 2)
        g_groupOwnerMask[1 - slot] = kh2coop::file_release::OwnerMaskWithoutLook(g_groupOwnerMask[1 - slot], CurLookIndex(), true);
    // the asking look owns the slot; a second look asking the same object joins it
    g_groupOwnerMask[slot] = (g_groupObject[slot] == obj ? g_groupOwnerMask[slot] : 0u) | (1u << (CurLookIndex() & 1));
    g_groupObject[slot] = obj;
    g_groupAskedAt[slot] = GetTickCount64();
}
// Zeroes the table entry of `slot` when its files are gone (nothing to free). Returns true when it did.
bool FreeStaleSlot(int slot, const char* where) {
    const std::uint32_t held = g_groupObject[slot];
    if (!held) return false;
    const std::uint64_t ago = GetTickCount64() - g_groupAskedAt[slot];
    const unsigned entries = SlotEntryCount(slot);
    if (!kh2coop::SlotIsStale(held, entries, ago)) return false;
    g_groupObject[slot] = 0;
    g_groupOwnerMask[slot] = 0;
    g_dropPending[slot] = false;
    ++g_staleSlotsFreed;
    if (g_staleSlotsFreed <= 40 || g_staleSlotsFreed % 10 == 0)
        LogLine("form look:%s slot %d held object %#x (asked %llu ms ago) but its files are gone (room change / drop): table "
            "entry cleared at %s (total %u)", LookTag(), slot, held, ago, where, g_staleSlotsFreed);
    return true;
}
// Audits both slots, only where a stale entry would be believed.
bool FreeStaleSlots(const char* where) {
    bool any = false;
    for (int slot = 0; slot < 2; ++slot) any = FreeStaleSlot(slot, where) || any;
    return any;
}

// The slot the current look asks `obj` into, -1 when none can take it now: kh2coop::LookSlotChoose (look k's own slot unless a
// live look wants its files, else the other, else none).
int ChooseAskSlot(std::uint32_t obj) {
    kh2coop::LookWants w[2];
    LiveLookWants(w);
    const int slot = kh2coop::LookSlotChoose(CurLookIndex(), g_groupObject, w, obj);
    if (slot >= 0 || !FreeStaleSlots("both slots in use")) return slot;  // a stale entry may be what blocks it
    return kh2coop::LookSlotChoose(CurLookIndex(), g_groupObject, w, obj);
}

// True while some file of the slot's three groups (+0..+2) is not in yet (state 3).
bool SlotFilesPending(int slot) {
    for (std::uintptr_t res = Read<std::uintptr_t>(GameBase() + kFileListHead); res; res = FollowResLink(res)) {
        const int group = Read<int>(res + 0x48);
        const bool inSlot = group >= kLookGroups[slot] && group < kLookGroups[slot] + 3;
        if (inSlot && Read<std::uint8_t>(res + 1) != 3) return true;
    }
    return false;
}

// The body's files are in (ours, an earlier look's, or just now) but no live group holds its player's second
// Keyblade (another than ours, which comes with the body): ask for that alone, into the slot that has
// this look's files if one does (else a free one, else the one the copy isn't wearing). One timer for the whole
// wait, a busy loader's too: after kFileWaitTimeoutMs the look goes on without it.
// Returns the status RequireLookFiles gives back ("asked" while it is on its way, "loaded" once given up on), or null
// when there is nothing to wait for.
const char* WaitForSecondBlade(std::uint32_t obj, std::uint32_t blade, std::uint32_t ourBlade) {
    const bool missing = blade && blade != ourBlade && L().bladeGivenUp != obj && BladeFilesGroup(blade, -1) < 0;
    if (!missing) return nullptr;
    if (!L().bladeWaiting && MenuFilesInUse()) {  // nothing is asked for until the menu is closed: no time runs
        L().bladeSince = 0;
        return "asked";
    }
    const std::uint64_t now = GetTickCount64();
    if (L().bladeFor != obj || !L().bladeSince) {
        L().bladeFor = obj;
        L().bladeSince = now;
        L().bladeWaiting = 0;
    }
    if (now - L().bladeSince >= kFileWaitTimeoutMs) {
        LogLine("form look: object %#x: its second Keyblade (object %#x) still not loaded after %llu ms (%s): the "
            "look goes on without it", obj, blade, kFileWaitTimeoutMs, L().bladeWaiting ? "asked" : "never asked");
        L().bladeWaiting = 0;
        L().bladeGivenUp = obj;
        NoteLookOutcome(kh2coop::LookOutcome::BladeGivenUp, obj, " second Keyblade timed out");
        return "loaded";
    }
    if (L().bladeWaiting == blade) return "asked";  // asked for (by us or another request): on its way
    if (BladeFilesListed(blade)) {  // listed, not in yet: another request's
        L().bladeWaiting = blade;
        LogLine("form look: object %#x: its second Keyblade (object %#x) is on its way (listed): waiting for it", obj,
            blade);
        return "asked";
    }
    if (FilesHeld() || !ModLoadGateOpen() || SpawnOwnAreaSettling()) return "asked";  // one load at a time
    // The Keyblade's files go into a look group, kept across our drop, so ask only with room for them once our own files fill
    // the Drive area.
    constexpr std::uint64_t kBladeBytes = 1024ull << 10;  // model 216 KB + motions 256-269 KB + textures (measured, rounded up)
    long long fullest = 0;
    std::uint64_t kept = 0;
    if (SettingInt("KH2COOP_LOOK_ROOM_CHECK", 1) == 1 && DriveAreaFullest(fullest, kept) &&
        fullest < static_cast<long long>(kBladeBytes + FileHeapReserve())) {
        LogLine("form look: object %#x: its second Keyblade (object %#x) NOT asked for: the file heap would have %lld KB "
            "left once our own Drive or Limit files fill their area (%llu KB kept there now), a Keyblade needs about %llu "
            "KB plus %llu KB for the game's top blocks: the look goes on without it", obj, blade,
            fullest >> 10, static_cast<unsigned long long>(kept >> 10), static_cast<unsigned long long>(kBladeBytes >> 10),
            static_cast<unsigned long long>(FileHeapReserve() >> 10));
        L().bladeWaiting = 0;
        L().bladeGivenUp = obj;
        NoteLookOutcome(kh2coop::LookOutcome::BladeGivenUp, obj, " second Keyblade no room");
        return "loaded";
    }
    if (OwnLimitBlocksAsk(obj, "second Keyblade")) return "asked";
    if (g_groupObject[0] == obj || g_groupObject[1] == obj) FreeStaleSlots("second Keyblade ask");
    const int slot = g_groupObject[0] == obj ? 0 : g_groupObject[1] == obj ? 1 : ChooseAskSlot(obj);
    if (slot < 0) return "asked";  // both group slots are in use by looks right now: try again later
    const unsigned layoutsAtStart = g_layoutCount;
    if (g_groupObject[slot] != obj && !ClearLookSlot(slot)) {  // the old files are still there
        NoteAskWaitsForLetGo(slot, obj, "second Keyblade");
        return "asked";
    }
    SummonSyncLookAsking(kLookGroups[slot]);  // a kept friend's stand-in behind this group goes first (KEEP_IN_DRIVE)
    if (AskWaitsAfterLayout(layoutsAtStart, slot, obj, "second Keyblade")) return "asked";
    if (OwnBodyBlocksAsk(slot, kLookGroups[slot] + 2, obj, "second Keyblade")) return "asked";  // no insertion under our own body's files
    AskBlade(blade, kLookGroups[slot] + 2);
    BeginLookLoads();
    ModLoadSent();
    NoteGroupObject(slot, obj);
    L().bladeWaiting = blade;
    LogLine("form look: object %#x: its second Keyblade (object %#x, its player's; ours %#x) asked for alone in group "
        "%d", obj, blade, ourBlade, kLookGroups[slot] + 2);
    TraceDriveArea("asked (second Keyblade)");
    return "asked";
}

// "asked" (try again in 2 s: a top block out now can be given back soon) when the file heap has no room for a look's
// files and the game's top blocks (heap_guard.hpp), else null. Logged once per look. Not for the copy's base look
// (its own files, normally loaded anyway; refusing it would leave the copy in a form look).
constexpr std::uint64_t kLookBytes = 2560ull << 10;  // one form's files (Wisdom 2.46 MB measured from the dump; KH1F 3.1 MB)
constexpr std::uint64_t kHeapRetryMs = 2000;
const char* HeapTooFullFor(std::uint32_t obj, std::uintptr_t entry) {
    long long room = 0;
    int blocks = 0;
    // The base look (also the one a skin wears, LookFor) is never refused: the room release asks for it.
    const bool baseLook = obj == L().baseObject || (L().baseObject && obj == LookFor(L().baseObject, FormTarget()));
    if (baseLook || SettingInt("KH2COOP_LOOK_ROOM_CHECK", 1) != 1 || !FileHeapRoom(room, blocks)) return nullptr;
    // Test setting: the heap is read as having this many KB left.
    static const int testRoomKb = SettingInt("KH2COOP_TEST_LOOK_ROOM_KB", -1);
    if (testRoomKb >= 0) room = static_cast<long long>(testRoomKb) << 10;
    const long long need = static_cast<long long>(kLookBytes + FileHeapReserve());
    // There must also be room once our own next Drive, Revert or Limit reload fills the Drive area in front of the look's
    // files, or they get pushed onto the actor heap.
    long long fullest = 0;
    std::uint64_t kept = 0;
    const bool fullestKnown = DriveAreaFullest(fullest, kept);
    const bool fitsNow = room >= need, fitsFullest = !fullestKnown || fullest >= need;
    if (fitsNow && fitsFullest) {
        if (L().heapRefusedLook == obj)
            LogLine("form look: object %#x: the file heap has room now (%lld KB, %lld KB with the Drive area full): "
                "asked for", obj, room >> 10, fullest >> 10);
        L().heapRefusedLook = 0;
        return nullptr;
    }
    L().heapRetryAt = GetTickCount64() + kHeapRetryMs;
    if (L().heapRefusedLook != obj) {
        L().heapRefusedLook = obj;
        {  // how far this form is from fitting (measured sizes; log only)
            const int form = FormIndexOf(obj);
            const int kb = kh2coop::MeasuredFormKb(form, false), kbDual = kh2coop::MeasuredFormKb(form, true);
            char extra[200];
            if (kb > 0)
                sprintf_s(extra, " measured %d KB (dual Roxas %d KB), needs %lld KB with the reserve, has %lld KB now / %lld KB "
                    "with the Drive area full", kb, kbDual, need >> 10, room >> 10, fullestKnown ? fullest >> 10 : -1LL);
            else
                sprintf_s(extra, " size not measured, needs %lld KB with the reserve, has %lld KB now / %lld KB with the Drive "
                    "area full", need >> 10, room >> 10, fullestKnown ? fullest >> 10 : -1LL);
            NoteLookOutcome(kh2coop::LookOutcome::RoomRefused, obj, extra);
        }
        if (!fitsNow)
            LogLine("form look: object %#x (%.32s): NOT asked for: the file heap has %lld KB left (%d top blocks out), a "
                "form needs about %llu KB plus %llu KB for the game's top blocks: the copy keeps its look for now (looked "
                "at again every 2 s)",
                obj, FileNameOfEntry(entry), room >> 10, blocks, static_cast<unsigned long long>(kLookBytes >> 10),
                static_cast<unsigned long long>(FileHeapReserve() >> 10));
        else
            LogLine("form look: object %#x (%.32s): NOT asked for: the file heap would have %lld KB left once our own "
                "Drive or Limit files fill their area in front of its files (%llu KB kept there now; %lld KB left today), "
                "a form needs about %llu KB plus %llu KB for the game's top blocks: the copy keeps its look for now "
                "(looked at again every 2 s)",
                obj, FileNameOfEntry(entry), fullest >> 10, static_cast<unsigned long long>(kept >> 10), room >> 10,
                static_cast<unsigned long long>(kLookBytes >> 10), static_cast<unsigned long long>(FileHeapReserve() >> 10));
        TraceDriveArea("not asked (no room)");
    }
    return "asked";
}

// 'loaded', 'asked' (files requested now or already waiting) or 'failed'.
const char* RequireLookFiles(std::uint32_t obj, std::uintptr_t entry) {
    using FilesStateFn = std::uint32_t(__fastcall*)(std::uint64_t, std::uintptr_t);
    using WeaponObjectFn = std::uint64_t(__fastcall*)(std::uintptr_t, int);
    std::uint32_t state = Fn<FilesStateFn>(kObjectFileStatus)(obj, entry);
    if (L().bladeGivenUp != 0 && L().bladeGivenUp != obj) L().bladeGivenUp = 0;
    if (L().bladeFor != 0 && L().bladeFor != obj) {
        L().bladeWaiting = L().bladeFor = 0;
        L().bladeSince = 0;
    }
    // The copy's second Keyblade: its player's own (BladeObject), asked for with the body (or alone) unless a live
    // group holds it already. Our own form Keyblade comes with the body's request anyway (the game asks for its
    // weapons from our save). Not while a layout repair puts the worn look on again (ApplyWornLook(L().shownObject, true), whose
    // result its caller doesn't wait for): that rebuilds the Keyblade it had (L().lastBlade, PrepareSecondKeyblade).
    const std::uintptr_t copy = FormTarget();
    const std::uint32_t blade = (copy && obj != L().baseObject && !g_repairingLook) ? BladeObject(copy, entry) : 0;
    const std::uint32_t ourBlade = static_cast<std::uint32_t>(Fn<WeaponObjectFn>(kWeaponObject)(entry, 1));
    const bool bodyLoaded = (state & ~0xCu) == 0;
    // exe+0x3E0160 says loaded once the body's model and motions are in; the Keyblades' files (+1, +2) can still be on their
    // way, and building one then crashes. So the ones we asked for are waited for too.
    if (bodyLoaded && L().filesPending == obj) {
        for (int slot = 0; slot < 2; ++slot) {
            if (g_groupObject[slot] == obj && SlotFilesPending(slot)) state |= 0x100;  // not all in yet
        }
    }
    if ((state & ~0xCu) == 0) {
        if (L().filesPending == obj) {
            LogLine("form look: object %#x (%.32s): files loaded %llu ms after asking", obj, FileNameOfEntry(entry),
                GetTickCount64() - L().filesPendingSince);
            NoteSlowLoad("a look's files read", GetTickCount64() - L().filesPendingSince, false);
            L().filesPending = 0;
            TraceDriveArea("loaded");
        }
        if (const char* bladeStatus = WaitForSecondBlade(obj, blade, ourBlade)) return bladeStatus;
        if (L().bladeFor == obj && L().bladeSince) {
            if (L().bladeWaiting)
                LogLine("form look: object %#x: its second Keyblade (object %#x) loaded %llu ms after the wait began", obj,
                    L().bladeWaiting, GetTickCount64() - L().bladeSince);
            L().bladeWaiting = 0;
            L().bladeSince = 0;
        }
        return "loaded";
    }
    if (L().filesPending == obj) {
        const std::uint64_t waitedMs = GetTickCount64() - L().filesPendingSince;
        bool askLost = false;
        if (waitedMs < kFileWaitTimeoutMs && GetTickCount64() - L().askAuditAt >= 250) {
            // The file-list entries say whether this ask is still live (the table alone does not: a drop zeroes it only sometimes).
            // Lost means the files went with a drop, layout or room: ask again at once through the same gates.
            L().askAuditAt = GetTickCount64();
            const std::uint64_t sinceAsk = GetTickCount64() - L().filesPendingSince;
            const unsigned e0 = SlotEntryCount(0), e1 = SlotEntryCount(1);
            if (kh2coop::look_ask::AskAudit(obj, g_groupObject[0], g_groupObject[1], e0, e1, sinceAsk) ==
                kh2coop::look_ask::Audit::Lost) {
                askLost = true;
                ++g_askLostAudit;
                static unsigned logged = 0;
                if (logged++ < 100)
                    LogLine("form look:%s object %#x: its ask was lost (no file-list entry is left in its slot: the files went "
                        "with a drop / layout / room, state 0x%X, %llu ms after asking): asking again (total %u)",
                        LookTag(), obj, state, static_cast<unsigned long long>(waitedMs), g_askLostAudit);
                for (int s = 0; s < 2; ++s) {
                    if (g_groupObject[s] != obj) continue;
                    g_groupObject[s] = 0;
                    g_groupOwnerMask[s] = 0;
                    g_dropPending[s] = false;
                }
                L().filesPending = 0;
            }
        }
        if (!askLost && waitedMs < kFileWaitTimeoutMs) {
            L().filesPendingLastState = kh2coop::load_pressure::BodyState(state);
            return "asked";
        }
        if (!askLost) {
        LogLine("form look: object %#x: files still not loaded after %llu ms (state 0x%X): given up", obj, kFileWaitTimeoutMs,
            state);
        // log whether the state moved during the wait: our own layout can let half-read files go, unlike a plain slow read
        LogLine("form look: object %#x: give-up detail: state at the ask 0x%X, last seen 0x%X, now 0x%X%s", obj,
                L().filesPendingAskState, L().filesPendingLastState, kh2coop::load_pressure::BodyState(state),
                kh2coop::load_pressure::StateMoved(L().filesPendingAskState, state)
                    ? ": the state moved during the wait (our own layout may have let half-read files go: not purely a slow read)"
                    : ": the state did not move (the read never finished)");
        NoteSlowLoad("a look's files wait (given up)", waitedMs, true);
        L().filesPending = 0;
        for (int slot = 0; slot < 2; ++slot) {
            if (g_groupObject[slot] != obj || ClearLookSlot(slot) == false) continue;
            ++g_staleSlotTimeoutFreed;
            LogLine("form look:%s slot %d's table entry for object %#x cleared after the time-out (total %u)",
                LookTag(), slot, obj, g_staleSlotTimeoutFreed);
        }
        return "failed";
        }
    }
    // An ended Keyblade of ours that the game has not deleted yet keeps the files where they are.
    const bool heldBack = FilesHeld();
    if (heldBack) return "asked";
    // A read may be in flight, or another mod load just went out: the ask waits until the loader is idle, announced once.
    const bool idle = ModLoadGateOpen();
    const bool announceBusy = !idle && !g_loaderBusyNoted;
    g_loaderBusyNoted = !idle;
    if (announceBusy) LogLine("form look: object %#x: the loader is busy, asking when it's idle", obj);
    if (!idle) return "asked";
    if (SpawnOwnAreaSettling()) return "asked";  // our own Drive or summon just changed
    if (L().heapRefusedLook == obj && GetTickCount64() < L().heapRetryAt) return "asked";  // no room a moment ago
    // This form's files are already asked into a slot by the other look and not in yet: wait with them (asking
    // again would drop them: ClearLookSlot below).
    if (g_groupObject[0] == obj || g_groupObject[1] == obj) {
        // only while the other look's files really are in the list: a leftover table entry is zeroed here and the ask goes on below
        for (int slot = 0; slot < 2; ++slot) {
            if (g_groupObject[slot] != obj) continue;
            const kh2coop::OtherAsk verdict = kh2coop::OtherLookAskVerdict(
                obj, obj, SlotEntryCount(slot), GetTickCount64() - g_groupAskedAt[slot]);
            if (verdict == kh2coop::OtherAsk::FreeStaleThenAsk) FreeStaleSlot(slot, "the other look's ask");
        }
    }
    if (g_groupObject[0] == obj || g_groupObject[1] == obj) {
        for (int joined = 0; joined < 2; ++joined)  // this look waits on the slot, so it owns it too
            if (g_groupObject[joined] == obj) {
                g_groupOwnerMask[joined] |= 1u << (CurLookIndex() & 1);
                if (g_groupObject[1 - joined] != obj) g_groupOwnerMask[1 - joined] = kh2coop::file_release::OwnerMaskWithoutLook(g_groupOwnerMask[1 - joined], CurLookIndex(), true);
            }
        L().filesPending = obj;
        L().filesPendingSince = GetTickCount64();
        LogLine("form look:%s object %#x: its files are on their way in group %d (the other look's ask): waiting for them",
            LookTag(), obj, kLookGroups[g_groupObject[0] == obj ? 0 : 1]);
        return "asked";
    }
    if (OwnLimitBlocksAsk(obj, "look")) return "asked";  // no layout under our own running Limit
    const int slot = ChooseAskSlot(obj);
    if (slot < 0) {  // a slot is wanted by each look
        if (L().needBaseFor != obj) {
            L().needBaseFor = obj;
            LogLine("form look:%s object %#x: both group slots are in use by looks (%#x, %#x): %s", LookTag(), obj,
                g_groupObject[0], g_groupObject[1],
                FormIndexOf(L().shownObject) != 0 ? "this look goes back to its base body first" : "waiting for a slot");
        }
        if (FormIndexOf(L().shownObject) != 0) L().needBase = true;
        return "asked";
    }
    L().needBaseFor = 0;
    const unsigned layoutsAtStart = g_layoutCount;
    if (!ClearLookSlot(slot)) {  // the old look's files are still in the slot: ask when they are gone
        NoteAskWaitsForLetGo(slot, obj, "look");
        return "asked";
    }
    // Room first (heap_guard.hpp): a form's files are about 2.5 MB and the game's top blocks need room above the files, or they
    // wipe files in use. Without it the copy keeps its look, and a later call asks again.
    if (const char* full = HeapTooFullFor(obj, entry)) return full;
    SummonSyncLookAsking(kLookGroups[slot]);  // a kept friend's stand-in behind this group goes first (KEEP_IN_DRIVE)
    if (AskWaitsAfterLayout(layoutsAtStart, slot, obj, "look")) return "asked";
    if (OwnBodyBlocksAsk(slot, kLookGroups[slot], obj, "look")) return "asked";  // no insertion under our own body's files
    Fn<void(__fastcall*)(std::uint64_t, int, int, int)>(kAskFiles)(obj, kLookGroups[slot], 4, 7);
    const bool withBlade = blade && blade != ourBlade && !BladeFilesListed(blade);
    if (withBlade) AskBlade(blade, kLookGroups[slot] + 2);  // waited for with the rest of the slot's groups (+0..+2)
    BeginLookLoads();
    ModLoadSent();
    L().filesPendingSince = GetTickCount64();
    L().filesPending = obj;
    L().filesPendingAskState = kh2coop::load_pressure::BodyState(state);
    L().filesPendingLastState = L().filesPendingAskState;
    NoteGroupObject(slot, obj);
    if (withBlade)
        LogLine("form look: object %#x: its player's second Keyblade (object %#x; ours %#x) asked for with it in group %d", obj,
            blade, ourBlade, kLookGroups[slot] + 2);
    const std::uint32_t stateNow = Fn<FilesStateFn>(kObjectFileStatus)(obj, entry);
    LogLine("form look:%s object %#x (%.32s, type %u): files not loaded here (state 0x%X): asked for them (group %d) and "
        "started the reads; state now 0x%X", LookTag(), obj, FileNameOfEntry(entry), Read<std::uint8_t>(entry + 4), state,
        kLookGroups[slot], stateNow);
    {  // the second look's ask with the room it was admitted on
        long long roomNow = 0, fullestNow = 0;
        int blocksNow = 0;
        std::uint64_t keptNow = 0;
        const bool roomKnown = FileHeapRoom(roomNow, blocksNow), fullestKnown = DriveAreaFullest(fullestNow, keptNow);
        LogLine("form look: look %d: copy %p obj %#x slot %d (room %lld KB, fullest %lld KB, %llu KB kept by the looks)",
            CurLookIndex(), reinterpret_cast<void*>(FormTarget()), obj, slot, roomKnown ? roomNow >> 10 : -1LL,
            fullestKnown ? fullestNow >> 10 : -1LL, static_cast<unsigned long long>(keptNow >> 10));
    }
    TraceDriveArea("asked");
    return "asked";
}

void NoteWornLook(std::uintptr_t copy);
std::uintptr_t EntryStartingAt(std::uintptr_t place);
void RegisterCopyForLook(std::uintptr_t copy) {
    if (L().knownCopy == copy) return;
    L().knownCopy = copy;
    L().baseObject = L().shownObject = Read<std::uint32_t>(copy + kSetObjectOffset);
    const std::uintptr_t firstBlade = Read<std::uintptr_t>(copy + kWeaponOffsets[0]);
    L().baseWeaponMotions = firstBlade ? Read<std::uintptr_t>(firstBlade + kMotionContextOffset) : 0;
    if (L().baseWeaponMotions && !EntryStartingAt(L().baseWeaponMotions)) {
        LogLine("form look: the copy's Keyblade base motions %p have no list entry: not cached", reinterpret_cast<void*>(L().baseWeaponMotions));
        L().baseWeaponMotions = 0;
    }
    L().extraBlade = 0;
    NoteWornLook(copy);  // the base look's files can be shifted by an equipment change as well
}

// Snapshots, for every file slot the copy's look uses, which resource-list entry holds it and the address it sits at.
void NoteWornLook(std::uintptr_t copy) {
    const std::uintptr_t weapon0 = Read<std::uintptr_t>(copy + kWeaponOffsets[0]);
    const std::uintptr_t weapon1 = Read<std::uintptr_t>(copy + kWeaponOffsets[1]);
    // The places the look points at, in the order of the worn slots: the copy's three files, weapon 0's motion file,
    // weapon 1's three files and motion file, weapon 0's three files, then the saved normal Keyblade motions.
    std::uintptr_t places[kWornSlotCount];
    int count = 0;
    const auto addFiles = [&](std::uintptr_t holder, bool mayBeAbsent) {
        for (std::uintptr_t offset = 0x920; offset <= 0x930; offset += 8)
            places[count++] = (mayBeAbsent && !holder) ? 0 : Read<std::uintptr_t>(holder + offset);
    };
    const auto addMotion = [&](std::uintptr_t weapon) {
        places[count++] = weapon ? Read<std::uintptr_t>(weapon + kMotionContextOffset) : 0;
    };
    addFiles(copy, false);
    addMotion(weapon0);
    addFiles(weapon1, true);
    addMotion(weapon1);
    addFiles(weapon0, true);
    places[count++] = L().baseWeaponMotions;
    for (int worn = 0; worn < kWornSlotCount; ++worn) {
        L().wornEntries[worn] = 0;
        L().wornAddresses[worn] = 0;
        L().wornName[worn][0] = 0;
        if (!places[worn]) continue;
        std::uintptr_t holderEntry = 0;
        for (std::uintptr_t res = Read<std::uintptr_t>(GameBase() + kFileListHead); res && !holderEntry; res = FollowResLink(res)) {
            if (Read<std::uintptr_t>(res + 0x58) == places[worn]) holderEntry = res;
        }
        if (!holderEntry) continue;
        L().wornEntries[worn] = holderEntry;
        L().wornAddresses[worn] = places[worn];
        std::snprintf(L().wornName[worn], sizeof(L().wornName[worn]), "%.39s",
                      reinterpret_cast<const char*>(holderEntry + 4));
    }
}

// Finds a loaded (state 3) file by name and returns where it sits. A copy whose group is in use (under 10000) wins at
// once; otherwise the first loaded match is returned, and 0 when nothing matches.
std::uintptr_t FindLoadedFile(const char* fileName, bool notOurDriveGroups = false) {
    std::uintptr_t fallback = 0;
    for (std::uintptr_t res = Read<std::uintptr_t>(GameBase() + kFileListHead); res; res = FollowResLink(res)) {
        const bool wanted = Read<std::uint8_t>(res + 1) == 3 && _stricmp(reinterpret_cast<const char*>(res + 4), fileName) == 0;
        if (!wanted) continue;
        if (notOurDriveGroups && !file_release::CopyMayUseFileGroup(Read<int>(res + 0x48))) continue;
        const std::uintptr_t place = Read<std::uintptr_t>(res + 0x58);
        if (Read<int>(res + 0x48) < 10000) return place;
        if (!fallback) fallback = place;
    }
    return fallback;
}

// Gives the copy's first Keyblade the form's motion file, as a real form body's weapon has (it makes it spin or hover):
// obj/P_EX100<form>.mset gives obj/W_EX010<form>_R.mset, else obj/W_EX010<form>.mset; the copy's own look gets the saved
// original back. After a swap the controller is restarted (exe+0x3C86A0). The second Keyblade is not handled here.
// Looks up the form's weapon motion file from the body's motion file name; `wanted` receives the name that was
// searched last. False when the body's file is not a P_EX100 motion file (logged), so there is nothing to look for.
bool FindFormWeaponMotions(std::uintptr_t copy, char (&wanted)[64], std::uintptr_t& target) {
    const char* bodyFile = FileNameAt(Read<std::uintptr_t>(copy + kSetMotionsOffset));
    static constexpr char kBodyPrefix[] = "obj/P_EX100";
    const int prefixLength = static_cast<int>(sizeof(kBodyPrefix) - 1);
    const char* dot = std::strrchr(bodyFile, '.');
    if (!dot || _strnicmp(bodyFile, kBodyPrefix, prefixLength) != 0) {
        LogLine("form look: the copy's Keyblade: body motions %.40s, no form weapon motions to look for", bodyFile);
        return false;
    }
    const char* formName = bodyFile + prefixLength;
    const int formNameLength = static_cast<int>(dot - bodyFile) - prefixLength;
    std::snprintf(wanted, sizeof(wanted), "obj/W_EX010%.*s_R.mset", formNameLength, formName);
    target = FindLoadedFile(wanted, true);  // never a file of our Drive groups
    if (!target) {
        std::snprintf(wanted, sizeof(wanted), "obj/W_EX010%.*s.mset", formNameLength, formName);
        target = FindLoadedFile(wanted, true);  // never a file of our Drive groups
    }
    return true;
}

// The loaded file whose image starts at `place` holds `pointer`.
bool InFileImage(std::uintptr_t place, std::uintptr_t pointer) {
    if (!place || !pointer) return false;
    for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r; r = FollowResLink(r))
        if (Read<std::uintptr_t>(r + 0x58) == place) return Read<std::uint8_t>(r + 1) == 3 && ResourceContains(r, pointer);
    return false;
}

// A motion controller (actor +0x158): +0x0 its motion file, +0x8 a second one looked in first (0 on Sora's bodies and
// Keyblades), +0x18 the motion in progress and +0x20 its event table, both pointers into the file (exe+0x3C8A40).
// After a file swap the restart (exe+0x3C86A0) may only queue motion 0 behind a looping idle (exe+0x3C88C0), so the old
// file's motion keeps playing and reads freed memory, a crash at exe+0x3C68A7. So a motion missing or outside the files is
// replaced at once (exe+0x3C8CD0 with exe+0x3C7C50's index). Drop a dead old motion first: the set calls into it.
void KeepMotionInFiles(std::uintptr_t controller, int motion, const char* who) {
    const std::uintptr_t file = Read<std::uintptr_t>(controller), second = Read<std::uintptr_t>(controller + 8);
    const auto inFiles = [&](std::uintptr_t p) { return InFileImage(file, p) || InFileImage(second, p); };
    const std::uintptr_t before = Read<std::uintptr_t>(controller + 0x18);
    if (!file || (before && inFiles(before))) return;
    MoveEchoDropDeadMotion(controller);
    const int index = Fn<int(__fastcall*)(std::uintptr_t, int)>(kFindMotion)(controller, motion < 0 ? 0 : motion);
    Fn<std::uint8_t(__fastcall*)(std::uintptr_t, int, float, float)>(kPlayMotionAt)(controller, index, 0.0f, 0.0f);
    const std::uintptr_t now = Read<std::uintptr_t>(controller + 0x18);
    if (!now) {  // nothing plays: the frame returns before the event table, which may still be the old file's
        *reinterpret_cast<std::uintptr_t*>(controller + 0x20) = 0;
        *reinterpret_cast<float*>(controller + 0x48) = 0.0f;
    }
    static unsigned lines = 0;
    if (lines++ < 40)
        LogLine("form look: %s played %s after its motions became %.40s: motion %d (index %d) set from them at once: %s",
            who, before ? "a motion from another file" : "nothing", FileNameAt(file), motion, index,
            !now ? "no motion (not in the file)" : inFiles(now) ? "now in its file" : "STILL OUTSIDE ITS FILE");
}

// The list entry whose data place is exactly `place` (0 when none). The game's release matches it, so a pointer with no
// such entry is stale.
std::uintptr_t EntryStartingAt(std::uintptr_t place) {
    if (!place) return 0;
    int hops = 0;
    for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r && hops < 20000; r = FollowResLink(r), ++hops)
        if (Read<std::uintptr_t>(r + 0x58) == place) return r;
    return 0;
}
// The Keyblade's saved base motions, when a list entry still starts at them (else 0).
std::uintptr_t UsableBaseMotions() {
    return EntryStartingAt(L().baseWeaponMotions) ? L().baseWeaponMotions : 0;
}

unsigned g_baseRestores = 0, g_baseRefused = 0;
void ApplyWeaponMotionSet(std::uintptr_t copy, std::uint32_t obj) {
    const std::uintptr_t weapon = Read<std::uintptr_t>(copy + kWeaponOffsets[0]);
    if (!weapon) return;
    char wanted[64] = "own";
    std::uintptr_t target = 0;
    if (obj == L().baseObject)
        target = L().baseWeaponMotions;
    else if (!FindFormWeaponMotions(copy, wanted, target)) {
        // No form weapon motions for this body (Roxas / Limit / Anti ...): the Keyblade must not stay on the previous
        // form's file (it may be a file of someone's Drive group that its owner frees): back to the base motions.
        if (!L().baseWeaponMotions) return;
        target = L().baseWeaponMotions;
        std::snprintf(wanted, sizeof(wanted), "base");
    }
    const std::uintptr_t current = Read<std::uintptr_t>(weapon + kMotionContextOffset);
    if (!target && current) {  // the wanted file is not usable here: leave a file of our Drive group
        const std::uintptr_t held = EntryStartingAt(current);
        if (!held || !file_release::CopyMayUseFileGroup(Read<int>(held + 0x48))) {
            target = L().baseWeaponMotions;
            std::snprintf(wanted, sizeof(wanted), "base");
        }
    }
    if (target && !EntryStartingAt(target)) {  // a cached base whose file is gone: never write it
        if (file_release::ShouldLogGuard(++g_baseRefused))
            LogLine("form look: the copy's Keyblade: motions %p (%s) have no list entry: refused, keeps %p (total %u)",
                    reinterpret_cast<void*>(target), wanted, reinterpret_cast<void*>(current), g_baseRefused);
        return;
    }
    if (target && target == L().baseWeaponMotions && target != current && file_release::ShouldLogGuard(++g_baseRestores))
        LogLine("form look: the copy's Keyblade gets its base motions back (%.40s, were %.40s) (total %u)", FileNameAt(target),
                FileNameAt(current), g_baseRestores);
    if (!target) {
        LogLine("form look: the copy's Keyblade: %s isn't loaded, keeps %.40s", wanted, FileNameAt(current));
        return;
    }
    if (target != current) {
        *reinterpret_cast<std::uintptr_t*>(weapon + kMotionContextOffset) = target;
        Fn<void(__fastcall*)(std::uintptr_t, int, float, float)>(kStartMotion)(weapon + kMotionContextOffset, 0, 0.0f, 0.0f);
        ResetPoseFlag(weapon, "Keyblade motion set changed");  // its instance still names the old set's motion
    }
    KeepMotionInFiles(weapon + kMotionContextOffset, 0, "the copy's Keyblade");
    LogLine("form look: the copy's Keyblade: motions %.40s (were %.40s)", FileNameAt(target), FileNameAt(current));
}

// Takes a Keyblade's motion controller off the copy's child chain (copy controller +0xD8 head, +0xE0 tail, child +0xE8
// = next one's handle; exe+0x3C8E90 appends). Ending the weapon leaves it there, and every motion change on the copy
// walks the chain (exe+0x3C8CD0). False when it wasn't in the chain.
bool UnlinkFromCopy(std::uintptr_t copy, std::uintptr_t w) {
    // The next controller in the chain (+0xE8 holds its handle).
    auto following = [](std::uintptr_t ctl) {
        const std::uint32_t handle = Read<std::uint32_t>(ctl + 0xE8);
        return Fn<std::uintptr_t(__fastcall*)(std::uint32_t)>(kResolveHandle)(handle);
    };
    const std::uintptr_t parent = copy + kMotionContextOffset;
    const std::uintptr_t target = w + kMotionContextOffset;
    std::uintptr_t before = 0;
    std::uintptr_t cur = Read<std::uintptr_t>(parent + 0xD8);
    while (cur && cur != target) {
        before = cur;
        cur = following(cur);
    }
    if (!cur) return false;
    if (before) {
        *reinterpret_cast<std::uint32_t*>(before + 0xE8) = Read<std::uint32_t>(target + 0xE8);
    } else {
        *reinterpret_cast<std::uintptr_t*>(parent + 0xD8) = following(target);
    }
    if (Read<std::uintptr_t>(parent + 0xE0) == target) *reinterpret_cast<std::uintptr_t*>(parent + 0xE0) = before;
    *reinterpret_cast<std::uint32_t*>(target + 0xE8) = Fn<std::uint32_t(__fastcall*)(std::uintptr_t)>(0x4AD240)(0);
    return true;
}

// Our second Keyblade is no longer at copy+0xD68 (the game took it off the copy) but is still on the actor list until
// deleted. Hide it, leave it out of the draw and take its controller off the copy's: the game leaves it chained, and the
// next motion change after the free reads freed memory. With no motion file its teardown doesn't unlink it again.
void LeaveTakenBlade(std::uintptr_t copy, std::uintptr_t blade, std::uint32_t bladeHandle) {
    const kh2coop::blade_end::Facts facts = BladeFacts(blade, bladeHandle, copy);
    const bool stillThere = kh2coop::blade_end::SameBlade(facts) && Read<std::uintptr_t>(blade + kInstanceOffset);
    bool detached = false;
    std::uintptr_t motionContext = 0;  // set again for the end below (it releases the controller), then cleared
    if (stillThere) {
        SetLookShown(blade, false);
        *reinterpret_cast<unsigned*>(blade + 0x8C8) &= ~4u;
        detached = UnlinkFromCopy(copy, blade);
        RememberDyingBlade(blade);  // first, while +0x158 still names its motion file
        motionContext = Read<std::uintptr_t>(blade + kMotionContextOffset);
        if (detached) *reinterpret_cast<std::uintptr_t*>(blade + kMotionContextOffset) = 0;
    }
    LogLine("form look: the copy's second Keyblade %p isn't at copy+0xD68 any more: left alone%s%s",
        reinterpret_cast<void*>(blade), stillThere ? " (still on the actor list: hidden until the game deletes it)" : "",
        detached ? ", its controller taken off the copy's" : "");
    // The game never deletes such a Keyblade: it keeps updating while its files move and go, and crashes. So end it as we end
    // our own (FinishSecondKeyblade). Release a file only by a place a loaded file still has: a stale place crashes.
    if (!stillThere) return;
    // Only while the copy still owns it: its teardown (exe+0x3EF520) empties its owner's slot (+0xD60 + 8 x slot), another
    // actor's if that owns it. One the game already ended is only waiting for its delete.
    if (!kh2coop::blade_end::MayEnd(facts)) return;
    const std::uintptr_t handler = ByHandle(Read<std::uint32_t>(blade));
    const std::uintptr_t handlerTable = Read<std::uintptr_t>(handler);
    // The teardown empties the copy's slot 1, so what sits there now is put back afterwards (RestoreSecondBladeSlot).
    const std::uintptr_t slotNow = Read<std::uintptr_t>(copy + kWeaponOffsets[1]);
    if (slotNow && slotNow != blade) L().takenBladeSlotKeep = {copy, slotNow, blade, GetTickCount64() + 5000};
    HoldRemoteLooks();
    g_renderSkipsOwed = RenderSkipsPerHold();
    const int effectsStopped = StopEffectsOwnedBy(blade);
    for (std::uintptr_t slot = 0x920; slot <= 0x930; slot += 8) {
        const std::uintptr_t filePlace = Read<std::uintptr_t>(blade + slot);
        bool live = false;
        for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r && filePlace && !live; r = FollowResLink(r))
            live = Read<std::uintptr_t>(r + 0x58) == filePlace && Read<std::uint8_t>(r + 1) == 3;
        if (live) Fn<VoidOnPointer>(kReleaseFile)(filePlace);
        *reinterpret_cast<std::uintptr_t*>(blade + slot) = 0;
    }
    using EndFn = void(__fastcall*)(std::uintptr_t, std::uintptr_t);
    const EndFn endBlade = reinterpret_cast<EndFn>(Read<std::uintptr_t>(handlerTable + 0x38));
    const HoldBlade holdIdent = HoldIdent(blade);
    // the end releases the weapon's controller (exe+0x3B4700), so its motion file must be named again
    *reinterpret_cast<std::uintptr_t*>(blade + kMotionContextOffset) = motionContext;
    endBlade(handler, blade);
    HoldFilesFor(holdIdent);
    *reinterpret_cast<std::uintptr_t*>(blade + kMotionContextOffset) = 0;
    LogLine("form look: the taken-off Keyblade %p ended (%d of its effects stopped): the game deletes it now",
        reinterpret_cast<void*>(blade), effectsStopped);
}

// Ends the second Keyblade we built: its files are let go first, by their place while that is still right (the actor is
// freed later, when a file may have moved or gone), then the weapon class's end (handler +0x38, exe+0x3EF4D0).
void FinishSecondKeyblade(std::uintptr_t copy) {
    if (!L().extraBlade) return;
    PutBackOurSecondBlade();  // an ended one's teardown may have emptied our slot: not the game taking it
    const std::uintptr_t blade = L().extraBlade;
    const std::uint32_t bladeHandle = L().extraBladeHandle;
    L().extraBlade = 0;
    L().extraBladeHandle = 0;
    if (Read<std::uintptr_t>(copy + kWeaponOffsets[1]) != blade) {
        LeaveTakenBlade(copy, blade, bladeHandle);
        return;
    }
    // The slot may still name a block that was freed or is another actor's now: then touch none of it, only clear our slot.
    const kh2coop::blade_end::Facts facts = BladeFacts(blade, bladeHandle, copy);
    if (!kh2coop::blade_end::MayWriteBlade(facts)) {
        *reinterpret_cast<std::uintptr_t*>(copy + kWeaponOffsets[1]) = 0;
        LogLine("form look: the copy's second Keyblade %p is no longer the Keyblade we built (handle %#x resolves to %p): its slot "
            "was cleared, nothing of it touched", reinterpret_cast<void*>(blade), bladeHandle,
            reinterpret_cast<void*>(bladeHandle ? ByHandle(bladeHandle) : 0));
        return;
    }
    const bool releasePlaces = kh2coop::blade_end::ReleasePlaces(facts);
    // The renderer may still hold this frame's draw commands for the Keyblade (crash exe+0x1A50DD), so hide the remote
    // actors and leave this frame and the next undrawn, even if the copy is already held (a hold alone skips none then).
    HoldRemoteLooks();
    g_renderSkipsOwed = RenderSkipsPerHold();
    // Unlink from the copy's controller first: the weapon's end doesn't, and the copy's next motion change walks into it.
    if (!UnlinkFromCopy(copy, blade)) LogLine("form look: the second Keyblade's controller wasn't linked to the copy's");
    RememberDyingBlade(blade);
    const int effectsStopped = StopEffectsOwnedBy(blade);
    // Count and log only: how many of the three file places no loaded file (state 3) has. They are released anyway; the
    // exe+0x39DA10 guard skips a place no list entry has.
    int placesNotLive = 0, placesSeen = 0;
    for (std::uintptr_t slot = 0x920; slot <= 0x930; slot += 8) {
        const std::uintptr_t filePlace = Read<std::uintptr_t>(blade + slot);
        if (filePlace) {
            bool live = false;
            for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r && !live; r = FollowResLink(r))
                live = Read<std::uintptr_t>(r + 0x58) == filePlace && Read<std::uint8_t>(r + 1) == 3;
            ++placesSeen;
            if (!live) ++placesNotLive;
        }
        if (filePlace && releasePlaces) Fn<VoidOnPointer>(kReleaseFile)(filePlace);
        *reinterpret_cast<std::uintptr_t*>(blade + slot) = 0;
    }
    static unsigned s_finishes = 0, s_notLive = 0;
    ++s_finishes;
    s_notLive += static_cast<unsigned>(placesNotLive);
    if (placesNotLive > 0 || s_finishes <= 3)
        LogLine("form look: second Keyblade end: %d of %d file places are not loaded files any more (released anyway, the release guard "
            "decides); %u such places in %u ends (count only)", placesNotLive, placesSeen, s_notLive, s_finishes);
    const HoldBlade holdIdent = HoldIdent(blade);
    if (kh2coop::blade_end::MayEnd(facts)) {
        const std::uintptr_t handler = ByHandle(Read<std::uint32_t>(blade));
        using EndFn = void(__fastcall*)(std::uintptr_t, std::uintptr_t);
        const EndFn endBlade = reinterpret_cast<EndFn>(Read<std::uintptr_t>(Read<std::uintptr_t>(handler) + 0x38));
        endBlade(handler, blade);
    } else {
        LogLine("form look: the copy's second Keyblade %p is not ended by us (game-ended %d, owned by the copy %d, handler ok %d)",
            reinterpret_cast<void*>(blade), facts.endedFlag, facts.ownedByCopy, facts.handlerOk);
    }
    HoldFilesFor(holdIdent);  // the game deletes it later (the hold logs how late)
    // The actor's teardown (exe+0x3EF520) unlinks the controller again if it still has a motion file, walking off the list
    // we took it from (exe+0x3C8F7E): no file, no second unlink.
    *reinterpret_cast<std::uintptr_t*>(blade + kMotionContextOffset) = 0;
    *reinterpret_cast<std::uintptr_t*>(copy + kWeaponOffsets[1]) = 0;
    LogLine("form look: the copy's second Keyblade %p ended (%d of its effects stopped)", reinterpret_cast<void*>(blade),
        effectsStopped);
}

// The resource group the copy's body model file (+0x920) sits in; -1 when there is no model or no file holds it.
int BodyModelGroup(std::uintptr_t copy) {
    const std::uintptr_t bodyModel = Read<std::uintptr_t>(copy + 0x920);
    if (!bodyModel) return -1;
    for (std::uintptr_t res = Read<std::uintptr_t>(GameBase() + kFileListHead); res; res = FollowResLink(res)) {
        if (Read<std::uintptr_t>(res + 0x58) == bodyModel) return Read<int>(res + 0x48);
    }
    return -1;
}

// Valor, Master and Final hold a second Keyblade in weapon slot 1: build it with the game's constructor, using the form
// entry's weapon kind (the copy's own entry stays Sora's).
void PrepareSecondKeyblade(std::uintptr_t copy, std::uintptr_t entry) {
    // Slot 1 is taken by a weapon we did not make: nothing to do.
    if (Read<std::uintptr_t>(copy + kWeaponOffsets[1]) != 0) {
        LogLine("form look: the copy already has a second Keyblade (not ours): none built");
        return;
    }

    // A layout repair reuses the remembered Keyblade object: the player's item may have changed since and its files would
    // not be loaded. Otherwise ask for the current form Keyblade.
    const bool reuseLast = g_repairingLook && L().lastBlade;
    const std::uint32_t weaponObj = reuseLast ? L().lastBlade : BladeObject(copy, entry);
    if (!g_repairingLook) L().lastBlade = 0;
    if (!weaponObj) return;

    const std::uintptr_t weaponEntry = Fn<std::uintptr_t(__fastcall*)(std::uint32_t)>(kObjectEntry)(weaponObj);
    const int bodyGroup = BodyModelGroup(copy);
    if (!weaponEntry) {
        LogLine("form look: second Keyblade (object %#x): no object entry: not built", weaponObj);
        return;
    }

    // The weapon constructor takes model and set from the given group; if either is missing it reads a null pointer, which
    // is fatal (the handler overflows the fibre's small stack). So the group must hold both, loaded: try the body's group + 2
    // (where weapon 1 is requested), then any group with both (a file is listed once, maybe in our own Drive's group).
    const int preferred = (bodyGroup >= 0 && bodyGroup + 2 < 10000) ? bodyGroup + 2 : -1;
    const int group = BladeFilesGroup(weaponObj, preferred);
    if (group < 0) {
        LogLine("form look: second Keyblade (object %#x, %.32s): its files are not loaded in any group (the body's +2 is "
            "%d): none built", weaponObj, reinterpret_cast<const char*>(weaponEntry + 8), preferred);
        return;
    }
    if (group != preferred)
        LogLine("form look: second Keyblade (object %#x): its files are in group %d (not the body's +2, %d): built from there",
            weaponObj, group, preferred);

    const std::uintptr_t block = Fn<std::uintptr_t(__fastcall*)(std::uint64_t)>(kAlloc)(0xC10);
    if (!block) return;
    const std::uint16_t weaponKind = Read<std::uint16_t>(entry + 0x4E);
    using NewWeaponFn = std::uintptr_t(__fastcall*)(std::uintptr_t, std::uintptr_t, std::uintptr_t, int, int, int);
    const std::uintptr_t blade = Fn<NewWeaponFn>(kNewWeapon)(block, weaponEntry, copy, weaponKind, 1, group);
    if (!blade) return;

    *reinterpret_cast<std::uintptr_t*>(copy + kWeaponOffsets[1]) = blade;
    L().extraBlade = blade;
    L().extraBladeHandle = Fn<std::uint32_t(__fastcall*)(std::uintptr_t)>(0x4AD240)(blade);
    L().lastBlade = weaponObj;

    // Join the copy's motion controller: sync to the owner's, then start on the copy's current motion.
    const std::uintptr_t controller = blade + kMotionContextOffset;
    Fn<void(__fastcall*)(std::uintptr_t, std::uint32_t)>(kMotionSync)(controller, Read<std::uint32_t>(copy + 0x188));
    Fn<void(__fastcall*)(std::uintptr_t, int, float, float)>(kStartMotion)(controller, Read<int>(copy + 0x180), 0.0f,
                                                                           Read<float>(copy + 0x19C));

    LogLine("form look: the copy's second Keyblade %p built: object %#x, group %d, files %.40s | %.40s, motions %.40s",
        reinterpret_cast<void*>(blade), weaponObj, group, FileNameAt(Read<std::uintptr_t>(blade + 0x920)),
        FileNameAt(Read<std::uintptr_t>(blade + 0x928)), FileNameAt(Read<std::uintptr_t>(blade + kMotionContextOffset)));
}

// Stops the copy's effects that the game would have ended with the old body at a body swap; a fault is logged.
void FinishBodyEffects(std::uintptr_t copy) {
    __try {
        DuplicateBodyEffects(copy, true);
    } __except (TraceLookException(GetExceptionInformation(), "with the copy's effects")) {
    }
}

// Wisdom's shots. A form body runs its own script (model file BAR type 3; only the _MAGF (Wisdom) copy is given one;
// Valor, Master and Final have none) in a thread at actor+0x5B0 made with the body (exe+0x3B44D0); its motions' effect
// triggers signal it to fire. The copy keeps its own actor, so we give it that thread the way the game does and end it
// before the next look (stopping a root thread kills its children, exe+0x3E1410). The shots' hits are quiet here
// (motion_mirror.cpp): the shooter's game deals them.
constexpr std::uintptr_t kScriptThread = 0x5B0, kActionScript = 0x390;
constexpr std::uintptr_t kBarEntry = 0x3A6420;      // (file, type, index) -> its entry (+8 the program's handle), 0 none
constexpr std::uintptr_t kThreadNew = 0x3E1730;     // (program, actor) -> root thread
constexpr std::uintptr_t kThreadKey = 0x3E1840;     // (thread, key, args, count, 0): runs the program's key handler
constexpr std::uintptr_t kThreadSignal = 0x3E1790;  // (thread, signal, args)
constexpr std::uintptr_t kThreadStop = 0x3E1410, kThreadFree = 0x3E1510;  // (thread)
constexpr std::uintptr_t kActionEnd = 0x3CAEC0;     // (actor + 0x390): ends the actor's action script
constexpr std::uintptr_t kHandleOf = 0x4AD240;      // (pointer) -> its handle
// One script per copy wearing a look. It must be per copy: with one shared record a second copy's script replaced the
// first, whose thread was then never ended and ran on with its form's files gone.
struct FormThread {
    std::uintptr_t thread = 0, actor = 0;
    bool direct = false;  // thread+0 was the program pointer at creation: only then is it re-resolved
};
FormThread g_formThreads[kPartyPlayerCount];

FormThread* FormThreadOf(std::uintptr_t copy) {
    for (FormThread& t : g_formThreads)
        if (t.thread && t.actor == copy) return &t;
    return nullptr;
}
int g_formScripts = 0;

// Is `thread` a copy's form thread? Its copy must still hold it at +0x5B0, so a reused address does not count.
bool IsFormThreadAddress(std::uintptr_t thread) {
    if (!thread) return false;
    for (const FormThread& t : g_formThreads)
        if (t.thread == thread && ReadableRange(t.actor + kScriptThread, 8) && Read<std::uintptr_t>(t.actor + kScriptThread) == thread)
            return true;
    return false;
}
// A record is live only while its copy is on the actor list and still holds the thread at +0x5B0: a room change frees
// both without FormScriptOff, and a freed thread must not be read or written.
bool FormThreadLive(const FormThread& t) {
    return t.thread && InActorList(t.actor) && ReadableRange(t.actor + kScriptThread, 8) &&
           Read<std::uintptr_t>(t.actor + kScriptThread) == t.thread && ReadableRange(t.thread, 0x68);
}
void FormThreadAddresses(std::uintptr_t (&out)[kPartyPlayerCount]) {
    for (unsigned i = 0; i < kPartyPlayerCount; ++i) out[i] = FormThreadLive(g_formThreads[i]) ? g_formThreads[i].thread : 0;
}

// When a worn _MAGF model file moves, logs each live form thread: whether its script lay in the file and was noted. A
// thread not noted whose script still points at the old place is a miss.
void LogFormThreadsAtMove(std::uintptr_t entry, std::uintptr_t oldPlace, std::uint64_t size, const AiNoteCtx& notes) {
    static unsigned logged = 0;
    const char* name = reinterpret_cast<const char*>(entry + 4);
    if (!std::strstr(name, "_MAGF") || !std::strstr(name, ".mdlx") || !IsWornEntry(entry)) return;
    for (const FormThread& t : g_formThreads) {
        if (!FormThreadLive(t)) continue;
        const std::uintptr_t script = Read<std::uintptr_t>(t.thread);
        bool noted = false;
        for (unsigned i = 0; i < notes.count; ++i) noted = noted || notes.moves[i].thread == t.thread;
        const bool inFile = noted || ai_follow::InRange(script, oldPlace, size);
        if (logged++ < 40 || (inFile && !noted))
            LogLine("form look: %.40s moves: the copy's form thread %p flags %#x script now %p in the file %d, noted %d, faulted %d, "
                "budget-skipped %u (#%u)", name, reinterpret_cast<void*>(t.thread),
                Read<std::uint32_t>(t.thread + kAiFlags), reinterpret_cast<void*>(script), inFile ? 1 : 0, noted ? 1 : 0,
                notes.faulted ? 1 : 0, notes.budgetSpent, logged);
    }
}

void FormScriptOff(std::uintptr_t copy) {
    FormThread* slot = FormThreadOf(copy);
    if (!slot) return;
    const std::uintptr_t th = slot->thread;
    *slot = FormThread{};
    // The copy was rebuilt (a room change's teardown, exe+0x3B45C0, freed its thread) or something else owns +0x5B0.
    if (Read<std::uintptr_t>(copy + kScriptThread) != th) {
        LogLine("form look: the copy's form script (thread %p) went with the copy it ran on: nothing to end",
            reinterpret_cast<void*>(th));
        return;
    }
    __try {
        Fn<void(__fastcall*)(std::uintptr_t)>(kActionEnd)(copy + kActionScript);
        Fn<void(__fastcall*)(std::uintptr_t)>(kThreadStop)(th);
        Fn<void(__fastcall*)(std::uintptr_t)>(kThreadFree)(th);
        *reinterpret_cast<std::uintptr_t*>(copy + kScriptThread) = 0;
    } __except (TraceLookException(GetExceptionInformation(), "ending the copy's form script")) {
    }
}

bool AiThreadInRootList(std::uintptr_t thread) {
    for (std::uintptr_t node = Read<std::uintptr_t>(GameBase() + kMagicList), steps = 0;
         node && steps < 256 && ReadableRange(node, 0x10); ++steps, node = ByHandle(Read<std::uint32_t>(node + 0xC)))
        if (ByHandle(Read<std::uint32_t>(node)) == thread) return true;
    return false;
}

// Ends an AI thread by flag only, as the game's run step does when a program finishes: flag 2 set, the owner's thread
// count dropped once (only if the flag was clear), exit label cleared so the teardown (exe+0x3E1410) won't run it from
// the stale script. The game then stops and frees it exactly once.
void FlagEndAiThread(std::uintptr_t thread) {
    static unsigned logged = 0, ownerSeen[3]{};
    __try {
        const std::uintptr_t owner = Read<std::uintptr_t>(thread + kAiOwner);
        const unsigned flags = Read<std::uint32_t>(thread + kAiFlags);
        const unsigned exitLabel = Read<std::uint32_t>(thread + 0x40);
        const std::uintptr_t firstChild = Read<std::uintptr_t>(thread + kAiFirstChild);
        const bool root = AiThreadInRootList(thread);
        const int kind = owner && owner == Read<std::uintptr_t>(GameBase() + kPlayer) ? 0 : (owner && FormThreadOf(owner) ? 1 : 2);
        ++ownerSeen[kind];
        if (!(flags & 2)) {
            if (owner && ReadableRange(owner + 0x5B8, 4)) --*reinterpret_cast<std::int32_t*>(owner + 0x5B8);
            *reinterpret_cast<std::uint32_t*>(thread + kAiFlags) = flags | 2;
        }
        *reinterpret_cast<std::uint32_t*>(thread + 0x40) = 0;
        // An own-player thread is a finding (our player's actions are ours): always log it.
        if (kind == 0 || ownerSeen[kind] <= 8 || logged++ < 32)
            LogLine("form look: AI thread %p owner %p (%s) flags %#x exit label %#x root %d first child %p: flagged ended, "
                    "the game's reaper stops it once (own %u, copy %u, other %u)",
                reinterpret_cast<void*>(thread), reinterpret_cast<void*>(owner),
                kind == 0 ? "OUR PLAYER" : (kind == 1 ? "a copy" : "other"), flags, exitLabel, root ? 1 : 0,
                reinterpret_cast<void*>(firstChild), ownerSeen[0], ownerSeen[1], ownerSeen[2]);
    } __except (TraceLookException(GetExceptionInformation(), "flag-ending an AI thread")) {
    }
}

// Ends an AI thread whose script file was read again. A copy's form thread ends through FormScriptOff (nothing else reaps
// it); any other is only flagged, so the game frees it once. Calling the game's Stop is not safe: it frees +0x28/+0x30
// every call and runs the exit label (+0x40) on the stale script.
void StopAiThread(std::uintptr_t thread) {
    __try {
        const std::uintptr_t owner = Read<std::uintptr_t>(thread + kAiOwner);
        const bool ownsIt = owner && ReadableRange(owner, kScriptThread + 8) && Read<std::uintptr_t>(owner + kScriptThread) == thread;
        if (ownsIt && FormThreadOf(owner)) {
            // Clear the exit label: the game's Stop would run it through the stale script.
            *reinterpret_cast<std::uint32_t*>(thread + 0x40) = 0;
            FormScriptOff(owner);
            return;
        }
        FlagEndAiThread(thread);
    } __except (TraceLookException(GetExceptionInformation(), "ending an AI thread")) {
    }
}

void FormScriptOn(std::uintptr_t copy, std::uintptr_t entry) {
    const char* name = FileNameOfEntry(entry);
    if (!std::strstr(name, "_MAGF")) return;
    if (Read<std::uintptr_t>(copy + kScriptThread)) return;  // it has one already (not ours to replace)
    __try {
        const std::uintptr_t file = Read<std::uintptr_t>(copy + 0x920);
        const std::uintptr_t script =
            file ? Fn<std::uintptr_t(__fastcall*)(std::uintptr_t, std::uint32_t, std::int32_t)>(kBarEntry)(file, 3, 0) : 0;
        const std::uintptr_t program =
            script ? Fn<std::uintptr_t(__fastcall*)(std::uint32_t)>(kResolveHandle)(Read<std::uint32_t>(script + 8)) : 0;
        if (!program) {
            LogLine("form look: %.32s has no script in its model file: the copy runs none", name);
            return;
        }
        const std::uintptr_t th = Fn<std::uintptr_t(__fastcall*)(std::uintptr_t, std::uintptr_t)>(kThreadNew)(program, copy);
        if (!th) return;
        *reinterpret_cast<std::uintptr_t*>(copy + kScriptThread) = th;
        std::uint32_t args[2] = {Fn<std::uint32_t(__fastcall*)(std::uintptr_t)>(kHandleOf)(copy), 0x52444140u};  // '@ADR'
        Fn<void(__fastcall*)(std::uintptr_t, std::uint32_t, std::uint32_t*, std::uint32_t, std::uint32_t)>(kThreadKey)(
            th, 0, args, 1, 0);
        Fn<void(__fastcall*)(std::uintptr_t, std::uint32_t, std::uintptr_t)>(kThreadSignal)(th, 1, 0);
        FormThread* slot = FormThreadOf(copy);
        // A slot whose copy went with a room change (its thread freed; the rebuilt copy may be elsewhere) is free again,
        // otherwise the next script runs unrecorded and is never ended.
        for (FormThread& t : g_formThreads)
            if (t.thread && &t != slot && (!InActorList(t.actor) || Read<std::uintptr_t>(t.actor + kScriptThread) != t.thread))
                t = FormThread{};
        for (FormThread& t : g_formThreads)
            if (!slot && !t.thread) slot = &t;
        if (!slot) LogLine("form look: no free slot for the copy's form script (thread %p): it ends with the copy",
            reinterpret_cast<void*>(th));
        const bool direct = Read<std::uintptr_t>(th) == program;
        if (slot) *slot = FormThread{th, copy, direct};
        if (g_formScripts++ < 20)
            LogLine("form look: the copy runs %.32s's script (thread %p, flags %#x, program %p, thread+0 %s): its shots fire on the copy",
                name, reinterpret_cast<void*>(th), Read<std::uint32_t>(th + kAiFlags), reinterpret_cast<void*>(program),
                direct ? "is it" : "is NOT it: not re-resolved after a layout");
    } __except (TraceLookException(GetExceptionInformation(), "starting the copy's form script")) {
    }
}

// After a layout, each copy's form thread takes its program again from the copy's model file, written only if it lies
// inside that file and differs. Called once the look's own pointers are repaired.
void ReResolveFormThreads(const char* why) {
    static unsigned fixedLogged = 0, refusedLogged = 0, lastMoves = ~0u, lastLayouts = ~0u;
    if (lastMoves == g_moveCount && lastLayouts == g_layoutCount) return;  // nothing moved since the last pass
    bool refused = false;
    for (FormThread& t : g_formThreads) {
        if (!t.thread || !t.direct) continue;
        __try {
            if (!FormThreadLive(t)) continue;
            const std::uintptr_t file = Read<std::uintptr_t>(t.actor + 0x920);
            if (!file) continue;
            std::uint64_t size = 0;
            for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r; r = FollowResLink(r))
                if (Read<std::uintptr_t>(r + 0x58) == file) { size = Read<std::uint64_t>(r + 0x50); break; }
            const std::uintptr_t script =
                Fn<std::uintptr_t(__fastcall*)(std::uintptr_t, std::uint32_t, std::int32_t)>(kBarEntry)(file, 3, 0);
            const std::uintptr_t program =
                script ? Fn<std::uintptr_t(__fastcall*)(std::uint32_t)>(kResolveHandle)(Read<std::uint32_t>(script + 8)) : 0;
            const std::uintptr_t now = Read<std::uintptr_t>(t.thread);
            switch (ai_follow::ReresolveVerdict(now, program, file, size)) {
            case ai_follow::Reresolve::Write:
                *reinterpret_cast<std::uintptr_t*>(t.thread) = program;
                if (fixedLogged++ < 32)
                    LogLine("form look: the copy's form script program re-resolved after %s: thread %p flags %#x %p -> %p "
                        "(#%u)", why, reinterpret_cast<void*>(t.thread), Read<std::uint32_t>(t.thread + kAiFlags),
                        reinterpret_cast<void*>(now), reinterpret_cast<void*>(program), fixedLogged);
                break;
            case ai_follow::Reresolve::Refuse:
                refused = true;
                if (refusedLogged++ < 16)
                    LogLine("form look: the copy's form script program could not be re-resolved after %s: thread %p holds %p, "
                        "lookup gave %p, model file %p (%llu bytes) (#%u)", why, reinterpret_cast<void*>(t.thread),
                        reinterpret_cast<void*>(now), reinterpret_cast<void*>(program), reinterpret_cast<void*>(file),
                        static_cast<unsigned long long>(size), refusedLogged);
                break;
            case ai_follow::Reresolve::Same: break;
            }
        } __except (TraceLookException(GetExceptionInformation(), "re-resolving the copy's form script")) {
            refused = true;
        }
    }
    if (!refused) {  // a refused pass is tried again at the next completed layout step
        lastMoves = g_moveCount;
        lastLayouts = g_layoutCount;
    }
}

// The copy's effect instance (actor +0x80, 0x30 bytes, in the list exe+0xB63608: +0 the PAX its effect triggers start
// from). A player's Drive makes a new actor with the new model's PAX, but the copy keeps its actor, so a form's moves
// showed no effects. With the look, the instance takes its PAX in the game's order: stop, unlink, zero, fill and link.
constexpr std::uintptr_t kActorEffects = 0x80;
constexpr std::uint32_t kBarPax = 0x12;
constexpr std::uintptr_t kFxStopAll = 0x2C6490, kFxUnlink = 0x2C5730, kFxZero = 0x2C4050, kFxFill = 0x2C6320;
int g_formFxLogs = 0;

// The PAX of a body's effects file (.a.us, actor +0x928, BAR entry 0x12), 0 when it has none.
std::uintptr_t BodyFilePax(std::uintptr_t file) {
    if (!file) return 0;
    const std::uintptr_t entry = Fn<std::uintptr_t(__fastcall*)(std::uintptr_t, std::uint32_t, std::int32_t)>(kBarEntry)(file, kBarPax, 0);
    return entry ? Fn<std::uintptr_t(__fastcall*)(std::uint32_t)>(kResolveHandle)(Read<std::uint32_t>(entry + 8)) : 0;
}

// Gives the copy's effect instance the PAX of the look it wears now (.a.us at copy+0x928; model +0x920, motions +0x930).
void PointCopyEffectsAtLook(std::uintptr_t copy, const char* name) {
    __try {
        const std::uintptr_t pax = BodyFilePax(Read<std::uintptr_t>(copy + 0x928));
        const std::uintptr_t inst = copy + kActorEffects;
        const std::uintptr_t had = Read<std::uintptr_t>(inst);
        if (!pax) {
            if (g_formFxLogs++ < 20) LogLine("form look: %.32s has no effects file (PAX): the copy keeps its own", name);
            return;
        }
        if (pax == had) return;
        Fn<void(__fastcall*)(std::uintptr_t)>(kFxStopAll)(inst);
        Fn<void(__fastcall*)(std::uintptr_t)>(kFxUnlink)(inst);
        Fn<void(__fastcall*)(std::uintptr_t)>(kFxZero)(inst);
        Fn<void(__fastcall*)(std::uintptr_t, std::uintptr_t, std::int32_t)>(kFxFill)(inst, pax, 0);
        if (g_formFxLogs++ < 20)
            LogLine("form look: the copy's effects now come from %.32s's PAX %p (were %p): its own moves' effects play",
                name, reinterpret_cast<void*>(pax), reinterpret_cast<void*>(had));
    } __except (TraceLookException(GetExceptionInformation(), "pointing the copy's effects at its look")) {
    }
}

// What a body swap leaves behind: the instance that was on the copy, the new one and the texture bound to it.
struct BodySwap {
    bool noRoom = false;  // nothing made: no room in the model heap
    std::uintptr_t oldInstance = 0, instance = 0, texture = 0;
};

// Fills the copy's set from the object's entry, makes a render instance of its model and puts it, its texture and the
// shadow step on the copy. False (already logged) when there is no model or no instance.
bool SwapBodyModel(std::uintptr_t copy, std::uint32_t obj, std::uintptr_t entry, BodySwap& swap) {
    using PtrQuery = std::uintptr_t(__fastcall*)(std::uintptr_t);
    const std::uintptr_t set = copy + kSetOffset;
    swap.oldInstance = Read<std::uintptr_t>(copy + kInstanceOffset);
    swap.noRoom = false;
    // The set takes the new object first; if no instance follows it goes back, so the copy is never half on the new look.
    const std::uint32_t oldObj = Read<std::uint32_t>(copy + kSetObjectOffset);
    const std::uintptr_t oldEntry = oldObj ? Fn<std::uintptr_t(__fastcall*)(std::uint32_t)>(kObjectEntry)(oldObj) : 0;
    std::uintptr_t model = 0;
    MakeResult made = MakeResult::Made;
    bool rollbackFailed = false;
    int refills = 0;
    auto refill = [&](std::uint32_t o, std::uintptr_t e) {
        if (++refills == 1) {  // first call: the new object; a second one puts the old one back
            Fn<void(__fastcall*)(std::uintptr_t, std::uint32_t, std::uintptr_t)>(kRefillSet)(set, o, e);
            return;
        }
        bool ok = false;
        GuardedBody("putting the copy's set back after a failed look swap", [&] {
            Fn<void(__fastcall*)(std::uintptr_t, std::uint32_t, std::uintptr_t)>(kRefillSet)(set, o, e);
            ok = true;
        });
        rollbackFailed = !ok;
    };
    const auto step = kh2coop::model_heap::SwapWithRollback<std::uintptr_t>(oldObj && oldEntry ? oldObj : 0, oldEntry, obj, entry, refill,
        [&] {
            model = Fn<PtrQuery>(kSetToModel)(set);
            if (!model) {
                LogLine("form look: object %#x: no model in its files", obj);
                return kh2coop::model_heap::SwapStep::Failed;
            }
            swap.instance = MakeInstanceGuarded(model, "look swap", made);
            if (made == MakeResult::NoRoom) return kh2coop::model_heap::SwapStep::NoRoom;
            if (!swap.instance) {
                if (made == MakeResult::Made) LogLine("form look: object %#x: the model made no instance", obj);
                return kh2coop::model_heap::SwapStep::Failed;
            }
            return kh2coop::model_heap::SwapStep::Done;
        });
    if (step != kh2coop::model_heap::SwapStep::Done) {
        swap.noRoom = step == kh2coop::model_heap::SwapStep::NoRoom;
        const bool restored = oldObj && oldEntry && !rollbackFailed;
        if (!restored) g_unsureSwapCopy = copy;  // not put back: the 'already wearing it' shortcut must not trust the set
        LogLine("form look: object %#x was not put on the copy (%s): its set %s object %#x", obj,
            swap.noRoom ? "no room in the model heap" : made == MakeResult::Faulted ? "the make faulted" : "no model or instance",
            restored ? "went back to" : "could NOT be put back to", oldObj);
        return false;
    }
    if (g_unsureSwapCopy == copy) g_unsureSwapCopy = 0;
    *reinterpret_cast<std::uintptr_t*>(copy + kModelOffset) = model;
    *reinterpret_cast<std::uintptr_t*>(copy + kInstanceOffset) = swap.instance;
    if (swap.oldInstance != swap.instance) DeferFreeInstance(swap.oldInstance, g_layoutMoves);

    // The texture, when the set has one.
    swap.texture = Fn<PtrQuery>(kSetToTexture)(set);
    if (swap.texture) {
        Fn<void(__fastcall*)(std::uintptr_t, std::uintptr_t)>(kBindInstanceTexture)(swap.instance, swap.texture);
        *reinterpret_cast<std::uintptr_t*>(copy + kTextureOffset) = swap.texture;
        *reinterpret_cast<std::uint32_t*>(copy + kFlagsOffset9B8) |= 2;
    }
    Fn<VoidOnPointer>(kFinishInstance)(swap.instance);
    Fn<VoidOnPointer>(kShadowLodStep)(copy);
    return true;
}

// A look failed: log it and, if the copy is back on its base look, arm a re-ask (1 s, 2 s, 4 s, at most 3 per form
// change; RequestLookFromPose takes it when due).
void NoteLookFailure(kh2coop::LookOutcome outcome, std::uint32_t obj, std::uintptr_t copy) {
    NoteLookOutcome(outcome, obj);
    if (obj == L().baseObject) return;
    const std::uint32_t worn = Read<std::uint32_t>(copy + kSetObjectOffset);
    const bool onBase = worn == L().baseObject || worn == LookFor(L().baseObject, copy);
    const kh2coop::ReaskVerdict verdict = kh2coop::ReaskNoteFailure(L().reask, obj, onBase, GetTickCount64());
    if (verdict == kh2coop::ReaskVerdict::Armed)
        LogLine("form look: object %#x: will be asked for again in %llu ms (try %d of %d)", obj,
            kh2coop::kReaskBackoffMs[L().reask.tries - 1], L().reask.tries, kh2coop::kReaskMaxTries);
    else if (verdict == kh2coop::ReaskVerdict::GaveUp)
        LogLine("form look: object %#x: asked again %d times, giving up until the peer's form changes", obj, kh2coop::kReaskMaxTries);
    else if (verdict == kh2coop::ReaskVerdict::NotOnBase)
        LogLine("form look: object %#x: the copy is not back on its base look (object %#x): not asked again", obj, worn);
}

// Puts the Drive Form look `obj` on the copy. True when finished (changed, nothing to do, or given up), false to retry
// next frame while files load. `repeat`: the same look again after its files moved.
bool ApplyWornLook(std::uint32_t obj, bool repeat = false) {
    const std::uintptr_t copy = FormTarget();
    if (!copy) return true;
    RegisterCopyForLook(copy);
    if (kh2coop::model_heap::ShortcutAllowed(Read<std::uint32_t>(copy + kSetObjectOffset), obj, repeat, g_unsureSwapCopy == copy))
        return true;  // already wearing it

    const std::uintptr_t entry = obj ? Fn<std::uintptr_t(__fastcall*)(std::uint32_t)>(kObjectEntry)(obj) : 0;
    if (!entry) {
        LogLine("form look: object %#x has no object entry", obj);
        NoteLookFailure(kh2coop::LookOutcome::NoEntry, obj, copy);
        return true;
    }

    // The files come first: 'a'sked means still on their way (retry), 'f'ailed means give up.
    const char filesStatus = RequireLookFiles(obj, entry)[0];
    if (filesStatus == 'a') return false;
    if (filesStatus == 'f') {
        NoteLookFailure(kh2coop::LookOutcome::FilesTimedOut, obj, copy);
        return true;
    }
    if (L().waitsForBody && !repeat && FormIndexOf(obj) != 0) return false;  // asked for early: until the peer's own body changes

    // Drop the old body's extras before its files are let go: its second Keyblade and, unless this is a repeat, its script.
    FinishSecondKeyblade(copy);
    if (!repeat) FormScriptOff(copy);

    BodySwap swap;
    if (!SwapBodyModel(copy, obj, entry, swap)) {
        NoteLookFailure(kh2coop::LookOutcome::SwapFailed, obj, copy);
        // No room for the BASE look (a shuffle sends the copy there first): the caller tries again. A Drive look is re-asked by
        // NoteLookFailure.
        return !(swap.noRoom && obj == L().baseObject);
    }
    PointCopyEffectsAtLook(copy, FileNameOfEntry(entry));

    // Weapon motions come before the body's motion restarts, since that restarts the Keyblade through the linked controller.
    const std::uintptr_t motions = Read<std::uintptr_t>(copy + kSetMotionsOffset);
    if (motions) *reinterpret_cast<std::uintptr_t*>(copy + kMotionContextOffset) = motions;
    ApplyWeaponMotionSet(copy, obj);
    if (obj != L().baseObject) PrepareSecondKeyblade(copy, entry);
    ProxySetMotion(copy, 0);
    ProxyMotionAgain();
    if (L().target && L().target == copy && L().targetMotion) {
        const int peerMotion = static_cast<int>(L().targetMotion);
        if (ProxyHasMotion(copy, peerMotion)) ProxySetMotion(copy, peerMotion);
    }
    KeepMotionInFiles(copy + kMotionContextOffset, Read<int>(copy + 0x180), "the copy's body");

    L().shownObject = obj;
    NoteWornLook(copy);
    if (!repeat) {
        // A changed Sora gets new Keyblades in his own game, and one that appears flashes. The copy keeps its first one, so it
        // flashes here; not when the look only comes and goes for a shuffle of the files.
        const std::uintptr_t keyblade = HoldsWeaponSlots(copy) ? Read<std::uintptr_t>(copy + kWeaponOffsets[0]) : 0;
        if (keyblade && !L().plainSince && !g_deferLetGo) {
            HeldLookActor* held = nullptr;
            for (unsigned i = 0; i < g_heldLookCount; ++i)
                if (g_heldLook[i].actor == keyblade) held = &g_heldLook[i];
            if (held) held->flash = true;  // hidden while files move: once it is back
            else if (!(Read<std::uint32_t>(keyblade + 0x124) & 0x700))
                Fn<void(__fastcall*)(std::uintptr_t)>(::kh2coop::offsets::kWeaponFlash)(keyblade);
        }
        if (obj != L().baseObject) {  // a Drive look shown
            kh2coop::ReaskShown(L().reask);
            NoteLookOutcome(kh2coop::LookOutcome::Shown, obj);
            if (L().plainSince) {  // the copy was plain since its release for a shuffle
                const std::uint64_t gap = drop_release::PlainGapMs(L().plainSince, GetTickCount64());
                L().plainSince = 0;
                ++g_dropGaps;
                g_dropGapTotalMs += gap;
                if (gap > g_dropGapMaxMs) g_dropGapMaxMs = gap;
                LogLine("form look:%s plain-look gap: %llu ms from the release for a shuffle until object %#x is shown again "
                    "(%u gaps, mean %llu ms, max %llu ms)%s", LookTag(), static_cast<unsigned long long>(gap), obj,
                    g_dropGaps, g_dropGapTotalMs / g_dropGaps, g_dropGapMaxMs, drop_release::GapIsLong(gap) ? " LONG" : "");
            }
        }
        FinishBodyEffects(copy);
        ++(L().target && copy == L().target ? g_targetLookChanges[CurLookIndex() & 1] : g_lookChanges);
        L().lookCopy = copy;
        L().effectListAt = GetTickCount64() + 1500;
        if (obj != L().baseObject) FormScriptOn(copy, entry);
    }

    LogLine("form look:%s the copy (exe+0x%llX) %s object %#x (form %d, %.32s): instance %p (was %p), texture %p, motions %p",
        LookTag(), static_cast<unsigned long long>(copy - GameBase()), repeat ? "looks again (files moved) like" : "now looks like",
        obj, FormIndexOf(obj), FileNameOfEntry(entry), reinterpret_cast<void*>(swap.instance),
        reinterpret_cast<void*>(swap.oldInstance), reinterpret_cast<void*>(swap.texture),
        reinterpret_cast<void*>(motions));

    // Looks we hold files for that are no longer wanted are dropped.
    if (kh2coop::look_slot::DeferLetGo(g_deferLetGo, true)) {  // ReleaseForShuffle lets go after every look has swapped
        g_letGoDeferred = true;
        return true;
    }
    for (int slot = 0; slot < 2; ++slot) {
        if (!SlotWanted(slot)) ClearLookSlot(slot);
    }
    return true;
}

// Equipment swaps delete a resource group regardless of file users, and the copy's Keyblade may use it. Hide only its
// live files from the native delete, then restore their group before any layout. Later swaps free obsolete ones; room
// teardown frees the rest.
bool ResourceContains(std::uintptr_t resource,std::uintptr_t pointer) {
    auto start=Read<std::uintptr_t>(resource+0x58);
    auto size=Read<std::uintptr_t>(resource+0x50);
    return start && pointer>=start && pointer-start<size;
}
// Motion controller (actor + kMotionContextOffset): +0 motion set, +8 second set, +0x18 current motion, +0x20 its event
// table; the last two point inside the motion's file.
constexpr std::uintptr_t kControllerSet2 = kMotionContextOffset + 8, kControllerMotion = kMotionContextOffset + 0x18,
                         kControllerEvents = kMotionContextOffset + 0x20;
bool WeaponUsesResource(std::uintptr_t weapon,std::uintptr_t resource) {
    if(!weapon) return false;
    constexpr std::uintptr_t fields[]{0x920,0x928,0x930,kMotionContextOffset,kControllerSet2,kControllerMotion,
                                      kControllerEvents};
    for(auto field:fields) {
        auto place=Read<std::uintptr_t>(weapon+field);
        if(ResourceContains(resource,place)) return true;
    }
    return false;
}

bool RemoteActorUsesResource(std::uintptr_t actor, std::uintptr_t resource) {
    if (!actor) return false;
    if (WeaponUsesResource(actor, resource)) return true;
    constexpr std::uintptr_t actorFields[]{0x920, 0x928, 0x930, kMotionContextOffset, kControllerSet2, kControllerMotion,
                                           kControllerEvents, kInstanceOffset, kModelOffset, kTextureOffset, 0xA88};
    for (auto field : actorFields)
        if (ResourceContains(resource, Read<std::uintptr_t>(actor + field))) return true;
    // HoldersOfFile asks every actor, but only a body's +0xD60/+0xD68 are weapons. Weapon actors are answered above.
    if (!HoldsWeaponSlots(actor)) return false;
    for (unsigned slot = 0; slot < 2; ++slot) {
        const std::uintptr_t weapon = Read<std::uintptr_t>(actor + kWeaponOffsets[slot]);
        if (kh2coop::file_release::HolderReadable(weapon, ReadableRange) && WeaponUsesResource(weapon, resource)) return true;
    }
    return false;
}

// The game's weapon swap exe+0x3D59C0(?, character, slot, ?), which lets go of the old Keyblade's file group.
constexpr std::uintptr_t kWeaponSwap = 0x3D59C0;
constexpr std::uint8_t kWeaponSwapBytes[]{0x44, 0x89, 0x4C, 0x24, 0x20, 0x48, 0x89, 0x4C,
                                          0x24, 0x08, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41};
using PFN_WeaponSwap = std::uint64_t(__fastcall*)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);
PFN_WeaponSwap g_realWeaponSwap = nullptr;

// A live Keyblade change from the pause menu with co-op on crashes: the freed files shift the ones after them and stale
// pointers remain. Only the weapon actor rebuild is skipped (the menu still changes the equipment), so the new Keyblade
// shows from the next room load. KH2COOP_DEFER_MENU_SWAP=0 runs the swap as the game does.
std::uint64_t g_keybladeNoticeAt = 0;  // a deferred Keyblade change waits to be told (0 = nothing to tell)
std::uint64_t __fastcall HookWeaponSwap(std::uint64_t a, std::uint64_t b, std::uint64_t c, std::uint64_t d) {
    static const bool defer = SettingInt("KH2COOP_DEFER_MENU_SWAP", 1) != 0;
    static unsigned logged = 0;
    const bool menuOpen = Read<std::uint8_t>(GameBase() + 0x7435D0) != 0xFF;  // the menu id; 0xFF = none
    // Also alone with a look other than Sora's: a live swap crashes there too.
    if (defer && menuOpen && (CoopOn() || CharacterSkinOwnLook() != 0)) {
        // Told in the game's own item window once the menu is closed (FormSkinSpawnStep), else the overlay notice.
        if (!g_keybladeNoticeAt) g_keybladeNoticeAt = GetTickCount64();
        if (logged++ < 5)
            LogLine("form look: Keyblade change from the pause menu (%#llx, %#llx, %#llx, %#llx): the weapon is rebuilt "
                "at the next room load (a live swap crashes with co-op copies in the room)",
                static_cast<unsigned long long>(a), static_cast<unsigned long long>(b),
                static_cast<unsigned long long>(c), static_cast<unsigned long long>(d));
        return 0;
    }
    return g_realWeaponSwap(a, b, c, d);
}

void __fastcall HookDeleteWeaponGroup(int group) {
    auto copy=FirstLookCopy();
    if(copy)SnapshotWeaponPointers(copy);
    // Also preserve the normal motions cached for Revert while form motions
    // override the active controller. Two weapons' four pointers plus one cache.
    std::uintptr_t retained[27]{};
    int restoreGroups[27]{};
    int n=0;
    std::uint64_t driveUsed=0,moveBytes=0;
    for(auto r=Read<std::uintptr_t>(GameBase()+kFileListHead);r;r=FollowResLink(r))
        if(Read<int>(r+0x48)>=5000 && Read<int>(r+0x48)<5100)driveUsed+=Read<std::uint64_t>(r+0x50);
    const auto actual=Read<std::uintptr_t>(GameBase()+kPlayer);
    const std::uintptr_t replacing[2]={actual?Read<std::uintptr_t>(actual+kWeaponOffsets[0]):0,
                                      actual?Read<std::uintptr_t>(actual+kWeaponOffsets[1]):0};
    std::uintptr_t remoteActors[kPartyPlayerCount - 1]{};
    if (PartyPlayersEnabled()) {
        remoteActors[0] = PartyPlayerForPeer(PartyPlayersCanonicalPeer());
        for (unsigned i = 0; i < PartyPlayersExtraCount() && i + 1 < kPartyPlayerCount - 1; ++i)
            remoteActors[i + 1] = PartyPlayerForPeer(PartyPlayersExtraPeer(i));
    }
    if(copy) for(auto r=Read<std::uintptr_t>(GameBase()+kFileListHead);r;r=FollowResLink(r)) {
        if(Read<int>(r+0x48)!=group) continue;
        bool needed = WeaponUsesResource(Read<std::uintptr_t>(copy+kWeaponOffsets[0]),r) ||
           WeaponUsesResource(Read<std::uintptr_t>(copy+kWeaponOffsets[1]),r) ||
           (copy==L().knownCopy && ResourceContains(r,L().baseWeaponMotions));
        for (auto remote : remoteActors) needed = needed || (remote && RemoteActorUsesResource(remote, r));
        if (!needed) {  // files of any live look's copy, its Keyblades and cached base motions
            EachLook([&](int) {
                const auto lookCopy = FormTarget();
                if (!needed && lookCopy && CopyKeepsAcrossDrop(lookCopy, r)) needed = true;
            });
        }
        if (needed) {
            bool already = false;
            for (int i = 0; i < n; ++i) already = already || retained[i] == r;
            if (already) continue;
            if(n==27)break;
            retained[n]=r;restoreGroups[n]=group;
            // The shared motion set stays in its native area. Copy-only files with no native user move to the reserved co-op/Drive
            // area: left in 2301 they grow the player area and move companions' files under cached pointers.
            const char* name=reinterpret_cast<const char*>(r+4);
            const bool motion=std::strstr(name,".mset")!=nullptr;
            bool survivingUser=false;
            auto a=Read<std::uintptr_t>(GameBase()+kListHead);
            for(unsigned visited=0;a && visited<512;++visited) {
                bool isRemoteActor = false;
                for (auto remote : remoteActors) isRemoteActor = isRemoteActor || a == remote;
                if(a!=copy && a!=Read<std::uintptr_t>(copy+kWeaponOffsets[0]) &&
                   a!=Read<std::uintptr_t>(copy+kWeaponOffsets[1]) && a!=replacing[0] && a!=replacing[1] &&
                   !isRemoteActor &&
                   WeaponUsesResource(a,r))survivingUser=true;
                a=Fn<std::uintptr_t(__fastcall*)(std::uint32_t)>(kResolveHandle)(Read<std::uint32_t>(a+kActorNextLink));
            }
            if(!motion && !survivingUser && group>=2300 && group<2400) {
                restoreGroups[n]=kLookGroups[0]+1;
                moveBytes+=Read<std::uint64_t>(r+0x50);
            }
            ++n;
            *reinterpret_cast<int*>(r+0x48)=group+20000;
        }
    }
    // Native 39D590 treats 29FB43C as a minimum reservation, not a limit, so check the real gap between the heaps.
    std::uintptr_t positiveTop=0;
    for(auto r=Read<std::uintptr_t>(GameBase()+kFileListHead);r;r=FollowResLink(r)) {
        const auto start=Read<std::uintptr_t>(r+0x58);
        if(Read<int>(r+0x48)>=0 && start)
            positiveTop=std::max(positiveTop,start+Read<std::uintptr_t>(r+0x50));
    }
    const auto bottom=Read<std::uintptr_t>(GameBase()+kNegativeHeapFloor);
    // The moved files stay across our own drop, so they also need room once our Drive or Limit files fill the Drive area in
    // front of them: the free room measured above can be that area's unused reservation.
    long long fullest=0;
    std::uint64_t keptNow=0;
    const bool fullestShort=moveBytes && DriveAreaFullest(fullest,keptNow) && fullest<static_cast<long long>(moveBytes);
    if(moveBytes && (fullestShort || !positiveTop || bottom<=positiveTop || bottom-positiveTop<moveBytes)) {
        LogLine("weapon lifetime: insufficient file heap separation for %llu retained bytes%s; native group retained",
            static_cast<unsigned long long>(moveBytes), fullestShort ? " (with the Drive area full)" : "");
        for(int i=0;i<n;++i)restoreGroups[i]=group;
    }
    else if(moveBytes)LogLine("weapon lifetime: reserved layout uses %llu + %llu bytes, free heap %llu",
        static_cast<unsigned long long>(driveUsed),static_cast<unsigned long long>(moveBytes),
        static_cast<unsigned long long>(bottom-positiveTop));
    g_realDeleteGroup(group);
    for(int i=0;i<n;++i)*reinterpret_cast<int*>(retained[i]+0x48)=restoreGroups[i];
    bool reinsert[27]{};
    // 39D590 walks resources in group order, so changing the group alone moves every later area. Detach all relocated nodes
    // first, then use the native sorted insert (39DD70), which needs the list sorted.
    for(int i=0;i<n;++i)if(restoreGroups[i]!=group) {
        std::uintptr_t previous=0;
        auto r=Read<std::uintptr_t>(GameBase()+kFileListHead);
        for(unsigned visits=0;r && visits<4096;++visits) {
            const auto next=FollowResLink(r);
            if(r==retained[i]) {
                if(previous)*reinterpret_cast<unsigned*>(previous+0x70)=Read<unsigned>(r+0x70);
                else *reinterpret_cast<std::uintptr_t*>(GameBase()+kFileListHead)=next;
                if(Read<std::uintptr_t>(GameBase()+kFileListHead+8)==r)
                    *reinterpret_cast<std::uintptr_t*>(GameBase()+kFileListHead+8)=previous;
                *reinterpret_cast<unsigned*>(r+0x70)=Fn<unsigned(__fastcall*)(std::uintptr_t)>(0x4AD240)(0);
                reinsert[i]=true;break;
            }
            previous=r;r=next;
        }
        if(!reinsert[i]) {
            restoreGroups[i]=group;*reinterpret_cast<int*>(retained[i]+0x48)=group;
            LogLine("weapon lifetime: resource unlink failed; original group restored");
        }
    }
    for(int i=0;i<n;++i)if(reinsert[i])
        Fn<void(__fastcall*)(std::uintptr_t)>(0x39DD70)(retained[i]);
    for(int i=0;i<n;++i) {
        if(restoreGroups[i]!=group)LogLine("weapon lifetime: retained %.40s in reserved group %d (%llu bytes)",
            reinterpret_cast<const char*>(retained[i]+4),restoreGroups[i],
            static_cast<unsigned long long>(Read<std::uint64_t>(retained[i]+0x50)));
    }
    if (n) {
        EachLook([](int) {
            const auto lookCopy = FormTarget();
            if (lookCopy) NoteWornLook(lookCopy);
        });
    }
    if(n) LogLine("weapon lifetime: kept %d live copy files while deleting group %d",n,group);
}

}  // namespace

// Our Drive (exe+0x40D000) and the Limit-resource reload (exe+0x3E7650, run every frame until done, so skipping a call is
// harmless) drop groups >= 5000 and re-lay the file heap. No repair of the copy's pointers into moved files works, so the
// copy first goes to its base look, the shuffle waits for the ended Keyblade and an idle loader, then the look returns.
// The same release runs when the copy's kept files would no longer fit below the heap floor (`forRoom`), else they are
// copied onto the actor heap. A release that can't be done yet is retried for up to kRoomReleaseWaitMs.
constexpr std::uint64_t kRoomReleaseWaitMs = 2000;
std::uint64_t g_roomWaitSince = 0, g_roomWaitLast = 0;  // a room release tried and not done yet: since, last try

bool KeptFilesWouldOverflow(const char* who) {
    long long spare = 0;
    std::uint64_t kept = 0;
    if (!DriveAreaFullest(spare, kept) || spare >= 0 || kept == 0) return false;
    static unsigned logged = 0;
    if (GetTickCount64() > g_roomWaitLast + 250 && logged++ < 16)  // once per wait
        LogLine("form look: %s: the %llu KB the copy keeps across the drop would end %lld KB beyond the file heap's floor "
            "(on the actor heap) once our own files fill the Drive area: the copy leaves its look first",
            who, static_cast<unsigned long long>(kept >> 10), (-spare) >> 10);
    return true;
}

// Look k's copy wears a form look (one a release can take off). False when unreadable.
bool CopyWearsFormLookOf(int k) {
    LookState* const saved = g_curLook;
    bool wears = false;
    __try {
        g_curLook = &g_looks[k];
        wears = g_lookOn && FormTarget() != 0 && FormIndexOf(L().shownObject) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        wears = false;
    }
    g_curLook = saved;
    return wears;
}
// Any live look's copy wears a form look.
bool CopyWearsFormLook() {
    for (int k = 0; k < kLookCount; ++k)
        if (CopyWearsFormLookOf(k)) return true;
    return false;
}

// A release for a shuffle is under way (waiting for the shuffle, or being tried for room): no look goes on meanwhile.
bool LookReleaseInProgress() {
    // also between the end of the release wait and the game's real drop (bounded)
    constexpr std::uint64_t kPostReleaseGuardMs = 1200;
    if (kh2coop::PostReleaseGuardActive(g_postReleaseAt, GetTickCount64(), g_postReleaseDropSeen, kPostReleaseGuardMs)) {
        static std::uint64_t lastCountedAt = 0;
        if (g_postReleaseAt != lastCountedAt) {
            lastCountedAt = g_postReleaseAt;
            ++g_postReleaseHolds;
            LogLine("form look: a new look is held back until the game's real drop after our release (at most %llu ms, "
                "hold %u)", kPostReleaseGuardMs, g_postReleaseHolds);
        }
        return true;
    }
    return g_releaseAt != 0 || (g_roomWaitSince != 0 && GetTickCount64() <= g_roomWaitLast + 250);
}

// True while a copy wears a form look, look files are loading, or a release is under way. limit_preload.cpp waits for it:
// every new group 5000 file moves the look. KH2COOP_LIMIT_PRELOAD_COPYLOOK=0 turns that off. False when unreadable.
bool FormLookCopyBusy() {
    bool busy = false;
    __try {
        busy = CopyWearsFormLook() || LookReleaseInProgress();
        for (int k = 0; !busy && k < kLookCount; ++k)
            busy = LookHasCopy(k) && (g_looks[k].filesPending != 0 || g_looks[k].requestedObject != 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        busy = false;
    }
    return busy;
}

// True: not yet, the caller waits (a frame).
bool ReleaseForShuffle(const char* who, bool forRoom) {
    if (!g_lookOn || (!forRoom && !g_releaseAt)) {
        g_roomWaitSince = 0;
        return false;
    }
    const std::uint64_t now = GetTickCount64();
    // A look went on again while waiting: release again before the shuffle.
    if (g_releaseAt && CopyWearsFormLook()) {
        LogLine("form look: %s: a look went on again while the copy waited on its base look: sent back again", who);
        g_releaseAt = 0;
        forRoom = true;
    }
    const bool startRelease = !g_releaseAt;  // every live look leaves its form; the release is set once all have
    bool releasedAny = false;
    LookState* const savedLook = g_curLook;
    // Every look swaps to base before any slot is let go: a let-go starts a layout that would move another look's files under
    // the places its swap releases by.
    g_deferLetGo = true;
    g_letGoDeferred = false;
    for (int k = 0; k < kLookCount; ++k) {
      g_curLook = &g_looks[k];
      __try {
        std::uintptr_t copy = FormTarget();
        if (startRelease && copy && (copy == L().knownCopy || forRoom) && FormIndexOf(L().shownObject) != 0) {
            const std::uint32_t base = LookFor(L().baseObject, copy), was = L().shownObject;
            // a retry (base look's files still coming) keeps its ask; only the first try starts afresh
            const bool retry = forRoom && g_roomWaitSince && now <= g_roomWaitLast + 250;
            L().requestedObject = 0;
            if (!retry) L().filesPending = 0;
            const bool ok = ApplyWornLook(base, false);
            if (!retry || ok)
                LogLine("form look:%s %s is about to shuffle the file heap: the copy leaves object %#x for %#x first (%s)",
                    LookTag(), who, was, base, ok ? "done" : "not done");
            if (ok && FormIndexOf(L().shownObject) == 0) {
                releasedAny = true;
                L().plainSince = now;  // the plain-look gap starts
            }
        }
      } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("form look: exception sending the copy back to its base look for %s", who);
        g_releaseAt = 0;
        releasedAny = false;
      }
    }
    g_deferLetGo = false;
    if (g_letGoDeferred) {
        g_letGoDeferred = false;
        static unsigned deferredLines = 0;
        if (++deferredLines <= 10 || deferredLines % 20 == 0)
            LogLine("form look: %s: all %d looks swapped to their base looks first, the slots are let go now (#%u)",
                    who, kLookCount, deferredLines);
        for (int k = 0; k < kLookCount; ++k) {
            g_curLook = &g_looks[k];
            __try {
                for (int slot = 0; slot < 2; ++slot)
                    if (!SlotWanted(slot)) ClearLookSlot(slot);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                LogLine("form look: exception letting go of the look slots after the release for %s", who);
                g_dropPending[0] = g_dropPending[1] = false;
            }
        }
    }
    g_curLook = savedLook;
    if (releasedAny && !CopyWearsFormLook()) {
        g_releaseAt = now;
        g_resetOwned = true;
        ++g_dropReleases;
        LogLine("form look: the copies' looks are released for %s (release %u): plain until the look is asked again "
            "after the layout", who, g_dropReleases);
    }
    // The copy is already on its base look, but a just-ended second Keyblade is updated until the game deletes it, and a
    // shuffle moves its files under it (renderer crash exe+0x1A50DD): the caller waits a few frames.
    if (!g_releaseAt) {
        if (forRoom && CopyWearsFormLook()) {  // the release for room isn't done yet: the shuffle waits for it
            if (!g_roomWaitSince || now > g_roomWaitLast + 250) g_roomWaitSince = now;  // a new wait (or a stale one)
            g_roomWaitLast = now;
            if (now < g_roomWaitSince + kRoomReleaseWaitMs) return true;
            static unsigned failLogged = 0;
            if (failLogged++ < 16)
                LogLine("form look: %s: the copy could not leave its look (object %#x) in %llu ms: going on",
                    who, L().shownObject, kRoomReleaseWaitMs);
        }
        g_roomWaitSince = 0;
        return false;
    }
    g_roomWaitSince = 0;
    const bool safe = !FilesHeld(100) && IsLoaderQuiet() && !g_heldLookCount;
    const bool timedOut = now > g_releaseAt + 3000;
    if (!safe && !timedOut) return true;
    if (!safe) LogLine("form look: waited 3 s for %s: going on", who);
    g_releaseAt = 0;
    ArmLookReask(now);
    if (g_resetOwned) {  // a release happened; its drop(5000) follows the end of this wait
        g_postReleaseAt = now;
        g_postReleaseDropSeen = false;
    }
    return false;
}

// exe+0x3E7650 shuffles only when a Limit record (table exe+0x2AE5690, 0x40-byte records from +8, count +4) needs files.
// Same read-only checks as its first half: loader busy, record eligible, file not listed, or object files state bit 0.
bool LimitReloadWouldShuffle() {
    if (Fn<char(__fastcall*)()>(0x39DCC0)() != 0) return false;
    const std::uintptr_t table = Read<std::uintptr_t>(GameBase() + 0x2AE5690);
    if (!table) return false;
    const int count = Read<int>(table + 4);
    std::uint32_t seen = 0;
    for (int i = 0; i < count && i < 4096; ++i) {
        const std::uintptr_t record = table + static_cast<std::uintptr_t>(i) * 0x40;
        const unsigned key = Read<std::uint8_t>(record + 8) & 0x1F;
        if ((seen >> key & 1) || Read<short>(record + 0x32) == 0) continue;
        if (Fn<char(__fastcall*)(std::uintptr_t)>(0x3E81A0)(record + 8) == 0) continue;
        seen |= 1u << key;
        const std::uintptr_t name = Fn<std::uintptr_t(__fastcall*)(std::uintptr_t)>(0x3E80E0)(record + 8);
        if (Fn<char(__fastcall*)(std::uintptr_t)>(0x39DBB0)(name) == 0) return true;
        const int object = Read<int>(record + 0x2C);
        if (object != 0 && (Fn<std::uint64_t(__fastcall*)(int, int)>(0x3E0160)(object, 0) & 1)) return true;
    }
    return false;
}

// How many Limit records the Limit reload would load files for now (exe+0x3E81A0); -1 if the table can't be read.
int EligibleLimitRecords() {
    const std::uintptr_t table = Read<std::uintptr_t>(GameBase() + 0x2AE5690);
    if (!table) return -1;
    const int count = Read<int>(table + 4);
    int eligible = 0;
    for (int i = 0; i < count && i < 4096; ++i) {
        const std::uintptr_t record = table + static_cast<std::uintptr_t>(i) * 0x40;
        if (Read<short>(record + 0x32) == 0) continue;
        if (Fn<char(__fastcall*)(std::uintptr_t)>(0x3E81A0)(record + 8) != 0) ++eligible;
    }
    return eligible;
}

// A friend's summon stand-in loads into the Drive / Limit area (groups 5000-5099), which only the game's Limit reload
// frees, and only when a Limit record is eligible. With none (dual-wield Roxas host) files pile up until a load stays
// queued and blocks all later ones. So drop the area as that reload would, only when safe: loader quiet, no record
// eligible, no Limit running (exe+0x2A24CC0), our Sora in no Drive Form. True when dropped.
// The gates above in one place (summon_rules.hpp RefusedGate), so the room report names the one that really stopped the
// drop. `held`: bytes in groups 5000-5099. The Limit table is read only if the earlier gates pass.
// Before a drop we make: true = not yet, the copies' looks are being released first (the caller tries again).
static bool WaitForDropRelease(const char* who) {
    if (!drop_release::ReleaseBeforeDrop(true, 5000, CopyWearsFormLook(), g_releaseAt != 0)) return false;
    return ReleaseForShuffle(who, g_releaseAt == 0);
}

static kh2coop::summon::AreaGate StandInAreaGate(unsigned long long& held, int& eligible, unsigned& form) {
    held = 0;
    eligible = 0;
    form = Read<std::uint8_t>(GameBase() + 0x9ACDD4);
    for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r; r = FollowResLink(r)) {
        const int group = Read<int>(r + 0x48);
        if (group >= 5000 && group <= 5099) held += Read<std::uint64_t>(r + 0x50);
    }
    const bool busy = Fn<char(__fastcall*)()>(0x39DCC0)() != 0;
    const bool gateOpen = ModLoadGateOpen();  // not while another mod load is on its way
    const bool limitRunning = Read<std::uintptr_t>(GameBase() + 0x2A24CC0) != 0;
    if (!busy && gateOpen && !limitRunning && form == 0) eligible = EligibleLimitRecords();
    return kh2coop::summon::RefusedGate(busy, gateOpen, limitRunning, form, eligible, held);
}

bool FormLookFreeLimitAreaForStandIn(unsigned obj) {
    __try {
        unsigned long long held = 0;
        int eligible = 0;
        unsigned form = 0;
        if (StandInAreaGate(held, eligible, form) != kh2coop::summon::AreaGate::None) return false;
        if (WaitForDropRelease("a summon stand-in's area drop")) return false;  // the caller asks again
        LogLine("form look: a summon stand-in (object %#x) needs the Drive / Limit area (groups 5000-5099, %llu KB held): "
            "no Limit record is eligible, so the game's Limit reload won't free it: dropped as that reload does",
            obj, held / 1024);
        Fn<void(__fastcall*)(int)>(kDropGroups)(5000);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("form look: freeing the Drive / Limit area for a summon stand-in faulted");
        return false;
    }
}

// One report when a stand-in's files were not asked for (no room): what groups 5000-5099 hold, which gate refused to free
// them, and their files. Read-only. `spare`: FormLookDriveAreaFits' figure.
void FormLookReportStandInRoom(unsigned obj, std::uint64_t bytes, long long spare) {
    __try {
        unsigned long long held = 0;
        int eligible = 0;
        unsigned form = 0;
        const kh2coop::summon::AreaGate gate = StandInAreaGate(held, eligible, form);
        const unsigned reserve = Read<std::uint32_t>(GameBase() + kAreaReserves + 4u * 4);  // 5000-5099
        LogLine("summon room: object %#x's files (about %llu KB) don't fit: %lld KB spare, groups 5000-5099 hold %llu KB "
            "(their reservation %u KB, the heap keeps %llu KB free), the area is not freed because: %s (form byte %u, "
            "%d eligible Limit records)", obj, static_cast<unsigned long long>(bytes >> 10), spare >> 10, held >> 10,
            reserve >> 10, static_cast<unsigned long long>(FileHeapReserve() >> 10), kh2coop::summon::AreaGateName(gate),
            form, eligible);
        char text[1100] = {};
        int len = 0;
        for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r && len < 1000; r = FollowResLink(r)) {
            const int group = Read<int>(r + 0x48);
            if (group < 5000 || group > 5099) continue;
            len += std::snprintf(text + len, sizeof text - len, " %.28s(g%d,s%u,%lluK)", reinterpret_cast<const char*>(r + 4),
                group, Read<std::uint8_t>(r + 1), Read<std::uint64_t>(r + 0x50) / 1024);
        }
        LogLine("summon room: the area holds:%s", len ? text : " nothing");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("summon room: the report faulted");
    }
}

// Would a stand-in's files fit? The Drive / Limit area takes max(its reservation, its files) with other groups in place.
// Without this check files after it end past the floor and the next allocation crashes.
bool FormLookDriveAreaFits(std::uint64_t bytes, long long& spare) {
    spare = 0;
    if (SettingInt("KH2COOP_LOOK_ROOM_CHECK", 1) != 1) return true;
    __try {
        const std::uintptr_t base = GameBase();
        std::uint32_t reserves[kLayoutAreaCount];
        for (int i = 0; i < kLayoutAreaCount; ++i) reserves[i] = Read<std::uint32_t>(base + kAreaReserves + 4u * i);
        const std::uintptr_t start = FileHeapStart(), top = Read<std::uintptr_t>(base + kFileHeapTop);  // live values
        if (top <= start) return true;
        LayoutNow now;
        int hops = 0;
        for (std::uintptr_t r = Read<std::uintptr_t>(base + kFileListHead); r && hops < 20000; r = FollowResLink(r), ++hops)
            now.Add(Read<int>(r + 0x48), Read<std::uint64_t>(r + 0x50), reserves);
        spare = now.SpareWith(top - start, reserves, bytes);
        return spare >= static_cast<long long>(FileHeapReserve());
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
}

// Debug command 53: makes the Limit reload's drop (exe+0x3E772E) on request, under the same safety checks as
// FormLookFreeLimitAreaForStandIn.
void FormLookDebugDropDriveArea() {
    __try {
        if (Fn<char(__fastcall*)()>(0x39DCC0)() != 0 || !IsLoaderQuiet() || Read<std::uintptr_t>(GameBase() + 0x2A24CC0) != 0 ||
            Read<std::uint8_t>(GameBase() + 0x9ACDD4) != 0) {
            LogLine("form look: debug: drop(5000) refused (the loader is busy, a Limit runs or our Sora is in a Drive Form)");
            return;
        }
        if (WaitForDropRelease("the bench's drop")) {  // send the command again once the copies are plain
            LogLine("form look: debug: drop(5000) waits for the copies' looks to be released: send the command again");
            return;
        }
        LogLine("form look: debug: drop(5000) as the game's Limit reload makes it (bench)");
        g_benchDrop = true;
        Fn<void(__fastcall*)(int)>(kDropGroups)(5000);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("form look: debug: drop(5000) faulted");
    }
    g_benchDrop = false;
}

// Debug command 48 (debug_cmd.py limitreload), read-only: logs the eligible Limit records and their files' state, whether
// the reload would shuffle, and the files in groups 5000-5099.
void FormLookDebugLimitReload() {
    __try {
        const bool busy = Fn<char(__fastcall*)()>(0x39DCC0)() != 0;
        const std::uintptr_t table = Read<std::uintptr_t>(GameBase() + 0x2AE5690);
        const int count = table ? Read<int>(table + 4) : -1;
        char text[1100] = {};
        int len = 0, eligible = 0;
        for (int i = 0; table && i < count && i < 4096 && len < 1000; ++i) {
            const std::uintptr_t record = table + static_cast<std::uintptr_t>(i) * 0x40;
            if (Read<short>(record + 0x32) == 0) continue;
            if (Fn<char(__fastcall*)(std::uintptr_t)>(0x3E81A0)(record + 8) == 0) continue;
            ++eligible;
            const std::uintptr_t name = Fn<std::uintptr_t(__fastcall*)(std::uintptr_t)>(0x3E80E0)(record + 8);
            const bool listed = name && Fn<char(__fastcall*)(std::uintptr_t)>(0x39DBB0)(name) != 0;
            const int object = Read<int>(record + 0x2C);
            const unsigned long long state =
                object ? Fn<std::uint64_t(__fastcall*)(int, int)>(0x3E0160)(object, 0) : 0ull;
            len += std::snprintf(text + len, sizeof text - len, " [key %u cmd %#x %.32s %s obj %#x st %llx]",
                Read<std::uint8_t>(record + 8) & 0x1F, Read<std::uint16_t>(record + 8 + 0x28),
                name ? reinterpret_cast<const char*>(name) : "?", listed ? "listed" : "NOT LISTED", object, state);
        }
        LogLine("limit reload (bench): loader %s, would shuffle %s, %d eligible of %d:%s", busy ? "busy" : "quiet",
            LimitReloadWouldShuffle() ? "YES" : "no", eligible, count, text);
        len = 0;
        unsigned long long bytes = 0;
        for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r && len < 1000; r = FollowResLink(r)) {
            const int group = Read<int>(r + 0x48);
            if (group < 5000 || group > 5099) continue;
            const unsigned long long size = Read<std::uint64_t>(r + 0x50);
            bytes += size;
            len += std::snprintf(text + len, sizeof text - len, " %.28s(%u,%lluK)", reinterpret_cast<const char*>(r + 4),
                Read<std::uint8_t>(r + 1), size / 1024);
        }
        LogLine("limit reload (bench): groups 5000-5099 hold %llu KB:%s", bytes / 1024, len ? text : " none");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("limit reload (bench): faulted");
    }
}

bool SafeLimitReloadWouldShuffle() {
    __try {
        return LimitReloadWouldShuffle();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// Called by limit_sync.cpp's detour of exe+0x3E7650 before the original: true = skip this frame's call (only when the
// reload would shuffle).
bool FormLookLimitReloadWaits() {
    if (!drop_release::ReleaseBeforeDrop(true, 5000, CopyWearsFormLook(), g_releaseAt != 0)) return false;
    if (!g_releaseAt && !SafeLimitReloadWouldShuffle()) return false;
    return ReleaseForShuffle("the Limit-resource reload", g_releaseAt == 0);
}

// Files (group >= 5000) still held by our own old body / Keyblades. The debug pick waits for 0 (also on a fault).
std::size_t FormLookOwnLingeringFiles() {
    std::size_t count = 0;
    GuardedBody("own lingering count", [&] {
        std::vector<file_release::FileSpan> spans;
        std::vector<std::uintptr_t> entries;
        std::vector<std::size_t> hit;
        count = OwnLingeringFiles(5000, spans, entries, hit, nullptr, nullptr, false);
    });
    return count;
}

using PFN_DriveTask = void(__fastcall*)(std::uintptr_t, std::uintptr_t);
PFN_DriveTask g_realDriveTask = nullptr;

// Diagnostic only: logs why our Drive start is waiting over 250 ms for the copies' files. The hold is not shortened: it
// protects against a crash.
bool ReadActorFlags120(std::uintptr_t actor, std::uint32_t& flags) {  // no C++ objects here: __try needs none to unwind
    __try {
        flags = Read<std::uint32_t>(actor + 0x120);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void DriveWaitDiag(std::uint64_t waitedMs, unsigned worldFramesRan, int yields) {
    static unsigned logged = 0;
    if (logged >= 16) return;
    ++logged;
    std::uintptr_t actor = g_holdBladeCount ? g_holdBlades[0].actor : 0;
    std::uint32_t flags = 0;
    const bool readable = actor && ReadActorFlags120(actor, flags);
    LogLine("form look: drive wait diag: %llu ms and counting; world frames ran %u, task yields %d; hold age %llu ms, "
        "%u world frames since set, %u blade(s) tracked (first actor %p, flags %#x%s), alive=%d overflow=%d, files held=%d, "
        "loader idle=%d, release pending=%d", static_cast<unsigned long long>(waitedMs), worldFramesRan, yields,
        static_cast<unsigned long long>(g_holdSince ? GetTickCount64() - g_holdSince : 0), g_holdFrameNo - g_holdFrameAtSet,
        g_holdBladeCount, reinterpret_cast<void*>(actor), flags, readable ? "" : " (unreadable)", g_holdBladesAlive ? 1 : 0,
        g_holdOverflow ? 1 : 0, FilesHeld() ? 1 : 0, ModLoadGateOpen() ? 1 : 0, g_releaseAt ? 1 : 0);
}
void __fastcall HookDriveTask(std::uintptr_t request, std::uintptr_t task) {
    const int form = Read<int>(request + 8);
    // A Drive (a Revert asks nothing into the area here: the Limit-resource reload after it does, limit_sync.cpp)
    if (form >= 1 && form <= kMaxFollowedForm && (g_releaseAt || CopyWearsFormLook())) {
        auto yield = reinterpret_cast<void(__fastcall*)(std::uintptr_t, int)>(GameBase() + kTaskYield);
        // By time, not frames: the room wait (2 s) and the release's own wait (3 s) both fit.
        const std::uint64_t start = GetTickCount64();
        const std::uint64_t until = start + kRoomReleaseWaitMs + 3500;
        int waitedFrames = 0;
        const unsigned worldFrameAtStart = g_holdFrameNo;
        bool diagDone = false;
        for (int frames = 0; frames < 2000 && GetTickCount64() < until; ++frames) {
            const bool forDrop = !g_releaseAt && drop_release::ReleaseBeforeDrop(true, 5000, CopyWearsFormLook(), false);
            const bool forRoom = forDrop || (!g_releaseAt && KeptFilesWouldOverflow("our Drive"));
            if (!ReleaseForShuffle("our Drive", forRoom)) break;
            if (!diagDone && GetTickCount64() - start >= 250) {
                diagDone = true;
                DriveWaitDiag(GetTickCount64() - start, g_holdFrameNo - worldFrameAtStart, waitedFrames);
            }
            yield(task, 0);
            ++waitedFrames;
        }
        const bool capped = g_releaseAt != 0;
        if (capped) {  // the wait ran out with the release still pending: end it so the look comes back after
            LogLine("form look: our Drive waited %llu ms for the copy's release: going on", kRoomReleaseWaitMs + 3500);
            g_releaseAt = 0;
            ArmLookReask(GetTickCount64());
        }
        // How late our own Drive started.
        static unsigned driveWaitLogged = 0;
        if (driveWaitLogged++ < 400)
            LogLine("form look: drive wait ms=%llu frames=%d capped=%d (option F)",
                GetTickCount64() - start, waitedFrames, capped ? 1 : 0);
        g_roomWaitSince = 0;
    }
    g_realDriveTask(request, task);
}

// Does nothing: AI threads follow their file once, at the move (OnPlaceFileCall). Kept for its callers.
void FormSkinRebaseAiThread(std::uintptr_t) {}

// An ended effect following an actor (motion context +0x1F8 list, linked at +0x44; +0xE bit 0 = ended) is let go only in
// that actor's update (exe+0x3C73C0; exe+0x3C77A0 alone), and is freed soon after (freed memory reads 0xEFACCAFE).
// A held actor skips its update, so we let them go each held frame, else the next update follows a freed effect (crash
// exe+0x3C76AE).
namespace {
constexpr std::uintptr_t kLetGoEndedEffects = 0x3C77A0;  // (motion context)
unsigned g_heldEffectsLetGo = 0;

unsigned FollowingEffects(std::uintptr_t actor) {
    unsigned count = 0;
    for (std::uintptr_t node = Read<std::uintptr_t>(actor + kMotionContextOffset + 0x1F8); node && count < 64; ++count)
        node = ByHandle(Read<std::uint32_t>(node + 0x44));
    return count;
}

}  // namespace

// The game's actor walk runs after the mod's step and before the effect task. A hold released in the step lets the walk
// delete the ended blade at once, and its teardown (exe+0x3EF520) zeroes the successor's slot; the next step is too late,
// so put it back right after that blade's update.
namespace { void RestoreSecondBladeSlot(); }  // defined below (anonymous namespace)
void FormSkinAfterActorUpdate(std::uintptr_t actor) {
    std::uint64_t dying[kDyingBlades];
    for (unsigned i = 0; i < kDyingBlades; ++i) dying[i] = g_dyingBlades[i].actor;
    bool hit = kh2coop::weapon_slot::IsEndedBladeUpdate(actor, dying, kDyingBlades, 0);
    for (int k = 0; k < kLookCount && !hit; ++k)  // the taken-off blade of either look
        hit = kh2coop::weapon_slot::IsEndedBladeUpdate(actor, nullptr, 0, g_looks[k].takenBladeSlotKeep.endedBlade);
    if (!hit) return;
    ++g_walkPutBackChecks;
    const unsigned before = g_walkPutBacks;
    g_inWalkPutBack = true;
    RestoreSecondBladeSlot();  // the taken-off blade's weapon and our second Keyblade, every live look
    g_inWalkPutBack = false;
    if (g_walkPutBacks != before) {
        static unsigned logged = 0;
        if (logged++ < 20)
            LogLine("form look: PUT BACK IN WALK: the ended Keyblade %p's own update emptied the copy's slot; the slot is put back before "
                "the effect task reads it (%u so far, %u checks)", reinterpret_cast<void*>(actor), g_walkPutBacks, g_walkPutBackChecks);
    }
}

void FormSkinHeldStep(std::uintptr_t actor) {
    if (!FormSkinActorPending(actor)) return;
    __try {
        const unsigned before = FollowingEffects(actor);
        if (!before) return;
        Fn<void(__fastcall*)(std::uintptr_t)>(kLetGoEndedEffects)(actor + kMotionContextOffset);
        const unsigned after = FollowingEffects(actor);
        if (after < before && g_heldEffectsLetGo++ < 16)
            LogLine("form look: held actor %p: %u ended effect(s) let go (%u still follow it)",
                reinterpret_cast<void*>(actor), before - after, after);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (g_heldEffectsLetGo++ < 16)
            LogLine("form look: held actor %p: its effects could not be read", reinterpret_cast<void*>(actor));
    }
}

// Log only: does the copy's motion controller (+0, +8) name something that is no live file's start?
bool FormSkinControllerStale(std::uintptr_t actor) {
    static std::uint64_t places[8192];
    __try {
        const std::uint64_t c0 = Read<std::uint64_t>(actor + kMotionContextOffset);
        const std::uint64_t c8 = Read<std::uint64_t>(actor + kMotionContextOffset + 8);
        if (c0 == 0 && c8 == 0) return false;
        std::size_t n = 0;
        int hops = 0;
        for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r && hops < 20000 && n < 8192;
             r = FollowResLink(r), ++hops)
            places[n++] = Read<std::uint64_t>(r + 0x58);
        const bool exact = hit_hold::SetsAreExactStarts(c0, c8, places, n);
        static unsigned logged = 0;
        if (!exact && logged++ < 8)
            LogLine("form look: actor %p's motion controller +0 %p / +8 %p is not the exact start of a live file",
                reinterpret_cast<void*>(actor), reinterpret_cast<void*>(c0), reinterpret_cast<void*>(c8));
        return !exact;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool FormSkinActorPending(std::uintptr_t actor) {
    if (g_repairingLook) return false;
    for (unsigned i = 0; i < g_heldLookCount; ++i) if (g_heldLook[i].actor == actor) return true;
    return false;
}

// True while any hold is open (held actors' motion sets are stale then), outside a repair.
bool FormSkinAnyHeld() {
    return !g_repairingLook && g_heldLookCount > 0;
}

// The mod's own diagnostic readers leave a held copy's motion controller alone: it names old files until the repair.
// Each skip is counted and logged with the caller's exe RVA.
bool FormSkinReadSkipped(std::uintptr_t actor, const char* door, std::uint32_t callerRva) {
    if (actor == 0) return false;
    if (!held_reader::ReaderSkipsHeld(FormSkinActorPending(actor), 1)) return false;
    static unsigned total = 0;
    if (hit_hold::ShouldLog(++total))
        LogLine("held copy %p: %s left its motion sets unread (caller exe+0x%X, total %u)",
                reinterpret_cast<void*>(actor), door, callerRva, total);
    return true;
}

bool FormSkinFollowsGroup(int group) {
    for (int i = 0; i < 2; ++i)
        if (group >= kLookGroups[i] && group < kLookGroups[i] + 3) return true;
    return false;
}

// Does one of our OWN actors (never a look copy) hold this file? spawn_sync.cpp asks before letting a look-group file
// move: our Drive body can share a file the friend's look loaded, and a move leaves +0xA88 stale. Cached 250 ms.
bool FormLookOwnHoldsFile(std::uintptr_t file, std::uintptr_t* holderOut) {
    if (file == 0) return false;
    struct Cached { std::uintptr_t file = 0, holder = 0; ULONGLONG until = 0; bool own = false; };
    static Cached cache[8];
    static unsigned next = 0;
    const ULONGLONG now = GetTickCount64();
    for (const Cached& c : cache)
        if (c.file == file && now < c.until) {
            if (holderOut) *holderOut = c.holder;
            return c.own;
        }
    std::uint64_t ids[2 * 4];
    const std::size_t nIds = LookCopyIdentities(ids);
    const FileHolders h = HoldersOfFile(file, ids, nIds, nullptr, 0);
    Cached& slot = cache[next++ & 7];
    slot = Cached{file, h.firstOwn, now + 250, h.own};
    if (holderOut) *holderOut = h.firstOwn;
    return h.own;
}

namespace {

// Runs `body`; a hardware exception inside it is swallowed. True when the body ran to its end.
template <typename Body>
bool RunGuarded(Body&& body) {
    __try {
        body();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Same, but the exception is written to the log first, named by `where`.
template <typename Body>
bool RunGuardedLogged(const char* where, Body&& body) {
    __try {
        body();
        return true;
    } __except (TraceLookException(GetExceptionInformation(), where)) {
        return false;
    }
}

// ---- the release guard (exe+0x39DA10) and the heal of stale file pointers ----
constexpr std::uintptr_t kReleaseFileRva = ::kh2coop::offsets::kReleaseFile;
constexpr std::uint8_t kReleaseFileBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20};  // push rbx; sub rsp,0x20
// Calls of known holders: the Limit destructor (exe+0x3D84DE), weapon release (exe+0x3C7891) and Limit-file release
// (exe+0x3D833A); each value here is the return address after the call.
constexpr std::uintptr_t kHolderReturns[] = {0x3D84E3, 0x3C7896, 0x3D833F};
unsigned g_releaseSkips = 0, g_holderLogs = 0, g_releaseForwards = 0, g_releaseForwardFails = 0;
// File words of the last actors about to be freed (from the actor-free hook), so a skipped release can name one.
struct EndedActor { std::uintptr_t actor, w158, w160, a88; unsigned object; };
EndedActor g_endedActors[8]{};
unsigned g_endedCount = 0;
typedef void(__fastcall* ReleaseFileFn)(std::uintptr_t);
ReleaseFileFn g_realReleaseFile = nullptr;

// The game's release (find the entry by data place, take one use off), but a place no entry has is skipped and logged
// instead of written through null. A skip means a holder still points at a freed file.
// Names who still points at a skipped place: actors whose +0x158 or +0x920..+0x930 equal it (holder) or lie within 2 MB
// (drifted), and the nearest list entries around it.
void NameReleaseHolders(std::uintptr_t place) {
    __try {
        int visited = 0, named = 0, nearCount = 0;
        static const std::uintptr_t fields[]{kMotionContextOffset, 0x920, 0x928, 0x930};
        // Also actors on the dead queue: this runs inside an actor end, so the walk is capped, readable-checked and stops on a
        // repeat.
        ForEachActorRoot("release-holders", 512, [&](std::uintptr_t a, bool onDead) {
            ++visited;
            for (const std::uintptr_t f : fields) {
                const std::uintptr_t v = Read<std::uintptr_t>(a + f);
                if (!v) continue;
                const std::uintptr_t gap = v > place ? v - place : place - v;
                if (gap == 0 && named < 6) {
                    ++named;
                    LogLine("file release guard: holder: actor %p (exe+0x%llX, object %#x, party peer %d%s%s) field +0x%llX = the place",
                            reinterpret_cast<void*>(a), static_cast<unsigned long long>(Read<std::uintptr_t>(a) - GameBase()),
                            Read<std::uint32_t>(a + kSetObjectOffset), PartyPeerForActor(a), a == ProxyCloneActor() ? ", clone" : "",
                            onDead ? ", on the dead queue" : "", static_cast<unsigned long long>(f));
                } else if (gap != 0 && gap < 0x200000 && nearCount < 4) {
                    ++nearCount;
                    LogLine("file release guard: near holder: actor %p (object %#x, party peer %d) field +0x%llX = %p (%lld bytes %s)",
                            reinterpret_cast<void*>(a), Read<std::uint32_t>(a + kSetObjectOffset), PartyPeerForActor(a),
                            static_cast<unsigned long long>(f), reinterpret_cast<void*>(v), static_cast<long long>(gap),
                            v > place ? "above" : "below");
                }
            }
            return true;
        });
        // actors freed just before (no longer listed): their file words
        for (unsigned k = 0; k < 8 && k < g_endedCount; ++k) {
            const EndedActor& e = g_endedActors[(g_endedCount - 1 - k) % 8];
            const std::uintptr_t words[]{e.w158, e.w160, e.a88};
            static const char* const names[]{"+0x158", "+0x160", "+0xA88"};
            for (int w = 0; w < 3; ++w) {
                if (!words[w]) continue;
                const std::uintptr_t gap = words[w] > place ? words[w] - place : place - words[w];
                if (gap == 0 || gap < 0x200000)
                    LogLine("file release guard: %s ending actor exe+0x%llX (object %#x) was freed just before: its %s = %p (%lld bytes %s the place)",
                            gap == 0 ? "holder:" : "near holder:", static_cast<unsigned long long>(e.actor - GameBase()), e.object, names[w],
                            reinterpret_cast<void*>(words[w]), static_cast<long long>(gap), words[w] > place ? "above" : "below");
            }
        }
        std::uintptr_t below = 0, above = 0;
        int hops = 0;
        for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r && hops < 20000; r = FollowResLink(r), ++hops) {
            const std::uintptr_t d = Read<std::uintptr_t>(r + 0x58);
            if (!d) continue;
            if (d <= place && (!below || d > Read<std::uintptr_t>(below + 0x58))) below = r;
            if (d > place && (!above || d < Read<std::uintptr_t>(above + 0x58))) above = r;
        }
        LogLine("file release guard: holders named %d, near %d of %d actors; nearest entry below %p (%.40s, group %d, size %llX), "
                "above %p (%.40s, group %d)", named, nearCount, visited, reinterpret_cast<void*>(below ? Read<std::uintptr_t>(below + 0x58) : 0),
                below ? FileNameOfEntry(below) : "-", below ? Read<int>(below + 0x48) : 0,
                static_cast<unsigned long long>(below ? Read<std::uint64_t>(below + 0x50) : 0),
                reinterpret_cast<void*>(above ? Read<std::uintptr_t>(above + 0x58) : 0), above ? FileNameOfEntry(above) : "-",
                above ? Read<int>(above + 0x48) : 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("file release guard: naming the holders faulted");
    }
}

// A release by the OLD place of a file a layout just moved (g_moves) is that file's release. The entry must still be listed,
// match by pointer and name and start where the move put it; else it stays SKIPPED. Game thread only.
bool TryForwardRelease(std::uintptr_t place, std::uintptr_t caller) {
    static kh2coop::slot_follow::MoveRec recs[256];
    const unsigned n = g_moveCount < 256 ? g_moveCount : 256;
    for (unsigned i = 0; i < n; ++i) {
        const FileMove& m = g_moves[(g_moveCount - n + i) % 256];
        recs[i] = {m.entry, m.from, m.to, m.tickMs};
    }
    std::uint64_t finalPlace = 0, id = 0;
    if (!kh2coop::slot_follow::ForwardPlace(recs, static_cast<int>(n), place, GetTickCount64(), 30000, finalPlace, id)) return false;
    const char* movedName = "";
    for (unsigned i = 0; i < n; ++i) {
        const FileMove& m = g_moves[(g_moveCount - n + i) % 256];
        if (m.entry == id) movedName = m.name;
    }
    std::uintptr_t found = 0;
    __try {
        int hops = 0;
        for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r && hops < 20000; r = FollowResLink(r), ++hops) {
            if (r != id) continue;
            if (Read<std::uintptr_t>(r + 0x58) == finalPlace &&
                strncmp(reinterpret_cast<const char*>(r + 4), movedName, sizeof(FileMove::name) - 1) == 0)
                found = r;
            break;
        }
        if (found) *reinterpret_cast<volatile std::uint16_t*>(found + 2) += 0xFFFF;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        found = 0;
    }
    if (!found) {
        if (g_releaseForwardFails++ < 8)
            LogLine("file release guard: could not forward a release of %p (%.40s's old place): that entry is gone or elsewhere; caller exe+0x%llX "
                "(#%u)", reinterpret_cast<void*>(place), movedName, static_cast<unsigned long long>(caller), g_releaseForwardFails);
        return false;
    }
    ++g_releaseForwards;
    if (file_release::ShouldLogGuard(g_releaseForwards))
        LogLine("file release guard: forwarded a release of %p to %.40s (group %d), which moved to %p; uses now %u; caller exe+0x%llX: a holder kept "
            "the old place, find who (#%u)", reinterpret_cast<void*>(place), FileNameOfEntry(found), Read<int>(found + 0x48),
            reinterpret_cast<void*>(finalPlace), static_cast<unsigned>(Read<std::uint16_t>(found + 2)), static_cast<unsigned long long>(caller),
            g_releaseForwards);
    return true;
}

void __fastcall HookReleaseFile(std::uintptr_t place) {
    const std::uintptr_t caller = reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - GameBase();
    std::uintptr_t entry = 0;
    bool faulted = false;
    __try {
        if (place) {
            int hops = 0;
            for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead); r && hops < 20000;
                 r = FollowResLink(r), ++hops) {
                if (Read<std::uintptr_t>(r + 0x58) == place) {
                    entry = r;
                    break;
                }
            }
        }
        if (entry) {
            *reinterpret_cast<volatile std::uint16_t*>(entry + 2) += 0xFFFF;
            for (const std::uintptr_t holder : kHolderReturns) {
                if (holder == caller && file_release::ShouldLogGuard(++g_holderLogs))
                    LogLine("file release: holder site exe+0x%llX released %p: entry group %d (%.40s), uses now %u",
                            static_cast<unsigned long long>(caller), reinterpret_cast<void*>(place), Read<int>(entry + 0x48),
                            FileNameOfEntry(entry), static_cast<unsigned>(Read<std::uint16_t>(entry + 2)));
            }
            return;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        faulted = true;
    }
    if (!entry && !faulted && place && TryForwardRelease(place, caller)) return;
    ++g_releaseSkips;
    if (file_release::ShouldLogGuard(g_releaseSkips))
        LogLine("file release guard: SKIPPED a release of %p (no list entry has that place%s; caller exe+0x%llX, skipped %u so "
                "far): a holder still pointed at a freed file; a bench must treat this as a failure", reinterpret_cast<void*>(place),
                faulted ? ", the list walk faulted" : "", static_cast<unsigned long long>(caller), g_releaseSkips);
    if (file_release::ShouldLogGuard(g_releaseSkips)) NameReleaseHolders(place);
}

// Checks one holder's (copy body or Keyblade) file pointers: +0x158 motion set, +0x920..+0x930.
struct HealStats { int checked = 0, stale = 0, repaired = 0; };
void HealHolder(const char* what, std::uintptr_t holder, const std::vector<file_release::FileSpan>& spans,
                std::uintptr_t heapStart, std::uintptr_t heapTop, const char* why, HealStats& stats, bool weaponHolder,
                std::uintptr_t baseOwnerBlade) {
    if (!file_release::HolderReadable(holder, ReadableRange)) return;
    ++stats.checked;
    static const std::uintptr_t offsets[]{kMotionContextOffset, 0x920, 0x928, 0x930};
    for (const std::uintptr_t off : offsets) {
        const std::uintptr_t v = Read<std::uintptr_t>(holder + off);
        // The motion set is released by exact place: with no entry STARTING there it is stale, even inside a live file. The
        // other fields use the heap-range test.
        const bool exact = file_release::HealUsesExactTest(weaponHolder, off);
        const bool isStale = exact ? file_release::ExactStalePointer(v, spans.data(), spans.size())
                                   : file_release::StaleHeapPointer(v, heapStart, heapTop, spans.data(), spans.size());
        if (!isStale) continue;
        ++stats.stale;
        if (exact && file_release::HealMayRepair(weaponHolder, off, holder, baseOwnerBlade)) {
            const std::uintptr_t base = UsableBaseMotions();
            if (base && file_release::EntryAtPlace(spans.data(), spans.size(), base) != file_release::kNoEntry) {
                *reinterpret_cast<volatile std::uintptr_t*>(holder + off) = base;
                Fn<void(__fastcall*)(std::uintptr_t, int, float, float)>(kStartMotion)(holder + off, 0, 0.0f, 0.0f);
                ++stats.repaired;
                ++g_copyStale;
                LogLine("file heal (%s): %s %p motion set %p had no list entry: repaired to the base motions %p (total %u)", why, what,
                        reinterpret_cast<void*>(holder), reinterpret_cast<void*>(v), reinterpret_cast<void*>(base), g_copyStale);
                continue;
            }
        }
        ++g_copyStale;
        if (file_release::ShouldLogGuard(g_copyStale))
            LogLine("file heal (%s): %s %p field +0x%llX points at %p, which no list entry covers (freed or moved): left as it is (total %u)",
                    why, what, reinterpret_cast<void*>(holder), static_cast<unsigned long long>(off), reinterpret_cast<void*>(v),
                    g_copyStale);
    }
}

void HealStaleFiles(const char* why) {
    GuardedBody("file heal", [&] {
        const auto spans = SnapshotFiles(nullptr);
        const std::uintptr_t base = GameBase();
        const std::uintptr_t limit = Read<std::uintptr_t>(base + kLimitObjectPtr);
        const std::uintptr_t place = limit ? LimitHeldPlace(limit) : 0;
        if (place && file_release::EntryAtPlace(spans.data(), spans.size(), place) == file_release::kNoEntry) {
            *reinterpret_cast<volatile std::uint32_t*>(limit + kLimitFileHandle) = 0;
            ++g_limitHoldZeroed;
            LogLine("file heal (%s): the running Limit object %p holds file %p that no list entry has: its handle zeroed "
                    "(total %u)", why, reinterpret_cast<void*>(limit), reinterpret_cast<void*>(place), g_limitHoldZeroed);
        }
        const std::uintptr_t heapStart = FileHeapStart(), heapTop = Read<std::uintptr_t>(base + kFileHeapTop);
        const std::uintptr_t clone = ProxyCloneActor();
        HealStats stats;
        // The cached base motions belong to this Keyblade only; every other holder is log-only.
        const std::uintptr_t baseOwnerBlade = L().knownCopy ? Read<std::uintptr_t>(L().knownCopy + kWeaponOffsets[0]) : 0;
        // With two looks, a look's Keyblade is repaired with that look's base motions (UsableBaseMotions reads L()).
        const auto healWeapon = [&](const char* what, std::uintptr_t holder) {
            int ownerLook = -1;
            for (int k = 1; k < kLookCount; ++k) {
                const std::uintptr_t blade0 = g_looks[k].knownCopy ? Read<std::uintptr_t>(g_looks[k].knownCopy + kWeaponOffsets[0]) : 0;
                if (holder && blade0 == holder) ownerLook = k;
            }
            if (ownerLook < 0)
                HealHolder(what, holder, spans, heapStart, heapTop, why, stats, true, baseOwnerBlade);
            else
                OnLook(ownerLook, [&](int) { HealHolder(what, holder, spans, heapStart, heapTop, why, stats, true, holder); });
        };
        // Includes the dead queue: an ended Keyblade there needs the check too.
        ForEachActorRoot("heal", 512, [&](std::uintptr_t a, bool) {
            bool lookCopy = false;
            EachLook([&](int) {
                if (!lookCopy) lookCopy = a == FormTarget();
            });
            const bool copy = a == clone || lookCopy || PartyPeerForActor(a) >= 0;
            // Every body that holds weapons (Donald and Goofy too), but only the copies' Keyblades are repaired.
            if (!copy && !HoldsWeaponSlots(a)) return true;
            if (copy) HealHolder("copy", a, spans, heapStart, heapTop, why, stats, false, 0);
            healWeapon(copy ? "copy Keyblade" : "party weapon", Read<std::uintptr_t>(a + kWeaponOffsets[0]));
            healWeapon(copy ? "copy Keyblade" : "party weapon", Read<std::uintptr_t>(a + kWeaponOffsets[1]));
            return true;
        });
        static unsigned runs = 0;
        if (file_release::ShouldLogGuard(++runs))
            LogLine("file heal (%s): checked %d holders, %d stale, %d repaired (run %u)", why, stats.checked, stats.stale,
                    stats.repaired, runs);
    });
}

// Puts one detour in, checking the bytes against `expected`; `original` receives the trampoline.
template <typename Detour, typename Real, std::size_t N>
void InstallLookHook(bool always, std::uintptr_t rva, const std::uint8_t (&expected)[N], Detour detour, Real& original,
                     const char* label) {
    void* const target = reinterpret_cast<void*>(detour);
    void** const trampoline = reinterpret_cast<void**>(&original);
    if (always)
        InstallHookAlways(rva, expected, N, target, trampoline, label);
    else
        InstallHook(rva, expected, N, target, trampoline, label);
}

}  // namespace

// Called by the actor-free hook (world_census.cpp): remembers the actor's file words and writes them as text for that
// census line. Game thread; a fault gives "".
void FormLookNoteEndingActor(std::uintptr_t actor, char* out, std::size_t size) {
    if (out && size) out[0] = 0;
    __try {
        EndedActor& e = g_endedActors[g_endedCount++ % 8];
        e = {actor, Read<std::uintptr_t>(actor + 0x158), Read<std::uintptr_t>(actor + 0x160), Read<std::uintptr_t>(actor + 0xA88),
             Read<std::uint32_t>(actor + kSetObjectOffset)};
        // Probe: was the actor still on the active list when freed? The reaper unlinks one pass before the free, so an unlisted
        // one is visible only to the dead-queue walk.
        {
            static unsigned freed = 0, unlisted = 0, unlistedWithFiles = 0;
            ++freed;
            bool listed = false;
            unsigned n = 0;
            for (std::uintptr_t a = Read<std::uintptr_t>(GameBase() + kListHead); a && n++ < 512 && !listed; a = NextActor(a)) listed = a == actor;
            if (!listed) {
                ++unlisted;
                if (e.w158 || Read<std::uintptr_t>(actor + 0x920) || Read<std::uintptr_t>(actor + 0x928)) ++unlistedWithFiles;
            }
            if (freed <= 3 || freed % 200 == 0)
                LogLine("actor free probe: %u party-side actors freed, %u of them NOT on the active list at free time (%u holding file words: "
                        "the window the dead queue walk covers); dead queue walks %u, %u with actors, %u actors visited, %u words followed"
                        "", freed, unlisted, unlistedWithFiles, g_deadWalks, g_deadWalksHit, g_deadVisited, g_deadNotedTotal);
        }
        if (!out || !size) return;
        char in158[48], in160[48], inA88[48];
        SlotFileName(e.w158, in158, sizeof in158);
        SlotFileName(e.w160, in160, sizeof in160);
        SlotFileName(e.a88, inA88, sizeof inA88);
        std::snprintf(out, size, "+0x158 %p (in %.40s), +0x160 %p (in %.40s), +0xA88 %p (in %.40s)", reinterpret_cast<void*>(e.w158), in158,
                      reinterpret_cast<void*>(e.w160), in160, reinterpret_cast<void*>(e.a88), inA88);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (g_slotCensusFaults++ < 8) LogLine("slot census: a fault reading an ending actor's file words (#%u)", g_slotCensusFaults);
    }
}

void FormLookModelHeapCensus(const char* why) { ModelHeapCensusImpl(why); }

void FormLookPurgeInstanceRange(std::uintptr_t lo, std::uintptr_t hi, unsigned make, const char* what) {
    __try {
        PurgeInstanceRangeImpl(lo, hi, make, what ? what : "?");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("form look: model heap make %u (%s): the purge of the render instance list faulted (%#lx)", make,
            what ? what : "?", GetExceptionCode());
    }
}

void FormLookHealStaleFiles(const char* why) {
    HealStaleFiles(why ? why : "?");
}

void FormSkinInit() {
    // The file-lifetime hooks serve ordinary equipment reloads too (cache relocation), not only the form look.
    InstallLookHook(false, kDeleteGroup, kDeleteGroupBytes, HookDeleteWeaponGroup, g_realDeleteGroup,
                    "shared weapon file lifetime");
    InstallLookHook(true, kWeaponSwap, kWeaponSwapBytes, HookWeaponSwap, g_realWeaponSwap,
                    "weapon swap (deferred with co-op on or a look worn)");
    InstallLookHook(false, kRelocateFile, kRelocateFileBytes, OnPlaceFileCall, g_origPlaceFile, "FilePlace");
    InstallLookHook(false, kStartLoads, kStartLoadsBytes, HookStartLoads, g_realStartLoads, "FileLayout completion");
    InstallLookHook(false, kLayout, kLayoutBytes, HookLayout, g_realLayout, "FileLayout snapshot");
    InstallLookHook(false, kRenderQueue, kRenderQueueBytes, HookRenderQueue, g_realRenderQueue,
                    "form resource render barrier");
    if (SettingInt("KH2COOP_PRESENT_HOLD", 1) == 1)  // 0: undrawn frames are shown (black 3D)
        InstallLookHook(false, kPresent, kPresentBytes, HookPresent, g_realPresent,
                        "frame present (a frame left undrawn keeps the last picture)");
    InstallLookHook(false, kWorldDraw, kWorldDrawBytes, HookWorldDraw, g_realWorldDraw,
                    "world draw (held actors left out)");
    InstallLookHook(false, kActorBone, kActorBoneBytes, HookActorBone, g_realActorBone,
                    "actor bone (held actors: their own place)");
    InstallLookHook(false, kModelRelease, kModelReleaseBytes, HookModelRelease, g_realModelRelease,
                    "actor model release (orphaned instance guard)");
    // last line against releasing a place no list entry has (crash exe+0x39DA55)
    InstallLookHook(false, kReleaseFileRva, kReleaseFileBytes, HookReleaseFile, g_realReleaseFile,
                        "file release guard (no entry: skipped and logged)");

    InstallLookHook(false, kDropGroups, kDropGroupsBytes, OnLookDrop, g_realDropGroups, "FileDrop");
    InstallLookHook(false, kWaitForLoads, kWaitForLoadsBytes, OnLoadWaitCheck, g_origLoadWait, "FileLoadWait");
    // Our own Drive: the looks leave before its drop of the Drive area.
    InstallLookHook(false, kDriveTask, kDriveTaskBytes, HookDriveTask, g_realDriveTask,
                    "Drive task (look release for room)");
}

void FormSkinDebug(int form) {
    // The next frame step picks the request up.
    g_forcedForm = form;
    LogLine("debug command: form look %d on the copy", form);
}

// The peer's Drive motion starts effects on the copy that the game ends at the body swap, which the look's swap does. If
// the look is refused (file heap full) the copy stays solid white, so each peer form change sets three passes (1.5, 2.5,
// 4 s) that end them, only while no look change came since.
void GlowOnlyFrame(std::uintptr_t copy, const PeerPose* pose, bool roomGone) {
    if (roomGone || !copy) {
        g_glowForm = 0;
        g_glowPass = 3;
        return;
    }
    int form = 0;
    if (pose && pose->hasActor && !pose->captured) {
        int f = FormIndexOf(pose->body);
        if (f >= 1 && f <= kMaxFollowedForm) form = f;
    }
    if (form == g_glowForm) return;
    g_glowForm = form;
    std::uint64_t now = GetTickCount64();
    g_glowPassAt[0] = now + 1500;
    g_glowPassAt[1] = now + 2500;
    g_glowPassAt[2] = now + 4000;
    g_glowPass = 0;
    g_glowLookChanges = g_lookChanges;
}

void GlowOnlyStep() {
    if (g_glowPass >= 3 || GetTickCount64() < g_glowPassAt[g_glowPass]) return;
    ++g_glowPass;
    if (g_lookChanges != g_glowLookChanges) {
        g_glowPass = 3;  // the look changed: its swap ended them
        return;
    }
    __try {
        std::uintptr_t copy = ProxyCloneActor();
        if (copy) {
            static unsigned logged = 0;
            if (g_glowPass == 1 && logged++ < 20)
                LogLine("form look: the peer's form is now %d and the copy's look didn't change: its Drive shine is ended",
                    g_glowForm);
            DuplicateBodyEffects(copy, !BodyFxFollows(copy));
        }
    } __except (TraceLookException(GetExceptionInformation(), "ending the copy's Drive shine")) {
    }
}

int FormLookFormOf(std::uint32_t object) { return FormIndexOf(object); }

bool PoseInForm(const PeerPose* p) {
    if (!p || !p->hasActor || p->captured) return false;
    const int f = FormIndexOf(p->body);
    return f >= 1 && f <= kMaxFollowedForm;
}

namespace {

// First frame only: reads the switches.
void ReadLookSwitches() {
    g_lookOn = true;
    g_look0LendOn = SettingInt("KH2COOP_LOOK0_LEND", kh2coop::kLook0LendDefault) == 1;
    g_look0LendFix = SettingInt("KH2COOP_LOOK0_LEND_FIX", 1) != 0;
    if (g_look0LendOn) LogLine("form look: look 0 may be lent to a waiting extra friend while the canonical friend is plain, 4+ players (KH2COOP_LOOK0_LEND=1)");
}

// Drops every pending look request and the bookkeeping that goes with it.
void ForgetPendingLook() {
    L().waitsForBody = false;
    ClearCarried();  // a room load ends the layout's records
    OwnLimitGateLookDropped("room change");
    L().lastPickedLook = L().requestedObject = L().filesPending = 0;
    L().pickedObject = 0;  // the new room's pick starts its own reconcile clock
    L().pickedAt = 0;
    L().reconcileTries = 0;
    ForgetBladeWait();
    L().reapplyAt = 0;
    L().knownCopy = std::uintptr_t{0};
    g_heldLookCount = 0;
    L().wornFileMoved = false;
    if (CurLookIndex() == 0) {  // (the layout snapshot is look 0's)
        SnapLook().weaponPointerSnapshot = false;
        SnapLook().weaponPointerCount = 0;
    }
    // The old room's second Keyblade and the pending slot 1 put-back die with the room: actor addresses are reused, so a new
    // copy could get the old weapon written into copy+0xD68.
    L().extraBlade = 0;
    L().takenBladeSlotKeep = TakenBladeSlotKeep{};
}

// The player whose look this one is.
int PeerOfLook(std::uintptr_t copy) {
    if (L().target && L().target == copy) return L().targetPeer;
    return PartyPlayersEnabled() ? PartyPlayersCanonicalPeer() : NetLinkPlayerId() == 0 ? 1 : 0;
}

// The files asked for at a Drive's start, when that Drive never came (they left, or were hit while nothing drove the copy).
void DropEarlyLook(std::uintptr_t copy) {
    if (!L().waitsForBody) return;
    const int peer = PeerOfLook(copy);
    PeerPose now{};
    if (peer >= 0 && (DriveStartForm(static_cast<unsigned>(peer)) != 0 ||
                      (NetLinkPlayerNow(static_cast<unsigned>(peer), now) && FormIndexOf(now.body) != 0)))
        return;
    const std::uint32_t early = L().requestedObject ? L().requestedObject : L().filesPending;
    for (int s = 0; s < 2; ++s)
        if (early != 0 && g_groupObject[s] == early && L().shownObject != early) g_dropPending[s] = true;
    L().requestedObject = L().filesPending = L().lastPickedLook = 0;
    L().waitsForBody = false;
    LogLine("form look:%s the Drive that was starting (object %#x) never came: its files are let go", LookTag(), early);
}

// Works out which look the copy should wear from the peer's pose and files the request.
void RequestLookFromPose(std::uintptr_t copy, const PeerPose* pose) {
    __try {
        RegisterCopyForLook(copy);
        // The copy's plain look, unless the peer is in a followed Drive Form.
        std::uint32_t wanted = L().baseObject;
        if (pose != nullptr && pose->hasActor && !pose->captured) {
            const int peerForm = FormIndexOf(pose->body);
            const bool inForm = peerForm >= 1 && peerForm <= kMaxFollowedForm;
            // A body character's copy (Riku) keeps his own motions, so never put a form body on it.
            const bool canChange = !CharacterBodyRow(Read<std::uint32_t>(copy + kSetObjectOffset));
            if (inForm && canChange) wanted = pose->body;
            // Their Drive's start motion runs: the files are asked for now, the look goes on when their body changes.
            const int peer = PeerOfLook(copy);
            const int starting = !inForm && canChange && peer >= 0 ? DriveStartForm(static_cast<unsigned>(peer)) : 0;
            // `pose` is what is shown, a little behind their newest: between the two the new body has come there but not here.
            PeerPose newest{};
            const bool almost = L().waitsForBody && !inForm && canChange && starting == 0 && peer >= 0 &&
                                NetLinkPlayerNow(static_cast<unsigned>(peer), newest) && FormIndexOf(newest.body) >= 1 &&
                                FormIndexOf(newest.body) <= kMaxFollowedForm;
            L().waitsForBody = starting != 0 || almost;
            if (starting) wanted = ObjectForForm(starting);
            else if (almost) wanted = newest.body;
        }
        wanted = LookFor(wanted, copy);
        if (wanted == L().lastPickedLook && wanted != L().baseObject && L().requestedObject == 0 && L().shownObject != wanted &&
            kh2coop::ReaskTake(L().reask, wanted, GetTickCount64())) {
            LogLine("form look: object %#x: asking again (try %d of %d)", wanted, L().reask.tries, kh2coop::kReaskMaxTries);
            L().lastPickedLook = 0;
        }
        if (wanted == L().lastPickedLook && wanted != L().baseObject && pose != nullptr) {
            // Safety net: the peer is in this form, the copy is not, and nothing is queued, asked, refused or held. This is an
            // error and is logged.
            const std::uint64_t nowMs = GetTickCount64();
            if (kh2coop::look_ask::ReconcileDue(L().pickedAt ? nowMs - L().pickedAt : 0, true, L().shownObject == wanted,
                    L().requestedObject, L().filesPending, L().heapRefusedLook, LookReleaseInProgress() || L().reapplyAt != 0,
                    nowMs - L().reconcileAt, L().reconcileTries)) {
                ++L().reconcileTries;
                L().reconcileAt = nowMs;
                ++g_lookMissingReconcile;
                LogLine("form look:%s LOOK MISSING reconcile: the peer has been in object %#x's form for %llu ms, the copy still "
                    "wears %#x, nothing queued, asked or refused: asked again (try %d of %d, total %u)", LookTag(),
                    wanted, static_cast<unsigned long long>(nowMs - L().pickedAt), L().shownObject, L().reconcileTries,
                    kh2coop::look_ask::kReconcileMaxTries, g_lookMissingReconcile);
                L().lastPickedLook = 0;
            }
        }
        if (wanted == L().lastPickedLook) return;
        // A retry of the same object (lastPickedLook zeroed) keeps the clock and try count; another object or plain resets them.
        kh2coop::look_ask::PickClock clock = kh2coop::look_ask::NextPickClock(
            {L().pickedObject, L().pickedAt, L().reconcileTries}, wanted, FormIndexOf(wanted) != 0, GetTickCount64());
        L().pickedObject = clock.object;
        L().pickedAt = clock.pickedAt;
        L().reconcileTries = clock.tries;
        if (kh2coop::look_ask::PlainDropsAsk(L().filesPending, L().shownObject, FormIndexOf(wanted) == 0)) {
            // The peer is plain and the asked look was never worn: clear the stale ask (else the next ask of it gives up) and free
            // the slot's unworn files.
            const std::uint32_t stale = L().filesPending;
            L().filesPending = 0;
            for (int s = 0; s < 2; ++s)
                if (g_groupObject[s] == stale) g_dropPending[s] = true;
            ++g_askPlainCleared;
            static unsigned logged = 0;
            if (logged++ < 100)
                LogLine("form look:%s the peer is plain again: the unworn ask for object %#x is cleared and its slot released "
                    "(total %u)", LookTag(), stale, g_askPlainCleared);
        }
        const std::uint32_t early = L().requestedObject;
        if (FormIndexOf(early) != 0 && FormIndexOf(wanted) == 0 && L().shownObject != early) {
            // Its Drive was broken off after the files came: they are let go.
            for (int s = 0; s < 2; ++s)
                if (g_groupObject[s] == early) g_dropPending[s] = true;
        }
        const auto bodyShown = pose ? pose->body : 0;
        const int formShown = pose ? FormIndexOf(pose->body) : 0;
        const auto formByte = pose ? pose->form : 0;
        LogLine("form look: the peer's body is object %#x (form %d, form byte %u): the copy should look like %#x",
            bodyShown, formShown, formByte, wanted);
        OwnLimitGatePickChanged(wanted);  // closes a deferred look's episode while its object is still known
        L().lastPickedLook = wanted;
        L().requestedObject = wanted;
        if (L().plainSince && FormIndexOf(wanted) == 0) {  // the peer left its form: no look is coming
            LogLine("form look:%s the peer is plain again: the plain-look gap of %llu ms ends without a look", LookTag(),
                static_cast<unsigned long long>(drop_release::PlainGapMs(L().plainSince, GetTickCount64())));
            L().plainSince = 0;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("form look: exception picking the look");
    }
}

}  // namespace

// The second look. Look 0 stays on the canonical copy; this one sits on one extra copy (kh2coop::SecondLookTarget: kept
// while in a form or busy, moved only when the old one is back on base and idle) with the same pipeline.
// Look 1 lost its copy: it must keep no slot, needBase or refused-look note.
void SecondLookCopyGone(const char* why) {
    const bool stale = L().shownObject != L().baseObject;
    L().target = 0;
    L().shownObject = L().baseObject;
    L().needBase = false;
    L().needBaseFor = 0;
    L().heapRefusedLook = 0;
    // (the group slot table is not touched: the files stay until the game drops them, and the table is checked lazily)
    // (KH2COOP_LOOK0_LEND_FIX=0 keeps the old log text for look 0's borrower)
    if (stale)
        LogLine("form look: %s (%s), its look state reset (group slot entries kept until checked)",
            kh2coop::LookGoneWord(g_look0LendFix ? CurLookIndex() : 1), why);
}

void SecondLookFrame(bool roomGone) {
    OnLook(1, [roomGone](int) {
        if (roomGone || !PartyPlayersEnabled() || PartyPlayersCanonicalPeer() < 0 || !PartyPlayersExtraCount()) {
            if (roomGone) ForgetPendingLook();
            SecondLookCopyGone("room gone or no extra copies");
            return;
        }
        const std::uintptr_t canonActor = PartyPlayerForPeer(static_cast<unsigned>(PartyPlayersCanonicalPeer()));
        if (L().target && PartyPlayerForPeer(static_cast<unsigned>(L().targetPeer)) != L().target) {
            LogLine("form look: second look: its copy %p is gone: look forgotten", reinterpret_cast<void*>(L().target));
            OwnLimitGateLookDropped("its copy is gone");
            // (not ForgetPendingLook: that also empties the held-actor list, which a hold in progress still needs)
            L().lastPickedLook = L().requestedObject = L().filesPending = 0;
            ForgetBladeWait();
            L().reapplyAt = 0;
            L().knownCopy = 0;
            L().wornFileMoved = false;
            L().extraBlade = 0;
            L().takenBladeSlotKeep = TakenBladeSlotKeep{};
            SecondLookCopyGone("its copy is gone");
        }
        kh2coop::ExtraCopy extras[kPartyPlayerCount]{};
        int peers[kPartyPlayerCount]{};
        PeerPose poses[kPartyPlayerCount]{};
        unsigned n = 0;
        for (unsigned i = 0; i < PartyPlayersExtraCount() && n < kPartyPlayerCount; ++i) {
            const int peer = PartyPlayersExtraPeer(i);
            const std::uintptr_t actor = PartyPlayerForPeer(static_cast<unsigned>(peer));
            if (!actor || actor == canonActor) continue;
            PeerPose peerPose{};
            const bool form = NetLinkPlayerNow(static_cast<unsigned>(peer), peerPose) &&
                              (PoseInForm(&peerPose) || DriveStartForm(static_cast<unsigned>(peer)) != 0);
            const bool on = L().target && L().target == actor;
            const bool idle = !on || (FormIndexOf(L().shownObject) == 0 && !L().requestedObject && !L().filesPending &&
                                      !g_heldLookCount && !L().wornFileMoved);
            extras[n] = {actor, form, idle, peerPose.hasActor};
            peers[n] = peer;
            poses[n] = peerPose;
            ++n;
        }
        const std::uintptr_t next = kh2coop::SecondLookTarget(L().target, extras, n, canonActor, g_look0LendOn ? g_looks[0].target : 0);
        if (next != L().target) {
            const std::uintptr_t was = L().target;
            OwnLimitGateLookDropped(next ? "the look moved to another copy" : "the peer's Drive ended");
            L().lastPickedLook = 0;
            L().requestedObject = 0;
            L().filesPending = 0;
            ForgetBladeWait();
            L().target = next;
            if (next) {
                for (unsigned i = 0; i < n; ++i)
                    if (extras[i].id == next) L().targetPeer = peers[i];
                LogLine("form look: second look moves to peer %d's copy %p (they are in a Drive Form; it was %p)", L().targetPeer,
                    reinterpret_cast<void*>(next), reinterpret_cast<void*>(was));
            } else {  // freed: nothing of it points at a copy any more
                L().knownCopy = 0;
                for (int w = 0; w < kWornSlotCount; ++w) L().wornEntries[w] = L().wornAddresses[w] = 0;
                LogLine("form look: second look freed (copy %p is back on its base look, nobody else is in a Drive Form)",
                    reinterpret_cast<void*>(was));
            }
        }
        if (!L().target) return;
        const int i = kh2coop::LookPoseIndex(L().target, extras, n);
        if (i < 0) return;
        L().targetMotion = poses[i].motion;
        RequestLookFromPose(L().target, &poses[i]);
    });
}

// Look 0 lent to an extra friend (4+ players): while the canonical friend is plain it may wear a waiting friend's Drive
// Form (kh2coop::Look0LendTarget), kept until that form is over; a canonical Drive in between waits. Only the look's
// target changes. KH2COOP_LOOK0_LEND=0 turns it off.

// File-static so every reset path reaches the wait bookkeeping, the fault handler included.
kh2coop::Look0WaitClock g_look0Wait;
std::uint64_t g_look0CanonPlainSince = 0;
int g_look0HeldPeer = -1;
void Look0ResetLendState(const char* why) {
    g_look0CanonPlainSince = 0;
    if (!g_look0LendFix) return;
    g_look0HeldPeer = -1;
    const unsigned dropped = g_look0Wait.Clear();
    static unsigned logged = 0;
    if (dropped && logged++ < 20)
        LogLine("form look: look 0 lend: %u running wait(s) of the extras dropped (%s); the 1.5 s debounce starts again", dropped, why);
}

// Look 0 must let go of the borrowed copy at once (room change, the borrower's copy is gone, the canonical copy is gone).
void Look0ForceBack(const char* why, bool roomGone) {
    if (!L().target) return;
    const std::uintptr_t was = L().target;
    const int wasPeer = L().targetPeer;
    if (roomGone) {
        ForgetPendingLook();
    } else {
        OwnLimitGateLookDropped("look 0's borrowed copy is let go");
        L().lastPickedLook = L().requestedObject = L().filesPending = 0;
        ForgetBladeWait();
        L().reapplyAt = 0;
        L().knownCopy = 0;
        L().wornFileMoved = false;
        L().extraBlade = 0;
        L().takenBladeSlotKeep = TakenBladeSlotKeep{};
    }
    SecondLookCopyGone(why);
    ++g_look0GiveBacks;
    static unsigned logged = 0;
    if (logged++ < 100)
        LogLine("form look: look 0 given back to the canonical peer's copy (peer %d's copy %p: %s, %u lends, %u given back)",
            wasPeer, reinterpret_cast<void*>(was), why, g_look0Lends, g_look0GiveBacks);
}

// Called by FormSkinFrameOfLook0 with look 0 current. May substitute the extra copy and its pose for the canonical ones.
void Look0LendFrame(std::uintptr_t& copy, const PeerPose*& pose, PeerPose& extraPose, bool roomGone) {
    static bool canonWaitLogged = false;
    static unsigned lendLogged = 0, heldLogged = 0;
    if (!g_look0LendOn || g_curLook != &g_looks[0]) return;
    const int canon = PartyPlayersCanonicalPeer();
    if (roomGone) {
        Look0ForceBack("room change", true);
        Look0ResetLendState("room change");
        return;
    }
    // 3 players (one extra) and anything short of 4 players: no look-0 field is touched at all.
    if (!PartyPlayersEnabled() || canon < 0 || PartyPlayersExtraCount() < 2) {
        Look0ForceBack("fewer than two extra copies", false);
        Look0ResetLendState("fewer than two extra copies");
        return;
    }
    const std::uintptr_t canonActor = PartyPlayerForPeer(static_cast<unsigned>(canon));
    if (!copy || !canonActor) {
        Look0ForceBack("the canonical copy is gone", false);
        Look0ResetLendState("the canonical copy is gone");
        return;
    }
    if (L().target && PartyPlayerForPeer(static_cast<unsigned>(L().targetPeer)) != L().target) {
        Look0ForceBack("the borrowed copy is gone", false);
    }
    const std::uint64_t now = GetTickCount64();
    const bool canonForm = PoseInForm(pose) || DriveStartForm(static_cast<unsigned>(canon)) != 0;
    if (canonForm) g_look0CanonPlainSince = 0;
    else if (!g_look0CanonPlainSince) g_look0CanonPlainSince = now;

    const std::uintptr_t look1Target = (g_looks[1].target && PartyPlayerForPeer(static_cast<unsigned>(g_looks[1].targetPeer)) == g_looks[1].target)
                                           ? g_looks[1].target : 0;
    kh2coop::ExtraCopy extras[kPartyPlayerCount]{};
    int peers[kPartyPlayerCount]{};
    PeerPose poses[kPartyPlayerCount]{};
    unsigned n = 0;
    std::uint64_t waitedMs = 0;
    bool waitedFound = false;
    bool look1InForm = false;
    for (unsigned i = 0; i < PartyPlayersExtraCount() && n < kPartyPlayerCount; ++i) {
        const int peer = PartyPlayersExtraPeer(i);
        if (peer < 0 || static_cast<unsigned>(peer) >= kPartyPlayerCount) continue;
        const std::uintptr_t actor = PartyPlayerForPeer(static_cast<unsigned>(peer));
        if (!actor || actor == canonActor) {  // no copy, or the canonical one: this peer's wait is over
            if (g_look0LendFix) g_look0Wait.Update(static_cast<unsigned>(peer), false, 0);
            continue;
        }
        PeerPose peerPose{};
        const bool form = NetLinkPlayerNow(static_cast<unsigned>(peer), peerPose) &&
                          (PoseInForm(&peerPose) || DriveStartForm(static_cast<unsigned>(peer)) != 0);
        const bool on = L().target && L().target == actor;
        const bool idle = !on || (FormIndexOf(L().shownObject) == 0 && !L().requestedObject && !L().filesPending &&
                                  !g_heldLookCount && !L().wornFileMoved);
        const bool waiting = form && actor != look1Target && !on;
        const std::uint64_t waited = g_look0Wait.Update(static_cast<unsigned>(peer), waiting, now);
        if (waiting && !waitedFound) {  // the rule lends the first one in a form: its wait is the one that counts
            waitedFound = true;
            waitedMs = waited;
        }
        if (actor == look1Target) look1InForm = form;
        extras[n] = {actor, form, idle};
        peers[n] = peer;
        poses[n] = peerPose;
        ++n;
    }
    kh2coop::Look0Lend in{};
    in.on = true;
    in.current = L().target;
    in.canonCopy = canonActor;
    in.canonInForm = canonForm;
    in.canonPlainMs = g_look0CanonPlainSince ? now - g_look0CanonPlainSince : 0;
    in.look0Idle = !L().knownCopy || (FormIndexOf(L().shownObject) == 0 && !L().requestedObject && !L().filesPending &&
                                      !g_heldLookCount && !L().wornFileMoved);
    in.look1Target = look1Target;
    in.look1InForm = look1InForm;
    in.waitedMs = waitedMs;
    const std::uintptr_t next = kh2coop::Look0LendTarget(in, extras, n);
    if (next != L().target) {
        const std::uintptr_t was = L().target;
        const int wasPeer = L().targetPeer;
        OwnLimitGateLookDropped(next ? "look 0 lent to another copy" : "look 0 given back");
        L().lastPickedLook = 0;
        L().requestedObject = 0;
        L().filesPending = 0;
        ForgetBladeWait();
        L().target = next;
        if (next) {
            for (unsigned i = 0; i < n; ++i)
                if (extras[i].id == next) L().targetPeer = peers[i];
            ++g_look0Lends;
            if (lendLogged++ < 100)
                LogLine("form look: look 0 lent to peer %d's copy %p (peer %d holds look 1; canonical peer %d plain for %llu ms; "
                    "the extra waited %llu ms, %u lends)", L().targetPeer, reinterpret_cast<void*>(next),
                    look1Target ? g_looks[1].targetPeer : -1, canon, static_cast<unsigned long long>(in.canonPlainMs),
                    static_cast<unsigned long long>(waitedMs), g_look0Lends);
        } else {
            ++g_look0GiveBacks;
            static unsigned backLogged = 0;
            if (backLogged++ < 100)
                LogLine("form look: look 0 given back to the canonical peer's copy (peer %d's form ended and its copy %p is idle"
                    ", %u lends, %u given back)", wasPeer, reinterpret_cast<void*>(was), g_look0Lends, g_look0GiveBacks);
        }
    } else if (!next && look1Target && waitedFound && in.look0Idle) {
        // an extra waits and look 0 is idle but the rule says no: log which input holds it back (once per peer)
        int who = -1;
        for (unsigned i = 0; i < n; ++i)
            if (extras[i].inForm && extras[i].id != look1Target) { who = peers[i]; break; }
        if (who >= 0 && who != g_look0HeldPeer && heldLogged++ < 50) {
            g_look0HeldPeer = who;
            LogLine("form look: look 0 is not lent to peer %d yet: canonical peer %d %s (plain for %llu ms, need %llu), look 1 %s, "
                "waited %llu ms (need %llu)", who, canon, canonForm ? "is in a Drive Form" : "is plain",
                static_cast<unsigned long long>(in.canonPlainMs), static_cast<unsigned long long>(kh2coop::kLook0LendCanonPlainMs),
                look1InForm ? "is in a form" : "is finishing", static_cast<unsigned long long>(waitedMs),
                static_cast<unsigned long long>(kh2coop::kLook0LendWaitMs));
        }
    } else if (!waitedFound) {
        g_look0HeldPeer = -1;
    }
    if (!L().target) {
        canonWaitLogged = false;
        return;
    }
    if (canonForm && !canonWaitLogged) {  // cost of the lend: the canonical friend's Drive look waits
        canonWaitLogged = true;
        ++g_look0CanonWaits;
        static unsigned waitLogged = 0;
        if (waitLogged++ < 100)
            LogLine("form look: peer %d's Drive look waits (reason: look 0 is lent to peer %d, %u such waits)", canon,
                L().targetPeer, g_look0CanonWaits);
    } else if (!canonForm) {
        canonWaitLogged = false;
    }
    for (unsigned i = 0; i < n; ++i) {
        if (extras[i].id != L().target) continue;
        extraPose = poses[i];
        copy = extras[i].id;
        pose = &extraPose;
        L().targetMotion = poses[i].motion;
        return;
    }
}

// Desync log (puppet.cpp): the form the peer's body asks for (1-6, 0 = plain) and the one look 0 shows on `copy`. False
// when they can't be compared (no pose, capture, character body, look 0 elsewhere, fault).
bool FormSkinCompareForm(std::uintptr_t copy, const PeerPose* pose, int& wantedForm, int& shownForm) {
    __try {
        if (!copy || !pose || !pose->hasActor || pose->captured || !g_lookOn) return false;
        if (g_looks[0].target != copy) return false;
        if (CharacterBodyRow(Read<std::uint32_t>(copy + kSetObjectOffset))) return false;
        const int peerForm = FormIndexOf(pose->body);
        wantedForm = (peerForm >= 1 && peerForm <= kMaxFollowedForm) ? peerForm : 0;
        shownForm = FormIndexOf(g_looks[0].shownObject);
        if (shownForm > kMaxFollowedForm) shownForm = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void FormSkinFrameOfLook0(std::uintptr_t copy, const PeerPose* pose, bool roomGone);
void FormSkinFrame(std::uintptr_t copy, const PeerPose* pose, bool roomGone) {
    FormSkinFrameOfLook0(copy, pose, roomGone);
    if (g_lookOn) SecondLookFrame(roomGone);
}

void FormSkinFrameOfLook0(std::uintptr_t copy, const PeerPose* pose, bool roomGone) {
    UnloadPlacelessFiles("a frame");
    const bool firstFrame = !g_lookOn;
    if (firstFrame) ReadLookSwitches();
    GlowOnlyFrame(copy, pose, roomGone);

    PeerPose extraPose{};  // the lent copy's pose, kept for the whole frame
    if (g_look0LendOn) {  // 4+ players: look 0 may be lent to a waiting extra friend
        __try {
            Look0LendFrame(copy, pose, extraPose, roomGone);
        } __except (TraceLookException(GetExceptionInformation(), "look 0 lend")) {
            L().target = 0;
            Look0ResetLendState("exception in the look 0 lend");
            LogLine("form look: exception in the look 0 lend: look 0 back on the canonical copy");
        }
    }

    // No room or no copy: everything pending is dropped, except while the room is only paused behind a menu.
    if (roomGone || copy == 0) {
        if (roomGone) g_formBodiesStale = true;  // the next room may have another costume's form bodies
        if (!roomGone && ProxyResourceCloneActor()) {
            DropEarlyLook(copy);
            return;
        }
        if (L().lastPickedLook != 0 && L().lastPickedLook != L().baseObject) LogLine("form look: room changed or copy gone: look forgotten");
        ForgetPendingLook();
        return;
    }

    RequestLookFromPose(copy, pose);
}

// With 3+ players the look follows one player; other copies never change look, so their Drive shine would stay (solid
// white). On their form change, stop those effects a few times during the transition.
struct ExtraGlow {
    int form = -1;
    std::uint64_t at[3]{};
    unsigned left = 0;
    std::uint32_t lookChanges[2] = {0, 0};  // g_targetLookChanges at set-up: a change since ended the effects
    std::uint64_t wornSince = 0;    // when the peer's form byte became > 0 (0 = no form)
    bool heldWarned = false;
};
ExtraGlow g_extraGlow[kPartyPlayerCount];

void ExtraCopyGlowStep() {
    if (!PartyPlayersEnabled()) return;
    const std::uint64_t now = GetTickCount64();
    const int primary = PartyPlayersCanonicalPeer();
    // Look 0 can be on an extra copy too: targetLookOf finds its borrower; onExtra is only the second look (log text).
    const LookState& onExtra = g_looks[1];
    const auto targetLookOf = [](std::uintptr_t actor) {  // the look whose target is `actor`, -1 for none
        if (!actor) return -1;
        for (int k = 0; k < kLookCount; ++k)
            if (g_looks[k].target == actor) return k;
        return -1;
    };
    for (unsigned peer = 0; peer < kPartyPlayerCount; ++peer) {
        // The canonical peer goes through FormSkinFrame: no glow work, but its form changes are logged.
        const bool glowSkipped = static_cast<int>(peer) == primary;
        // The look's target copy too: its look can be refused (HeapTooFullFor); a look change since skips the passes.
        ExtraGlow& g = g_extraGlow[peer];
        const std::uintptr_t actor = PartyPlayerForPeer(peer);
        if (!actor) {
            g.form = -1;
            g.left = 0;
            continue;
        }
        PeerPose pose{};
        if (NetLinkPlayerNow(peer, pose) && pose.hasActor && !pose.captured && pose.form != g.form) {
            const int holder = onExtra.target && onExtra.targetPeer >= 0 ? onExtra.targetPeer :
                               (g_looks[0].target && g_looks[0].targetPeer >= 0 ? g_looks[0].targetPeer : primary);
            if (glowSkipped) {
                if (g.form >= 0)
                    LogLine("form look: peer %u's form %d -> %d (the canonical peer's copy; body form %d; the looks are on peer %d's copy)",
                        peer, g.form, static_cast<int>(pose.form), FormIndexOf(pose.body), holder);
            } else if (g.form >= 0) {
                const unsigned later = DriveStartForm(peer) ? 1200 : 0;  // a start plays to its end first
                g.at[0] = now + 300 + later;
                g.at[1] = now + 1200 + later;
                g.at[2] = now + 2600 + later;
                g.left = 3;
                g.lookChanges[0] = g_targetLookChanges[0];
                g.lookChanges[1] = g_targetLookChanges[1];
                LogLine("form look: peer %u's form %d -> %d: their copy's Drive shine is stopped (3 times) (body form %d; the look is on peer %d's copy)", peer,
                    g.form, static_cast<int>(pose.form), FormIndexOf(pose.body), holder);
            }
            g.form = pose.form;
            g.wornSince = pose.form > 0 ? now : 0;
            g.heldWarned = false;
        }
        if (g.wornSince && kh2coop::FormHeldTooLong(now - g.wornSince, g.heldWarned)) {
            g.heldWarned = true;
            LogLine("form look: peer %u has worn form %d for over 30 s (a stuck revert, or a long form: no other peer's Drive look can show while the one look is on this copy)",
                peer, g.form);
        }
        if (glowSkipped) continue;
        if (g.left && now >= g.at[3 - g.left]) {
            --g.left;
            const int wearer = targetLookOf(actor);
            if (wearer >= 0 && g.lookChanges[wearer] != g_targetLookChanges[wearer]) {
                g.left = 0;  // the look changed on this copy: its swap ended them (the counter of the look that wears it)
                continue;
            }
            DuplicateBodyEffects(actor, !BodyFxFollows(actor));
        }
    }
}

void FormSkinNoticeStep() {
    // Effect audit of a finished layout (no file moved for kAuditQuietMs, no placement call running).
    if (g_auditPending && g_placeDepth == 0 && GetTickCount64() - g_auditStamp >= kAuditQuietMs) RunEffectAudit();
    if (g_keybladeNoticeAt) {  // the pause menu's deferred Keyblade change: say so in the item window
        if (ChestSyncShowText("New Keyblade after the next room", 41)) {
            g_keybladeNoticeAt = 0;
        } else if (GetTickCount64() - g_keybladeNoticeAt > 10000) {
            g_keybladeNoticeAt = 0;
            InfoPanelNotice(L"The new Keyblade appears after the next room change.", 6000);
        }
    }
}

namespace {

// Test command: a form's look was asked for (0 = the copy's own).
void AnswerDebugLookRequest() {
    if (g_forcedForm < 0) return;
    const int debugForm = g_forcedForm;
    g_forcedForm = -1;
    RunGuarded([debugForm] {
        const std::uintptr_t clone = ProxyCloneActor();
        if (clone != 0) RegisterCopyForLook(clone);
        L().requestedObject = debugForm != 0 ? ObjectForForm(debugForm) : L().baseObject;
    });
}

// Slots marked for release go once nothing wants them any more.
void ReleaseUnwantedSlots() {
    if (!g_dropPending[0] && !g_dropPending[1]) return;
    const bool completed = RunGuarded([] {
        for (int slot = 0; slot < 2; ++slot) {
            if (g_dropPending[slot] && !SlotWanted(slot)) ClearLookSlot(slot);
        }
    });
    if (!completed) g_dropPending[1] = g_dropPending[0] = false;
}

// Our own Drive / Revert released the copy and set a timer; when it runs out the remembered look is asked for again.
void ReaskAfterOwnDriveOfLook() {
    if (L().reapplyAt == 0 || GetTickCount64() < L().reapplyAt) return;
    L().reapplyAt = 0;
    if (L().lastPickedLook == 0 || L().lastPickedLook == L().shownObject || L().requestedObject != 0) return;
    // ApplyWornLook refuses while our own loads are still running, so this simply waits.
    L().requestedObject = L().lastPickedLook;
    LogLine("form look:%s our own Drive / Revert is over: the copy gets object %#x's look back", LookTag(), L().lastPickedLook);
}
void ReaskAfterOwnDrive() {
    EachLook([](int) { ReaskAfterOwnDriveOfLook(); });
}

// Tries the pending look; it counts as done only if nobody changed the request in the meantime.
void TryPendingLookOfLook() {
    if (L().requestedObject == 0) return;
    // Not while the copy is sent back for a shuffle: the request waits.
    if (LookReleaseInProgress()) return;
    if (L().needBase) {  // both slots in use: this look leaves its form first, the request stays
        L().needBase = false;
        const std::uintptr_t copy = FormTarget();
        if (copy && FormIndexOf(L().shownObject) != 0) {
            const std::uint32_t base = LookFor(L().baseObject, copy), was = L().shownObject;
            const bool completedBase = RunGuardedLogged("sending a look back to its base body", [base] { ApplyWornLook(base); });
            LogLine("form look:%s the copy goes back to its base body (object %#x -> %#x) before object %#x's files load into "
                "its slot (%s)", LookTag(), was, base, L().requestedObject, completedBase ? "done" : "exception");
            return;
        }
    }
    if (L().exceptionRetryAt != 0 && GetTickCount64() < L().exceptionRetryAt) return;  // not in the same tick as the fault
    L().exceptionRetryAt = 0;
    const std::uint32_t asked = L().requestedObject;
    const bool completed = RunGuardedLogged("putting a look on", [asked] {
        if (ApplyWornLook(asked) && L().requestedObject == asked) L().requestedObject = 0;
    });
    if (completed) {
        if (L().requestedObject == 0) L().exceptionRetries = 0;
        return;
    }
    L().filesPending = 0;
    // The fault was caught: retry the same request after at least 1 s, at most twice per object. A failed ask can leave files
    // queued in a group with no table entry: only counted, not freed (the group may hold orphans that must stay).
    if (L().exceptionRetryObj != asked) {
        L().exceptionRetryObj = asked;
        L().exceptionRetries = 0;
    }
    if (kh2coop::layout_gate::ExceptionMayRetry(true, L().exceptionRetries)) {
        ++L().exceptionRetries;
        L().exceptionRetryAt = kh2coop::layout_gate::ExceptionRetryAt(GetTickCount64());
        unsigned untracked = 0;
        for (int slot = 0; slot < 2; ++slot)
            if (g_groupObject[slot] == 0) untracked += SlotEntryCount(slot);
        LogLine("form look:%s object %#x: exception; the look is asked again in %llu ms (try %u of %u; %u list entr%s in a slot with no "
            "table entry)", LookTag(), asked, static_cast<unsigned long long>(kh2coop::layout_gate::kExceptionRetryMinMs),
            L().exceptionRetries, kh2coop::layout_gate::kMaxExceptionRetries, untracked, untracked == 1 ? "y" : "ies");
        return;
    }
    if (L().requestedObject == asked) L().requestedObject = 0;
    LogLine("form look: object %#x: exception", asked);
}
void TryPendingLook() {
    EachLook([](int) { TryPendingLookOfLook(); });
}

bool IsPlayerClassBody(std::uintptr_t actor) {
    const std::uintptr_t row = Read<std::uintptr_t>(actor + 0x918);
    return IsObjectEntry(row) && Read<std::uint8_t>(row + 4) == 0;
}

// Log: our own weapons 1.5 s after a Drive / Revert replaced the body. Only player-class bodies (object type 0): other
// actor kinds can sit in that global, and reading their +0xD60 as weapons faults.
void LogOwnBodyWeapons() {
    const bool completed = RunGuardedLogged("with our weapons", [] {
        const std::uintptr_t own = Read<std::uintptr_t>(GameBase() + kPlayer);
        if (own != 0 && own != g_ourBodySeen) {
            g_ourBodySeen = own;
            g_ourWeaponLogAt = IsPlayerClassBody(own) ? GetTickCount64() + 1500 : 0;
        }
        if (g_ourWeaponLogAt == 0 || GetTickCount64() < g_ourWeaponLogAt) return;
        g_ourWeaponLogAt = 0;
        if (own != 0 && own == g_ourBodySeen && IsPlayerClassBody(own)) TraceWeaponSlots(own, "our own body");
    });
    if (!completed) g_ourWeaponLogAt = 0;
}

// An ended Keyblade's teardown empties its owner's slot (exe+0x3EF520, +0xD60 + 8 x slot); if that hits our live second
// Keyblade, write it back on the copy the look is on (not only the canonical one). Run each frame and before anything
// reads the slots for a layout, else the Keyblade is taken as removed by the game.
void PutBackSecondBladeOfLook() {
    if (L().extraBlade == 0) return;
    RunGuardedLogged("checking the second Keyblade", [] {
        const std::uintptr_t copy = FormTarget();
        // The reads stay lazy, in this order: slot, blade owner, blade state, the actor list.
        const bool slotEmptied = copy != 0 && copy == L().knownCopy &&
                                 Read<std::uintptr_t>(copy + kWeaponOffsets[1]) == 0 &&
                                 Read<std::uintptr_t>(L().extraBlade + 0xBF8) == copy &&
                                 !freed_actor::IsDying(Read<std::uint32_t>(L().extraBlade + 0x120)) &&
                                 ExtraBladeIsOurs();
        if (!slotEmptied) return;
        *reinterpret_cast<std::uintptr_t*>(copy + kWeaponOffsets[1]) = L().extraBlade;
        if (g_inWalkPutBack) ++g_walkPutBacks;
        LogLine("form look: the copy's second Keyblade %p put back at copy+0xD68 (an ended one's teardown cleared it; "
            "copy exe+0x%llX)", reinterpret_cast<void*>(L().extraBlade), static_cast<unsigned long long>(copy - GameBase()));
    });
}

void PutBackOurSecondBlade() {  // every live look's
    EachLook([](int) { PutBackSecondBladeOfLook(); });
}

// The weapon a taken-off Keyblade's end left in the copy's slot 1 (L().takenBladeSlotKeep), and our second Keyblade.
void RestoreSecondBladeSlotOfLook() {
    if (L().takenBladeSlotKeep.weapon) {
        RunGuardedLogged("checking the copy's slot after an ended Keyblade", [] {
            TakenBladeSlotKeep& k = L().takenBladeSlotKeep;
            const bool gone = !InActorList(k.endedBlade);
            if (gone && Read<std::uintptr_t>(k.copy + kWeaponOffsets[1]) == 0 && InActorList(k.weapon) &&
                Read<std::uintptr_t>(k.weapon + 0xBF8) == k.copy && !freed_actor::IsDying(Read<std::uint32_t>(k.weapon + 0x120))) {
                *reinterpret_cast<std::uintptr_t*>(k.copy + kWeaponOffsets[1]) = k.weapon;
                if (g_inWalkPutBack) ++g_walkPutBacks;  // the "PUT BACK IN WALK" log line counts this path too
                LogLine("form look: the copy's weapon %p put back at copy+0xD68 (the ended taken-off Keyblade's teardown "
                    "cleared it)", reinterpret_cast<void*>(k.weapon));
                k = TakenBladeSlotKeep{};
            } else if (gone || GetTickCount64() > k.until) {
                k = TakenBladeSlotKeep{};
            }
        });
    }
}
void RestoreSecondBladeSlot() {
    EachLook([](int) { RestoreSecondBladeSlotOfLook(); });
    PutBackOurSecondBlade();
}


// Lists the copy's effects and weapons a while after a look change. In a form it also stops old-body effects: a new room
// replays the form-appear motion, which restarts them.
void ListCopyAfterLookChangeOfLook() {
    if (L().effectListAt == 0 || GetTickCount64() < L().effectListAt) return;
    L().effectListAt = 0;
    RunGuardedLogged("with the copy's effects", [] {
        // The copy the look changed on (can be another friend's), while it is still live.
        const std::uintptr_t clone =
            L().lookCopy && (L().lookCopy == FormTarget() || L().lookCopy == ProxyCloneActor()) ? L().lookCopy : 0;
        if (clone == 0) return;
        LogLine("form look: 1.5 s after the look change (copy exe+0x%llX):",
            static_cast<unsigned long long>(clone - GameBase()));
        DuplicateBodyEffects(clone, L().shownObject != L().baseObject && !BodyFxFollows(clone));  // else his own game's list ends them (body_fx.cpp)
        TraceWeaponSlots(clone, "the copy");
    });
}
void ListCopyAfterLookChange() {
    EachLook([](int) { ListCopyAfterLookChangeOfLook(); });
}

}  // namespace

void FormSkinSpawnStep() {
    // Housekeeping that runs every frame.
    g_layoutMoves = nullptr;  // only ever set inside RetargetMovedFiles
    PutBackOurSecondBlade();  // also while files are held: the step returns early then
    FormSkinNoticeStep();
    if (g_rereadBartCount != 0) FollowRereadBarts();
    RunGuarded([] {
        FreeOldInstances();
        ExtraCopyGlowStep();
    });
    GlowOnlyStep();

    // A look whose files were moved is finished first; while files are still held, nothing else happens this frame.
    if (g_newLookFilesRead && IsLoaderQuiet()) g_newLookFilesRead = false;
    if (g_heldLookCount != 0 || AnyWornFileMoved()) {
        CompleteMovedLook();
        if (g_heldLookCount != 0) return;
    }
    if (g_newLookFilesRead) return;

    AnswerDebugLookRequest();
    ReleaseUnwantedSlots();
    ReaskAfterOwnDrive();
    TryPendingLook();
    if (AnyWornFileMoved()) {
        CompleteMovedLook();
        if (g_heldLookCount != 0) return;
    }
    LogOwnBodyWeapons();
    RestoreSecondBladeSlot();
    ListCopyAfterLookChange();
    // After every layout, check every copy Keyblade's motion set against the file list.
    static unsigned healedAtMove = 0;
    if (g_moveCount != healedAtMove) {
        healedAtMove = g_moveCount;
        FormLookHealStaleFiles("layout");
    }
}

std::uintptr_t FormLookEffectsOf(std::uintptr_t file) {
    __try {
        return BodyFilePax(file);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

std::uintptr_t FormLookPointActorEffects(std::uintptr_t actor, std::uintptr_t effectsFile) {
    if (!actor || !effectsFile) return 0;
    __try {
        const std::uintptr_t pax = BodyFilePax(effectsFile);
        if (!pax) return 0;
        const std::uintptr_t inst = actor + kActorEffects;
        if (Read<std::uintptr_t>(inst) == pax) return pax;
        // A linked group is stopped and unlinked first; unlinking one never linked would follow stale links.
        bool linked = false;
        std::uintptr_t group = Read<std::uintptr_t>(GameBase() + kEffects);
        for (int g = 0; group && g < 4096 && !linked; ++g) {
            linked = group == inst;
            group = ByHandle(Read<std::uint32_t>(group + 0x28));
        }
        if (linked) {
            Fn<void(__fastcall*)(std::uintptr_t)>(kFxStopAll)(inst);
            Fn<void(__fastcall*)(std::uintptr_t)>(kFxUnlink)(inst);
        }
        Fn<void(__fastcall*)(std::uintptr_t)>(kFxZero)(inst);
        Fn<void(__fastcall*)(std::uintptr_t, std::uintptr_t, std::int32_t)>(kFxFill)(inst, pax, 0);
        return Read<std::uintptr_t>(inst) == pax ? pax : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

const char* FormLookMovedFileFor(std::uintptr_t data, std::uintptr_t* newPlaceOut) {
    return MovedFileNameFor(data, newPlaceOut);
}

bool FormLookEffectInstanceLive(std::uintptr_t inst, std::uintptr_t group) {
    if (!inst) return false;
    bool live = false;
    __try {
        // The game reuses freed instances' places, so an address alone could name another effect: require listed, not ended, same
        // group (+0x10) and a particle system (+0x30; ending one without it follows a null).
        ForEachEffectInstance([&](std::uintptr_t i) {
            if (i == inst)
                live = !(Read<std::uint32_t>(i + 0xC) & 0x100000) && (!group || Read<std::uintptr_t>(i + 0x10) == group) &&
                       Read<std::uintptr_t>(i + 0x30) != 0;
        });
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return live;
}

}  // namespace kh2coop
