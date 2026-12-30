// The ready system.
//
// After some scenes the game opens the full menu by itself, so everybody can change equipment before the fight or the next
// part (exe+0x2E4BF0, which has this one caller only); the next room loads once that menu is closed. In such a menu with
// other players in the party:
//   - the main page gets one more row, a gold Ready, and every player's card a tag: Choosing... or Ready!;
//   - Back and Start count as Ready, and the menu stays up until everybody is ready;
//   - then a countdown runs and every menu closes at the same moment. The load barrier (load_barrier.cpp) loads the room
//     together.
// The host decides (ready_rules.hpp). Wire: "KH25", a friend's seat to the host, the host's table to everybody.
#include "ready_menu.hpp"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "name_tags.hpp"
#include "offsets.hpp"
#include "live_menu.hpp"
#include "party_link.hpp"
#include "party_menu.hpp"
#include "party_players.hpp"
#include "party_presence_rules.hpp"
#include "puppet.hpp"
#include "ready_rules.hpp"

namespace kh2coop {
namespace {

using namespace ready;
static_assert(kSeats == static_cast<int>(kPartyPlayerCount), "a seat for every player");

// The game's code and data (exe offsets).
constexpr std::uintptr_t kOpenAfterScene = 0x2E4BF0;  // (1 or 2, next place*): the menu a scene's end opens
constexpr std::uint8_t kOpenAfterSceneBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0xD9, 0x48, 0x8B, 0xCA};
constexpr std::uintptr_t kBuildRows = 0x306790;       // (): the main page's rows, cards and HP / MP blocks
constexpr std::uint8_t kBuildRowsBytes[] = {0x48, 0x8B, 0xC4, 0x48, 0x81, 0xEC, 0x88, 0x00, 0x00, 0x00, 0x48, 0x89, 0x58, 0x18};
constexpr std::uintptr_t kRowHelp = 0x307030;         // (): the help line of the row under the cursor
constexpr std::uint8_t kRowHelpBytes[] = {0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x0D};
constexpr std::uintptr_t kMainList = 0xBEECD8;        // ptr: the main page's list
constexpr std::uintptr_t kRowLayout = 0xBEED20;       // ptr: its rows' layout
constexpr std::uintptr_t kRowX = 0x743FD4, kRowY = 0x743FD0;
constexpr std::uintptr_t kRowAnims = 0x5BADB0, kRowAnimsOn = 0x5BADB8;
constexpr std::uintptr_t kPage = 0xBEE64C;            // u32: the open page (the main page: what it is when the rows are built)
constexpr std::uintptr_t kMenu = 0x7435D0;            // u8: 0xFF none, 8 the combat pause
constexpr std::uint8_t kFullMenu = 0x0A, kNoMenu = 0xFF;
constexpr std::uintptr_t kListCount = 0x16, kListFirst = 0x12;  // s16 in a list
constexpr std::uintptr_t kRowText = 0x1F8;            // ptr in a row: its text

constexpr std::uintptr_t kAddRow = 0x2F8E20, kPlaceRow = 0x2F8DB0, kRowAt = 0x2F7F30, kUnhide = 0x166BA0,
                         kUnfreeze = 0x1672C0, kSetCursor = 0x2F8C90, kHelpText = 0x2FA1D0, kPlaySound = 0x2EB740;
constexpr int kRowStep = 26;  // the game's own
constexpr int kSoundMove = 1, kSoundPick = 2, kSoundBack = 3;
// What a list's input gives the page: the row picked, -1 nothing, -2 Back, -4 Start (both close the main page's menu).
constexpr int kNothing = -1, kBack = -2, kStart = -4;

constexpr int kMsgBase = 0x7B00;  // coop_menu.cpp has 0x7C00 up, native_config.cpp 0x7D00, save_look.cpp 0x7E00
enum Msg { kMsgRow, kMsgHelp, kMsgCount };

// The tags: over each player's name on their HP / MP block (party_menu.cpp's cards).
constexpr int kTagSlot = 40;
constexpr int kTagAbove = 18, kTagSize = 0x10;
constexpr std::uint32_t kGold = 0x8028C8FFu, kGray = 0x80B4B4B4u;

constexpr std::uint32_t kTag = 0x3532484B;  // "KH25"
constexpr std::uint16_t kWireRev = 1;
#pragma pack(push, 1)
struct Packet {
    std::uint32_t tag;
    std::uint16_t rev;
    std::uint32_t build;
    std::uint32_t session;  // a random number of this run: a restarted game's low sequence numbers are not old ones
    std::uint32_t seq;
    std::uint32_t key;
    std::uint8_t table;     // 1: the host's table, 0: a friend's seat (seats[0])
    std::uint8_t phase;
    std::uint16_t leftMs;
    std::uint8_t startAnyway;
    std::uint8_t seats[kSeats];
};
#pragma pack(pop)
static_assert(sizeof(Packet) == 33, "the packet's size is fixed by the wire format");

using VoidFn = std::uint64_t(__fastcall*)();
using OpenFn = std::uint64_t(__fastcall*)(int, const std::uint8_t*);
using AddRowFn = void(__fastcall*)(std::uintptr_t, int, int, int, std::uintptr_t, int, const void*, const void*);
using PlaceRowFn = void(__fastcall*)(std::uintptr_t, int, int, int);
using RowAtFn = std::uintptr_t(__fastcall*)(std::uintptr_t, int);
using SpriteFn = void(__fastcall*)(std::uintptr_t);
using SetCursorFn = void(__fastcall*)(std::uintptr_t, unsigned, char, int, int);
using HelpTextFn = void(__fastcall*)(int, char);
using SoundFn = std::uint32_t(__fastcall*)(int, char);

bool g_on = false;
OpenFn g_realOpen = nullptr;
VoidFn g_realBuildRows = nullptr, g_realRowHelp = nullptr;

struct Heard {
    std::uint32_t session = 0, seq = 0;
    std::uint64_t at = 0;
    Seat seat = Seat::kNone;
    std::uint32_t key = 0;
};

struct {
    // our own menu
    bool armed = false;     // the game was asked for a menu after a scene, or it is open
    bool open = false;      // it is on screen
    bool shared = false;    // others are here: this menu waits for everybody
    bool row = false;       // its main page has our row (it can open on the Party page: "Party Members have been switched")
    bool ready = false;
    bool closing = false;   // it was told to close
    bool startPressed = false;
    std::uint32_t key = 0;
    std::uint64_t armedAt = 0, openedAt = 0;
    int rowIndex = -1;
    int page = -1;          // kPage while the main page is up
    char label[40] {}, help[120] {};
    std::uint8_t text[2][kMsgCount][140] {};  // by turns: a row keeps the pointer
    int textNow[kMsgCount] {};
    // the party
    HostModel model;
    Table table;            // the host's: our model's, or the last one heard
    std::uint64_t tableAt = 0;
    std::uint32_t hostSession = 0, hostSeq = 0;
    std::uint64_t hostAwaySince = 0;
    Heard heard[kSeats];
    std::uint32_t session = 0, seq = 0;
    std::uint64_t sentAt = 0;
    Packet sent {};
    unsigned lastDigit = 0;
} g;

template <typename T>
T Read(std::uintptr_t rva) {
    return *reinterpret_cast<const volatile T*>(GameBase() + rva);
}
template <typename T>
T At(std::uintptr_t address) {
    return *reinterpret_cast<const volatile T*>(address);
}
template <typename F>
F Fn(std::uintptr_t rva) {
    return reinterpret_cast<F>(GameBase() + rva);
}
std::uint64_t Now() { return GetTickCount64(); }
bool IsHost() { return NetLinkPlayerId() == 0; }
void Sound(int which) { Fn<SoundFn>(kPlaySound)(which, 1); }

// ASCII -> the game's text; `gold` puts the color command (7, R G B A) before it.
void Encode(const char* s, bool gold, std::uint8_t* out, int size) {
    static constexpr std::uint8_t kGoldText[] = {0x07, 0xFF, 0xC8, 0x28, 0x80};
    int n = 0;
    if (gold) {
        std::memcpy(out, kGoldText, sizeof(kGoldText));
        n = sizeof(kGoldText);
    }
    for (; *s && n + 1 < size; ++s) {
        const char c = *s;
        std::uint8_t b = 0x01;  // space
        if (c >= 'A' && c <= 'Z') b = static_cast<std::uint8_t>(0x2E + (c - 'A'));
        else if (c >= 'a' && c <= 'z') b = static_cast<std::uint8_t>(0x9A + (c - 'a'));
        else if (c >= '0' && c <= '9') b = static_cast<std::uint8_t>(0x90 + (c - '0'));
        else if (c == '.') b = 0x4F;
        else if (c == '-') b = 0x54;
        else if (c == '!') b = 0x48;
        else if (c == '?') b = 0x49;
        else if (c == '\'') b = 0xEC;
        out[n++] = b;
    }
    out[n] = 0;
}
const std::uint8_t* Text(Msg m) { return g.text[g.textNow[m]][m]; }
void SetText(Msg m, const char* s, bool gold) {
    g.textNow[m] ^= 1;
    Encode(s, gold, g.text[g.textNow[m]][m], sizeof(g.text[0][m]));
}

// ---- who is here ----

bool OthersHere() {
    for (unsigned id = 0; id < kPartyPlayerCount; ++id) {
        if (id != NetLinkPlayerId() && NetLinkPlayerPlays(id)) return true;
    }
    return false;
}
bool InParty(unsigned id) {
    if (NetLinkPartyOnline() && !((NetLinkPartyMask() >> id) & 1u)) return false;
    PeerPose pose {};
    return NetLinkPlayerRecent(id, pose, kArriveMs) && presence::InGame(pose.world);  // a room load can be silent for a while; at its title it is not coming
}
// Our own seat, as the others see it.
Seat OwnSeat() {
    if (g.open && g.shared && !g.closing) return g.ready ? Seat::kReady : Seat::kChoosing;
    if (g.armed || !Read<std::uint8_t>(offsets::kInField) || Read<std::int32_t>(offsets::kSceneState) == 3) return Seat::kBusy;
    return Seat::kFree;
}
bool TableFresh(std::uint64_t now) { return g.tableAt && now - g.tableAt < kSilenceMs && g.table.phase != Phase::kIdle; }
bool TableIsOurs() { return g.table.phase != Phase::kIdle && g.table.key == g.key; }
FriendView View(std::uint64_t now) {
    FriendView v;
    v.now = now;
    v.openedAt = g.openedAt;
    v.heardAt = g.tableAt;
    v.hostAwaySince = g.hostAwaySince;
    v.key = g.key;
    v.ready = g.ready;
    return v;
}
Row RowNow(std::uint64_t now) {
    const bool gone = !IsHost() && HostGone(View(now));
    return RowFor(g.ready, IsHost() && TableIsOurs() && g.table.startAnyway, gone);
}

// ---- what the menu shows ----

// "Waiting for A.", "A and B.", "A and 2 others.": the players who are not ready.
void WaitingFor(char* out, std::size_t size) {
    char names[2][32] {};
    int n = 0;
    if (TableIsOurs())
        for (int id = 0; id < kSeats; ++id) {
            if (id == static_cast<int>(NetLinkPlayerId())) continue;
            const Seat s = g.table.seats[id];
            if (s != Seat::kBusy && s != Seat::kChoosing) continue;
            if (n < 2) NameTagsPlayerName(static_cast<unsigned>(id), names[n], sizeof(names[0]));
            ++n;
        }
    if (n == 0) std::snprintf(out, size, "Waiting for the others.");
    else if (n == 1) std::snprintf(out, size, "Waiting for %s.", names[0]);
    else if (n == 2) std::snprintf(out, size, "Waiting for %s and %s.", names[0], names[1]);
    else std::snprintf(out, size, "Waiting for %s and %d others.", names[0], n - 1);
}

bool MainPageUp();

void ShowRowText(std::uint64_t now, bool building = false) {
    static const char* const kLabels[] = {"Ready", "Cancel Ready", "Start Anyway", "Continue"};
    const Row row = RowNow(now);
    const char* label = kLabels[static_cast<int>(row)];
    if (std::strcmp(label, g.label) != 0) {
        std::snprintf(g.label, sizeof(g.label), "%s", label);
        SetText(kMsgRow, label, true);
        LogLine("ready menu: our row reads \"%s\"", label);
    }
    char help[120];
    unsigned digit = 0;
    const char* logged = help;
    if (row == Row::kContinue) std::snprintf(help, sizeof(help), "The host does not answer. Go on alone.");
    else if (g.closing || (TableIsOurs() && g.table.phase == Phase::kGo)) std::snprintf(help, sizeof(help), "Everybody is ready!");
    else if (TableIsOurs() && g.table.phase == Phase::kCountdown) {
        digit = CountdownDigit(g.table.leftMs);
        std::snprintf(help, sizeof(help), "Everybody is ready! %u", digit);
    } else if (!g.ready) std::snprintf(help, sizeof(help), "Pick Ready when you are done.");
    else {
        WaitingFor(help, sizeof(help));
        logged = "Waiting for the others.";  // the names stay out of the log
        if (row == Row::kStartAnyway) {
            const std::size_t n = std::strlen(help);
            std::snprintf(help + n, sizeof(help) - n, " Start without waiting?");
        }
    }
    if (std::strcmp(help, g.help) != 0) {
        std::snprintf(g.help, sizeof(g.help), "%s", help);
        SetText(kMsgHelp, help, false);
        LogLine("ready menu: help \"%s\"", logged);
        if (!building && g.open && !g.closing && MainPageUp()) Fn<VoidFn>(kRowHelp)();  // through our hook below
    }
    if (digit && digit != g.lastDigit) Sound(kSoundMove);
    g.lastDigit = digit;
}

std::uintptr_t MainList() { return Read<std::uintptr_t>(kMainList); }
bool MainPageUp() { return g.row && MainList() && static_cast<int>(Read<std::uint32_t>(kPage)) == g.page; }
int Cursor(std::uintptr_t list) { return At<std::int16_t>(list) + At<std::int16_t>(list + kListFirst); }

void PointRowAtText() {
    const std::uintptr_t list = MainList();
    if (g.rowIndex < 0 || At<std::int16_t>(list + kListCount) <= g.rowIndex) return;
    const std::uintptr_t row = Fn<RowAtFn>(kRowAt)(list, g.rowIndex);
    if (row) *reinterpret_cast<const std::uint8_t* volatile*>(row + kRowText) = Text(kMsgRow);
}

void ShowTags(bool show) {
    bool shown[kSeats] {};
    PartyMenuCard cards[8];
    const int n = show ? PartyMenuMainCards(cards, 8) : 0;
    for (int i = 0; i < n; ++i) {
        const int id = cards[i].player;
        if (id < 0 || id >= kSeats) continue;
        Seat s = Seat::kNone;
        if (id == static_cast<int>(NetLinkPlayerId())) s = g.ready ? Seat::kReady : Seat::kChoosing;
        else if (TableIsOurs()) s = g.table.seats[id];
        if (s == Seat::kNone || s == Seat::kFree) continue;
        const char* text = s == Seat::kReady ? "Ready!" : s == Seat::kChoosing ? "Choosing..." : "In a scene";
        ScreenTextSet(kTagSlot + id, text, cards[i].nameX, cards[i].nameY - kTagAbove, s == Seat::kReady ? kGold : kGray,
            static_cast<int>(kTagSize * cards[i].scale), 2, cards[i].nameY);
        shown[id] = true;
    }
    for (int id = 0; id < kSeats; ++id)
        if (!shown[id]) ScreenTextClear(kTagSlot + id, 1);  // only these: a cleared line waits a frame before it shows again
}

// ---- the game's menu ----

std::uint64_t __fastcall HookOpen(int kind, const std::uint8_t* next) {
    const std::uint64_t result = g_realOpen(kind, next);
    __try {
        const std::uint8_t world = Read<std::uint8_t>(offsets::kNow), room = Read<std::uint8_t>(offsets::kNow + 1);
        g.armed = true;
        g.open = g.shared = g.row = g.ready = g.closing = g.startPressed = false;
        g.key = world | room << 8 | static_cast<std::uint32_t>(next[0]) << 16 | static_cast<std::uint32_t>(next[1]) << 24;
        g.armedAt = Now();
        g.rowIndex = g.page = -1;
        g.label[0] = g.help[0] = 0;
        LogLine("ready menu: the scene in 0x%02X/0x%02X ends with the full menu (kind %d, next 0x%02X/0x%02X)%s", world, room,
            kind, next[0], next[1], OthersHere() ? "" : "; nobody else is here: the game's own menu");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g.armed = false;
    }
    return result;
}

// This menu waits for everybody. False: we are alone, it stays the game's own.
bool ShareMenu() {
    if (!g.shared && OthersHere()) {
        g.shared = true;
        g.openedAt = Now();
        LogLine("ready menu: this menu waits for everybody (menu %08X)", g.key);
    }
    return g.shared;
}

void AddOurRow() {
    const std::uintptr_t list = MainList();
    if (!list) return;
    const int n = At<std::int16_t>(list + kListCount);
    if (n <= 0 || n > 12) return;
    g.row = true;
    g.page = static_cast<int>(Read<std::uint32_t>(kPage));
    const int cursor = Cursor(list);
    g.label[0] = 0;
    ShowRowText(Now(), true);
    Fn<AddRowFn>(kAddRow)(list, n, Read<std::int32_t>(kRowX), Read<std::int32_t>(kRowY), Read<std::uintptr_t>(kRowLayout),
        kMsgBase + kMsgRow, reinterpret_cast<const void*>(GameBase() + kRowAnims),
        reinterpret_cast<const void*>(GameBase() + kRowAnimsOn));
    Fn<PlaceRowFn>(kPlaceRow)(list, n, 0, kRowStep);
    const std::uintptr_t row = Fn<RowAtFn>(kRowAt)(list, n);
    Fn<SpriteFn>(kUnhide)(row);
    Fn<SpriteFn>(kUnfreeze)(row);
    g.rowIndex = n;
    PointRowAtText();
    Fn<SetCursorFn>(kSetCursor)(list, static_cast<unsigned>(cursor < 0 ? 0 : cursor), 1, 0, 2);
    static int logged = 0;
    if (logged++ < 8)
        LogLine("ready menu: Ready is row %d of %d (the list shows %d, cursor %d, page %d)", n + 1,
            At<std::int16_t>(list + kListCount), At<std::int16_t>(list + 4), cursor, g.page);
}

std::uint64_t __fastcall HookBuildRows() {
    const bool shared = g.armed && ShareMenu();
    PartyMenuBesideList(shared);  // its cards and blocks are made in the call below
    const std::uint64_t result = g_realBuildRows();
    if (!shared || g.closing) return result;
    __try {
        AddOurRow();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g.armed = g.shared = g.row = false;
        LogLine("ready menu: adding the Ready row faulted; the menu stays the game's own");
    }
    return result;
}

std::uint64_t __fastcall HookRowHelp() {
    if (g.armed && g.row && !g.closing) {
        const std::uintptr_t list = MainList();
        const bool counting = TableIsOurs() && g.table.phase == Phase::kCountdown;
        if (g.ready || counting || (list && Cursor(list) == g.rowIndex)) {
            Fn<HelpTextFn>(kHelpText)(kMsgBase + kMsgHelp, 1);
            return 0;
        }
    }
    return g_realRowHelp();
}

void SetReady(bool ready, const char* why) {
    if (g.ready == ready) return;
    g.ready = ready;
    LogLine("ready menu: we are %s (%s)", ready ? "READY" : "choosing", why);
    Sound(ready ? kSoundPick : kSoundBack);
}

void CloseNow(const char* why) {
    if (g.closing) return;
    g.closing = true;
    LogLine("ready menu: closing (%s)", why);
}

// ---- the party ----

bool SameNews(const Packet& a, const Packet& b) {
    return a.key == b.key && a.table == b.table && a.phase == b.phase && a.startAnyway == b.startAnyway &&
           std::memcmp(a.seats, b.seats, sizeof(a.seats)) == 0;
}
void Send(Packet p, std::uint64_t now) {
    const bool news = !SameNews(p, g.sent);
    if (!news && now - g.sentAt < kResendMs) return;
    p.tag = kTag;
    p.rev = kWireRev;
    p.build = NetLinkBuild();
    p.session = g.session;
    for (int copy = 0; copy < (news ? 3 : 1); ++copy) {
        p.seq = ++g.seq;
        if (p.table) NetLinkSendRaw(&p, static_cast<int>(sizeof(p)));
        else NetLinkSendRawTo(0, &p, static_cast<int>(sizeof(p)));
    }
    g.sent = p;
    g.sentAt = now;
}

void HostStep(std::uint64_t now) {
    Report r[kSeats];
    r[0] = Report {true, OwnSeat(), g.key};
    for (unsigned id = 1; id < static_cast<unsigned>(kSeats); ++id) {
        r[id].here = InParty(id);
        const Heard& h = g.heard[id];
        if (!r[id].here || !h.at || now - h.at >= kSilenceMs) continue;
        r[id].seat = h.seat;
        r[id].key = h.key;
    }
    const Phase before = g.table.phase;
    g.table = g.model.Update(now, r, g.startPressed);
    g.tableAt = now;
    g.startPressed = false;
    if (g.table.phase != before) {
        static const char* const kNames[] = {"idle", "waiting", "countdown", "GO"};
        LogLine("ready menu: %s (menu %08X, seats %d %d %d %d %d %d)", kNames[static_cast<int>(g.table.phase)], g.table.key,
            static_cast<int>(g.table.seats[0]), static_cast<int>(g.table.seats[1]), static_cast<int>(g.table.seats[2]),
            static_cast<int>(g.table.seats[3]), static_cast<int>(g.table.seats[4]), static_cast<int>(g.table.seats[5]));
    }
    if (g.table.phase == Phase::kIdle && before == Phase::kIdle) return;
    Packet p {};
    p.table = 1;
    p.key = g.table.key;
    p.phase = static_cast<std::uint8_t>(g.table.phase);
    p.leftMs = static_cast<std::uint16_t>(g.table.leftMs);
    p.startAnyway = g.table.startAnyway ? 1 : 0;
    for (int i = 0; i < kSeats; ++i) p.seats[i] = static_cast<std::uint8_t>(g.table.seats[i]);
    Send(p, now);
}

void FriendStep(std::uint64_t now) {
    PeerPose host {};
    const bool away = NetLinkPlayerRecent(0, host, kPresentPoseMs) &&
                      (host.world != Read<std::uint8_t>(offsets::kNow) || host.room != Read<std::uint8_t>(offsets::kNow + 1));
    if (!away) g.hostAwaySince = 0;
    else if (!g.hostAwaySince) g.hostAwaySince = now;
    const Seat seat = OwnSeat();
    if (!InMenu(seat) && !TableFresh(now)) return;  // nobody asks
    Packet p {};
    p.key = InMenu(seat) ? g.key : 0;
    p.seats[0] = static_cast<std::uint8_t>(seat);
    Send(p, now);
}

void Disarm(const char* why) {
    if (g.shared) LogLine("ready menu: our menu is gone (%s)", why);
    g.armed = g.open = g.shared = g.row = g.ready = g.closing = g.startPressed = false;
    g.rowIndex = g.page = -1;
    ShowTags(false);
}

// Our menu opens and closes: the game's menu byte.
void WatchMenu(std::uint64_t now) {
    if (!g.armed) return;
    const std::uint8_t menu = Read<std::uint8_t>(kMenu);
    if (menu == kFullMenu) {  // not the pause menu a scene was skipped from: that one is still closing
        if (!g.open) ShareMenu();
        g.open = true;
    } else if (g.open && menu == kNoMenu) Disarm("closed");
    else if (now - g.armedAt > 10000) Disarm("it never opened");
}

}  // namespace

