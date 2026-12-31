// Party HUD for the remote players' Sora copies.
//
// The game's HUD shows our Sora plus two friend gauges (the Donald and Goofy
// slots). Here the remote player's copy is put into one of those slots so it
// gets a normal party widget, and its rings are fed from the peer's pose data
// (HP, MP, knocked-down state) instead of the copy's own stats. With more
// remote players than free slots, extra friend gauges are built in our own
// memory, in HUD groups the game leaves unused. The file also handles how big
// each face picture is drawn and how our own gauge looks while we are down.
//
// The party rings are drawn smaller with more players: 75% with four, 65% with five, 58% with six.
//
// No packets are sent or received here; peer data comes from avatar_link.

#include "party_hud.hpp"

#include <windows.h>
#include <intrin.h>

#include <cstdint>
#include <cstring>

#include "common.hpp"
#include "puppet.hpp"
#include "party_link.hpp"
#include "party_players.hpp"
#include "avatar_link.hpp"
#include "form_look.hpp"
#include "hud_face_guard.hpp"
#include "hud_ring_rules.hpp"
#include "downed.hpp"
#include "summon_gauge.hpp"
#include "press_flash.hpp"
#include "name_tag_bars.hpp"
#include "watch_bar.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using addr = std::uintptr_t;

// ---------------------------------------------------------------- game layout

constexpr addr kHudParty = static_cast<addr>(::kh2coop::offsets::kHudParty);   // u64[3]: our actor, then the two friend gauges' actors
constexpr addr kHudFlagWords = 0xABD000;   // u32[3], parallel to the list
constexpr addr kPlayer = static_cast<addr>(::kh2coop::offsets::kPlayer);     // holds our player's actor
constexpr addr kHudSystem = static_cast<addr>(::kh2coop::offsets::kHudSystem);      // HUD system pointer
constexpr addr kFriendGaugeOne = 0xABD258; // the game's friend gauge 1
constexpr addr kFriendGaugeZero = 0xABD250; // the game's friend gauge 0
constexpr addr kListHead = static_cast<addr>(::kh2coop::offsets::kListHead);    // our Sora's actor (log labels only)

constexpr addr kHudSet = static_cast<addr>(::kh2coop::offsets::kHudSet);
constexpr addr kHudClearFn = 0x168970;
constexpr addr kListGetFn = 0x1689A0;
constexpr addr kFlagTestFn = 0x1687F0;
constexpr addr kFlagClearFn = 0x168AE0;
constexpr addr kHudTeardownFn = 0x16C2B0;
constexpr addr kHudInitFn = 0x16C3A0;

constexpr addr kFriendCtorFn = 0x16B5A0;
constexpr addr kFriendSetupFn = 0x181D20;
constexpr addr kSetupBaseIns = 0x181D41;   // mov r9d, imm32
constexpr addr kGaugeUpdateFn = 0x182730;
constexpr addr kPlayerGaugeUpdateFn = 0x181270;
constexpr addr kDecodeHandleFn = 0x4AD270;
constexpr addr kFaceLookupFn = 0x3B57B0;
constexpr addr kFaceCallFriend = 0x17E9AC;
constexpr addr kFaceCallPlayer = 0x180EC5;

constexpr size_t kGaugeBytes = 0x1710;
constexpr size_t kGaugeActorOff = 0x40;
constexpr size_t kGaugeFaceOff = 0x20;      // the face's look now: 0 normal, 1 low HP, 2 down (red)
constexpr size_t kGaugeShownHpOff = 0x30;   // the HP the last message showed
constexpr int kFaceDown = 2;
constexpr size_t kStatsPtrOff = 0x5C0;
constexpr size_t kStatBytes = 0x278;
constexpr size_t kStatMpOff = 0x180;
constexpr size_t kStatMaxMpOff = 0x184;
constexpr size_t kActorFlagsOff = 0x9B8;
constexpr u32 kDeadBit = 0x4;

constexpr size_t kElemNextOff = 0x8;
constexpr size_t kElemFlagsOff = 0x10;
constexpr size_t kElemGroupOff = 0x14;
constexpr u32 kHudHideBits = 0x102;
constexpr int kWalkLimit = 4096;

constexpr u32 kFlagRefresh = 0x1;
constexpr u32 kHpChangedBit = hud_ring::kGainBit;

constexpr u32 kSeqdSignature = 0x44514553;
constexpr size_t kPartBytes = 0x14;
constexpr size_t kAnimGroupBytes = 0x24;
constexpr int kScaledSlots = 24;  // 16 held four players' faces; five players show six rings (two more faces + forms)
constexpr size_t kScaledBytes = 0x800;
constexpr size_t kElemFaceLayoutOff = 0x20 + 0xD8;  // a HUD part's sequence (+0x20) and its first pointer into a layout
constexpr int kSoraFaceHeight = 95;
constexpr int kNarrowFace = 60;

// A party ring (dk::GAUGE_FRIEND): its parts are dk::Sprite objects that all hang off the one at +0x370 (the game's
// set-up, exe+0x181D20); a dk::Sprite draws its quads scaled by the float at +0x1D0 about its own place, and the
// ring's slot is the base sprite's offset (+0x1C0 x, +0x1C4 y) = the layout's slot step * the ring's index (+0x38).
// Ring 1 slides down into slot 0 while party list entry 1 is empty (+0x1701 set; exe+0x182610). The CIRCLE_MASK
// parts (HP / MP arcs) follow the sprites.
constexpr size_t kGaugeIndexOff = 0x38;
constexpr size_t kGaugeSlidOff = 0x1701;
// Ring 0's latch (+0x1700) asks ring 1 to check its slide on its next update (exe+0x182730 / exe+0x182610); only ring
// 0's refresh (exe+0x182400) sets it, and only a change of party entry 1 refreshes ring 0. Our copies take entry 2
// first, so entry 1 can stay empty with no signal (a HUD rebuilt in a Drive Form, a copy joining): ring 1 stayed one
// slot up and leaves a gap at the bottom.
constexpr size_t kGaugeLatchOff = 0x1700;
constexpr size_t kGaugeBaseSpriteOff = 0x370;
constexpr size_t kGaugeSpriteOffs[] = {0x50, 0x370, 0x570, 0x770, 0x970};  // FACE and the four GAUGE_ONE sprites
constexpr size_t kSpriteScaleOff = 0x1D0;
constexpr size_t kSpriteOffsetYOff = 0x1C4;
constexpr int kDefaultSlotStep = -48;  // ring 1's offset y at build
constexpr addr kSlotStepFn = 0x192E00;   // int (sprite animation*): the layout's step, as the set-up multiplies it
constexpr size_t kGaugeBaseAnimOff = 0x390;  // the base sprite's animation
const u8 kBytesSlotStep[] = {0x48, 0x63, 0x81, 0x58, 0x01, 0x00, 0x00, 0x48, 0x8D, 0x14, 0xC0};

// The game lists our gauge plus two friend gauges; every party ring beyond those two lives in an extra gauge built in
// our own memory. With six players there are five peers and no free game entry (Goofy and Donald hold them), so five
// extras are needed. An extra's numbers (list index + 1, flag word base + index, group base + 3 + index) are only tags:
// the set-up (exe+0x181D20 -> exe+0x17ED50) stores index and base at the gauge's +0x38 / +0x34 and the group on each of
// its HUD elements (exe+0x166950, +0x14); the list and flag reads by index come through OnListGet / OnFlagTest here. The primary copy takes a game entry or the first extra; the other kPartyPlayerCount - 2 copies
// take what is left.
constexpr int kExtraCount = 5;
constexpr int kMoreCopies = kPartyPlayerCount - 2;  // the copies after the primary one (2 with four players, 4 with six)

struct ExtraSpec { int index, base; };
constexpr ExtraSpec kExtraSpec[kExtraCount] = {{2, 2}, {3, 3}, {4, 4}, {5, 5}, {6, 6}};
constexpr int ExtraList(int i) { return kExtraSpec[i].index + 1; }
constexpr int ExtraFlags(int i) { return kExtraSpec[i].base + kExtraSpec[i].index; }
constexpr int ExtraGroup(int i) { return kExtraSpec[i].base + 3 + kExtraSpec[i].index; }

static_assert(kPartBytes == 5 * sizeof(u32), "SEQD part is four i32 and a sprite id");
static_assert(ExtraList(2) == 5 && ExtraFlags(2) == 8 && ExtraGroup(2) == 11, "extra gauge numbering");
static_assert(ExtraList(3) == 6 && ExtraFlags(3) == 10 && ExtraGroup(3) == 13, "fourth extra gauge numbering");
static_assert(ExtraList(4) == 7 && ExtraFlags(4) == 12 && ExtraGroup(4) == 15, "fifth extra gauge numbering");
static_assert(kMoreCopies + 1 <= kExtraCount, "an extra gauge for every copy that finds no game entry");

