#pragma once
#include <cstdint>
namespace kh2coop {
void NativeConfigInit();
bool NativeConfigTitleTask(void* task);
// The online party's lobby: a real title-screen list dialog (the game's own, as the co-op settings use), no Python
// launcher needed. See party_save.hpp for what it shows.
bool NativeTitleDialogsReady();   // the dialog hooks are in
void NativeConfigTitleParty();    // open the lobby on the next title frame
void NativeConfigTitleSettings(); // open the co-op settings (the player's own settings) on the next title frame
bool NativeConfigTitleActive();   // a title dialog is open
bool NativeConfigTitleBusy();     // a title dialog is queued or open: a second request is ignored
void NativeConfigTitleClose();    // close it at the next frame (the leader's save is coming)
const std::uint8_t* NativeConfigMessage(int id);
// A player or friend name the menu font can show; a name with nothing showable becomes "<fallback> <number>".
void MenuSafe(const char* name, char* out, unsigned size, unsigned number, const char* fallback = "Friend");
// Plain text in the game's menu font (letters, digits, space and . - /; anything else shows as a space), 0-ended.
void NativeConfigEncode(const char* text, std::uint8_t* out, unsigned capacity);
// The option nearest to `value`: an ini value between two options shows as the nearer one, the same on the title's page
// and in the pause menu.
constexpr int NearestIndex(const int* values, int count, int value) {
    int best = 0;
    for (int i = 1; i < count; ++i) {
        const int d = values[i] - value, b = values[best] - value;
        if ((d < 0 ? -d : d) < (b < 0 ? -b : b)) best = i;
    }
    return best;
}
// A one-off title dialog with up to four rows (label and help line each); the chosen row, -1 for Back.
int NativeConfigTitleAsk(void* task, const char* heading, const char* const* labels, const char* const* helps,
                         unsigned count, unsigned initial);
}
