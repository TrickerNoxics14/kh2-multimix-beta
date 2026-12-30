// Co-op in the pause menu (coop_menu.hpp).
//
// Config (menu byte 0x0A at exe+0x7435D0, page 0x24 at exe+0xBEE64C, phase at +4) has eight rows of the game's. Each is a name plate and its fields, sprites that hang on the page's panel, and an empty item of the menu's list on the
// row's chosen field; the red frame and the hand go where the list's cursor is. Ours is the same: a plate, one lit field as wide
// as Game Mode's, and an item, made right after the game's own. The game reads its row table (exe+0x5BC340) and its choices
// (*(exe+0xBF0150), eight bytes) by the cursor, so what it would do for a ninth row is done here instead.

#include "coop_menu.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "avatar_link.hpp"
#include "common.hpp"
#include "coop_settings.hpp"
#include "lobby_page.hpp"
#include "name_tags.hpp"
#include "native_config.hpp"
#include "party_hud.hpp"
#include "party_link.hpp"
#include "party_page_rules.hpp"
#include "party_save.hpp"
#include "session_cap_rules.hpp"
#include "steam_link.hpp"

namespace kh2coop {
namespace {

using namespace coop_page;

constexpr std::uintptr_t kMenu = 0x7435D0, kPage = 0xBEE64C, kPhase = 0xBEE650, kList = 0xBEECD8, kLayout = 0xBEED20;
constexpr std::uint8_t kPauseMenu = 0x0A;
constexpr std::uint32_t kConfigPage = 0x24, kPhaseRuns = 1;
constexpr int kOurRow = 8, kRows = 9;

constexpr std::uintptr_t kOpen = 0x365580, kBuild = 0x364A10, kFieldOf = 0x365330, kRedFrame = 0x3657E0, kRowHelp = 0x3659E0, kListMoved = 0x365060,
                         kRedraw = 0x365A20;
constexpr std::uint8_t kOpenBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x30, 0xE8};
constexpr std::uint8_t kBuildBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57};
constexpr std::uint8_t kFieldOfBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0xFA, 0x8B, 0xD9, 0xE8, 0xBD};
constexpr std::uint8_t kRedFrameBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x50, 0xE8, 0x11, 0xF6, 0xF9, 0xFF, 0x48};
constexpr std::uint8_t kRowHelpBytes[] = {0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x0D, 0xED, 0x92, 0x88, 0x00, 0xE8, 0xC0, 0x25, 0xF9, 0xFF};
constexpr std::uint8_t kListMovedBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0xE8, 0xB2, 0x09, 0x00, 0x00, 0x48, 0x8B};
constexpr std::uint8_t kMakeTextBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x48};
constexpr std::uint8_t kHangOnBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0x48, 0x89, 0x91, 0xE0, 0x01, 0x00, 0x00};
constexpr std::uint8_t kAddItemBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x40, 0x48};

// The game's sprite with a text, and what Config makes its rows with.
constexpr std::uintptr_t kTextSpriteTable = 0x5B1AA0, kSeqInit = 0x191D50, kMakeText = 0x300620, kHangOn = 0x300BD0, kSpriteLook = 0x16B270, kSpritePos = 0x16B2A0,
                         kHighOf = 0x192DE0, kWideOf = 0x192E00, kFlag10Off = 0x166BA0, kFlag400On = 0x166B40, kScreen = 0x304E00;
constexpr std::uintptr_t kSeq = 0x20, kLookNow = 0x1D4, kEdge = 0x1DC, kText = 0x1F8, kTextAt = 0x200, kTextDown = 0x204, kTextKind = 0x214;
constexpr std::uintptr_t kLayer = 0x743710, kLeft = 0x743FD4, kTop = 0x743FD0, kNoLook = 0x743FD8, kOneField = 0x5BC320;  // looks of a row's only field: lit, dark, red frame
constexpr int kPlateLook = 0x117, kFieldLook = 0x102;
constexpr std::uintptr_t kFrameSprite = 0x3F0;  // of the screen's data: the red frame
constexpr std::uintptr_t kAddItem = 0x2F8E20, kItem = 0x2F7F30, kCursorOf = 0x2F7FB0, kShownRows = 0x2F8F10, kPageRows = 0x2F9140, kEvents = 0x2F7F10, kSetEvents = 0x2F8D80,
                         kSayHelp = 0x2FA1D0, kMenuSound = 0x2EB740;
