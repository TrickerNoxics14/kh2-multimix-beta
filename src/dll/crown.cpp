// Crown marking for the two co-op Soras.
//
// Sora's model has a small crown piece. Which crown it shows is a texture-animation pattern
// (0x9C gold, 0xA4 blank; 0x9A and 0x9B are copper and silver). The game normally derives the
// pattern from the Proofs stored in the save, so two players with different saves would see
// different crowns on the same character. This module forces one rule for everybody: the host's
// Sora is gold, every other player's Sora has no crown, and both games agree. Inside cutscenes
// the scene's own Sora is gold and its twin has none.
// Setting CROWN=0 in the settings file turns all of this off and the game decides as usual.
//
// Two hooks do the main work. One wraps the routine that picks the pattern when an actor is set
// up (it runs on every room load). The other wraps the cutscene command that lists which model
// parts to show, and removes the crown from a list that hides the body, so the crown does not
// float alone in a close-up. A per-frame pass handles what the hooks cannot see: the player's own
// actor after a Drive Form or model reload (its work pointer changes), the copies that stand for
// the other players, and the actors of running cutscenes.

#include <windows.h>

#include <cstdint>
#include <cstring>

#include "common.hpp"
#include "crown.hpp"
#include "cutscene_twin.hpp"
#include "form_look.hpp"
#include "party_link.hpp"
#include "party_players.hpp"
#include "puppet.hpp"
#include "offsets.hpp"

