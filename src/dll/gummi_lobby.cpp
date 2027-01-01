// Gummi missions together: everyone picks the same mission and presses Ready, and the leader launches when everyone is
// ready, like a party lobby: a ready check in the game's own hangar.
//
// The host's Proceed at a gate still takes both games into the Gummi Menu (the World Map relay, scene_guard.cpp). In
// there the relay stands down. Only the host picks the mission (the others just pick or build their ships): a friend's
// Start on the Gummi Menu's first list skips
// the mission list while the host is in the Gummi Menu too, takes the host's level and EX and goes straight to the
// ship list (the way the game itself goes when a gate has one level: exe+0x24E4E0), and keeps following the host's
// pick on the ship screens (FollowHostPick). The host's mission list help line (Chip's bar) says the others fly its
// pick. Each player picks their own ship (or builds one in the garage). The hangar's last screen, READY
// (gm::LASTCHECK), opens the game's own Start / Abort list; its first item becomes the ready check:
// - Friend: it reads "Ready". Picking it makes the friend ready (the game never sees that press) and it then reads
//   "Cancel Ready". Leaving the list (Abort, B) or moving off the item ends it. While the host's pick is another
//   mission it reads "Pick Mission 2" and does nothing.
// - Host: it reads how the friend stands ("Friend: Picking", "Friend: Mission 1", "Friend: Not Ready"; with two
//   friends how many are ready, "Ready 1/2") and does nothing until every other player in the Gummi Menu is ready on
//   the same mission (route, level, EX); then it reads "Start" again and launches.
// - When the host launches, the friend's game picks its first item at once (an injected confirm): both fly through the
//   launch tunnel together. The host's skip of the tunnel (confirm) is played in the friend's game too; the friend
//   can't skip alone.
// - A friend who went back to the World Map says so while the host is in the Gummi Menu: the host's item reads
//   "Friend: On the Map", the first press only shows it can go without them ("Start"), the second one launches.
// Any other player who is not in the Gummi Menu (no "KH2g" state from them for 2 s) doesn't hold the others back: their
// Start flies alone. Every game sends its state ("KH2g", 16 bytes) every 100 ms while in the Gummi Menu and at once on a
// change. The Gummi Menu picked on a mission's end screen works the same; it runs with co-op off, so this module's
// frame, input and packets run whether co-op is on or not.
//
// How:
// - The Gummi Menu's screens are tasks (gm::TOP, MISSION, BODYSELECT, TINYSELECT, LASTCHECK, GUMIFACTORY, ...); each
//   switch writes the screen's name to exe+0xAF9FB0 (exe+0x2437D0).
// - The pick, made by MISSION's confirm (exe+0x24E9E0): the route exe+0x9A8788 (u32, exe+0x151B20), EX exe+0x9A878C
//   (u8, exe+0x151B40) and the level exe+0x716C00 (u32 1-3, exe+0x151B50).
// - LASTCHECK's run (exe+0x24FFB0, a task coroutine) keeps its stage in exe+0xAFC0C4: bit 1 the Start / Abort list,
//   bit 0 launched (the tunnel), bit 3 into the mission. Confirm on Start (item value 0) sets bit 0 (exe+0x24FEB0),
//   confirm in the tunnel sets bit 3 (a skip). The list is at +0x10 of the screen object: items +0x18 (8 bytes each),
//   values +0x90, count +0xC4, cursor +0xC8, open +0xF4 bit 0; an item's text pointer is at +0x1F8 (as in the pause
//   menu, link_menu.cpp). Our hook on the run notes the object. READY hides the help line (exe+0x2437B0 sets nothing
//   while it is hidden), so the item says it all.
// - The help line: exe+0x2437B0(message id); its text comes from the message lookup, which link_menu.cpp hooks: the
//   mission list's own id 0x1904 then gets our note.

#include "gummi_lobby.hpp"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "diag_hud.hpp"
#include "party_link.hpp"
#include "party_save.hpp"
#include "offsets.hpp"
#include "scene_guard.hpp"
#include "tips.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;           // u8 world, u8 room
constexpr std::uintptr_t kScene = 0x9006B4;         // u32 scene type (1: the field and the World Map)
constexpr std::uintptr_t kListHead = ::kh2coop::offsets::kListHead;  // on the World Map the ship; none on the Gummi Menu's screens
constexpr std::uintptr_t kGummiState = 0xAD9474;    // u32: the Gummi mode's state (exe+0x1E1BA0)
// After a mission: its end menu (lost: Continue / Gummi Menu / World Map; cleared: Retry / ...), then the Gummi Menu
// picked there and its launch tunnel.
constexpr std::uint32_t kAfterLoss = 0xF, kAfterClear = 0x13;
constexpr std::uintptr_t kMissionPlayer = 0xAF0540; // gb::PLAYER*: the mission's ship, gone once the end screen is left
constexpr std::uint8_t kWorldMap = 0x0F;
constexpr std::uintptr_t kScreenName = 0xAF9FB0;    // char[16]: the Gummi Menu's screen
constexpr std::uintptr_t kRoute = 0x9A8788;         // u32: the gate's route
constexpr std::uintptr_t kEx = 0x9A878C;            // u8: an EX mission
constexpr std::uintptr_t kLevel = 0x716C00;         // u32: the mission level 1-3
constexpr std::uintptr_t kStage = 0xAFC0C4;         // u32: LASTCHECK's stage
constexpr std::uint32_t kStageLaunched = 1, kStageList = 2, kStageGo = 8;
constexpr std::uintptr_t kRun = 0x24FFB0;  // gm::LASTCHECK's run (self, task)
constexpr std::uint8_t kRunBytes[] = {0x40, 0x55, 0x56, 0x57, 0x41, 0x56, 0x48, 0x83,
                                      0xEC, 0x58, 0x48, 0x8B, 0xF9, 0x40, 0x32, 0xF6};
