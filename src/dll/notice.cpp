// Votes, invites, "Not saved!": short messages on any screen of the game, in its own letters.
//
// A box of Windows' own floating over the game (diag_hud.cpp) never looks like the game, and a real full screen does not
// show it. It is used only for a movie or a load, when the game draws no 2D list.
//
// The text goes behind the frame's last 2D list, so it stands over a menu too. A dark copy around it keeps it readable
// on a bright room.
//
// The place is one the screen leaves free: the top centre, right of a full-screen menu's heading, under a title dialog's box.
//
// A pause keeps the last picture of the game, with the message that was up in it: another one goes below that one.
#include "notice.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

#include "common.hpp"
#include "diag_hud.hpp"
#include "lobby_page.hpp"
#include "name_tags.hpp"
#include "native_config.hpp"
#include "notice_rules.hpp"
#include "offsets.hpp"

namespace kh2coop {

namespace {

constexpr int kLines = 3, kFree = 2;  // the places have room for two; the third is for a very long name
constexpr int kStep = 19;
constexpr int kSizes[] = {0x13, 0x11, 0x0F};  // the first with which it takes two lines
constexpr float kRoom = 420.0f;
struct Place {
    int x, y;
    bool operator==(const Place&) const = default;
};
constexpr Place kTopCentre{256, 26}, kBesideHeading{374, 6}, kUnderDialog{330, 362};
constexpr std::uint32_t kText = 0x80F0F0F0, kEdge = 0x80100808;
constexpr unsigned kFreshMs = 300;  // drawn this recently: it is on the screen
constexpr std::uintptr_t kSceneType = 0x9006B4;  // u32: 1 a field room or the World Map
constexpr std::uint8_t kNoMenu = 0xFF, kSmallMenu = 8;  // the open menu's number; the small one: a pause, a vote

ScreenTextLine g_lines[kLines];
int g_count = 0;
wchar_t g_shown[kNoticeLetters] = {};
Place g_place = kTopCentre;
int g_kept = 0, g_below = 0;  // lines in the pause's picture; how many of them the message leaves free
wchar_t g_keptText[kNoticeLetters] = {};
unsigned g_frame = 0;
notice_rules::LastList g_lists;
std::atomic<ULONGLONG> g_drawnAt{0};
bool g_told = false;  // the log has this message

void Make(const wchar_t* text) {
    const std::string plain = notice_rules::Plain(text);
    ScreenTextLine trial;
    std::vector<std::string> lines;
    int size = 0;
    for (const int one : kSizes) {
        size = one;
        lines = notice_rules::Lines(plain, kRoom, kLines, [&](const std::string& s) { return ScreenTextMake(trial, s.c_str(), size, 2); });
        if (lines.size() <= kFree) break;
    }
    g_count = 0;
    for (const std::string& s : lines) {
        ScreenTextLine& line = g_lines[g_count];
        if (ScreenTextMake(line, s.c_str(), size, 2) <= 0) continue;  // the game's text is not ready: the box shows it
        line.x = g_place.x;
        line.y = g_place.y + kStep * (g_below + g_count++);
        line.color = kText;
    }
}

// The World Map shows the route or the world at the top right, and nothing at the bottom beside the two commands.
bool OnWorldMap() {
    const std::uintptr_t exe = GameBase();
    return *reinterpret_cast<const volatile std::uint8_t*>(exe + offsets::kNow) == 0x0F &&
           *reinterpret_cast<const volatile std::uint32_t*>(exe + kSceneType) == 1 &&
           *reinterpret_cast<const volatile std::uintptr_t*>(exe + offsets::kListHead) >= 0x10000;
}

Place PlaceOn(std::uint8_t menu) {
    if ((menu != kNoMenu && menu != kSmallMenu) || LobbyPageInFront()) return kBesideHeading;
    return NativeConfigTitleActive() || OnWorldMap() ? kUnderDialog : kTopCentre;
}

}  // namespace

void NoticeFrame() {
    ++g_frame;
    static bool wasPaused = false;
    const std::uint8_t menu = *reinterpret_cast<const std::uint8_t*>(GameBase() + offsets::kOpenMenu);
    const bool paused = menu == kSmallMenu;
    if (paused && !wasPaused) std::memcpy(g_keptText, g_shown, sizeof g_keptText);
    if (paused != wasPaused) g_kept = paused ? g_count : 0;
    wasPaused = paused;

    wchar_t text[kNoticeLetters];
    if (!InfoPanelNoticeNow(text)) {
        g_count = 0;
        g_shown[0] = 0;
        return;
    }
    const int below = g_kept && std::wcscmp(text, g_keptText) != 0 ? g_kept : 0;
    const Place place = PlaceOn(menu);
    if (g_count && below == g_below && place == g_place && std::wcscmp(text, g_shown) == 0) return;
    g_place = place;
    if (std::wcscmp(text, g_shown) != 0) g_told = false;
    g_below = below;
    std::memcpy(g_shown, text, sizeof g_shown);
    Make(text);
}

void NoticeAfterList() {
    if (!g_lists.Drawn(g_frame) || !g_count) return;
    if (!ScreenTextDrawOver(g_lines, g_count, kEdge)) return;
    g_drawnAt = GetTickCount64();
    static int logged = 0;
    if (!g_told && logged++ < 60)   // the words may hold a name
        LogLine("notice: %d line%s on the game's screen, at %d %d", g_count, g_count == 1 ? "" : "s", g_place.x, g_place.y);
    g_told = true;
}

bool NoticeDrawnByGame() { return GetTickCount64() - g_drawnAt < kFreshMs; }

void NoticeDebug(int which) {
    InfoPanelNotice(which ? L"Only the Host changes the gear of Donald, Goofy and guests. You dress your own Sora."
                          : L"Someone else took the last one first.", 4000);
}

}  // namespace kh2coop