constexpr std::uint32_t kLeftRight = 0xC0000;  // of the list's events
constexpr int kNothing = -1, kEventBack = -2, kEventStart = -4, kEventLeft = -12, kEventRight = -13;
constexpr int kHelpMessage = 0x7C00;  // ours up to 0x7CFF (native_config.cpp 0x7D00 up, save_look.cpp 0x7E00, link_menu.cpp 0x7F40)

using VoidFn = void(__fastcall*)();
using FieldOfFn = std::uintptr_t(__fastcall*)(int, int);
using ListFn = void(__fastcall*)(std::uintptr_t);
VoidFn g_realOpen = nullptr, g_realBuild = nullptr, g_realRedFrame = nullptr, g_realRowHelp = nullptr;
FieldOfFn g_realFieldOf = nullptr;
ListFn g_realListMoved = nullptr;
bool g_hooked = false;

// Two of them by turns: the last ones may still be leaving with their page.
struct Row {
    alignas(16) std::uint8_t plate[0x220];
    alignas(16) std::uint8_t field[0x220];
};
Row g_rows[2] {};
int g_turn = 0;
bool g_row = false;  // this Config has ours
std::uint8_t g_plateText[32], g_fieldText[48], g_helpText[160];

template <typename T>
T Get(std::uintptr_t a) { return *reinterpret_cast<const volatile T*>(a); }
template <typename T>
T Game(std::uintptr_t rva) { return Get<T>(GameBase() + rva); }
template <typename T>
void Put(std::uintptr_t a, T v) { *reinterpret_cast<volatile T*>(a) = v; }
template <typename F>
F Fn(std::uintptr_t rva) { return reinterpret_cast<F>(GameBase() + rva); }
std::uintptr_t At(const std::uint8_t* sprite) { return reinterpret_cast<std::uintptr_t>(sprite); }

bool InConfig() { return Game<std::uint8_t>(kMenu) == kPauseMenu && Game<std::uint32_t>(kPage) == kConfigPage && !GameAtTitle(); }
int CursorRow() {
    const std::uintptr_t list = Game<std::uintptr_t>(kList);
    return list ? Fn<int(__fastcall*)(std::uintptr_t)>(kCursorOf)(list) : -1;
}
bool OnOurRow() { return g_row && CursorRow() == kOurRow; }
int OneFieldLook(int which) { return Game<std::int16_t>(kOneField + 2 * static_cast<std::uintptr_t>(which)); }

// ---- The row ----

void MakeSprite(std::uint8_t (&room)[0x220], std::uintptr_t panel, int look, const std::uint8_t* text) {
    const std::uintptr_t s = At(room);
    std::memset(room, 0, sizeof(room));
    Put<std::uintptr_t>(s, GameBase() + kTextSpriteTable);
    Fn<void(__fastcall*)(std::uintptr_t)>(kSeqInit)(s + kSeq);
    Put<std::uint32_t>(s + kEdge, 0);
    Fn<void(__fastcall*)(std::uintptr_t, int, int, int, std::uintptr_t, int, int, int, int, int)>(kMakeText)(
        s, Game<int>(kLayer) - 1, Game<int>(kLeft), Game<int>(kTop), Game<std::uintptr_t>(kLayout), look, -1, -1, 0, 0);
    Fn<void(__fastcall*)(std::uintptr_t, std::uintptr_t)>(kHangOn)(s, panel);
    Fn<void(__fastcall*)(std::uintptr_t)>(kFlag10Off)(s);
    Fn<void(__fastcall*)(std::uintptr_t)>(kFlag400On)(s);
    Put<int>(s + kTextKind, 2);
    Put<const std::uint8_t*>(s + kText, text);
}

