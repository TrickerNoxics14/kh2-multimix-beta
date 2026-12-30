// Every player levels up in its own game, which shows it top right. The others are told what it brought, and their game's own
// window shows it too: the player's name instead of Sora's, the lines in the language of that game, the frame in the color of
// the player (level_up_rules.hpp). With one player nothing changes.
#include "level_ups.hpp"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <deque>

#include "avatar_link.hpp"
#include "common.hpp"
#include "level_up_rules.hpp"
#include "name_tags.hpp"
#include "offsets.hpp"
#include "party_link.hpp"
#include "reliable_link.hpp"
#include "text_fit.hpp"

namespace kh2coop {
namespace {

using level_up::News;
using Addr = std::uintptr_t;
using u8 = std::uint8_t;

constexpr std::uint32_t kTag = 0x3832484B;  // "KH28"

#pragma pack(push, 1)
struct Packet {
    std::uint32_t magic, build;
    News news;
};
#pragma pack(pop)
static_assert(sizeof(Packet) == 12, "level-up packet layout");

// The game's own code
constexpr Addr kLevelUp = 0x3ED7D0, kShow = 0x17DD80, kOpen = 0x17D440, kDrawName = 0x17D9E0;
constexpr u8 kLevelUpBytes[] = {0x40, 0x55, 0x53, 0x56, 0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0x6C, 0x24, 0xD1};
constexpr u8 kShowBytes[] = {0x48, 0x83, 0xEC, 0x48, 0x8B, 0x44, 0x24, 0x70, 0x4C, 0x8B, 0xD1, 0x48, 0x8B, 0x0D};
constexpr u8 kOpenBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x40};
constexpr u8 kDrawNameBytes[] = {0x40, 0x53, 0x55, 0x56, 0x57, 0x48, 0x81, 0xEC, 0xE8, 0x00, 0x00, 0x00};
constexpr Addr kText = 0x3AD9A0, kItem = 0x3E39A0, kItemName = 0x3C4850, kFillIn = 0x3AE030;
constexpr int kGainTexts[] = {0x8ADE, 0x8ADF, 0x8AE0, 0x8AE1}, kAbilityText = 0x8AE8;  // in the order of level_up::Gain
constexpr Addr kDifficulty = 0x9ABD48, kOpenMenu = 0x7435D0, kWindows = 0xABE930;
constexpr int kCritical = 3;

// The windows of one kind, from kWindows + 0x20 on: the one it began with, how far down they reach, bit 0: none is up.
constexpr Addr kQueue = 0x20, kQueueFirst = 0, kQueueDown = 8, kQueueFree = 0xC;
constexpr int kTall = 64, kMost = 4;  // a window of two lines, and how many the game itself puts under each other
// A window: its sequence, its letters' size, its name. The sequence: its animations, its groups, the group it plays.
constexpr Addr kSequence = 0x20, kLetters = 0x20C, kName = 0x220;
constexpr Addr kAnims = 0xD8, kGroups = 0xE0, kPlaying = 0xF8, kGroup = 0x158;
constexpr int kAnimBytes = 0x90, kAnimColors = 0x88, kGroupBytes = 0x24, kMostAnims = 16;

constexpr int kFullSize = 14, kSmallest = 8;
constexpr float kNameRoom = 58;  // from the level's two digits to the window's edge
constexpr std::uint64_t kPatienceMs = 20000;

struct Shown {  // a player's name as its windows draw it, for as long as one can be up
    u8 name[72] = {};
    int size = kFullSize;
    u8 anims[2][kMostAnims * kAnimBytes] = {};  // painted, for one line and for two
} g_shown[kPartyPlayerCount];

struct Waiting {
    unsigned player;
    News news;
    std::uint64_t since;
};
std::deque<Waiting> g_waiting;
bool g_ourLevelUp = false;

using LevelUpFn = void(__fastcall*)(const u8*, int, int, int);
using ShowFn = void(__fastcall*)(const u8*, const u8*, const u8*, int, std::uint32_t);
using OpenFn = int(__fastcall*)(Addr, std::uint32_t, const u8*, const u8*, int, int);
using DrawNameFn = void(__fastcall*)(Addr, int, int, std::uint32_t);
LevelUpFn g_levelUp = nullptr;
ShowFn g_show = nullptr;
OpenFn g_open = nullptr;
DrawNameFn g_drawName = nullptr;

template <typename T> T& At(Addr a) { return *reinterpret_cast<T*>(a); }
template <typename F> F Game(Addr rva) { return reinterpret_cast<F>(GameBase() + rva); }
const u8* Text(int id) { return Game<const u8*(__fastcall*)(int)>(kText)(id); }

int PlayerOf(const u8* name) {
    for (unsigned p = 0; p < kPartyPlayerCount; ++p)
        if (name == g_shown[p].name) return static_cast<int>(p);
    return -1;
}

// ---- our own level-up ----

void __fastcall OnLevelUp(const u8* row, int character, int level, int weapon) {
    const bool ours = (character == 1 || character == 14) && NetLinkPlayerCount() > 1;  // Sora, and Roxas in the prologue
    if (ours) {
        const Packet pkt {kTag, NetLinkBuild(), level_up::NewsOf(row, level, static_cast<unsigned>(weapon), At<int>(GameBase() + kDifficulty) == kCritical)};
        if (level_up::Sensible(pkt.news)) ReliableBroadcast("level-up", &pkt, sizeof(pkt));
    }
    g_ourLevelUp = ours;
    g_levelUp(row, character, level, weapon);
    g_ourLevelUp = false;
}

void __fastcall OnShow(const u8* name, const u8* first, const u8* second, int level, std::uint32_t window) {
    const unsigned us = NetLinkPlayerId();
    if (g_ourLevelUp && name && us < kPartyPlayerCount) {
        Shown& s = g_shown[us];
        std::size_t n = 0;
        while (n + 1 < sizeof(s.name) && name[n]) ++n;
        std::memmove(s.name, name, n);
        s.name[n] = 0;
        s.size = kFullSize;
        name = s.name;
        window = level_up::WindowOf(us);
    }
    g_show(name, first, second, level, window);
}

// ---- the window ----

void Paint(Addr window, unsigned player) {
    const Addr sequence = window + kSequence, groups = At<Addr>(sequence + kGroups);
    const int group = At<int>(sequence + kGroup);
    if (!groups || group < 0) return;
    const auto* g = reinterpret_cast<const std::int16_t*>(groups + static_cast<Addr>(group) * kGroupBytes);
    const int first = g[0], count = g[1];
    if (first < 0 || count <= 0 || count > kMostAnims) return;
    const Addr start = static_cast<Addr>(first) * kAnimBytes;
    u8* own = g_shown[player].anims[group & 1];
    std::memcpy(own, reinterpret_cast<const void*>(At<Addr>(sequence + kAnims) + start), static_cast<std::size_t>(count) * kAnimBytes);
    for (int i = 0; i < count; ++i)
        for (int k = 0; k < 2; ++k) {
            auto& color = At<std::uint32_t>(reinterpret_cast<Addr>(own) + static_cast<Addr>(i) * kAnimBytes + kAnimColors + static_cast<Addr>(k) * 4);
            color = level_up::PaintedColor(player, color);
        }
    // It counts from the first animation of all: ours is that much further along.
    const Addr old = At<Addr>(sequence + kAnims) + start;
    if (At<Addr>(sequence + kPlaying) == old) At<Addr>(sequence + kPlaying) = reinterpret_cast<Addr>(own);
    At<Addr>(sequence + kAnims) = reinterpret_cast<Addr>(own) - start;
}

int __fastcall OnOpen(Addr window, std::uint32_t look, const u8* name, const u8* line, int y, int x) {
    const int tall = g_open(window, look, name, line, y, x);
    const int player = PlayerOf(name);
    if (player >= 0 && level_up::Painted(static_cast<unsigned>(player))) Paint(window, static_cast<unsigned>(player));
    return tall;
}

void __fastcall OnDrawName(Addr window, int x, int y, std::uint32_t color) {
    const int player = PlayerOf(At<const u8*>(window + kName));
    if (player < 0 || g_shown[player].size == kFullSize) return g_drawName(window, x, y, color);
    int& letters = At<int>(window + kLetters);
    const int usual = letters;
    letters = g_shown[player].size;
    g_drawName(window, x, y + (kFullSize - g_shown[player].size) / 2, color);
    letters = usual;
}

// ---- another player's ----

bool FieldIsFree() {
    const Addr exe = GameBase();
    return At<const volatile u8>(exe + offsets::kInField) && At<const volatile u8>(exe + kOpenMenu) == 0xFF &&
           At<const volatile int>(exe + offsets::kSceneState) != 3 && At<const volatile Addr>(exe + kWindows);
}

void TakeName(unsigned player) {
    char plain[64] = {};
    NameTagsPlayerName(player, plain, sizeof(plain));
    static ScreenTextLine line;
    int size = kFullSize;
    text_fit::Fit(plain, kNameRoom, size, kSmallest, [&](const std::string& s, int z) { return ScreenTextMake(line, s.c_str(), z, 0); });
    Shown& s = g_shown[player];
    std::memcpy(s.name, line.text, std::min(sizeof(s.name), sizeof(line.text)));
    s.name[sizeof(s.name) - 1] = 0;
    s.size = size;
}

void Show(const Waiting& w) {
    const u8* lines[6] = {};
    int n = 0;
    for (int i = 0; i < 4; ++i)
        if (w.news.gains & 1 << i) lines[n++] = Text(kGainTexts[i]);
    static u8 name[0x80], filled[0x100];
    if (w.news.ability && Game<Addr(__fastcall*)(std::uint32_t)>(kItem)(w.news.ability)) {
        Game<int(__fastcall*)(u8*, std::uint32_t, int)>(kItemName)(name, w.news.ability, -1);
        lines[n++] = Game<const u8*(__fastcall*)(const u8*, u8*, std::size_t, const u8*)>(kFillIn)(Text(kAbilityText), filled, 0x20, name);
    }
    if (!lines[0]) return;
    TakeName(w.player);
    g_show(g_shown[w.player].name, lines[0], lines[1], w.news.level, level_up::WindowOf(w.player));
    LogLine("level-up: player %u reached %u (gains %u, ability %u): shown here", w.player + 1, w.news.level, w.news.gains, w.news.ability);
}

}  // namespace

