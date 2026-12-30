// Online party: the title screen is the lobby, the leader's save is everybody's save.
//
// Who: the leader is the host of the link, a member is each friend (the leader keeps what each one says and sends each one
// the save). Each game sends a small "lobby state" packet ("KH2;", also while co-op is off: the link's receive loop hands
// these on, avatar_link.cpp), so the title screen shows who is in the party and what everyone is doing (diag_hud.cpp draws
// it over the game).
//
// What: the leader picks a save in LOAD (CO-OP). The game reads that slot out of its save container (exe+0x100EF0, hooked
// here); we copy the bytes, send them to every member that waits at its title screen (numbered parts, the member answers
// with what it has, lost parts are sent again, a checksum closes it) and hold the leader's own load for a moment until
// each member says it is ready. A member files the bytes into an in-memory save container (coop_save.cpp: made like the
// co-op save file but on a file that does not exist, its writes never reach the disk) as slot 0 and loads it. Then both
// games are in the same save and the normal co-op takes over (the host owns the world).
// A member loads the save directly: the save list's own load steps (MemberStep's kDirect), on the title fiber, with no
// cursor moved and no list on screen. When the title isn't in the state that needs (a list already open, the code differs,
// PARTY_DIRECT_LOAD=0) the member drives its own title instead, under a black screen: the cursor to the LOAD (CO-OP) row,
// the confirm, the save list's cursor to slot 0, the confirm, with injected pad presses (the same input the game would get
// from a controller).
//
// Saves: only the leader keeps a save, in its co-op save file. A member's in-game save goes to memory only (its flush is
// blocked) so nothing lands on the member's disk and nothing of the member's own progress is involved. A member that comes
// in later (its game closed, or it joined while the leader plays) asks with LOAD (CO-OP); the leader sends its newest save
// (kept up to date on every save point) and the member loads it.
//
// NEW GAME for the party (the Roxas prologue together): when the leader confirms NEW GAME on the title while a member waits
// at its title (or chooses the lobby's New game for the party), each such member is sent "begin" and drives its own title
// to NEW GAME (cursor to row 0, confirm). The game's NEW GAME screens (exe+0x2B7420: page 0 difficulty, 1 vibration,
// 2 start; their state at exe+0xB1D800) take their choices from the list event exe+0x2F9440, which native_config.cpp
// hooks: a member's events come from here (the row under the cursor on pages 0 and 1, then it waits on the start page and
// says "ready"); the leader plays its screens itself, and its start waits (the game keeps running, the event is held back)
// until every member is ready, then "go" carries the leader's difficulty (exe+0xB1D810, filed into the save by
// exe+0x2B88C0) and both games start. Leaving the screens sends "cancel" and the members back out too. A member's NEW GAME
// save stays in memory (the party container), the leader's goes to the co-op save file; a member that comes later asks to
// join once the leader plays and gets its game as it is now.
//
// KH2COOP_PARTY=0 turns all of this off; KH2COOP_PARTY_WAIT_MS (default 12000) is how long the leader's load waits for
// a member.

#include "party_save.hpp"
#include "prologue_skip.hpp"

#include <windows.h>
#include <intrin.h>

#include <algorithm>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <random>
#include <vector>

#include "avatar_link.hpp"
#include "common.hpp"
#include "lobby_page.hpp"
#include "coop_save.hpp"
#include "diag_hud.hpp"
#include "endless_void.hpp"
#include "native_config.hpp"
#include "install_check.hpp"
#include "own_character.hpp"
#include "own_gear.hpp"
#include "own_rules.hpp"
#include "character_skin.hpp"
#include "chest_sync.hpp"
#include "aggro.hpp"
#include "follow.hpp"
#include "game_over.hpp"
#include "join_rules.hpp"
#include "reach_rules.hpp"
#include "limit_sync.hpp"
#include "link_watch.hpp"
#include "mission_sync.hpp"
#include "puppet.hpp"
#include "packet_checks.hpp"
#include "title_menu.hpp"
#include "party_link.hpp"
#include "steam_link.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

constexpr std::uint32_t kMagic = 0x3B32484B;  // "KH2;"
constexpr std::uint8_t kVersion = 1;
enum Type : std::uint8_t {
    kTypeState = 1, kTypeOffer = 2, kTypeChunk = 3, kTypeAck = 4, kTypeReady = 5, kTypeResult = 6, kTypeNewGame = 7,
    kTypeJoinStatus = 8, kTypeSaved = 9
};
enum NgStage : std::uint8_t { kNgBegin = 1, kNgGo = 2, kNgCancel = 3 };
enum State : std::uint8_t { kTitleReady = 0, kBusy = 1, kLoading = 2, kInGame = 3, kOther = 4, kAlone = 5 };
enum Result : std::uint8_t { kResultStarted = 0, kResultNotAtTitle = 2, kResultDamaged = 3, kResultNoRoom = 4, kResultFailed = 5 };
constexpr int kChunkBytes = 1000;
constexpr int kMaxChunks = 128;
constexpr std::uint32_t kMaxSave = kChunkBytes * kMaxChunks;
constexpr int kMinSaveBytes = 0x8000;  // a slot is 69568 bytes; smaller reads are previews and headers
constexpr const char kSlotPrefix[] = "BISLPM-66675FM-";

#pragma pack(push, 1)
struct Header {
    std::uint32_t magic;
    std::uint8_t type, version;
    std::uint16_t look;  // a state's: the character its player picked (the lobby shows it); 0 in the others
    std::uint32_t build, session;
};
// Join where I am: the host tells a friend that asks to join why it waits (a reason code of kJoinReasons), once a second.
struct JoinStatusPacket {
    Header h;
    std::uint8_t reason, waitedMinutes, pad[2];
};
struct StatePacket {
    Header h;
    std::uint8_t leader, state, hasSave, wantJoin;
    char name[24];
};
struct OfferPacket {
    Header h;
    std::uint32_t size, crc;
    std::uint16_t chunks;
    std::uint8_t slot, late;
    std::uint32_t playthrough;  // own_character.cpp: the host's playthrough (each friend's own character in it)
    std::uint32_t gearSave, load;  // own_rules.hpp "an older save": the sum of the host's loaded save, its load number
};
// The host wrote a save: each friend keeps what it wears with that save's sum.
struct SavedPacket {
    Header h;
    std::uint32_t save, playthrough, load;
};
struct ChunkPacket {
    Header h;
    std::uint16_t index, length;
    std::uint8_t data[kChunkBytes];
};
struct AckPacket {
    Header h;
    std::uint16_t have, total;
    std::uint8_t complete, pad;
    std::uint8_t bits[kMaxChunks / 8];
};
struct ReadyPacket {
    Header h;
    std::uint8_t stage, pad[3];
};
struct ResultPacket {
    Header h;
    std::uint8_t code, pad[3];
};
struct NewGamePacket {
    Header h;
    std::uint8_t stage, difficulty, pad[2];
    std::uint32_t playthrough;  // own_character.cpp: the new game's playthrough
    std::uint32_t load;         // own_rules.hpp "load number"
};
#pragma pack(pop)
static_assert(sizeof(Header) == 16);

constexpr std::uintptr_t kScene = 0x9006B4;       // u32: 1 field, 2 Gummi, 4 title
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;       // u8: world (0xFF = none)
constexpr std::uintptr_t kRowsLayout = 0xB1D5D8;  // u64: the title's rows layout (0 until the menu is up)
constexpr std::uintptr_t kAction = 0xB1D5E0;      // i32: 1 Load, 5 waiting, -1 none
constexpr std::uintptr_t kCursor = 0xB1D5E4;      // i32: title row
constexpr std::uintptr_t kRowCount = 0xB1D5F0;    // i32: 4 with our row
constexpr std::uintptr_t kTheaterFlag = 0xB0D54D;
constexpr std::uintptr_t kMenuBusy = 0x9006B0;
constexpr std::uintptr_t kSavePicked = 0xBEDF60;  // u8: the save list picked a save
constexpr std::uintptr_t kMenuState = 0xBEE64C;   // i32: the menu system's state (12 while the title's list is usable)
constexpr std::uintptr_t kPadPressed = 0xBF31A0 + 8;  // u64: buttons pressed this frame (game layout: 4 = confirm)
constexpr std::uintptr_t kActiveContainer = 0x79CB10;  // container*: the save in use (ours while a party list is open)
constexpr std::uintptr_t kSaveList = 0xBEF650;    // u64: the save list's widget (0 when none); shorts: +2 selected, +0x16 count
// The direct load: the save list's confirm ends in state 18's sub-step 0x34 (exe+0x2E58C0), which copies the read slot
// into the live save, rebuilds the game from it and applies its options; the list then fades the screen out and sets
// kSavePicked, which the title menu (exe+0x2B35A0) consumes by itself.
constexpr std::uintptr_t kCopySave = 0x2ED0E0;         // (src): the slot (src, else the list's buffer) -> the live save
constexpr std::uintptr_t kRebuildFromSave = 0x3A05F0;  // (): the game's state from the live save
constexpr std::uintptr_t kSaveOptions = 0x2E5000;      // (): the live save's option bits (+0x41A4)
constexpr std::uintptr_t kFadeOut = 0x156CE0, kFadeIn = 0x156C90;  // (fade, frame pairs, 0): to black / back
constexpr std::uintptr_t kFadeObject = 0xABB3B0;       // the screen fade (exe+0x156DC0 returns it); +0x108 4 = black
constexpr std::uint32_t kSlotBytes = 69568;            // a slot as the game reads it (0x10FC0, the copy's size)
constexpr std::uintptr_t kLiveSave = 0x9A98B0;         // the game's working save (the copy's destination)
const std::uint8_t kCopySaveBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0x1D};
const std::uint8_t kRebuildBytes[] = {0x48, 0x83, 0xEC, 0x28, 0x48, 0x8D, 0x15};
const std::uint8_t kSaveOptionsBytes[] = {0x48, 0x83, 0xEC, 0x28, 0xE8};
const std::uint8_t kFadeOutBytes[] = {0x44, 0x88, 0x81, 0x00, 0x01, 0x00, 0x00, 0xC7, 0x81, 0x08, 0x01, 0x00, 0x00, 0x03};
const std::uint8_t kFadeInBytes[] = {0x44, 0x88, 0x81, 0x00, 0x01, 0x00, 0x00, 0xC7, 0x81, 0x08, 0x01, 0x00, 0x00, 0x01};
constexpr std::int32_t kCoopRow = 2, kRows = 4, kActionWaiting = 5;
constexpr std::uint16_t kPadUp = 0x0010, kPadDown = 0x0040, kPadConfirm = 0x4000;  // the game's raw pad bits (PS2 layout)
constexpr std::uintptr_t kTitleMode = 0xB1D5EC;     // i32: 0 the title menu, 1 the NEW GAME screens (exe+0x2B7420), 2 Theater
constexpr std::uintptr_t kNgState = 0xB1D800;       // i32*: the NEW GAME screens: [0] page (0 difficulty, 1 vibration,
                                                    // 2 start), [1] 0 opening, 1 taking input, 2 leaving the page
constexpr std::uintptr_t kNgList = 0xB1D7E0, kNgStartList = 0xB1D7E8;  // u64: their list widgets (pages 0-1, page 2)
constexpr std::uintptr_t kNgDifficulty = 0xB1D810;  // u32: the difficulty chosen (exe+0x2B88C0 files it into the save)

constexpr std::uintptr_t kContainerRead = 0x100EF0;  // int(container, dest, name, size)
constexpr std::uint8_t kContainerReadBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C,
                                                0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57};
constexpr std::uintptr_t kContainerWrite = 0x101590;  // void(container, data, name, size): a save is filed
constexpr std::uint8_t kContainerWriteBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C,
                                                 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57};
using PFN_Read = int(__fastcall*)(std::uintptr_t, void*, const char*, int);
using PFN_Write = void(__fastcall*)(std::uintptr_t, const void*, const char*, int);
PFN_Read g_realRead = nullptr;
PFN_Write g_realWrite = nullptr;

bool g_enabled = false, g_leader = false, g_inited = false;
bool g_ownRow = false;  // the leader took the title's own NEW GAME or LOAD row (PartyNoteTitleRow)
bool g_armed = false;  // the settings allow the party and its hooks are in; g_enabled also needs a role (SetRole)
std::uint64_t g_frameNo = 0;
ULONGLONG g_waitMs = 12000;
std::uint32_t g_session = 0;
char g_ourName[25] = {};
char g_inviteName[25] = {};  // the friend the leader invited last
ULONGLONG g_inviteAt = 0;

template <typename T>
T Read(std::uintptr_t rva) {
    return *reinterpret_cast<const volatile T*>(GameBase() + rva);
}

bool Readable(std::uintptr_t p, std::size_t n) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!p || VirtualQuery(reinterpret_cast<void*>(p), &mbi, sizeof(mbi)) != sizeof(mbi)) return false;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) return false;
    return p + n <= reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