constexpr std::uintptr_t kVtable = 0x5B6C88;      // gm::LASTCHECK's vtable
// The Gummi Menu's screen change (menu, screen): sets the top of its screen stack (+0x50 depth, 8-byte records) to that
// screen and opens it (0 top, 1 mission, 2 ship, 3 teeny ships, 4 READY, 5-7 the garage). MISSION's confirm (exe+0x24E9E0)
// sets EX (exe+0x151B40) and the level (exe+0x151B50), pushes itself and changes to 2.
constexpr std::uintptr_t kEnter = 0x2435B0;
constexpr std::uint8_t kEnterBytes[] = {0x48, 0x63, 0x41, 0x50, 0x44, 0x8B, 0xC2, 0x44, 0x8B, 0xD2, 0x4C, 0x8D, 0x0C, 0xC1};
constexpr std::uintptr_t kSetEx = 0x151B40;       // (u8)
constexpr std::uint8_t kSetExBytes[] = {0x88, 0x0D};
constexpr std::uintptr_t kSetLevel = 0x151B50;    // (int 1-3)
constexpr std::uint8_t kSetLevelBytes[] = {0xBA, 0x01, 0x00, 0x00, 0x00, 0x3B, 0xCA};
constexpr int kShipScreen = 2;
// What the game calls right after it opens the ship list itself (exe+0x24E4E0) or after MISSION's confirm: the
// previous screen's leftover is let go (exe+0x276610 of exe+0x276600's object).
constexpr std::uintptr_t kLeftover = 0x276600;
constexpr std::uint8_t kLeftoverBytes[] = {0x48, 0x8B, 0x05};
constexpr std::uintptr_t kLetGo = 0x276610;
constexpr std::uint8_t kLetGoBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0x48, 0x8B, 0x49, 0x08};
constexpr std::uintptr_t kHelp = 0x2437B0;        // (message id): the Gummi Menu's help line
constexpr std::uint8_t kHelpBytes[] = {0x8B, 0xD1, 0x48, 0x8B, 0x0D};
constexpr int kMsgPickLevel = 0x1904;             // the mission list's help: "Select a Mission Level to fly."
// The Start / Abort list in the LASTCHECK object, and a list item's text.
constexpr std::size_t kItems = 0x18, kValues = 0x90, kCount = 0xC4, kCursor = 0xC8, kOpen = 0xF4, kItemText = 0x1F8;
constexpr std::uint16_t kCross = 0x4000;          // confirm (raw slot, PS2 layout)
constexpr std::uint32_t kMagic = 0x6732484B;      // "KH2g"
constexpr ULONGLONG kFreshMs = 2000;
constexpr ULONGLONG kSkipWaitMs = 3000;           // friend: the host's skip waits this long for our own launch
constexpr unsigned kHostId = 0;                   // the host's player id (both link modes)
constexpr unsigned kMaxPeers = kPartyPlayerCount;  // player ids 0..kMaxPeers-1 (ours included, never filled)

const char* const kScreens[] = {"top", "mission", "body", "tiny", "lastcheck", "factory", "fbody", "ftiny"};
constexpr int kTop = 0, kMission = 1, kLastCheck = 4;
constexpr std::uint8_t kNoScreen = 0xFF;
constexpr std::uint8_t kBitList = 1, kBitReady = 2, kBitLaunched = 4, kBitPicked = 8, kBitOnMap = 16;

#pragma pack(push, 1)
struct State {
    std::uint32_t magic;
    std::uint8_t screen;  // index into kScreens; kNoScreen: not in the Gummi Menu
    std::uint8_t bits;    // kBit...
    std::uint8_t level, ex;
    std::uint32_t route;
    std::uint8_t launches, skips;  // the host's launches and tunnel skips so far
    std::uint8_t pad[2];
};
#pragma pack(pop)
static_assert(sizeof(State) == 16, "KH2g packet");