bool ReadyMenuClosing() { return g.closing; }

void ReadyMenuInit() {
    static bool hooked = false;
    if (hooked) return;
    hooked = true;
    if (SettingInt("KH2COOP_READY_MENU", 1) != 1) {
        LogLine("ready menu: off (READY_MENU=0)");
        return;
    }
    g.session = static_cast<std::uint32_t>((GetTickCount64() * 2654435761ull) ^ (static_cast<std::uint64_t>(GetCurrentProcessId()) << 13)) | 1u;
    g_on = InstallHook(kOpenAfterScene, kOpenAfterSceneBytes, sizeof(kOpenAfterSceneBytes), reinterpret_cast<void*>(HookOpen),
               reinterpret_cast<void**>(&g_realOpen), "the menu after a scene (ready menu)") &&
           InstallHook(kBuildRows, kBuildRowsBytes, sizeof(kBuildRowsBytes), reinterpret_cast<void*>(HookBuildRows),
               reinterpret_cast<void**>(&g_realBuildRows), "the main page's rows (ready menu)") &&
           InstallHook(kRowHelp, kRowHelpBytes, sizeof(kRowHelpBytes), reinterpret_cast<void*>(HookRowHelp),
               reinterpret_cast<void**>(&g_realRowHelp), "the main page's help line (ready menu)");
    LogLine("ready menu: %s", g_on ? "on: everybody says Ready in the menu before a fight" : "off: the game's menu code is not as expected");
}

