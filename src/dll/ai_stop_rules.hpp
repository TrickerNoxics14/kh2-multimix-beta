// How the mod ends an AI thread whose script file was read again (no game). The game's Stop (exe+0x3E1410) frees
// thread+0x28 / +0x30 on every call without clearing them, and the per-frame reaper (exe+0x3C55F0) stops a flagged
// childless root thread itself: a mod Stop first is a double free (crash exe+0x19C4C5). The mod therefore only flags the
// thread and clears its exit label; the reaper tears it down once.
#pragma once

namespace kh2coop::ai_stop {

// "Ended" is not "never entered again". Only the per-frame run step (exe+0x3E1C80) skips an ended thread; the key entry
// (exe+0x3E1840, 35 callers) builds a context from thread[0] whatever the flag says, and the signal entry (exe+0x3E1790)
// even clears it. A thread ended at birth (Wisdom Form: the script has labels for neither key 0 nor key 1) keeps its old
// script pointer after a layout moves the file and faults in the context constructor (exe+0x3E13AF). So an ended thread is
// noted and shifted like a live one (noteEnded = false would skip it; only the tests pass that).
constexpr bool ShouldNoteSelf(unsigned flags, bool noteEnded = true) { return noteEnded || !(flags & 2); }
constexpr bool EndedFlag(unsigned flags) { return (flags & 2) != 0; }

}  // namespace kh2coop::ai_stop