using PFN_Run = void(__fastcall*)(void* self, void* task);
using PFN_Help = void(__fastcall*)(int id);
using PFN_Enter = void(__fastcall*)(std::uintptr_t menu, int screen);
using PFN_SetEx = void(__fastcall*)(std::uint8_t ex);
using PFN_SetLevel = void(__fastcall*)(int level);
using PFN_Leftover = std::uintptr_t(__fastcall*)();
using PFN_LetGo = void(__fastcall*)(std::uintptr_t holder);

bool g_on = false, g_host = false, g_help = false;
// Out of the Gummi Menu the screen name keeps the last visit's screen (e.g. "lastcheck" after a launch) until the menu
// opens again at "top": till then a name is stale.
volatile bool g_stale = true;
PFN_Run g_realRun = nullptr;
PFN_Enter g_realEnter = nullptr;
bool g_skipOn = false;  // the friend's mission list skip is installed
volatile std::uintptr_t g_check = 0;  // the LASTCHECK object while its run is going
std::uint64_t g_frame = 0;

template <typename T>
T Get(std::uintptr_t rva) {
    return *reinterpret_cast<const volatile T*>(GameBase() + rva);
}

// A task coroutine on its own small stack: only note the object.
void __fastcall HookRun(void* self, void* task) {
    g_check = reinterpret_cast<std::uintptr_t>(self);
    g_realRun(self, task);
    if (g_check == reinterpret_cast<std::uintptr_t>(self)) g_check = 0;
}

// This game's Gummi Menu now.
struct Here {
    int screen = -1;           // index into kScreens; -1: not in the Gummi Menu
    bool picked = false;       // past the mission list: route, level and EX are this visit's pick
    std::uint32_t route = 0, level = 0;
    std::uint8_t ex = 0;
    std::uintptr_t check = 0;  // the LASTCHECK object
    bool list = false;         // its Start / Abort list is up and nothing launched
    bool launched = false, go = false;
    int cursor = -1;
};

int ScreenIndex() {
    char name[16];
    std::memcpy(name, reinterpret_cast<const void*>(GameBase() + kScreenName), sizeof(name));
    name[15] = 0;
    for (int i = 0; i < static_cast<int>(sizeof(kScreens) / sizeof(kScreens[0])); ++i)
        if (std::strcmp(name, kScreens[i]) == 0) return i;
    return -1;
}