// Expected first bytes of the functions we patch or call.
const u8 kBytesHudSet[] = {0x48, 0x63, 0xC1, 0x48, 0x8D, 0x0D, 0x8E, 0x47, 0x95, 0x00};
const u8 kBytesHudClear[] = {0x48, 0x63, 0xC1, 0x48, 0x8D, 0x0D, 0x6E, 0x46, 0x95, 0x00};
const u8 kBytesGaugeUpdate[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0xD9};
const u8 kBytesPlayerGauge[] = {0x40, 0x53, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x48, 0x4C, 0x8B, 0xF1};
const u8 kBytesFaceLookup[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10};
const u8 kBytesHudInit[] = {0x48, 0x89, 0x5C, 0x24, 0x18, 0x48, 0x89, 0x7C, 0x24, 0x20, 0x41, 0x56};
const u8 kBytesHudTeardown[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0x0D, 0xA3, 0x0F, 0x95, 0x00};
const u8 kBytesListGet[] = {0x48, 0x63, 0xC1, 0x48, 0x8D, 0x0D, 0x3E, 0x46, 0x95, 0x00, 0x48, 0x8B, 0x04, 0xC1, 0xC3};
const u8 kBytesFlagTest[] = {0x48, 0x63, 0xC1, 0x44, 0x8B, 0xCA, 0x44, 0x8B, 0xC2, 0x41, 0x83, 0xE1, 0x1F};
const u8 kBytesFlagClear[] = {0x48, 0x63, 0xC1, 0x4C, 0x8D, 0x0D, 0x16, 0x45, 0x95, 0x00, 0x44, 0x8B, 0xC2};
const u8 kBytesFriendCtor[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57};
const u8 kBytesFriendSetup[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x48, 0x89, 0x74, 0x24, 0x20};
const u8 kBytesSetupBase[] = {0x41, 0xB9, 0x01, 0x00, 0x00, 0x00};
const u8 kBytesDecode[] = {0x85, 0xC9, 0x75, 0x03, 0x33, 0xC0, 0xC3, 0xE9};

// ---------------------------------------------------------------- function types

using HudSetFn = void(__fastcall*)(int, addr);
using HudClearFn = void(__fastcall*)(int);
using GaugeFn = void(__fastcall*)(void*);
using GaugeDtorFn = void(__fastcall*)(void*, u32);
using GaugeSetupFn = void(__fastcall*)(void*, addr, int);
using ListGetFn = addr(__fastcall*)(int);
using FlagTestFn = u8(__fastcall*)(int, int);
using FlagClearFn = void(__fastcall*)(int, int);
using HudBuildFn = void(__fastcall*)();
using FaceLookupFn = u8(__fastcall*)(addr, void**, void**);
using DecodeFn = addr(__fastcall*)(u32);

// ---------------------------------------------------------------- state

bool g_partyHudEnabled = false;
bool g_hpBarEnabled = false;
HudSetFn g_gameHudSetFn = nullptr;
HudClearFn g_gameHudClearFn = nullptr;
GaugeFn g_origGaugeUpdate = nullptr;
GaugeFn g_realPlayerGauge = nullptr;
HudBuildFn g_realHudBuild = nullptr;
HudBuildFn g_origHudTeardown = nullptr;
ListGetFn g_origListGet = nullptr;
FlagTestFn g_origFlagTest = nullptr;
FlagClearFn g_origFlagClear = nullptr;
FaceLookupFn g_origFaceLookup = nullptr;

addr g_primaryCopy = 0;                 // the primary copy, wherever we put it
addr g_listedMore[kMoreCopies] = {};
u64 g_lastSeenFlags[3] = {};
bool g_roomWarned = false;
int g_readdNotes = 0;
u32 g_hpShowFrames = 0;
int g_peerHpValue = -1, g_peerDownedState = -1;
int g_peerHpMore[kMoreCopies];       // -1 = nothing shown yet (filled in PartyRingsInit: an initializer list would leave
int g_peerDownedMore[kMoreCopies];   // the elements past the listed ones at 0, and the first compare would skip)
int g_hudBuildCount = 0;
int g_hudDropCount = 0;
int g_ringPercent = 100;     // the party rings' size now (100: the game's own)
int g_ringWanted4 = 75, g_ringWanted5 = 65, g_ringWanted6 = 58;
int g_slotStep = kDefaultSlotStep;
bool g_ringsScaled = false;  // our sizes are on the rings (to be put back when they shouldn't be)
bool g_hudAlive = false;     // the game's HUD is built (between its build and its teardown)
bool g_downFaceShown = false;

alignas(16) u8 g_standStatBlock[kStatBytes];  // stat block shown by a copy's widget

constexpr int kCopyFaceScalePercent = 50;
constexpr int kPlayerFaceWidth = 95;
alignas(16) u8 g_scaled[kScaledSlots][kScaledBytes];
bool g_scaledUsed[kScaledSlots] = {};
u64 g_scaledHash[kScaledSlots] = {};  // the source layout's bytes (a file's place can hold another face later)
int g_scaledPercent[kScaledSlots] = {};
unsigned g_scaledNext = 0;
int g_faceSwapCount = 0;
int g_faceCopyFails = 0;

struct Extra {
    alignas(16) u8 gauge[kGaugeBytes];
    void* vtable[12];
    bool built;
    addr actor;           // who this gauge should show
    addr given;           // what the list getter last handed back
    volatile u32 flagWord;
    u32 hudBits;          // last hide/pause bits copied to its parts
};
Extra g_extra[kExtraCount] = {{{}, {}, false, 0, 0, 0, ~0u}, {{}, {}, false, 0, 0, 0, ~0u},
                              {{}, {}, false, 0, 0, 0, ~0u}, {{}, {}, false, 0, 0, 0, ~0u},
                              {{}, {}, false, 0, 0, 0, ~0u}};
static_assert(sizeof(g_extra) / sizeof(g_extra[0]) == 5, "one initializer per extra gauge (kExtraCount)");

// ---------------------------------------------------------------- small helpers

template <class T>
T& At(addr a) { return *reinterpret_cast<T*>(a); }

u64* PartyList() { return reinterpret_cast<u64*>(GameBase() + kHudParty); }
u32* HudFlags() { return reinterpret_cast<u32*>(GameBase() + kHudFlagWords); }

int Swallow() { return EXCEPTION_EXECUTE_HANDLER; }

bool SameBytes(addr rva, const u8* want, size_t n) {
    return kh2coop::ExeCodeIs(rva, want, n);
}

bool HasStatBlock(addr actor) { return At<addr>(actor + kStatsPtrOff) != 0; }

// A copy's player is in the party (party_players.cpp PartyPlayerHere): a place of the party's size nobody has taken
// gets no ring. Two players: the other one.
bool PlayerHere(int peerId) {
    const int id = PartyPlayersEnabled() ? peerId : 1 - static_cast<int>(NetLinkPlayerId());
    return id >= 0 && PartyPlayerHere(static_cast<unsigned>(id));
}

addr DecodeHandle(u32 h) { return reinterpret_cast<DecodeFn>(GameBase() + kDecodeHandleFn)(h); }

// First HUD element (a plain pointer at hud+8), and the one after `cur` (a handle in each element).
addr FirstElement(addr hud) { return At<addr>(hud + kElemNextOff); }
addr NextElement(addr cur) { return DecodeHandle(At<u32>(cur + kElemNextOff)); }

bool IsShownCopy(addr actor) {
    if (!actor) return false;
    if (actor == g_primaryCopy) return true;
    for (int n = 0; n < kMoreCopies; ++n)
        if (actor == g_listedMore[n]) return true;
    return false;
}

bool PeerForActor(addr actor, PeerPose& out) {
    if (PartyPlayersEnabled()) {
        const int id = PartyPeerForActor(actor);
        if (id >= 0) return NetLinkPlayerNow(static_cast<unsigned>(id), out);
    }
    return actor == g_primaryCopy && NetLinkPeerNow(out);
}

addr ExtraWanted(const Extra& e) {
    return (CoopOn() && e.actor && HasStatBlock(e.actor)) ? e.actor : 0;
}

int FreeGameEntry(const u64* party) {
    if (party[2] == 0) return 2;
    if (party[1] == 0) return 1;
    return -1;
}

int EntryHolding(const u64* party, addr a) {
    if (party[1] == a) return 1;
    if (party[2] == a) return 2;
    return -1;
}

