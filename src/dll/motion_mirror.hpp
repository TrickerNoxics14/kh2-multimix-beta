#pragma once
// Forwards Limit motions, reaction-command motions and spell casts to the other game so the stand-in for this player
// performs them too (details in motion_mirror.cpp). Setting KH2COOP_MIRROR_MOTIONS=0 on both PCs turns it off; the
// stand-in then simply idles during those moves.

#include <cstdint>

namespace kh2coop {

void MoveEchoInit(bool host);                   // installs the hooks; NetLinkInit calls it once the role is known
void MoveEchoSetRole(bool host);                // role change (title screen only): remember it and clear all queues
void MoveEchoOnPeerRestart(unsigned id);        // player id's game restarted: its event numbers start again, its queued events go
void MoveEchoOnPacket(const char* buf, int n);  // feeds a received "KH2M" packet
void MoveEchoFrame();                           // once per frame, on the game thread
// For the stand-in `actor`: true means "do not touch its motion this frame", because it is playing a motion that the
// peer's game sent us (from another archive) or the cast motion of a peer spell we cast on it. peerOtherBank and
// peerMotion carry the peer's pose: the "motion from another archive" flag and the motion number.
bool MoveEchoKeeps(std::uintptr_t actor, bool peerOtherBank, int peerMotion);
// True while the copy's last released spell hold's cast motion `poseMotion` is still what the sender's pose shows: the
// puppet then does not set it again (setting a spell's cast motion a second time frees its effects).
bool MoveEchoCastFinished(std::uintptr_t actor, int poseMotion);
// The cross-fade for the motion `actor` is given now: above 0 once, for the first one after a released spell hold.
float MoveEchoBlendAfterHold(std::uintptr_t actor);
// The PAX of the Limit file our own Sora played last (0: none yet): the effects of our Limit (hit_fx_mirror.cpp).
std::uintptr_t MoveEchoOwnLimitPax();
// The effect group the Limit of player `from` has here: their copy's, else its partner's; 0 before its first move.
std::uintptr_t MotionMirrorLimitEffects(std::uintptr_t copy, unsigned from);
// True while the script of a spell we recast on a stand-in is running; HP changes made then are thrown away.
bool MoveEchoCopySpellRunning();
// `attack` is one the host's enemy or object script makes for the command a friend pressed (land_rules::CopyAttack::HostStrike).
bool MoveEchoHostStrike(std::uintptr_t attack);
// True when `fn` is the C runtime's _purecall or a jump thunk to it (body_motion.cpp's setter pre-check).
bool MotionSlotIsPurecall(std::uint64_t fn);
// True when `actor` is a live actor the game may use as a capture grabber or victim (its +4 round-trips to itself, no
// 0xEFACCAFE fill in +0x230); false (logged, counted) when freed or reused memory. `role` names it in the log.
// KH2COOP_CAPTURE_GUARD=0 turns the check off (always true). trap_obj_motion_capture and every caller of the game's
// capture routine (exe+0x3C6CC0) go through it.
bool CaptureActorLive(std::uintptr_t actor, const char* role);
// True when a motion file or one clip in it is in memory (held_reader::IsLoadedBar).
bool MotionClipLoaded(std::uintptr_t clip);
void MoveEchoDropDeadMotion(std::uintptr_t controller);  // call before the game sets a motion: drops a destroyed one
// Called when the stand-in's cast trigger (actor +0xDA0) arrives at `record`. Answers true once per recast spell,
// while its script still runs.
bool MoveEchoCastTrigger(std::uintptr_t actor, std::uintptr_t record);
bool MoveEchoCasting(std::uintptr_t actor);  // true while we are recasting the peer's spell on `actor`
// While on, our own motions are not reported. grab_sync.cpp plays the host's grab on our Sora; reporting that motion
// back gave the host's copy a second grab motion and ended the grab on the host side.
void MoveEchoMute(bool on);
// With 3+ players a muted grab replay (grab_sync.cpp, OP_CAPTURE on our Sora) still reports that capture, to the
// non-host peers only: the host already played it on our copy, the other friends never saw our grab motions.
void MoveEchoCaptureToPeers(bool on);
void MoveEchoDebugCast(int slot);  // test command: our Sora casts the spell in slot 0-5, free of MP and menus

}  // namespace kh2coop