std::uint32_t Crc32(const std::uint8_t* data, std::size_t n) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < n; ++i) {
        crc ^= data[i];
        for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

// ---- What the other games last told us, by player id (the leader is 0; with two players the friend is 1) ----
struct PeerInfo {
    bool seen = false, leader = false, hasSave = false, wantJoin = false, buildMismatch = false;
    ULONGLONG at = 0;
    std::uint8_t state = kOther;
    std::uint8_t lookSent = 0, look = 0;  // the character its player picked, and what this game shows for it
    char name[25] = {};
    std::uint32_t load = 0;  // the leader's load number (0 for a member)
} g_peers[kPartyPlayerCount];
constexpr unsigned kLeaderId = 0;

unsigned Players() { return (std::min)(NetLinkPlayerCount(), static_cast<unsigned>(kPartyPlayerCount)); }
bool Fresh(unsigned id) { return id < kPartyPlayerCount && g_peers[id].seen && GetTickCount64() - g_peers[id].at < 3000; }
bool IsMember(unsigned id) { return id != kLeaderId && Fresh(id) && !g_peers[id].leader && !g_peers[id].buildMismatch; }
bool PeerIsLeader() { return Fresh(kLeaderId) && g_peers[kLeaderId].leader && !g_peers[kLeaderId].buildMismatch; }
// The leader: some member is here; a member: the leader is here.
bool PeerFresh() {
    if (!g_leader) return Fresh(kLeaderId);
    for (unsigned id = 1; id < Players(); ++id)
        if (Fresh(id)) return true;
    return false;
}
// A player's name: what its game said, else Leader / Friend (the online party of 3 to 5: Player 2, Player 3, ...).
const char* NameOf(unsigned id) {
    static char fallback[kPartyPlayerCount][12];
    if (id >= kPartyPlayerCount) return "?";
    if (g_peers[id].name[0]) return g_peers[id].name;
    if (id == kLeaderId) return "Host";
    if (Players() < 3) return "Friend";
    std::snprintf(fallback[id], sizeof(fallback[id]), "Player %u", id + 1);
    return fallback[id];
}

// For the log: players post theirs in public, so it says P1, P2, ... and never a name.
const char* LogNameOf(unsigned id) {
    static char text[kPartyPlayerCount][4];
    if (id >= kPartyPlayerCount) return "?";
    std::snprintf(text[id], sizeof(text[id]), "P%u", id + 1);
    return text[id];
}

// ---- Our own state ----
bool OnTitle() { return Read<std::uint32_t>(kScene) == 4; }
bool TitleReady() {
    return OnTitle() && Read<std::uint64_t>(kRowsLayout) != 0 && Read<std::int32_t>(kRowCount) == kRows &&
           Read<std::uint8_t>(kTheaterFlag) != 0 && Read<std::int32_t>(kAction) != kActionWaiting &&
           Read<std::uint8_t>(kMenuBusy) == 0;
}

enum class Step { kNone, kWaitTitle, kRow, kOpen, kList, kConfirm, kWaitPicked, kFailed, kNgRow, kNgOpen, kNgDialog,
                  kDirect, kDirectFade };
struct Auto {
    Step step = Step::kNone;
    ULONGLONG startedAt = 0, stepAt = 0, nextAt = 0, lastRunAt = 0;  // lastRunAt: MemberStep's last run
    ULONGLONG pressAt = 0;  // the last press: the confirm retries count from it (a long busy wait must not make them due at once)
    int tries = 0, stable = 0;
    char failText[72] = {};  // the raw reason (log only)
    PartyFail failKind = PartyFail::kNone;
} g_auto;

// NEW GAME for the party. The leader: which members follow (bits by player id) and how far they are.
struct LeaderNg {
    bool active = false, dialogSeen = false, pending = false, started = false;
    std::uint32_t session = 0;
    unsigned members = 0, ready = 0, failed = 0;
    int pendingEvent = 0;
    std::uint8_t difficulty = 0;
    // The leader's Skip the Prologue, kept from the start: prologue_skip.cpp forgets it once its own skip has run, and a late
    // "go" (up to a minute) would then tell that friend to play the prologue.
    bool skip = false;
    ULONGLONG at = 0, lastBegin = 0, pendingUntil = 0, goAt = 0, lastGo = 0, lastNotice = 0;
} g_ngLead;
// The leader's cancel goes out for a couple of seconds (one datagram can be lost); the session and members are g_ngLead's.
ULONGLONG g_ngCancelUntil = 0, g_ngCancelLast = 0;
// A member: following the leader's NEW GAME (the session stays after the end, so late repeats are ignored).
struct MemberNg {
    bool active = false, go = false, cancel = false;
    std::uint32_t session = 0;
    std::uint8_t difficulty = 0;
    std::uint32_t playthrough = 0, load = 0;  // the new game's and the host's load number, from the go
    ULONGLONG at = 0, lastReady = 0, lastSeen = 0, pageTwoAt = 0;  // lastSeen: the leader's last NEW GAME packet of this session
} g_ngMem;
// A request from the lobby to the title (the save list, a new game): consumed by the title when it can act on it. It lives
// 15 s, and that clock stands still while the title is busy (PartySaveFrame); 40 s at most. Then it is dropped with a notice.
struct Request {
    ULONGLONG at = 0, first = 0;
    void Set() { at = first = GetTickCount64(); }
    void Clear() { at = first = 0; }
    bool Live() const { const ULONGLONG now = GetTickCount64(); return at != 0 && now - at < 15000 && now - first < 40000; }
};
Request g_newGameReq;
bool NewGameRequestLive() { return g_newGameReq.Live(); }

struct Rx {
    bool active = false, complete = false, applied = false;
    std::uint32_t session = 0, size = 0, crc = 0;
    int chunks = 0, have = 0, slot = 0, finalAcks = 0;
    std::vector<std::uint8_t> data;
    bool got[kMaxChunks] = {};
    ULONGLONG lastAck = 0, doneAt = 0;
    bool late = false;
    std::uint32_t gearSave = 0, load = 0;
    ULONGLONG lastProgress = 0;  // the last offer or new chunk: a transfer that goes quiet is dropped
} g_rx;

struct Capture {
    bool valid = false;
    int slot = 0;
    std::vector<std::uint8_t> data;
    std::uint32_t crc = 0;
    ULONGLONG at = 0;
} g_cap;
// The host's game as it is now (the working save, exe+0x9A98B0), for a friend that joins while we play: its own buffer, so
// g_cap keeps the last real save for the next party load from the title or a save point's write.
Capture g_liveCap;

// Worn gear and an older save (own_rules.hpp). The host: the sum of the save it loaded last and its load number;
// the save it wrote, told to the friends for a second (one datagram can be lost).
std::uint32_t g_loadedSave = 0, g_loadNo = 0, g_savedSum = 0;
ULONGLONG g_savedUntil = 0, g_savedLast = 0;

// The save's own checksum (endless_void.cpp: +8).
std::uint32_t SaveSum(const void* save, std::size_t size) {
    std::uint32_t sum = 0;
    if (size >= 12) std::memcpy(&sum, static_cast<const std::uint8_t*>(save) + 8, sizeof(sum));
    return sum;
}

// Random, so a restarted game never repeats a number a friend remembers. Never 0.
std::uint32_t LoadNo() {
    if (!g_loadNo) g_loadNo = std::random_device{}() | 1u;
    return g_loadNo;
}

bool g_loadPlayed = false;  // the field came up since that load

// Our game is another one now: the save with sum `save` loaded at the title, or a new game (0).
void NoteHostLoad(std::uint32_t save) {
    if (join::SameHostLoad(save, g_loadedSave, g_loadPlayed)) return;
    g_loadPlayed = false;
    g_loadedSave = save;
    g_loadNo = 0;
    LoadNo();
    g_savedUntil = 0;
}

struct Tx {
    bool active = false, anyAck = false, complete = false, ready = false, failed = false, late = false;
    std::uint32_t session = 0, crc = 0;
    int chunks = 0, acked = 0, slot = 0;
    std::vector<std::uint8_t> data;  // a copy of the save being sent (the capture can change under a running transfer)
    bool done[kMaxChunks] = {};
    ULONGLONG sentAt[kMaxChunks] = {};
    ULONGLONG started = 0, lastOffer = 0, finishedAt = 0;
    char failText[72] = {};  // the raw reason (log only)
    PartyFail failKind = PartyFail::kNone;
    bool retried = false;  // a damaged copy was sent again once
} g_tx[kPartyPlayerCount];  // the leader: one transfer per member, by player id (each with its own session)

ULONGLONG g_pickedAt = 0, g_loadingUntil = 0, g_lastState = 0, g_wantJoinUntil = 0, g_lastOverlay = 0;
ULONGLONG g_lastLate[kPartyPlayerCount] = {};
int g_lateFails = 0;       // member: late copies that did not load since we last reached the field (join::kLateTries)
// Member, this role (join::ShouldAutoAsk): the lobby was shown, it was closed with Back, we have been in a game, and
// our copies kept failing.
bool g_lobbyOpened = false, g_declined = false, g_beenInField = false, g_gaveUp = false;
bool g_latePicked = false;  // member: the save we picked is a late copy
bool g_saveUsable = false;  // the leader's save is filed here and not loaded yet
join::LobbyReturn g_lobbyReturn;  // the automatic load closed the lobby: back when it fails
bool g_directLoad = true;   // PARTY_DIRECT_LOAD: a member loads the leader's save directly (else it walks its title)
bool g_lateLive = true;  // PARTY_LATE_LIVE (1): a late join gets the host's game as it is now (the working save), not
                         // the last save; 0: the last save
bool g_debugLosePick = false;  // debug (PARTY_DEBUG_LOSE_PICK=1): the direct load's pick is taken back, the load
                               // never starts
bool g_tellArrival = false;  // a direct load ran: log the first room it puts us in
bool g_fadedByUs = false;   // our fade to black is up: a load that doesn't start brings the screen back
bool g_prevPicked = false, g_overlayOn = false, g_waitingForReady = false, g_hooksOn = false;
Request g_listReq;             // the lobby asked for the save list (consumed by the title)
ULONGLONG g_lastFrameAt = 0;
bool g_steamNamed = false;     // g_ourName is our own NAME or Steam name (else the default, which follows our player id)

State OurState() {
    const ULONGLONG now = GetTickCount64();
    const std::uint32_t scene = Read<std::uint32_t>(kScene);
    const std::uint8_t world = Read<std::uint8_t>(kNow);
    if (g_leader && join::HostPlaysAlone(g_ownRow, OnTitle())) return kAlone;
    if (scene == 1 && world != 0xFF) return kInGame;
    if (g_loadingUntil > now) return kLoading;
    if (scene == 4) {
        if ((g_rx.active && !g_rx.applied) || (g_auto.step != Step::kNone && g_auto.step != Step::kFailed)) return kBusy;
        // A leader's title under a dialog is still its title (kOther would read as away from it: flying, the World Map).
        return TitleReady() ? kTitleReady : g_leader ? kBusy : kOther;
    }
    return kOther;
}

void FillHeader(Header& h, Type type, std::uint32_t session) {
    h.magic = kMagic;
    h.type = type;
    h.version = kVersion;
    h.look = 0;
    h.build = NetLinkBuild();
    h.session = session;
}

void SendState() {
    StatePacket p{};
    FillHeader(p.h, kTypeState, g_leader ? LoadNo() : 0);  // the host's state says which load its game is
    p.h.look = static_cast<std::uint8_t>(CharacterSkinNextOwnLook());  // the link's features packet starts only with the game
    p.leader = g_leader ? 1 : 0;
    p.state = OurState();
    p.hasSave = g_cap.valid ? 1 : 0;
    p.wantJoin = g_wantJoinUntil > GetTickCount64() ? 1 : 0;
    if (!g_steamNamed && !g_leader && Players() > 2)  // our player id comes when the host lets us in
        std::snprintf(g_ourName, sizeof(g_ourName), "Player %u", NetLinkPlayerId() + 1);
    std::snprintf(p.name, sizeof(p.name), "%s", g_ourName);
    NetLinkSendRaw(&p, sizeof(p));
    g_lastState = GetTickCount64();
}

// A member's answers go to the leader only (in the online party the other members have no use for them).
void SendToLeader(const void* data, int len) { NetLinkSendRawTo(kLeaderId, data, len); }

void SendResult(std::uint32_t session, Result code) {
    ResultPacket p{};
    FillHeader(p.h, kTypeResult, session);
    p.code = code;
    SendToLeader(&p, sizeof(p));
}

void Notice(const wchar_t* text, unsigned ms) {
    InfoPanelNotice(text, ms);
}

// A failure kind as a short player text (menu-safe: it is shown in the native lobby). The raw reasons stay in the log.
const char* FailTextOf(PartyFail kind, bool forLeader) {
    switch (kind) {
        case PartyFail::kTitleStuck: return forLeader ? "Their title did not respond" : "The title did not respond";
        case PartyFail::kTooLong:    return forLeader ? "It took too long" : "Loading took too long";
        case PartyFail::kNoLoad:     return "The save did not load";
        case PartyFail::kNotAtTitle: return forLeader ? "They left the title screen" : "You left the title screen";
        case PartyFail::kInGame:     return forLeader ? "They are in a game" : "You are in a game";
        case PartyFail::kDamaged:    return "The save arrived damaged";
        case PartyFail::kNoRoom:     return "There was no room for the save";
        case PartyFail::kSaveFile:   return "The co-op save file cannot be used";
        case PartyFail::kNewGame:    return forLeader ? "They could not follow the new game" : "Following the new game failed";
        case PartyFail::kOther:      return forLeader ? "It could not load by itself" : "The save did not load by itself";
        default:                     return "";
    }
}

// ---- Overlay (the lobby panel on the title screen) ----
// A fallback for when the native title dialogs are not ready; the LOAD (CO-OP) wording is only used here.
// Lines: a leader with five members needs about eleven (the header, its own, one per member, ready, the slot).
constexpr int kLobbyLines = 12;
struct Lines {
    wchar_t text[kLobbyLines][96];
    int count = 0;
    void Add(const wchar_t* fmt, ...) {
        if (count >= kLobbyLines) return;
        va_list args;
        va_start(args, fmt);
        std::vswprintf(text[count++], 96, fmt, args);
        va_end(args);
    }
};

void WideName(wchar_t* out, int size, const char* name) {
    MultiByteToWideChar(CP_UTF8, 0, name, -1, out, size);
    out[size - 1] = 0;
}

void UpdateOverlay() {
    g_lastOverlay = GetTickCount64();
    if (NativeTitleDialogsReady()) {  // the party's lobby is a native title screen dialog: no panel needed
        if (g_overlayOn) InfoPanelLobby(nullptr, 0);
        g_overlayOn = false;
        return;
    }
    if (!g_enabled || !OnTitle()) {
        if (g_overlayOn) InfoPanelLobby(nullptr, 0);
        g_overlayOn = false;
        return;
    }
    Lines l;
    wchar_t other[40];
    const bool here = PeerFresh();
    if (g_leader) {
        l.Add(L"MULTIMIX PARTY - you are the host");
        if (!here) {
            l.Add(L"Waiting for a friend to join...");
            if (NetLinkIsSteam()) l.Add(L"Press F7 to open your Steam friends and invite one (or they use Join Game on you).");
            else l.Add(L"Friends pick ONLINE then Your Network.");
        }
        bool anyReady = false;
        for (unsigned id = 1; id < Players(); ++id) {  // a line for each member
            if (!Fresh(id)) continue;
            const PeerInfo& p = g_peers[id];
            const Tx& tx = g_tx[id];
            WideName(other, 40, NameOf(id));
            const wchar_t* what = p.state == kTitleReady || p.state == kBusy ? L"ready"
                                  : p.state == kLoading  ? L"loading"
                                  : p.state == kInGame   ? L"already playing; they can join with LOAD (CO-OP)"
                                                         : L"starting up";
            if (p.buildMismatch)
                l.Add(L"%.10ls has another version. %hs", other, SameVersionAdvice());
            else if (tx.active && !tx.ready && !tx.failed && tx.complete)
                l.Add(L"%ls has your save and is getting ready to load it...", other);
            else if (tx.active && !tx.ready && !tx.failed)
                l.Add(L"Sending your save to %ls... %d of %d parts", other, tx.acked, tx.chunks);
            else if (tx.failed)
                l.Add(L"%ls could not load your save: %hs", other, FailTextOf(tx.failKind, true));
            else
                l.Add(L"%ls (%ls)", other, what);
            anyReady = anyReady || (!p.buildMismatch && p.state == kTitleReady);
        }
        if (anyReady) l.Add(L"Choose LOAD (CO-OP) and a save: everyone at the title loads it with you.");
        if (g_cap.valid) l.Add(L"Party save: slot %d", g_cap.slot);
    } else {
        const PeerInfo& leader = g_peers[kLeaderId];
        WideName(other, 40, NameOf(kLeaderId));
        l.Add(L"MULTIMIX PARTY");
        if (!here || !leader.leader) {
            l.Add(L"Looking for the party host...");
            l.Add(L"Steam: use Join Game on your friend. LAN: check the address.");
        } else if (leader.buildMismatch) {
            l.Add(L"The host has another version.");
            l.Add(L"%hs", SameVersionAdvice());
        } else {
            l.Add(L"Party host: %ls", other);
            if (g_rx.active && !g_rx.complete)
                l.Add(L"Receiving the host's save... %d%%", g_rx.chunks ? g_rx.have * 100 / g_rx.chunks : 0);
            else if (g_auto.step == Step::kFailed)
                l.Add(L"Could not load automatically: %hs", FailTextOf(g_auto.failKind, false));
            else if (g_auto.step != Step::kNone)
                l.Add(L"Loading the host's save with them...");
            else if (g_saveUsable)
                l.Add(L"The host's save is here: choose LOAD (CO-OP) to start.");
            else if (leader.state == kAlone)
                l.Add(L"%ls now plays alone.", other);
            else if (leader.state == kInGame)
                l.Add(L"%ls is already playing. Choose LOAD (CO-OP) to join.", other);
            else
                l.Add(L"Waiting for %ls to pick a save. No save of yours is needed.", other);
        }
    }
    const wchar_t* pointers[kLobbyLines];
    for (int i = 0; i < l.count; ++i) pointers[i] = l.text[i];
    InfoPanelLobby(pointers, l.count);
    g_overlayOn = true;
}

// ---- Leader: capture the loaded save ----
int SlotOf(const char* name) {
    const char* base = std::strrchr(name, '/');
    base = base ? base + 1 : name;
    const char* at = std::strstr(base, kSlotPrefix);
    if (!at) return -1;
    const char* digits = at + sizeof(kSlotPrefix) - 1;
    if (digits[0] < '0' || digits[0] > '9' || digits[1] < '0' || digits[1] > '9') return -1;
    return (digits[0] - '0') * 10 + (digits[1] - '0');
}

void KeepCapture(int slot, const void* data, int size, const char* why) {
    g_cap.valid = true;
    g_cap.slot = slot;
    g_cap.data.assign(static_cast<const std::uint8_t*>(data), static_cast<const std::uint8_t*>(data) + size);
    // A slot read from disk can still hold Endless Void, and a friend's game may have no such item.
    if (const std::size_t cleared = EndlessVoidScrubCopy(g_cap.data.data(), g_cap.data.size()))
        LogLine("party: the save copy for friends holds no Endless Void (%zu places cleared)", cleared);
    g_cap.crc = Crc32(g_cap.data.data(), g_cap.data.size());
    g_cap.at = GetTickCount64();
    LogLine("party: the leader's save is slot %d (%d bytes, crc %08X, starts %02X %02X %02X %02X; %s)", slot, size, g_cap.crc,
        g_cap.data[0], g_cap.data[1], g_cap.data[2], g_cap.data[3], why);
}

bool StartOffer(bool late);
void PumpTransfer();
void LeaderWaitForMembers();
int ListSelected(int& count);

// A game that isn't a friend in a party (alone, or with no role yet) still tells own_character.cpp which slot it
// loads and saves: a slot saved over while playing alone must not keep a party playthrough it no longer holds.
bool NotAFriend() {
    PartyView v;
    PartyGetView(v);
    return !(v.linked && !v.leader);
}

// Endless Void goes back into every whole save the game reads, at the title or at Game Over (endless_void.cpp).
struct RestoreOnReturn {
    std::uintptr_t container;
    void* dest;
    const char* name;
    int size, result;
    ~RestoreOnReturn() {
        if (size > 0 && result == size && static_cast<std::uint32_t>(size) >= kSlotBytes && dest &&
            Readable(reinterpret_cast<std::uintptr_t>(dest), static_cast<std::size_t>(size)))
            EndlessVoidRestoreRead(static_cast<std::uint8_t*>(dest), static_cast<std::size_t>(size),
                PartySaveSlotTag(container, name));
    }
};

int __fastcall HookContainerRead(std::uintptr_t container, void* dest, const char* name, int size) {
    const int result = g_realRead(container, dest, name, size);
    if (!name) return result;
    // On the way out, so the party has seen the save as it is filed.
    const RestoreOnReturn restore{container, dest, name, size, result};
    if (!g_enabled || !g_leader) {  // with no role too (g_enabled is false then)
        if (NotAFriend() && container == reinterpret_cast<std::uintptr_t>(CoopFileCoopContainer()) && result == size &&
            size >= kMinSaveBytes) {
            int count = 0;
            const bool load = join::ReadIsHostLoad(OnTitle(), DefeatLoadScreenOpen(), ListSelected(count) >= 0);
            const int slot = load ? SlotOf(name) : -1;
            if (slot >= 0) {
                if (dest && Readable(reinterpret_cast<std::uintptr_t>(dest), static_cast<std::size_t>(size))) {
                    NoteHostLoad(SaveSum(dest, static_cast<std::size_t>(size)));  // a party can be opened afterwards
                }
                OwnCharacterHostLoaded(slot);
            }
        }
        return result;
    }
    static unsigned logged = 0;
    const bool coop = container && container == reinterpret_cast<std::uintptr_t>(CoopFileCoopContainer());
    int listCount = 0;
    const int listSelected = ListSelected(listCount);
    const bool interactive = listSelected >= 0;
    if (logged < 40 && (size >= 0x1000 || coop)) {
        ++logged;
        LogLine("party: save read: container %s, \"%.40s\", %d asked, %d read, title %d, list selected %d of %d, busy %d, "
            "menu state %d, pad pressed %llX, caller exe+%llX", coop ? "co-op" : "other", name, size, result, OnTitle() ? 1 : 0,
            listSelected, listCount, Read<std::uint8_t>(kMenuBusy), Read<std::int32_t>(kMenuState),
            static_cast<unsigned long long>(Read<std::uint64_t>(kPadPressed)),
            static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - GameBase()));
    }
    if (!coop || result != size || size < kMinSaveBytes) return result;
    const bool onTitle = OnTitle();
    if (!join::ReadIsHostLoad(onTitle, DefeatLoadScreenOpen(), interactive)) return result;
    const int slot = SlotOf(name);
    if (slot < 0) return result;
    if (!dest || !Readable(reinterpret_cast<std::uintptr_t>(dest), static_cast<std::size_t>(size))) return result;
    KeepCapture(slot, dest, size, onTitle ? "loaded at the title" : "loaded at Game Over");
    NoteHostLoad(SaveSum(g_cap.data.data(), g_cap.data.size()));
    OwnCharacterHostLoaded(slot);
    // At Game Over nobody waits at a title: the friends come by its pick (game_over.cpp) or by the new load number.
    if (onTitle) LeaderWaitForMembers();
    return result;
}

void __fastcall HookContainerWrite(std::uintptr_t container, const void* data, const char* name, int size) {
    // Endless Void never goes into a written save (endless_void.cpp): the game copies `data` into the container here
    // (exe+0x10166A, a memcpy), so a scrubbed copy is what gets filed. The live save and the capture keep the original.
    // The copy kept for friends (KeepCapture below) is the filed one too: a friend whose game can't use Endless Void must
    // never load it.
    std::vector<std::uint8_t> scrubbed;
    const void* filed = data;
    if (data && name && size > 0 && static_cast<std::uint32_t>(size) >= kSlotBytes && EndlessVoidReady() &&
        Readable(reinterpret_cast<std::uintptr_t>(data), static_cast<std::size_t>(size))) {
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        scrubbed.assign(bytes, bytes + size);
        if (EndlessVoidScrubSave(scrubbed.data(), scrubbed.size(), PartySaveSlotTag(container, name)))
            filed = scrubbed.data();
    }
    g_realWrite(container, filed, name, size);
    if (!name || !data) return;
    if (!g_enabled || !g_leader) {  // with no role too (g_enabled is false then)
        if (NotAFriend() && container == reinterpret_cast<std::uintptr_t>(CoopFileCoopContainer()) && size >= kMinSaveBytes) {
            const int slot = SlotOf(name);
            if (slot >= 0) OwnCharacterHostSaved(slot);
        }
        return;
    }
    if (container != reinterpret_cast<std::uintptr_t>(CoopFileCoopContainer()) || size < kMinSaveBytes) return;
    const int slot = SlotOf(name);
    if (slot < 0 || !Readable(reinterpret_cast<std::uintptr_t>(data), static_cast<std::size_t>(size))) return;
    KeepCapture(slot, filed, size, "saved in game");
    g_savedSum = SaveSum(g_cap.data.data(), g_cap.data.size());
    g_savedUntil = GetTickCount64() + 1000;  // sent from PartySaveFrame
    if (filed != data) LogLine("party: the save copy kept for friends holds no Endless Void (the one filed)");
    OwnCharacterHostSaved(slot);
}

