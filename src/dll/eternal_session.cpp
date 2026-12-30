// Eternal Session with the other player: with a Sora and a Riku in the party, either one's use of it starts it for both.
//
// The game's Limit page (exe+0x3E7B30) adds a row of the Limit table (*(exe+0x2AE5690), 0x40-byte rows: +1..+3 the
// partners' characters, +0x28 the command, +0x2A the ability that teaches it) when exe+0x3E81A0(row) says the
// partners are here: each one's actor by exe+0x3D5C70(character) (our player, then the two party slots). Riku's row
// (16, "riku.bar", character 13, command 0x239 Session) has no Riku in a normal party, so it never shows. The Limit
// start (exe+0x3D8B40 -> exe+0x3D7FA0) finds its partner by exe+0x3C3280(character) (the party slots only).
// Here, in co-op, when nothing answers for character 13 and another player's copy in our game is Riku (his body
// look, object 0x819), both lookups answer with that copy: Session is on the Limit page and the copy is its partner.
// The build and the two ends write the partners' +0xDD4 flag, which on the copy (a player) is its menu pointer's top:
// kept. The Limit's own Riku motions play on the copy (body_motion.cpp lets a Limit partner's motions through).
// The Riku player's game: there the lookups for Riku answer with our own Riku (the body look) while another
// player (a Sora) is here, so the game's Limit manager (exe+0x3D8830 -> exe+0x3E7650) loads riku.bar like any Limit
// file and Session is on his Limit page too. His pick of it doesn't start a Limit in his game: it asks the Sora
// player's game ("KH2e" start), which starts it with its own Sora. While that Session runs the Sora game sends its copy
// of him (place, facing) every frame ("KH2e" state); his game puts his own Riku there, and the Limit's motions on the
// copy reach his own Riku through motion_mirror.cpp (its target "you").

#include "eternal_session.hpp"

#include <windows.h>
#include <intrin.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "avatar_link.hpp"
#include "character_catalog.hpp"
#include "character_skin.hpp"
#include "common.hpp"
#include "follow.hpp"
#include "heap_guard.hpp"
#include "limit_sync.hpp"
#include "party_players.hpp"
#include "puppet.hpp"
#include "packet_checks.hpp"
#include "sender_rules.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

constexpr int kRiku = 13;
constexpr std::uintptr_t kPartyFind = 0x3C3280;  // (character) -> the party slot's actor
constexpr std::uint8_t kPartyFindBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10};
constexpr std::uintptr_t kAnyFind = 0x3D5C70;  // (character) -> our player's or a party slot's actor
constexpr std::uint8_t kAnyFindBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57};
constexpr std::uintptr_t kRowReady = 0x3E81A0;  // (limit row) -> its partners are here and it is learned
constexpr std::uint8_t kRowReadyBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57};
constexpr std::uintptr_t kRowOf = 0x3E7800;  // (command) -> its Limit row (+8), when it is ready
constexpr std::uint8_t kRowOfBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10};
constexpr std::uintptr_t kLimitTable = 0x2AE5690;  // the Limit table ("limt": count +4, 0x40-byte rows from +8)
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;        // u8: the world we are in (the row's +0x2C world, 0 = any)
// The Limit's build and its two ends set and clear its partners' +0xDD4 byte (a party member's "in a Limit" flag). The
// Riku copy is a player: +0xDD0 is its command menu pointer (exe+0x2A10620), whose fifth byte that is; the build's 1
// makes it 0x7F01.. and the next frame crashes (exe+0x3A9113). The byte is kept around the three.
constexpr std::uintptr_t kLimitBuild = 0x3D7FA0;  // (limit, row, user, float) -> limit
constexpr std::uint8_t kLimitBuildBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18};
constexpr std::uintptr_t kLimitEndA = 0x3D8240;   // (limit)
constexpr std::uint8_t kLimitEndABytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57};
constexpr std::uintptr_t kLimitEndB = 0x3D83E0;   // (limit, int)
constexpr std::uint8_t kLimitEndBBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10};
constexpr std::uintptr_t kPartnerFlag = 0xDD4;
constexpr std::uintptr_t kCurrentLimit = ::kh2coop::offsets::kCurrentLimit;  // the running Limit, 0 = none
constexpr std::uintptr_t kHandleToActor = 0x4AD270;  // (handle) -> object
constexpr std::uintptr_t kCharType = 0x3B5B20;  // (actor) -> character
constexpr std::uintptr_t kLive = 0x3BA720;      // (actor) -> in the actor list and not going
constexpr std::uintptr_t kPlayer = ::kh2coop::offsets::kPlayer;   // our player (exe+0x3E81AF reads it)
constexpr std::uintptr_t kObjectId = 0x914;     // actor: its object id
constexpr std::uint32_t kRikuObject = 0x819;    // P_EH000, Riku
constexpr std::uint16_t kSession = 0x239;
constexpr std::uintptr_t kLimitFiles = 0x3E7C80;  // (command): loads that Limit's files (group 5000)
// Sora Riku (Riku's look on Sora's skeleton, P_CX400): Session's Riku motions are made for Riku's own skeleton. The
// converted copy (tools/riku_session: each Riku motion retargeted onto Sora's skeleton) is loaded beside riku.bar and
// its motions play on him instead (motion_mirror.cpp's Limit-motion call asks EternalSessionBarFor).
constexpr const char* kSoraRikuFile = "limit/us/riku_cx.bar";
constexpr std::uint64_t kSoraRikuBytes = 1958ull << 10;  // 0x1E9800 its size in the file heap
constexpr const char* kRikuFile = "limit/us/riku.bar";
// Session's own files in the file heap: riku.bar 1280 KB + P_EH010's .mdlx 72 KB,
// .a.us 86 KB, .mset 110 KB (decimal KB).
constexpr std::uintptr_t kForm = ::kh2coop::offsets::kForm;  // our Drive Form worn: 0 none, 1 Valor, ... (form_look.cpp reads it too)
constexpr std::uint64_t kSessionBytes = (1280ull + 72ull + 86ull + 110ull) << 10;
constexpr std::uintptr_t kLoadFile = 0x39DF10;    // (path, group, flags, 0): the game's file load
constexpr std::uintptr_t kResHead = 0x29F33C8;    // the loaded-file list: +1 state (3 = in), +4 name, +0x58 data
constexpr std::uintptr_t kLimitStart = 0x3D8B40;  // (command, user)
constexpr std::uint8_t kLimitStartBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10};
constexpr std::uintptr_t kListHead = ::kh2coop::offsets::kListHead;   // our player's actor
constexpr std::uintptr_t kActorPos = 0x670, kActorAngle = 0x68C;
constexpr std::uintptr_t kStats = 0x2A23598;      // our Sora's stat block: +0x180 MP, +0x1C0 MP recharge (f32)
constexpr std::uint32_t kMagic = 0x6532484B;      // "KH2e"
constexpr std::uint16_t kVersion = 3;  // v3: from / to player ids (three or four players)
constexpr std::uint8_t kAnyone = 0xFF;
constexpr std::uint8_t kTypeState = 1, kTypeStart = 2, kTypeDarkCannon = 3;
// Session's script offers its commands into the user's menu every frame (trap_command_override, exe+0x430010 ->
// exe+0x3B2850(menu, slot, command, target info, arg, priority 100)): Last Saber 0x23A in slot 0, Dark Cannon 0x23B in
// slot 1 (the triangle's), 0x249 in slot 2. Dark Cannon is the Riku player's: the Sora
// game keeps it out of its menu and tells his game, which offers it in his; his press there comes back ("KH2e" Dark
// Cannon) and the Sora game carries it out: the offer let into its own menu again and the triangle pressed.
constexpr std::uintptr_t kSlotSet = 0x3B2850;
constexpr std::uint8_t kSlotSetBytes[] = {0x48, 0x89, 0x6C, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x30};
constexpr std::uint32_t kDarkCannon = 0x23B, kDarkSlot = 1;
constexpr std::uintptr_t kInfoInit = 0x3BDA50, kInfoSet = 0x3BEE60;  // target info: (info), (info, actor, 0)
constexpr std::uintptr_t kPlayerPtr = ::kh2coop::offsets::kPlayer;  // the player whose menu (+0xDD0) the script offers into
constexpr std::uint16_t kTriangle = 0x1000;       // PS2 layout (PadInject)
constexpr std::uint32_t kOfferMs = 150, kPressMs = 600;
constexpr std::uintptr_t kInput = 0x79CF00;  // the game's input: raw pad records of 0x44 bytes from +0x18, 8 of them
constexpr std::uint32_t kStateFreshMs = 700;

