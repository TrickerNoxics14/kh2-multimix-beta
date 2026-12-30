#pragma once
// The ONLINE button on the title screen: a second button beside GAME SETTINGS, on the left, that opens the party lobby.
//
// It is drawn by the game's own title layout. We cannot ship a changed title.2ld (a file replaced through the mod loader
// loses its HD textures and the title draws garbage), so the layout is changed in memory: the game's layout loader
// (exe+0x2EC3B0) is handed a copy of the loaded title layout with the button's entries added (title_layout.cpp). The
// button's picture (the game's own key or pad sign, the word ONLINE) is a strip painted into the HD title textures by
// tools/make_title_label.py (tools/title_button.py). Only where the online party can work: nothing changes otherwise.

#include <cstdint>

namespace kh2coop {

void TitleButtonInit();      // from OnInit after PartySaveInit: hooks the layout loader when the online party is on
bool TitleButtonShown();     // the title layout has the button
bool TitleButtonPressed();   // once per press of its key (O) or pad button (Triangle / Y); poll every title frame
// The buttons held on every pad right now (the game's raw pad records: up 0x10, right 0x20, down 0x40, left 0x80,
// Triangle 0x1000...), for the title's code picker.
std::uint16_t TitleRawPad();

}  // namespace kh2coop
