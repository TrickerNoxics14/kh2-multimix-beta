#pragma once
// Each friend's own character in the host's playthrough (own_character.cpp).

#include <cstdint>

namespace kh2coop {

void OwnCharacterInit();

// Host: the playthrough of the save it plays (made when first asked for: a new game, or a slot loaded the first time).
std::uint32_t OwnCharacterHostPlaythrough();
void OwnCharacterHostNewGame();         // the party's NEW GAME: a new playthrough
void OwnCharacterHostLoaded(int slot);  // a save slot loaded at the title: that slot's playthrough
void OwnCharacterNewSaveFile();         // the co-op save file was just made: no slot keeps an old playthrough
void OwnCharacterHostSaved(int slot);   // saved into a slot: it now holds this playthrough

// Friend: the host's playthrough, from its save offer (newGame false) or its NEW GAME (true).
void OwnCharacterSetHostPlaythrough(std::uint32_t id, bool newGame);
// Friend: the save our title is loading now is the host's (party_save.cpp, its pick of the host's save), or not.
void OwnCharacterHostSaveLoading(bool loading);
// A save has just been loaded (before the first room builds our Sora). The host's: our own character in this
// playthrough is put back over it, true. Any other: false.
bool OwnCharacterPutBack();
// A friend: its munny and battle items are kept with the host's save of sum `save` (KeepPurse), and put back when that
// save is the one loaded (PutBackPurse, after OwnCharacterPutBack). Whose saves count: own_gear.cpp, as for the gear.
void OwnCharacterKeepPurse(std::uint32_t save);
void OwnCharacterPutBackPurse(std::uint32_t save);
void OwnCharacterAtTitle();  // the title's menu came up: no save of the host's is loaded any more
// The host playthrough whose save is loaded here, which our gear files follow (0: the host, alone, or our own save).
std::uint32_t OwnCharacterGearKey();
// May those files be written now (own_rules::MayKeep)?
bool OwnCharacterMayKeep();
// Every 2 s in the field with no menu open (own_gear.cpp's check): a friend keeps its character in this playthrough.
void OwnCharacterKeep();

}  // namespace kh2coop