const char* NameForActor(u64 a, addr copy) {
    if (a == 0) return "empty";
    if (a == copy || a == g_primaryCopy) return "Sora copy";
    if (a == At<u64>(GameBase() + kListHead)) return "our Sora";
    return "party member";
}

void TraceListChanges(addr copy) {
    const u64* p = PartyList();
    if (p[0] == g_lastSeenFlags[0] && p[1] == g_lastSeenFlags[1] && p[2] == g_lastSeenFlags[2]) return;
    const u32* f = HudFlags();
    const addr base = GameBase();
    LogLine("hud: party list = [0] %s exe+0x%llX, [1] %s exe+0x%llX, [2] %s exe+0x%llX (flags 0x%X 0x%X 0x%X)",
        NameForActor(p[0], copy), static_cast<unsigned long long>(p[0] ? p[0] - base : 0),
        NameForActor(p[1], copy), static_cast<unsigned long long>(p[1] ? p[1] - base : 0),
        NameForActor(p[2], copy), static_cast<unsigned long long>(p[2] ? p[2] - base : 0),
        f[0], f[1], f[2]);
    for (int i = 0; i < 3; ++i) g_lastSeenFlags[i] = p[i];
}

// Remembers what a peer last showed and answers what its ring has to be told (0: nothing).
u32 PeerNews(const PeerPose& peer, int& shownHp, int& shownDowned) {
    const u32 news = hud_ring::News({shownHp, shownDowned == 1}, peer.hp, peer.downed, 0);
    shownHp = peer.hp;
    shownDowned = peer.downed;
    return news;
}

// Donald, Goofy or a guest in one of the game's two friend rings: a change nobody told the ring about (a friend's game
// writes the host's HP and knockouts itself).
void TellAllyRing(void* gauge) {
    const addr ring = reinterpret_cast<addr>(gauge), actor = At<addr>(ring + kGaugeActorOff);
    const int entry = At<int>(ring + kGaugeIndexOff) + 1;
    if (!actor || !CoopOn() || entry < 1 || entry > 2 || PartyList()[entry] != actor || IsShownCopy(actor)) return;
    const addr stats = At<addr>(actor + kStatsPtrOff);
    if (!stats) return;
    const bool down = (At<u32>(actor + kActorFlagsOff) & kDeadBit) != 0;
    const u32 news = hud_ring::News({At<int>(ring + kGaugeShownHpOff), At<int>(ring + kGaugeFaceOff) == kFaceDown},
                                    At<int>(stats), down, HudFlags()[entry]);
    if (!news) return;
    HudFlags()[entry] |= news;
    static int notes = 0;
    if (notes < 40 && down != (At<int>(ring + kGaugeFaceOff) == kFaceDown) && ++notes)
        LogLine("hud: party ring %d: its member %s, the face follows", entry, down ? "is down" : "got up");
}

// ---------------------------------------------------------------- widget stats

// Fills the stat block a copy's widget reads: the copy's own block with the peer's HP and MP laid over it.
void FillStandStats(addr own, const PeerPose& peer) {
    std::memcpy(g_standStatBlock, reinterpret_cast<const void*>(own), kStatBytes);
    const addr stand = reinterpret_cast<addr>(g_standStatBlock);

    int hp = peer.hp > peer.maxHp ? peer.maxHp : peer.hp;
    if (hp < 0) hp = 0;
    if (peer.downed) hp = 0;
    At<int>(stand) = hp;
    At<int>(stand + 4) = peer.maxHp;

    const int maxMp = peer.maxMp > 0 ? peer.maxMp : At<int>(stand + kStatMaxMpOff);
    int mp = peer.mp > maxMp ? maxMp : peer.mp;
    if (mp < 0) mp = 0;
    At<int>(stand + kStatMpOff) = mp;
    At<int>(stand + kStatMaxMpOff) = maxMp;

    if (g_hpShowFrames++ == 0)
        LogLine("hud: a copy's widget shows its player's HP %d/%d and MP %d/%d", hp, peer.maxHp, mp, maxMp);
}

// Guard against exe+0x192085: gauge hold, party-list placement wait, face lookup refusal and its re-arm.
hud_face_guard::RefusalSet g_refused;
int g_waitNotes = 0;
int g_refuseNotes = 0;       // refusals logged because the files are moving (first 20)
int g_badLayoutNotes = 0;    // refusals logged because the layout was bad (first 20)
int g_refuseTotal = 0;       // every refusal; shown on each log line
bool g_layoutWordsLogged = false;

// The actor the party list is about to give a friend gauge (gauge+0x40 still holds the old one until its update
// reloads it, exe+0x182400): any copy in entries 1..2 whose files are moving.
bool IncomingActorPending() {
    const u64* party = PartyList();
    for (int i = 1; i <= 2; ++i)
        if (party[i] && FormSkinActorPending(static_cast<addr>(party[i]))) return true;
    return false;
}

// Runs the game's gauge update with the copy's stats pointer aimed at the peer's block, then restores it.
void RefreshGaugeOf(void* gauge, GaugeFn gameUpdate) {
    const addr actor = At<addr>(reinterpret_cast<addr>(gauge) + kGaugeActorOff);
    // While a file layout moves a copy's files the look holds the copy (form_look.cpp), and its gauge waits too, in
    // any slot (an extra gauge or the party list's): the update asks for the copy's face from its model's files
    // (OnFaceLookup), which the game would then read at their old place (exe+0x3A64A5).
    const bool shownPending = actor && FormSkinActorPending(actor);
    if (hud_face_guard::GaugeMustWait(shownPending, IncomingActorPending())) {
        if (shownPending == false && g_waitNotes++ < 6)
            LogLine("hud: face guard: a gauge waits, the party list's next copy has its files moving (%d)", g_waitNotes);
        return;
    }
    bool useRemote = false;
    PeerPose remote;
    if (IsShownCopy(actor)) {
        if (!At<addr>(actor + kStatsPtrOff)) return;  // cutscene room: the widget would read through null
        useRemote = g_hpBarEnabled && PeerForActor(actor, remote) && remote.maxHp > 0;
    }
    if (!useRemote) {
        gameUpdate(gauge);
        return;
    }

    addr& statsSlot = At<addr>(actor + kStatsPtrOff);
    const addr own = statsSlot;
    FillStandStats(own, remote);

    u32& flags = At<u32>(actor + kActorFlagsOff);
    const bool wasDead = (flags & kDeadBit) != 0;
    statsSlot = reinterpret_cast<addr>(g_standStatBlock);
    if (remote.downed) flags |= kDeadBit;
    __try {
        gameUpdate(gauge);
    } __finally {
        statsSlot = own;
        if (remote.downed && !wasDead) flags &= ~kDeadBit;
    }
}

void __fastcall OnGaugeUpdate(void* gauge) {
    TellAllyRing(gauge);
    RefreshGaugeOf(gauge, g_origGaugeUpdate);
}

// Runs our own gauge's real update with the dead bit forced on, then puts the bit back as it was.
void UpdateOwnGaugeAsDown(void* gauge, u32& flags) {
    const bool wasDead = (flags & kDeadBit) != 0;
    flags |= kDeadBit;
    __try {
        SummonGaugeUpdate(gauge, g_realPlayerGauge);
    } __finally {
        if (!wasDead) flags &= ~kDeadBit;
    }
}

void __fastcall OnPlayerGaugeUpdate(void* gauge) {
    const addr actor = At<addr>(reinterpret_cast<addr>(gauge) + kGaugeActorOff);
    const bool lying = actor != 0 && KnockDownIsLying();
    if (g_downFaceShown != lying) {
        g_downFaceShown = !g_downFaceShown;
        HudFlags()[0] |= kHpChangedBit;
        const char* text = lying ? "shows the KO face while we are down (no low-HP beep)" : "is back to normal";
        LogLine("hud: our gauge %s", text);
    }
    if (lying)
        UpdateOwnGaugeAsDown(gauge, At<u32>(actor + kActorFlagsOff));
    else
        SummonGaugeUpdate(gauge, g_realPlayerGauge);
}

// ---------------------------------------------------------------- face sizes

bool FaceBox(addr src, int& width, int& height) {
    const u32* h = reinterpret_cast<const u32*>(src);
    if (h[0] != kSeqdSignature || h[4] < 1 || h[4] > 16) return false;
    const int* part = reinterpret_cast<const int*>(src + h[5]);
    int left = part[0], top = part[1], right = part[2], bottom = part[3];
    for (u32 k = 1; k < h[4]; ++k) {
        part = reinterpret_cast<const int*>(src + h[5] + k * kPartBytes);
        if (part[0] < left) left = part[0];
        if (part[1] < top) top = part[1];
        if (part[2] > right) right = part[2];
        if (part[3] > bottom) bottom = part[3];
    }
    width = right - left;
    height = bottom - top;
    return width > 0 && height > 0;
}