bool AddRow() {
    Row& r = g_rows[g_turn ^= 1];
    if (HudListHas(At(r.plate)) || HudListHas(At(r.field))) return false;  // opened twice within its leaving
    __try {
        const std::uintptr_t panel = Fn<std::uintptr_t(__fastcall*)()>(kScreen)(), list = Game<std::uintptr_t>(kList);
        const auto place = Fn<void(__fastcall*)(std::uintptr_t, int, int)>(kSpritePos);
        MakeSprite(r.plate, panel, kPlateLook, g_plateText);
        const int high = Fn<int(__fastcall*)(std::uintptr_t)>(kHighOf)(At(r.plate) + kSeq);
        place(At(r.plate), 0, high * kOurRow);
        MakeSprite(r.field, panel, kFieldLook, g_fieldText);
        Fn<void(__fastcall*)(std::uintptr_t, int)>(kSpriteLook)(At(r.field), OneFieldLook(0));
        place(At(r.field), 0, high * kOurRow);
        Put<float>(At(r.field) + kTextAt, static_cast<float>(Fn<int(__fastcall*)(std::uintptr_t)>(kWideOf)(At(r.field) + kSeq)));
        Put<int>(At(r.field) + kTextDown, 0);
        const auto none = static_cast<std::int16_t>(Game<int>(kNoLook));
        const std::int16_t looks[4] = {none, none, none, none};
        Fn<void(__fastcall*)(std::uintptr_t, int, int, int, std::uintptr_t, int, const std::int16_t*, const std::int16_t*)>(kAddItem)(
            list, kOurRow, Game<int>(kLeft), Game<int>(kTop), Game<std::uintptr_t>(kLayout), -1, looks, looks);
        const std::uintptr_t item = Fn<std::uintptr_t(__fastcall*)(std::uintptr_t, int)>(kItem)(list, kOurRow);
        Fn<void(__fastcall*)(std::uintptr_t)>(kFlag10Off)(item);
        Fn<void(__fastcall*)(std::uintptr_t, std::uintptr_t)>(kHangOn)(item, At(r.field));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("coop menu: making the row faulted");
        return false;
    }
}

void NoLeftRight() {
    const std::uintptr_t list = Game<std::uintptr_t>(kList);
    Fn<void(__fastcall*)(std::uintptr_t, std::uint32_t)>(kSetEvents)(list, Fn<std::uint32_t(__fastcall*)(std::uintptr_t)>(kEvents)(list) & ~kLeftRight);
}

void __fastcall HookBuild() {
    g_realBuild();
    g_row = InConfig() && !LobbyPageOff() && AddRow();
}
void __fastcall HookOpen() {
    g_row = false;
    g_realOpen();
    if (!g_row) return;
    const std::uintptr_t list = Game<std::uintptr_t>(kList);
    Fn<void(__fastcall*)(std::uintptr_t, int)>(kShownRows)(list, kRows);
    Fn<void(__fastcall*)(std::uintptr_t, int)>(kPageRows)(list, kRows);
    if (OnOurRow()) NoLeftRight();
}
std::uintptr_t __fastcall HookFieldOf(int cursor, int first) {
    return g_row && cursor + first == kOurRow ? At(g_rows[g_turn].field) : g_realFieldOf(cursor, first);
}
void __fastcall HookRedFrame() {
    g_realRedFrame();
    if (!OnOurRow()) return;
    // it took the look of a row with another number of fields: the table has no ninth row
    const std::uintptr_t frame = Fn<std::uintptr_t(__fastcall*)()>(kScreen)() + kFrameSprite;
    if (HudListHas(frame) && Get<int>(frame + kLookNow) != OneFieldLook(2)) Fn<void(__fastcall*)(std::uintptr_t, int)>(kSpriteLook)(frame, OneFieldLook(2));
}
void SayOurHelp() { Fn<void(__fastcall*)(int, char)>(kSayHelp)(kHelpMessage, 1); }
void __fastcall HookRowHelp() {
    if (OnOurRow()) SayOurHelp();
    else g_realRowHelp();
}
void __fastcall HookListMoved(std::uintptr_t list) {
    if (!OnOurRow()) {
        g_realListMoved(list);
        return;
    }
    Fn<VoidFn>(kRedraw)();
    SayOurHelp();
    HookRedFrame();
    NoLeftRight();
}