namespace kh2coop {

namespace {

using Addr = std::uintptr_t;

// Offsets from the executable's load address.
constexpr Addr RvaPickPattern = 0x3A9E20;       // void(actor): chooses the pattern from the save
constexpr Addr RvaApplyPattern = 0x3CD8A0;      // void(actor, pattern): sets the texture pattern
constexpr Addr RvaPartListCmd = 0x2D1310;       // void(cmd, task): cutscene command 0x0D, parts to show
constexpr Addr kFindSceneActor = static_cast<Addr>(::kh2coop::offsets::kFindSceneActor);  // int*(actorId): row {object, id, handle, ...} or null
constexpr Addr RvaSceneTablePtr = 0xB653E0;     // pointer to the scene actor rows
constexpr Addr RvaHandleToActor = 0x4AD270;     // Addr(handle): actor object or 0
constexpr Addr kListHead = static_cast<Addr>(::kh2coop::offsets::kListHead);        // pointer to the field actor of the player
constexpr Addr kInField = static_cast<Addr>(::kh2coop::offsets::kInField);        // byte, zero while a room is loading

constexpr Addr ActorWorkSlot = 0x7B0;  // actor -> its model work pointer
constexpr int SceneRowCount = 0x60;
constexpr int SceneRowSize = 40;

constexpr int PatternGold = 0x9C;
constexpr int PatternBlank = 0xA4;

constexpr int ObjectSceneSora = 571;  // Sora's body in cutscenes
constexpr int ObjectFieldSora = 84;   // Sora in the field

constexpr std::uint8_t SigPickPattern[16] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C,
                                             0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57};
constexpr std::uint8_t SigPartListCmd[13] = {0x40, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48,
                                             0x8B, 0xF9, 0x0F, 0xBF, 0x49, 0x04};

constexpr int PartLogBudget = 20;
constexpr int GeneralLogBudget = 100;
constexpr int HandleMemory = 64;  // crowned scene actors remembered (twins of six players included)

using PickPatternFn = void(__fastcall*)(Addr);
using ApplyPatternFn = void(__fastcall*)(Addr, int);
using PartListFn = void(__fastcall*)(Addr, Addr);
using SceneLookupFn = int*(__fastcall*)(int);
using HandleToActorFn = Addr(__fastcall*)(std::uint32_t);

PickPatternFn gOrigPick = nullptr;
PartListFn gOrigPartList = nullptr;

bool gActive = false;
bool gIsHost = false;

Addr gOwnActor = 0, gOwnWork = 0;
Addr gCloneActor = 0, gCloneWork = 0;
// Copies of the further players (three or four player sessions), indexed by player id.
Addr gMoreActor[kPartyPlayerCount] = {}, gMoreWork[kPartyPlayerCount] = {};

std::uint32_t gSeenHandles[HandleMemory] = {};
std::uint32_t gSeenCursor = 0;
std::uint32_t gLogCount = 0;
std::uint32_t gPartLogCount = 0;

int PatternForUs() { return gIsHost ? PatternGold : PatternBlank; }
int PatternForOther() { return gIsHost ? PatternBlank : PatternGold; }
// The crown of a copy depends only on whose it is: player 0 (the host) gold, all others blank, in
// every game. Leaving extra copies to the game's own pick made all of them gold when the save
// held every Proof.
int PatternForPlayer(int playerId) { return playerId == 0 ? PatternGold : PatternBlank; }

const char* PatternName(int pattern) { return pattern == PatternGold ? "gold crown" : "no crown"; }

bool CarriesCrown(int object) { return object == ObjectSceneSora || object == ObjectFieldSora; }

Addr WorkPtr(Addr actor) { return *reinterpret_cast<const Addr*>(actor + ActorWorkSlot); }

void ApplyPattern(Addr actor, int pattern) {
  reinterpret_cast<ApplyPatternFn>(GameBase() + RvaApplyPattern)(actor, pattern);
}

bool TakeLog() { return gLogCount++ < GeneralLogBudget; }

// ---- actor setup hook ----

// The pattern this actor must get, or -1 when the game's own choice stands. Reads game memory
// and may fault.
int ChoosePatternRaw(Addr actor) {
  if (actor == 0) return -1;
  if (actor == ProxyCloneActor()) return PatternForOther();
  const Addr head = *reinterpret_cast<const Addr*>(GameBase() + kListHead);
  if (actor == head && ProxyIsFieldPlayer(actor)) return PatternForUs();
  if (PartyPlayersEnabled()) {
    const int owner = PartyPeerForActor(actor);
    if (owner >= 0) return PatternForPlayer(owner);
  }
  return -1;
}

int ChoosePattern(Addr actor) {
  int result;
  __try {
    result = ChoosePatternRaw(actor);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    result = -1;
  }
  return result;
}

void __fastcall PickHook(Addr actor) {
  const int forced = ChoosePattern(actor);
  if (forced >= 0) {
    ApplyPattern(actor, forced);
    return;
  }
  gOrigPick(actor);
}

// ---- cutscene part list hook ----

// Edits one part list in place. Layout: u16 size at +0, s16 scene frame at +4, s16 actor id at
// +8, then s16 part numbers from +10, ended by -1. Part 0 is the body, part 1 the crown.
void StripCrownRaw(Addr cmd) {
  const auto* raw = reinterpret_cast<const std::uint8_t*>(cmd);
  const int cmdSize = *reinterpret_cast<const std::uint16_t*>(raw);
  const int frameNo = *reinterpret_cast<const std::int16_t*>(raw + 4);
  const int actorNo = *reinterpret_cast<const std::int16_t*>(raw + 8);

  const int* sceneRow = reinterpret_cast<SceneLookupFn>(GameBase() + kFindSceneActor)(actorNo);
  if (!sceneRow || !CarriesCrown(sceneRow[0])) return;

  auto* list = reinterpret_cast<std::int16_t*>(cmd + 10);

  // Measure the list without running past the end of the command.
  int length = 0;
  bool bodyShown = false, crownShown = false;
  while (10 + 2 * (length + 1) <= cmdSize && list[length] != -1) {
    if (list[length] == 0) bodyShown = true;
    if (list[length] == 1) crownShown = true;
    ++length;
  }
  if (bodyShown || !crownShown) return;

  // Compact the list without the crown entries and pad the freed tail with -1.
  int kept = 0;
  for (int pos = 0; pos < length; ++pos) {
    const std::int16_t part = list[pos];
    if (part != 1) list[kept++] = part;
  }
  for (int pos = kept; pos < length; ++pos) list[pos] = -1;

  if (gPartLogCount < PartLogBudget) {
    ++gPartLogCount;
    LogLine("crown: close-up at scene frame %d hides Sora's body (actor id %d): crown hidden with it", frameNo,
        actorNo);
  }
}

void StripCrown(Addr cmd) {
  __try {
    StripCrownRaw(cmd);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
  }
}

void __fastcall PartListHook(Addr cmd, Addr task) {
  StripCrown(cmd);
  gOrigPartList(cmd, task);
}

// ---- per-frame passes ----

// True when an actor differs from the remembered one, or its work pointer has changed.
bool Changed(Addr actor, Addr knownActor, Addr knownWork) {
  return actor != knownActor || WorkPtr(actor) != knownWork;
}

void MarkFieldActors() {
  const Addr exe = GameBase();
  if (*reinterpret_cast<volatile std::uint8_t*>(exe + kInField) == 0) {
    gOwnActor = 0;
    gCloneActor = 0;
    std::memset(gMoreActor, 0, sizeof(gMoreActor));
    return;
  }

  // The player's own Sora.
  const Addr own = *reinterpret_cast<const Addr*>(exe + kListHead);
  if (own != 0 && Changed(own, gOwnActor, gOwnWork) && ProxyIsFieldPlayer(own) && WorkPtr(own) != 0) {
    gOwnActor = own;
    gOwnWork = WorkPtr(own);
    const int look = PatternForUs();
    ApplyPattern(own, look);
    if (TakeLog()) LogLine("crown: our Sora: %s", PatternName(look));
  }

  // The copy standing for the other player.
  const Addr clone = ProxyCloneActor();
  if (clone != 0 && Changed(clone, gCloneActor, gCloneWork) && WorkPtr(clone) != 0 &&
      !FormSkinActorPending(clone)) {
    gCloneActor = clone;
    gCloneWork = WorkPtr(clone);
    const int look = PatternForOther();
    ApplyPattern(clone, look);
    if (TakeLog()) LogLine("crown: the other player's Sora copy: %s", PatternName(look));
  }

  if (!PartyPlayersEnabled()) return;
  const unsigned total = PartyPlayersExtraCount();
  for (unsigned slot = 0; slot < total; ++slot) {
    const int who = PartyPlayersExtraPeer(slot);
    if (who < 0 || who >= kPartyPlayerCount) continue;
    const Addr copy = PartyPlayerForPeer(static_cast<unsigned>(who));
    if (copy == 0 || copy == clone || !Changed(copy, gMoreActor[who], gMoreWork[who]) || WorkPtr(copy) == 0 ||
        FormSkinActorPending(copy))
      continue;
    gMoreActor[who] = copy;
    gMoreWork[who] = WorkPtr(copy);
    const int look = PatternForPlayer(who);
    ApplyPattern(copy, look);
    if (TakeLog()) LogLine("crown: player %d's Sora copy: %s", who + 1, PatternName(look));
  }
}

bool HandleSeen(std::uint32_t handle) {
  for (int slot = 0; slot < HandleMemory; ++slot)
    if (gSeenHandles[slot] == handle) return true;
  return false;
}

void MarkSceneActors() {
  const Addr exe = GameBase();
  const auto* table = *reinterpret_cast<const std::uint8_t* const*>(exe + RvaSceneTablePtr);
  if (!table) return;

  bool crownActorPresent = false;
  for (int index = 0; index < SceneRowCount; ++index) {
    const int* entry = reinterpret_cast<const int*>(table + index * SceneRowSize);
    if (!CarriesCrown(entry[0]) || entry[2] == 0) continue;
    crownActorPresent = true;

    const std::uint32_t handle = static_cast<std::uint32_t>(entry[2]);
    if (HandleSeen(handle)) continue;

    const Addr actor = reinterpret_cast<HandleToActorFn>(exe + RvaHandleToActor)(handle);
    if (actor == 0) continue;

    const bool isTwin = SceneDoubleIsTwin(entry[1]);
    const int look = isTwin ? PatternBlank : PatternGold;
    ApplyPattern(actor, look);
    gSeenHandles[gSeenCursor++ % HandleMemory] = handle;
    if (TakeLog())
      LogLine("crown: cutscene %s (actor id %d, object %d): %s", isTwin ? "twin" : "Sora", entry[1], entry[0],
          PatternName(look));
  }

  // With no crown actor left the scene is over, and the next one may reuse handle values.
  if (!crownActorPresent) std::memset(gSeenHandles, 0, sizeof(gSeenHandles));
}

}  // namespace