u64 LayoutHash(const u8* p, size_t n) {
    u64 h = 0xCBF29CE484222325ull;
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

// A HUD part still draws from this copy: its sequence keeps pointers into the layout it was given (exe+0x192EB0:
// +0xD8, +0xE0) until the game looks the face up again. Any HUD part, not only the gauges' faces: a stray match only
// keeps a copy longer.
bool CopyDrawn(unsigned slot) {
    const addr lo = reinterpret_cast<addr>(g_scaled[slot]), hi = lo + kScaledBytes;
    const addr hud = At<addr>(GameBase() + kHudSystem);
    if (!hud) return false;
    int step = 0;
    for (addr cur = FirstElement(hud); cur && step < kWalkLimit; cur = NextElement(cur), ++step) {
        const addr p = At<addr>(cur + kElemFaceLayoutOff);
        if (p >= lo && p < hi) return true;
    }
    return false;
}

// A copy of the layout with every part quad scaled (100: as it is), cached by its bytes and percent. A copy is
// written over only when no HUD part draws from it any more (with eight copies taken in turns, a face shown for long
// could be written over by another one: four players' faces and their Drive Forms' come to more than that).
const void* ResizedFaceImage(addr src, int percent) {
    const u32* h = reinterpret_cast<const u32*>(src);
    if (h[0] != kSeqdSignature) return nullptr;
    const u64 total = static_cast<u64>(h[11]) + static_cast<u64>(h[10]) * kAnimGroupBytes;
    const u64 partsEnd = static_cast<u64>(h[5]) + static_cast<u64>(h[4]) * kPartBytes;
    if (total > kScaledBytes || partsEnd > total) return nullptr;
    const u64 hash = LayoutHash(reinterpret_cast<const u8*>(src), static_cast<size_t>(total));
    for (int s = 0; s < kScaledSlots; ++s)
        if (g_scaledUsed[s] && g_scaledHash[s] == hash && g_scaledPercent[s] == percent) return g_scaled[s];
    int slot = -1;
    for (int k = 0; k < kScaledSlots && slot < 0; ++k) {
        const unsigned s = (g_scaledNext + k) % kScaledSlots;
        if (!g_scaledUsed[s] || !CopyDrawn(s)) slot = static_cast<int>(s);
    }
    if (slot < 0) return nullptr;
    g_scaledNext = static_cast<unsigned>(slot) + 1;
    g_scaledUsed[slot] = false;
    u8* out = g_scaled[slot];
    std::memcpy(out, reinterpret_cast<const void*>(src), static_cast<size_t>(total));
    for (u32 k = 0; k < h[4]; ++k) {
        int* q = reinterpret_cast<int*>(out + h[5] + k * kPartBytes);
        for (int c = 0; c < 4; ++c) q[c] = q[c] * percent / 100;
    }
    g_scaledHash[slot] = hash;
    g_scaledPercent[slot] = percent;
    g_scaledUsed[slot] = true;
    return out;
}

bool OurFace(addr actor) {
    return actor == PartyList()[0] || actor == At<addr>(GameBase() + kPlayer);
}

// Swaps in our own (possibly resized) copy of the face layout found at `*layout`.
// A drawn face keeps pointers into the layout it was handed until the game looks it up again, and the file that
// holds it can be reloaded in between (a Drive Form's archive, for example), so with co-op on every face is drawn
// from our copy, even at its natural size.
void DrawFaceFromCopy(addr actor, addr callSite, void** layout) {
    const addr src = reinterpret_cast<addr>(*layout);
    int width = 0, height = 0;
    if (!FaceBox(src, width, height)) return;
    const bool ours = callSite == kFaceCallPlayer || OurFace(actor);
    int percent = 100;
    if (ours) {
        if (width < kNarrowFace) percent = kPlayerFaceWidth * 100 / width;
    } else if (CoopOn()) {
        percent = kSoraFaceHeight * kCopyFaceScalePercent / height;
    }
    const bool coopOn = CoopOn();
    if (percent > 95 && percent < 105) {
        if (!coopOn) return;
        percent = 100;
    }
    const void* copyOfLayout = ResizedFaceImage(src, percent);
    if (copyOfLayout) {
        *layout = const_cast<void*>(copyOfLayout);
        if (percent != 100 && g_faceSwapCount++ < 8)
            LogLine("hud: a %dx%d face drawn at %d%% in the %s ring", width, height, percent,
                ours ? "player's" : "party");
    } else if (g_faceCopyFails++ < 4) {
        LogLine("hud: a %dx%d face's layout couldn't be copied (too big, or every copy still drawn): drawn from its "
            "file", width, height);
    }
}

// Is the layout the lookup found one the game can read? (Faults count as no.) `words` gets h[0..11] when they were
// readable, for the log.
bool FaceLayoutSane(void* layout, u32* words) {
    __try {
        const u32* h = static_cast<const u32*>(layout);
        for (int i = 0; i < 12; ++i) words[i] = h[i];
        return hud_face_guard::FaceLayoutUsable(words);
    } __except (Swallow()) {
        return false;
    }
}

void LogLayoutWords(const char* what, const u32* w) {
    LogLine("hud: face guard: layout words (%s): %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X", what, w[0], w[1],
        w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11]);
}

// Refuses a face lookup (not found); remembered so the gauge is asked again once the actor is released.
u8 RefuseFace(addr actor, const char* why, bool badLayout, const u32* words = nullptr) {
    const bool again = g_refused.Refuse(actor, badLayout);
    ++g_refuseTotal;
    int& notes = badLayout ? g_badLayoutNotes : g_refuseNotes;
    if (notes++ < 20) {
        LogLine("hud: face guard: face of exe+0x%llX refused (%s), %s [refusal %d]", static_cast<unsigned long long>(actor - GameBase()),
            why, again ? "asked again when it is released" : "not asked again", g_refuseTotal);
        if (badLayout && words) LogLayoutWords("refused", words);
    }
    return 0;
}

// Sets the refresh flag again on the gauge showing a released actor (the game clears it before it asks).
void RearmFaces() {
    addr out[hud_face_guard::kMaxRefused];
    const int n = g_refused.Poll([](addr a) { return FormSkinActorPending(a); }, out, hud_face_guard::kMaxRefused);
    for (int k = 0; k < n; ++k) {
        bool done = false;
        const u64* party = PartyList();
        for (int i = 1; i <= 2; ++i)
            if (party[i] == out[k]) { HudFlags()[i] |= kFlagRefresh; done = true; }
        for (Extra& e : g_extra)
            if (e.built && e.actor == out[k]) { e.flagWord |= kFlagRefresh; done = true; }
        LogLine("hud: face guard: face of exe+0x%llX asked again (%s)", static_cast<unsigned long long>(out[k] - GameBase()),
            done ? "flag set" : "no gauge shows it");
    }
}

u8 __fastcall OnFaceLookup(addr actor, void** image, void** layout) {
    if (reinterpret_cast<addr>(_ReturnAddress()) - GameBase() == kFaceCallPlayer && SummonGaugeFace(image, layout)) {
        DrawFaceFromCopy(actor, kFaceCallPlayer, layout);
        return 1;
    }
    // The game's lookup (exe+0x3B57B0) clears both outputs and reads +0x928 of the actor at once, so a null actor crashes
    // (the summon gauge can ask for friend cell 0 after the summon is gone). No face this frame; the callers test the
    // answer (exe+0x180EC5: test al, al) and skip the draw.
    if (!actor) {
        static unsigned nullAsks = 0;
        ++nullAsks;
        if (nullAsks <= 5 || nullAsks % 1000 == 0)
            LogLine("hud: a face was asked for no actor (from exe+0x%llX): no face this frame (%u so far)",
                static_cast<unsigned long long>(reinterpret_cast<addr>(_ReturnAddress()) - GameBase()), nullAsks);
        if (image) *image = nullptr;
        if (layout) *layout = nullptr;
        return 0;
    }
    if (actor && FormSkinActorPending(actor)) return RefuseFace(actor, "its files are moving", false);
    const u8 found = g_origFaceLookup(actor, image, layout);
    if (found && layout && *layout) {
        u32 words[12] = {};
        if (!FaceLayoutSane(*layout, words)) return RefuseFace(actor, "the layout is not a SEQD any more", true, words);
        if (!g_layoutWordsLogged) {
            g_layoutWordsLogged = true;
            LogLayoutWords("first accepted", words);
        }
        g_refused.Clear(actor);
    }
    const addr from = reinterpret_cast<addr>(_ReturnAddress()) - GameBase();
    if (!found || !*layout || (from != kFaceCallFriend && from != kFaceCallPlayer)) return found;
    __try {
        DrawFaceFromCopy(actor, from, layout);
    } __except (Swallow()) {
    }
    return found;
}