// ---- The page ----

bool g_up = false;
int g_goes = 0;  // the event Config gets once the page has left (kEventBack: none, it only shows itself again); 0: the page stays
Hand g_hand;
bool g_notSaved = false;

constexpr int kFriends = 64;
constexpr ULONGLONG kFriendsAgainMs = 10000, kPingAgainMs = 1000;
PartyFriend g_friends[kFriends];
int g_friendCount = 0;
const char* g_noFriends = nullptr;
ULONGLONG g_friendsAt = 0;  // when they were read; 0: read them when the hand comes to the section
std::vector<std::uint64_t> g_invited;  // since the page opened
int g_ping[kPartyPlayerCount] {};
ULONGLONG g_pingAt = 0;

// The party as the page shows it.
struct PartyNow {
    bool in = false, host = false, steam = false, alone = false;
    unsigned mask = 0, removable = 0, limit = 2;
    party_page::Room room = party_page::Room::kOpen;
    char code[8] = {};
};
PartyNow ReadParty() {
    PartyNow p;
    p.in = NetLinkLobbyUp() && NetLinkHasRole();
    if (!p.in) return p;
    p.host = NetLinkIsHost();
    p.steam = NetLinkIsSteam();
    p.alone = PartySaveHostAlone();
    p.removable = p.alone ? 0 : NetLinkRemovableMask();
    p.limit = NetLinkPartyLimit();
    p.mask = party_page::MemberMask(NetLinkPartyOnline(), NetLinkPartyMask(), NetLinkPlayerId(), NetLinkPeerAgeMs());
    unsigned present = 0;
    for (unsigned mask = p.mask; mask; mask &= mask - 1) ++present;
    p.room = party_page::RoomFor(p.limit, present, NetLinkKeptPlaces(), SessionPlayerCap());
    if (p.host && p.steam && !SteamPartyLobbyCode(p.code, sizeof(p.code))) p.code[0] = 0;
    return p;
}

// What the host changes in the Party section, under the players: the limit and, on Steam, who can join.
enum { kLimitLine, kLobbyLine };
int PartyLines(const PartyNow& p) { return !p.host || p.alone ? 0 : p.steam ? 2 : 1; }

// The players the host can remove: everybody but himself. `nth` of them is player OtherAt(p, nth).
int Others(const PartyNow& p) {
    int n = 0;
    for (unsigned mask = p.removable; mask; mask &= mask - 1) ++n;
    return n;
}
int OtherAt(const PartyNow& p, int nth) {
    for (int id = 1; id < static_cast<int>(kPartyPlayerCount); ++id)
        if ((p.removable & (1u << id)) && nth-- == 0) return id;
    return -1;
}
int g_asked = -1;  // Remove a Player: the player whose line was pressed once

// The sections, from the top. Invite a Friend and Remove a Player come and go with the party.
enum { kParty, kRules, kScreenRows, kInvite, kRemove, kSections };
int g_shown[kSections] = {kParty, kRules, kScreenRows};  // what each place of the list is: the last two come and go
int Here() { return g_shown[g_hand.section]; }
int Sections(const PartyNow& p, Section (&use)[kSections]) {
    use[kParty] = {PartyLines(p) ? Use::kChange : Use::kLook, PartyLines(p)};
    use[kRules] = CoopSectionUse(CoopPartyRules());
    use[kScreenRows] = CoopSectionUse(CoopYourScreen());
    int n = kInvite;
    if (party_page::InviteOffered(p.host, p.steam, p.alone)) {
        g_shown[n] = kInvite;
        use[n++] = p.room == party_page::Room::kOpen && g_friendCount > 0 ? Section{Use::kPick, g_friendCount} : Section{Use::kLook, 0};
    }
    if (const int others = Others(p)) {
        g_shown[n] = kRemove;
        use[n++] = {Use::kPick, others};
    }
    return n;
}

