#pragma once
// Puts the other player's Drive Form on the copy we draw of them (see form_look.cpp).

#include <cstddef>
#include <cstdint>

namespace kh2coop {

struct PeerPose;

// From ProxyInit: the hook that keeps the copy's form files when our own Drive drops the Drive area.
void FormSkinInit();
// From ProxyFrame, after SubstituteFrame (same arguments): picks the look the copy should have from the peer's body.
void FormSkinFrame(std::uintptr_t copy, const PeerPose* pose, bool roomGone);
// Which Drive Form (1-10) an object is the body of, 0 when none.
int FormLookFormOf(std::uint32_t object);
// For the desync log: the form the peer's body asks for and the form `copy` shows (false = not comparable now).
bool FormSkinCompareForm(std::uintptr_t copy, const PeerPose* pose, int& wantedForm, int& shownForm);
// Called from the SpawnTask hook in spawn_sync.cpp, on the game thread, to apply a requested look change.
void FormSkinSpawnStep();
// With co-op off: only the deferred Keyblade change's notice (FormSkinSpawnStep runs it with co-op on).
void FormSkinNoticeStep();
// A remote body/weapon whose moved files are still being read must not step.
bool FormSkinActorPending(std::uintptr_t actor);
// Any hold open (outside a repair); and the diagnostic readers' skip test (counted and logged).
bool FormSkinAnyHeld();
bool FormSkinReadSkipped(std::uintptr_t actor, const char* door, std::uint32_t callerRva);
// Log only: the copy's motion controller names no live file's start (hit_hold_rules.hpp SetsAreExactStarts).
bool FormSkinControllerStale(std::uintptr_t actor);
// limit_sync.cpp's detour of the Limit-resource reload asks before calling the original: true = skip this frame (the
// copies' looks are being released before the reload's drop(5000); the game calls the reload again).
bool FormLookLimitReloadWaits();
// Files (group >= 5000) our own old body and Keyblades still hold (the debug summon pick waits for 0).
std::size_t FormLookOwnLingeringFiles();
// From the per-actor update hook, for an actor FormSkinActorPending holds: what its skipped update must still do (its
// ended effects let go).
void FormSkinHeldStep(std::uintptr_t actor);
// From the per-actor update hook, right after the game's update of `actor`: when it is an ended Keyblade of ours, the
// copy's slot its teardown emptied is put back before the effect task of the same frame reads it.
void FormSkinAfterActorUpdate(std::uintptr_t actor);
// Whether a file group is one of the copy's look groups, whose files we follow when a layout moves them
// (spawn_sync.cpp's loads outside a room change don't wait for those).
bool FormSkinFollowsGroup(int group);
// True when one of our own actors (never a look copy) holds the loaded file entry `file`; *holderOut = that actor. For
// spawn_sync.cpp BlockingFile: a look group's file our own body wears must not be moved by a host-world load.
bool FormLookOwnHoldsFile(std::uintptr_t file, std::uintptr_t* holderOut);
// Test command 18, 'formlook <form>': the copy switches to that Drive Form's model, texture and motions (0 returns it to Sora),
// and stays that way until the peer's body changes.
void FormSkinDebug(int form);
// Debug command 48 ('limitreload'): logs the Limit-resource reload's view (eligible Limit records, their files listed
// or not, would it shuffle) and the files of groups 5000-5099. Read-only.
void FormLookDebugLimitReload();
// Debug command 53: the game's drop(5000) through our hook, as its Limit reload and FormLookFreeLimitAreaForStandIn
// do, when that is safe (loader quiet, no Limit running, our Sora in no Drive Form).
void FormLookDebugDropDriveArea();
// A friend's summon stand-in needs the Drive / Limit area (groups 5000-5099): frees it as the game's Limit reload
// would when that reload never will (no Limit record eligible) and it is safe (loader quiet, no Limit running, our Sora
// in no Drive Form). True when it dropped (summon_sync.cpp asks before a stand-in's files are loaded).
bool FormLookFreeLimitAreaForStandIn(unsigned obj);
// True when `bytes` more files would fit in the Drive / Limit area where the layout stands now with the game's top
// blocks' share (FileHeapReserve) kept free under the file heap's floor; `spare` = the room left then. True too when the
// heap can't be read or the room checks are off (KH2COOP_LOOK_ROOM_CHECK=0).
// summon_sync.cpp asks before a friend's summon stand-in's files are loaded.
bool FormLookDriveAreaFits(std::uint64_t bytes, long long& spare);
// Logs once what groups 5000-5099 hold, their reservation, which gate stopped
// FormLookFreeLimitAreaForStandIn from freeing the area, and the files in it. Read-only; call when a stand-in's files
// were not asked for. `spare` is what FormLookDriveAreaFits reported.
void FormLookReportStandInRoom(unsigned obj, std::uint64_t bytes, long long spare);
// True when a mod file load may go out now (loader quiet, no ended Keyblade of ours waiting, and 250 ms since the last
// mod load); ModLoadSent() right after a load went out. Game thread only.
bool ModLoadGateOpen();
// A copy wears a form look, a look is loading, or a release is under way (limit_preload waits).
bool FormLookCopyBusy();
void ModLoadSent();
// A file asked for in the field is only listed; this lays the heap out and starts the reads (and calls ModLoadSent). While a
// room loads the game does it by itself.
void ModLoadStart();
// From the AI script runner (exe+0x41B400), before a thread runs: if its script pointer still points where its
// owner's model file was before a file move, it is moved to where the file went.
void FormSkinRebaseAiThread(std::uintptr_t thread);
// An actor's own effect group (actor +0x80) takes the PAX of an effects file (a .a.us BAR's entry 0x12) in the game's
// own order, as the copy's look does: a summon stand-in's motions then start their effects. The PAX now in the group,
// 0 when the file has none or it faulted. Game thread only.
std::uintptr_t FormLookPointActorEffects(std::uintptr_t actor, std::uintptr_t effectsFile);
// The effects (PAX) inside a loaded "obj/X.a.us"; 0 when it has none.
std::uintptr_t FormLookEffectsOf(std::uintptr_t file);
// True while an effect instance (what exe+0x2C6B30 returns) is in the game's instance list (exe+0xB1D988), not ended,
// still on `group` (its +0x10; 0: any) and with its particle system: safe to end it then.
bool FormLookEffectInstanceLive(std::uintptr_t inst, std::uintptr_t group = 0);

// For the actor-free hook: remembers an ending actor's controller file words (+0x158 / +0x160) and model pointer
// (+0xA88) so a skipped release can name it, and writes them with the file each lies in into `out` ("" on a fault).
// Game thread.
void FormLookNoteEndingActor(std::uintptr_t actor, char* out, std::size_t size);
// Before a room follow's teardown: the running Limit object's file handle is cleared when its file is gone, and the
// copies' file pointers that no entry covers are repaired or logged. Game thread.
void FormLookHealStaleFiles(const char* why);
// For the crash log: the name of the file that moved away from the place holding `data` (the last 256 moves), "-"
// when none did; *newPlaceOut gets where that address went. Read-only, safe from the crash handler.
const char* FormLookMovedFileFor(std::uintptr_t data, std::uintptr_t* newPlaceOut);
// One log line with the model heap's state (holes, largest hole, bytes in use, old render instances waiting and left
// alive) at an own form change: it shows whether the old body and the new body are in the heap together.
void FormLookModelHeapCensus(const char* why);
// Called by the model heap's maker (model_heap_grow.cpp) with the final buffer [lo, hi) before the allocator is made
// in it: unlinks every render instance of the game's list (exe+0xAC7858) that lies in the buffer, and drops queued old
// instances and dying Keyblades there by address; logs one line per make. Game thread.
void FormLookPurgeInstanceRange(std::uintptr_t lo, std::uintptr_t hi, unsigned make, const char* what);

}  // namespace kh2coop
