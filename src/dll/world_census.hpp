#pragma once
// Script-call hooks and optional diagnostic logs (actor census, call log).
// The logs are off by default; see world_census.cpp for the KH2COOP_* switches.

#include <cstdint>

namespace kh2coop {

void ScriptCensusInit();   // from OnInit, once the settings are loaded
void ScriptCensusFrame();  // called from OnFrame while co-op runs (game thread)
// The game's own function for a script call table/index (while the hooks are installed our thunk occupies the slot).
void* ScriptCensusTrapReal(int table, int index);
// Name of a script call table/index ("trap_..."), or "?" if it is not in the table.
const char* ScriptCensusTrapName(int table, int index);
// The actor whose script is running right now, or 0.
std::uintptr_t ScriptCensusScriptActor();
// For the crash logger and the boss scene log: writes the script calls still active on this thread (name, arguments, owning actor).
void ScriptCensusLogCrashCall();
// The actor whose script created `a` (for example through trap_sysobj_appear), or 0. Only recorded while one brain
// or the census is on.
std::uintptr_t ScriptCensusMadeBy(std::uintptr_t a);

// How many effect-ending script calls the live-effect check refused / let through (for the status line).
std::uint32_t ScriptCensusDeadEffectKills();
std::uint32_t ScriptCensusLiveEffectKills();
// Ending calls let through on an effect the game had already ended (+0x30 == 0); and the per-actor tally of one
// script owner (calls refused, ended-effect kills let through, exe offset of its newest refused slot).
std::uint32_t ScriptCensusEndedEffectKills();
void ScriptCensusEffectKillsOf(std::uintptr_t actor, std::uint32_t* refused, std::uint32_t* endedLetThrough, std::uint32_t* lastRefusedSlot);
// The actor-free hook / friend-cell watcher tell the census an actor of the party's side is gone (anyTeam: skip the
// team test); script calls that still name it are left out.
void ScriptCensusNoteFreedActor(std::uintptr_t actor, const char* how, bool anyTeam);

}  // namespace kh2coop