void ShowParty(lobby_page::Page& page, const PartyNow& p) {
    if (!p.in) {
        page.settings.push_back({"Not in a Party", {}, 0, "You play alone"});
        CoopAddLines(page.help, "Host or join a party from ONLINE at the title.");
        return;
    }
    if (const ULONGLONG now = GetTickCount64(); now - g_pingAt >= kPingAgainMs) {
        g_pingAt = now;
        for (unsigned id = 0; id < kPartyPlayerCount; ++id) g_ping[id] = NetLinkPingOf(id);
    }
    const unsigned me = NetLinkPlayerId(), inGame = NetLinkPlayersInGame();
    unsigned present = 0;
    for (unsigned id = 0; id < kPartyPlayerCount; ++id) {
        if (!(p.mask & (1u << id))) continue;
        ++present;
        char name[32] = "", safe[16], text[32];
        NameTagsPlayerName(id, name, sizeof(name));
        MenuSafe(name, safe, sizeof(safe), id + 1, "Player");
        lobby_page::Setting line;
        line.label = std::to_string(id + 1) + "P  " + safe;
        line.color = NameTagsPlayerColor(id) | 0x80000000u;
        line.crown = id == 0;
        if (id == me) line.value = id == 0 ? "Host, that is you" : "You";
        else {
            const bool plays = (inGame & (1u << id)) != 0;
            if (!plays) std::snprintf(text, sizeof(text), "Not in the game yet");
            else if (g_ping[id] >= 0) std::snprintf(text, sizeof(text), "%d ms", g_ping[id]);
            else std::snprintf(text, sizeof(text), "In the game");
            line.value = id == 0 ? std::string("Host, ") + (plays && g_ping[id] < 0 ? "in the game" : plays ? text : "not in the game yet") : text;
        }
        page.settings.push_back(line);
    }
    if (p.alone) {
        page.settings.push_back({"Friends", {}, 0, "Cannot join now"});
        CoopAddLines(page.help, "You play alone. To let friends join, go to the title and press ONLINE.");
        return;
    }
    if (!p.host) {
        page.settings.push_back({"Players", {}, 0, std::to_string(present) + " of " + std::to_string(p.limit)});
        CoopAddLines(page.help, "Who is in the party, and how fast their game answers yours.");
        return;
    }
    page.row = g_hand.line < 0 ? -1 : static_cast<int>(page.settings.size()) + g_hand.line;
    lobby_page::Setting limit;
    limit.label = "Party Limit";
    const unsigned low = NetLinkLowestLimit(), most = SessionPlayerCap();
    for (unsigned n = low; n <= most; ++n) {
        if (n == p.limit) limit.chosen = static_cast<int>(n - low);
        limit.options.push_back(std::to_string(n));
    }
    limit.dim = low == most;
    page.settings.push_back(limit);
    const bool open = p.steam && SteamPartyPublic();
    if (p.steam) {
        page.settings.push_back({"Lobby", {"Private", "Public"}, open ? 1 : 0});
        // Eight lines fit: with six players the party is full, and nobody needs the code.
        if (page.settings.size() < 8) page.settings.push_back({"Party Code", {}, 0, p.code[0] ? p.code : "Not ready yet"});
    }
    CoopAddLines(page.help, g_hand.line == kLimitLine  ? (low == most ? "Every place the party can have is taken." : "How many players can be in the party, you included. Applies now.")
                            : g_hand.line == kLobbyLine ? (open ? "Anyone can join while you play. They share your item bag." : "Only friends you invite and players with your code can join.")
                            : !p.steam                  ? "Friends find your party in Your Network, in the ONLINE menu."
                                                        : "Friends can join at any time. They enter this code in the ONLINE menu.");
}

// The host changed a line of the Party section. Kept for the next party too. False: nothing changed.
bool StepParty(const PartyNow& p, int line, int by) {
    if (line == kLobbyLine) {
        const bool was = SteamPartyPublic();
        SteamPartySetPublic(!was);  // it stays private when Steam can't hide our address
        if (SteamPartyPublic() == was) return false;
        g_notSaved = !SetPlayerSettingText("ONLINE_LOBBY", was ? "private" : "public");
        return true;
    }
    const int low = static_cast<int>(NetLinkLowestLimit()), most = static_cast<int>(SessionPlayerCap());
    const int next = low + kh2coop::coop_page::Wrapped(static_cast<int>(p.limit) + by - low, most - low + 1);
    if (!NetLinkSetPartyLimit(static_cast<unsigned>(next))) return false;
    g_notSaved = !SetPlayerSetting("PLAYERS", next);
    return true;
}