// ---- Leader: send the save (to each member on its own: its own parts, answers and Ready) ----
bool MemberReadyToLoad(unsigned id) {
    return IsMember(id) && (g_peers[id].state == kTitleReady || g_peers[id].state == kBusy);
}

// One transfer of `source` (the last save, g_cap, or the game as it is now, g_liveCap) to member `id`.
bool StartOffer(unsigned id, bool late, const Capture& source) {
    if (!source.valid || source.data.empty() || source.data.size() > kMaxSave) return false;
    Tx& tx = g_tx[id];
    tx = Tx{};
    tx.active = true;
    tx.late = late;
    tx.session = ++g_session;
    tx.data = source.data;
    tx.slot = source.slot;
    tx.chunks = static_cast<int>((tx.data.size() + kChunkBytes - 1) / kChunkBytes);
    tx.crc = source.crc;
    tx.started = GetTickCount64();
    LogLine("party: sending the leader's save (slot %d, %zu bytes, %d parts) to %s%s", source.slot, source.data.size(), tx.chunks,
        LogNameOf(id), late ? " (it asked to join)" : "");
    return true;
}

bool StartOffer(unsigned id, bool late) { return StartOffer(id, late, g_cap); }

// Copies the game's working save (exe+0x9A98B0, kSlotBytes) to `out`. False on a fault.
bool CopyLiveSave(std::uint8_t* out) {
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(GameBase() + kLiveSave), kSlotBytes);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The host's working save as it is now, into g_liveCap (the last save point's slot number). False on a fault.
bool KeepLiveCapture(unsigned id) {
    std::vector<std::uint8_t> now(kSlotBytes);
    if (!CopyLiveSave(now.data())) {
        LogLine("party: late join: reading our game as it is now faulted; %s gets the last save", LogNameOf(id));
        return false;
    }
    // a friend whose game can't use Endless Void must never load it
    if (const std::size_t cleared = EndlessVoidScrubCopy(now.data(), now.size()))
        LogLine("party: late join: the live save copy holds no Endless Void (%zu places cleared)", cleared);
    g_liveCap.valid = true;
    g_liveCap.slot = g_cap.slot;
    g_liveCap.data.swap(now);
    g_liveCap.crc = Crc32(g_liveCap.data.data(), g_liveCap.data.size());
    g_liveCap.at = GetTickCount64();
    LogLine("party: late join: the game as it is now for %s (crc %08X; the last save's crc %08X)", LogNameOf(id), g_liveCap.crc,
        g_cap.crc);
    return true;
}

void SendOffer(unsigned id) {
    Tx& tx = g_tx[id];
    OfferPacket p{};
    FillHeader(p.h, kTypeOffer, tx.session);
    p.size = static_cast<std::uint32_t>(tx.data.size());
    p.crc = tx.crc;
    p.chunks = static_cast<std::uint16_t>(tx.chunks);
    p.slot = static_cast<std::uint8_t>(tx.slot);
    p.late = tx.late ? 1 : 0;
    p.playthrough = OwnCharacterHostPlaythrough();
    p.gearSave = g_loadedSave;
    p.load = LoadNo();
    NetLinkSendRawTo(id, &p, sizeof(p));
    tx.lastOffer = GetTickCount64();
}

void PumpTransferTo(unsigned id) {
    Tx& tx = g_tx[id];
    if (!tx.active) return;
    const ULONGLONG now = GetTickCount64();
    if (tx.failed || (tx.ready && now - tx.finishedAt > 1500) || now - tx.started > 90000) {
        tx.active = false;
        return;
    }
    if (!tx.anyAck && now - tx.lastOffer >= 250) SendOffer(id);
    if (tx.complete) return;
    int budget = 12;
    for (int i = 0; i < tx.chunks && budget > 0; ++i) {
        if (tx.done[i] || now - tx.sentAt[i] < 150) continue;
        ChunkPacket p{};
        FillHeader(p.h, kTypeChunk, tx.session);
        const std::size_t offset = static_cast<std::size_t>(i) * kChunkBytes;
        const std::size_t length = (std::min)(static_cast<std::size_t>(kChunkBytes), tx.data.size() - offset);
        p.index = static_cast<std::uint16_t>(i);
        p.length = static_cast<std::uint16_t>(length);
        std::memcpy(p.data, tx.data.data() + offset, length);
        NetLinkSendRawTo(id, &p, static_cast<int>(offsetof(ChunkPacket, data) + length));
        tx.sentAt[i] = now;
        --budget;
    }
}

void PumpTransfer() {
    for (unsigned id = 1; id < Players(); ++id) PumpTransferTo(id);
}

// The leader's load waits here (inside the game's save read) until every member at its title says it is at its save
// list, so the games start together. The panel keeps painting, the link keeps being read, and a member that never
// answers costs at most kWaitMs (longer, up to 10 s more, only while a member is still receiving or walking its title).
void LeaderWaitForMembers() {
    unsigned waiting = 0;  // the members we wait for, a bit per player id
    for (unsigned id = 1; id < Players(); ++id) {
        if (!MemberReadyToLoad(id)) continue;
        // The same save is already on its way (the game read the slot twice): wait on that transfer.
        const Tx& tx = g_tx[id];
        const bool sameTransfer = tx.active && !tx.late && !tx.failed && tx.crc == g_cap.crc &&
                                  GetTickCount64() - tx.started < 30000;
        if (!sameTransfer && !StartOffer(id, false)) continue;
        waiting |= 1u << id;
    }
    if (!waiting) {
        LogLine("party: nobody is waiting at a title screen: loading alone (%s)", PeerFresh() ? "the other game is busy" : "no other game");
        // Only say so for a member that is still at its title (not for one already playing or loading).
        bool atTitle = false;
        for (unsigned id = 1; id < Players(); ++id) {
            if (IsMember(id) && Fresh(id) && g_peers[id].state != kInGame && g_peers[id].state != kLoading) atTitle = true;
            if (g_peers[id].seen)
                LogLine("party: %s not waited for: state %d, heard %llu ms ago%s", LogNameOf(id), g_peers[id].state,
                    static_cast<unsigned long long>(GetTickCount64() - g_peers[id].at),
                    g_peers[id].buildMismatch ? ", another build" : "");
        }
        if (atTitle) Notice(L"The others cannot load right now. They can join you later.", 4000);
        return;
    }
    auto settled = [&] {
        for (unsigned id = 1; id < Players(); ++id)
            if ((waiting >> id & 1) && !g_tx[id].ready && !g_tx[id].failed) return false;
        return true;
    };
    // The members still on their way (a transfer or the title walk is running): the wait goes on past kWaitMs for them.
    auto moving = [&] {
        for (unsigned id = 1; id < Players(); ++id)
            if ((waiting >> id & 1) && !g_tx[id].ready && !g_tx[id].failed && Fresh(id) &&
                (g_peers[id].state == kBusy || g_peers[id].state == kLoading))
                return true;
        return false;
    };
    // The game is blocked in this read, so no native dialog can say anything: the notice (drawn by its own thread) does.
    auto sayWaiting = [&] {
        wchar_t text[96];
        unsigned count = 0, only = 0;
        int acked = 0, chunks = 0;
        for (unsigned id = 1; id < Players(); ++id)
            if (waiting >> id & 1) {
                ++count;
                only = id;
                acked += g_tx[id].complete ? g_tx[id].chunks : g_tx[id].acked;
                chunks += g_tx[id].chunks;
            }
        wchar_t name[40];
        WideName(name, 40, NameOf(only));
        if (count == 1) std::swprintf(text, 96, L"Sending your save to %ls... %d of %d parts", name, acked, chunks);
        else std::swprintf(text, 96, L"Sending your save to the party... %d of %d parts", acked, chunks);
        Notice(text, 3000);
    };
    g_waitingForReady = true;
    UpdateOverlay();
    const ULONGLONG begun = GetTickCount64();
    const ULONGLONG soft = begun + g_waitMs, hard = soft + 10000;  // a member still moving gets at most 10 s more
    ULONGLONG saidAt = 0;
    sayWaiting();
    saidAt = begun;
    while (GetTickCount64() < hard) {
        NetLinkIgnore();  // co-op is off at the title: this reads the link and hands the lobby packets on
        PumpTransfer();
        if (settled()) break;
        if (GetTickCount64() >= soft && !moving()) break;  // nothing is moving any more: the old limit holds
        if (GetTickCount64() - g_lastState >= 400) SendState();
        if (GetTickCount64() - g_lastOverlay >= 150) UpdateOverlay();
        if (GetTickCount64() - saidAt >= 1000) {
            sayWaiting();
            saidAt = GetTickCount64();
        }
        Sleep(3);
    }
    g_waitingForReady = false;
    unsigned lateIds = 0, lateCount = 0;
    for (unsigned id = 1; id < Players(); ++id) {
        if (!(waiting >> id & 1)) continue;
        const Tx& tx = g_tx[id];
        if (tx.ready)
            LogLine("party: %s is ready: loading together (%llu ms)", LogNameOf(id), static_cast<unsigned long long>(GetTickCount64() - tx.started));
        else if (tx.failed)
            LogLine("party: %s could not take the save (%s): loading without it", LogNameOf(id), tx.failText);
        else {
            LogLine("party: %s was not ready after %llu ms: loading now; it follows when it can", LogNameOf(id),
                static_cast<unsigned long long>(GetTickCount64() - begun));
            lateIds = id;
            ++lateCount;
        }
    }
    if (lateCount) {
        wchar_t text[96], name[40];
        WideName(name, 40, NameOf(lateIds));
        if (lateCount == 1) std::swprintf(text, 96, L"%ls is still loading. They join you in a moment.", name);
        else std::swprintf(text, 96, L"Some players are still loading. They join you in a moment.");
        Notice(text, 5000);
    }
}

// Join where I am, the busy gate: what keeps a friend's join waiting right now (nullptr: we are calm). The copy is taken
// only after kLiveCalmFrames calm frames in a row (a cutscene can show one calm frame between two scenes); "in a fight"
// (enemies near, no boss) stops counting after kFightWaitMs, so a room that keeps spawning can't hold the join for ever.
constexpr int kLiveCalmFrames = 60;
// The join status codes (JoinStatusPacket.reason): LiveJoinBusy's texts, then "settling" (calm, counting its frames),
// "sending" (the offer is on its way) and "failed" (the host's copy could not be sent).
const char* const kJoinReasons[] = {"", "loading a room", "in a cutscene", "in a menu", "down", "in a Drive Form",
    "in a boss fight", "in a mission", "on the World Map / in a Gummi flight", "in a fight", "settling", "sending", "failed",
    "not saved yet"};
constexpr std::uint8_t kJoinSettling = 10, kJoinSending = 11, kJoinFailed = 12, kJoinNoSave = 13;
std::uint8_t JoinReasonCode(const char* text) {
    if (!text) return 0;
    for (std::uint8_t i = 1; i < sizeof(kJoinReasons) / sizeof(kJoinReasons[0]); ++i)
        if (std::strcmp(kJoinReasons[i], text) == 0) return i;
    return 0;
}
// The host's side of a friend's wait: since when, the last status sent, the notices still to show.
struct LiveWait {
    ULONGLONG since = 0, lastStatus = 0;
    bool offered = false, askNotice = false, joinNotice = false;
    std::uint8_t reason = 0;
};
LiveWait g_liveWait[kPartyPlayerCount];
// The member's side: the last join status from the host (why our ask to join waits) and when it came.
struct JoinStatusSeen {
    std::uint8_t reason = 0, minutes = 0;
    ULONGLONG at = 0;
} g_joinStatus;
// A member's ask to join lasts until the host answers it (its save arrives), we leave the party or close the lobby.
constexpr ULONGLONG kAskUntilAnswered = ~0ULL >> 2;
ULONGLONG g_lateOfferAt = 0;  // a late (live) offer reached us: the host's status still counts until our load starts
// Our game is on its way to its title to join the leader's again: it picked Load at its Game Over (game_over.cpp), or
// it loaded another game while we played (PartySaveFrame). Once there, it asks to join (PartySaveFrame). 0 = no such
// wait. Given up when the title doesn't come within kJoinOnTitleMs.
ULONGLONG g_joinOnTitleAt = 0;
std::uint32_t g_rejoinedLoad = 0;  // the leader's load we left our game for: once each, never a loop
constexpr ULONGLONG kJoinOnTitleMs = 30000;

// Join where I am: the host was busy at the last status (under 3 s old) after its late offer reached us: our load waits
// for it (the live copy loads us straight into the host's room, so we would land in its scene or boss fight).
bool PartyHostBusyForJoiner(const char** why) {
    if (g_leader || !g_lateOfferAt || !g_joinStatus.at || GetTickCount64() - g_joinStatus.at > 3000) return false;
    const std::uint8_t r = g_joinStatus.reason;
    if (r < 1 || r > 9) return false;
    if (why) *why = kJoinReasons[r];
    return true;
}
constexpr ULONGLONG kFightWaitMs = 30000;
constexpr std::uintptr_t kRvaSceneState = 0xB65210, kRvaTalkWindow = ::kh2coop::offsets::kEventObject, kRvaBattle = ::kh2coop::offsets::kAntiInBattle;
int g_liveCalmFrames = 0;
const char* g_liveReason = nullptr;
ULONGLONG g_fightSince = 0;
ULONGLONG g_noticeShownAt = 0;  // our party notice window went up (0: gone again)

const char* LiveJoinBusy() {
    const char* followWhy = nullptr;
    if (!GameCalm(&followWhy)) {
        if (followWhy && std::strstr(followWhy, "menu")) return "in a menu";
        if (followWhy && std::strstr(followWhy, "frozen")) return "in a cutscene";
        if (followWhy && (std::strstr(followWhy, "down") || std::strstr(followWhy, "no Sora"))) return "down";
        if (followWhy && (std::strstr(followWhy, "chest") || std::strstr(followWhy, "item window"))) return "in a menu";
        return "loading a room";
    }
    if (Read<std::uint32_t>(kScene) != 1 || Read<std::uint8_t>(kNow) == 0x0F) return "on the World Map / in a Gummi flight";
    if (Read<std::uintptr_t>(::kh2coop::offsets::kVarBusyC) != 0) return "in a menu";  // a tutorial window holds the leader's game
    if (Read<std::int32_t>(kRvaSceneState) == 3 || Read<std::uint32_t>(kRvaTalkWindow) != 0) return "in a cutscene";
    if (ProxyDriveForm() != 0 || LimitShareAnyLimit()) return "in a Drive Form";
    if (ThreatBossHere()) return "in a boss fight";  // before the mission: a boss fight often has a mission object too
    if (MissionShareRunHere()) return "in a mission";
    if (Read<std::uint32_t>(kRvaBattle) != 0) return "in a fight";
    return nullptr;
}

// Once a frame (the leader in a game): the gate's state and its calm counter.
void TendLiveJoinGate() {
    const ULONGLONG now = GetTickCount64();
    const char* why = nullptr;
    __try {
        why = LiveJoinBusy();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        why = "loading a room";
    }
    const bool fight = why && std::strcmp(why, "in a fight") == 0;
    const bool menu = why && std::strcmp(why, "in a menu") == 0;
    // the window takes a moment to show and is gone within seconds
    if (g_noticeShownAt && (now - g_noticeShownAt > 15000 || (!menu && now - g_noticeShownAt > 1000))) g_noticeShownAt = 0;
    g_fightSince = join::FightClock(g_fightSince, now, fight, menu && g_noticeShownAt != 0);
    if (fight && now - g_fightSince > kFightWaitMs) why = nullptr;  // an ordinary fight is safe to join after a while
    g_liveReason = why;
    g_liveCalmFrames = why ? 0 : (g_liveCalmFrames < 100000 ? g_liveCalmFrames + 1 : g_liveCalmFrames);
}

// Why a live join can't be offered now (nullptr: it can). KH2COOP_PARTY_LATE_LIVE=0 (the last save) never waits.
const char* LiveJoinBlocker() {
    if (!g_lateLive) return nullptr;
    if (g_liveReason) return g_liveReason;
    return g_liveCalmFrames >= kLiveCalmFrames ? nullptr : "settling";
}

// The host's notices in the game's own info window (chest_sync.cpp: letters, digits and . - ! ? ' only; shown only
// when the host is calm, so a notice waits for that): a friend wants to join, and later that it joined.
void NoticeName(unsigned id, char* out, std::size_t size) {
    const char* name = NameOf(id);
    std::size_t n = 0;
    for (; name && *name && n + 1 < size && n < 16; ++name) {
        const char c = *name;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == ' ') out[n++] = c;
    }
    if (n == 0) { std::snprintf(out, size, "Player %u", id + 1); return; }
    out[n] = 0;
}

const char* NoticeAfter(std::uint8_t reason) {
    switch (reason) {
        case 2: return "this scene";
        case 3: return "you close the menu";
        case 5: return "your Drive Form";
        case 6: return "this boss fight";
        case 7: return "this mission";
        case 8: return "you land";
        case 9: return "this fight";
        default: return nullptr;
    }
}

constexpr std::uint16_t kNoticeIcon = 41;  // an item whose icon the window shows (form_look.cpp's notice uses it too)

// The party's notices go through here: the window reads as a menu to the busy gate, which must know it is ours.
bool ShowPartyNotice(const char* text) {
    if (!ChestSyncShowText(text, kNoticeIcon)) return false;
    g_noticeShownAt = GetTickCount64();
    return true;
}

// Who left the party (not the host): said once the window can show, dropped after kLeftNoticeMs or when they are back.
constexpr ULONGLONG kLeftNoticeMs = 60000;
struct LeftNotice {
    ULONGLONG at = 0;
    char name[24] = {};
} g_left[kPartyPlayerCount];
std::uint8_t g_presentMask = 0;
ULONGLONG g_friendHeardAt = 0;  // two players: the friend's last state (its restart does not clear it)

// Who is in the party, a bit per player id. Two players have no member list: the host counts the friend it still hears.
std::uint8_t PresentMask() {
    if (Players() > 2) return static_cast<std::uint8_t>(NetLinkPartyMask());
    if (!g_leader) return 0;
    const bool here = g_friendHeardAt && GetTickCount64() - g_friendHeardAt <= join::kMemberGoneMs;
    return here ? 3 : 1;
}

void TendLeftNotices() {
    const ULONGLONG now = GetTickCount64();
    const std::uint8_t mask = PresentMask();
    const std::uint8_t left = join::LeftMask(g_presentMask, mask, NetLinkPlayerId());
    g_presentMask = mask;
    for (unsigned id = 1; id < kPartyPlayerCount; ++id) {
        LeftNotice& n = g_left[id];
        if ((left >> id) & 1) {
            n.at = now;
            NoticeName(id, n.name, sizeof(n.name));
            LogLine("party: %s left the party", LogNameOf(id));
        }
        if (!n.at) continue;
        if (((mask >> id) & 1) || now - n.at > kLeftNoticeMs) {
            n.at = 0;
            continue;
        }
        char text[96];
        std::snprintf(text, sizeof(text), "%s left. They can join again", n.name);
        if (ShowPartyNotice(text)) {
            LogLine("notice: %s left. They can join again", LogNameOf(id));
            n.at = 0;
        }
    }
}

