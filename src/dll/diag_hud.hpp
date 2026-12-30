#pragma once
// Live diagnostics overlay: a small translucent window of its own, placed over the left side of the game's
// window, showing link health and co-op state. It is not part of the game's picture, so it needs windowed or
// borderless mode. F3 toggles it; DIAG_HUD=1 in kh2coop_player.ini starts it visible.

namespace kh2coop {

void InfoPanelInit();   // from OnInit: reads DIAG_HUD, starts the panel's own thread
// A short message at the top centre, panel or not: in the game's own letters (notice.cpp), in a box of ours while the game
// draws nothing (a movie, a load). Any thread.
void InfoPanelNotice(const wchar_t* text, unsigned milliseconds);
constexpr int kNoticeLetters = 128;  // with the ending zero
bool InfoPanelNoticeNow(wchar_t (&text)[kNoticeLetters]);  // the message that is up now
void InfoPanelLobby(const wchar_t* const* lines, int count);  // the party lobby panel on the title screen (count 0 = off)
void InfoPanelFrame();  // from OnFrame (game thread): gathers the numbers a few times a second
void InfoPanelShow(bool shown);  // show or hide the panel now (as F3 does; the pause menu's Connection Panel row)
bool InfoPanelShown();

}  // namespace kh2coop