void ShowInvite(lobby_page::Page& page, const PartyNow& p) {
    using party_page::Room;
    if (p.room != Room::kOpen) {
        const bool kept = p.room == Room::kKept;
        page.settings.push_back({kept ? "No Free Place" : "The Party Is Full", {}, 0, kept ? "One is kept" : std::to_string(p.limit) + " players"});
        CoopAddLines(page.help, kept                            ? "A player dropped. Their place is kept for 5 minutes. They join again with ONLINE."
                                : p.room == Room::kFullHostMore ? "Raise the Party Limit under Party to let more friends join."
                                                                : "Invite again when a player leaves.");
        return;
    }
    if (g_friendCount <= 0) {
        page.settings.push_back({"Steam Friends", {}, 0, g_friendsAt ? "Nobody to invite" : "..."});
        if (g_noFriends) CoopAddLines(page.help, g_noFriends);
        return;
    }
    for (int i = 0; i < g_friendCount; ++i) {
        const PartyFriend& f = g_friends[i];
        char name[24];
        MenuSafe(f.name, name, sizeof(name), static_cast<unsigned>(i + 1));
        const bool sent = std::find(g_invited.begin(), g_invited.end(), f.id) != g_invited.end();
        page.settings.push_back({name, {}, 0, sent ? "Invite Sent" : f.playing ? "Playing This Now" : "Online"});
    }
    CoopAddLines(page.help, "Your Steam friends who are online. They get the invite in the Steam chat and can join right away.");
}

void ShowRemove(lobby_page::Page& page, const PartyNow& p) {
    for (int i = 0, id; (id = OtherAt(p, i)) >= 0; ++i) {
        char name[32] = "", safe[16];
        NameTagsPlayerName(static_cast<unsigned>(id), name, sizeof(name));
        MenuSafe(name, safe, sizeof(safe), static_cast<unsigned>(id) + 1, "Player");
        lobby_page::Setting line;
        line.label = std::to_string(id + 1) + "P  " + safe;
        line.color = NameTagsPlayerColor(static_cast<unsigned>(id)) | 0x80000000u;
        line.value = id == g_asked ? "Press again to remove" : "In the party";
        page.settings.push_back(line);
    }
    CoopAddLines(page.help, p.steam ? "They go back to their title and can only come back if you pick them in Invite a Friend."
                                    : "They go back to their title and cannot come back into this party.");
}

bool Draw(const PartyNow& p, const Section* use, int sections) {
    static const unsigned nobody[kPartyPlayerCount] {};
    static const char* const names[kSections] = {"Party", "Party Rules", "Your Screen", "Invite a Friend", "Remove a Player"};
    lobby_page::Page page;
    page.inGame = true;
    page.tab = "Co-op";
    page.cursor = g_hand.section;
    for (int i = 0; i < sections; ++i) page.buttons.push_back({names[g_shown[i]]});
    page.row = g_hand.line;
    const char* const notSaved = g_notSaved ? "Could not save. The game folder may be write protected." : nullptr;
    switch (Here()) {
        case kParty: ShowParty(page, p); break;
        case kRules: CoopShowSection(page, CoopPartyRules(), g_hand.line, notSaved); break;
        case kScreenRows: CoopShowSection(page, CoopYourScreen(), g_hand.line, notSaved); break;
        case kInvite: ShowInvite(page, p); break;
        default: ShowRemove(page, p); break;
    }
    if (notSaved && Here() == kParty) CoopAddLines(page.notice, notSaved);
    if (use[g_hand.section].use == Use::kChange) page.hints.push_back({"[Confirm]", "Change"});
    if (use[g_hand.section].use == Use::kPick) page.hints.push_back({"[Confirm]", g_hand.line < 0 ? "Choose" : Here() == kInvite ? "Invite" : "Remove"});
    page.hints.push_back({"[Back]", "Back"});
    return LobbyPageShow(page, nobody);
}