// ---------------------------------------------------------------- extra gauges

// Number of HUD elements that belong to `group`.
int GroupParts(int group) {
    const addr hud = At<addr>(GameBase() + kHudSystem);
    if (!hud) return 0;
    int count = 0;
    int step = 0;
    for (addr cur = FirstElement(hud); cur && step < kWalkLimit; cur = NextElement(cur), ++step)
        if (At<int>(cur + kElemGroupOff) == group) ++count;
    return count;
}

// Keeps the extra gauge's parts hiding and pausing the way friend gauge 1's do.
void MirrorHudBitsToCopy(int i) {
    Extra& e = g_extra[i];
    const addr friend1 = At<addr>(GameBase() + kFriendGaugeOne);
    const addr hud = At<addr>(GameBase() + kHudSystem);
    if (!friend1 || !hud) return;
    const u32 bits = At<u32>(friend1 + kElemFlagsOff) & kHudHideBits;
    if (bits == e.hudBits) return;
    int touched = 0;
    int step = 0;
    for (addr cur = FirstElement(hud); cur && step < kWalkLimit; cur = NextElement(cur), ++step) {
        if (At<int>(cur + kElemGroupOff) != ExtraGroup(i)) continue;
        u32& fl = At<u32>(cur + kElemFlagsOff);
        fl = (fl & ~kHudHideBits) | bits;
        ++touched;
    }
    static int logged = 0;
    if (e.hudBits == ~0u || touched == 0 || logged++ < 40)
        LogLine("hud: extra gauge %d: %d touched in group %d, HUD bits 0x%X (from friend gauge 1)", i, touched,
            ExtraGroup(i), bits);
    e.hudBits = bits;
}

// Rewrites the immediate of the set-up call's `mov r9d, imm32`.
bool ApplySetupBaseValue(u32 value) {
    void* where = reinterpret_cast<void*>(GameBase() + kSetupBaseIns + 2);
    DWORD prevProt = 0;
    if (!VirtualProtect(where, 4, PAGE_EXECUTE_READWRITE, &prevProt)) return false;
    *static_cast<volatile u32*>(where) = value;
    DWORD ignore = 0;
    VirtualProtect(where, 4, prevProt, &ignore);
    FlushInstructionCache(GetCurrentProcess(), where, 4);
    return true;
}

void __fastcall ExtraGaugeUpdate(void* gauge);

// Constructs extra gauge `i` inside the game's HUD (the caller guards it with SEH).
void ConstructExtra(int i, Extra& e) {
    const ExtraSpec& spec = kExtraSpec[i];
    if (i >= 2) {
        const int existing = GroupParts(ExtraGroup(i));
        if (existing != 0) {
            static int noted = 0;
            if (noted++ < 5)
                LogLine("hud: extra gauge %d: the HUD already has %d parts in group %d; none this time", i, existing,
                    ExtraGroup(i));
            e.built = false;
            return;
        }
    }
    std::memset(e.gauge, 0, kGaugeBytes);
    reinterpret_cast<GaugeFn>(GameBase() + kFriendCtorFn)(e.gauge);
    void** stockTable = *reinterpret_cast<void***>(e.gauge);
    for (int k = 0; k < 12; ++k) e.vtable[k] = stockTable[k];
    e.vtable[1] = reinterpret_cast<void*>(&ExtraGaugeUpdate);
    *reinterpret_cast<void***>(e.gauge) = e.vtable;
    if (!ApplySetupBaseValue(static_cast<u32>(spec.base))) {
        LogLine("hud: extra gauge %d: the set-up call couldn't be adjusted; none this time", i);
        e.built = false;
        return;
    }
    reinterpret_cast<GaugeSetupFn>(GameBase() + kFriendSetupFn)(e.gauge, 0, spec.index);
    ApplySetupBaseValue(1);
    e.built = true;
    e.hudBits = ~0u;
    const addr base = reinterpret_cast<addr>(e.gauge);
    LogLine("hud: extra gauge %d built (HUD build %d): index %d, group %d, offset (%d, %d)", i, g_hudBuildCount, spec.index,
        At<int>(base + 0x14), At<int>(base + 0x370 + 0x1C0), At<int>(base + 0x370 + 0x1C4));
}

void BuildExtra(int i) {
    Extra& e = g_extra[i];
    __try {
        ConstructExtra(i, e);
    } __except (Swallow()) {
        ApplySetupBaseValue(1);
        e.built = false;
        LogLine("hud: extra gauge %d: building it faulted; none this time", i);
    }
}

void __fastcall ExtraGaugeUpdate(void* gauge) {
    __try {
        for (int i = 0; i < kExtraCount; ++i) {
            Extra& e = g_extra[i];
            if (gauge != static_cast<void*>(e.gauge)) continue;
            MirrorHudBitsToCopy(i);
            const addr want = ExtraWanted(e);
            if (want && FormSkinActorPending(want)) return;
            addr& shown = At<addr>(reinterpret_cast<addr>(gauge) + kGaugeActorOff);
            if (shown != want || e.given != want) {
                shown = want;
                e.flagWord |= kFlagRefresh;
            }
            RefreshGaugeOf(gauge, g_origGaugeUpdate ? g_origGaugeUpdate
                                                    : reinterpret_cast<GaugeFn>(GameBase() + kGaugeUpdateFn));
            return;
        }
    } __except (Swallow()) {
    }
}

addr __fastcall OnListGet(int index) {
    for (int i = 0; i < kExtraCount; ++i)
        if (index == ExtraList(i) && g_extra[i].built) return g_extra[i].given = ExtraWanted(g_extra[i]);
    return g_origListGet(index);
}

u8 __fastcall OnFlagTest(int index, int bit) {
    for (int i = 0; i < kExtraCount; ++i)
        if (index == ExtraFlags(i) && g_extra[i].built && bit >= 0 && bit < 32)
            return static_cast<u8>((g_extra[i].flagWord >> bit) & 1);
    return g_origFlagTest(index, bit);
}

void __fastcall OnFlagClear(int index, int bit) {
    for (int i = 0; i < kExtraCount; ++i)
        if (index == ExtraFlags(i) && g_extra[i].built && bit >= 0 && bit < 32) {
            g_extra[i].flagWord &= ~(1u << bit);
            return;
        }
    g_origFlagClear(index, bit);
}

void DestroyGauge(Extra& e) {
    __try {
        reinterpret_cast<GaugeDtorFn>(e.vtable[3])(e.gauge, 0);
    } __except (Swallow()) {
    }
}

void __fastcall OnHudTeardown() {
    ++g_hudDropCount;
    g_hudAlive = false;  // the rings die with the HUD; the next build starts at the game's size
    g_ringsScaled = false;
    for (int i = 0; i < kExtraCount; ++i) {
        Extra& e = g_extra[i];
        const bool wasBuilt = e.built;
        e.built = false;
        if (wasBuilt) DestroyGauge(e);
        e.actor = e.given = 0;
    }
    const int count = g_hudDropCount;
    if (count <= 20) LogLine("hud: the game takes its HUD down (%d)", count);
    WatchBarHudGone();
    NameTagBarsHudGone();
    PressFlashHudGone();
    g_origHudTeardown();
}

void __fastcall OnHudInit() {
    g_realHudBuild();
    ++g_hudBuildCount;
    __try {  // the layout's slot step, from the game's own function the ring set-up multiplies by its index
        const addr ring0 = At<addr>(GameBase() + kFriendGaugeZero);
        if (ring0 && SameBytes(kSlotStepFn, kBytesSlotStep, sizeof kBytesSlotStep)) {
            using StepFn = int(__fastcall*)(addr);
            const int y = reinterpret_cast<StepFn>(GameBase() + kSlotStepFn)(ring0 + kGaugeBaseAnimOff);
            if (y != 0 && y > -200 && y < 200 && y != g_slotStep) {
                LogLine("hud: party ring slot step %d (was %d)", y, g_slotStep);
                g_slotStep = y;
            }
        }
    } __except (Swallow()) {
    }
    g_ringsScaled = false;  // new rings, at the game's own size
    g_hudAlive = true;
    // The game reuses actor addresses from one room load to the next, so the old copy's HP / downed face would be taken
    // for what the new rings show (and RetireStalePrimary returns early for the same address); start them fresh
    g_primaryCopy = 0;
    g_hpShowFrames = 0;
    g_peerHpValue = g_peerDownedState = -1;
    for (Extra& e : g_extra) {
        e.built = false;
        e.actor = e.given = 0;
        e.flagWord = 0;
    }
    if (g_hudBuildCount <= 20)
        LogLine("hud: the game built its HUD (%d)%s", g_hudBuildCount, CoopOn() ? "" : ", co-op off: no extra gauges");
    if (!CoopOn()) return;
    BuildExtra(0);
    for (unsigned k = 0; k < PartyPlayersExtraCount() && static_cast<int>(k) + 1 < kExtraCount; ++k)
        BuildExtra(static_cast<int>(k) + 1);
    WatchBarHudBuilt();
    NameTagBarsHudBuilt();
    PressFlashHudBuilt();
}