void ReadyMenuFrame() {
    if (!g_on) return;
    const std::uint64_t now = Now();
    WatchMenu(now);
    if (IsHost()) HostStep(now);
    else FriendStep(now);
    if (!g.shared || !g.open) return;
    if (IsHost() ? TableIsOurs() && g.table.phase == Phase::kGo : FriendCloses(View(now), g.table))
        CloseNow(TableIsOurs() && g.table.phase == Phase::kGo ? "everybody goes on" : g.hostAwaySince ? "the host went on" : "the host is gone");
    if (g.closing && !MainPageUp()) MainMenuCloseEvent();  // the help page reads no list
    __try {
        if (g.row) ShowRowText(now);
        const bool main = g.open && !g.closing && MainPageUp();
        if (main) PointRowAtText();
        ShowTags(main);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static int logged = 0;
        if (logged++ < 5) LogLine("ready menu: a fault while showing the row and tags");
    }
}

bool ReadyMenuArmed() { return g.armed; }

int ReadyMenuEvent(std::uintptr_t list, int event) {
    if (!g_on || !g.shared || !g.open || !CoopOn()) return event;
    if (list != MainList() || !MainPageUp()) return g.closing ? MainMenuCloseEvent() : event;  // from a page too
    if (g.closing) return kBack;
    const std::uint64_t now = Now();
    if (event == g.rowIndex) {
        switch (RowNow(now)) {
            case Row::kReady: SetReady(true, "picked"); break;
            case Row::kCancel: SetReady(false, "picked"); break;
            case Row::kStartAnyway: g.startPressed = true; Sound(kSoundPick); break;
            case Row::kContinue: CloseNow("our player goes on alone"); return kBack;
        }
        return kNothing;
    }
    if (event == kBack || event == kStart) {
        if (RowNow(now) == Row::kContinue) {
            CloseNow("our player goes on alone");
            return event;
        }
        SetReady(true, event == kBack ? "Back" : "Start");
        return kNothing;
    }
    if (event >= 0) SetReady(false, "opened a page");
    return event;
}