void LevelUpsInit() {
    const bool ready = ExeCodeIs(kShow, kShowBytes, sizeof(kShowBytes)) && ExeCodeIs(kOpen, kOpenBytes, sizeof(kOpenBytes)) &&
                       ExeCodeIs(kDrawName, kDrawNameBytes, sizeof(kDrawNameBytes));
    if (!ready || !InstallHook(kShow, kShowBytes, sizeof(kShowBytes), reinterpret_cast<void*>(&OnShow), reinterpret_cast<void**>(&g_show), "level-up window asked for"))
        return;
    InstallHook(kOpen, kOpenBytes, sizeof(kOpenBytes), reinterpret_cast<void*>(&OnOpen), reinterpret_cast<void**>(&g_open), "level-up window opens");
    InstallHook(kDrawName, kDrawNameBytes, sizeof(kDrawNameBytes), reinterpret_cast<void*>(&OnDrawName), reinterpret_cast<void**>(&g_drawName), "level-up window's name");
    InstallHook(kLevelUp, kLevelUpBytes, sizeof(kLevelUpBytes), reinterpret_cast<void*>(&OnLevelUp), reinterpret_cast<void**>(&g_levelUp), "level-up");
}

void LevelUpsOnPacket(const char* buf, int n) {
    Packet pkt;
    if (n != static_cast<int>(sizeof(pkt))) return;
    std::memcpy(&pkt, buf, sizeof(pkt));
    const unsigned sender = NetLinkReceivePlayerId();
    if (pkt.build != NetLinkBuild() || sender >= kPartyPlayerCount || sender == NetLinkPlayerId() || !level_up::Sensible(pkt.news)) return;
    if (g_waiting.size() < 16) g_waiting.push_back({sender, pkt.news, GetTickCount64()});
}

void LevelUpsFrame() {
    const std::uint64_t now = GetTickCount64();
    while (!g_waiting.empty() && now - g_waiting.front().since > kPatienceMs) g_waiting.pop_front();  // old news
    if (g_waiting.empty() || !g_show || !FieldIsFree()) return;
    for (const Waiting& w : g_waiting) Show(w);
    // A party often levels up together: under the windows that are up, not after them.
    const Addr queue = At<Addr>(GameBase() + kWindows) + kQueue;
    const bool fits = At<int>(queue + kQueueDown) + static_cast<int>(g_waiting.size()) * kTall <= kMost * kTall;
    if (At<Addr>(queue + kQueueFirst) && fits) At<int>(queue + kQueueFree) |= 1;
    g_waiting.clear();
}

}  // namespace kh2coop