// The Steam friends, read when the hand comes to the section and now and then while it is there. The hand stays on its friend.
void ReadFriends(const PartyNow& p) {
    if (Here() != kInvite || p.room != party_page::Room::kOpen) return;
    const ULONGLONG now = GetTickCount64();
    if (g_friendsAt && now - g_friendsAt < kFriendsAgainMs) return;
    g_friendsAt = now;
    const std::uint64_t on = g_hand.line >= 0 && g_hand.line < g_friendCount ? g_friends[g_hand.line].id : 0;
    g_noFriends = nullptr;
    g_friendCount = std::max(0, PartyInviteList(g_friends, kFriends, &g_noFriends));
    for (int i = 0; on && i < g_friendCount; ++i)
        if (g_friends[i].id == on) g_hand.line = i;
}

void Close(bool configStays, const char* why) {
    g_up = false;
    LobbyPageClose(configStays);
    LogLine("coop menu: closed (%s)", why);
}

bool Open() {
    if (!LobbyPageReady(false)) return false;
    g_hand = {};
    g_goes = 0;
    g_notSaved = false;
    g_asked = -1;
    g_friendCount = 0;
    g_invited.clear();
    g_friendsAt = g_pingAt = 0;
    g_noFriends = nullptr;
    LobbyPageStays();
    const PartyNow p = ReadParty();
    Section use[kSections];
    const int sections = Sections(p, use);
    if (!Draw(p, use, sections)) {
        LobbyPageClose();
        return false;
    }
    g_up = true;
    LogLine("coop menu: open (%s)", !p.in ? "no party" : p.host ? "host" : "friend");
    return true;
}

// The sections of this moment. Invite a Friend can come or go before the hand's section: the hand leaves the table then.
int SectionsNow(const PartyNow& p, Section (&use)[kSections]) {
    const int was = Here(), count = Sections(p, use);
    if (g_hand.section < count && Here() != was) g_hand.line = -1;
    Keep(g_hand, use, count);
    return count;
}

// One frame of the page: what the list would have told the game.
int PageStep() {
    if (g_goes) {
        if (!LobbyPageLeft()) return kNothing;
        const int event = g_goes == kEventBack ? kNothing : g_goes;
        Close(event == kNothing, event == kNothing ? "back to Config" : "Start");
        return event;
    }
    const PartyNow p = ReadParty();
    Section use[kSections];
    int sections = SectionsNow(p, use);
    if (MenuStartPressed()) {
        g_goes = kEventStart;
        LobbyPageLeaves(false);
        return kNothing;
    }
    Step step = Press(g_hand, use, sections, MenuButton());
    if (step.does != Does::kNothing) g_notSaved = false;
    if (step.does == Does::kStep && Here() == kParty) {
        if (!StepParty(p, g_hand.line, step.by)) step.does = Does::kNothing;
    } else if (step.does == Does::kStep) {
        const CoopSection& s = Here() == kRules ? CoopPartyRules() : CoopYourScreen();
        g_notSaved = !CoopSettingStep(s.rows[g_hand.line], step.by);
    } else if (step.does == Does::kPicked && Here() == kRemove) {
        const int id = OtherAt(p, g_hand.line);
        const bool sure = id >= 0 && id == g_asked;
        g_asked = sure ? -1 : id;
        if (sure) NetLinkRemovePlayer(static_cast<unsigned>(id));
    } else if (step.does == Does::kPicked && g_hand.line < g_friendCount) {
        const PartyFriend& f = g_friends[g_hand.line];
        if (PartyInviteSend(f) && std::find(g_invited.begin(), g_invited.end(), f.id) == g_invited.end()) g_invited.push_back(f.id);
    }
    if (g_asked >= 0 && !(p.removable & (1u << g_asked))) g_asked = -1;  // gone by himself: nobody who comes next is removed for him
    if (Here() != kRemove || (step.does != Does::kNothing && step.does != Does::kPicked)) g_asked = -1;
    CoopPageAnswer("pause", g_hand, step);
    if (step.does == Does::kClosed) {
        g_goes = kEventBack;
        LobbyPageLeaves(false);
        return kNothing;
    }
    ReadFriends(p);
    sections = SectionsNow(p, use);
    if (!Draw(p, use, sections)) Close(true, "it can't be drawn");
    return kNothing;
}

}  // namespace