const std::uint8_t* ReadyMenuMessage(int id) {
    const int m = (id & 0x7FFF) - kMsgBase;
    return m >= 0 && m < kMsgCount ? Text(static_cast<Msg>(m)) : nullptr;
}

void ReadyMenuOnPacket(const char* buf, int n) {
    if (!g_on || n != static_cast<int>(sizeof(Packet))) return;
    Packet p;
    std::memcpy(&p, buf, sizeof(p));
    const unsigned from = NetLinkReceivePlayerId();
    if (p.rev != kWireRev || p.build != NetLinkBuild() || from >= static_cast<unsigned>(kSeats)) return;
    if (p.table) {  // the host's table, to a friend
        if (from != 0 || IsHost() || p.phase > static_cast<std::uint8_t>(Phase::kGo)) return;
        if (p.session == g.hostSession && p.seq <= g.hostSeq) return;
        g.hostSession = p.session;
        g.hostSeq = p.seq;
        const Phase before = g.table.phase;
        g.table.phase = static_cast<Phase>(p.phase);
        g.table.key = p.key;
        g.table.leftMs = p.leftMs;
        g.table.startAnyway = p.startAnyway != 0;
        for (int i = 0; i < kSeats; ++i)
            g.table.seats[i] = p.seats[i] <= static_cast<std::uint8_t>(Seat::kReady) ? static_cast<Seat>(p.seats[i]) : Seat::kNone;
        g.tableAt = Now();
        if (g.table.phase != before)
            LogLine("ready menu: the host says %s (menu %08X)", g.table.phase == Phase::kGo ? "GO"
                : g.table.phase == Phase::kCountdown ? "countdown" : g.table.phase == Phase::kWaiting ? "waiting" : "idle", p.key);
        return;
    }
    if (!IsHost() || from == 0 || p.seats[0] > static_cast<std::uint8_t>(Seat::kReady)) return;  // a friend's seat, to the host
    Heard& h = g.heard[from];
    if (p.session == h.session && p.seq <= h.seq) return;
    const Seat seat = static_cast<Seat>(p.seats[0]);
    if (seat != h.seat)
        LogLine("ready menu: player %u is %s", from + 1, seat == Seat::kReady ? "READY" : seat == Seat::kChoosing ? "choosing"
            : seat == Seat::kBusy ? "in a scene or a load" : "in the field");
    h = Heard {p.session, p.seq, Now(), seat, p.key};
}

}  // namespace kh2coop