using PFN_Find = std::uintptr_t(__fastcall*)(int);
using PFN_RowReady = std::uint8_t(__fastcall*)(const std::uint8_t*);
using PFN_RowOf = const std::uint8_t*(__fastcall*)(std::uint32_t);
using PFN_CharType = int(__fastcall*)(std::uintptr_t);
using PFN_Live = std::uint8_t(__fastcall*)(std::uintptr_t);

PFN_Find g_partyFind = nullptr, g_anyFind = nullptr;
PFN_RowReady g_rowReady = nullptr;
PFN_RowOf g_rowOf = nullptr;
using PFN_LimitBuild = std::uintptr_t(__fastcall*)(std::uintptr_t, std::uintptr_t, std::uintptr_t, float);
using PFN_LimitEndA = void(__fastcall*)(std::uintptr_t);
using PFN_LimitEndB = void(__fastcall*)(std::uintptr_t, int);
PFN_LimitBuild g_limitBuild = nullptr;
PFN_LimitEndA g_limitEndA = nullptr;
PFN_LimitEndB g_limitEndB = nullptr;
using PFN_LimitStart = void(__fastcall*)(std::uint32_t, std::uintptr_t);
PFN_LimitStart g_limitStart = nullptr;
int g_logs = 0;
#pragma pack(push, 1)
struct Packet {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint32_t build;
    std::uint8_t type, running;
    std::uint8_t from, to;  // player ids (to: kAnyone)
    std::uint32_t seq;
    float pos[3], angle;
    std::uint8_t dark, pad2[3];  // state: Dark Cannon offered now
    std::uint32_t darkArg;       // its script's arg
};
#pragma pack(pop)
std::uint32_t g_seq = 0;
int g_endSends = 0;               // Sora's game: "not running" a few more times after its Session ends
int g_stateTo = -1;               // Sora's game: the Riku player our Session is with
bool g_startAsked = false;        // Sora's game: the Riku player asked for Session
Packet g_state{};                 // Riku's game: the latest state of the Sora game we follow (g_state.from)
std::uint32_t g_stateMs = 0;
bool g_mirrorWas = false;
using PFN_SlotSet = std::uintptr_t(__fastcall*)(std::uintptr_t, std::uint32_t, std::uint32_t, const void*, std::uint32_t,
                                                std::uint32_t);
PFN_SlotSet g_slotSet = nullptr;
// The Sora player's game: Dark Cannon's latest offer (kept from its menu) and the Riku player's press.
std::uint32_t g_darkOfferMs = 0, g_darkArg = 0, g_darkPressMs = 0;
bool g_darkInjected = false;
std::uint32_t g_darkSentMs = 0;  // the Riku player's game: when we sent his last press
bool g_triangleWas = false;
int g_darkLogs = 0;
std::uintptr_t g_lastPartner = 0;

