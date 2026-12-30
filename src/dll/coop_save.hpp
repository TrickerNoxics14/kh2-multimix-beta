#pragma once
// Co-op save file (see coop_save.cpp): LOAD (CO-OP) lists and
// writes it, while NEW GAME / LOAD still go to the player's normal Steam save.

namespace kh2coop {

void CoopFileInit();  // from OnInit, before TitleRowsInit

// Called from the title's confirm: true switches to the co-op save file from now on (opening it the
// first time, creating it as a copy of the Steam save); false switches back to the normal Steam save.
// Returns false when the co-op save file can't be used; the reason is written to the log.
bool CoopFileSelect(bool coop);
// CO-OP CONFIG's Copy My Saves Again, at the title: the co-op file is kept under a name with the date, and a new copy of the
// player's own saves takes its place. False: nothing changed.
bool CoopFileCopyAgain();
const wchar_t* CoopFileProblem();  // that reason, for the player

// Party (party_save.cpp): a member's LOAD (CO-OP) shows the leader's save, which is filed into an in-memory container
// (never written to disk). The leader's own co-op save file works as before.
void CoopFilePartySetMode(bool on);  // members: LOAD (CO-OP) opens the party container
// A party role ended or changed (the title only): member mode off, and the game's save store is ours again if it was the
// party's in-memory one (else a friend who left a party sees the old leader's save as 'corrupt').
void CoopFilePartyEnd(const char* why);
bool CoopFilePartyInject(const char* entryName, const void* data, int size);  // files the leader's save in memory
void* CoopFileCoopContainer();  // the co-op file's container (null before the first LOAD (CO-OP))
bool CoopFileIsParty(void* container);
int CoopFileSlotSize();  // bytes per save slot (0 while unknown)

}  // namespace kh2coop
