#pragma once
// The co-op title row "LOAD (CO-OP)" (see title_menu.cpp for how it works).

namespace kh2coop {

void TitleRowsInit();  // call from OnInit; needs no peer, the row appears whenever the mod is loaded
bool TitleRowsOn();    // both title hooks are in; without them co-op stays off
void TitleRowsFrame(); // every frame: tells the player at the title when they aren't
// A party member's direct load of the leader's save (party_save.cpp): what a LOAD (CO-OP) confirm sets up, the co-op
// save file chosen and the coming pick taken as a co-op load (else the title turns co-op off as for a plain LOAD).
// False when the co-op save file can't be used.
bool TitleMenuMarkCoopLoad();
// The ONLINE page (with a party: its lobby) opens by itself the next time the title is up.
void TitleOpensOnline(bool on);

}  // namespace kh2coop