// Keeps shown extra gauges contiguous from the first one.
// Every copy reaches the lowest free built gauge in one frame, past any gauge that didn't build.
void PackExtraGauges() {
    static int logged = 0;
    for (int pass = 0; pass < kExtraCount; ++pass) {
        bool moved = false;
        for (int lo = 0; lo < kExtraCount; ++lo) {
            Extra& low = g_extra[lo];
            if (!low.built || low.actor != 0) continue;
            for (int hi = lo + 1; hi < kExtraCount; ++hi) {
                Extra& high = g_extra[hi];
                if (!high.built || high.actor == 0) continue;
                low.actor = high.actor;
                low.flagWord |= kFlagRefresh | kHpChangedBit;
                high.actor = 0;
                high.flagWord |= kFlagRefresh;
                moved = true;
                if (logged++ < 5) LogLine("hud: extra gauge %d's copy moved down into extra gauge %d (no gap)", hi, lo);
                break;
            }
        }
        if (!moved) return;
    }
}

// ---------------------------------------------------------------- placing copies

// Lets go of the primary copy's old placement once the puppet's actor is gone or different.
void RetireStalePrimary(const u64* party, addr copy) {
    if (g_primaryCopy == 0 || copy == g_primaryCopy) return;
    for (int entry = 1; entry <= 2; ++entry) {
        if (party[entry] != g_primaryCopy) continue;
        g_gameHudClearFn(entry);
        LogLine("hud: Sora copy taken out of the party list (entry %d)", entry);
    }
    if (g_extra[0].actor == g_primaryCopy) g_extra[0].actor = 0;
    g_primaryCopy = 0;
    g_hpShowFrames = 0;
    g_peerHpValue = g_peerDownedState = -1;
}

const char* NotReadyReason(addr copy, bool hudUp) {
    if (!copy) return "no copy";
    if (!hudUp) return "the HUD isn't up in this room";
    return HasStatBlock(copy) ? "its player isn't in the party" : "the copy has no stat block";
}

// Puts the primary copy into a free game entry, or into the first extra gauge when both entries are taken.
void PlacePrimaryCopy(u64* party, addr copy, bool inThird) {
    Extra& third = g_extra[0];
    PeerPose latest;
    if (g_primaryCopy == copy && !inThird && g_readdNotes++ < 5)
        LogLine("hud: the game replaced the Sora copy in the party list; adding it again");
    g_primaryCopy = 0;

    const int slot = FreeGameEntry(party);
    if (slot > 0) {
        if (third.actor == copy) third.actor = 0;
        g_gameHudSetFn(slot, copy);
        g_primaryCopy = copy;
        g_roomWarned = false;
        LogLine("hud: Sora copy (actor exe+0x%llX) %s the party list, entry %d",
            static_cast<unsigned long long>(copy - GameBase()),
            inThird ? "moved from the third gauge into" : "added to", slot);
        return;
    }
    if (third.built) {
        if (!inThird)
            LogLine("hud: both friend gauges taken: the Sora copy (actor exe+0x%llX) shown in the third gauge",
                static_cast<unsigned long long>(copy - GameBase()));
        third.actor = copy;
        g_primaryCopy = copy;
        g_roomWarned = false;
        if (g_hpBarEnabled && NetLinkPeerNow(latest))
            third.flagWord |= PeerNews(latest, g_peerHpValue, g_peerDownedState);
        return;
    }
    if (!g_roomWarned) {
        LogLine("hud: no empty party list entry for the Sora copy");
        g_roomWarned = true;
    }
}

// The copy is not placeable: if it sat in the first extra gauge, take it out.
void ReleaseThirdGauge(addr copy, bool hudUp) {
    Extra& third = g_extra[0];
    if (third.actor == 0 || third.actor != g_primaryCopy) return;
    LogLine("hud: Sora copy taken out of the third gauge: %s", NotReadyReason(copy, hudUp));
    third.actor = 0;
    g_primaryCopy = 0;
}

// The copy already holds game entry `entry`: just keep the bookkeeping and the HP refresh current.
void KeepPrimaryInEntry(addr copy, int entry) {
    PeerPose latest;
    g_primaryCopy = copy;
    if (g_extra[0].actor == copy) g_extra[0].actor = 0;
    if (g_hpBarEnabled && NetLinkPeerNow(latest))
        HudFlags()[entry] |= PeerNews(latest, g_peerHpValue, g_peerDownedState);
}

void PrimaryCopyBody() {
    const addr copy = ProxyCloneActor();
    u64* party = PartyList();
    RetireStalePrimary(party, copy);

    const bool hudUp = party[0] != 0;
    const bool ready = copy != 0 && hudUp && HasStatBlock(copy) && PlayerHere(PartyPlayersCanonicalPeer());
    const int heldAt = copy ? EntryHolding(party, copy) : -1;
    Extra& third = g_extra[0];

    if (heldAt > 0 && !ready) {
        g_gameHudClearFn(heldAt);
        LogLine("hud: Sora copy taken out of the party list (entry %d): %s", heldAt, NotReadyReason(copy, hudUp));
        g_primaryCopy = 0;
    }

    if (!ready) {
        ReleaseThirdGauge(copy, hudUp);
    } else if (heldAt > 0) {
        KeepPrimaryInEntry(copy, heldAt);
    } else {
        const bool inThird = third.built && third.actor == copy;
        // While its files are moving the copy is placed on a later frame.
        if (!FormSkinActorPending(copy)) PlacePrimaryCopy(party, copy, inThird);
    }
    TraceListChanges(copy);
}

void PrimaryCopyFrame() {
    RearmFaces();
    __try {
        PrimaryCopyBody();
    } __except (Swallow()) {
    }
}

void MoreCopyBody(int n) {
    const int peerId = PartyPlayersExtraPeer(static_cast<unsigned>(n));
    addr copy = peerId >= 0 ? PartyPlayerForPeer(static_cast<unsigned>(peerId)) : 0;
    // Never show one actor twice: skip a copy the primary slot or any other "more" slot already has.
    if (copy == g_primaryCopy) copy = 0;
    for (int m = 0; m < kMoreCopies; ++m)
        if (m != n && copy == g_listedMore[m]) copy = 0;

    u64* party = PartyList();
    const bool hudUp = party[0] != 0;
    const bool ready = copy != 0 && hudUp && HasStatBlock(copy) && PlayerHere(peerId);
    addr& listed = g_listedMore[n];

    if (listed != 0 && (!ready || copy != listed)) {
        for (int i = 1; i <= 2; ++i)
            if (party[i] == listed) {
                g_gameHudClearFn(i);
                LogLine("hud: player %d's copy taken out of the party list (entry %d)", peerId + 1, i);
            }
        for (Extra& e : g_extra)
            if (e.actor == listed) e.actor = 0;
        listed = 0;
        g_peerHpMore[n] = -1;
        g_peerDownedMore[n] = -1;
    }
    if (!ready) return;

    int at = EntryHolding(party, copy);
    int ex = -1;
    for (int i = 0; i < kExtraCount; ++i)
        if (g_extra[i].built && g_extra[i].actor == copy) ex = i;

    // While its files are moving the copy is placed on a later frame (the gauge would ask for its face at once).
    if (at < 0 && FormSkinActorPending(copy)) return;

    if (at < 0 && ex >= 0) {
        const int entry = FreeGameEntry(party);
        if (entry > 0) {
            g_extra[ex].actor = 0;
            g_extra[ex].flagWord |= kFlagRefresh;
            g_gameHudSetFn(entry, copy);
            at = entry;
            ex = -1;
            LogLine("hud: player %d's copy moved from extra gauge into the party list, entry %d", peerId + 1, entry);
        }
    }

    if (at < 0 && ex < 0) {
        const int entry = FreeGameEntry(party);
        if (entry > 0) {
            g_gameHudSetFn(entry, copy);
            at = entry;
            LogLine("hud: player %d's copy (actor exe+0x%llX) added to the party list, entry %d", peerId + 1,
                static_cast<unsigned long long>(copy - GameBase()), entry);
        } else {
            for (int i = 0; i < kExtraCount; ++i)
                if (g_extra[i].built && g_extra[i].actor == 0) {
                    ex = i;
                    break;
                }
            if (ex >= 0) {
                g_extra[ex].actor = copy;
                LogLine("hud: player %d's copy (actor exe+0x%llX) shown in extra gauge %d", peerId + 1,
                    static_cast<unsigned long long>(copy - GameBase()), ex);
            }
        }
    }
    if (at < 0 && ex < 0) {
        static bool noGauge[kMoreCopies] = {};  // an extra gauge that failed to build leaves its player without a ring
        if (!noGauge[n]) {
            noGauge[n] = true;
            LogLine("hud: player %d's copy has no party ring: every game entry and extra gauge is taken or didn't build",
                peerId + 1);
        }
        return;
    }

    listed = copy;
    PeerPose peer;
    if (g_hpBarEnabled && NetLinkPlayerNow(static_cast<unsigned>(peerId), peer)) {
        const u32 news = PeerNews(peer, g_peerHpMore[n], g_peerDownedMore[n]);
        if (at > 0) HudFlags()[at] |= news;
        else g_extra[ex].flagWord |= news;
    }
}

