// The co-op settings, for both pages that show them: the title's Co-op Config (native_config.cpp) and Co-op in the pause menu
// (coop_menu.cpp). Which there are, what is chosen and what a change does; lobby_page_layout.hpp draws them.
#pragma once

#include <cstdint>
#include <string>

#include "coop_page_rules.hpp"
#include "lobby_page_layout.hpp"

namespace kh2coop {

struct CoopSetting {
    const char *key, *label, *help;  // its name in kh2coop_player.ini, its line, the box under the page
    int fallback, count;
    const char* names[6];
    int values[6];
};
struct CoopSection {
    const char *name, *help;
    const CoopSetting* rows;
    int count;
};
const CoopSection& CoopPartyRules();  // the host's, for everybody (party_rules.hpp)
const CoopSection& CoopYourScreen();
const CoopSection& CoopSystem();      // on the title only: most of it is read at a start

int CoopSettingIndex(const CoopSetting& s);   // the choice in effect
bool CoopSettingFixed(const CoopSetting& s);  // the host's, and we are not the host
coop_page::Section CoopSectionUse(const CoopSection& section);  // for coop_page::Press: its lines can be changed, or only looked at
bool CoopSettingStep(const CoopSetting& s, int by);  // the choice before or after it, in effect and saved; false: it could not be saved, or the host decides
std::string CoopSettingHelp(const CoopSetting& s);

// The section's table on a page, the hand on `line` (-1: not in it), with the help that goes with it.
void CoopShowSection(lobby_page::Page& page, const CoopSection& section, int line, const char* failed = nullptr);
// Words for the box under a page, broken into its lines at spaces.
void CoopAddLines(std::vector<std::string>& out, const char* text);

// What the player pressed this frame, as the game's own menus read it: pad or keyboard, a held up or down repeats.
coop_page::Button MenuButton();
bool MenuStartPressed();
// The game's sound for what a button did, and a log line of where the hand is now.
void CoopPageAnswer(const char* menu, const coop_page::Hand& hand, coop_page::Step step);

}  // namespace kh2coop