// Sora Riku's actor: a skin's row (its object id is Sora's) whose look is Riku's.
bool IsSoraRiku(std::uintptr_t actor) {
    if (!actor) return false;
    __try {
        const std::uint32_t object = *reinterpret_cast<const std::uint32_t*>(actor + kObjectId);
        if (CharacterBodyRow(object)) return false;
        return CharacterVoiceObjectOfRow(*reinterpret_cast<const std::uintptr_t*>(actor + 0x918)) == kRikuObject;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::uintptr_t RikuOf(std::uintptr_t actor) {
    if (!actor) return 0;
    __try {
        const std::uintptr_t exe = GameBase();
        if (!reinterpret_cast<PFN_Live>(exe + kLive)(actor)) return 0;
        if (reinterpret_cast<PFN_CharType>(exe + kCharType)(actor) == kRiku) return actor;
        if (IsSoraRiku(actor)) return actor;
        // The copy of a player wearing Riku is Sora's player row with Riku's model and motions (character_skin.cpp).
        const std::uint32_t object = *reinterpret_cast<const std::uint32_t*>(actor + kObjectId);
        return CharacterBodyRow(object) && CharacterVoiceObject(object) == kRikuObject ? actor : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

std::uintptr_t OwnPlayer() { return *reinterpret_cast<const std::uintptr_t*>(GameBase() + kListHead); }

// We play the original Riku (his body look).
bool OwnRiku() {
    const unsigned look = CharacterSkinOwnLook();
    return look < kCharacterCount && LookIs(look, "riku") && (kCharacters[look].body || kCharacters[look].owner);
}

// The Riku player who asked us for Session (three or four players: two Rikus may be here): his copy first, until
// that Session is over.
int g_wantRiku = -1;
std::uintptr_t CopyOfPlayer(int player) {
    if (player < 0) return 0;
    if (PartyPlayersEnabled()) {
        if (player == PartyPlayersCanonicalPeer()) return ProxyCloneActor();
        return PartyPlayerForPeer(static_cast<unsigned>(player));
    }
    return ProxyCloneActor();
}

// Another player's copy in our game that is Riku.
std::uintptr_t RikuPlayer() {
    if (std::uintptr_t a = RikuOf(CopyOfPlayer(g_wantRiku))) return a;
    if (std::uintptr_t a = RikuOf(ProxyCloneActor())) return a;
    if (PartyPlayersEnabled())
        for (unsigned i = 0;; ++i) {
            const int peer = PartyPlayersExtraPeer(i);
            if (peer < 0) break;
            if (std::uintptr_t a = RikuOf(PartyPlayerForPeer(static_cast<unsigned>(peer)))) return a;
        }
    return 0;
}

// We are the original Riku in co-op and the other player isn't: the Riku player's game. Not by the copy being here
// (it leaves for a Limit and between rooms): Session's row must stay ready, or the game's Limit manager loads and lets
// go of riku.bar mid-room, and a load in the Drive area moves the files the Sora copy's Limit motion plays from
// (a pure virtual call in its motion step exe+0x3C8B0C).
// A Riku player never runs Session himself, even with another Riku in the party (his pick would run it in his game with
// that Riku as its partner).
bool RikuSide() {
    return OwnRiku() && CoopOn();
}

// The Riku of Session: another player's copy (the Sora player's game) or our own (the Riku player's game).
std::uintptr_t SessionRiku() {
    if (RikuSide()) return OwnPlayer();
    return RikuPlayer();
}

// The player id of another player's copy in our game (-1: not one).
int PeerOf(std::uintptr_t actor) {
    if (!actor) return -1;
    if (PartyPlayersEnabled()) {
        const int peer = PartyPeerForActor(actor);
        if (peer >= 0) return peer;
        return actor == ProxyCloneActor() ? PartyPlayersCanonicalPeer() : -1;
    }
    return actor == ProxyCloneActor() ? static_cast<int>(1 - NetLinkPlayerId()) : -1;
}

// Three or four players: each packet goes to one player (its `to`), the others drop it.
void SendTo(Packet& p, int to) {
    p.magic = kMagic;
    p.version = kVersion;
    p.build = NetLinkBuild();
    p.from = static_cast<std::uint8_t>(NetLinkPlayerId());
    p.to = to >= 0 ? static_cast<std::uint8_t>(to) : kAnyone;
    p.seq = ++g_seq;
    if (to >= 0 && PartyPlayersEnabled())
        NetLinkSendRawTo(static_cast<unsigned>(to), &p, sizeof(p));
    else
        NetLinkSendRaw(&p, sizeof(p));
}

// The Riku player's game: the Sora player whose game runs Session for us: the one whose state we follow, else the
// first other player who is no Riku (the canonical copy first).
int SoraPeer() {
    if (g_stateMs && NetLinkNowMs() - g_stateMs < 2000) return g_state.from;
    if (std::uintptr_t c = ProxyCloneActor())
        if (!RikuOf(c)) return PeerOf(c);
    if (PartyPlayersEnabled())
        for (unsigned i = 0;; ++i) {
            const int peer = PartyPlayersExtraPeer(i);
            if (peer < 0) break;
            const std::uintptr_t a = PartyPlayerForPeer(static_cast<unsigned>(peer));
            if (a && !RikuOf(a)) return peer;
        }
    return -1;
}

std::uintptr_t Answer(int character, const char* which, std::uintptr_t caller) {
    if (character != kRiku) return 0;
    const std::uintptr_t riku = SessionRiku();
    if (riku && (riku != g_lastPartner || g_logs < 20)) {
        g_lastPartner = riku;
        ++g_logs;
        LogLine("eternal session: %s for Riku from exe+%#llx -> the other player's Riku %p", which,
            static_cast<unsigned long long>(caller - GameBase()), reinterpret_cast<void*>(riku));
    }
    return riku;
}

std::uintptr_t __fastcall HookPartyFind(int character) {
    const std::uintptr_t found = g_partyFind(character);
    if (found || character != kRiku) return found;
    return Answer(character, "party lookup", reinterpret_cast<std::uintptr_t>(_ReturnAddress()));
}

std::uintptr_t __fastcall HookAnyFind(int character) {
    const std::uintptr_t found = g_anyFind(character);
    if (found || character != kRiku) return found;
    return Answer(character, "actor lookup", reinterpret_cast<std::uintptr_t>(_ReturnAddress()));
}

// Riku's Limit row (partners Riku (13) and Sora (1, our player)) that the game refused only for want of Riku: the
// game's own tests for our player (able to use a Limit: +0x6CB bit 0, the row's world) and a Riku player here. The
// ability test (+0x2A's item in Riku's learned bits) is the party Riku's, which the copy doesn't carry.
bool RikuRowOk(const std::uint8_t* row) {
    if (row[1] != kRiku || row[2] > 1 || row[3]) return false;
    const std::uintptr_t exe = GameBase();
    const std::uintptr_t player = *reinterpret_cast<const std::uintptr_t*>(exe + kPlayer);
    if (!player || !(*reinterpret_cast<const std::uint8_t*>(player + 0x6CB) & 1)) return false;
    if (row[0x2C] && row[0x2C] != *reinterpret_cast<const std::uint8_t*>(exe + kNow)) return false;
    return SessionRiku() != 0;
}

std::uint8_t __fastcall HookRowReady(const std::uint8_t* row) {
    const std::uint8_t ready = g_rowReady(row);
    if (ready) return ready;
    __try {
        if (!RikuRowOk(row)) return ready;
        static int logs = 0;
        if (logs++ < 3) LogLine("eternal session: Session on the Limit page (the other player is Riku)");
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return ready;
    }
}

// The Limit start's row for its command (exe+0x3D8B40 -> exe+0x3E7800, the same tests): Riku's row for Session.
const std::uint8_t* __fastcall HookRowOf(std::uint32_t command) {
    const std::uint8_t* found = g_rowOf(command);
    if (found) return found;
    __try {
        const std::uint8_t* table = *reinterpret_cast<const std::uint8_t* const*>(GameBase() + kLimitTable);
        if (!table) return found;
        const int count = *reinterpret_cast<const int*>(table + 4);
        for (int i = 0; i < count && i < 64; ++i) {
            const std::uint8_t* row = table + 8 + 0x40 * i;
            if (*reinterpret_cast<const std::uint16_t*>(row + 0x28) != (command & 0xFFFF) || !RikuRowOk(row)) continue;
            static DWORD lastSay = 0;
            if (GetTickCount() - lastSay > 3000) {
                lastSay = GetTickCount();
                LogLine("eternal session: %#x's row is Riku's (Limit row %d): the other player's Riku is its partner",
                    command & 0xFFFF, i);
            }
            return row;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return found;
}

// The Riku copy's +0xDD4 byte, kept across a call that writes its partners' flag.
struct KeepByte {
    std::uintptr_t actor = 0;
    std::uint8_t byte = 0;
    KeepByte() {
        __try {
            actor = RikuPlayer();
            if (actor) byte = *reinterpret_cast<const std::uint8_t*>(actor + kPartnerFlag);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            actor = 0;
        }
    }
    ~KeepByte() {
        if (!actor) return;
        __try {
            std::uint8_t* p = reinterpret_cast<std::uint8_t*>(actor + kPartnerFlag);
            if (*p != byte) {
                static int logs = 0;
                if (logs++ < 6) LogLine("eternal session: the Limit set the Riku copy's partner flag: its menu pointer kept");
                *p = byte;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
};

std::uintptr_t __fastcall HookLimitBuild(std::uintptr_t limit, std::uintptr_t row, std::uintptr_t user, float f) {
    KeepByte keep;
    return g_limitBuild(limit, row, user, f);
}
void __fastcall HookLimitEndA(std::uintptr_t limit) {
    KeepByte keep;
    g_limitEndA(limit);
}
void __fastcall HookLimitEndB(std::uintptr_t limit, int how) {
    KeepByte keep;
    g_limitEndB(limit, how);
}

// The Riku player's pick of Session: the Sora player's game starts it (his game has no Limit of its own for it).
void __fastcall HookLimitStart(std::uint32_t command, std::uintptr_t user) {
    __try {
        if ((command & 0xFFFF) == kSession && RikuSide()) {
            Packet p{};
            p.type = kTypeStart;
            const int sora = SoraPeer();
            SendTo(p, sora);
            LogLine("eternal session: we picked Session: the Sora player's game (player %d) starts it", sora + 1);
            return;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    // No Limit start while its file is not loaded (the game copies from a NULL entry there).
    if (LimitStartRefused(command, user, "HookLimitStart")) return;
    g_limitStart(command, user);
}

// Our Session (the Sora player's game) with the Riku player's copy runs now.
bool OurSession() {
    const std::uintptr_t riku = RikuPlayer();
    return riku && EternalSessionLimitPartner(riku);
}

std::uintptr_t __fastcall HookSlotSet(std::uintptr_t menu, std::uint32_t slot, std::uint32_t command, const void* info,
                                      std::uint32_t arg, std::uint32_t priority) {
    __try {
        if (command == kDarkCannon && slot == kDarkSlot && OurSession()) {
            const std::uint32_t now = NetLinkNowMs();
            if (!g_darkOfferMs || now - g_darkOfferMs > 1000)
                if (g_darkLogs++ < 10) LogLine("eternal session: Dark Cannon is offered: to the Riku player's screen");
            g_darkOfferMs = now;
            g_darkArg = arg;
            // His press: the offer goes into our own menu, and our frame presses the triangle for him.
            if (!(g_darkPressMs && now - g_darkPressMs < kPressMs)) return 0;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return g_slotSet(menu, slot, command, info, arg, priority);
}

bool Fresh() { return g_stateMs && NetLinkNowMs() - g_stateMs < kStateFreshMs; }

// Riku's game: the Sora game's Session with us runs now.
bool Mirroring() { return Fresh() && g_state.running && RikuSide(); }

}  // namespace

bool EternalSessionMirroring() { return Mirroring(); }

// Three or four players: the Sora player whose Session our own Riku is in (his packets pass the link's other-sender
// filter, avatar_link.cpp; motion_mirror.cpp takes only the motions for our own Riku from him).
bool EternalSessionFollows(unsigned playerId) {
    return RikuSide() && g_stateMs && NetLinkNowMs() - g_stateMs < 2000 && playerId == g_state.from;
}

// The Riku player's game: his own Riku carries out a picked command (puppet.cpp OnPlayerCommand, exe+0x405440).
// Dark Cannon there has no Limit to run in: his press goes to the Sora game. True: not carried out here.
// The Riku player's game: Dark Cannon offered from the Sora game's Session: usable, though no Limit of ours runs.
bool EternalSessionOurCommand(std::uint16_t command) { return command == kDarkCannon && Mirroring(); }

void SendDarkCannon() {
    const std::uint32_t now = NetLinkNowMs();
    if (g_darkSentMs && now - g_darkSentMs < kPressMs) return;  // one press
    g_darkSentMs = now;
    Packet p{};
    p.type = kTypeDarkCannon;
    SendTo(p, g_state.from);
    LogLine("eternal session: we pressed Dark Cannon: the Sora player's game carries it out");
}

bool EternalSessionPlayerCommand(std::uint16_t command) {
    if (command != kDarkCannon || !Mirroring()) return false;
    SendDarkCannon();
    return true;
}

// The game's list holds a file of that name, in any state (asked for, being read, loaded).
bool FileListed(const char* name) {
    const std::uintptr_t exe = GameBase();
    auto decode = reinterpret_cast<std::uintptr_t(__fastcall*)(std::uint32_t)>(exe + kHandleToActor);
    __try {
        std::uintptr_t r = *reinterpret_cast<const std::uintptr_t*>(exe + kResHead);
        for (int n = 0; r && n < 4096; ++n) {
            if (_stricmp(reinterpret_cast<const char*>(r + 4), name) == 0) return true;
            const std::uint32_t next = *reinterpret_cast<const std::uint32_t*>(r + 0x70);
            r = next ? decode(next) : 0;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

// A loaded file's data by its name (the game's list), 0 when it isn't in.
std::uintptr_t LoadedData(const char* name) {
    const std::uintptr_t exe = GameBase();
    auto decode = reinterpret_cast<std::uintptr_t(__fastcall*)(std::uint32_t)>(exe + kHandleToActor);
    __try {
        std::uintptr_t r = *reinterpret_cast<const std::uintptr_t*>(exe + kResHead);
        for (int n = 0; r && n < 4096; ++n) {
            if (*reinterpret_cast<const std::uint8_t*>(r + 1) == 3 && _stricmp(reinterpret_cast<const char*>(r + 4), name) == 0)
                return *reinterpret_cast<const std::uintptr_t*>(r + 0x58);
            const std::uint32_t next = *reinterpret_cast<const std::uint32_t*>(r + 0x70);
            r = next ? decode(next) : 0;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return 0;
}

// A loaded Limit file's LIMI table: its first type-20 entry (a loaded BAR's offsets are the game's handles).
std::uintptr_t LimiOf(std::uintptr_t file) {
    if (!file) return 0;
    __try {
        if (std::memcmp(reinterpret_cast<const void*>(file), "BAR" "\x01", 4)) return 0;
        const std::uint32_t count = *reinterpret_cast<const std::uint32_t*>(file + 4);
        auto decode = reinterpret_cast<std::uintptr_t(__fastcall*)(std::uint32_t)>(GameBase() + kHandleToActor);
        for (std::uint32_t i = 0; i < count && i < 64; ++i) {
            const std::uintptr_t e = file + 0x10 + 0x10 * i;
            if (*reinterpret_cast<const std::uint16_t*>(e) == 20 && *reinterpret_cast<const std::uint32_t*>(e + 12))
                return decode(*reinterpret_cast<const std::uint32_t*>(e + 8));
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return 0;
}

bool SoraRikuFileHere() {
    static int have = -1;
    if (have < 0) {
        char path[MAX_PATH] = {}, dll[MAX_PATH] = {};
        HMODULE self = nullptr;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(&SoraRikuFileHere), &self);
        GetModuleFileNameA(self, dll, MAX_PATH);
        if (char* s = std::strrchr(dll, '\\')) *s = 0;  // ...\mod\kh2\dll
        if (char* s = std::strrchr(dll, '\\')) *s = 0;  // ...\mod\kh2
        std::snprintf(path, sizeof(path), "%s\\limit\\us\\riku_cx.bar", dll);
        have = GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES ? 1 : 0;
        // Without them Sora Riku still is Session's Riku: the game gives a partner on Sora's skeleton (his member is Sora's)
        // the Limit's own Sora motions (group 0010), which fit him. With them he plays Riku's own moves (the converter's
        // weapon-slot and BAR layout bugs that hung the game are fixed: tools/riku_session/README.md).
        LogLine("eternal session: Sora Riku's converted Session motions (%s) %s", path,
            have ? "are there: his Riku moves come from them" : "aren't installed: he plays the Limit's Sora moves");
    }
    return have == 1;
}

// The Riku player's game, at a room's preload (character_skin.cpp AskFiles): Session's files (riku.bar and its row's
// object, exe+0x3E7C80(command), the game's own load for a Limit's files) come in with the room's, not mid-room.
void EternalSessionPreload() {
    __try {
        // A Drive Form worn: nothing of ours is asked for with this room. The room is built in the Drive's area (group
        // 5000, a fixed 3 MB the form's files are laid out in), the preload runs before the room's own files are asked
        // for, so the room check below sees an empty heap and the later files overrun it (Session's files, asked with room,
        // still push the live Valor files into a boss room's 1792 KB top block). And no
        // Limit can be picked in a form: the next room in the base form asks for them.
        const bool formWorn = *reinterpret_cast<const std::uint8_t*>(GameBase() + kForm) != 0;
        // Sora Riku's converted motions, in any game where he may be Session's Riku (his or a Sora player's): only when
        // somebody wears a Riku look. They are 2 MB of the Drive area; loaded for every party they leave the game's
        // top blocks no room and our Drive Form's motions are wiped (character_skin.cpp).
        if (CoopOn() && SoraRikuFileHere()) {
            const bool riku = CharacterSkinAnyRikuLook();
            // and only with room for it and the game's top blocks (heap_guard.hpp), unless it is in the list already
            // (its own size counts there then); without it a Session motion on
            // Sora Riku plays from riku.bar as it is (EternalSessionBarFor)
            long long room = 0;
            int blocks = 0;
            const bool roomy = FileListed(kSoraRikuFile) || !FileHeapRoom(room, blocks) ||
                               room >= static_cast<long long>(kSoraRikuBytes + FileHeapReserve());
            const int now = !riku ? 0 : formWorn ? 3 : roomy ? 1 : 2;
            static int asked = -1;
            if (asked != now) {
                asked = now;
                if (now == 3)
                    LogLine("eternal session: room preload: riku_cx.bar not asked for: a Drive Form is worn (the file heap has %lld KB left)", room >> 10);
                else if (now == 2)
                    LogLine("eternal session: room preload: riku_cx.bar not asked for: the file heap has %lld KB left (it "
                        "needs %llu KB plus %llu KB for the game's top blocks)", room >> 10,
                        static_cast<unsigned long long>(kSoraRikuBytes >> 10),
                        static_cast<unsigned long long>(FileHeapReserve() >> 10));
                else
                    LogLine("eternal session: room preload: %s", riku ? "Sora Riku's converted motions (riku_cx.bar) asked for: a Riku look is here"
                                                                   : "riku_cx.bar not asked for: nobody wears a Riku look");
            }
            if (riku && roomy && !formWorn)
                reinterpret_cast<void(__fastcall*)(const char*, int, int, int)>(GameBase() + kLoadFile)(kSoraRikuFile, 0x1388, 7, 0);
        }
        if (!RikuSide()) return;
        // Session's files: never while a Drive Form is worn (above: that rule is what keeps the crash away), and otherwise
        // only with room for them and the game's top blocks (heap_guard.hpp), or when they are in the list already. Asked
        // for every room they push the live Drive Form files into a top block's reach: entering Beast's Castle's boss
        // room in Valor wipes them and crashes the host (exe+0x1A52E0). The room check alone does not help there: this
        // preload runs before the room's own files are asked for, so it sees 13 MB free; it only stops the ask
        // Sora player's game runs Session with its own files) and the Limit's motions on his Riku are skipped by
        // motion_mirror ("no file with the same contents in our game") until a room with room for them.
        long long sessionRoom = 0;
        int sessionBlocks = 0;
        const bool sessionRoomy = FileListed(kRikuFile) || !FileHeapRoom(sessionRoom, sessionBlocks) ||
                                  sessionRoom >= static_cast<long long>(kSessionBytes + FileHeapReserve());
        const int sessionNow = formWorn ? 3 : sessionRoomy ? 1 : 2;
        static int sessionAsked = -1;
        if (sessionAsked != sessionNow) {
            sessionAsked = sessionNow;
            if (formWorn)
                LogLine("eternal session: room preload: Session's files not asked for: a Drive Form is worn (the file heap has "
                    "%lld KB left)", sessionRoom >> 10);
            else if (!sessionRoomy)
                LogLine("eternal session: room preload: Session's files not asked for: the file heap has %lld KB left (they "
                    "need %llu KB plus %llu KB for the game's top blocks)", sessionRoom >> 10,
                    static_cast<unsigned long long>(kSessionBytes >> 10),
                    static_cast<unsigned long long>(FileHeapReserve() >> 10));
        }
        if (formWorn || !sessionRoomy) return;
        reinterpret_cast<void(__fastcall*)(std::uint32_t)>(GameBase() + kLimitFiles)(kSession);
        static int logs = 0;
        if (logs++ < 5) LogLine("eternal session: room preload: Session's files (riku.bar) asked for with the room's");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// A Limit motion about to play on `target` from `bar` (motion_mirror.cpp): Sora Riku gets the converted riku.bar.
std::uintptr_t EternalSessionBarFor(std::uintptr_t bar, std::uintptr_t target) {
    if (!bar || !IsSoraRiku(target)) return bar;
    // The Limit's motion call gets the file's LIMI table (its type-20 entry, a BAR of the motion sets), not the file.
    if (bar != LimiOf(LoadedData(kRikuFile))) return bar;
    const std::uintptr_t converted = LimiOf(LoadedData(kSoraRikuFile));
    static int logs = 0;
    if (logs++ < 5)
        LogLine("eternal session: a Session motion on Sora Riku: %s", converted ? "from his converted motions" : "his converted motions aren't loaded: played as it is");
    return converted ? converted : bar;
}

bool EternalSessionLimitPartner(std::uintptr_t actor) {
    if (!actor) return false;
    if (Mirroring() && actor == OwnPlayer()) return true;  // our own Riku plays the Sora game's Session
    __try {
        const std::uintptr_t exe = GameBase();
        const std::uintptr_t limit = *reinterpret_cast<const std::uintptr_t*>(exe + kCurrentLimit);
        if (!limit) return false;
        // The build keeps its partners' handles from +0x10 (exe+0x3D80E6), one per row character after Sora.
        for (int i = 0; i < 2; ++i) {
            const std::uint32_t handle = *reinterpret_cast<const std::uint32_t*>(limit + 0x10 + 4 * i);
            if (handle && reinterpret_cast<std::uintptr_t(__fastcall*)(std::uint32_t)>(exe + kHandleToActor)(handle) == actor)
                return true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

void EternalSessionOnPacket(const char* buf, int n) {
    if (n < static_cast<int>(sizeof(Packet))) return;
    Packet p;
    std::memcpy(&p, buf, sizeof(p));
    if (p.magic != kMagic || p.version != kVersion || p.build != NetLinkBuild()) return;
    if (p.to != kAnyone && p.to != NetLinkPlayerId()) return;  // another player's
    // A player speaks only as itself: `from` is the envelope's sender (a forged `from` would set g_wantRiku / g_state
    // for another player).
    if (!sender_rules::ClaimsOwnId(NetLinkReceivePlayerId(), p.from, NetLinkPlayerId())) return;
    if (p.type == kTypeState) {
        if (!packet_checks::PositionOk(p.pos) || !packet_checks::YawOk(p.angle)) return;  // our Riku is put there
        // One Sora player's Session at a time: another's state is dropped while the one we follow is fresh.
        if (g_stateMs && NetLinkNowMs() - g_stateMs < kStateFreshMs && g_state.running && p.from != g_state.from) return;
        g_state = p;
        g_stateMs = NetLinkNowMs();
    } else if (p.type == kTypeStart) {
        g_startAsked = true;
        g_wantRiku = p.from;
    } else if (p.type == kTypeDarkCannon) {
        g_darkPressMs = NetLinkNowMs();
        g_darkInjected = false;
        LogLine("eternal session: the Riku player pressed Dark Cannon");
    }
}

void EternalSessionFrame() {
    __try {
        const std::uintptr_t exe = GameBase();
        const std::uintptr_t riku = RikuPlayer();
        // The Sora player's game: the Riku player asked for Session. Started here with our Sora when we could pick it
        // ourselves: no Limit running, MP and not recharging, Session's row ready.
        if (g_startAsked && RikuSide()) g_startAsked = false;  // a Riku player's game never runs it
        if (g_startAsked) {
            g_startAsked = false;
            // Our field Sora only: the list head is another object for a few frames at a story cutscene's start or a
            // Game Over.
            const std::uintptr_t head = OwnPlayer();
            const std::uintptr_t sora = head && ProxyIsFieldPlayer(head) ? head : 0;
            const std::int32_t mp = *reinterpret_cast<const std::int32_t*>(exe + kStats + 0x180);
            const float charge = *reinterpret_cast<const float*>(exe + kStats + 0x1C0);
            const bool limit = *reinterpret_cast<const std::uintptr_t*>(exe + kCurrentLimit) != 0;
            // Never while our player is in a menu.
            const bool menu = MenuIsOpen();
            if (!riku || !sora || limit || menu || mp <= 0 || charge > 0.0f || !HookRowOf(kSession))
                LogLine("eternal session: the Riku player asked for Session: not now (%s)",
                    !riku ? "no Riku here" : !sora ? "no field Sora of ours this frame" : limit ? "a Limit runs" :
                    menu ? "our menu is open" : mp <= 0 || charge > 0.0f ? "no MP" : "not ready");
            else {
                if (LimitStartRefused(kSession, 0, "the Riku player's Session request"))
                    LogLine("eternal session: the Riku player asked for Session: not now (riku.bar is not loaded here)");
                else {
                    LogLine("eternal session: the Riku player asked for Session: started with our Sora");
                    g_limitStart(kSession, sora);
                }
            }
        }
        // The Sora player's game: our Session with the Riku player's copy runs: where the copy is, each frame.
        const bool ours = riku && EternalSessionLimitPartner(riku);
        if (ours || g_endSends > 0) {
            Packet p{};
            p.type = kTypeState;
            p.running = ours ? 1 : 0;
            p.dark = ours && g_darkOfferMs && NetLinkNowMs() - g_darkOfferMs < kOfferMs ? 1 : 0;
            p.darkArg = g_darkArg;
            if (riku) {
                std::memcpy(p.pos, reinterpret_cast<const void*>(riku + kActorPos), sizeof(p.pos));
                p.angle = *reinterpret_cast<const float*>(riku + kActorAngle);
            }
            if (ours && g_endSends == 0) {
                g_stateTo = PeerOf(riku);
                LogLine("eternal session: our Session with player %d's Riku (copy %p, the canonical copy %p, canonical player %d): "
                    "its state goes to that player", g_stateTo + 1, reinterpret_cast<void*>(riku),
                    reinterpret_cast<void*>(ProxyCloneActor()), PartyPlayersCanonicalPeer() + 1);
            }
            if (ours) g_stateTo = PeerOf(riku);
            SendTo(p, g_stateTo);  // to the Riku player whose copy is its partner
            g_endSends = ours ? 10 : g_endSends - 1;
            if (!ours && g_endSends == 0) g_wantRiku = -1;  // that Session is over
        }
        // The Riku player's game: our own Riku stands where the Sora game's copy of him is while its Session runs.
        const bool mirror = Mirroring();
        if (mirror != g_mirrorWas) {
            g_mirrorWas = mirror;
            LogLine("eternal session: the Sora player's Session %s: our Riku %s", mirror ? "runs" : "ended",
                mirror ? "plays his part in it" : "is ours again");
        }
        if (mirror) {
            const std::uintptr_t head = OwnPlayer();
            const std::uintptr_t own = head && ProxyIsFieldPlayer(head) ? head : 0;
            if (own) {
                std::memcpy(reinterpret_cast<void*>(own + kActorPos), g_state.pos, sizeof(g_state.pos));
                *reinterpret_cast<float*>(own + kActorAngle) = g_state.angle;
            }
            // Dark Cannon offered in the Sora game: in our menu's triangle slot, the script's way, each frame.
            const std::uintptr_t player = *reinterpret_cast<const std::uintptr_t*>(exe + kPlayerPtr);
            const std::uintptr_t menu = player ? *reinterpret_cast<const std::uintptr_t*>(player + 0xDD0) : 0;
            // His triangle while it's offered is the press: his Riku plays the Limit's motions then, and the game's own
            // reaction press waits for a motion that lets it, so most presses would do nothing.
            std::uint16_t buttons = 0;
            if (const std::uintptr_t input = *reinterpret_cast<const std::uintptr_t*>(exe + kInput))
                for (int i = 0; i < 8; ++i) buttons |= *reinterpret_cast<const std::uint16_t*>(input + 0x18 + i * 0x44);
            const bool triangle = (buttons & kTriangle) != 0;
            if (g_state.dark && triangle && !g_triangleWas) SendDarkCannon();
            g_triangleWas = triangle;
            if (g_state.dark && own && player == own && menu && g_slotSet) {  // the script's player is our Riku too
                alignas(16) std::uint8_t info[0x20] = {};
                reinterpret_cast<void(__fastcall*)(void*)>(exe + kInfoInit)(info);
                reinterpret_cast<void(__fastcall*)(void*, std::uintptr_t, int)>(exe + kInfoSet)(info, own, 0);
                g_slotSet(menu, kDarkSlot, kDarkCannon, info, g_state.darkArg, 100);
            }
        }
        // The Sora player's game: the Riku player's press, once the offer is in our menu again: the triangle.
        if (g_darkPressMs && !g_darkInjected) {
            const std::uint32_t now = NetLinkNowMs();
            if (now - g_darkPressMs > kPressMs) {
                g_darkPressMs = 0;
            } else if (g_darkOfferMs && now - g_darkOfferMs < kOfferMs && PadInjectEnable()) {
                PadInject(kTriangle, 3);
                g_darkInjected = true;
                LogLine("eternal session: Dark Cannon carried out for the Riku player (the triangle)");
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void EternalSessionInit() {
    SoraRikuFileHere();
    InstallHook(kPartyFind, kPartyFindBytes, sizeof(kPartyFindBytes), reinterpret_cast<void*>(HookPartyFind),
                 reinterpret_cast<void**>(&g_partyFind), "eternal session party lookup");
    InstallHook(kAnyFind, kAnyFindBytes, sizeof(kAnyFindBytes), reinterpret_cast<void*>(HookAnyFind),
                 reinterpret_cast<void**>(&g_anyFind), "eternal session actor lookup");
    InstallHook(kRowReady, kRowReadyBytes, sizeof(kRowReadyBytes), reinterpret_cast<void*>(HookRowReady),
                 reinterpret_cast<void**>(&g_rowReady), "eternal session Limit row");
    InstallHook(kRowOf, kRowOfBytes, sizeof(kRowOfBytes), reinterpret_cast<void*>(HookRowOf),
                 reinterpret_cast<void**>(&g_rowOf), "eternal session Limit start row");
    InstallHook(kLimitBuild, kLimitBuildBytes, sizeof(kLimitBuildBytes), reinterpret_cast<void*>(HookLimitBuild),
                 reinterpret_cast<void**>(&g_limitBuild), "eternal session Limit build");
    InstallHook(kLimitEndA, kLimitEndABytes, sizeof(kLimitEndABytes), reinterpret_cast<void*>(HookLimitEndA),
                 reinterpret_cast<void**>(&g_limitEndA), "eternal session Limit end");
    InstallHook(kLimitEndB, kLimitEndBBytes, sizeof(kLimitEndBBytes), reinterpret_cast<void*>(HookLimitEndB),
                 reinterpret_cast<void**>(&g_limitEndB), "eternal session Limit end 2");
    InstallHook(kSlotSet, kSlotSetBytes, sizeof(kSlotSetBytes), reinterpret_cast<void*>(HookSlotSet),
                 reinterpret_cast<void**>(&g_slotSet), "eternal session menu slot (Dark Cannon)");
    InstallHook(kLimitStart, kLimitStartBytes, sizeof(kLimitStartBytes), reinterpret_cast<void*>(HookLimitStart),
                 reinterpret_cast<void**>(&g_limitStart), "eternal session Limit start");
}

}  // namespace kh2coop