void MoreCopyFrame(int n) {
    if (!PartyPlayersEnabled() || n >= kMoreCopies) return;
    __try {
        MoreCopyBody(n);
    } __except (Swallow()) {
    }
}

// ---------------------------------------------------------------- ring sizes

// With four players the party rings (three Sora copies, Goofy, Donald) would cover half the map:
// every party ring is drawn smaller, and the slots close up by as much. The bottom ring's centre moves down by half
// of what a ring lost, so the stack keeps its place on top of our own gauge.
// slotOverride >= 0: our extra gauges, whose slot follows what is shown below them (they have no slide of their own).
void SizeRing(addr ring, int percent, int slotOverride = -1) {
    const float scale = percent / 100.0f;
    for (size_t off : kGaugeSpriteOffs) At<float>(ring + off + kSpriteScaleOff) = scale;
    const int index = At<int>(ring + kGaugeIndexOff);
    if (index < 0 || index > 8) return;
    const int slot = slotOverride >= 0 ? slotOverride : (index == 1 && At<u8>(ring + kGaugeSlidOff)) ? 0 : index;
    const int down = percent < 100 ? -g_slotStep * (100 - percent) / 200 : 0;
    At<int>(ring + kGaugeBaseSpriteOff + kSpriteOffsetYOff) = g_slotStep * slot * percent / 100 + down;
}

// The slot of extra gauge i: right above the game's rings that show someone, and the extras below it that do.
int ExtraSlot(int i) {
    const u64* party = PartyList();
    int slot = (party[1] != 0) + (party[2] != 0);
    for (int j = 0; j < i; ++j)
        if (g_extra[j].built && ExtraWanted(g_extra[j])) ++slot;
    return slot;
}

// Ring 1 shows entry 2 and slides into slot 0 while entry 1 is empty (see kGaugeLatchOff). When its slide state stays
// wrong for a quarter second, ring 0's latch is set so the game runs its own slide (with its own animation).
void KeepRingOneSlid() {
    static int wrongFrames = 0;
    static unsigned rearms = 0;
    const addr ring0 = At<addr>(GameBase() + kFriendGaugeZero);
    const addr ring1 = At<addr>(GameBase() + kFriendGaugeOne);
    if (!ring0 || !ring1 || !At<addr>(ring1 + kGaugeActorOff)) {
        wrongFrames = 0;
        return;
    }
    const u64* party = PartyList();
    const bool want = party[1] == 0 && party[2] != 0;
    const bool slid = At<u8>(ring1 + kGaugeSlidOff) != 0;
    if (slid == want || At<u8>(ring0 + kGaugeLatchOff)) {
        wrongFrames = 0;
        return;
    }
    if (++wrongFrames < 15) return;
    wrongFrames = 0;
    At<u8>(ring0 + kGaugeLatchOff) = 1;
    if (rearms++ < 20)
        LogLine("hud: party ring 1 was %s with entry 1 %s: its slide is run again (no gap)", slid ? "slid down" : "one slot up",
            want ? "empty" : "taken");
}

// One line each time what the rings show changes (a stuck ring is visible in the log).
void LogRingLayout() {
    static u64 last = ~0ull;
    static unsigned lines = 0;
    const u64* party = PartyList();
    const addr ring1 = At<addr>(GameBase() + kFriendGaugeOne);
    u64 sig = (party[1] != 0) | ((party[2] != 0) << 1) | (ring1 ? static_cast<u64>(At<u8>(ring1 + kGaugeSlidOff) != 0) << 2 : 0);
    for (int i = 0; i < kExtraCount; ++i) sig |= static_cast<u64>(g_extra[i].built && ExtraWanted(g_extra[i])) << (3 + i);
    if (sig == last || lines >= 60) return;
    last = sig;
    ++lines;
    char extras[kExtraCount + 1];
    for (int i = 0; i < kExtraCount; ++i) extras[i] = static_cast<char>('0' + ((sig >> (3 + i)) & 1));
    extras[kExtraCount] = 0;
    LogLine("hud: rings: entry 1 %s, entry 2 %s, ring 1 %s, extras %s", party[1] ? "shown" : "empty",
        party[2] ? "shown" : "empty", (sig & 4) ? "slid down" : "in its slot", extras);
}

// See hud_ring::CentreIntoPlace. Only animations that neither turn nor grow: their centre does nothing else.
void SteadyWarning(addr ring) {
    constexpr int kWarning = 0x43;
    constexpr size_t kAnims = 0xD8, kGroups = 0xE0, kAnimBytes = 0x90, kPlace = 0x10, kTurns = 0x30, kGrows = 0x48;
    const addr player = ring + kGaugeBaseAnimOff, anims = At<addr>(player + kAnims), groups = At<addr>(player + kGroups);
    if (!anims || !groups) return;
    const addr group = groups + kWarning * kAnimGroupBytes;
    const int first = At<std::uint16_t>(group), count = At<std::uint16_t>(group + 2);
    if (count > 16) return;
    for (int i = first; i < first + count; ++i) {
        const addr a = anims + i * kAnimBytes;
        bool plain = true;
        for (int k = 0; k < 6; ++k) plain = plain && At<float>(a + kTurns + 4 * k) == 0.0f && At<float>(a + kGrows + 4 * k) == 1.0f;
        auto& place = At<hud_ring::Place>(a + kPlace);
        if (plain && hud_ring::CentreIntoPlace(place) && i == first + count - 1) LogLine("hud: the low-HP ring's place is made safe for smaller rings");
    }
}

int RingPercentWanted() {
    // The players in the party now, not its size (a party of five with two players keeps the game's ring size).
    unsigned players = NetLinkPlayerCount();
    if (PartyPlayersEnabled()) {
        players = 1;
        for (unsigned id = 0; id < kPartyPlayerCount; ++id)
            if (PartyPlayerHere(id)) ++players;
    }
    if (!CoopOn() || !g_hudAlive || PartyList()[0] == 0) return 100;
    if (players >= 6) return g_ringWanted6;
    if (players == 5) return g_ringWanted5;
    if (players == 4) return g_ringWanted4;
    return 100;
}

void SizeRingsFrame() {
    __try {
        if (!g_hudAlive) {  // no rings to write to
            g_ringsScaled = false;
            return;
        }
        if (const addr ring = At<addr>(GameBase() + kFriendGaugeZero)) SteadyWarning(ring);
        const int want = RingPercentWanted();
        if (want >= 100 && !g_ringsScaled) {
            // the game's size: its own rings are its; ours still follow what is shown below them
            for (int i = 0; i < kExtraCount; ++i)
                if (g_extra[i].built) SizeRing(reinterpret_cast<addr>(g_extra[i].gauge), 100, ExtraSlot(i));
            return;
        }
        const int percent = want >= 100 ? 100 : want;
        if (percent < 100) g_ringsScaled = true;  // before the writes: a fault midway still gets them put back
        const addr rings[2] = {At<addr>(GameBase() + kFriendGaugeZero), At<addr>(GameBase() + kFriendGaugeOne)};
        for (addr ring : rings)
            if (ring) SizeRing(ring, percent);
        for (int i = 0; i < kExtraCount; ++i)
            if (g_extra[i].built) SizeRing(reinterpret_cast<addr>(g_extra[i].gauge), percent, ExtraSlot(i));
        if (percent != g_ringPercent)
            LogLine("hud: party rings drawn at %d%% (%u players)", percent, NetLinkPlayerCount());
        g_ringPercent = percent;
        g_ringsScaled = percent < 100;
    } __except (Swallow()) {
    }
}

}  // namespace