void SendJoinStatus(unsigned id, std::uint8_t reason);

void TendJoinNotices(unsigned id) {
    LiveWait& w = g_liveWait[id];
    if (!w.since) return;
    // After our offer the friend's load still waits for us to be calm: the status goes on until it plays.
    if (w.offered && g_peers[id].state != kInGame && GetTickCount64() - w.lastStatus >= 500) {
        // the gate's answer, as the offer used it: the raw one calls a long fight busy until it ends
        const char* busy = OurState() == kInGame ? g_liveReason : LiveJoinBusy();
        SendJoinStatus(id, busy ? JoinReasonCode(busy) : kJoinSending);
    }
    char name[24], text[96];
    NoticeName(id, name, sizeof(name));
    // "Wants to join" only while the wait is one the info window can show during (a fight, a boss fight, a mission, a
    // Drive Form: the field is up); a menu or a scene hides it, and once we are calm the join goes ahead at once (the
    // window would only hold it back: its item window counts as busy) and "joined" says it.
    if (w.askNotice && (w.offered || w.reason == kJoinSending || w.reason == kJoinSettling)) w.askNotice = false;
    if (w.askNotice && NoticeAfter(w.reason) && w.reason != 2 && w.reason != 3) {
        const char* after = NoticeAfter(w.reason);
        std::snprintf(text, sizeof(text), "%s wants to join after %s", name, after);
        if (ShowPartyNotice(text)) {
            w.askNotice = false;
            LogLine("notice: %s wants to join after %s", LogNameOf(id), after);
        }
    }
    if (w.offered && w.joinNotice && g_peers[id].state == kInGame) {
        std::snprintf(text, sizeof(text), "%s joined", name);
        if (ShowPartyNotice(text)) {
            LogLine("notice: %s joined", LogNameOf(id));
            w = LiveWait{};
        }
    }
}

// A member asked to join (LOAD (CO-OP) while we play): send the newest save, no waiting.
void SendJoinStatus(unsigned id, std::uint8_t reason) {
    LiveWait& w = g_liveWait[id];
    JoinStatusPacket p{};
    FillHeader(p.h, kTypeJoinStatus, 0);
    p.reason = reason;
    const ULONGLONG mins = w.since ? (GetTickCount64() - w.since) / 60000 : 0;
    p.waitedMinutes = static_cast<std::uint8_t>(mins > 250 ? 250 : mins);
    NetLinkSendRawTo(id, &p, sizeof(p));
    w.lastStatus = GetTickCount64();
    w.reason = reason;
}

void LeaderLateOffer(unsigned id) {
    const PeerInfo& p = g_peers[id];
    LiveWait& w = g_liveWait[id];
    if (!IsMember(id) || !p.wantJoin) {
        if (w.since && !w.offered) LogLine("party: %s stopped waiting (left the party or closed the lobby)", IsMember(id) ? LogNameOf(id) : "a player");
        // A friend that left takes its wait with it, offered or not: the next player in its place asks anew.
        if (!w.offered || !IsMember(id)) w = LiveWait{};
        return;
    }
    const ULONGLONG now = GetTickCount64();
    if (!w.since) {
        w = LiveWait{};
        w.since = now;
        w.askNotice = true;
    }
    static ULONGLONG saidAt[kPartyPlayerCount] = {};
    // The live copy (g_lateLive) is our game as it is now and needs no filed save (a New Game before its first save);
    // without it the friend is told why it waits.
    const bool canSend = g_cap.valid || g_lateLive;
    if (!canSend || g_tx[id].active || p.state != kTitleReady || OurState() != kInGame) {
        if (p.state == kTitleReady && now - saidAt[id] > 3000) {
            saidAt[id] = now;
            LogLine("party: %s asks to join but we cannot send now (save %s, transfer %s, its state %d, ours %d)", LogNameOf(id),
                g_cap.valid ? "known" : "unknown", g_tx[id].active ? "running" : "idle", p.state, OurState());
        }
        const State ours = OurState();
        if (!canSend && p.state == kTitleReady && ours == kInGame && now - w.lastStatus >= 1000)
            SendJoinStatus(id, kJoinNoSave);
        const std::uint8_t away = join::AwayStatus(OnTitle(), ours == kLoading, ours == kInGame, ours == kAlone);
        if (away && p.state == kTitleReady && !g_tx[id].active && now - w.lastStatus >= 1000) SendJoinStatus(id, away);
        return;
    }
    const char* busy = LiveJoinBlocker();
    static const char* saidWhy[kPartyPlayerCount] = {};
    if (busy) {
        if (busy != saidWhy[id] && std::strcmp(busy, "settling") != 0) {
            saidWhy[id] = busy;
            LogLine("party: late join waits for %s: %s", LogNameOf(id), busy);
        }
        const std::uint8_t code = JoinReasonCode(busy);
        if (code != w.reason || now - w.lastStatus >= 1000) SendJoinStatus(id, code ? code : kJoinSettling);
        return;
    }
    saidWhy[id] = nullptr;
    if (now - g_lastLate[id] < 12000) {
        if (now - w.lastStatus >= 1000) SendJoinStatus(id, kJoinSettling);  // the friend still sees "Waiting to Join"
        return;
    }
    g_lastLate[id] = now;
    const bool live = g_lateLive && KeepLiveCapture(id);
    if (!live && !g_cap.valid) {  // the live copy faulted and there is no filed save to fall back on
        SendJoinStatus(id, kJoinFailed);
        return;
    }
    if (StartOffer(id, true, live ? g_liveCap : g_cap)) {
        w.offered = true;
        w.joinNotice = true;
        SendJoinStatus(id, kJoinSending);
    } else {
        SendJoinStatus(id, kJoinFailed);
    }
}

// ---- Member: receive, file, load ----
void SendAck() {
    AckPacket p{};
    FillHeader(p.h, kTypeAck, g_rx.session);
    p.have = static_cast<std::uint16_t>(g_rx.have);
    p.total = static_cast<std::uint16_t>(g_rx.chunks);
    p.complete = g_rx.complete ? 1 : 0;
    for (int i = 0; i < g_rx.chunks && i < kMaxChunks; ++i)
        if (g_rx.got[i]) p.bits[i / 8] |= static_cast<std::uint8_t>(1u << (i % 8));
    SendToLeader(&p, sizeof(p));
    g_rx.lastAck = GetTickCount64();
}

// text is the raw reason (log only); kind is what the player is told (PartyFailText).
// ---- Member: the direct load and the screen fade ----
bool SameBytes(std::uintptr_t rva, const std::uint8_t* bytes, std::size_t n) {
    return kh2coop::ExeCodeIs(rva, bytes, n);
}

bool FadeCodeOk() {
    static int ok = -1;
    if (ok < 0) {
        ok = SameBytes(kFadeOut, kFadeOutBytes, sizeof kFadeOutBytes) && SameBytes(kFadeIn, kFadeInBytes, sizeof kFadeInBytes);
        if (!ok) LogLine("party: the screen fade's code differs on this build: no fade of ours");
    }
    return ok == 1;
}

bool DirectCodeOk() {
    static int ok = -1;
    if (ok < 0) {
        ok = FadeCodeOk() && SameBytes(kCopySave, kCopySaveBytes, sizeof kCopySaveBytes) &&
             SameBytes(kRebuildFromSave, kRebuildBytes, sizeof kRebuildBytes) &&
             SameBytes(kSaveOptions, kSaveOptionsBytes, sizeof kSaveOptionsBytes);
        if (!ok) LogLine("party: the save load's code differs on this build: members walk their title instead");
    }
    return ok == 1;
}

int FadeState() { return Read<std::int32_t>(kFadeObject + 0x108); }

void FadeToBlack(const char* why) {
    if (g_fadedByUs || !FadeCodeOk()) return;
    reinterpret_cast<void(__fastcall*)(std::uintptr_t, int, int)>(GameBase() + kFadeOut)(GameBase() + kFadeObject, 15, 0);
    g_fadedByUs = true;
    LogLine("party: the screen goes black (%s)", why);
}

void FadeBack(const char* why) {
    if (!g_fadedByUs) return;
    g_fadedByUs = false;
    if (!FadeCodeOk()) return;
    reinterpret_cast<void(__fastcall*)(std::uintptr_t, int, int)>(GameBase() + kFadeIn)(GameBase() + kFadeObject, 15, 0);
    LogLine("party: the screen comes back (%s)", why);
}