void CrownMarkInit(bool host) {
  const bool pickOk = InstallHook(RvaPickPattern, SigPickPattern, sizeof(SigPickPattern),
                                   reinterpret_cast<void*>(&PickHook), reinterpret_cast<void**>(&gOrigPick),
                                   "crown pick");
  gActive = pickOk && InstallHook(RvaPartListCmd, SigPartListCmd, sizeof(SigPartListCmd),
                                   reinterpret_cast<void*>(&PartListHook),
                                   reinterpret_cast<void**>(&gOrigPartList), "cutscene SeqPart");

  if (!gActive) {
    LogLine("crown: OFF: a hook failed");
    return;
  }
  CrownSetRole(host);
}

void CrownSetRole(bool host) {
  if (!gActive) return;
  gIsHost = host;
  std::memset(gSeenHandles, 0, sizeof(gSeenHandles));
  gSeenCursor = 0;
  // Drop everything remembered so the next field frame applies the crowns for the new role.
  gOwnActor = gOwnWork = 0;
  gCloneActor = gCloneWork = 0;
  std::memset(gMoreActor, 0, sizeof(gMoreActor));
  std::memset(gMoreWork, 0, sizeof(gMoreWork));
  LogLine("crown: %s", host ? "on: our Sora (host) gold, the friend's none" : "on: the host's Sora gold, ours (friend) none");
}

void CrownMarkFrame() {
  if (!gActive) return;
  __try {
    MarkFieldActors();
    MarkSceneActors();
  } __except (EXCEPTION_EXECUTE_HANDLER) {
  }
}

}  // namespace kh2coop
