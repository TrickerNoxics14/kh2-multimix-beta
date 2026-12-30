#include "coop_settings.hpp"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "controller_names.hpp"
#include "diag_hud.hpp"
#include "name_tags.hpp"
#include "native_config.hpp"
#include "party_link.hpp"
#include "party_rules.hpp"
#include "session_cap_rules.hpp"

namespace kh2coop {
namespace {

// A key of the party's rules is party_rules.cpp's (its value, who may change it); every other one is the player's own in
// kh2coop_player.ini, which the part it belongs to reads again every two seconds or at the next start.
const CoopSetting kRules[]{
    {"ENEMY_SCALE", "Enemy HP", "Enemies take more hits for each extra player. Applies now.", 50, 4,
        {"Normal", "Up 50", "Up 100", "Up 200"}, {0, 50, 100, 200}},
    {"AUTO_ATLANTICA", "Auto Atlantica", "The music stages in Atlantica count as passed. Applies now.", session_cap::kAutoAtlanticaDefault, 2,
        {"On", "Off"}, {1, 0}},
    // the beta has no Invincible: the last one, so that its section is one shorter
    {"INVINCIBLE", "Invincible", "HP and the Drive gauge stay full for every player. Applies now.", 0, 2, {"Off", "On"}, {0, 1}},
};
const CoopSetting kScreen[]{
    {"NAME_TAGS", "Name Tags", "The names of the other players over their heads, in their colors. Applies now.", kNameTagsDefault, 2,
        {"Off", "On"}, {0, 1}},
    {"SPECTATE", "Spectate", "While you are down your camera follows a teammate. [L1] or [R1] switches. Applies now.", 1, 2,
        {"On", "Off"}, {1, 0}},
    {"CUTSCENE_TWIN", "Players in Scenes", "The other players stand beside you in story scenes. From the next scene on.", 1, 2,
        {"On", "Off"}, {1, 0}},
    {"DIAG_HUD", "Connection", "A small panel on the left with your ping and the link. F3 shows and hides it too.", 0, 2,
        {"Off", "On"}, {0, 1}},
    {"MY_NAME_IN_MENUS", "Name in Menus", "Your own name in the menus or the name of your character. From the next menu on.", 0, 2,
        {"Character", "My Name"}, {0, 1}},
};
const CoopSetting kSystem[]{
    {"PAD", "Controller", "", -1, 6, {"Any", "Keyboard", "Pad 1", "Pad 2", "Pad 3", "Pad 4"}, {-1, -2, 0, 1, 2, 3}},
    {"XINPUT_ONLY", "Pad Types", "If your controller does not respond, try the other one. From the next start on.", 0, 2,
        {"All", "XInput Only"}, {0, 1}},
    {"BACKGROUND", "Pad in Background", "Your controller works while another window is in front. From the next start on.", 1, 2,
        {"On", "Off"}, {1, 0}},
    {"TITLE_SKIP", "Title Skip", "The game starts right at its title menu. From the next start on.", 1, 2, {"On", "Off"}, {1, 0}},
    {"ACHIEVEMENTS", "Achievements", "Steam achievements can unlock while co-op is on. From the next start on.", 1, 2, {"Off", "On"}, {0, 1}},
};
constexpr int kPadChoices = 6, kPadFirstSlot = 2;  // Any and Keyboard stand before the controllers

template <int N>
constexpr int CountOf(const CoopSetting (&)[N]) { return N; }

int RuleOf(const CoopSetting& s) {  // which of the party's rules it is; -1: none
    for (int r = 0; r < static_cast<int>(PartyRule::Count); ++r)
        if (!std::strcmp(s.key, PartyRuleKey(static_cast<PartyRule>(r)))) return r;
    return -1;
}
bool IsPad(const CoopSetting& s) { return !std::strcmp(s.key, "PAD"); }

// The controllers that are connected right now, a bit per XInput slot (GetProcAddress is not routed through the game's import hook).
unsigned PadsThere() {
    using GetState = DWORD(WINAPI*)(DWORD, void*);
    static unsigned mask = 0;
    static ULONGLONG at = 0;
    const ULONGLONG now = GetTickCount64();
    if (at && now - at < 1000) return mask;  // asking for an empty slot is slow
    at = now;
    mask = 0;
    const HMODULE xinput = GetModuleHandleW(L"XINPUT1_4.dll");
    const auto get = xinput ? reinterpret_cast<GetState>(GetProcAddress(xinput, "XInputGetState")) : nullptr;
    for (DWORD i = 0; get && i < 4; ++i) {
        unsigned char state[16]{};
        if (get(i, state) == ERROR_SUCCESS) mask |= 1u << i;
    }
    return mask;
}

// Which of a setting's choices the table shows: all of them; of the controllers those that are there, and the chosen one.
int Offered(const CoopSetting& s, int chosen, int (&index)[6]) {
    int n = 0;
    for (int i = 0; i < s.count; ++i)
        if (!IsPad(s) || i < kPadFirstSlot || i == chosen || (PadsThere() >> (i - kPadFirstSlot) & 1u)) index[n++] = i;
    return n;
}

// This start got another choice from outside (the environment wins over the player's file).
bool StartDiffers(const CoopSetting& s) {
    char env[48], now[16];
    std::snprintf(env, sizeof(env), "KH2COOP_%s", s.key);
    return GetEnvironmentVariableA(env, now, sizeof(now)) > 0 && std::atoi(now) != s.values[CoopSettingIndex(s)];
}

}  // namespace

const CoopSection& CoopPartyRules() {
    static const CoopSection full{"Party Rules", "What counts for everyone in the party. The host decides.", kRules, CountOf(kRules)};
    static const CoopSection beta{full.name, full.help, kRules, CountOf(kRules) - 1};
    return BetaBuild() ? beta : full;
}
const CoopSection& CoopYourScreen() {
    static const CoopSection s{"Your Screen", "What only you see. Every player has their own.", kScreen, CountOf(kScreen)};
    return s;
}
const CoopSection& CoopSystem() {
    static const CoopSection s{"System", "Your controller and how the game starts.", kSystem, CountOf(kSystem)};
    return s;
}

int CoopSettingIndex(const CoopSetting& s) {
    const int rule = RuleOf(s);
    if (rule >= 0) return NearestIndex(s.values, s.count, PartyRuleValue(static_cast<PartyRule>(rule)));
    if (!std::strcmp(s.key, "DIAG_HUD")) return NearestIndex(s.values, s.count, InfoPanelShown() ? 1 : 0);  // F3 changes it too
    // The saved choice, not this start's: with the environment's, a press saves a value that is never read back and the
    // line sticks. StartDiffers says so in its help.
    char name[48];
    std::snprintf(name, sizeof(name), "KH2COOP_%s", s.key);
    return NearestIndex(s.values, s.count, SavedPlayerSettingInt(s.key, SettingInt(name, s.fallback)));
}

bool CoopSettingFixed(const CoopSetting& s) { return RuleOf(s) >= 0 && PartyRulesSetByHost(); }
coop_page::Section CoopSectionUse(const CoopSection& section) {
    return {CoopSettingFixed(section.rows[0]) ? coop_page::Use::kLook : coop_page::Use::kChange, section.count};
}

bool CoopSettingStep(const CoopSetting& s, int by) {
    if (CoopSettingFixed(s)) return false;
    int index[6];
    const int now = CoopSettingIndex(s), n = Offered(s, now, index);
    int at = 0;
    while (at < n && index[at] != now) ++at;
    const int next = index[coop_page::Wrapped(at + by, n)], value = s.values[next];
    const int rule = RuleOf(s);
    const bool saved = rule >= 0 ? PartyRuleSet(static_cast<PartyRule>(rule), value) : SetPlayerSetting(s.key, value);
    if (!std::strcmp(s.key, "DIAG_HUD")) InfoPanelShow(value == 1);
    LogLine("coop settings: %s = %d (%s)", s.key, value, saved ? "saved" : "NOT saved: the ini can't be written");
    return saved;
}

std::string CoopSettingHelp(const CoopSetting& s) {
    if (CoopSettingFixed(s)) return "The host decides this for everyone in the party.";
    if (StartDiffers(s)) return "This start of the game was given another choice. Yours counts again from the next start on.";
    if (!std::strcmp(s.key, "INVINCIBLE") && NetLinkPartyHasBeta())
        return "HP and Drive stay full for every full player. Not for beta players. Applies now.";
    if (!IsPad(s)) return s.help;
    const int slot = s.values[CoopSettingIndex(s)];
    if (slot == -2) return "Only the keyboard and the mouse. Every controller is left alone. From the next start on.";
    if (slot < 0) return PadsThere() ? "The game takes the controller that is there. From the next start on." : "No controller is connected right now. From the next start on.";
    char name[64], text[160];
    ControllerName(static_cast<unsigned>(slot), name, sizeof(name));
    std::snprintf(text, sizeof(text), "Only pad %d: %s. From the next start on.", slot + 1, PadsThere() >> slot & 1u ? name : "it is not connected right now");
    return text;
}

void CoopAddLines(std::vector<std::string>& out, const char* text) {
    constexpr std::size_t kWidth = 54;  // letters in a line of the page's box, up to Mickey's mark
    const std::string s = text;
    std::size_t at = 0;
    while (at < s.size()) {
        std::size_t end = s.size();
        if (end - at > kWidth) {
            end = s.rfind(' ', at + kWidth);
            if (end == std::string::npos || end <= at) end = at + kWidth;
        }
        out.push_back(s.substr(at, end - at));
        at = end;
        while (at < s.size() && s[at] == ' ') ++at;
    }
}

void CoopShowSection(lobby_page::Page& page, const CoopSection& section, int line, const char* failed) {
    for (int i = 0; i < section.count; ++i) {
        const CoopSetting& s = section.rows[i];
        lobby_page::Setting row;
        row.label = s.label;
        row.dim = CoopSettingFixed(s);
        int index[6];
        const int now = CoopSettingIndex(s), n = Offered(s, now, index);
        for (int k = 0; k < n; ++k) {
            if (index[k] == now) row.chosen = k;
            const bool narrow = n > 4 && index[k] == 1 && IsPad(s);  // with every controller there "Keyboard" has no room
            row.options.push_back(narrow ? "Keys" : s.names[index[k]]);
        }
        page.settings.push_back(row);
    }
    page.row = line;
    if (failed) CoopAddLines(page.notice, failed);
    else if (line >= 0 && line < section.count) CoopAddLines(page.help, CoopSettingHelp(section.rows[line]).c_str());
    else if (section.count && CoopSettingFixed(section.rows[0])) CoopAddLines(page.help, "The host decides these for everyone in the party.");
    else CoopAddLines(page.help, section.help);
}

// The list reads pad 0's words (exe+0x39B780(0): held, pressed, -, pressed or repeated) and, while there is one, a second
// source's (*(exe+0xBEE668)). The bits are the same for every pad and keyboard: the game has settled before which button
// is Confirm (exe+0x2F969D). A list holds masks for its directions too, but Config's has none for left and right.
coop_page::Button MenuButton() {
    using coop_page::Button;
    constexpr std::uintptr_t kPadWords = 0xBF31A0, kSecondWords = 0xBEE668;
    constexpr std::uint64_t kConfirm = 1u << 2, kBack = 1u << 3, kUp = 1u << 4, kDown = 1u << 5, kLeft = 1u << 6, kRight = 1u << 7;
    std::uint64_t pressed = 0, repeated = 0;
    __try {
        const auto read = [&](std::uintptr_t words) {
            if (!words) return;
            pressed |= reinterpret_cast<const volatile std::uint64_t*>(words)[1];
            repeated |= reinterpret_cast<const volatile std::uint64_t*>(words)[3];
        };
        read(GameBase() + kPadWords);
        read(*reinterpret_cast<const volatile std::uintptr_t*>(GameBase() + kSecondWords));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return Button::kNone;
    }
    if (pressed & kConfirm) return Button::kConfirm;
    if (pressed & kBack) return Button::kBack;
    if (repeated & kUp) return Button::kUp;
    if (repeated & kDown) return Button::kDown;
    if (pressed & kLeft) return Button::kLeft;
    if (pressed & kRight) return Button::kRight;
    return Button::kNone;
}

bool MenuStartPressed() {
    return (*reinterpret_cast<const volatile std::uint64_t*>(GameBase() + 0xBF31A8) >> 8 & 1u) != 0;
}

void CoopPageAnswer(const char* menu, const coop_page::Hand& hand, coop_page::Step step) {
    using coop_page::Does;
    constexpr int kMoved = 1, kPicked = 2, kBack = 3;  // the game's menu sounds
    if (step.does == Does::kNothing) return;
    const int sound = step.does == Does::kMoved || step.does == Does::kStep     ? kMoved
                      : step.does == Does::kLeft || step.does == Does::kClosed ? kBack
                                                                               : kPicked;
    reinterpret_cast<std::uint32_t(__fastcall*)(int, char)>(GameBase() + 0x2EB740)(sound, 1);
    static const bool bench = SettingInt("KH2COOP_VPAD_LOG", 0) == 1;
    if (bench) LogLine("coop page: %s, section %d line %d (%d)", menu, hand.section, hand.line, static_cast<int>(step.does));
}

}  // namespace kh2coop