// Co-op went off with the rings still small (PartyRingsFrame runs only while co-op is on): put them back.
void PartyRingsOffFrame() {
    if (g_ringsScaled) SizeRingsFrame();
}

namespace {

// ---------------------------------------------------------------- install

void InitThirdPlayerHud() {
    struct Need { addr rva; const u8* bytes; size_t n; };
    const Need needs[] = {{kFriendCtorFn, kBytesFriendCtor, sizeof kBytesFriendCtor},
                          {kFriendSetupFn, kBytesFriendSetup, sizeof kBytesFriendSetup},
                          {kSetupBaseIns, kBytesSetupBase, sizeof kBytesSetupBase},
                          {kDecodeHandleFn, kBytesDecode, sizeof kBytesDecode}};
    for (const Need& need : needs)
        if (!SameBytes(need.rva, need.bytes, need.n)) {
            LogLine("hud: third gauge: exe+0x%llX doesn't match this build; no third gauge",
                static_cast<unsigned long long>(need.rva));
            return;
        }
    const bool ok =
        InstallHookAlways(kListGetFn, kBytesListGet, sizeof kBytesListGet, reinterpret_cast<void*>(&OnListGet),
                           reinterpret_cast<void**>(&g_origListGet), "HUD party list getter (third gauge)") &&
        InstallHookAlways(kFlagTestFn, kBytesFlagTest, sizeof kBytesFlagTest, reinterpret_cast<void*>(&OnFlagTest),
                           reinterpret_cast<void**>(&g_origFlagTest), "HUD party flag test (third gauge)") &&
        InstallHookAlways(kFlagClearFn, kBytesFlagClear, sizeof kBytesFlagClear,
                           reinterpret_cast<void*>(&OnFlagClear), reinterpret_cast<void**>(&g_origFlagClear),
                           "HUD party flag clear (third gauge)") &&
        InstallHookAlways(kHudTeardownFn, kBytesHudTeardown, sizeof kBytesHudTeardown,
                           reinterpret_cast<void*>(&OnHudTeardown), reinterpret_cast<void**>(&g_origHudTeardown),
                           "HUD teardown (third gauge)") &&
        InstallHookAlways(kHudInitFn, kBytesHudInit, sizeof kBytesHudInit, reinterpret_cast<void*>(&OnHudInit),
                           reinterpret_cast<void**>(&g_realHudBuild), "HUD build (third gauge)");
    LogLine("hud: third party gauge %s",
        ok ? "on (shows the Sora copy when both friend gauges are taken)" : "off: a hook failed");
}

}  // namespace

bool HudListHas(std::uintptr_t part) {
    __try {
        const addr hud = At<addr>(GameBase() + kHudSystem);
        int step = 0;
        for (addr cur = hud ? FirstElement(hud) : 0; cur && step < kWalkLimit; cur = NextElement(cur), ++step)
            if (cur == part) return true;
        return step >= kWalkLimit;  // a list we can't see the end of: better not
    } __except (Swallow()) {
        return true;
    }
}

namespace {
// A part's draw task (+0x18), which stands in the frame's list by its layer (+0x64, exe+0x14F770).
constexpr addr kPartTask = 0x18, kTaskLayer = 0x64, kPartFlags = 0x10;
constexpr u32 kPartHidden = 0x40;  // not drawn; 0x10 only stops what hangs on another part from following it
int LayerOf(addr part) {
    const addr task = At<addr>(part + kPartTask);
    return task ? At<int>(task + kTaskLayer) : -1;
}
}  // namespace

int HudListHideAfter(std::uintptr_t part, int first, int last) {
    int found = 0;
    bool after = false;  // new parts stand at the list's end
    __try {
        const addr hud = At<addr>(GameBase() + kHudSystem);
        int step = 0;
        for (addr cur = hud ? FirstElement(hud) : 0; cur && step < kWalkLimit; cur = NextElement(cur), ++step) {
            if (!after) {
                after = cur == part;
                continue;
            }
            const int layer = LayerOf(cur);
            if (layer < first || layer > last) continue;
            *reinterpret_cast<u32*>(cur + kPartFlags) |= kPartHidden;
            ++found;
        }
    } __except (Swallow()) {
    }
    return found;
}

std::uintptr_t HudListNow() { return At<addr>(GameBase() + kHudSystem); }

void HudListHideAllBut(std::uintptr_t list, int first, int last, const HudBlock* keep, int blocks, std::vector<std::uintptr_t>& hidden) {
    __try {
        int step = 0;
        for (addr cur = list ? FirstElement(list) : 0; cur && step < kWalkLimit; cur = NextElement(cur), ++step) {
            u32& flags = *reinterpret_cast<u32*>(cur + kPartFlags);
            if (flags & kPartHidden) continue;
            const int layer = LayerOf(cur);
            if (layer < first || layer > last) continue;
            bool kept = false;
            for (int i = 0; i < blocks; ++i) kept = kept || (cur >= keep[i].from && cur < keep[i].to);
            if (kept) continue;
            flags |= kPartHidden;
            hidden.push_back(cur);
        }
    } __except (Swallow()) {
    }
}

void HudListShow(std::uintptr_t list, std::vector<std::uintptr_t>& hidden) {
    __try {
        int step = 0;
        for (addr cur = list && !hidden.empty() ? FirstElement(list) : 0; cur && step < kWalkLimit; cur = NextElement(cur), ++step)
            for (const std::uintptr_t part : hidden)
                if (part == cur) *reinterpret_cast<u32*>(cur + kPartFlags) &= ~kPartHidden;
    } __except (Swallow()) {
    }
    hidden.clear();
}

void HudListLog(const char* what) {
    __try {
        const addr hud = At<addr>(GameBase() + kHudSystem);
        int step = 0;
        for (addr cur = hud ? FirstElement(hud) : 0; cur && step < 200; cur = NextElement(cur), ++step)
            LogLine("2D scene (%s): part %d: layer 0x%X, class exe+0x%llX, flags 0x%X", what, step, LayerOf(cur),
                static_cast<unsigned long long>(At<addr>(cur) - GameBase()), At<u32>(cur + kPartFlags));
    } __except (Swallow()) {
    }
}

void PartyRingsInit() {
    for (int n = 0; n < kMoreCopies; ++n) g_peerHpMore[n] = g_peerDownedMore[n] = -1;
    InstallHook(kPlayerGaugeUpdateFn, kBytesPlayerGauge, sizeof kBytesPlayerGauge,
                 reinterpret_cast<void*>(&OnPlayerGaugeUpdate), reinterpret_cast<void**>(&g_realPlayerGauge),
                 "our gauge update (KO face, no low-HP beep while down)");

    // In co-op every face is drawn from our copy of its layout (OnFaceLookup).
    InstallHookAlways(kFaceLookupFn, kBytesFaceLookup, sizeof kBytesFaceLookup,
                       reinterpret_cast<void*>(&OnFaceLookup), reinterpret_cast<void**>(&g_origFaceLookup),
                       "face picture lookup (each face at its ring's size, from our copy of its layout)");

    if (!SameBytes(kHudSet, kBytesHudSet, sizeof kBytesHudSet) ||
        !SameBytes(kHudClearFn, kBytesHudClear, sizeof kBytesHudClear)) {
        LogLine("hud: party list functions don't match this build; the copy gets no widget");
        return;
    }
    g_gameHudSetFn = reinterpret_cast<HudSetFn>(GameBase() + kHudSet);
    g_gameHudClearFn = reinterpret_cast<HudClearFn>(GameBase() + kHudClearFn);
    g_partyHudEnabled = true;

    g_hpBarEnabled = InstallHook(kGaugeUpdateFn, kBytesGaugeUpdate, sizeof kBytesGaugeUpdate,
                                  reinterpret_cast<void*>(&OnGaugeUpdate), reinterpret_cast<void**>(&g_origGaugeUpdate),
                                  "party widget update (copy shows the peer's HP)");
    LogLine("hud: the Sora copy gets a party widget%s", g_hpBarEnabled ? " with the peer's HP" : " (our own HP: hook failed)");
    InitThirdPlayerHud();
}

void PartyRingsFrame() {
    if (!g_partyHudEnabled) return;
    PrimaryCopyFrame();
    for (int n = 0; n < kMoreCopies; ++n) MoreCopyFrame(n);
    PackExtraGauges();
    __try {
        if (CoopOn() && g_hudAlive && PartyList()[0] != 0) {
            KeepRingOneSlid();
            LogRingLayout();
        }
    } __except (Swallow()) {
    }
    SizeRingsFrame();
}

}  // namespace kh2coop