// The save list's load steps with the leader's slot (sub-step 0x34's order). False on a fault.
bool CopyLeadersSave(const std::uint8_t* slot) {
    __try {
        const std::uintptr_t base = GameBase();
        reinterpret_cast<void(__fastcall*)(const void*)>(base + kCopySave)(slot);
        reinterpret_cast<void(__fastcall*)()>(base + kRebuildFromSave)();
        reinterpret_cast<void(__fastcall*)()>(base + kSaveOptions)();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Why the direct load can't be used now (null: it can).
const char* DirectBlocked() {
    if (!g_directLoad) return "PARTY_DIRECT_LOAD=0";
    if (!DirectCodeOk()) return "the game's code differs";
    if (!g_rx.applied || !g_saveUsable || g_rx.data.size() != kSlotBytes) return "the leader's save isn't a whole slot here";
    int count = 0;
    if (ListSelected(count) >= 0 || Read<std::uintptr_t>(kSaveList) != 0) return "a save list is open";
    if (Read<std::int32_t>(kTitleMode) != 0) return "the title isn't on its menu";
    return nullptr;
}

void AskForFreshCopy();

// Our late copy did not load: a fresh one is asked for (true), or after join::kLateTries it is dropped (false: the
// caller tells the player).
bool LateCopyFailed(Result code, const char* why) {
    const join::LateStep step = join::AfterLateFailure(g_lateFails, OnTitle(), g_declined);
    ++g_lateFails;
    LogLine("party: late join: copy %d did not load (%s): %s", g_lateFails, why,
        step == join::LateStep::AskAgain ? "asking for a fresh one" : "given up");
    if (step == join::LateStep::AskAgain) {
        AskForFreshCopy();
        Notice(L"That did not work. Asking the host again.", 4000);
        return true;
    }
    SendResult(g_rx.session, code);
    g_rx = Rx{};
    g_saveUsable = false;
    g_wantJoinUntil = 0;
    g_gaveUp = true;
    g_lobbyReturn.OnLoadFails(OnTitle());
    return false;
}

void FailAuto(Result code, const char* text, PartyFail kind) {
    FadeBack("the load did not start");
    g_auto.step = Step::kFailed;
    g_auto.failKind = kind;
    std::snprintf(g_auto.failText, sizeof(g_auto.failText), "%s", text);
    if (g_ngMem.active) {  // following the leader's NEW GAME
        g_ngMem.active = false;
        SendResult(g_ngMem.session, code);
        LogLine("party: following the leader's NEW GAME failed: %s", text);
        Notice(L"Could not follow the host into the new game.", 6000);
        return;
    }
    if (g_rx.late) {
        if (LateCopyFailed(code, text)) return;
    } else {
        SendResult(g_rx.session, code);
    }
    LogLine("party: loading the leader's save failed: %s", text);
    Notice(NativeTitleDialogsReady() ? L"Could not load by itself. Press ONLINE and choose Join the Host."
                                     : L"Could not load by itself. Choose LOAD (CO-OP) and the save.", 6000);
}

// The late join's copy is no use now: end the host's transfer (so it can send anew), unfile it and keep asking.
void AskForFreshCopy() {
    for (int i = 0; i < 3; ++i) SendResult(g_rx.session, kResultFailed);
    FadeBack("the copy is given up");  // the title walk is under our black screen and nothing else ends it now
    g_rx = Rx{};
    g_saveUsable = false;
    g_auto = Auto{};
    g_wantJoinUntil = g_declined ? 0 : kAskUntilAnswered;  // Back while the copy was on its way: no other one
    g_lobbyReturn.OnLoadFails(OnTitle());
}

void ApplyReceived() {
    if (!OnTitle()) {  // the transfer finished after we left the title: nothing to drive
        SendResult(g_rx.session, kResultNotAtTitle);
        LogLine("party: the leader's save arrived while we are not at the title: dropped");
        g_rx = Rx{};
        return;
    }
    char name[48];
    std::snprintf(name, sizeof(name), "%s00", kSlotPrefix);  // always list position 0: nothing to scroll to
    if (!CoopFilePartyInject(name, g_rx.data.data(), static_cast<int>(g_rx.data.size()))) {
        if (g_rx.late && LateCopyFailed(kResultNoRoom, "the save could not be filed")) return;
        if (!g_rx.late) SendResult(g_rx.session, kResultNoRoom);
        Notice(L"The host's save could not be prepared.", 6000);
        g_rx = Rx{};  // not busy any more: a late join can try again
        return;
    }
    g_rx.applied = true;
    g_saveUsable = true;
    CoopFilePartySetMode(true);
    g_auto = Auto{};
    g_auto.step = Step::kWaitTitle;
    g_auto.startedAt = g_auto.stepAt = GetTickCount64();
    g_auto.lastRunAt = 0;
    g_lobbyReturn.OnLoadStarts(NativeConfigTitleBusy());
    NativeConfigTitleClose();  // the lobby dialog (if it is open) gives the title back
    LogLine("party: the leader's save (%zu bytes, slot %d) is filed here: loading it from the title screen (directly, or by walking its menu)",
        g_rx.data.size(), g_rx.slot);
}

void OnOffer(const OfferPacket& p) {
    if (g_leader) return;
    if (g_rx.active && g_rx.session == p.h.session) return;  // a repeat
    if (g_auto.step != Step::kNone && g_auto.step != Step::kFailed) {  // a load is being driven already
        static std::uint32_t said = 0;
        if (said != p.h.session) {
            said = p.h.session;
            LogLine("party: the leader's save offer waits: an earlier load is still being driven (step %d)",
                static_cast<int>(g_auto.step));
        }
        return;
    }
    if (OurState() == kInGame || OurState() == kLoading) {
        SendResult(p.h.session, kResultNotAtTitle);
        Notice(L"The host loaded a save. Return to the title to join.", 7000);
        LogLine("party: the leader's save was offered while we are in a game: ignored");
        return;
    }
    if (p.size < static_cast<std::uint32_t>(kMinSaveBytes) || p.size > kMaxSave || p.chunks == 0 || p.chunks > kMaxChunks ||
        p.chunks != (p.size + kChunkBytes - 1) / kChunkBytes ||
        (CoopFileSlotSize() > 0 && p.size > static_cast<std::uint32_t>(CoopFileSlotSize()))) {
        SendResult(p.h.session, kResultNoRoom);
        LogLine("party: a bad offer ignored (%u bytes, %u parts)", p.size, p.chunks);
        static std::uint32_t bad = 0;  // once per offer: it repeats until the host has our answer
        if (p.late && bad != p.h.session) {
            bad = p.h.session;
            if (join::AfterLateFailure(g_lateFails++, OnTitle(), g_declined) == join::LateStep::GiveUp) {
                g_wantJoinUntil = 0;
                g_gaveUp = true;
                Notice(L"The host's save could not be prepared.", 6000);
            }
        }
        return;
    }
    g_wantJoinUntil = 0;  // our ask is answered
    g_lateOfferAt = p.late ? GetTickCount64() : 0;
    g_rx = Rx{};
    g_rx.active = true;
    g_rx.session = p.h.session;
    g_rx.size = p.size;
    g_rx.crc = p.crc;
    g_rx.gearSave = p.gearSave;
    g_rx.load = p.load;
    g_rx.chunks = p.chunks;
    g_rx.slot = p.slot;
    g_rx.late = p.late != 0;
    g_rx.lastProgress = GetTickCount64();
    g_rx.data.assign(p.size, 0);
    g_auto = Auto{};
    LogLine("party: the leader offers its save: slot %u, %u bytes, %u parts", p.slot, p.size, p.chunks);
    OwnCharacterSetHostPlaythrough(p.playthrough, false);
    SendAck();
}

void OnChunk(const ChunkPacket& p, int n) {
    if (!g_rx.active || p.h.session != g_rx.session || g_rx.complete) return;
    if (p.index >= g_rx.chunks || p.length > kChunkBytes || n < static_cast<int>(offsetof(ChunkPacket, data) + p.length)) return;
    const std::size_t offset = static_cast<std::size_t>(p.index) * kChunkBytes;
    if (offset + p.length > g_rx.data.size()) return;
    const std::size_t expected = p.index + 1 == g_rx.chunks ? g_rx.data.size() - offset : static_cast<std::size_t>(kChunkBytes);
    if (p.length != expected) return;  // every part but the last is full; the last holds what remains
    if (!g_rx.got[p.index]) {
        std::memcpy(g_rx.data.data() + offset, p.data, p.length);
        g_rx.got[p.index] = true;
        ++g_rx.have;
        g_rx.lastProgress = GetTickCount64();
    }
    if (g_rx.have < g_rx.chunks) return;
    g_rx.complete = true;
    g_rx.doneAt = GetTickCount64();
    if (Crc32(g_rx.data.data(), g_rx.data.size()) != g_rx.crc) {
        LogLine("party: the leader's save arrived damaged (checksum)");
        if (g_rx.late) {
            if (!LateCopyFailed(kResultDamaged, "checksum")) Notice(L"The host's save arrived damaged.", 6000);
        } else {
            SendResult(g_rx.session, kResultDamaged);  // the leader sends the save once more
            g_rx = Rx{};
        }
        return;
    }
    SendAck();
    g_rx.finalAcks = 2;
    ApplyReceived();
}

// The running transfer to the member that sent this answer (its session must match), or none.
Tx* TxOf(std::uint32_t session, unsigned& id) {
    id = NetLinkReceivePlayerId();
    if (!g_leader || id == kLeaderId || id >= kPartyPlayerCount || !g_tx[id].active || g_tx[id].session != session) return nullptr;
    return &g_tx[id];
}

void OnAck(const AckPacket& p) {
    unsigned id = 0;
    Tx* tx = TxOf(p.h.session, id);
    if (!tx) return;
    tx->anyAck = true;
    for (int i = 0; i < tx->chunks && i < kMaxChunks; ++i)
        if ((p.bits[i / 8] >> (i % 8)) & 1 && !tx->done[i]) {
            tx->done[i] = true;
            ++tx->acked;
        }
    if (p.complete && !tx->complete) {
        tx->complete = true;
        tx->acked = tx->chunks;
        LogLine("party: %s has the whole save (%llu ms)", LogNameOf(id), static_cast<unsigned long long>(GetTickCount64() - tx->started));
    }
}

void SendNewGame(unsigned id, NgStage stage);

void OnReady(const ReadyPacket& p) {
    const unsigned sender = NetLinkReceivePlayerId();
    // A member that reaches its start page after the leader started (or lost the go packets) still gets its go for a minute.
    if (g_leader && g_ngLead.started && p.h.session == g_ngLead.session && sender > 0 && sender < kPartyPlayerCount &&
        (g_ngLead.members >> sender & 1) && GetTickCount64() - g_ngLead.goAt < 60000) {
        if (!(g_ngLead.ready >> sender & 1))
            LogLine("party: new game: %s is ready late (%llu ms after the leader started): answering go", LogNameOf(sender),
                static_cast<unsigned long long>(GetTickCount64() - g_ngLead.goAt));
        g_ngLead.ready |= 1u << sender;
        SendNewGame(sender, kNgGo);
        return;
    }
    if (g_leader && g_ngLead.active && p.h.session == g_ngLead.session && sender < kPartyPlayerCount) {
        if (!(g_ngLead.ready >> sender & 1))
            LogLine("party: new game: %s is ready on its last NEW GAME screen (%llu ms)", LogNameOf(sender),
                static_cast<unsigned long long>(GetTickCount64() - g_ngLead.at));
        g_ngLead.ready |= 1u << sender;
        return;
    }
    unsigned id = 0;
    Tx* tx = TxOf(p.h.session, id);
    if (!tx || tx->ready) return;
    tx->ready = true;
    tx->finishedAt = GetTickCount64();
}

void OnResult(const ResultPacket& p) {
    const unsigned sender = NetLinkReceivePlayerId();
    if (g_leader && g_ngLead.active && p.h.session == g_ngLead.session && sender < kPartyPlayerCount) {
        if (p.code == kResultStarted) LogLine("party: new game: %s started with us", LogNameOf(sender));
        else if (!(g_ngLead.failed >> sender & 1)) {
            g_ngLead.failed |= 1u << sender;
            LogLine("party: new game: %s could not follow (code %u)", LogNameOf(sender), p.code);
        }
        return;
    }
    unsigned id = 0;
    Tx* tx = TxOf(p.h.session, id);
    if (!tx) return;
    if (p.code == kResultStarted) return;
    // A damaged copy: send the save once more with a fresh session. Never for a late join (that would send the last
    // save instead of the game as it is now): its friend asks again.
    if (p.code == kResultDamaged && !tx->late && !tx->retried) {
        if (StartOffer(id, false)) {
            g_tx[id].retried = true;
            LogLine("party: %s got a damaged copy: sending it again", LogNameOf(id));
            return;
        }
    }
    tx->failed = true;
    const char* text = p.code == kResultNotAtTitle ? "it is in a game"
                       : p.code == kResultDamaged  ? "the save arrived damaged"
                       : p.code == kResultNoRoom   ? "no room for the save"
                                                   : "it could not load automatically";
    tx->failKind = p.code == kResultNotAtTitle ? PartyFail::kInGame
                   : p.code == kResultDamaged  ? PartyFail::kDamaged
                   : p.code == kResultNoRoom   ? PartyFail::kNoRoom
                                               : PartyFail::kOther;
    std::snprintf(tx->failText, sizeof(tx->failText), "%s", text);
}

// ---- Member: drive the title screen ----
// The save list's widget: its pointer is set while the list exists; the item count (+0x16) stays 0 while the game is
// still "Checking PC for save data" and filling it, then holds the number of positions (99) while the list is usable.
int ListSelected(int& count) {
    const std::uintptr_t list = Read<std::uintptr_t>(kSaveList);
    count = 0;
    if (!list || !Readable(list, 0x20)) return -1;
    count = *reinterpret_cast<const std::int16_t*>(list + 0x16);
    const int selected = *reinterpret_cast<const std::int16_t*>(list + 2);
    return count > 0 && selected >= 0 && selected < count ? selected : -1;
}

// The open save list shows the party's save (not the Steam save or the co-op file): the only list a member drives.
bool ListIsPartys() { return CoopFileIsParty(reinterpret_cast<void*>(Read<std::uintptr_t>(kActiveContainer))); }

void Press(std::uint16_t bits, ULONGLONG gapMs = 170) {
    PadInject(bits, 4);
    g_auto.pressAt = GetTickCount64();
    g_auto.nextAt = g_auto.pressAt + gapMs;
}

void SetStep(Step step, const char* why) {
    g_auto.step = step;
    g_auto.stepAt = GetTickCount64();
    g_auto.pressAt = 0;
    g_auto.tries = 0;
    g_auto.stable = 0;
    static const char* names[] = {"none", "wait for the title", "cursor to LOAD (CO-OP)", "open the list", "cursor to the save",
                                  "confirm", "wait for the load", "failed", "cursor to NEW GAME", "open the NEW GAME screens",
                                  "the NEW GAME screens follow the leader", "load the save directly",
                                  "wait for the fade"};
    LogLine("party: member step -> %s (%s)", names[static_cast<int>(step)], why);
}

void NotePicked();  // below (the frame's watch of the pick; the direct load runs its part itself)

void MemberStep() {
    if (g_auto.step == Step::kNone || g_auto.step == Step::kFailed) return;
    const ULONGLONG now = GetTickCount64();
    // This runs from the title's menu input. Time while that wasn't called doesn't count against a step or the load: a title
    // can take no input for many seconds after the lobby closes, and the cursor step would fail at its first look, with no
    // press made.
    if (g_auto.lastRunAt && now - g_auto.lastRunAt > 1000 && g_auto.step != Step::kNgDialog) {
        const ULONGLONG gap = now - g_auto.lastRunAt;
        g_auto.stepAt += gap;
        g_auto.startedAt += gap;
        if (g_auto.pressAt) g_auto.pressAt += gap;
        LogLine("party: the title took no input for %llu ms (step %d): that time doesn't count against the load",
            static_cast<unsigned long long>(gap), static_cast<int>(g_auto.step));
    }
    g_auto.lastRunAt = now;
    if (now - g_auto.startedAt > 60000 && g_auto.step != Step::kNgDialog) {  // the NEW GAME screens wait for the leader
        FailAuto(kResultFailed, "took too long", PartyFail::kTooLong);
        return;
    }
    if (now < g_auto.nextAt) return;
    const bool picked = Read<std::uint8_t>(kSavePicked) != 0;
    const bool newGame = g_ngMem.active;
    const bool ngScreens = OnTitle() && Read<std::int32_t>(kTitleMode) == 1;
    if (newGame && g_ngMem.cancel && g_auto.step != Step::kNgDialog && g_auto.step != Step::kNgOpen) {
        g_auto = Auto{};
        g_ngMem.active = false;
        LogLine("party: new game: the leader went back before we followed it");
        return;
    }
    // Before either way of loading (direct or the title walk): a busy host's late copy is given up, and its word is
    // waited for. True: not now.
    auto holdOurLoad = [&]() {
        const char* hostBusy = nullptr;
        const bool busy = g_rx.late && PartyHostBusyForJoiner(&hostBusy);
        // the host's word must be a second newer than our copy (on one PC the transfer outruns it: the host opened its
        // menu 1 s after the offer, while our load had already begun)
        const join::CopyStep step = join::OnCopyReady(g_rx.late, busy,
            g_joinStatus.at && g_joinStatus.at >= g_auto.stepAt + 1000, now - g_auto.stepAt);
        if (step == join::CopyStep::AskAgain) {
            LogLine("party: the leader is %s: our load waits (we ask for a fresh copy)", hostBusy);
            if (!g_declined) Notice(L"The host is busy right now. Your game loads when they are free.", 4000);
            AskForFreshCopy();
        }
        return step != join::CopyStep::Load;
    };
    switch (g_auto.step) {
        case Step::kWaitTitle: {
            int count = 0;
            if (NativeConfigTitleActive()) {  // the lobby is still open: it was asked to close
                NativeConfigTitleClose();
                if (now - g_auto.stepAt > 20000) FailAuto(kResultFailed, "the lobby did not close", PartyFail::kTitleStuck);
                break;
            }
            if (newGame && ngScreens) {
                SetStep(Step::kNgDialog, "the NEW GAME screens are open already");
                break;
            }
            if (!newGame && !picked && ListSelected(count) >= 0 && ListIsPartys()) {
                FadeToBlack("the save list is open already: our walk runs under it");
                SetStep(Step::kList, "the save list is open already");
                break;
            }
            if (picked) break;
            if (!OnTitle()) {
                if (now - g_auto.stepAt > 15000) FailAuto(kResultNotAtTitle, "not at the title screen", PartyFail::kNotAtTitle);
                break;
            }
            if (TitleReady() && newGame) {
                SetStep(Step::kNgRow, "the title menu is up");
            } else if (TitleReady()) {
                const char* blocked = DirectBlocked();
                if (!blocked) {
                    SetStep(Step::kDirect, "the title menu is up: loading the leader's save directly");
                } else {
                    LogLine("party: no direct load (%s): walking the title", blocked);
                    FadeToBlack("our title walk runs under it");
                    SetStep(Step::kRow, "the title menu is up");
                }
            }
            else if (now - g_auto.stepAt > 20000) FailAuto(kResultFailed, "the title menu did not come up", PartyFail::kTitleStuck);
            break;
        }
        case Step::kNgRow: {
            if (ngScreens) {
                SetStep(Step::kNgDialog, "the NEW GAME screens are up");
                break;
            }
            const std::int32_t row = Read<std::int32_t>(kCursor);
            if (row == 0) {
                SetStep(Step::kNgOpen, "cursor is on NEW GAME");
                g_auto.nextAt = now + 250;
                break;
            }
            if (now - g_auto.stepAt > 8000) {
                FailAuto(kResultFailed, "could not move the title cursor", PartyFail::kTitleStuck);
                break;
            }
            Press(kPadUp);
            break;
        }
        case Step::kNgOpen: {
            if (ngScreens) {
                SetStep(Step::kNgDialog, "the NEW GAME screens are up");
                break;
            }
            const bool due = g_auto.tries == 0 || now - g_auto.pressAt > 2500;  // counted from the last press, not the step start
            if (g_ngMem.cancel) {  // the leader went back
                if (g_auto.tries == 0) {  // we never pressed confirm: nothing can open
                    g_auto = Auto{};
                    g_ngMem.active = false;
                    LogLine("party: new game: the leader went back before our NEW GAME screens opened");
                } else if (due) {  // a press may still open them late: stay active so they are backed out of (NewGameEvent)
                    SetStep(Step::kNgDialog, "the leader went back after our confirm press: waiting for late screens");
                    g_auto.nextAt = now + 1500;
                }
                break;
            }
            if (Read<std::uint8_t>(kMenuBusy) != 0) {
                if (now - g_auto.stepAt > 20000) FailAuto(kResultFailed, "the title stayed busy", PartyFail::kTitleStuck);
                else if (g_auto.tries > 0) g_auto.pressAt = now;  // the retry clock restarts once the title is free
                break;
            }
            if (due) {
                if (Read<std::int32_t>(kCursor) != 0) {  // the cursor is off NEW GAME (the player nudged the pad): never confirm another row
                    SetStep(Step::kNgRow, "the cursor left NEW GAME");
                    break;
                }
                if (++g_auto.tries > 3) {
                    FailAuto(kResultFailed, "the NEW GAME screens did not open", PartyFail::kTitleStuck);
                    break;
                }
                Press(kPadConfirm, 300);
                LogLine("party: pressing confirm on NEW GAME (try %d)", g_auto.tries);
            }
            break;
        }
        case Step::kNgDialog:
            // The screens run inside the title's own loop (this menu input is not called meanwhile) and take their input
            // from PartyNewGameEvent; this step runs again only once they closed and the title menu is back.
            if (ngScreens && g_ngMem.cancel) g_auto.nextAt = now + 1500;  // backing out: the title must stay quiet for a moment
            if (!OnTitle() || ngScreens) break;
            if (g_ngMem.cancel || !g_ngMem.active) {
                g_auto = Auto{};
                g_ngMem.active = false;
                LogLine("party: new game: back at the title menu with the leader");
            } else {
                FailAuto(kResultFailed, "the NEW GAME screens closed", PartyFail::kNewGame);
            }
            break;
        case Step::kRow: {
            const std::int32_t row = Read<std::int32_t>(kCursor);
            if (row == kCoopRow) {
                SetStep(Step::kOpen, "cursor is on LOAD (CO-OP)");
                g_auto.nextAt = now + 250;
                break;
            }
            if (now - g_auto.stepAt > 8000) {
                FailAuto(kResultFailed, "could not move the title cursor", PartyFail::kTitleStuck);
                break;
            }
            Press(row < kCoopRow ? kPadDown : kPadUp);
            break;
        }
        case Step::kOpen: {
            int count = 0;
            if (ListSelected(count) >= 0 && ListIsPartys()) {
                SetStep(Step::kList, "the save list is open");
                break;
            }
            if (Read<std::uint8_t>(kMenuBusy) != 0) {  // the game is making the list ("Checking PC for save data"): wait
                if (now - g_auto.stepAt > 45000) FailAuto(kResultFailed, "the save list took too long to open", PartyFail::kTitleStuck);
                else if (g_auto.tries > 0) g_auto.pressAt = now;  // the retry clock restarts once the game is free
                break;
            }
            if (ListSelected(count) >= 0 && !ListIsPartys()) break;  // the player's own list is open: never confirm in it
            if (g_auto.tries == 0 || now - g_auto.pressAt > 3000) {  // counted from the last press, not the step start
                // No list widget at all (a list that is still filling has one) and the cursor is off LOAD (CO-OP): the player moved it.
                if (Read<std::uintptr_t>(kSaveList) == 0 && Read<std::int32_t>(kCursor) != kCoopRow) {
                    SetStep(Step::kRow, "the cursor left LOAD (CO-OP)");
                    break;
                }
                if (++g_auto.tries > 3) {
                    FailAuto(kResultFailed, "the save list did not open", PartyFail::kTitleStuck);
                    break;
                }
                Press(kPadConfirm, 300);
                LogLine("party: pressing confirm on LOAD (CO-OP) (try %d)", g_auto.tries);
            }
            break;
        }
        case Step::kList: {
            int count = 0;
            const int selected = ListSelected(count);
            if (selected < 0) {
                if (now - g_auto.stepAt > 6000) FailAuto(kResultFailed, "the save list closed", PartyFail::kTitleStuck);
                break;
            }
            static int lastLogged = -2;
            if (selected != lastLogged) {
                lastLogged = selected;
                LogLine("party: save list: selected %d of %d", selected, count);
            }
            if (selected == 0) {
                if (++g_auto.stable >= 14) SetStep(Step::kConfirm, "the cursor is on the leader's save");
                break;
            }
            g_auto.stable = 0;
            if (now - g_auto.stepAt > 14000) {
                FailAuto(kResultFailed, "could not reach the leader's save in the list", PartyFail::kTitleStuck);
                break;
            }
            const int down = count > 0 ? count - selected : 100;
            Press(selected <= down ? kPadUp : kPadDown, 150);
            break;
        }
        case Step::kConfirm: {
            if (holdOurLoad()) break;
            int count = 0;
            if (ListSelected(count) != 0) {  // the player moved or closed the list while we waited
                SetStep(Step::kList, "the cursor left the leader's save");
                break;
            }
            ReadyPacket p{};
            FillHeader(p.h, kTypeReady, g_rx.session);
            p.stage = 1;
            for (int i = 0; i < 3; ++i) SendToLeader(&p, sizeof(p));
            Press(kPadConfirm, 400);
            SetStep(Step::kWaitPicked, "told the leader we are ready, confirm pressed");
            break;
        }
        case Step::kWaitPicked:
            if (picked) break;  // handled by the frame (the load has started)
            if (now - g_auto.stepAt > 3500) {
                if (++g_auto.tries > 2) {
                    FailAuto(kResultFailed, "the save did not load", PartyFail::kNoLoad);
                    break;
                }
                Press(kPadConfirm, 300);
                g_auto.stepAt = now;
                LogLine("party: confirm again (try %d)", g_auto.tries);
            }
            break;
        case Step::kDirect: {
            if (holdOurLoad()) break;
            if (!TitleReady() || DirectBlocked()) {  // the title changed while we waited
                SetStep(Step::kWaitTitle, "the title is not on its menu any more");
                break;
            }
            ReadyPacket p{};
            FillHeader(p.h, kTypeReady, g_rx.session);
            p.stage = 1;
            for (int i = 0; i < 3; ++i) SendToLeader(&p, sizeof(p));
            if (!TitleMenuMarkCoopLoad()) {
                FailAuto(kResultNoRoom, "the co-op save file can't be used", PartyFail::kNoLoad);
                break;
            }
            if (!CopyLeadersSave(g_rx.data.data())) {
                FailAuto(kResultFailed, "the game's load faulted", PartyFail::kNoLoad);
                break;
            }
            LogLine("party: member: direct load (no title walk): the leader's save is in the game; fading out");
            g_tellArrival = true;  // the room the load puts us in, once it is up (join where I am)
            FadeToBlack("the leader's save loads");
            SetStep(Step::kDirectFade, "the save is copied in, the screen fades out");
            break;
        }
        case Step::kDirectFade: {
            const bool black = FadeState() == 4;
            if (!black && now - g_auto.stepAt < 3000) break;
            if (!black) LogLine("party: the fade did not finish in 3 s: loading anyway");
            // The title menu takes the pick itself, later in this same call (title_menu.cpp OnTitleMenuInput), so the
            // frame's NotePicked never sees it: its part runs here.
            *reinterpret_cast<volatile std::uint8_t*>(GameBase() + kSavePicked) = 1;
            g_auto.step = Step::kWaitPicked;
            NotePicked();
            if (g_debugLosePick) {  // debug: as if the title never took the pick
                *reinterpret_cast<volatile std::uint8_t*>(GameBase() + kSavePicked) = 0;
                LogLine("party: debug: the pick is taken back (PARTY_DEBUG_LOSE_PICK=1): the load won't start");
            }
            break;
        }
        default:
            break;
    }
}

// ---- NEW GAME for the party ----
void SendNewGame(unsigned id, NgStage stage) {
    NewGamePacket p{};
    FillHeader(p.h, kTypeNewGame, g_ngLead.session);
    p.stage = stage;
    p.difficulty = g_ngLead.difficulty;
    p.pad[0] = g_ngLead.skip ? 1 : 0;  // the leader's Skip the Prologue (prologue_skip.cpp), as chosen at the start
    p.playthrough = OwnCharacterHostPlaythrough();
    p.load = LoadNo();
    NetLinkSendRawTo(id, &p, sizeof(p));
}

void SendNewGameAll(NgStage stage) {
    for (unsigned id = 1; id < Players(); ++id)
        if (g_ngLead.members >> id & 1) SendNewGame(id, stage);
}

// Every member that follows is on its start page (or could not follow, or went away).
bool NewGameMembersReady() {
    for (unsigned id = 1; id < Players(); ++id)
        if ((g_ngLead.members >> id & 1) && !((g_ngLead.ready | g_ngLead.failed) >> id & 1) && Fresh(id)) return false;
    return true;
}

// The leader confirmed NEW GAME: every member at its title follows. From the title row only with somebody to take
// along (else it is the normal game, as before); from the lobby always (friends join after the first save).
bool LeaderBeginNewGame(bool fromLobby) {
    unsigned members = 0;
    for (unsigned id = 1; id < Players(); ++id)
        if (MemberReadyToLoad(id)) members |= 1u << id;
    if (!reach::BeginPartyNewGame(members, fromLobby)) return false;
    g_ngLead = LeaderNg{};
    g_ngLead.active = true;
    g_ngLead.session = ++g_session;
    g_ngLead.members = members;
    g_ngLead.skip = PrologueSkipArmed();  // the NEW GAME dialog armed it just before (title_menu.cpp)
    OwnCharacterHostNewGame();            // own_character.cpp: a new playthrough
    NoteHostLoad(0);
    g_ngLead.at = g_ngLead.lastBegin = GetTickCount64();
    g_ngCancelUntil = 0;
    for (int i = 0; i < 3; ++i) SendNewGameAll(kNgBegin);
    int count = 0;
    for (unsigned id = 1; id < Players(); ++id) count += (members >> id & 1) ? 1 : 0;
    LogLine("party: new game for the party (session %u): %d member%s follow%s%s", g_ngLead.session, count, count == 1 ? "" : "s",
        count == 1 ? "s" : "", fromLobby ? " (the lobby's New game for the party)" : " (NEW GAME on the title)");
    Notice(count ? L"The party follows you into the new game." : L"A new game for the party. Others can join while you play.",
           5000);
    return true;
}

// The leader left without starting: the members go back. The cancel repeats for ~2 s from the frame (NewGameFrame).
void LeaderCancelNewGame() {
    const ULONGLONG now = GetTickCount64();
    SendNewGameAll(kNgCancel);
    g_ngCancelLast = now;
    g_ngCancelUntil = now + 2000;
    g_ngLead.active = false;
}

void OnNewGame(const NewGamePacket& p) {
    if (g_leader) return;
    const ULONGLONG now = GetTickCount64();
    if (p.stage == kNgBegin) {
        if (p.h.session == g_ngMem.session) {  // a repeat (also after we started or gave up); it still proves the leader is there
            if (g_ngMem.active) g_ngMem.lastSeen = now;
            return;
        }
        if (!OnTitle() || OurState() == kInGame || OurState() == kLoading) {
            static std::uint32_t told = 0;
            if (told != p.h.session) {
                told = p.h.session;
                LogLine("party: the leader started a NEW GAME while we are not at the title: ignored");
                Notice(L"The host started a new game. Return to the title to join later.", 7000);
            }
            return;
        }
        if ((g_rx.active && !g_rx.applied) || (g_auto.step != Step::kNone && g_auto.step != Step::kFailed)) {
            LogLine("party: the leader started a NEW GAME while we load its save: ignored");
            return;
        }
        g_ngMem = MemberNg{};
        g_ngMem.active = true;
        g_ngMem.session = p.h.session;
        g_ngMem.at = g_ngMem.lastSeen = now;
        g_saveUsable = false;  // a save that was offered before is not what we start now
        g_wantJoinUntil = 0;
        g_lateFails = 0;
        CoopFilePartySetMode(true);
        g_auto = Auto{};
        g_auto.step = Step::kWaitTitle;
        g_auto.startedAt = g_auto.stepAt = now;
        g_auto.lastRunAt = 0;
        NativeConfigTitleClose();  // the lobby dialog (if it is open) gives the title back
        LogLine("party: the leader started a NEW GAME (session %u): following it by driving the title screen", p.h.session);
        Notice(L"The host started a new game. Following them...", 5000);
        return;
    }
    if (!g_ngMem.active || p.h.session != g_ngMem.session) return;
    g_ngMem.lastSeen = now;
    if (p.stage == kNgGo && !g_ngMem.go) {
        // The difficulty is written into the NEW GAME screen's state at the start (below): only one of its four rows.
        // An out-of-range value starts on Standard (a member that ignored the go would hang at the NEW GAME screen).
        if (!packet_checks::DifficultyOk(p.difficulty))
            LogLine("party: new game: the leader's go has difficulty %u: not one of the four, Standard is used", p.difficulty);
        g_ngMem.go = true;
        g_ngMem.difficulty = packet_checks::DifficultyToSend(p.difficulty);
        LogLine("party: new game: the leader starts (difficulty %u%s)", p.difficulty, p.pad[0] ? ", the prologue skipped" : "");
        PrologueSkipArm(p.pad[0] != 0, false);  // our flags too; the leader's room change takes us to the Dive
        g_ngMem.playthrough = p.playthrough;
        g_ngMem.load = p.load;
    } else if (p.stage == kNgCancel && !g_ngMem.cancel) {
        g_ngMem.cancel = true;
        LogLine("party: new game: the leader left the NEW GAME screens: going back too");
    }
}

// The NEW GAME screens' state (it is freed with the screens, so only read while they are open).
bool NewGameScreen(int& page, int& sub) {
    __try {
        const auto state = Read<const volatile std::int32_t*>(kNgState);
        if (!state) return false;
        page = state[0];
        sub = state[1];
        return page >= 0 && page <= 2;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int NewGameEvent(std::uintptr_t menu, int event) {
    if (!g_enabled || !(g_leader ? g_ngLead.active && !g_ngLead.started : g_ngMem.active)) return event;
    if (!OnTitle() || Read<std::int32_t>(kTitleMode) != 1 || !menu ||
        (menu != Read<std::uintptr_t>(kNgList) && menu != Read<std::uintptr_t>(kNgStartList)))
        return event;
    int page = -1, sub = -1;
    if (!NewGameScreen(page, sub)) return event;
    if ((page == 2) != (menu == Read<std::uintptr_t>(kNgStartList))) return event;  // not the list of this page
    const ULONGLONG now = GetTickCount64();
    if (!g_leader) {
        if (g_auto.step == Step::kNgOpen || g_auto.step == Step::kWaitTitle || g_auto.step == Step::kNgRow)
            SetStep(Step::kNgDialog, "the NEW GAME screens are up");
        if (g_ngMem.cancel) {  // back out page by page with the leader
            if (sub != 1) return -1;
            return page == 2 ? 0 : -2;  // the start page's known back event is 0 (to page 0); -2 only on the first two pages
        }
        if (now - g_ngMem.at > 15 * 60 * 1000) {        // the leader never started: give the screens back to this player
            FailAuto(kResultFailed, "the leader did not start within 15 minutes", PartyFail::kTooLong);
            return event;
        }
        if (sub != 1) return -1;   // our own presses do nothing on these screens
        if (page == 0) return 0;   // difficulty: the first row (the leader's difficulty is written at the start)
        if (page == 1) {           // vibration: the member's own row under the cursor
            const int row = reinterpret_cast<int(__fastcall*)(std::uintptr_t)>(GameBase() + 0x2F7FB0)(menu);
            return row >= 0 ? row : 0;
        }
        if (!g_ngMem.pageTwoAt) g_ngMem.pageTwoAt = now;
        if (!g_ngMem.go && now - g_ngMem.pageTwoAt > 20000 && now - g_ngMem.lastSeen > 4000) {
            // On the start page for 20 s, no go, and the leader's packets stopped: go back instead of waiting for 15 minutes.
            g_ngMem.cancel = true;
            LogLine("party: new game: no go from the leader on the start page for %llu ms: going back",
                static_cast<unsigned long long>(now - g_ngMem.pageTwoAt));
            Notice(L"The host did not start the new game. Going back.", 5000);
            return 0;
        }
        if (!g_ngMem.go) {
            if (now - g_ngMem.lastReady >= 300) {
                ReadyPacket r{};
                FillHeader(r.h, kTypeReady, g_ngMem.session);
                r.stage = 2;
                SendToLeader(&r, sizeof(r));
                g_ngMem.lastReady = now;
            }
            return -1;
        }
        *reinterpret_cast<volatile std::uint32_t*>(GameBase() + kNgDifficulty) = g_ngMem.difficulty;
        LogLine("party: new game: starting with the leader (difficulty %u, %llu ms after it began)", g_ngMem.difficulty,
            static_cast<unsigned long long>(now - g_ngMem.at));
        SendResult(g_ngMem.session, kResultStarted);
        // Told only now: a go we give up on must not make a later load of our own save count as the host's.
        OwnCharacterSetHostPlaythrough(g_ngMem.playthrough, true);  // own_character.cpp: our character starts with it
        OwnGearHostSaveLoading(0, g_ngMem.load);
        AskCoop(true, "a party NEW GAME: the leader started it");
        g_pickedAt = now;  // "loading" until the field (NotePicked)
        g_loadingUntil = now + 90000;
        g_auto = Auto{};
        g_ngMem.active = false;
        return 1;  // the start page's start row
    }
    g_ngLead.dialogSeen = true;
    if (page != 2 || sub != 1) {
        g_ngLead.pending = false;
        return event;
    }
    if (g_ngLead.pending) {  // the leader chose to start: held back until the members are on their start page
        if (event == -2 || event == 0) {
            g_ngLead.pending = false;
            LogLine("party: new game: the leader went back while waiting for the members");
            return event;
        }
        if (!NewGameMembersReady() && now < g_ngLead.pendingUntil) {
            if (now - g_ngLead.lastNotice > 2500) {
                g_ngLead.lastNotice = now;
                Notice(L"Starting the other players' games...", 3000);
            }
            return -1;
        }
        event = g_ngLead.pendingEvent;
    } else if (event > 0 && !NewGameMembersReady()) {
        g_ngLead.pending = true;
        g_ngLead.pendingEvent = event;
        g_ngLead.pendingUntil = now + g_waitMs;
        g_ngLead.lastNotice = now;
        Notice(L"Starting the other players' games...", 3000);
        LogLine("party: new game: the leader starts once the members are ready (up to %llu ms)", static_cast<unsigned long long>(g_waitMs));
        return -1;
    } else if (event <= 0) {
        return event;
    }
    g_ngLead.pending = false;
    g_ngLead.started = true;
    const std::uint32_t gameDifficulty = Read<std::uint32_t>(kNgDifficulty);
    if (!packet_checks::DifficultyOk(gameDifficulty))
        LogLine("party: new game: our game holds difficulty %u (not one of the four): the members get Standard", gameDifficulty);
    g_ngLead.difficulty = packet_checks::DifficultyToSend(gameDifficulty);
    g_ngLead.goAt = g_ngLead.lastGo = now;
    for (int i = 0; i < 3; ++i) SendNewGameAll(kNgGo);
    for (unsigned id = 1; id < Players(); ++id) {
        if (!(g_ngLead.members >> id & 1)) continue;
        LogLine("party: new game: %s %s", LogNameOf(id), (g_ngLead.ready >> id & 1) ? "is ready: starting together"
                                                  : (g_ngLead.failed >> id & 1) ? "could not follow: starting without it"
                                                                                : "is not ready yet: starting; it gets go if it is ready within a minute");
    }
    LogLine("party: new game: the leader starts (difficulty %u, %llu ms after NEW GAME)", g_ngLead.difficulty,
        static_cast<unsigned long long>(now - g_ngLead.at));
    AskCoop(true, "a party NEW GAME: the leader started it");
    g_pickedAt = now;
    g_loadingUntil = now + 90000;
    return event;
}

// Once a frame: the leader keeps the members informed (begin while its screens are open, go for a while after the start,
// cancel when it left the screens without starting).
void NewGameFrame(ULONGLONG now) {
    if (g_leader && g_ngCancelUntil) {  // the cancel repeats for a while
        if (now >= g_ngCancelUntil) g_ngCancelUntil = 0;
        else if (now - g_ngCancelLast >= 250) {
            SendNewGameAll(kNgCancel);
            g_ngCancelLast = now;
        }
    }
    if (!g_leader || !g_ngLead.active) return;
    if (g_ngLead.started) {
        if (now - g_ngLead.goAt > 5000) g_ngLead.active = false;
        else if (now - g_ngLead.lastGo >= 250) {
            SendNewGameAll(kNgGo);
            g_ngLead.lastGo = now;
        }
        return;
    }
    const bool screens = OnTitle() && Read<std::int32_t>(kTitleMode) == 1;
    if (screens) g_ngLead.dialogSeen = true;
    if ((g_ngLead.dialogSeen && !screens) || (!g_ngLead.dialogSeen && now - g_ngLead.at > 15000) || !OnTitle()) {
        LeaderCancelNewGame();
        LogLine("party: new game: the leader left the NEW GAME screens without starting: the members go back");
        return;
    }
    if (now - g_ngLead.lastBegin >= 500) {
        SendNewGameAll(kNgBegin);
        g_ngLead.lastBegin = now;
    }
}

// ---- Frame ----
void NotePicked() {
    const bool picked = Read<std::uint8_t>(kSavePicked) != 0 && OnTitle();
    static bool listWasPartys = false;  // the open list was the party's (the container may switch as the list closes)
    if (!picked) listWasPartys = ListIsPartys();
    if (picked && !g_prevPicked) {
        const bool partys = listWasPartys || ListIsPartys();
        g_pickedAt = GetTickCount64();
        g_loadingUntil = g_pickedAt + 90000;
        if (!g_leader && (g_auto.step == Step::kWaitPicked || (g_saveUsable && partys))) {
            LogLine("party: loading the leader's save");
            // The game's own load has the screen now; our fade stays marked until the field is up, so a load that never starts (the
            // check below, 8 s on) still brings the screen back.
            OwnCharacterHostSaveLoading(true);  // own_character.cpp: our own character goes back on this one
            OwnGearHostSaveLoading(g_rx.gearSave, g_rx.load);
            g_latePicked = g_rx.late;
            g_saveUsable = false;
            g_auto = Auto{};
            SendResult(g_rx.session, kResultStarted);
        } else if (!g_leader && g_saveUsable) {
            LogLine("party: picked your own save: the leader's save stays filed");
        }
        SendState();
    }
    g_prevPicked = picked;
    if (Read<std::uint32_t>(kScene) == 1 && Read<std::uint8_t>(kNow) != 0xFF) {
        g_loadingUntil = 0;
        g_fadedByUs = false;  // the field is up: the game's load brought the screen back itself
        g_wantJoinUntil = 0;  // we are in a game: nothing to ask for
        if (!g_leader) g_beenInField = true;
        g_lobbyReturn.Clear();
        g_lateFails = 0;
        g_latePicked = false;
        if (g_tellArrival) {
            g_tellArrival = false;
            LogLine("party: direct load put us in %02X/%02X door %02X", Read<std::uint8_t>(kNow), Read<std::uint8_t>(kNow + 1),
                Read<std::uint8_t>(kNow + 2));
        }
    }
    // The title menu is usable again well after the pick: the load did not start (a cancelled or failed load).
    if (g_loadingUntil && OnTitle() && TitleReady() && GetTickCount64() - g_pickedAt > 8000) {
        g_loadingUntil = 0;
        FadeBack("the save did not load");
        OwnCharacterHostSaveLoading(false);  // a later load of our own save is not the host's
        OwnGearHostSaveLoading(0, 0);
        LogLine("party: the save we picked did not load: the title menu is usable again");
        if (g_latePicked) {
            g_latePicked = false;
            if (!LateCopyFailed(kResultFailed, "the picked save did not load"))
                Notice(L"Could not load by itself. Press ONLINE and choose Join the Host.", 6000);
        }
    }
}

// The role is known or changed: everything that belongs to one party starts again (the title screen only, co-op is off).
void SetRole(bool host) {
    if (!g_armed) return;
    // A walk or a direct load under our black screen is dropped below: at the title the screen comes back; once the game is
    // loading, its load has the screen.
    if (OnTitle()) {
        FadeBack("the party changed");
        OwnCharacterHostSaveLoading(false);  // a pick that never loaded: a later load of our own save is not the host's
        OwnGearHostSaveLoading(0, 0);
    } else {
        g_fadedByUs = false;
    }
    g_leader = host;
    g_session = static_cast<std::uint32_t>(GetTickCount());
    std::snprintf(g_ourName, sizeof(g_ourName), "%s", g_leader ? "Host" : "Friend");
    g_steamNamed = false;
    g_frameNo = 0;  // PartySaveFrame reads the Steam name again on its next frame
    g_inviteName[0] = 0;
    g_inviteAt = 0;
    g_auto = Auto{};
    g_ngLead = LeaderNg{};
    g_ngMem = MemberNg{};
    g_ngCancelUntil = g_ngCancelLast = 0;
    g_newGameReq.Clear();
    g_listReq.Clear();
    g_rx = Rx{};
    g_cap = Capture{};
    g_savedUntil = 0;  // the loaded save and its load number stay: the party may be opened after the load
    for (auto& t : g_tx) t = Tx{};
    for (auto& p : g_peers) p = PeerInfo{};
    for (auto& at : g_lastLate) at = 0;
    g_lateFails = 0;
    g_lobbyOpened = g_declined = g_beenInField = g_gaveUp = false;
    g_lobbyReturn.Clear();
    g_latePicked = false;
    for (auto& n : g_left) n = LeftNotice{};
    g_presentMask = 0;
    g_friendHeardAt = 0;
    g_noticeShownAt = 0;
    for (auto& w : g_liveWait) w = LiveWait{};  // join where I am: no wait, status or notice outlives the role
    g_liveCap = Capture{};
    g_joinStatus = JoinStatusSeen{};
    g_lateOfferAt = 0;
    g_pickedAt = g_loadingUntil = g_lastState = g_wantJoinUntil = g_lastOverlay = 0;
    g_joinOnTitleAt = 0;
    g_rejoinedLoad = 0;
    g_lastFrameAt = 0;
    g_saveUsable = false;
    PadBlock(PadOwner::PartyList, 0);
    // The last party's save routing goes too: member mode off and our own save store back (a friend who left and
    // hosted saw the old leader's save as 'corrupt' in LOAD (CO-OP)). SetRole runs at the title only.
    CoopFilePartyEnd("the party changed");
    g_prevPicked = g_overlayOn = g_waitingForReady = false;
    g_enabled = true;
    LogLine("party: on as %s (the leader's save is everybody's save; only the leader keeps a save)%s", g_leader ? "LEADER" : "MEMBER",
        NetLinkPartyOnline() ? "; the online party" : "");
}

void Init() {
    g_inited = true;
    g_enabled = false;
    g_armed = false;
    if (SettingInt("KH2COOP_PARTY", 1) != 1) {
        LogLine("party: off (PARTY=0)");
        return;
    }
    if (!TitleRowsOn()) {
        LogLine("party: off (the title hooks failed: nothing here could open the co-op save file)");
        return;
    }
    g_directLoad = SettingInt("KH2COOP_PARTY_DIRECT_LOAD", 1) == 1;
    g_debugLosePick = SettingInt("KH2COOP_PARTY_DEBUG_LOSE_PICK", 0) == 1;
    g_lateLive = SettingInt("KH2COOP_PARTY_LATE_LIVE", 1) == 1;
    const int wait = SettingInt("KH2COOP_PARTY_WAIT_MS", 12000);
    g_waitMs = static_cast<ULONGLONG>(wait < 1000 ? 1000 : wait > 60000 ? 60000 : wait);
    // Both hook sets go in for either role: the container hooks pass straight through unless we are the leader, and
    // input injection is what a member needs to load by itself.
    g_hooksOn = InstallHookAlways(kContainerRead, kContainerReadBytes, sizeof(kContainerReadBytes),
                                   reinterpret_cast<void*>(HookContainerRead), reinterpret_cast<void**>(&g_realRead),
                                   "party: save container read") &&
                InstallHookAlways(kContainerWrite, kContainerWriteBytes, sizeof(kContainerWriteBytes),
                                   reinterpret_cast<void*>(HookContainerWrite), reinterpret_cast<void**>(&g_realWrite),
                                   "party: save container write");
    if (!g_hooksOn) {
        LogLine("party: off (the save container hooks failed)");
        return;
    }
    if (!PadInjectEnable()) {
        LogLine("party: off (no input injection: a member could not load by itself)");
        return;
    }
    g_armed = true;
    // Started with a role (the launchers): on at once. Without one it waits for PartySaveSetRole.
    if (NetLinkLobbyUp()) SetRole(NetLinkIsHost());
}

}  // namespace

void PartySaveInit() { Init(); }
bool PartySaveWriteGuardOn() { return g_hooksOn; }
std::uint32_t PartySaveSlotTag(std::uintptr_t container, const char* name) {
    if (!name) return 0;
    const std::uint8_t kind = container && container == reinterpret_cast<std::uintptr_t>(CoopFileCoopContainer()) ? 1 : 2;
    std::uint32_t tag = Crc32(reinterpret_cast<const std::uint8_t*>(name), std::strlen(name)) ^ (kind * 0x9E3779B1u);
    return tag ? tag : 1;
}
void PartySaveSetRole(bool host) { SetRole(host); }
void PartySaveLeave() {
    if (!g_armed) return;
    SetRole(true);      // the lobby and handshake state start over
    g_enabled = false;  // and the lobby is off until the next role
}

void PartySaveOnPeerRestart(unsigned id) {
    if (!g_leader || id == kLeaderId || id >= kPartyPlayerCount) return;
    g_tx[id] = Tx{};
    g_lastLate[id] = 0;
    g_liveWait[id] = LiveWait{};
    char name[sizeof(PeerInfo::name)];  // kept: "NAME left" may still be waiting for its window
    std::memcpy(name, g_peers[id].name, sizeof(name));
    g_peers[id] = PeerInfo{};
    std::memcpy(g_peers[id].name, name, sizeof(name));
}
bool PartyLobbyWanted() { return g_enabled; }
void PartyNoteTitleRow(bool ownRow) { g_ownRow = ownRow; }
bool PartyHostPlaysAlone() { return g_enabled && !g_leader && g_peers[kLeaderId].seen && g_peers[kLeaderId].state == kAlone; }
bool PartySaveHostAlone() { return g_enabled && g_leader && join::HostPlaysAlone(g_ownRow, OnTitle()); }
bool PartySaveArmed() { return g_armed; }
bool PartyLooksLikeState(const char* buf, int n) {
    if (n != static_cast<int>(sizeof(StatePacket))) return false;
    StatePacket p;
    std::memcpy(&p, buf, sizeof(p));
    return p.h.magic == kMagic && p.h.type == kTypeState && p.h.version == kVersion;
}
bool PartyLoadingByItself() { return g_enabled && !g_leader && g_auto.step != Step::kNone && g_auto.step != Step::kFailed; }
void PartyNoteMemberSave() { Notice(L"Only the host can save. Your own level and gear are always kept.", 6000); }

namespace {
// A member asked to join while the leader is not in a game: say what is really going on (the lobby's status row says the same).
void NoteWaitForLeader() {
    if ((g_rx.active && !g_rx.applied) || (g_auto.step != Step::kNone && g_auto.step != Step::kFailed) || g_loadingUntil > GetTickCount64())
        Notice(L"The host's save is already on its way.", 5000);
    else if (g_peers[kLeaderId].state == kLoading)
        Notice(L"The host is loading. You join when they are in.", 5000);
    else if (g_peers[kLeaderId].state == kAlone)
        Notice(L"The host now plays alone.", 5000);
    else
        Notice(L"Wait for the host to pick a save. You do not need one.", 5000);
}
}  // namespace

// The leader told us its state within the last kLeaderHeardMs. Looser than PeerIsLeader's 3 s on purpose: a leader in a
// game sends its state every 2 s, so one lost datagram makes it stale for a moment, and its Game Over pick (which brings
// us here) proves it was there just now.
constexpr ULONGLONG kLeaderHeardMs = 10000;
bool LeaderHeardLately() {
    const PeerInfo& p = g_peers[kLeaderId];
    return p.seen && p.leader && !p.buildMismatch && GetTickCount64() - p.at < kLeaderHeardMs;
}

namespace {
// In a game of its own that we can join: not alone, not at its title.
bool LeaderPlaying() {
    const std::uint8_t s = g_peers[kLeaderId].state;
    return s != kAlone && s != kTitleReady && s != kBusy;
}

// A press that asks the leader to let us in (Join the Leader, LOAD (CO-OP), NEW GAME).
void AskToJoin() {
    g_lateFails = 0;
    g_gaveUp = g_declined = false;
    const PeerInfo& host = g_peers[kLeaderId];
    if (!join::KeepAsk(LeaderHeardLately(), host.state == kAlone, host.state == kTitleReady || host.state == kBusy)) {
        NoteWaitForLeader();
        return;
    }
    if (g_auto.step == Step::kFailed) g_auto = Auto{};  // the lobby stops showing the load that failed
    g_wantJoinUntil = kAskUntilAnswered;  // the leader sends its game when it can (join where I am: it may wait)
    g_joinStatus = JoinStatusSeen{};
    LogLine("party: asking the leader to let us join (its state %d)", host.state);
    if (host.state == kLoading) NoteWaitForLeader();
    else Notice(L"Asking the host to let you join...", 5000);
}
}  // namespace

bool PartyCanJoinFromTitle() {
    return g_enabled && !g_leader && LeaderHeardLately() && g_peers[kLeaderId].state != kAlone;
}

void PartyJoinOnTitle() {
    if (!PartyCanJoinFromTitle()) return;
    g_joinOnTitleAt = GetTickCount64();
}

void PartyStayAtTitle() {
    if (g_leader) return;
    g_joinOnTitleAt = 0;
    g_declined = true;  // the second game on this PC too, which else always asks
}

bool PartyMemberBlocksLoad() {
    if (!g_enabled || g_leader || !PeerIsLeader()) return false;
    if (g_saveUsable) return false;  // the leader's save is here: the list shows it
    AskToJoin();
    return true;
}

void PartyTitleStep() {
    if (!g_enabled) return;
    if (!g_leader) MemberStep();
}

void PartySaveOnPacket(const char* buf, int n) {
    if (!g_enabled || n < static_cast<int>(sizeof(Header))) return;
    Header h;
    std::memcpy(&h, buf, sizeof(h));
    if (h.magic != kMagic) return;
    const ULONGLONG now = GetTickCount64();
    const unsigned sender = NetLinkReceivePlayerId();
    if (sender >= kPartyPlayerCount || sender == NetLinkPlayerId()) return;
    if (h.type == kTypeState) {
        if (n < static_cast<int>(sizeof(StatePacket))) return;
        StatePacket p;
        std::memcpy(&p, buf, sizeof(p));
        PeerInfo& peer = g_peers[sender];
        const bool first = !peer.seen;
        if (g_leader && sender != kLeaderId &&
            join::ReturnedAfterSilence(peer.seen, now - peer.at, p.state == kInGame || p.state == kLoading)) {
            LogLine("party: %s is back after %llu ms of silence: its old transfer and wait are dropped", LogNameOf(sender),
                static_cast<unsigned long long>(now - peer.at));
            g_tx[sender] = Tx{};
            g_lastLate[sender] = 0;
            g_liveWait[sender] = LiveWait{};
        }
        peer.seen = true;
        peer.at = now;
        if (g_leader && sender == 1) g_friendHeardAt = now;
        peer.leader = p.leader != 0;
        if (!g_leader && sender == kLeaderId && p.state == kAlone && peer.state != kAlone) {
            LogLine("party: the leader plays without the party now: its packets no longer keep the link");
            Notice(L"The host now plays alone.", 6000);
        }
        peer.state = p.state;
        if (const auto look = static_cast<std::uint8_t>(h.look); first || look != peer.lookSent) {
            peer.lookSent = look;
            peer.look = static_cast<std::uint8_t>(CharacterSkinShownLook(look));
        }
        peer.load = h.session;
        peer.hasSave = p.hasSave != 0;
        peer.wantJoin = p.wantJoin != 0;
        peer.buildMismatch = h.build != NetLinkBuild();
        std::memcpy(peer.name, p.name, sizeof(p.name));
        peer.name[sizeof(p.name)] = 0;
        RememberName(static_cast<int>(sender), peer.name);
        if (first) {
            if (!g_leader && sender == kLeaderId && peer.leader) NetLinkRememberParty();
            LogLine("party: %s is here (%s%s)", LogNameOf(sender), peer.leader ? "leader" : "member",
                peer.buildMismatch ? ", DIFFERENT MOD BUILD" : "");
            if (OnTitle() && NativeTitleDialogsReady() && (g_leader || sender == kLeaderId)) {
                wchar_t who[40], text[96];  // the panel shows 95 letters: a long name is cut, not the advice
                WideName(who, 40, NameOf(sender));
                if (peer.buildMismatch) std::swprintf(text, 96, L"%.10ls has another version. %hs", who, SameVersionAdvice());
                else std::swprintf(text, 96, NativeConfigTitleActive() ? L"%ls is here." : L"%ls is here. Press ONLINE to see your party.", who);
                if (peer.buildMismatch || !LobbyPageInFront()) Notice(text, 6000);  // the page shows who comes
            }
        }
        return;
    }
    if (h.build != NetLinkBuild()) return;
    if ((h.type == kTypeOffer || h.type == kTypeSaved || h.type == kTypeChunk || h.type == kTypeNewGame ||
         h.type == kTypeJoinStatus) &&
        sender != kLeaderId)
        return;  // the save and the new game come from the leader only
    switch (h.type) {
        case kTypeJoinStatus:
            if (!g_leader && sender == kLeaderId && n >= static_cast<int>(sizeof(JoinStatusPacket)) &&
                (g_wantJoinUntil || (g_lateOfferAt && GetTickCount64() - g_lateOfferAt < 180000))) {
                JoinStatusPacket p;
                std::memcpy(&p, buf, sizeof(p));
                if (p.reason != g_joinStatus.reason && p.reason < sizeof(kJoinReasons) / sizeof(kJoinReasons[0])) {
                    if (p.reason >= 1 && p.reason <= 9)
                        LogLine("lobby: the leader is %s: you'll join when it's over", kJoinReasons[p.reason]);
                    else if (p.reason == kJoinSending) LogLine("lobby: the leader's game is on its way");
                    else if (p.reason == kJoinFailed) LogLine("lobby: the leader's game could not be sent");
                }
                g_joinStatus.reason = p.reason;
                g_joinStatus.minutes = p.waitedMinutes;
                g_joinStatus.at = GetTickCount64();
            }
            break;
        case kTypeNewGame:
            if (n >= static_cast<int>(sizeof(NewGamePacket))) {
                NewGamePacket p;
                std::memcpy(&p, buf, sizeof(p));
                OnNewGame(p);
            }
            break;
        case kTypeSaved:
            if (n >= static_cast<int>(sizeof(SavedPacket))) {
                SavedPacket p;
                std::memcpy(&p, buf, sizeof(p));
                static std::uint32_t last = 0;  // the repeats of one save are one save
                if (p.save != last) OwnGearHostSaved(p.save, p.playthrough, p.load);
                last = p.save;
            }
            break;
        case kTypeOffer:
            if (n >= static_cast<int>(sizeof(OfferPacket))) {
                OfferPacket p;
                std::memcpy(&p, buf, sizeof(p));
                OnOffer(p);
            }
            break;
        case kTypeChunk:
            if (n >= static_cast<int>(offsetof(ChunkPacket, data))) {
                ChunkPacket p{};
                std::memcpy(&p, buf, static_cast<std::size_t>(n) < sizeof(p) ? static_cast<std::size_t>(n) : sizeof(p));
                OnChunk(p, n);
            }
            break;
        case kTypeAck:
            if (n >= static_cast<int>(sizeof(AckPacket))) {
                AckPacket p;
                std::memcpy(&p, buf, sizeof(p));
                OnAck(p);
            }
            break;
        case kTypeReady:
            if (n >= static_cast<int>(sizeof(ReadyPacket))) {
                ReadyPacket p;
                std::memcpy(&p, buf, sizeof(p));
                OnReady(p);
            }
            break;
        case kTypeResult:
            if (n >= static_cast<int>(sizeof(ResultPacket))) {
                ResultPacket p;
                std::memcpy(&p, buf, sizeof(p));
                OnResult(p);
            }
            break;
        default:
            break;
    }
}

void PartySaveFrame() {
    if (!g_inited) return;
    if (OurState() == kInGame && !GameOverScreenUp()) g_loadPlayed = true;
    if (!g_enabled) return;
    ++g_frameNo;
    const ULONGLONG now = GetTickCount64();
    if (g_frameNo % 300 == 1) {  // our name: NAME in kh2coop_player.ini, else the Steam name once it is known
        char name[64] = {};
        // The second game on a PC has no Steam link of its own: its name comes from the first game (second_game.cpp).
        if ((NetLinkIsGuest() && SettingText("KH2COOP_GUEST_NAME", name, sizeof(name)) && name[0]) ||
            (SettingText("KH2COOP_NAME", name, sizeof(name)) && name[0]) ||
            (SteamPartySelfName(name, sizeof(name)) && name[0])) {
            std::snprintf(g_ourName, sizeof(g_ourName), "%s", name);
            g_steamNamed = true;
            const int us = NetLinkHasRole() ? static_cast<int>(NetLinkPlayerId()) : -1;
            RememberName(us, name);
            RememberName(us, g_ourName);  // a long name is sent cut
        }
        char peer[25] = {};
        PeerInfo& other = g_peers[g_leader ? 1 : kLeaderId];  // two players: the one friend, or the leader
        if (Players() == 2 && !other.name[0] && SteamPartyPeerName(peer, sizeof(peer)) && peer[0]) {
            std::snprintf(other.name, sizeof(other.name), "%s", peer);
            RememberName(g_leader ? 1 : static_cast<int>(kLeaderId), other.name);
        }
    }
    NotePicked();
    if (g_leader && OnTitle() && NetLinkIsSteam()) {  // F7: the Steam friends list, to invite someone
        static bool down = false;
        const bool pressed = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
        DWORD pid = 0;
        void* front = TrueForegroundWindow();
        if (front) GetWindowThreadProcessId(static_cast<HWND>(front), &pid);
        if (pressed && !down && pid == GetCurrentProcessId()) {
            if (!SteamPartyOpenFriends()) Notice(L"Steam is not ready yet. Try again in a moment.", 3000);
        }
        down = pressed;
    }
    const State state = OurState();
    if (now - g_lastState >= (state == kInGame ? 2000u : 400u)) SendState();
    if (g_leader && now < g_savedUntil && now - g_savedLast >= 200) {
        SavedPacket p{};
        FillHeader(p.h, kTypeSaved, 0);
        p.save = g_savedSum;
        p.playthrough = OwnCharacterHostPlaythrough();
        p.load = LoadNo();
        NetLinkSendRaw(&p, sizeof(p));
        g_savedLast = now;
    }
    PumpTransfer();
    TendLeftNotices();
    NewGameFrame(now);
    {  // a stale request must not wait: the lobby's requests are dropped off the title, and after a while (with a notice)
        const ULONGLONG dt = g_lastFrameAt ? now - g_lastFrameAt : 0;
        g_lastFrameAt = now;
        const bool onTitle = OnTitle();
        const bool held = onTitle && dt < 1000 && !TitleReady();  // the title is busy: the request's clock stands still
        if (g_newGameReq.at && (!onTitle || !g_leader)) g_newGameReq.Clear();
        if (g_listReq.at && !onTitle) g_listReq.Clear();
        for (Request* req : {&g_newGameReq, &g_listReq}) {
            if (!req->at) continue;
            if (held) req->at += dt;
            if (!req->Live()) {
                req->Clear();
                LogLine("party: a request from the lobby was dropped: the title did not take it");
                Notice(L"The title was not ready. Try again.", 4000);
            }
        }
    }
    if (!g_leader && g_ngMem.active && !g_ngMem.go && !g_ngMem.cancel && OnTitle() &&
        (now - g_ngMem.lastSeen > 4000 || !Fresh(kLeaderId))) {
        g_ngMem.cancel = true;  // the leader went quiet (closed, dropped, or its cancel was lost): the same as a received cancel
        LogLine("party: new game: nothing from the leader for %llu ms: going back as if it cancelled",
            static_cast<unsigned long long>(now - g_ngMem.lastSeen));
        Notice(L"Lost connection to the host. Returning to the title.", 5000);
    }
    if (!g_leader && g_ngMem.active && !OnTitle() && now - g_ngMem.at > 5000) {
        g_ngMem.active = false;
        if (g_auto.step != Step::kNone && g_auto.step != Step::kFailed) g_auto = Auto{};
        LogLine("party: new game: we left the title screen without starting with the leader");
    }
    {
        static ULONGLONG oldSince = 0;
        const PeerInfo& host = g_peers[kLeaderId];
        if (!g_leader && !g_joinOnTitleAt && PeerIsLeader() && host.load != g_rejoinedLoad &&
            join::OldGame(host.load, OwnGearRunLoad(), host.state == kInGame, state == kInGame)) {
            if (!oldSince) oldSince = now;
            if (now - oldSince >= join::kOldGameMs) {
                oldSince = 0;
                g_rejoinedLoad = host.load;
                LogLine("party: the leader plays another load than ours: our game goes to its title to join it");
                Notice(L"The host loaded another game. Joining them...", 5000);
                PartyJoinOnTitle();
                LinkGuardLeaveForPartyLoad();
            }
        } else {
            oldSince = 0;
        }
    }
    if (!g_leader && g_joinOnTitleAt) {
        // Our game went to its title instead of our own load screen or old game; there we ask to join, and the leader
        // sends its game as it is now once it is in (LeaderLateOffer).
        if (OnTitle()) {
            g_joinOnTitleAt = 0;
            // We left that game to follow the leader: a Back in the lobby or failed copies from before it do not stop
            // our ask now, and we did not leave on purpose (join::ShouldAutoAsk).
            g_lateFails = 0;
            g_gaveUp = g_declined = g_beenInField = false;
            if (LeaderHeardLately()) {
                g_wantJoinUntil = kAskUntilAnswered;
                g_joinStatus = JoinStatusSeen{};
                LogLine("party: asking the leader to let us join (it loaded another game: we join it as it is now)");
                Notice(L"Joining the host's game...", 5000);
            } else {
                // The leader closed or dropped on our way here: no ask left waiting for nobody.
                LogLine("party: at our title after the leader's load, but the leader is quiet: we ask when it is heard again");
            }
        } else if (now - g_joinOnTitleAt > kJoinOnTitleMs) {
            g_joinOnTitleAt = 0;
            LogLine("party: we did not reach the title within %llu s after the leader's load: no join asked",
                static_cast<unsigned long long>(kJoinOnTitleMs / 1000));
            Notice(L"The host loaded another game. Return to the title to join.", 7000);
        }
    }
    if (!g_leader) {
        // The party's member mode is on while a leader is here (LOAD (CO-OP) then shows the leader's save), off otherwise.
        CoopFilePartySetMode(PeerIsLeader() || g_saveUsable);
        int listCount = 0;
        const bool stale = join::StaleList(OnTitle(), g_loadingUntil != 0,
            ListSelected(listCount) >= 0 && ListIsPartys(), g_saveUsable);
        static bool held = false;
        if (stale != held) {
            held = stale;
            LogLine("party: confirm in the save list %s", stale ? "is held back: its copy was given up" : "works again");
        }
        PadBlock(PadOwner::PartyList, stale ? kPadConfirm : 0);
        if (g_rx.active && !g_rx.applied && !g_rx.complete && now - g_rx.lastProgress > 10000) {
            LogLine("party: the leader's save stopped arriving (%d of %d parts): given up", g_rx.have, g_rx.chunks);
            if (g_rx.late) {
                AskForFreshCopy();  // we asked to join: the ask stands until a copy loads
            } else {
                SendResult(g_rx.session, kResultFailed);
                g_rx = Rx{};
            }
        }
        if (g_rx.active && !g_rx.applied && g_rx.complete == false && now - g_rx.lastAck >= 100) SendAck();
        if (g_rx.active && g_rx.finalAcks > 0 && now - g_rx.lastAck >= 120) {
            SendAck();
            --g_rx.finalAcks;
        }
        if (!OnTitle() && g_auto.step != Step::kNone && g_auto.step != Step::kFailed && Read<std::uint8_t>(kSavePicked) == 0 &&
            now - g_auto.stepAt > 20000)
            FailAuto(kResultNotAtTitle, "left the title screen", PartyFail::kNotAtTitle);
        // A friend that has just connected asks by itself, here and not from the title's input (PartyTitleStep): the
        // lobby dialog is open then. The second game on a PC (second_game.cpp) has no lobby to open or close first.
        const bool guest = NetLinkIsGuest();
        join::AutoAsk ask{};
        ask.lobbyWasOpened = guest || g_lobbyOpened;
        ask.declined = g_declined;
        ask.beenInFieldThisRole = !guest && g_beenInField;
        ask.saveUsable = g_saveUsable;
        ask.loadRunning = (g_rx.active && !g_rx.applied) || (g_auto.step != Step::kNone && g_auto.step != Step::kFailed) ||
                          g_loadingUntil != 0 || g_ngMem.active || g_joinOnTitleAt != 0;
        ask.leaderHeard = LeaderHeardLately();
        ask.leaderPlaying = LeaderPlaying();
        ask.gaveUp = g_gaveUp;
        if (OnTitle() && g_wantJoinUntil <= now && join::ShouldAutoAsk(ask)) {
            if (g_auto.step == Step::kFailed) g_auto = Auto{};  // the lobby stops showing the load that failed
            g_wantJoinUntil = kAskUntilAnswered;
            g_joinStatus = JoinStatusSeen{};
            if (guest)
                LogLine("party: the second game on this PC asks the leader to let it join (its state %d)",
                    g_peers[kLeaderId].state);
            else
                LogLine("party: asking the leader to let us join (by itself, its state %d)", g_peers[kLeaderId].state);
        }
    } else {
        if (OurState() == kInGame) TendLiveJoinGate();
        for (unsigned id = 1; id < Players(); ++id) LeaderLateOffer(id);
        for (unsigned id = 1; id < Players(); ++id) TendJoinNotices(id);
    }
    if (now - g_lastOverlay >= 150) UpdateOverlay();
}


const char* PartySaveOwnName() { return g_steamNamed ? g_ourName : ""; }

// ---- The lobby screen (native_config.cpp) ----
namespace {
void FillPlaces(PartyView& out) {
    const unsigned own = g_leader ? kLeaderId : NetLinkPlayerId();
    for (unsigned id = 0; id < Players(); ++id) {
        PartyView::Place& place = out.places[id];
        place.self = id == own;
        place.seat.here = place.self || Fresh(id);
        if (!place.seat.here) continue;
        place.seat.host = id == kLeaderId;
        // Our own title is under the lobby's dialog: that is as ready as we get.
        const State ours = OurState();
        place.seat.state = !place.self ? g_peers[id].state : ours == kOther && OnTitle() ? kTitleReady : ours;
        place.seat.mismatch = !place.self && g_peers[id].buildMismatch;
        place.look = place.self ? CharacterSkinNextOwnLook() : g_peers[id].look;
        const char* name = place.self ? g_ourName : g_peers[id].name;
        if (name[0]) std::snprintf(place.name, sizeof(place.name), "%s", name);
        else std::snprintf(place.name, sizeof(place.name), "Player %u", id + 1);
    }
}
}  // namespace

void PartyGetView(PartyView& out) {
    out = PartyView{};
    out.leader = g_leader;
    out.steam = NetLinkIsSteam();
    out.linked = g_enabled && PeerFresh();
    // The leader: the members here (the first one in the peer fields, the others in more); a member: the leader.
    unsigned first = kLeaderId;
    if (g_leader) {
        first = 1;
        for (unsigned id = 1; id < Players(); ++id) {
            if (!Fresh(id)) continue;
            if (out.friends++ == 0) {
                first = id;
                continue;
            }
            // more[] holds friends 2..kPartyPlayerCount-1; never write past it (a guard, Players() is capped already).
            if (out.friends - 2 >= static_cast<int>(sizeof(out.more) / sizeof(out.more[0]))) {
                --out.friends;
                break;
            }
            PartyView::Other& other = out.more[out.friends - 2];
            other.state = g_peers[id].state;
            other.mismatch = g_peers[id].buildMismatch;
            std::snprintf(other.name, sizeof(other.name), "%s", NameOf(id));
        }
    }
    FillPlaces(out);
    const PeerInfo& peer = g_peers[first];
    out.buildMismatch = out.linked && peer.buildMismatch;
    out.peerLeader = out.linked && peer.leader;
    out.peerState = peer.state;
    out.leaderHasSave = g_leader ? g_cap.valid : (out.peerLeader && peer.hasSave);
    std::snprintf(out.selfName, sizeof(out.selfName), "%s", g_ourName);
    std::snprintf(out.peerName, sizeof(out.peerName), "%s", NameOf(first));
    if (g_leader && (!out.linked || Players() > 2) && g_inviteName[0] && GetTickCount64() - g_inviteAt < 180000) {
        out.invited = true;
        std::snprintf(out.inviteName, sizeof(out.inviteName), "%s", g_inviteName);
    }
    if (g_leader) {
        bool anySent = false, allSent = true;
        for (unsigned id = 1; id < Players(); ++id) {
            const Tx& tx = g_tx[id];
            if (!tx.active) continue;
            out.sending = out.sending || (!tx.ready && !tx.failed);
            anySent = true;
            allSent = allSent && tx.complete;
            if (tx.failed && !out.failed) {
                out.failed = true;
                out.failKind = tx.failKind;
                std::snprintf(out.failText, sizeof(out.failText), "%s", FailTextOf(tx.failKind, true));
                std::snprintf(out.failName, sizeof(out.failName), "%s", NameOf(id));
            }
        }
        out.sent = anySent && allSent;
    } else {
        if (g_ngMem.active) out.stage = 5;
        else if (g_auto.step == Step::kFailed) {
            out.stage = 4;
            out.failKind = g_auto.failKind;
            out.saveHere = g_saveUsable;
            std::snprintf(out.failText, sizeof(out.failText), "%s", FailTextOf(g_auto.failKind, false));
        } else if (g_auto.step == Step::kWaitPicked || g_loadingUntil > GetTickCount64()) out.stage = 3;
        else if (g_rx.active && !g_rx.applied) {
            out.stage = 1;
            out.percent = g_rx.chunks ? g_rx.have * 100 / g_rx.chunks : 0;
        } else if (g_saveUsable || g_auto.step != Step::kNone) out.stage = 2;
    }
}

void PartyLooks(char (&out)[party_looks::kTextBytes]) {
    PartyView v;
    PartyGetView(v);
    unsigned looks[kPartyPlayerCount] = {}, n = 0;
    for (const PartyView::Place& p : v.places)
        if (p.seat.here) looks[n++] = p.look;
    party_looks::Write(looks, n, out);
}

std::uint32_t PartyViewSignature() {
    PartyView v;
    PartyGetView(v);
    std::uint32_t h = 2166136261u;
    auto mix = [&h](std::uint32_t x) { h = (h ^ x) * 16777619u; };
    mix(v.linked);
    mix(v.invited);
    mix(v.buildMismatch);
    mix(v.peerLeader);
    mix(v.peerState);
    mix(static_cast<std::uint32_t>(v.stage));
    mix(static_cast<std::uint32_t>(v.percent / 5));
    mix(v.leaderHasSave);
    mix(v.sending);
    mix(v.sent);
    mix(v.failed);
    mix(static_cast<std::uint32_t>(v.failKind));
    mix(v.saveHere);
    mix(static_cast<std::uint32_t>(v.friends));
    mix(PartyJoinStatusText() ? static_cast<std::uint32_t>(g_joinStatus.reason) * 1000u + g_joinStatus.minutes : 0u);
    mix(NetLinkHostHasOtherBuild());  // a friend: the host said we run another build
    mix(NetLinkRejoinNotFound());
    for (const PartyView::Other& other : v.more) {
        mix(other.state);
        mix(other.mismatch);
        for (const char* p = other.name; *p; ++p) mix(static_cast<unsigned char>(*p));
    }
    for (const char* p = v.peerName; *p; ++p) mix(static_cast<unsigned char>(*p));
    for (const PartyView::Place& place : v.places) {
        mix(place.seat.here ? 1u + place.seat.state + 16u * place.seat.mismatch + 32u * place.self + 64u * place.look : 0u);
        for (const char* p = place.name; *p; ++p) mix(static_cast<unsigned char>(*p));
    }
    // The host's lobby row also follows Steam's answer about the lobby.
    mix(SteamPartyLobbyFailed());
    char code[8]{};
    if (SteamPartyLobbyCode(code, sizeof(code)))
        for (const char* p = code; *p; ++p) mix(static_cast<unsigned char>(*p));
    return h;
}

bool PartyTakeLobbyReopen() {
    return g_lobbyReturn.Take() && g_enabled && NetLinkHasRole();
}

namespace {
// A press on a friend's title that is not taken now: say why.
void NoteTitleIsDriven() {
    Notice(g_ngMem.active ? L"Following the host into the new game. Please wait."
                          : L"Loading the host's save. Please wait.", 3000);
}
}  // namespace

bool PartyOpensLobby() {
    if (!g_enabled || !NativeTitleDialogsReady()) return false;
    if (g_listReq.Live() || NewGameRequestLive()) {  // the press is refused: say so (this runs only on an ONLINE press)
        Notice(L"The title is busy. Try again in a moment.", 3000);
        return false;
    }
    if (PartyLoadingByItself()) {  // the automatic load opens the list
        NoteTitleIsDriven();
        return false;
    }
    return true;
}

bool PartyHoldsConfirm(int row) {
    if (!g_enabled || g_leader) return false;
    const bool busy = PartyLoadingByItself() || (g_rx.active && !g_rx.applied);
    int walkRow = -1;
    if (g_auto.step == Step::kNgOpen) walkRow = 0;
    else if (g_auto.step >= Step::kOpen && g_auto.step <= Step::kWaitPicked) walkRow = kCoopRow;
    if (!join::HoldTitleConfirm(busy, walkRow, row)) return false;
    LogLine("title: confirm on row %d held back: the leader's save is on its way or loads (step %d)", row,
        static_cast<int>(g_auto.step));
    NoteTitleIsDriven();
    return true;
}

PartyNewGame PartyNewGameConfirmed(bool fromLobby) {
    if (!g_enabled || !NativeTitleDialogsReady()) return PartyNewGame::kPlain;  // the screens follow through the dialog hooks
    if (!g_leader) {
        if (g_ngMem.active) return PartyNewGame::kParty;  // our own automatic NEW GAME
        const std::uint8_t host = g_peers[kLeaderId].state;
        switch (join::OnFriendNewGame(LeaderHeardLately(), host == kAlone, host == kTitleReady || host == kBusy)) {
            case join::FriendNewGame::Own:
                return PartyNewGame::kPlain;
            case join::FriendNewGame::WaitForLeader:
                LogLine("title: NEW GAME confirmed by a party member: the leader starts the party's game");
                Notice(L"The host starts the game. Wait for them to pick NEW GAME or a save.", 5000);
                break;
            case join::FriendNewGame::Join:
                LogLine("title: NEW GAME confirmed by a party member: the leader plays, so we join it");
                PartyRequestJoin();
                break;
        }
        return PartyNewGame::kBlocked;
    }
    if (g_ngLead.active && !g_ngLead.started) return PartyNewGame::kParty;
    if (LeaderBeginNewGame(fromLobby)) return PartyNewGame::kParty;
    NoteHostLoad(0);  // nobody to take from a title, but a friend in a game joins again
    return PartyNewGame::kPlain;
}

int PartyNewGameEvent(std::uintptr_t menu, int event) { return NewGameEvent(menu, event); }

void PartyRequestNewGame() {
    if (g_enabled && g_leader) g_newGameReq.Set();
}

bool PartyNewGameRequested() { return NewGameRequestLive(); }

bool PartyTakeNewGameRequest() {
    if (!g_leader || !NewGameRequestLive()) {
        g_newGameReq.Clear();
        return false;
    }
    g_newGameReq.Clear();
    return true;
}

// title_menu.cpp: the party's save can't be used, so the NEW GAME was not started: the members go back / we stop following.
void PartyNewGameSaveFailed() {
    if (g_leader) {
        if (g_ngLead.active && !g_ngLead.started) {
            LeaderCancelNewGame();
            LogLine("party: new game: the co-op save file can't be used: cancelled for the members");
            Notice(L"The co-op save file cannot be used. No new game was started.", 6000);
        }
    } else if (g_ngMem.active) {
        FailAuto(kResultFailed, "the party's save can't be used", PartyFail::kSaveFile);
    }
}

// title_menu.cpp: LOAD (CO-OP) (or the lobby's Load a save for the party) could not open the co-op save file.
void PartyLoadSaveFailed() { Notice(CoopFileProblem(), 8000); }

const char* PartyFailText(PartyFail kind, bool forLeader) { return FailTextOf(kind, forLeader); }

void PartyRequestList() {
    if (g_enabled) g_listReq.Set();
}

bool PartyListRequested() { return g_listReq.Live(); }

bool PartyTakeListRequest() {
    if (!g_listReq.Live()) {
        g_listReq.Clear();
        return false;
    }
    g_listReq.Clear();
    return true;
}

void PartyRequestJoin() {
    if (!g_enabled || g_leader) return;
    if (g_saveUsable) {  // the leader's save is here already (the automatic load did not finish): open the list by hand
        g_lateFails = 0;
        g_listReq.Set();
        return;
    }
    AskToJoin();
}

// The member's lobby: why our ask to join waits (menu font: letters, digits, dots, dashes, slashes and spaces), or null.
const char* PartyJoinStatusText() {
    static char text[112];
    if (g_leader || !g_wantJoinUntil || !g_joinStatus.at || GetTickCount64() - g_joinStatus.at > 3000) return nullptr;
    const std::uint8_t r = g_joinStatus.reason;
    if (r == kJoinSending) return "The host game is on its way.";
    if (r == kJoinFailed) return "The host game could not be sent. Try Join the Host again.";
    if (r == kJoinNoSave) return "The host has not saved yet. You join after their first save.";
    if (r == kJoinSettling || r == 0) return "The host is almost free. You join in a moment.";
    const char* what = r == 1 ? "The host is loading a room" : r == 2 ? "The host is in a cutscene" :
                       r == 3 ? "The host is in a menu" : r == 4 ? "The host is down" :
                       r == 5 ? "The host is in a Drive Form" : r == 6 ? "The host is in a boss fight" :
                       r == 7 ? "The host is in a mission" : r == 8 ? "The host is on the World Map or flying" :
                       "The host is in a fight";
    if (g_joinStatus.minutes >= 2)
        std::snprintf(text, sizeof(text), "%s. You join when it ends. Waiting %u min.", what, g_joinStatus.minutes);
    else
        std::snprintf(text, sizeof(text), "%s. You join when it ends.", what);
    return text;
}

void PartySaveNoteOtherBuild(bool weHost) {
    static ULONGLONG shownAt = 0;
    const ULONGLONG now = GetTickCount64();
    if (shownAt && now - shownAt < 30000) return;
    shownAt = now;
    wchar_t text[96];
    std::swprintf(text, 96, L"%ls has another version. %hs", weHost ? L"A player" : L"The host", SameVersionAdvice());
    Notice(text, 8000);
    LogLine("party: %s", weHost ? "a player with another build tried to join: told them" : "the leader runs another build");
}

// Debug: the leader has no filed save, as in a New Game before its first save.
void PartySaveDebugForget() {
    g_cap = Capture{};
    g_loadedSave = 0;
    g_savedUntil = 0;
    LogLine("party: debug: our last save is forgotten (as in a New Game before its first save)");
}

// The member closed the lobby (Back) while its ask waited: it stops asking (the host stops waiting for it).
void PartyLobbyBackedOut() {
    if (g_leader) return;
    g_declined = !NetLinkIsGuest();  // no ask by itself after this (join::ShouldAutoAsk); the second game here always asks
    if (!g_wantJoinUntil || g_rx.active) return;
    g_wantJoinUntil = 0;
    g_joinStatus = JoinStatusSeen{};
    LogLine("party: we closed the lobby: we no longer ask to join");
}

void PartySaveNoteMemberLobby() {
    if (g_enabled && !g_leader) g_lobbyOpened = true;
}

void PartyInviteFriend() {
    Notice(L"Friends pick ONLINE then Your Network.", 5000);
}

int PartyInviteList(PartyFriend* out, int max, const char** why) {
    const auto none = [&](const char* text, unsigned ms) {
        if (why) *why = text;
        else {
            wchar_t wide[80];
            MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, 80);
            Notice(wide, ms);
        }
        return 0;
    };
    if (!NetLinkIsSteam()) return none("Friends pick ONLINE then Your Network.", 5000);
    SteamFriend list[64];
    const int n = SteamPartyFriends(list, max < 64 ? max : 64);
    if (n <= 0) {
        char self[8];
        if (SteamPartyLobbyFailed()) return none("Steam could not open the lobby. Check that Steam is online.", 4000);
        return none(SteamPartySelfName(self, sizeof(self)) ? "No Steam friends are online right now." : "Steam is not ready yet. Try again in a moment.", 4000);
    }
    for (int i = 0; i < n; ++i) {
        out[i] = PartyFriend{};
        out[i].id = list[i].id;
        out[i].playing = list[i].playing;
        std::snprintf(out[i].name, sizeof(out[i].name), "%s", list[i].name);
    }
    LogLine("party: %d Steam friends online to invite", n);
    return n;
}

bool PartyInviteSend(const PartyFriend& who) {
    if (!SteamPartyInvite(who.id)) {
        Notice(L"Steam would not send the invite. Try again in a moment.", 4000);
        return false;
    }
    std::snprintf(g_inviteName, sizeof(g_inviteName), "%s", who.name);
    RememberName(-1, g_inviteName);
    g_inviteAt = GetTickCount64();
    wchar_t name[40] = {};
    MultiByteToWideChar(CP_UTF8, 0, who.name, -1, name, 40);
    wchar_t text[120];
    std::swprintf(text, 120, L"Invite sent to %ls. They accept it in the Steam chat.", name);
    Notice(text, 6000);
    return true;
}

}  // namespace kh2coop