bool CoopMenuTakes(std::uintptr_t list, int& event) {
    if (!g_up || list != Game<std::uintptr_t>(kList)) return false;
    if (!InConfig() || Game<std::uint32_t>(kPhase) != kPhaseRuns) {
        Close(false, "Config went away");
        return false;
    }
    event = PageStep();
    return true;
}

int CoopMenuAnswer(std::uintptr_t list, int event) {
    if (!g_row || list != Game<std::uintptr_t>(kList) || !InConfig()) return event;
    if (g_up) {  // somebody else closes the menu: a live one before a fight
        if (event == kEventBack || event == kEventStart) Close(false, "the menu closes");
        return event;
    }
    if (Game<std::uint32_t>(kPhase) != kPhaseRuns) return event;
    if (event == kNothing && CursorRow() == kOurRow && MenuButton() == Button::kConfirm) {  // Config's list tells nobody of it (exe+0x36575B)
        const bool open = Open();
        Fn<std::uint32_t(__fastcall*)(int, char)>(kMenuSound)(open ? 2 : 4, 1);
        if (!open) LogLine("coop menu: the page can't be shown");
        return kNothing;
    }
    return (event == kEventLeft || event == kEventRight) && CursorRow() == kOurRow ? kNothing : event;
}

void CoopMenuFrame() {
    if (g_up && !InConfig()) Close(false, "its menu is gone");
    if (!g_up) LobbyPageShowHidden(InConfig() && Game<std::uint32_t>(kPhase) == kPhaseRuns);
}

const std::uint8_t* CoopMenuMessage(int id) { return g_hooked && id == kHelpMessage ? g_helpText : nullptr; }

void CoopMenuInit() {
    NativeConfigEncode("Co-op", g_plateText, sizeof(g_plateText));
    NativeConfigEncode("Open the Co-op Menu", g_fieldText, sizeof(g_fieldText));
    NativeConfigEncode("See your party and change its\nrules or your own screen.", g_helpText, sizeof(g_helpText));
    for (const auto& [rva, bytes] : {std::pair{kMakeText, kMakeTextBytes}, std::pair{kHangOn, kHangOnBytes}, std::pair{kAddItem, kAddItemBytes}})
        if (!ExeCodeIs(rva, bytes, 16)) {
            LogLine("coop menu: the game's code is not the one we know: no Co-op in Config");
            return;
        }
    const auto hook = [](std::uintptr_t rva, const std::uint8_t (&bytes)[16], void* ours, void* real, const char* what) {
        return InstallHookAlways(rva, bytes, sizeof(bytes), ours, reinterpret_cast<void**>(real), what);
    };
    // the row is made in the last one, so that a hook that fails before it leaves Config as it is
    g_hooked = hook(kFieldOf, kFieldOfBytes, reinterpret_cast<void*>(&HookFieldOf), &g_realFieldOf, "Config: a row's field") &&
               hook(kRedFrame, kRedFrameBytes, reinterpret_cast<void*>(&HookRedFrame), &g_realRedFrame, "Config: the red frame") &&
               hook(kRowHelp, kRowHelpBytes, reinterpret_cast<void*>(&HookRowHelp), &g_realRowHelp, "Config: a row's help") &&
               hook(kListMoved, kListMovedBytes, reinterpret_cast<void*>(&HookListMoved), &g_realListMoved, "Config: the cursor moved") &&
               hook(kOpen, kOpenBytes, reinterpret_cast<void*>(&HookOpen), &g_realOpen, "Config opens") &&
               hook(kBuild, kBuildBytes, reinterpret_cast<void*>(&HookBuild), &g_realBuild, "Config's rows");
    LogLine("coop menu: %s", g_hooked ? "Config has a Co-op row" : "a hook failed: no Co-op in Config");
}

}  // namespace kh2coop