Here Look() {
    Here h;
    __try {
        // From the World Map (scene type 1, no ship actor on the menu's screens), or after a mission (scene type 2:
        // the Gummi mode waits after its end menu, the mission's ship gone).
        const std::uint32_t scene = Get<std::uint32_t>(kScene);
        const std::uint32_t state = Get<std::uint32_t>(kGummiState);
        if (Get<std::uint8_t>(kNow) != kWorldMap ||
            (scene == 1 ? Get<std::uintptr_t>(kListHead) >= 0x10000
                        : scene != 2 || (state != kAfterLoss && state != kAfterClear) ||
                              Get<std::uintptr_t>(kMissionPlayer) >= 0x10000))
            return h;
        h.screen = ScreenIndex();
        if (h.screen < 0 || (g_stale && h.screen != kTop)) return Here {};
        h.picked = h.screen > kMission && h.screen <= kLastCheck;
        h.route = Get<std::uint32_t>(kRoute);
        h.level = Get<std::uint32_t>(kLevel);
        h.ex = Get<std::uint8_t>(kEx) != 0 ? 1 : 0;
        const std::uintptr_t check = g_check;
        if (h.screen != kLastCheck || check < 0x10000 ||
            *reinterpret_cast<const std::uintptr_t*>(check) != GameBase() + kVtable)
            return h;
        h.check = check;
        const std::uint32_t stage = Get<std::uint32_t>(kStage);
        h.launched = (stage & kStageLaunched) != 0;
        h.go = (stage & kStageGo) != 0;
        h.list = !h.launched && (stage & kStageList) && *reinterpret_cast<const std::int32_t*>(check + kCount) == 2 &&
                 (*reinterpret_cast<const std::uint32_t*>(check + kOpen) & 1);
        if (h.list) h.cursor = *reinterpret_cast<const std::int32_t*>(check + kCursor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return Here {};
    }
    return h;
}

// The list's first item is the game's Start (value 0) and the cursor is on it.
bool OnStart(const Here& h) {
    if (!h.list || h.cursor != 0) return false;
    __try {
        return *reinterpret_cast<const std::int32_t*>(h.check + kValues) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The other games' states, by player id (the friend only hears the host, id 0).
struct Peer {
    State s {};
    ULONGLONG at = 0;
} g_peers[kMaxPeers];

bool PeerHere(unsigned id) {
    if (id >= kMaxPeers) return false;
    const Peer& p = g_peers[id];
    return p.at && GetTickCount64() - p.at < kFreshMs && p.s.screen != kNoScreen;
}

// Friend: the host's mission (level, EX) for our game, through the game's own setters.
void TakeHostPick(const State& host) {
    __try {
        if (host.level >= 1 && host.level <= 3) reinterpret_cast<PFN_SetLevel>(GameBase() + kSetLevel)(host.level);
        reinterpret_cast<PFN_SetEx>(GameBase() + kSetEx)(host.ex ? 1 : 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// The Gummi Menu's screen change. A friend whose host is in the Gummi Menu never sees the mission list: the host's
// pick (or, before the host picks, the game's current level, followed later) is set and the ship list opens instead.
// Back on the ship list then returns to the first list, as when the game skips the mission list itself.
void __fastcall HookEnter(std::uintptr_t menu, int screen) {
    if (screen == kMission && !g_host && PeerHere(kHostId)) {
        const State& host = g_peers[kHostId].s;
        if (host.bits & kBitPicked) TakeHostPick(host);
        LogLine("gummi ready: the host picks the mission (%s): straight to the ship list", (host.bits & kBitPicked)
            ? (host.level == 1 ? "Mission 1 so far" : host.level == 2 ? "Mission 2 so far" : "Mission 3 so far")
            : "not picked yet; we follow it");
        g_realEnter(menu, kShipScreen);
        reinterpret_cast<PFN_LetGo>(GameBase() + kLetGo)(reinterpret_cast<PFN_Leftover>(GameBase() + kLeftover)());
        return;
    }
    g_realEnter(menu, screen);
}

bool SamePick(const Here& h, const State& s) {
    return h.picked && (s.bits & kBitPicked) && s.route == h.route && s.level == h.level && s.ex == h.ex;
}

bool ReadyWithUs(const Here& h, const State& s) {
    return s.screen == kLastCheck && (s.bits & kBitList) && (s.bits & kBitReady) && SamePick(h, s);
}

// Host: the other players in the Gummi Menu, and how many of them are ready on our mission.
struct Others {
    int here = 0, ready = 0;
    unsigned one = 0;  // one of them (the only one in a two-player game)
    int onMap = 0;     // went back to the World Map without us
};

Others CountOthers(const Here& h) {
    Others o;
    for (unsigned id = 0; id < kMaxPeers; ++id) {
        const Peer& p = g_peers[id];
        if (id != kHostId && p.at && GetTickCount64() - p.at < kFreshMs && p.s.screen == kNoScreen && (p.s.bits & kBitOnMap)) ++o.onMap;
        if (id == kHostId || !PeerHere(id)) continue;
        ++o.here;
        o.one = id;
        if (ReadyWithUs(h, g_peers[id].s)) ++o.ready;
    }
    return o;
}

// Ours.
struct Mine {
    Here last;
    bool in = false;     // in the Gummi Menu at the last frame
    bool ready = false;  // friend: picked Ready
    bool without = false;  // host: pressed Start once with a friend still on the World Map; the next press launches
    std::uint8_t told = 0;  // friend on the World Map: 1 the host is in the Gummi Menu, 2 it flies
    std::uint8_t launches = 0, skips = 0;  // host: so far
    std::uint8_t seenLaunches = 0, seenSkips = 0;  // friend: the host's, acted on (or from before)
    ULONGLONG skipAt = 0;                          // friend: the host's skip, waiting for our launch
    State sent {};
    ULONGLONG sentAt = 0;
    bool crossWas = false, holding = false;  // the confirm button at the last input read; its press is held back
    std::uint64_t injectUntil = 0;           // friend: our injected confirm (the host's launch or skip) passes until then
    // The list's first item: the item, its own text, and ours (two buffers: a new text is a new pointer).
    std::uintptr_t item = 0;
    const std::uint8_t* itemOriginal = nullptr;
    char label[48] = {};  // ours shown now (plain), empty: the game's
    std::uint8_t labelText[2][48] = {};
    int labelBuf = 0;
    // The mission list's help line: the other player's pick (plain, empty: the game's own).
    // 96: four friends' "Friends: Mission 2 EX / ..." runs to about 66 characters.
    char note[96] = {};
    std::uint8_t noteText[2][96] = {};
    int noteBuf = 0;
    char name[24] = {};
    ULONGLONG nameAt = 0;
} g_me;

void Encode(const char* s, std::uint8_t* out, std::size_t size) {
    std::size_t n = 0;
    for (; *s && n + 1 < size; ++s) {
        const char c = *s;
        std::uint8_t b = 0x01;  // a space, also for what we have no code for
        if (c >= 'A' && c <= 'Z') b = static_cast<std::uint8_t>(0x2E + (c - 'A'));
        else if (c >= 'a' && c <= 'z') b = static_cast<std::uint8_t>(0x9A + (c - 'a'));
        else if (c >= '0' && c <= '9') b = static_cast<std::uint8_t>(0x90 + (c - '0'));
        else if (c == '.') b = 0x4F;
        else if (c == '!') b = 0x48;
        else if (c == '?') b = 0x49;
        else if (c == ':') b = 0x52;
        else if (c == '-') b = 0x54;
        else if (c == '/') b = 0x4B;
        else if (c == '\'') b = 0xEC;
        out[n++] = b;
    }
    out[n] = 0;
}

// The other player's name (the friend's for the host, the host's for the friend), in letters the game can show; at
// most `max` of them.
const char* Name(std::size_t max = 14) {
    static char cut[24];
    const ULONGLONG now = GetTickCount64();
    if (!g_me.name[0] || now - g_me.nameAt >= 2000) {
        g_me.nameAt = now;
        PartyView v;
        PartyGetView(v);
        std::size_t n = 0;
        for (const char* p = v.peerName; *p && n < 14; ++p) {
            const char c = *p;
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == ' ' || c == '-' || c == '.')
                g_me.name[n++] = c;
        }
        while (n && g_me.name[n - 1] == ' ') --n;
        g_me.name[n] = 0;
        if (!n) std::snprintf(g_me.name, sizeof(g_me.name), "%s", g_host ? "Friend" : "Host");
    }
    std::snprintf(cut, sizeof(cut), "%.*s", static_cast<int>(max), g_me.name);
    std::size_t n = std::strlen(cut);
    while (n && cut[n - 1] == ' ') cut[--n] = 0;
    return cut;
}

void MissionText(unsigned level, unsigned ex, char* out, std::size_t size) {
    std::snprintf(out, size, "Mission %u%s", level, ex ? " EX" : "");
}

void Send(const Here& h, std::uint8_t more = 0) {
    State s {};
    s.magic = kMagic;
    s.screen = h.screen < 0 ? kNoScreen : static_cast<std::uint8_t>(h.screen);
    s.bits = static_cast<std::uint8_t>((h.list ? kBitList : 0) | (h.launched ? kBitLaunched : 0) |
                                       (h.picked ? kBitPicked : 0) | (!g_host && g_me.ready && h.list ? kBitReady : 0) | more);
    s.level = static_cast<std::uint8_t>(h.level);
    s.ex = h.ex;
    s.route = h.route;
    s.launches = g_me.launches;
    s.skips = g_me.skips;
    const ULONGLONG now = GetTickCount64();
    if (std::memcmp(&s, &g_me.sent, sizeof(s)) == 0 && now - g_me.sentAt < 100) return;
    NetLinkSendRaw(&s, sizeof(s));
    g_me.sent = s;
    g_me.sentAt = now;
}

// What the list's first item reads (empty: the game's own Start).
void Label(const Here& h, char* out, std::size_t size) {
    out[0] = 0;
    if (!h.list) return;
    char mission[24];
    if (g_host) {
        const Others o = CountOthers(h);
        if (o.ready == o.here) {
            if (!o.onMap || g_me.without) return;
            if (NetLinkPlayerCount() > 2) std::snprintf(out, size, "On the Map: %d", o.onMap);
            else std::snprintf(out, size, "%s: On the Map", Name(10));
            return;
        }
        if (o.here > 1) {
            std::snprintf(out, size, "Ready %d/%d", o.ready, o.here);
            return;
        }
        const State& f = g_peers[o.one].s;
        const char* name = Name(10);
        MissionText(f.level, f.ex, mission, sizeof(mission));
        if (!(f.bits & kBitPicked)) std::snprintf(out, size, "%s: Picking", name);
        else if (f.route != h.route) std::snprintf(out, size, "%s: Other Gate", name);
        else if (!SamePick(h, f)) std::snprintf(out, size, "%s: %s", name, mission);
        else if (f.screen != kLastCheck || !(f.bits & kBitList)) std::snprintf(out, size, "%s: Picking", name);
        else std::snprintf(out, size, "%s: Not Ready", name);
        return;
    }
    if (!PeerHere(kHostId)) return;  // no host in the Gummi Menu: the friend's own Start (flies alone)
    const State& p = g_peers[kHostId].s;
    if (p.bits & kBitLaunched) return;  // the host launched already: Start follows late
    MissionText(p.level, p.ex, mission, sizeof(mission));
    if ((p.bits & kBitPicked) && p.route != h.route) std::snprintf(out, size, "%s: Other Gate", Name(10));
    else if ((p.bits & kBitPicked) && !SamePick(h, p)) std::snprintf(out, size, "Pick %s", mission);
    else std::snprintf(out, size, "%s", g_me.ready ? "Cancel Ready" : "Ready");
}

void ItemText(const Here& h) {
    char label[48];
    Label(h, label, sizeof(label));
    __try {
        const std::uintptr_t item = h.list ? *reinterpret_cast<const std::uintptr_t*>(h.check + kItems) : 0;
        if (item != g_me.item) {
            g_me.item = item;
            g_me.label[0] = 0;
            const std::uint8_t* own = item ? *reinterpret_cast<const std::uint8_t* const*>(item + kItemText) : nullptr;
            if (own && own != g_me.labelText[0] && own != g_me.labelText[1]) g_me.itemOriginal = own;
        }
        if (!item) return;
        auto** text = reinterpret_cast<const std::uint8_t**>(item + kItemText);
        if (!label[0]) {
            if (g_me.label[0] && g_me.itemOriginal) *text = g_me.itemOriginal;
            g_me.label[0] = 0;
            return;
        }
        if (std::strcmp(label, g_me.label) != 0) {
            g_me.labelBuf ^= 1;
            Encode(label, g_me.labelText[g_me.labelBuf], sizeof(g_me.labelText[0]));
            std::snprintf(g_me.label, sizeof(g_me.label), "%s", label);
            const char* afterName = std::strchr(label, ':');  // the name stays out of the log
            LogLine("gummi ready: the list's first item reads \"%s%s\"", afterName ? "the other player" : "", afterName ? afterName : label);
        }
        if (*text != g_me.labelText[g_me.labelBuf]) *text = g_me.labelText[g_me.labelBuf];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_me.item = 0;
    }
}

// The mission list's help line: the other player's pick, once made (the host with two others: each one's, "Friends:
// Mission 1 / Picking").
void Note(const Here& h) {
    char line[96] = {};
    char mission[24];
    bool named = false;  // the line starts with the other player's name
    const State* p = nullptr;
    if (g_host) {
        const Others o = CountOthers(h);
        if (o.here == 1) p = &g_peers[o.one].s;
        for (unsigned id = 0, n = 0; o.here > 1 && id < kMaxPeers; ++id) {
            if (id == kHostId || !PeerHere(id)) continue;
            const State& s = g_peers[id].s;
            if (s.bits & kBitPicked) MissionText(s.level, s.ex, mission, sizeof(mission));
            else std::snprintf(mission, sizeof(mission), "Picking");
            const int k = std::snprintf(line + n, sizeof(line) - n, "%s %s", n ? " /" : "Friends:", mission);
            if (k < 0 || n + k >= sizeof(line)) break;
            n += static_cast<unsigned>(k);
        }
    } else if (PeerHere(kHostId)) {
        p = &g_peers[kHostId].s;
    }
    if (p && (p->bits & kBitPicked)) {
        MissionText(p->level, p->ex, mission, sizeof(mission));
        std::snprintf(line, sizeof(line), "%s picked %s.", Name(), mission);
        named = true;
    }
    if (g_host && g_skipOn) {  // friends don't pick: they fly ours
        const Others o = CountOthers(h);
        line[0] = 0;
        named = o.here == 1;
        if (named) std::snprintf(line, sizeof(line), "%s flies the mission you pick.", Name());
        else if (o.here > 1) std::snprintf(line, sizeof(line), "Your friends fly the mission you pick.");
    }
    if (std::strcmp(line, g_me.note) == 0) return;
    std::snprintf(g_me.note, sizeof(g_me.note), "%s", line);
    g_me.noteBuf ^= 1;
    Encode(line, g_me.noteText[g_me.noteBuf], sizeof(g_me.noteText[0]));
    if (line[0])
        LogLine("gummi ready: the mission list's help line: %s%s", named ? "the other player" : "", named ? line + std::strlen(Name()) : line);
    if (h.screen != kMission || !g_help) return;
    __try {
        reinterpret_cast<PFN_Help>(GameBase() + kHelp)(kMsgPickLevel);  // shows it now (the lookup gives ours)
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// A confirm press in the Gummi Menu: true when the ready check holds it back (the game must not see it).
bool Hold(const Here& h) {
    const bool tunnel = h.launched && !h.go;
    if (g_host) {
        if (OnStart(h)) {
            const Others o = CountOthers(h);
            if (o.ready < o.here) {
                LogLine("gummi ready: Start held back (%d of %d ready)", o.ready, o.here);
                return true;
            }
            if (o.onMap && !g_me.without) {
                g_me.without = true;
                LogLine("gummi ready: Start held back once (%d on the World Map)", o.onMap);
                return true;
            }
        }
        if (tunnel && CountOthers(h).here) {
            ++g_me.skips;
            LogLine("gummi ready: the host skips the launch tunnel; so do the others' games");
        }
        return false;
    }
    if (!PeerHere(kHostId)) return false;  // no host in the Gummi Menu: the friend's own Start (flies alone)
    const State& host = g_peers[kHostId].s;
    if (tunnel) return (host.bits & kBitLaunched) != 0;  // flying with the host: only the host skips
    if (!OnStart(h) || (host.bits & kBitLaunched)) return false;  // the host launched already: follow late
    if ((host.bits & kBitPicked) && !SamePick(h, host)) {
        g_me.ready = false;
        LogLine("gummi ready: can't be ready: the host picked another mission");
        return true;
    }
    g_me.ready = !g_me.ready;
    LogLine("gummi ready: %s", g_me.ready ? "we are ready" : "we are not ready any more");
    return true;
}

void HostFrame(const Here& h) {
    if (!h.list && !h.launched) g_me.without = false;
    if (g_me.last.list && h.launched && !g_me.last.launched) {
        ++g_me.launches;
        const Others o = CountOthers(h);
        if (o.here == 1) LogLine("gummi ready: launched (the other player's game launches with us)");
        else LogLine("gummi ready: launched (%d other players' games launch with us)", o.here);
    }
}

void Inject(const char* why) {
    PadInject(kCross, 4);
    g_me.injectUntil = g_frame + 8;
    LogLine("gummi ready: %s", why);
}

// Friend, on the ship screens and READY: our level and EX follow the host's pick (we never pick one). true: changed.
bool FollowHostPick(const Here& h) {
    if (!g_skipOn || !PeerHere(kHostId) || !h.picked) return false;
    const State& host = g_peers[kHostId].s;
    if (!(host.bits & kBitPicked) || host.route != h.route) return false;
    if (host.level == h.level && host.ex == h.ex) return false;
    TakeHostPick(host);
    LogLine("gummi ready: the host's pick is Mission %u%s: ours follows", host.level, host.ex ? " EX" : "");
    return true;
}

// Friend on the World Map while the host is not: say where we are, and how it goes on.
void FriendOnMap() {
    bool map = false;
    __try {
        map = Get<std::uint8_t>(kNow) == kWorldMap && Get<std::uint32_t>(kScene) == 1 && Get<std::uintptr_t>(kListHead) >= 0x10000;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    const std::uint8_t host = !map ? 0 : PeerHere(kHostId) ? 1 : SceneGuardPeerInMission() ? 2 : 0;
    if (host == 1) Send(Here {}, kBitOnMap);
    if (!host) g_me.told = 0;
    if (host && host != g_me.told &&
        ShowTip(host == 1 ? L"The host is at this Gummi route. Press Proceed to fly along."
                          : L"The host is flying. You go on together after the mission.",
                GetTickCount64(), InfoPanelNotice)) {
        g_me.told = host;
        LogLine("gummi ready: we are on the World Map, the host is %s", host == 1 ? "in the Gummi Menu" : "in a mission");
    }
}

void FriendFrame(const Here& h) {
    const State& host = g_peers[kHostId].s;
    const bool here = PeerHere(kHostId);
    const bool otherMission = here && (host.bits & kBitPicked) && h.picked && !SamePick(h, host);
    if (g_me.ready && (!OnStart(h) || otherMission)) {
        g_me.ready = false;
        LogLine("gummi ready: not ready any more (%s)", otherMission ? "the host picked another mission" : "left the Ready item");
    }
    if (host.launches != g_me.seenLaunches) {
        g_me.seenLaunches = host.launches;
        if (OnStart(h) && !otherMission) Inject("the host launched: launching with them");
        else LogLine("gummi ready: the host launched; our list is not on Ready (%s), so we stay",
                 otherMission ? "another mission" : "not on the item");
    }
    if (host.skips != g_me.seenSkips) {
        g_me.seenSkips = host.skips;
        g_me.skipAt = GetTickCount64();
    }
    if (g_me.skipAt) {
        if (h.launched && !h.go && g_frame >= g_me.injectUntil) {
            g_me.skipAt = 0;
            Inject("the host skipped the launch tunnel: so do we");
        } else if (h.go || GetTickCount64() - g_me.skipAt > kSkipWaitMs) {
            g_me.skipAt = 0;
        }
    }
}

}  // namespace

void GummiLobbyInit(bool host) {
    g_help = kh2coop::ExeCodeIs(kHelp, kHelpBytes, sizeof(kHelpBytes));
    PadInjectEnable();
    g_on = InstallHookAlways(kRun, kRunBytes, sizeof(kRunBytes), reinterpret_cast<void*>(HookRun),
                              reinterpret_cast<void**>(&g_realRun), "Gummi hangar READY screen");  // also after a mission
    const bool settersOk = kh2coop::ExeCodeIs(kSetEx, kSetExBytes, sizeof(kSetExBytes)) && kh2coop::ExeCodeIs(kSetLevel, kSetLevelBytes, sizeof(kSetLevelBytes)) && kh2coop::ExeCodeIs(kLeftover, kLeftoverBytes, sizeof(kLeftoverBytes)) && kh2coop::ExeCodeIs(kLetGo, kLetGoBytes, sizeof(kLetGoBytes));
    g_skipOn = g_on && settersOk &&
               InstallHookAlways(kEnter, kEnterBytes, sizeof(kEnterBytes), reinterpret_cast<void*>(HookEnter),
                                 reinterpret_cast<void**>(&g_realEnter), "Gummi Menu screen change (friends skip the mission list)");
    LogLine("gummi ready: %s", g_skipOn ? "only the host picks the mission: a friend's Start goes straight to the ship list"
                                        : "each player picks the mission (the code differs)");
    LogLine("gummi ready: %s%s", g_on ? "on: in the Gummi Menu each player picks; the hangar's Start waits until everyone is Ready"
                                   : "OFF: the hangar code differs (other game build?); the friend's game plays the host's presses",
        g_on && !g_help ? " (the help line code differs: the mission list won't name the other player's pick)" : "");
    GummiLobbySetRole(host);
}

void GummiLobbySetRole(bool host) {
    if (!g_on) return;
    g_host = host;
    g_me = Mine{};  // also clears our cached name (its default depends on the role)
    for (Peer& p : g_peers) p = Peer{};
    g_check = 0;
    g_stale = true;
}

bool GummiLobbyInput(std::uint8_t* pad) {
    if (!g_on) return false;
    const Here h = Look();
    auto* buttons = reinterpret_cast<std::uint16_t*>(pad);
    const bool cross = (*buttons & kCross) != 0;
    const bool press = cross && !g_me.crossWas;
    g_me.crossWas = cross;
    if (h.screen < 0) {
        g_me.holding = false;
        return false;
    }
    if (g_frame < g_me.injectUntil) return true;  // the host's launch or skip, injected: it goes through
    if (!cross) {
        g_me.holding = false;
        return true;
    }
    if (press) g_me.holding = Hold(h);
    if (g_me.holding) *buttons = static_cast<std::uint16_t>(*buttons & ~kCross);
    return true;
}

void GummiLobbyFrame() {
    if (!g_on) return;
    ++g_frame;
    Here h = Look();
    if (!g_host && FollowHostPick(h)) h = Look();  // this frame's texts and state already show the host's pick
    g_stale = h.screen < 0;
    if (h.screen < 0) {
        g_check = 0;  // a LASTCHECK left for a mission ends without its run returning
        if (g_me.in) {
            g_me.in = false;
            Send(h);  // "not in the Gummi Menu": the others stop waiting for us
            g_me.ready = false;
            g_me.skipAt = 0;
            g_me.item = 0;
            g_me.label[0] = 0;
            g_me.note[0] = 0;
            LogLine("gummi ready: out of the Gummi Menu");
        }
        g_me.last = h;
        if (!g_host) FriendOnMap();
        return;
    }
    if (!g_me.in) {
        g_me.in = true;
        g_me.seenLaunches = g_peers[kHostId].s.launches;  // only the host's launches from now on count
        g_me.seenSkips = g_peers[kHostId].s.skips;
        LogLine("gummi ready: in the Gummi Menu (%s)", g_host ? (CountOthers(h).here ? "another player is here too" : "nobody else here yet")
                                                          : (PeerHere(kHostId) ? "the host is here too" : "the host is not here yet"));
    }
    if (g_host) HostFrame(h);
    else FriendFrame(h);
    Send(h);
    ItemText(h);
    Note(h);
    if (h.screen != g_me.last.screen || h.list != g_me.last.list || h.launched != g_me.last.launched || h.go != g_me.last.go)
        LogLine("gummi ready: screen %s%s%s%s, pick route %u level %u%s", kScreens[h.screen], h.list ? ", Start / Abort list" : "",
            h.launched ? ", launched" : "", h.go ? ", into the mission" : "", h.route, h.level, h.ex ? " EX" : "");
    g_me.last = h;
}

void GummiLobbyOnPacket(const char* buf, int n) {
    if (!g_on || n != static_cast<int>(sizeof(State))) return;
    State s;
    std::memcpy(&s, buf, sizeof(s));
    if (s.magic != kMagic) return;
    const unsigned id = NetLinkReceivePlayerId();
    if (id >= kMaxPeers) return;
    const bool was = PeerHere(id);
    g_peers[id].s = s;
    g_peers[id].at = GetTickCount64();
    // A friend out of the Gummi Menu takes the host's counters as seen: only new ones act. (The host's game leaves the
    // Gummi Menu right after its tunnel skip: that last state still carries the skip.)
    if (!g_host && id == kHostId && !g_me.in) {
        g_me.seenLaunches = s.launches;
        g_me.seenSkips = s.skips;
    }
    if (was != PeerHere(id))
        LogLine("gummi ready: player %u %s the Gummi Menu", id, PeerHere(id) ? "is in" : "left");
}

const std::uint8_t* GummiLobbyMessage(int id) {
    if (!g_on || (id & 0x7FFF) != kMsgPickLevel || !g_me.note[0] || Look().screen < 0) return nullptr;
    return g_me.noteText[g_me.noteBuf];
}

bool GummiLobbyOnReady() {
    return GameBase() && Look().screen == kLastCheck;
}

}  // namespace kh2coop
