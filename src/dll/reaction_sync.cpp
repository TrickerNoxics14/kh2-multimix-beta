// Reaction commands (the on-screen "press a button now" prompts) when two to four players share a game.
//
// The host's PC is the only one that runs a boss's script. When the script offers a reaction command while the Sora it
// looks at is a friend's copy, the host does not show the prompt itself: it mails the offer to that friend, whose game
// shows it in its own command menu. If the friend presses it, a "use" message goes back to the host, and the host's boss
// carries the command out with the friend's copy as the acting player. The friend's PC never runs the command by itself.
//
// Besides a boss script's offers, the same routing covers commands that sit on an enemy's own list, commands that ride
// on an attack object, and (optionally) commands of field objects whose model name begins with "F_".
//
// An offer that belongs to one player (the boss holds him, or he just used a command on it) is mailed to exactly that
// player. An offer that belongs to nobody in particular is shown to every player who is near the boss (the host's own
// menu included), and the first press wins: the others' offers are withdrawn at once. Not so for a command that only saves
// its presser (Reversal, Reflect, Guard: rc_rules::RcSavesItsPlayer): that one is everybody's own. This holds
// for two players as for more (SharedOffers). With more than two players there are several friend copies. An incoming
// press is judged against the offers that were mailed to that same player.
//
// Pressing together: commands that want fast presses count everybody's
// (rc_rules::RcIsHammered), and what frees a player from a boss's grip can be pressed by the friends near him (RcFreesHeld).
// Such a prompt often exists in one game only: the held player's own motion shows it, or the script offers it to whom it
// holds. His game tells the host (kPktShown), and the host offers it to everybody near (gHelp, OfferHelpCalls). A helper's
// press runs with the held player as the user, as if he had pressed. press_flash.cpp shows everybody who pressed.
//
// Settings (kh2coop.ini, section [kh2coop]; the names are read through SettingInt):
//   REACTION_SYNC    1 (default) the module runs; 0 switches it off on this PC.
//   FIELD_RC_LOCAL   0 (default); 1 lets a friend's field objects run their own commands inside the friend's game.
//   RC_TRACE         1 (default); 0 mutes the diagnostic trace of our Sora's reaction state.
//   RC_RANGE         1500 (default): how far from the boss a player may stand and still be offered a shared reaction
//                    command (game units; the same far limit aggro.cpp uses for a boss's target).
//   RC_CHAIN_LOCK_ONLY 1 (default): the "pressed lately" owner-lock holds only for a chain follow-up command (entry flag
//                    0x40); 0 = the lock holds for every command.
//   RC_TAKEN         1 (default): after a use the host tells the other players which command was taken, and a friend's
//                    own prompt for it is left out for 2 s; 0 = off.
//   RC_USE_SEQ       1 (default): a friend numbers its presses and the host drops a number it already saw; 0 = off.
//   SHARED_RC_TWO    1 (default); 0 keeps a two-player party's unowned offers in the host's menu only.

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "talk_vote.hpp"
#include "ally_moves.hpp"
#include "riku_hold.hpp"
#include "aggro.hpp"
#include "avatar_link.hpp"
#include "desync_log.hpp"
#include "dodge_share.hpp"
#include "common.hpp"
#include "downed.hpp"
#include "freed_actor_rules.hpp"
#include "grab_sync.hpp"
#include "party_link.hpp"
#include "party_players.hpp"
#include "press_flash.hpp"
#include "puppet.hpp"
#include "reaction_rules.hpp"
#include "reliable_link.hpp"
#include "ride_moves.hpp"
#include "mission_sync.hpp"
#include "reaction_sync.hpp"
#include "world_census.hpp"
#include "world_sync.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

using Byte = std::uint8_t;
using Word = std::uint16_t;
using Dword = std::uint32_t;
using Qword = std::uint64_t;
using Ptr = std::uintptr_t;

// ---------------------------------------------------------------------------------------------------------------
// Game layout: addresses are offsets from the exe base, the rest are offsets inside game structures
// ---------------------------------------------------------------------------------------------------------------
constexpr Ptr kPlayer = static_cast<Ptr>(::kh2coop::offsets::kPlayer);   // pointer the script calls treat as "the player"
constexpr Ptr kListHead = static_cast<Ptr>(::kh2coop::offsets::kListHead);        // the actor that is our own Sora
constexpr Ptr kRvaHandleTable = 0x2B0D720;    // one 64-bit base per handle class, 8 bytes apart
constexpr Ptr kRvaEncodeHandle = 0x4AD240;
constexpr Ptr kRvaTargetInit = 0x3BDA50;
constexpr Ptr kRvaTargetSet = 0x3BEE60;
constexpr Ptr kRvaReactionEvent = 0x3B5FA0;
constexpr Ptr kPlayerTarget = 0xBF8;  // the player's target slot, as long as the target info of a command
constexpr std::size_t kTargetInfoSize = 20;
constexpr Ptr kRvaAttackHead = 0x2A24B40;
constexpr Ptr kRvaCmdEntry = 0x3B68B0;
constexpr Ptr kRvaCmdUsable = 0x3B6A10;
constexpr Ptr kRvaCollision = 0x3B5650;
constexpr Ptr kRvaShapeOf = 0x3C9C00;
constexpr Ptr kRvaShapesMeet = 0x3C94C0;
constexpr Ptr kAntiInBattle = static_cast<Ptr>(::kh2coop::offsets::kAntiInBattle);

constexpr Ptr kActorRow = 0x918;         // actor: its object-entry row, whose +8 is the model name
constexpr Ptr kSoraFlags = 0x18C;
constexpr Ptr kSoraChain = 0x638;
constexpr Ptr kSoraMotion = 0x180;
constexpr Ptr kSoraMenu = 0xDD0;
constexpr Ptr kMenuSlot1 = 0x9D6;
constexpr Ptr kCopyDrawPos = 0x70;  // three floats: where a copy is drawn
constexpr Ptr kActorPos = 0x670;        // three floats: where an actor stands (aggro.cpp kFieldPosition)
constexpr Ptr kNextActor = 0xA90;  // handle of the next actor in the list
constexpr Ptr kActorHeldBy = 0x2B0;     // the actor that holds him (while kSoraFlags has kBitGrab)
constexpr Ptr kActorAttachedTo = 0x6A0; // non-zero while the actor rides on another one: then +0x70 is the true place

constexpr Dword kBitChainWindow = 1u << 21;
constexpr Dword kBitTriggerOffer = 1u << 17;
constexpr Dword kBitGrab = 1u << 14;

constexpr Ptr kAtkFlagsAt = 0x8;
constexpr Dword kAtkLiveBit = 1u << 8;  // set while the attack is in the active chain
constexpr Ptr kAtkReceiverAt = 0x114;  // script object told who took the attack's command (trap_attack_rc_receiver)
constexpr Ptr kAtkOwnerAt = 0x118;
constexpr Ptr kAtkCmdAt = 0x11C;
constexpr Ptr kAtkLinkAt = 0xC4;
constexpr Ptr kAtkPosAt = 0xE4;
constexpr Ptr kAtkRadiusAt = 0x120;
constexpr Ptr kAtkHeightAt = 0x124;
constexpr Ptr kAtkShiftAt = 0x128;

const Byte kReactionEventPrologue[8] = {0x40, 0x53, 0x56, 0x57, 0x48, 0x83, 0xEC, 0x60};

constexpr Dword kWireMagic = 0x4332484B;  // the letters "KH2C"
constexpr Word kWireVersion = 3;

constexpr Qword kArgAddrTag = static_cast<Qword>(0x52444140) << 32;  // the letters "@ADR" in the high half
constexpr Qword kArgIntTag = static_cast<Qword>(0x544E4940) << 32;   // the letters "@INT" in the high half

// Time limits, counted in calls of CommandShareFrame().
constexpr Qword kOfferLife = 15;
// A friend sees an attack's command a moment later than the attack was there and presses later still. A Creeper
// Plant's swipe is gone after 10 frames, so a friend's late press must still count.
constexpr Qword kLateAttackPress = 45;
constexpr Qword kPressLife = 60;
constexpr Qword kPressLifeOnce = 600;
constexpr Qword kBusyLife = 60;
constexpr Qword kFollowLife = 300;
constexpr Qword kOwnQuiet = 300;
constexpr Qword kOwnLimit = 1800;
constexpr Qword kResendGap = 6;
constexpr Qword kStatsGap = 600;

constexpr int kPlayerCount = kPartyPlayerCount;
constexpr int kHostId = 0;             // the host's player id (our own Sora when we are the host)
constexpr int kBossSlots = kPlayerCount - 1;  // at most one busy boss per friend
constexpr int kScriptSeesId = -1;      // the owner is simply whoever the script is looking at

// kPktShown: a friend's own prompt shows a command the others may press for them (words: command, part + 1, on an attack, 0).
// kPktPress: somebody pressed a command that everybody presses (words: command, player + 1, 0, 0).
enum PacketKind : Byte { kPktOffer = 1, kPktUse = 2, kPktShown = 3, kPktPress = 4 };

enum ReachVerdict : int { kVerdictOk = 0, kVerdictNoEntry, kVerdictMode, kVerdictChain, kVerdictUnusable, kVerdictFar };
const char* const kVerdictText[6] = {"offered",           "no table entry",  "not in this mode",
                                     "chain window closed", "not usable now", "out of reach"};

// ---------------------------------------------------------------------------------------------------------------
// Wire format
// ---------------------------------------------------------------------------------------------------------------
#pragma pack(push, 1)
struct Wire {
    Dword magic;
    Word version;
    Dword build;
    Byte kind;
    Dword seq;
    Word bossNet;
    Word bossInst;
    Word callNo;    // offers: 237 or 165, or 0 = "withdrawn" (words[1] = 1: another player used it first) or "taken" (words[0] =
                    // the command, words[1] = who took it + 1); uses: 0, kUseOnAlly (bossNet = its object id) or
                    // kUseOnMushroom (bossNet = its spawn serial)
    Word words[4];  // call 237: the four commands; call 165: slot, command, flag, 0; use: command, own-list mark, part+1, 0
};
#pragma pack(pop)
static_assert(sizeof(Wire) == 29, "reaction packet layout");
constexpr Word kUseOnAlly = 1;
constexpr Word kUseOnMushroom = 2;
constexpr Word kUseOfAttack = 3;  // like 0, and the prompt rode on an attack in the friend's game
static_assert(sizeof(Wire) <= kReliableMaxInner, "reaction packet rides the reliable channel");
static_assert(kPartyPlayerCount == rc_rules::kRcPlayers, "reaction rules player count");

// ---------------------------------------------------------------------------------------------------------------
// Bookkeeping records
// ---------------------------------------------------------------------------------------------------------------
struct OfferNote {
    Word bossNet = 0;
    Word bossInst = 0;
    Word callNo = 0;
    Word words[4] = {0, 0, 0, 0};
    Qword tick = 0;
};

struct UseNote {  // a use that arrived from a friend and still has to be carried out
    Word bossNet = 0;
    Word bossInst = 0;
    Word cmd = 0;
    bool waiting = false;
    bool fromOwnList = false;
    bool ofAttack = false;  // the prompt rode on an attack in the friend's game
    Word part = 0;
    int player = 0;
    bool ally = false;  // on an ally of the host's: bossNet is its object id
    bool mushroom = false;  // on a waiting mushroom: bossNet is its spawn serial
    Qword since = 0;    // waiting for another player's command to end since this tick (0 = not)
    Dword motion = 0;   // the boss's motion then
    int more = 0;       // presses of the same hammered command that came with this one: one a frame after it
};

struct HostLater {  // our own press, waiting for a friend's command on the same boss to end
    Word bossNet = 0;
    Word bossInst = 0;
    Dword cmd = 0;
    Word part = 0;      // part + 1
    Dword attack = 0;
    Qword since = 0;    // 0 = none waits
    Dword motion = 0;
};

struct PressNote {  // the latest command carried out (or pressed) on one boss by one player
    Ptr boss = 0;
    Dword cmd = 0;
    Qword tick = 0;
    Qword pressTick = 0;  // when the press was carried out; never refreshed (caps CommandShareUserOf)
    Word part = 0;
    bool held = false;
    bool announced = false;
    int player = 0;
};

struct CastNote {  // host: who the last shared offer of one boss went to (for the log)
    Word bossNet = 0;
    unsigned mask = 0;  // bit n = player n was offered it
    Qword tick = 0;
};

using AtkOfferNote = rc_rules::AttackOffer;

struct AtkWatchNote {
    Dword handle = 0;
    int verdict = -1;
};

struct RcSnap {
    Dword chain = 0;
    Dword flags = 0;
    Dword motion = 0;
    Dword slot = 0;
};

using CallEncode = Dword(__fastcall*)(Ptr);
using CallTargetInit = void(__fastcall*)(void*);
using CallTargetSet = void(__fastcall*)(void*, Ptr, Dword);
using CallReaction = void(__fastcall*)(Ptr, Ptr, Dword, void*);
using CallCmdEntry = Ptr(__fastcall*)(int);
using CallCmdUsable = Byte(__fastcall*)(Ptr, Ptr);
using CallCollision = Ptr(__fastcall*)(Ptr, int, int);
using CallShapeOf = void(__fastcall*)(void*, Ptr, Ptr);
using CallShapesMeet = Byte(__fastcall*)(const void*, const void*);
using CallScriptTrap = void(__fastcall*)(Qword*);

// ---------------------------------------------------------------------------------------------------------------
// Module state
// ---------------------------------------------------------------------------------------------------------------
bool gActive = false;
bool gIsHost = false;
bool gFieldOwnBrain = false;
Qword gTick = 0;
Dword gPacketSeq = 0;

// Friend side: the host's offers, one per enemy, call and slot (a script offer of 113 in slot 0 and an attack's 112 in
// slot 1 of the same Dancer both live). One note per enemy would keep only the newest packet's, and the other would
// vanish from our menu every other packet.
constexpr int kRecvSlots = 4;
OfferNote gRecvOffers[kRecvSlots];
// Host side: the offers kept from our menu and mailed to each friend, kept the same way (with one note the friend's
// menu would still show the older offer and its press would be refused "not offered").
OfferNote gHeldBack[kPlayerCount][kRecvSlots];
Qword gHeldSentAt[kPlayerCount][kRecvSlots] = {};
Ptr gBusyBoss[kBossSlots] = {};
Qword gBusyAt[kBossSlots] = {};

UseNote gPendingUse[kPlayerCount];
PressNote gHostPress;
HostLater gHostLater;
PressNote gFriendPress[kPlayerCount];
Dword gLastUseSeq[kPlayerCount] = {};
alignas(16) Dword gTargetInfo[8] = {};

CastNote gCast[kBossSlots];  // host side: the shared offers' recipients, per boss
int gCastNext = 0;
float gRcRange = 1500.0f;

Dword gLateReceiver = 0;                 // host side: while a press runs whose attack has just ended, that attack's receiver
rc_rules::AttackOffers gAtkOffered[kPlayerCount];  // host side: the attack-carried commands offered lately, per friend
// Host: the attack each friend's last attack command ran with. Once used, an attack's command is not offered to that
// friend again: it would stay in their stronger slot for seconds and hide the follow-up (the Dancer's 113 after 112);
// the game itself never offers a used one to its player.
Dword gAtkUsed[kPlayerCount] = {};
// Host: attack handles any player used (or our own press ran with): not offered to another friend again.
Dword gAtkTakenHandles[8] = {};
int gAtkTakenNext = 0;
bool AtkTaken(Dword handle) {
    if (handle == 0) return false;
    for (Dword h : gAtkTakenHandles)
        if (h == handle) return true;
    return false;
}
void NoteAtkTaken(Dword handle) {
    if (handle == 0 || AtkTaken(handle)) return;
    gAtkTakenHandles[gAtkTakenNext++ % 8] = handle;
}
// Friend: (boss, command) pairs the host said another player took (RC_TAKEN); our own prompt for them is left out.
rc_rules::RcTakenSet gTaken;
rc_rules::TakenBack gTakenBack;        // friend side: offers the host took back
rc_rules::PromptOwners gPromptOwners;  // whose prompts our own game shows
rc_rules::SpentAttacks gSpentAttacks;  // friend side: attacks whose command was taken
constexpr Qword kTakenLife = 120;  // 2 s
// Friend: our press counter (words[3] of a use packet); host: the numbers seen per player.
Word gUseSeqOut = 0;
rc_rules::RcUseSeqRing gUseSeqSeen[kPlayerCount];
// Friend: our last use of a command on a host-run enemy (our own copy of its attack keeps offering it: left out a while).
Word gOwnUseNet = 0;
Word gOwnUseCmd = 0;
Qword gOwnUseTick = 0;
constexpr Qword kOwnUseQuiet = 180;  // 3 s
Qword gAtkSentAt[kPlayerCount] = {};
AtkWatchNote gAtkWatch[kPlayerCount];

rc_rules::HelpCalls gHelp;  // host: the commands that go round now
rc_rules::LeapTurn gLeap;   // our own turn at Groundshaker's Leap
struct OwnPrompt {          // a command that goes round and that our own game shows us by itself
    Ptr target = 0;
    Word cmd = 0;
    Word part = 0;          // part + 1
    bool onAttack = false;
    Qword tick = 0;
    bool Now(Qword now) const { return target != 0 && now - tick <= 1; }
    bool Shows(Ptr boss, Dword command, Qword now) const { return Now(now) && target == boss && cmd == command; }
};
OwnPrompt gOwnPrompt;
OwnPrompt gToldPrompt;      // friend: what the host was told last, and when

// Host: Stunt Dodge (rc_rules::RcStartsOneMove). The gliders take turns by a word all of them share (teamwork block 51, +4);
// every dodge that ends turns it, so two dodges of one stunt would turn it back.
struct Stunt {
    Ptr object = 0;
    Qword since = 0;
};
Stunt gStunts[2];
Ptr gStuntJoined = 0;  // while a later press of a running stunt runs: this object doesn't start its move anew
struct StuntTurn {
    Dword* word = nullptr;
    Dword from = 0;
    bool turned = false;
    Qword since = 0;
};
StuntTurn gStuntTurn;
constexpr Ptr kRvaTeamwork = 0x2AE75D0, kRvaTeamworkCount = 0x2AE7650;  // {id, address} each 16 bytes (exe+0x3F6DF0)
constexpr Dword kGliderTeam = 51;

Dword cAtkOffersSent = 0;
Dword cAtkLogLines = 0;
Dword cAtkAttached = 0;
Dword cAtkFaults = 0;
Dword cHeldBack = 0;
Dword cOfferPackets = 0;
Dword cOffersApplied = 0;
Dword cUsesSent = 0;
Dword cUsesRun = 0;
Dword cUsesRefused = 0;
Dword cOwnListRuns = 0;
Dword cWithdrawn = 0;
Dword cHelped = 0;
Dword cTakenSent = 0, cTakenApplied = 0, cTakenLeftOut = 0, cOwnerLockSkipped = 0, cOwnListFar = 0, cUseDup = 0;
Dword cChainReadFaults = 0;
Dword cCastLogLines = 0;
Dword cWithdrawLogLines = 0;
Dword cFirstDrops = 0;
Dword cOfferLogLines = 0;
Dword cHookLogLines = 0;
Dword cHeldLogLines[kPlayerCount] = {};
Qword gStatsAt = 0;

Ptr gOwnObject = 0;  // friend side: the field object that currently runs its own brain
Qword gOwnStart = 0;
Qword gOwnLastScene = 0;
char gOwnScenePrefix[24] = "";

int gTraceMode = -1;
Dword gTraceLines = 0;
RcSnap gTraceLast;

CallReaction gOrigReaction = nullptr;
bool gShowingHostOffer = false;
// Friend: the chain our Sora was given for a host offer that needs one (0 = none), and when it was last needed.
Dword gGivenChain = 0;
Qword gGivenChainAt = 0;
Dword cChainLogs = 0;  // friend: ShowHostOffer's own trap call is under way (its prompt is the host's)
Dword cLocalAtkDropped = 0;
Dword cLocalAtkKept = 0;

// ---------------------------------------------------------------------------------------------------------------
// Reading game memory
// ---------------------------------------------------------------------------------------------------------------
// Guarded read: false when the address cannot be read.
template <class T>
bool TryRead(Ptr where, T& dst) {
    __try {
        dst = *reinterpret_cast<const T*>(where);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// Unguarded read, for callers that sit inside their own __try or read memory that always exists.
template <class T>
T RawRead(Ptr where) {
    const volatile T* src = reinterpret_cast<const volatile T*>(where);
    return *src;
}

Ptr GameAddr(Ptr rva) { return GameBase() + rva; }

// Turns a game handle into an object address (0 when the handle is not live).
Ptr ResolveHandle(Dword handle) {
    if ((handle >> 31) == 0) return 0;
    const Dword cls = (handle >> 25) & 0x3F;
    const Ptr base = RawRead<Ptr>(GameAddr(kRvaHandleTable) + Ptr(cls) * 8);
    if (base == 0 || base == ~Ptr(0)) return 0;
    return base | (handle & 0x1FFFFFF);
}

Dword MakeHandle(Ptr object) { return reinterpret_cast<CallEncode>(GameAddr(kRvaEncodeHandle))(object); }

// A script argument is a handle to a script object; that object's +4 holds the handle of the actor.
Ptr ActorFromArg(Qword arg) {
    __try {
        const Ptr scriptObj = ResolveHandle(static_cast<Dword>(arg));
        if (scriptObj == 0) return 0;
        return ResolveHandle(RawRead<Dword>(scriptObj + 4));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

const char* ModelName(Ptr actor) {
    __try {
        if (!actor) return "?";
        const Ptr row = RawRead<Ptr>(actor + kActorRow);
        if (!row || !IsObjectEntry(row)) return "?";
        return reinterpret_cast<const char*>(row + 8);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return "?";
    }
}

// Describes the five words of a target-info block into `out` (for the log).
void DescribeInfo(const void* info, char* out, int cap) {
    out[0] = 0;
    if (info == nullptr) return;
    __try {
        const Dword* w = static_cast<const Dword*>(info);
        const Ptr first = ResolveHandle(w[0]);
        const Ptr second = ResolveHandle(w[2]);
        const char* firstName = first ? ModelName(first) : "-";
        const char* secondName = second ? ModelName(second) : "-";
        std::snprintf(out, cap, "actor %08X (%s), part %u, second %08X (%s), then %08X %08X", w[0], firstName, w[1],
                      w[2], secondName, w[3], w[4]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        std::snprintf(out, cap, "unreadable");
    }
}

bool HasPrefix(const char* text, const char* prefix) {
    for (; *prefix; ++prefix, ++text)
        if (*text != *prefix) return false;
    return true;
}

// Does this offer contain `cmd`?
bool OfferHolds(const OfferNote& offer, Word cmd) {
    if (cmd == 0) return false;
    if (offer.callNo == 165) return offer.words[1] == cmd;
    return std::find(offer.words, offer.words + 4, cmd) != offer.words + 4;
}

// Friend: is `cmd` of boss `bossNet` among the host's offers to us of the last `life` frames?
bool HostOffersUs(Word bossNet, Word cmd, Qword life) {
    for (const OfferNote& r : gRecvOffers)
        if (r.bossNet != 0 && r.bossNet == bossNet && gTick - r.tick <= life && OfferHolds(r, cmd)) return true;
    return false;
}

// The note for an offer of (boss, call, slot) among `notes`: the same one again, else a free or stale one, else the
// oldest.
OfferNote& OfferSlotIn(OfferNote (&notes)[kRecvSlots], Word bossNet, Word callNo, const Word* words) {
    const Word slotKey = callNo == 165 ? words[0] : 0;
    OfferNote* pick = nullptr;
    for (OfferNote& r : notes)
        if (r.bossNet == bossNet && r.callNo == callNo && (callNo == 165 ? r.words[0] : 0) == slotKey) return r;
    for (OfferNote& r : notes)
        if (r.bossNet == 0 || gTick - r.tick > kPressLifeOnce) return r;
    for (OfferNote& r : notes)
        if (!pick || r.tick < pick->tick) pick = &r;
    return *pick;
}

// Friend: the note for the host's offer of (boss, call, slot).
OfferNote& RecvSlotFor(Word bossNet, Word callNo, const Word* words) {
    return OfferSlotIn(gRecvOffers, bossNet, callNo, words);
}

// Host: of the offers mailed to `player`, the one a use of `cmd` on `bossNet` answers: the newest of that boss that holds
// the command, else the newest of that boss, else none (nullptr).
OfferNote* HeldNoteFor(int player, Word bossNet, Word cmd) {
    OfferNote* withCmd = nullptr;
    OfferNote* ofBoss = nullptr;
    for (OfferNote& r : gHeldBack[player]) {
        if (r.bossNet == 0 || r.bossNet != bossNet) continue;
        if (!ofBoss || r.tick > ofBoss->tick) ofBoss = &r;
        if (OfferHolds(r, cmd) && (!withCmd || r.tick > withCmd->tick)) withCmd = &r;
    }
    return withCmd ? withCmd : ofBoss;
}

bool OfferMatches(const OfferNote& offer, Word bossNet, Word callNo, const Word* words) {
    if (offer.bossNet != bossNet || offer.callNo != callNo) return false;
    return std::equal(offer.words, offer.words + 4, words);
}

// Mails one must-arrive packet to player `dest` on the reliable channel; the host is player 0. gPacketSeq / gLastUseSeq
// stay as a second guard.
void Mail(int dest, PacketKind kind, Word bossNet, Word bossInst, Word callNo, const Word* words) {
    Wire w;
    w.magic = kWireMagic;
    w.version = kWireVersion;
    w.build = NetLinkBuild();
    w.kind = kind;
    w.seq = ++gPacketSeq;
    w.bossNet = bossNet;
    w.bossInst = bossInst;
    w.callNo = callNo;
    std::memcpy(w.words, words, sizeof w.words);
    ReliableSendNoted("reaction", dest, &w, static_cast<int>(sizeof w));
}

void WithdrawOffers(Word bossNet, int keep, const char* why);  // below: shared offers, a press took the others back

// ---------------------------------------------------------------------------------------------------------------
// Who is who
// ---------------------------------------------------------------------------------------------------------------
bool IsMainFriend(int player) { return !PartyPlayersEnabled() || player == PartyPlayersCanonicalPeer(); }

// An enemy's prompt that belongs to nobody in particular (its script offers it to "the player": with one brain the
// host's Sora, unless aggro.cpp pointed the script at a copy) goes to every player near it, first press wins
// (OfferToNearPlayers), with two players too: kept in the host's menu only, the friend would never get an enemy
// script's prompt.
bool RcTakenOn() {
    const bool on = SessionSettingInt("KH2COOP_RC_TAKEN", 1) != 0;
    return on;
}
bool RcUseSeqOn() {
    const bool on = SessionSettingInt("KH2COOP_RC_USE_SEQ", 1) != 0;
    return on;
}
bool RcChainLockOnly() {
    const bool on = SessionSettingInt("KH2COOP_RC_CHAIN_LOCK_ONLY", 1) != 0;
    return on;
}

bool SharedOffers() {
    const bool two = SessionSettingInt("KH2COOP_SHARED_RC_TWO", 1) != 0;
    return PartyPlayersEnabled() || two;
}

int MainFriendId() { return PartyPlayersEnabled() ? PartyPlayersCanonicalPeer() : 1; }

bool IsFriendId(int player) { return player > kHostId && player < kPlayerCount; }
// The party's size is only a maximum: a place nobody has taken gets no mail (the link refuses it and logs a fault).
bool SeatIsEmpty(int player) { return NetLinkPartyOnline() && !(NetLinkPartyMask() & (1u << player)); }

// The actor of the Sora copy that stands for `player` in our game (0 if there is none).
Ptr CopyActorOf(int player) {
    if (IsMainFriend(player)) return ProxyCloneActor();
    if (player < 0) return 0;
    return PartyPlayerForPeer(static_cast<unsigned>(player));
}

// Which friend does this actor stand for? -1 when it is nobody's copy.
int FriendBehindCopy(Ptr actor) {
    if (!actor) return -1;
    if (actor == ProxyCloneActor()) return MainFriendId();
    const int peer = PartyPeerForActor(actor);
    return IsFriendId(peer) ? peer : -1;
}

// Who is the actor: kHostId for our own Sora, a friend's id for their copy, -1 for anyone else.
int PlayerBehindActor(Ptr actor) {
    if (!actor) return -1;
    if (actor == RawRead<Ptr>(GameAddr(kListHead))) return kHostId;
    return FriendBehindCopy(actor);
}

// Remember that `boss` just offered a command (reusing its slot, else the stalest one).
void MarkBossBusy(Ptr boss) {
    int pick = -1;
    for (int i = 0; i < kBossSlots; ++i) {
        if (gBusyBoss[i] == boss) {
            pick = i;
            break;
        }
    }
    if (pick < 0) {
        pick = 0;
        for (int i = 1; i < kBossSlots; ++i)
            if (gBusyAt[i] < gBusyAt[pick]) pick = i;
    }
    gBusyBoss[pick] = boss;
    gBusyAt[pick] = gTick;
}

// The chain a follow-up command belongs to (its entry's +0x22), 0 = none.
Dword CmdChain(Dword cmd) {
    __try {
        const Ptr entry = reinterpret_cast<CallCmdEntry>(GameAddr(kRvaCmdEntry))(cmd);
        return entry && (RawRead<Dword>(entry + 0xC) & 0x40) != 0 ? RawRead<Word>(entry + 0x22) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

bool CmdIsChainFollowUp(Dword cmd) {
    __try {
        const Ptr entry = reinterpret_cast<CallCmdEntry>(GameAddr(kRvaCmdEntry))(cmd);
        return entry && (RawRead<Dword>(entry + 0xC) & 0x40) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (cChainReadFaults++ < 5) LogLine("reaction sync: reading command %u's table entry failed (exception)", cmd);
        return true;  // unknown: keep the old lock
    }
}

// Newest friend press that stops a press of `cmd` on `boss` by anybody except `player` (-1 means any friend).
bool HoldIsOver(const PressNote& note) { return rc_rules::RcHoldIsOver(note.announced, note.held, gTick - note.tick); }

const PressNote* EarlierFriendPress(Ptr boss, Dword cmd, int player, bool anyCmdWhileHeld) {
    const PressNote* newest = nullptr;
    for (int i = 0; i < kPlayerCount; ++i) {
        const PressNote& r = gFriendPress[i];
        const bool sameBoss = r.boss != 0 && r.boss == boss;
        if (!sameBoss || r.player == player) continue;
        if (!rc_rules::RcKeepsAway(r.cmd, cmd, r.held && anyCmdWhileHeld)) continue;
        if (gTick - r.tick > kPressLife || HoldIsOver(r)) continue;
        if (!newest || r.tick > newest->tick) newest = &r;
    }
    return newest;
}

// Decides whose offer this is. `source` is the actor that made it; `reason` is set to a log fragment.
// Returns kHostId (our Sora), a friend's id, or kScriptSeesId.
// Is `cmd` a chain follow-up (its table entry has flag 0x40, as JudgeAttack reads it)?
bool CmdIsChainFollowUp(Dword cmd);

int OfferOwner(Ptr source, Dword cmd, const char*& reason) {
    const int stepping = PlayerBehindActor(HeldStepActor());
    if (stepping >= 0) {
        reason = stepping == kHostId ? "it moves our Sora and offers it to them" : "it moves their copy and offers it to them";
        return stepping;
    }
    const int grabbed = PlayerBehindActor(GrabShareHookedActor(source, true));
    if (grabbed >= 0) {
        reason = grabbed == kHostId ? "it holds our Sora" : "it holds their copy";
        return grabbed;
    }
    const bool hostRecent = gHostPress.boss == source && gTick - gHostPress.tick <= kFollowLife;
    const PressNote* friendRecent = nullptr;
    for (int i = 0; i < kPlayerCount; ++i) {
        const PressNote& r = gFriendPress[i];
        if (r.boss == 0 || r.boss != source) continue;
        if (gTick - r.tick > kFollowLife || !IsFriendId(r.player)) continue;
        if (!friendRecent || r.tick > friendRecent->tick) friendRecent = &r;
    }
    const bool recent = hostRecent || friendRecent;
    if (recent && RcChainLockOnly() && !CmdIsChainFollowUp(cmd)) {
        // a command that is not a chain follow-up goes to everybody near the boss again
        ++cOwnerLockSkipped;
        static unsigned logs = 0;
        if (logs++ < 20)
            LogLine("reaction sync: command %u of %s is not a chain follow-up: the 'used a command just before' owner "
                "lock is skipped (%u so far)", cmd, ModelName(source), cOwnerLockSkipped);
    } else if (recent) {
        const bool hostNewer = hostRecent && (!friendRecent || gHostPress.tick >= friendRecent->tick);
        reason = hostNewer ? "our player used a command on it just before" : "they used a command on it just before";
        return hostNewer ? kHostId : friendRecent->player;
    }
    if (HasPrefix(ModelName(source), "F_EH060")) {
        const int hooked = PlayerBehindActor(GrabShareHookedActor(source, false));
        if (hooked == kHostId)
            reason = "it hooked our Sora in this room (shield break)";
        else if (hooked > 0)
            reason = "it hooked their copy in this room (shield break)";
        else
            reason = "";
        return hooked;
    }
    return kScriptSeesId;
}

// ---------------------------------------------------------------------------------------------------------------
// Attack objects that carry a reaction command
// ---------------------------------------------------------------------------------------------------------------
// Steps through the active attacks: pass 0 to get the first, then the previous result to get the next. 0 = no more.
Ptr NextLiveAttack(Ptr from) {
    Ptr cur = from;
    for (int hops = 1024; hops > 0; --hops) {
        cur = cur ? ResolveHandle(RawRead<Dword>(cur + kAtkLinkAt)) : RawRead<Ptr>(GameAddr(kRvaAttackHead));
        if (cur == 0) return 0;
        if (RawRead<Dword>(cur + kAtkFlagsAt) & kAtkLiveBit) return cur;
    }
    return 0;
}

float SquaredGap(Ptr attack, Ptr copy) {
    float sum = 0;
    for (int axis = 0; axis < 3; ++axis) {
        const float delta = RawRead<float>(attack + kAtkPosAt + 4 * axis) - RawRead<float>(copy + kCopyDrawPos + 4 * axis);
        sum += delta * delta;
    }
    return sum;
}

// The actor that a script object names (its second word, as every trap_obj call reads it); 0 = none that is in the room.
Dword ActorOfScriptObject(Dword object) {
    Dword named = 0;
    const Ptr at = ResolveHandle(object);
    if (!at || !TryRead(at + 4, named) || named == 0) return 0;
    const Ptr actor = ResolveHandle(named);
    __try {
        Ptr a = RawRead<Ptr>(GameAddr(kListHead));
        for (int n = 0; a && n < 512; ++n, a = ResolveHandle(RawRead<Dword>(a + kNextActor)))
            if (a == actor) return named;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return 0;
}

// The handle of the attack that carries `cmd` for `boss` and lies nearest to `copy` (0 if none). The attack we offered
// last is preferred while it is still live: an ended one can still read as that command and boss, and running the
// command with it faults the boss's script on its missing receiver.
Dword FindCarrierAttack(Ptr boss, Dword cmd, Ptr copy, const AtkOfferNote& lastOffer) {
    __try {
        const Ptr prev = ResolveHandle(lastOffer.attack);
        if (prev && lastOffer.cmd == cmd && (RawRead<Dword>(prev + kAtkFlagsAt) & kAtkLiveBit) &&
            RawRead<Dword>(prev + kAtkCmdAt) == cmd && ResolveHandle(RawRead<Dword>(prev + kAtkOwnerAt)) == boss)
            return lastOffer.attack;
        Ptr nearest = 0;
        float nearestGap = 0;
        Ptr a = NextLiveAttack(0);
        while (a) {
            const bool mine = RawRead<Dword>(a + kAtkCmdAt) == cmd && ResolveHandle(RawRead<Dword>(a + kAtkOwnerAt)) == boss;
            if (mine) {
                const float gap = SquaredGap(a, copy);
                if (!nearest || gap < nearestGap) {
                    nearest = a;
                    nearestGap = gap;
                }
            }
            a = NextLiveAttack(a);
        }
        return nearest ? MakeHandle(nearest) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// Can the copy `player` press `cmd` of `attack` right now? `meShape` is the copy's collision shape.
ReachVerdict JudgeAttack(Ptr attack, int cmd, Ptr player, const void* meShape) {
    const Ptr entry = reinterpret_cast<CallCmdEntry>(GameAddr(kRvaCmdEntry))(cmd);
    if (!entry) return kVerdictNoEntry;
    const Dword entryFlags = RawRead<Dword>(entry + 0xC);
    if (RawRead<Dword>(GameAddr(kAntiInBattle)) != 0 && (entryFlags & 0x10) == 0) return kVerdictMode;
    if (entryFlags & 0x40) {
        const bool windowOpen = (RawRead<Dword>(player + kSoraFlags) & kBitChainWindow) != 0;
        if (!windowOpen) return kVerdictChain;
        if (RawRead<Dword>(player + kSoraChain) != RawRead<Word>(entry + 0x22)) return kVerdictChain;
    }
    if (reinterpret_cast<CallCmdUsable>(GameAddr(kRvaCmdUsable))(entry, player) == 0) return kVerdictUnusable;
    alignas(16) Dword box[12] = {};
    box[1] = RawRead<Dword>(attack + kAtkRadiusAt);
    box[2] = RawRead<Dword>(attack + kAtkHeightAt);
    float centre[4];
    for (int k = 0; k < 4; ++k)
        centre[k] = RawRead<float>(attack + kAtkPosAt + 4 * k) + RawRead<float>(attack + kAtkShiftAt + 4 * k);
    std::memcpy(&box[6], centre, sizeof centre);
    const Byte touches = reinterpret_cast<CallShapesMeet>(GameAddr(kRvaShapesMeet))(box, meShape);
    return touches ? kVerdictOk : kVerdictFar;
}

// The scan itself; the caller wraps it in a __try.
void ScanAttacksForCopy(int to, Ptr copy) {
    AtkWatchNote& watch = gAtkWatch[to];
    const Ptr body = reinterpret_cast<CallCollision>(GameAddr(kRvaCollision))(copy, 1, -1);
    if (body == 0) return;
    alignas(16) Dword meShape[16] = {};
    reinterpret_cast<CallShapeOf>(GameAddr(kRvaShapeOf))(meShape, copy, body);
    bool reported = false;
    for (Ptr a = NextLiveAttack(0); a; a = NextLiveAttack(a)) {
        const Dword cmd = RawRead<Dword>(a + kAtkCmdAt);
        if (cmd == 0 || cmd > 0xFFFF) continue;
        const Ptr owner = ResolveHandle(RawRead<Dword>(a + kAtkOwnerAt));
        Word instance = 0;
        const Word netId = owner ? HostWorldNetIdOf(owner, &instance) : 0;
        if (netId == 0) continue;
        const ReachVerdict verdict = JudgeAttack(a, static_cast<int>(cmd), copy, meShape);
        const Dword handle = MakeHandle(a);
        if (!reported) {
            reported = true;
            const bool differs = handle != watch.handle || static_cast<int>(verdict) != watch.verdict;
            if (differs && cAtkLogLines < 80) {
                ++cAtkLogLines;
                LogLine("reaction sync: %s's attack %08X carries command %u: for player %d's copy %s (copy chain %u, "
                    "window %u)",
                    ModelName(owner), handle, cmd, to + 1, kVerdictText[verdict], RawRead<Dword>(copy + kSoraChain),
                    (RawRead<Dword>(copy + kSoraFlags) >> 21) & 1);
            }
            watch.handle = handle;
            watch.verdict = verdict;
        }
        if (verdict != kVerdictOk || handle == gAtkUsed[to] || AtkTaken(handle)) continue;
        AtkOfferNote& offered = gAtkOffered[to].For(handle);
        const bool fresh = offered.bossNet != netId || offered.cmd != cmd || offered.attack != handle ||
                           gTick - offered.tick > kOfferLife;
        offered.bossNet = netId;
        offered.bossInst = instance;
        offered.cmd = static_cast<Word>(cmd);
        offered.attack = handle;
        offered.receiver = RawRead<Dword>(a + kAtkReceiverAt);
        if (fresh) offered.receiverActor = ActorOfScriptObject(offered.receiver);
        offered.tick = gTick;
        if (rc_rules::RcGoesRound(cmd)) gHelp.Shown(netId, instance, static_cast<Word>(cmd), 0, true, to, gTick);
        if (fresh || gTick - gAtkSentAt[to] >= kResendGap) {
            const Word words[4] = {1, static_cast<Word>(cmd), 1, 0};
            Mail(to, kPktOffer, netId, instance, 165, words);
            gAtkSentAt[to] = gTick;
            ++cAtkOffersSent;
        }
        if (fresh && cAtkLogLines < 80) {
            ++cAtkLogLines;
            LogLine("reaction sync: %s's attack %08X offers command %u to player %d's copy: sent to them (as a slot 1 "
                "offer)",
                ModelName(owner), handle, cmd, to + 1);
        }
        return;
    }
    if (!reported) watch = AtkWatchNote{};
}

// Host, every frame: looks for an attack carrying a command that friend `to` could press with its copy now.
void OfferAttackCommandsTo(int to, Ptr copy) {
    if (!copy || !IsFriendId(to)) return;
    __try {
        ScanAttacksForCopy(to, copy);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (cAtkFaults++ == 0) LogLine("reaction sync: checking the attacks' commands for the copy failed (exception)");
    }
}

// All friend copies in our game: the main friend's first, then the extra players'.
void PresentAttackCommands() {
    OfferAttackCommandsTo(MainFriendId(), ProxyCloneActor());
    const unsigned extras = PartyPlayersExtraCount();
    for (unsigned k = 0; k < extras; ++k) {
        const int peer = PartyPlayersExtraPeer(k);
        if (!IsFriendId(peer)) continue;
        OfferAttackCommandsTo(peer, PartyPlayerForPeer(static_cast<unsigned>(peer)));
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Game calls that may fault
// ---------------------------------------------------------------------------------------------------------------
void FillTargetInfo(Ptr boss, Word part, Dword attack) {
    reinterpret_cast<CallTargetInit>(GameAddr(kRvaTargetInit))(gTargetInfo);
    const Dword partIndex = part ? part - 1 : 0;
    reinterpret_cast<CallTargetSet>(GameAddr(kRvaTargetSet))(gTargetInfo, boss, partIndex);
    if (attack) {
        gTargetInfo[1] = 0;
        gTargetInfo[2] = attack;
    }
}

Dword* GliderTurn() {
    const Dword n = RawRead<Dword>(GameAddr(kRvaTeamworkCount));
    for (Dword i = 0; i < n && i < 8; ++i)
        if (RawRead<Dword>(GameAddr(kRvaTeamwork) + i * 16) == kGliderTeam)
            return reinterpret_cast<Dword*>(RawRead<Ptr>(GameAddr(kRvaTeamwork) + i * 16 + 8) + 4);
    return nullptr;
}

void StuntBegins(Ptr object) {
    Stunt* s = nullptr;
    for (Stunt& c : gStunts)
        if (c.object == object) s = &c;
    if (s && rc_rules::RcJoinsMove(gTick - s->since, GrabShareHookedActor(object, true) != 0)) {
        gStuntJoined = object;
        return;
    }
    if (!s) s = gStunts[0].since <= gStunts[1].since ? &gStunts[0] : &gStunts[1];
    *s = {object, gTick};
    Dword* const turn = GliderTurn();
    gStuntTurn = {turn, turn ? *turn : 0, false, gTick};
}

// Host, every frame: the turn goes on once for each stunt, however many players dodge in it.
void KeepStuntTurn() {
    if (!gStuntTurn.word) return;
    if (gTick - gStuntTurn.since > rc_rules::kRcMoveLife || GliderTurn() != gStuntTurn.word) {
        gStuntTurn = StuntTurn();
        return;
    }
    const Dword now = *gStuntTurn.word;
    if (now != gStuntTurn.from) {
        gStuntTurn.turned = true;
    } else if (gStuntTurn.turned && now <= 1) {
        *gStuntTurn.word = 1 - now;
        LogLine("reaction sync: a second player's stunt is over: the gliders' turn stays with %u", 1 - now);
    }
}

void EndReaction() {
    gStuntJoined = 0;
    DodgeShareEnds();
    AllyMovesCommand(false);
    ThreatCommandEnds();
}

// The game's own reaction event, with what we note around it. A caller that catches a fault calls EndReaction itself.
void RunReaction(Ptr boss, Ptr user, Dword cmd, void* info) {
    ThreatCommandBegins(boss, user);
    AllyMovesCommand(true);
    if (gIsHost && rc_rules::RcStartsOneMove(cmd)) StuntBegins(boss);
    if (gIsHost && rc_rules::RcSavesItsPlayer(cmd)) DodgeShareBegins(boss, user);
    gOrigReaction(boss, user, cmd, info);
    EndReaction();
}

// Fires the boss's reaction event with `copy` as the user. false if the game code faulted.
// The game writes a command's target into the player who carries it out before anything else (exe+0x3D709E), and boss
// scripts read it back from the player (trap_btlobj_target). Without it the Thresholder's 67 films an empty object and
// the host crashes.
bool FireReaction(Ptr boss, Ptr copy, Dword cmd, Word part, Dword attack) {
    __try {
        FillTargetInfo(boss, part, attack);
        std::memcpy(reinterpret_cast<void*>(copy + kPlayerTarget), gTargetInfo, kTargetInfoSize);
        if (attack) ++cAtkAttached;
        RunReaction(boss, copy, cmd, gTargetInfo);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        EndReaction();
        return false;
    }
}

// Our field Sora; 0 for the few frames the game's list head is another object (a story cutscene's start, a Game Over).
Ptr OwnFieldSora() {
    const Ptr sora = RawRead<Ptr>(GameAddr(kListHead));
    return sora && ProxyIsFieldPlayer(sora) ? sora : 0;
}

// Calls a script trap while the script's player pointer is our own Sora, then restores the pointer. False (nothing
// called) while the list head is not our field Sora.
bool CallTrapAsHostSora(void* fn, Qword* args) {
    const Ptr own = OwnFieldSora();
    if (!own) return false;
    Ptr* playerSlot = reinterpret_cast<Ptr*>(GameAddr(kPlayer));
    const Ptr previous = *playerSlot;
    *playerSlot = own;
    __try {
        reinterpret_cast<CallScriptTrap>(fn)(args);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    *playerSlot = previous;
    return true;
}

bool CallTrap(void* fn, Qword* args) {
    __try {
        reinterpret_cast<CallScriptTrap>(fn)(args);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Host: carry out a friend's press
// ---------------------------------------------------------------------------------------------------------------
const char* RefusalText(bool haveBoss, bool haveCopy, bool offered, bool listed, bool hostFirst, const PressNote* other,
                        Dword cmd) {
    if (!haveBoss) return "no such boss now";
    if (!haveCopy) return "no Sora copy of theirs";
    if (!offered) return "not offered to them lately";
    if (!listed) return "not one of the commands offered";
    if (hostFirst)
        return gHostPress.cmd == cmd ? "our player used it first"
                                     : "our player used a command on it first and a script still holds them";
    if (other)
        return other->cmd == cmd ? "another friend used it first"
                                 : "another friend used a command on it and a script still holds them";
    return "a second press of the same command (the first one runs)";
}

bool ActorPlace(Ptr actor, float (&out)[3]);
bool PlayerNearBoss(int player, const float (&bossAt)[3], float& gap, float range = gRcRange);
void AnnounceTaken(Word bossNet, Word bossInst, Word cmd, int winner, Dword attack);
void TellPress(Word bossNet, Word bossInst, Word cmd, int player);

// The player's body in our game: our own field Sora or their copy.
Ptr ActorOfPlayer(int player) { return player == kHostId ? OwnFieldSora() : CopyActorOf(player); }

// Host: a press of `player` ran on the boss: what the others learn of it.
void PressRan(Word bossNet, Word bossInst, Word cmd, int player, Dword attack) {
    if (rc_rules::RcOnceForAll(cmd)) gHelp.Used(bossNet, cmd, gTick, player);
    if (rc_rules::RcSavesItsPlayer(cmd)) return;
    if (rc_rules::RcIsHammered(cmd)) return TellPress(bossNet, bossInst, cmd, player);
    WithdrawOffers(bossNet, player, player == kHostId ? "our player used it first" : "another player used it first");
    AnnounceTaken(bossNet, bossInst, cmd, player, attack);
}

// Host: does this press only go along with what the boss's script does with another player? Then it is none of the boss's
// commands of its own: no note of it, or the script would take the one who helps for the one it holds.
bool PressesAlong(Ptr boss, Dword cmd, Ptr presser) {
    if (!rc_rules::RcIsHammered(cmd)) return false;
    const Ptr held = CommandShareHeldBy(boss);
    return held != 0 && held != presser;
}

Dword BossMotion(Ptr boss) {
    Dword motion = 0;
    TryRead<Dword>(boss + kSoraMotion, motion);
    return motion;
}

// A friend used a command on an ally of ours: ours does it, with their copy as the player it is done for.
void CarryOutAllyUse(UseNote& use) {
    use.waiting = false;
    static Qword last[kPlayerCount];
    const Ptr ally = AllyMovesOurs(use.bossNet), copy = CopyActorOf(use.player);
    if (!ally || !copy || rc_rules::RcIsRepeat(use.cmd, gTick - last[use.player])) {
        ++cUsesRefused;
        LogLine("reaction sync: player %d's command %u on our ally %X not run: %s", use.player + 1, use.cmd, use.bossNet,
            !ally ? "it is not here now" : !copy ? "no Sora copy of theirs" : "a second press");
        return;
    }
    last[use.player] = gTick;
    const bool ran = FireReaction(ally, copy, use.cmd, use.part, 0);
    if (ran) ++cUsesRun;
    LogLine("reaction sync: player %d used command %u of our ally %s: %s", use.player + 1, use.cmd, ModelName(ally),
        ran ? "ours does it for them" : "failed (exception)");
}

// ---- The Mushroom XIII games (rc_rules::MushroomStarts) ----
rc_rules::MushroomStarts gMushroomStarts;

// Our mushrooms that still wait for their "Start" (neutral). A room has one, or a few.
int WaitingMushrooms(Ptr (&out)[4]) {
    int n = 0;
    __try {
        Ptr actor = RawRead<Ptr>(GameAddr(kListHead));
        for (int i = 0; actor && i < 512 && n < 4; ++i) {
            if (RawRead<Dword>(actor + ::kh2coop::actor_field::kTeam) == 1 && HasPrefix(ModelName(actor), "M_EX350")) out[n++] = actor;
            const Dword next = RawRead<Dword>(actor + kNextActor);
            actor = next ? ResolveHandle(next) : 0;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return n;
}

// Friend: does this mushroom of ours play in the host's game already? (There it is an enemy then.)
bool HostMushroomPlays(Ptr ours) {
    HostEnemy hosts[64];
    const int n = HostWorldHostEnemies(hosts, 64);
    const Word serial = HostWorldSpawnSerial(ours);
    Ptr row = 0;
    Dword id = 0;
    if (!serial || !TryRead<Ptr>(ours + kActorRow, row) || !IsObjectEntry(row) || !TryRead<Dword>(row, id)) return false;
    for (int i = 0; i < n; ++i)
        if (hosts[i].serial == serial && hosts[i].objId == id) return true;
    return false;
}

// Host: a friend pressed "Start" on a mushroom that waits here too: ours starts, and theirs follow it (StartMushrooms).
void CarryOutMushroomUse(UseNote& use) {
    use.waiting = false;
    Ptr waiting[4], mushroom = 0;
    for (int i = WaitingMushrooms(waiting) - 1; i >= 0; --i)
        if (HostWorldSpawnSerial(waiting[i]) == use.bossNet) mushroom = waiting[i];
    const Ptr copy = CopyActorOf(use.player);
    const Ptr user = copy ? copy : OwnFieldSora();
    const bool ran = mushroom && user && FireReaction(mushroom, user, rc_rules::kMushroomStart, 0, 0);
    ++(ran ? cUsesRun : cUsesRefused);
    if (ran) MissionShareCommandStarted(rc_rules::kMushroomStart);
    LogLine("reaction sync: player %d started the mushroom of spawn record %u: %s", use.player + 1, use.bossNet,
        ran ? "ours starts" : !mushroom ? "ours doesn't wait for a start (now)" : "not done");
}

// Friend: our player pressed "Start". The host's mushroom starts first and ours follows it; without that, ours had no
// mushroom of the host's to follow and was put out of sight until the host pressed too. false = ours starts right here.
bool FriendStartsMushroom(Ptr target, Dword command) {
    if (command != rc_rules::kMushroomStart || !HasPrefix(ModelName(target), "M_EX350") || !HostWorldHostPresent()) return false;
    const Word serial = HostWorldSpawnSerial(target);
    if (!serial || HostMushroomPlays(target)) return false;
    if (RcUseSeqOn() && ++gUseSeqOut == 0) ++gUseSeqOut;
    const Word words[4] = {static_cast<Word>(command), 1, 0, RcUseSeqOn() ? gUseSeqOut : Word{0}};
    Mail(kHostId, kPktUse, serial, 0, kUseOnMushroom, words);
    ++cUsesSent;
    LogLine("reaction sync: we pressed Start on %s (spawn record %u): sent to the host, whose mushroom starts first",
        ModelName(target), serial);
    return true;
}

// Friend, every frame: a mushroom that plays in the host's game and still waits in ours starts here too, whoever pressed.
void StartMushrooms() {
    if (!HostWorldHostPresent()) return;
    const Ptr own = OwnFieldSora();
    Ptr waiting[4];
    const int n = own ? WaitingMushrooms(waiting) : 0;
    for (int i = 0; i < n; ++i) {
        const Ptr ours = waiting[i];
        if (!HostMushroomPlays(ours) || !gMushroomStarts.Now(MakeHandle(ours), WorldRoomInstance(), gTick)) continue;
        Byte target[kTargetInfoSize];  // our player didn't press it: what they aim at stays
        std::memcpy(target, reinterpret_cast<const void*>(own + kPlayerTarget), sizeof target);
        const bool ran = FireReaction(ours, own, rc_rules::kMushroomStart, 0, 0);
        std::memcpy(reinterpret_cast<void*>(own + kPlayerTarget), target, sizeof target);
        if (ran) MissionShareCommandStarted(rc_rules::kMushroomStart);
        LogLine("reaction sync: the host's %s plays (spawn record %u): ours %s", ModelName(ours), HostWorldSpawnSerial(ours),
            ran ? "starts too" : "failed to start (exception)");
    }
}

void CarryOutUse(UseNote& use) {
    if (use.ally) return CarryOutAllyUse(use);
    if (use.mushroom) return CarryOutMushroomUse(use);
    const Ptr boss = HostWorldHostActor(use.bossNet, use.bossInst);
    const bool mainFriend = IsMainFriend(use.player);
    const Ptr copy = CopyActorOf(use.player);
    // A command that goes round: the press counts as the press of the player whose game shows it by itself.
    const rc_rules::HelpCall* call = rc_rules::RcGoesRound(use.cmd) ? gHelp.Find(use.bossNet, use.cmd, gTick) : nullptr;
    const bool helps = call && call->holder != use.player && !use.fromOwnList;
    const int holder = helps ? call->holder : use.player;
    const Ptr user = helps ? ActorOfPlayer(holder) : copy;

    const AtkOfferNote atkNote = gAtkOffered[holder].Newest(use.bossNet, use.cmd);
    static const OfferNote kNoOffer{};
    OfferNote* heldNote = HeldNoteFor(use.player, use.bossNet, use.cmd);  // what was mailed to this player's copy
    const OfferNote& held = heldNote ? *heldNote : kNoOffer;
    const bool viaAttack = atkNote.bossNet == use.bossNet && atkNote.cmd == use.cmd && gTick - atkNote.tick <= kPressLifeOnce;
    const Qword heldLife = held.callNo == 165 ? kPressLifeOnce : kPressLife;
    const bool offered = use.fromOwnList || viaAttack || helps || (held.bossNet == use.bossNet && gTick - held.tick <= heldLife);
    const bool listed = use.fromOwnList || viaAttack || helps || OfferHolds(held, use.cmd);
    const bool everybodys = rc_rules::RcSavesItsPlayer(use.cmd), hammered = rc_rules::RcIsHammered(use.cmd);
    const bool hostFirst = boss != 0 && gHostPress.boss == boss &&
                           rc_rules::RcKeepsAway(gHostPress.cmd, use.cmd, gHostPress.held && use.fromOwnList) &&
                           gTick - gHostPress.tick <= kPressLife && !HoldIsOver(gHostPress);
    const PressNote* other = EarlierFriendPress(boss, use.cmd, use.player, use.fromOwnList);
    const PressNote& mine = gFriendPress[use.player];
    const bool repeat = boss != 0 && mine.boss == boss && mine.cmd == use.cmd && mine.part == use.part &&
                        rc_rules::RcIsRepeat(use.cmd, gTick - mine.pressTick);  // not mine.tick: RefreshIfHeld refreshes it every frame

    // Another player's OTHER command still runs on the boss: this press goes on when that one ends.
    const bool busy = boss && copy && offered && listed && !repeat && (hostFirst || other) &&
                      (!hostFirst || gHostPress.cmd != use.cmd) && (!other || other->cmd != use.cmd);
    if (busy) {
        const Dword motion = BossMotion(boss);
        if (use.since == 0) {
            use.since = gTick;
            use.motion = motion;
            LogLine("reaction sync: player %d's command %u on host#%u waits: another player's command still runs on it",
                use.player + 1, use.cmd, use.bossNet);
        }
        if (rc_rules::RcPressWaits(true, gTick - use.since, motion == use.motion)) return;
    }
    use.waiting = false;

    if (rc_rules::RcOnceForAll(use.cmd) && gHelp.UsedLately(use.bossNet, use.cmd, gTick)) {
        ++cFirstDrops, ++cUsesRefused;
        LogLine("reaction sync: player %d's command %u on host#%u not run: somebody pressed it already, once is enough", use.player + 1,
            use.cmd, use.bossNet);
        return;
    }
    if (rc_rules::RcFreesHeld(use.cmd) && !use.fromOwnList && !viaAttack && !call) {
        ++cUsesRefused;
        LogLine("reaction sync: player %d's command %u on host#%u not run: nobody needs it any more", use.player + 1, use.cmd, use.bossNet);
        return;
    }
    const bool refuse = !boss || !copy || !user || rc_rules::RcTooLate(use.cmd, BossMotion(user)) || !offered || !listed || hostFirst || other || repeat;
    if (refuse) {
        if (hostFirst || other) ++cFirstDrops;
        ++cUsesRefused;
        const char* reason = RefusalText(boss != 0, copy != 0, offered, listed, hostFirst, other, use.cmd);
        LogLine("reaction sync: player %d's command %u on host#%u not run: %s", use.player + 1, use.cmd, use.bossNet, reason);
        return;
    }

    if (use.fromOwnList) {  // log only: some commands reach farther than RC_RANGE (TWTNW cylinders, Xaldin 649)
        float bossAt[3], gap = -1.0f;
        if (ActorPlace(boss, bossAt) && !PlayerNearBoss(use.player, bossAt, gap)) {
            ++cOwnListFar;
            static unsigned logs = 0;
            if (logs++ < 30)
                LogLine("reaction sync: player %d's own-list command %u on host#%u: not near the boss by our measure "
                    "(gap %.0f, range %.0f, or they are down): run anyway (log only)", use.player + 1, use.cmd,
                    use.bossNet, gap, gRcRange);
        }
    }

    const Dword attack = FindCarrierAttack(boss, use.cmd, user, atkNote);
    // An attack's command needs its attack: the boss's script asks it who took the attack (trap_attack_rc_receiver,
    // which reads the attack's +0x114) and faults on none. A friend's game can show such a command after the host's
    // attack is gone (its own copy's attack still carries it) and send it as one of its own list.
    // A script offer of the same command counts only when it is newer than the attack's.
    const bool scriptOffer = !helps && held.bossNet == use.bossNet && gTick - held.tick <= heldLife && OfferHolds(held, use.cmd);
    // The friend's word counts too: our own note is gone once somebody took the command (AttackOffers::Taken).
    const bool attackCommand = (helps && call->onAttack) || (use.ofAttack && !scriptOffer) || (atkNote.bossNet == use.bossNet && atkNote.cmd == use.cmd &&
                                                             (!scriptOffer || atkNote.tick >= held.tick));
    const Qword age = gTick - atkNote.tick;
    const bool late = !attack && attackCommand && age <= kLateAttackPress && atkNote.attack != gAtkUsed[holder] &&
                      !AtkTaken(atkNote.attack) && ResolveHandle(atkNote.receiver) != 0;
    if (!attack && attackCommand && !late) {
        ++cUsesRefused;
        LogLine("reaction sync: player %d's command %u on host#%u not run: an attack's command, and that attack is gone "
            "in our game%s", use.player + 1, use.cmd, use.bossNet, use.fromOwnList ? " (they sent it from their game's own list)" : "");
        return;
    }
    if ((late || (attack && attack == atkNote.attack)) &&
        rc_rules::ReceiverGone(atkNote, ActorOfScriptObject(atkNote.receiver))) {
        ++cUsesRefused;
        LogLine("reaction sync: player %d's command %u on host#%u not run: what it was for is gone in our game (%llu frames "
            "after the offer)", use.player + 1, use.cmd, use.bossNet, age);
        return;
    }
    const bool along = helps || PressesAlong(boss, use.cmd, copy);  // asked before the press: it can hook its own player
    gLateReceiver = late ? atkNote.receiver : 0;
    const bool ran = FireReaction(boss, user, use.cmd, helps ? call->part : use.part, attack);
    gLateReceiver = 0;
    if (!ran) {
        LogLine("reaction sync: running player %d's command %u on %s failed (exception)", use.player + 1, use.cmd,
            ModelName(boss));
        return;
    }
    ++cUsesRun;
    if (const Dword used = late ? atkNote.attack : attack; used && !hammered) {
        gAtkUsed[holder] = used;
        if (!everybodys) NoteAtkTaken(used);
    }
    if (use.fromOwnList) ++cOwnListRuns;
    if (helps) ++cHelped;
    if (!along) {
        PressNote& note = gFriendPress[use.player];
        note = PressNote();
        note.boss = boss;
        note.cmd = use.cmd;
        note.tick = note.pressTick = gTick;
        note.part = use.part;
        note.player = use.player;
    }
    if (!hammered && !use.fromOwnList && heldNote && OfferHolds(*heldNote, use.cmd)) heldNote->tick = 0;  // only the offer it used
    PressRan(use.bossNet, use.bossInst, use.cmd, use.player, attack);

    const char* origin = use.fromOwnList ? " (from its game's own list)" : viaAttack ? " (an attack's, we offered)" : "";
    char attackText[32] = "";
    if (attack) std::snprintf(attackText, sizeof attackText, " and our attack %08X", attack);
    if (late) std::snprintf(attackText, sizeof attackText, ", %llu frames late", age);
    if (helps) std::snprintf(attackText, sizeof attackText, ", for player %d", holder + 1);
    const int shownPart = attack ? 0 : (use.part ? use.part - 1 : 0);
    LogLine("reaction sync: player %d used command %u of our %s%s, part %d%s: its script goes on with their Sora copy%s as "
        "the user",
        use.player + 1, use.cmd, ModelName(boss), origin, shownPart, attackText, helps ? " beside the one it holds" : mainFriend ? "" : " (an extra copy)");
}

// While a script holds the player, a press record is refreshed every frame so that it stays "held".
void RefreshIfHeld(PressNote& note, Ptr player, const char* whose) {
    note.held = false;
    if (note.boss == 0 || player == 0 || gTick - note.tick > kPressLife) return;
    if (!GrabShareScriptHolds(player)) return;
    if (!note.announced)
        LogLine("reaction sync: command %u on %s stays %s while a script holds them (the other player's press on it is "
            "dropped or waits until they are let go)",
            note.cmd, ModelName(note.boss), whose);
    note.held = note.announced = true;
    note.tick = gTick;
}

// ---------------------------------------------------------------------------------------------------------------
// The detour on the reaction event
// ---------------------------------------------------------------------------------------------------------------
// Friend side: our Sora pressed a command on a boss whose brain runs on the host. true = fully handled here.
bool FriendPressed(Ptr target, Ptr user, Dword command, void* info) {
    Word instance = 0;
    const Word netId = HostWorldBoundTo(target, &instance);
    const char* model = ModelName(target);
    const bool hostOffered = HostOffersUs(netId, static_cast<Word>(command), kPressLifeOnce);
    if (netId == 0) return false;

    if (!hostOffered && gFieldOwnBrain && HasPrefix(model, "F_")) {
        gOwnObject = target;
        gOwnStart = gOwnLastScene = gTick;
        std::snprintf(gOwnScenePrefix, sizeof gOwnScenePrefix, "re_");
        size_t len = 3;
        for (int i = 0; i < 20 && model[i]; ++i)
            gOwnScenePrefix[len++] = static_cast<char>(std::tolower(static_cast<unsigned char>(model[i])));
        gOwnScenePrefix[len] = 0;
        LogLine("reaction sync: we used command %u of our %s (bound to host#%u), not offered by the host: our %s runs "
            "its own brain for it (one player at a time doesn't apply to moves)",
            command, model, netId, model);
        gOrigReaction(target, user, command, info);
        return true;
    }

    Dword part = 0, attackHandle = 0;
    if (info) {
        TryRead<Dword>(reinterpret_cast<Ptr>(info) + 4, part);
        TryRead<Dword>(reinterpret_cast<Ptr>(info) + 8, attackHandle);
    }
    const Word partPlusOne = part < 0xFFFF ? static_cast<Word>(part + 1) : 0;
    Word useSeq = 0;
    if (RcUseSeqOn()) {
        if (++gUseSeqOut == 0) ++gUseSeqOut;  // 0 = "no sequence"
        useSeq = gUseSeqOut;
    }
    // our own prompt, whatever the host offers for another held player: this press is for ourselves
    const bool ownList = !hostOffered || gOwnPrompt.Shows(target, command, gTick);
    const Word words[4] = {static_cast<Word>(command), static_cast<Word>(ownList ? 1 : 0), partPlusOne, useSeq};
    char text[200];
    DescribeInfo(info, text, sizeof text);
    LogLine("reaction sync: our target info for command %u: %s", command, text);
    Mail(kHostId, kPktUse, netId, instance, attackHandle ? kUseOfAttack : Word{0}, words);
    gOwnUseNet = netId;
    gOwnUseCmd = static_cast<Word>(command);
    gOwnUseTick = gTick;
    ++cUsesSent;
    LogLine("reaction sync: we used command %u of our %s (bound to host#%u)%s: sent to the host, whose boss goes "
        "on with it",
        command, model, netId, ownList ? ", from our game's own list" : "");
    return true;
}

// Friend side: our Sora pressed a command on an ally the host drives (Riku's Dark Aura): the host's own ally does it, and
// ally_moves.cpp shows it everywhere. Ours has no brain, so what its script starts here would never go on.
bool FriendPressedAlly(Ptr target, Dword command, void* info) {
    if (!AllyMovesIsAlly(target) || !HostWorldSkipAi(target)) return false;
    Dword part = 0;
    if (info) TryRead<Dword>(reinterpret_cast<Ptr>(info) + 4, part);
    if (RcUseSeqOn() && ++gUseSeqOut == 0) ++gUseSeqOut;
    const Word words[4] = {static_cast<Word>(command), 1, part < 0xFFFF ? static_cast<Word>(part + 1) : Word{0},
                           RcUseSeqOn() ? gUseSeqOut : Word{0}};
    Mail(kHostId, kPktUse, static_cast<Word>(AllyMovesObjectId(target)), 0, kUseOnAlly, words);
    ++cUsesSent;
    LogLine("reaction sync: we used command %u of the ally %s: sent to the host, whose ally does it", command, ModelName(target));
    return true;
}

// The latest script offers (which way each of the host's commands came). A script offer kept for our own Sora writes
// nothing else with two players.
struct ScriptOfferNote {
    Ptr boss = 0;
    Dword cmd = 0;
    std::uint64_t tick = 0;
    const char* whose = nullptr;  // the way it went (one of the fixed texts below): a new way is logged again
};
ScriptOfferNote gScriptOffers[16];
int gScriptOfferNext = 0;
unsigned cScriptOfferLogs = 0, cPressSourceLogs = 0;

void NoteScriptOffer(Ptr boss, Dword cmd, const char* whose) {
    for (ScriptOfferNote& n : gScriptOffers)
        if (n.boss == boss && n.cmd == cmd && n.whose == whose) {
            n.tick = gTick;
            return;
        }
    gScriptOffers[gScriptOfferNext++ % 16] = {boss, cmd, gTick, whose};
    if (cScriptOfferLogs++ < 60)
        LogLine("reaction sync: %s's script offers command %u: %s", ModelName(boss), static_cast<unsigned>(cmd), whose);
}

bool ScriptOfferedLately(Ptr boss, Dword cmd) {
    for (const ScriptOfferNote& n : gScriptOffers)
        if (n.boss == boss && n.cmd == cmd && gTick - n.tick <= 120) return true;
    return false;
}

// Host side: our Sora pressed a command. true = a friend got there first, so the press is dropped (or waits).
bool HostPressed(Ptr target, Dword command, void* info) {
    if (const PressNote* earlier = EarlierFriendPress(target, command, -1, true)) {
        Word instance = 0;
        const Word netId = HostWorldNetIdOf(target, &instance);
        if (earlier->cmd != command && netId != 0) {
            Dword part = 0, attackHandle = 0;
            if (info) {
                TryRead<Dword>(reinterpret_cast<Ptr>(info) + 4, part);
                TryRead<Dword>(reinterpret_cast<Ptr>(info) + 8, attackHandle);
            }
            gHostLater = {netId, instance, command, static_cast<Word>(part < 0xFFFF ? part + 1 : 0),
                          attackHandle && ResolveHandle(attackHandle) ? attackHandle : 0, gTick, BossMotion(target)};
            LogLine("reaction sync: our command %u on %s waits: a friend's command still runs on it", command,
                ModelName(target));
            return true;
        }
        ++cFirstDrops;
        LogLine("reaction sync: our command %u on %s dropped: the friend used %s first", command, ModelName(target),
            earlier->cmd == command ? "it" : "a command on it and a script still holds the copy");
        return true;
    }
    if (!PressesAlong(target, command, OwnFieldSora())) {
        gHostPress = PressNote();
        gHostPress.boss = target;
        gHostPress.cmd = command;
        gHostPress.tick = gTick;
        gHostPress.pressTick = gTick;
    }
    if (SharedOffers()) {
        Word targetInstance = 0;
        const Word targetNet = HostWorldNetIdOf(target, &targetInstance);
        Dword attackHandle = 0;
        if (info && TryRead<Dword>(reinterpret_cast<Ptr>(info) + 8, attackHandle) && attackHandle != 0 &&
            ResolveHandle(attackHandle) == 0)
            attackHandle = 0;
        PressRan(targetNet, targetInstance, static_cast<Word>(command), kHostId, attackHandle);
    }
    char text[200];
    DescribeInfo(info, text, sizeof text);
    LogLine("reaction sync: our own command %u on %s: target info %s", command, ModelName(target), text);
    if (cPressSourceLogs++ < 60)
        LogLine("reaction sync: our command %u on %s came %s", command, ModelName(target),
            ScriptOfferedLately(target, command) ? "from its script's offer" : "from no script offer (an attack's or its own list)");
    return false;
}

// Host: our Sora pressed a command that goes round. true = done here: it ran for the friend whom the boss holds, or it comes
// too late. false = it is our own (the boss holds us, or nobody).
bool HostHelped(Ptr target, Dword command) {
    if (!rc_rules::RcGoesRound(command)) return false;
    const Word cmd = static_cast<Word>(command);
    Word instance = 0;
    const Word netId = HostWorldNetIdOf(target, &instance);
    if (netId == 0) return false;
    const bool ownPrompt = gOwnPrompt.Shows(target, command, gTick);  // the boss holds us (too)
    // A friend's press can free us in the moment before ours: ours would start the escape anew.
    if (rc_rules::RcOnceForAll(cmd) &&
        (ownPrompt ? gHelp.UsedByAnother(netId, cmd, kHostId, gTick) : gHelp.UsedLately(netId, cmd, gTick))) {
        ++cFirstDrops;
        LogLine("reaction sync: our command %u on %s dropped: somebody pressed it already, once is enough", command, ModelName(target));
        return true;
    }
    if (ownPrompt) return false;
    const rc_rules::HelpCall* call = gHelp.Find(netId, cmd, gTick);
    if (!call || call->holder == kHostId) return false;
    const int holder = call->holder;
    const Ptr user = ActorOfPlayer(holder);
    const Dword attack = user && call->onAttack ? FindCarrierAttack(target, cmd, user, gAtkOffered[holder].Newest(netId, cmd)) : 0;
    if (!user || rc_rules::RcTooLate(cmd, BossMotion(user)) || (call->onAttack && !attack) || !FireReaction(target, user, cmd, call->part, attack)) {
        LogLine("reaction sync: our command %u on %s for player %d not run", command, ModelName(target), holder + 1);
        return true;
    }
    ++cHelped;
    LogLine("reaction sync: we used command %u of our %s for player %d: its script goes on with them as the user", command,
        ModelName(target), holder + 1);
    PressRan(netId, instance, cmd, kHostId, attack);
    return true;
}

// Host, every frame: our own press that waited for a friend's command to end.
void CarryOutHostLater() {
    if (gHostLater.since == 0) return;
    const HostLater later = gHostLater;
    const Ptr boss = HostWorldHostActor(later.bossNet, later.bossInst);
    const Ptr own = OwnFieldSora();
    const bool same = boss && own && BossMotion(boss) == later.motion && (!later.attack || ResolveHandle(later.attack));
    const bool busy = boss && EarlierFriendPress(boss, later.cmd, -1, true) != nullptr;
    if (rc_rules::RcPressWaits(busy, gTick - later.since, same)) return;
    gHostLater = HostLater();
    if (busy || !same) {
        ++cFirstDrops;
        LogLine("reaction sync: our command %u on host#%u dropped: %s", later.cmd, later.bossNet,
            busy && same ? "the friend used a command on it and a script still holds the copy" : "the boss went on");
        return;
    }
    __try {
        FillTargetInfo(boss, later.part, later.attack);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    if (!HostPressed(boss, later.cmd, gTargetInfo)) FireReaction(boss, own, later.cmd, later.part, later.attack);
}

void __fastcall DetourReaction(Ptr target, Ptr user, Dword command, void* info) {
    if (TalkVoteOnReaction(target, user, command)) return;  // our story-talk vote's Agree (talk_vote.cpp)
    if (gActive && RikuHoldOnCommand(target, user, command)) return;
    if (gActive && target && user && user == RawRead<Ptr>(GameAddr(kListHead))) {
        if (CoopOn() && NetLinkPlayerCount() > 1) PressFlash(NetLinkPlayerId());
        if (gIsHost) {
            if (HostHelped(target, command) || HostPressed(target, command, info)) return;
            RunReaction(target, user, command, info);
            RideMovesOurs(target, command);
            return;
        } else if (HostWorldSkipsBrain(target)) {
            if (FriendPressed(target, user, command, info)) return;
        } else if (FriendPressedAlly(target, command, info) || FriendStartsMushroom(target, command)) {
            return;
        }
        RideMovesOurs(target, command);
    }
    gOrigReaction(target, user, command, info);
}

// ---------------------------------------------------------------------------------------------------------------
// Diagnostic trace of our Sora's reaction state
// ---------------------------------------------------------------------------------------------------------------
// Reads the current state (no guard of its own: the caller has a __try). `grab` tells whether a grab is going on.
RcSnap SnapshotRc(Ptr sora, bool& grab) {
    Ptr menu = RawRead<Ptr>(sora + kSoraMenu);
    if (menu < 0x10000 || (menu & 7) != 0 || menu > 0x7FFFFFFFFFFFull) menu = 0;
    const Dword flags = RawRead<Dword>(sora + kSoraFlags);
    RcSnap snap;
    snap.chain = RawRead<Dword>(sora + kSoraChain);
    snap.flags = flags & (kBitChainWindow | kBitTriggerOffer | kBitGrab);
    snap.motion = RawRead<Dword>(sora + kSoraMotion);
    snap.slot = menu ? RawRead<Word>(menu + kMenuSlot1) : 0;
    grab = (flags & kBitGrab) != 0;
    return snap;
}

// A motion can offer a command to the player while it plays (motion trigger 0x14; e.g. the "Counter" of a Sora held by
// Scar, 524). The game hands it to the one player it knows, so the copy of a held friend would put the friend's escape
// into OUR menu: their own Sora plays the same motion in their game and gets it there.
constexpr Ptr kRvaMotionTrigger = 0x40D810;
const Byte kMotionTriggerPrologue[10] = {0x40, 0x53, 0x57, 0x48, 0x83, 0xEC, 0x58, 0x48, 0x8B, 0x05};
constexpr Byte kTriggerOffersCommand = 0x14;
using CallMotionTrigger = void(__fastcall*)(Ptr trigger, Ptr state);
CallMotionTrigger gOrigMotionTrigger = nullptr;

// Our own Sora's motion offers us a command (exe+0x40D9B4: of the actor that holds him, else of himself). One that goes round
// is noted for the others. true: somebody has pressed it for us already, it isn't shown any more.
bool HeldPromptIsOver(Ptr trigger, Ptr actor) {
    const Word cmd = RawRead<Word>(trigger + 6);
    if (!rc_rules::RcFreesHeld(cmd) || !actor || actor != RawRead<Ptr>(GameAddr(kListHead)) || !CoopOn()) return false;
    const bool grabbed = (RawRead<Dword>(actor + kSoraFlags) & kBitGrab) != 0;
    const Ptr target = grabbed ? RawRead<Ptr>(actor + kActorHeldBy) : 0;
    if (!target) {
        static unsigned logs = 0;
        if (logs++ < 10) LogLine("reaction sync: our motion offers command %u, but nobody holds us in our game: the others can't help", cmd);
        return false;
    }
    const Word netId = gIsHost ? HostWorldNetIdOf(target, nullptr) : HostWorldBoundTo(target, nullptr);
    if (netId == 0) return false;
    if (rc_rules::RcOnceForAll(cmd) && (gIsHost ? gHelp.UsedLately(netId, cmd, gTick) : gTaken.Has(netId, cmd, gTick))) return true;
    const Dword part = RawRead<Byte>(trigger + 5) >= 2 ? RawRead<Word>(trigger + 8) : 0;
    gOwnPrompt = {target, cmd, static_cast<Word>(part + 1), false, gTick};
    return false;
}

void __fastcall DetourMotionTrigger(Ptr trigger, Ptr state) {
    if (RawRead<Byte>(trigger + 4) == kTriggerOffersCommand && FriendBehindCopy(RawRead<Ptr>(state + 0x10)) >= 0) {
        static Word last = 0;
        const Word cmd = RawRead<Word>(trigger + 6);
        if (cmd != last) LogLine("reaction sync: command %u of another player's motion is theirs, not ours", cmd);
        last = cmd;
        return;
    }
    if (gActive && RawRead<Byte>(trigger + 4) == kTriggerOffersCommand && HeldPromptIsOver(trigger, RawRead<Ptr>(state + 0x10))) return;
    gOrigMotionTrigger(trigger, state);
}

void TraceReactionState() {
    if (gTraceMode < 0) {
        gTraceMode = SettingInt("KH2COOP_RC_TRACE", 1);
        LogLine("rc trace: %s (our Sora's reaction chain and slot 1)", gTraceMode ? "on" : "off");
    }
    if (gTraceMode == 0 || gTraceLines >= 600) return;
    __try {
        const Ptr sora = RawRead<Ptr>(GameAddr(kListHead));
        if (sora == 0) return;
        bool grab = false;
        const RcSnap now = SnapshotRc(sora, grab);
        const bool unchanged = now.chain == gTraceLast.chain && now.flags == gTraceLast.flags &&
                               now.slot == gTraceLast.slot && (!grab || now.motion == gTraceLast.motion);
        if (unchanged) {
            gTraceLast.motion = now.motion;
            return;
        }
        gTraceLast = now;
        ++gTraceLines;
        LogLine("rc trace: our Sora motion %u%s, chain +0x638 %u, window (bit 21) %d, trigger offer (bit 17) %d, slot 1 "
            "override command %u",
            now.motion, grab ? " (in a grab)" : "", now.chain, (now.flags >> 21) & 1, (now.flags >> 17) & 1, now.slot);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        gTraceMode = 0;
        LogLine("rc trace: a read failed: the trace is off from now on");
    }
}

// Friend: a follow-up command (its entry's flag 0x40, e.g. the Dancer's 113 after 112, the Samurai's 302 after 301,
// M_EX850's 528 / 586 after 481) is taken only by a Sora whose chain window is open (+0x18C bit 21) on that chain
// (+0x638 = the entry's +0x22: the game's own check, exe+0x407B40). With one brain the host runs the first command
// with our copy, so the host's copy has that chain and our own Sora does not: our presses of the host's offer would do
// nothing. While the host offers us such a command, our Sora gets the chain its copy has there; ReleaseGivenChain
// takes it back once the offer is gone.
void GiveChainFor(Word cmd) {
    if (cmd == 0) return;
    const Ptr sora = OwnFieldSora();
    if (!sora) return;
    __try {
        const Ptr entry = reinterpret_cast<CallCmdEntry>(GameAddr(kRvaCmdEntry))(cmd);
        if (!entry || !(RawRead<Dword>(entry + 0xC) & 0x40)) return;
        const Dword chain = RawRead<Word>(entry + 0x22);
        if (!chain) return;
        const Dword flags = RawRead<Dword>(sora + kSoraFlags);
        const bool fresh = gGivenChain != chain;
        *reinterpret_cast<volatile Dword*>(sora + kSoraChain) = chain;
        *reinterpret_cast<volatile Dword*>(sora + kSoraFlags) = flags | kBitChainWindow;
        gGivenChain = chain;
        gGivenChainAt = gTick;
        if (fresh && cChainLogs++ < 30)
            LogLine("reaction sync: the host offers us follow-up command %u: our Sora is given its chain (%u) as the host's "
                "copy of it has", static_cast<unsigned>(cmd), chain);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Host: a friend is held and needs this command pressed: into our own menu with it, as a friend's game does with our offers.
void ShowHelpToOurselves(Ptr boss, Word cmd) {
    void* trap = ScriptCensusTrapReal(1, 165);
    if (!trap) return;
    Qword args[16] = {kArgIntTag | 1, kArgIntTag | cmd, kArgAddrTag | MakeHandle(boss), kArgIntTag | 1};
    GiveChainFor(cmd);
    gShowingHostOffer = true;
    CallTrapAsHostSora(trap, args);
    gShowingHostOffer = false;
}

// Friend: feed one of the host's fresh offers into our own command menu by running the game's script trap. false: it
// could not be shown (dropped).
bool ShowOneHostOffer(const OfferNote& offer) {
    const Ptr boss = HostWorldBoundActor(offer.bossNet, offer.bossInst);
    void* trap = ScriptCensusTrapReal(1, offer.callNo);
    if (!boss || !trap || !HostWorldSkipsBrain(boss)) return true;  // not here right now: kept for its life
    if (RawRead<Ptr>(GameAddr(kPlayer)) == 0) return true;  // a scene just took our player off the field: no menu to put it in
    Qword args[16] = {};
    const Qword bossArg = kArgAddrTag | MakeHandle(boss);
    if (offer.callNo == 237) {
        for (int i = 0; i < 4; ++i) args[i] = kArgIntTag | offer.words[i];
        args[4] = bossArg;
    } else {
        args[0] = kArgIntTag | offer.words[0];
        args[1] = kArgIntTag | offer.words[1];
        args[2] = bossArg;
        args[3] = kArgIntTag | offer.words[2];
    }
    for (int i = 0; i < (offer.callNo == 237 ? 4 : 1); ++i) GiveChainFor(offer.callNo == 237 ? offer.words[i] : offer.words[1]);
    gShowingHostOffer = true;
    const bool shown = CallTrap(trap, args);
    gShowingHostOffer = false;
    if (shown) ++cOffersApplied;
    return shown;
}

// Every frame after the offers were shown: the chain given for an offer that is gone goes back (only if it is still ours).
void ReleaseGivenChain() {
    if (!gGivenChain || gGivenChainAt == gTick) return;
    const Ptr head = RawRead<Ptr>(GameAddr(kListHead));
    if (head && !ProxyIsFieldPlayer(head)) return;  // another object at the list head: taken back when Sora is there again
    const Ptr sora = head;
    Dword flags = 0, chain = 0;
    if (sora && TryRead<Dword>(sora + kSoraFlags, flags) && TryRead<Dword>(sora + kSoraChain, chain) && chain == gGivenChain) {
        *reinterpret_cast<volatile Dword*>(sora + kSoraFlags) = flags & ~kBitChainWindow;
        *reinterpret_cast<volatile Dword*>(sora + kSoraChain) = 0;
    }
    gGivenChain = 0;
}

// Friend: every fresh offer of the host's goes into our menu (the game keeps the stronger one of a slot).
void ShowHostOffer() {
    for (OfferNote& offer : gRecvOffers) {
        if (offer.bossNet == 0 || gTick - offer.tick > kOfferLife) continue;
        if (ShowOneHostOffer(offer)) continue;
        offer.bossNet = 0;
        LogLine("reaction sync: putting the host's offer into our menu failed (exception); dropped");
    }
}

// Desync log, friend: the host offers us a command (a fresh offer of a boss our copy is bound to) while our own
// command menu does not offer it (exe+0x2A10620+0xB42, the reaction command offered). Key P<n>; the host owns the
// offer. Call 237 (trap_command_override_top: the Lingering Will's lock, Escape and Fall) fills the menu's four rows
// instead, so it never shows there and is not compared.
void NoteRcDesync() {
    constexpr std::uintptr_t kOfferedAt = 0xB42;  // u16 in the command menu: the reaction command offered
    static bool open = false;
    Word expected = 0;
    bool anyOffer = false, holds = false;
    const Word offered = RawRead<Word>(GameAddr(::kh2coop::offsets::kExe_2A10620 + kOfferedAt));
    for (const OfferNote& r : gRecvOffers) {
        if (r.bossNet == 0 || gTick - r.tick > kOfferLife || !HostWorldBoundActor(r.bossNet, r.bossInst)) continue;
        const Word first = r.callNo == 165 ? r.words[1] : Word{0};
        if (first == 0) continue;
        anyOffer = true;
        if (!expected) expected = first;
        holds = holds || OfferHolds(r, offered);
    }
    const bool differs = anyOffer && !holds && DesyncGateOpen();
    if (!differs && !open) return;
    open = differs;
    char key[8];
    std::snprintf(key, sizeof key, "P%u", NetLinkPlayerId() + 1u);
    std::uint32_t age = 0;
    if (DesyncDiffers(desync::Domain::Reaction, key, differs, DesyncRoomInstance(), age)) {
        char o[12], h[12];
        std::snprintf(o, sizeof o, "%u", static_cast<unsigned>(offered));
        std::snprintf(h, sizeof h, "%u", static_cast<unsigned>(expected));
        DesyncNote(desync::Domain::Reaction, key, o, h, static_cast<int>(NetLinkPlayerId()), age);
    }
}

// Friend: hand the field object back to the host's brain once it has gone quiet, been unbound, or run too long.
void ReleaseOwnObjectIfDone() {
    const char* why = nullptr;
    if (!HostWorldBoundTo(gOwnObject, nullptr))
        why = "no longer bound";
    else if (gTick - gOwnLastScene > kOwnQuiet)
        why = "its scenes are over";
    else if (gTick - gOwnStart > kOwnLimit)
        why = "time limit";
    if (!why) return;
    LogLine("reaction sync: our %s goes back to the host's brain (%s, after %llu frames)", ModelName(gOwnObject), why,
        static_cast<unsigned long long>(gTick - gOwnStart));
    gOwnObject = 0;
}

// Does our triangle prompt show `cmd` of this enemy?
bool PromptIsOf(Word bossNet, Word cmd) {
    if (!PressFlashPromptIs(cmd)) return false;
    return (!gIsHost && HostOffersUs(bossNet, cmd, kOfferLife)) || gPromptOwners.MayBe(cmd, bossNet, gTick);
}

// The offer packet handler, friend side.
void TakeOfferPacket(const Wire& w) {
    if (w.callNo == 0 && w.words[0] != 0) {  // "taken": another player used this command on this boss
        if (!RcTakenOn() || w.bossNet == 0) return;
        if (w.words[1] != 0 && PromptIsOf(w.bossNet, w.words[0])) PressFlashTaken(w.words[1] - 1u);
        gTakenBack.Note(w.bossNet, w.bossInst, w.words[0], w.seq, gTick);
        gTaken.Add(w.bossNet, w.words[0], gTick + kTakenLife);
        for (OfferNote& r : gRecvOffers)
            if (r.bossNet == w.bossNet && OfferHolds(r, w.words[0])) r.bossNet = 0;
        ++cTakenApplied;
        static unsigned logs = 0;
        if (logs++ < 40)
            LogLine("reaction sync: the host says another player took command %u of host#%u: our own prompt for it is "
                "left out for 2 s (%u so far)", w.words[0], w.bossNet, cTakenApplied);
        return;
    }
    if (w.callNo == 0) {  // the host took our offers of this boss back: another player used it first
        bool had = false;
        if (w.words[1] == 0) gTakenBack.Note(w.bossNet, w.bossInst, 0, w.seq, gTick);  // else "taken" names the command
        for (OfferNote& r : gRecvOffers)
            if (w.bossNet != 0 && r.bossNet == w.bossNet && !(w.words[1] != 0 && rc_rules::OfferOnlySaves(r.callNo, r.words))) {
                r.bossNet = 0;
                had = true;
            }
        if (!had) return;
        if (cOfferLogLines < 40) {
            ++cOfferLogLines;
            LogLine("reaction sync: the host's offer from host#%u is withdrawn (another player used it first, or we "
                "are out of range): gone from our menu",
                w.bossNet);
        }
        return;
    }
    if (w.callNo != 237 && w.callNo != 165) return;
    if (!rc_rules::OfferSlotOk(w.callNo, w.words[0])) return;
    if (gTakenBack.Outdates(w.bossNet, w.bossInst, w.callNo == 237 ? w.words[0] : w.words[1], w.seq, gTick)) return;
    OfferNote& note = RecvSlotFor(w.bossNet, w.callNo, w.words);
    const bool fresh = !OfferMatches(note, w.bossNet, w.callNo, w.words);
    note.bossNet = w.bossNet;
    note.bossInst = w.bossInst;
    note.callNo = w.callNo;
    std::memcpy(note.words, w.words, sizeof note.words);
    note.tick = gTick;
    if (!fresh || cOfferLogLines >= 40) return;
    ++cOfferLogLines;
    if (w.callNo == 237) {
        LogLine("reaction sync: the host's boss host#%u offers us commands %u/%u/%u/%u", w.bossNet, w.words[0], w.words[1],
            w.words[2], w.words[3]);
    } else {
        LogLine("reaction sync: the host's boss host#%u offers us command %u in slot %u", w.bossNet, w.words[1], w.words[0]);
    }
}

// The use packet handler, host side.
void TakeUsePacket(const Wire& w) {
    const unsigned sender = NetLinkReceivePlayerId();
    if (!IsFriendId(static_cast<int>(sender)) || w.seq == gLastUseSeq[sender]) return;
    if (RcUseSeqOn()) {
        rc_rules::RcUseSeqRing& seen = gUseSeqSeen[sender];
        if (seen.Seen(w.words[3])) {  // the same press of that player again (a copy, a late packet)
            ++cUseDup;
            static unsigned logs = 0;
            if (logs++ < 20)
                LogLine("reaction sync: player %u's press number %u of command %u dropped: already seen (%u so far)",
                    sender + 1, w.words[3], w.words[0], cUseDup);
            return;
        }
        seen.Add(w.words[3]);
    }
    UseNote& slot = gPendingUse[sender];
    if (slot.waiting && slot.bossNet == w.bossNet && slot.cmd == w.words[0]) {
        // A connection that stops for a moment hands over several presses at once.
        if (RcUseSeqOn() && rc_rules::RcIsHammered(slot.cmd) && slot.more < 15) ++slot.more;
        return;
    }
    gLastUseSeq[sender] = w.seq;
    slot.bossNet = w.bossNet;
    slot.bossInst = w.bossInst;
    slot.cmd = w.words[0];
    slot.waiting = true;
    slot.fromOwnList = w.words[1] == 1;
    slot.part = w.words[2];
    slot.player = static_cast<int>(sender);
    slot.ofAttack = w.callNo == kUseOfAttack;
    slot.ally = w.callNo == kUseOnAlly;
    slot.mushroom = w.callNo == kUseOnMushroom;
    slot.since = 0;
    slot.more = 0;
}

// Host: the offer belongs to our own Sora. Returns true when it was put into our menu by us.
bool HoldForHostSora(int index, const Qword* args, Ptr boss, Word netId, int seen, const char* why) {
    for (auto& friendNotes : gHeldBack)
        for (OfferNote& held : friendNotes)
            if (netId != 0 && held.bossNet == netId && !(held.callNo == 165 && gHelp.Find(netId, held.words[1], gTick))) held.tick = 0;
    if (seen < 0) return false;
    void* trap = ScriptCensusTrapReal(1, index);
    if (!trap) return false;
    if (!CallTrapAsHostSora(trap, const_cast<Qword*>(args))) return false;  // no field Sora this frame
    if (cHookLogLines++ < 40)
        LogLine("reaction sync: %s offers command %u while its script sees player %d's copy, but %s: put into our menu",
            ModelName(boss), static_cast<unsigned>(index == 237 ? args[0] : args[1]), seen + 1, why);
    return true;
}

// Host: the offer belongs to friend `who`; mail it and keep it out of our menu.
bool HoldForFriend(int index, const Qword* args, Ptr boss, Word netId, Word instance, int who, const char* why) {
    if (netId == 0 || !IsFriendId(who) || !CopyActorOf(who)) return false;
    Word words[4] = {0, 0, 0, 0};
    if (index == 237) {
        for (int i = 0; i < 4; ++i) words[i] = static_cast<Word>(args[i]);
    } else {
        words[0] = static_cast<Word>(args[0]);
        words[1] = static_cast<Word>(args[1]);
        words[2] = static_cast<Word>(args[3]);
    }
    const Word callNo = static_cast<Word>(index);
    OfferNote& held = OfferSlotIn(gHeldBack[who], netId, callNo, words);
    Qword& sentAt = gHeldSentAt[who][&held - gHeldBack[who]];
    const bool fresh = !OfferMatches(held, netId, callNo, words);
    held.bossNet = netId;
    held.bossInst = instance;
    held.callNo = callNo;
    std::memcpy(held.words, words, sizeof words);
    held.tick = gTick;
    ++cHeldBack;
    if (fresh || gTick - sentAt >= kResendGap) {
        Mail(who, kPktOffer, netId, instance, callNo, words);
        sentAt = gTick;
        ++cOfferPackets;
    }
    if (fresh && cHeldLogLines[who] < 40) {  // every friend has its own log budget
        ++cHeldLogLines[who];
        const char* sep = *why ? ", " : "";
        if (callNo == 237)
            LogLine("reaction sync: %s (host#%u) offers commands %u/%u/%u/%u to player %d's copy%s%s: sent to them, not "
                "in our menu",
                ModelName(boss), netId, words[0], words[1], words[2], words[3], who + 1, sep, why);
        else
            LogLine("reaction sync: %s (host#%u) offers command %u in slot %u to player %d's copy%s%s: sent to them, not "
                "in our menu",
                ModelName(boss), netId, words[1], words[0], who + 1, sep, why);
    }
    return true;
}

// Where an actor stands (the same rule as aggro.cpp: a riding actor's drawn place is the true one).
bool ActorPlace(Ptr actor, float (&out)[3]) {
    Dword attached = 0;
    if (!actor || !TryRead<Dword>(actor + kActorAttachedTo, attached)) return false;
    const Ptr at = actor + (attached ? kCopyDrawPos : kActorPos);
    for (int axis = 0; axis < 3; ++axis)
        if (!TryRead<float>(at + 4 * axis, out[axis])) return false;
    return true;
}

// Shared offers: is `player` close enough to the boss (at `bossAt`) to be offered its reaction command? `gap` is the
// distance. A player who is down (or getting up), has no actor here or stands out of range is not near.
bool PlayerNearBoss(int player, const float (&bossAt)[3], float& gap, float range) {
    Ptr actor = 0;
    if (player == kHostId) {
        if (KnockDownIsDown()) return false;
        actor = RawRead<Ptr>(GameAddr(kListHead));
    } else {
        PeerPose pose{};
        if (!NetLinkPlayerNow(static_cast<unsigned>(player), pose) || !pose.hasActor || pose.downed || pose.gettingUp)
            return false;
        actor = CopyActorOf(player);
    }
    float at[3];
    if (!ActorPlace(actor, at)) return false;
    const float dx = at[0] - bossAt[0], dy = at[1] - bossAt[1], dz = at[2] - bossAt[2];
    gap = std::sqrt(dx * dx + dy * dy + dz * dz);
    return gap <= range;
}

// Host, shared offers: takes player `who`'s offer for this boss back (when it is still showing in their game): they get
// a "withdrawn" packet, so their game stops showing it at once instead of after the offer's 15 frames.
// taken: another player used a command on it; what saves only its presser stays (words[1] tells the friend).
void WithdrawOne(int who, Word bossNet, const char* why, bool taken) {
    if (!IsFriendId(who) || bossNet == 0) return;
    // One withdraw packet takes all of that boss's offers off the friend's menu (TakeOfferPacket): our notes of that boss
    // that are still showing there end with it; an older one stays as it was (a script offer of 165 is pressed up to
    // kPressLifeOnce after it).
    Word inst = 0;
    bool live = false;
    for (OfferNote& held : gHeldBack[who]) {
        if (held.bossNet != bossNet || held.tick == 0 || gTick - held.tick > kOfferLife) continue;
        if (taken && rc_rules::OfferOnlySaves(held.callNo, held.words)) continue;
        live = true;
        inst = held.bossInst;
        held.tick = 0;
    }
    if (!live) return;
    const Word none[4] = {0, static_cast<Word>(taken ? 1 : 0), 0, 0};
    Mail(who, kPktOffer, bossNet, inst, 0, none);
    ++cWithdrawn;
    if (cWithdrawLogLines < 60) {
        ++cWithdrawLogLines;
        LogLine("reaction sync: host#%u's offer to player %d's copy withdrawn: %s", bossNet, who + 1, why);
    }
}

// Host, shared offers: somebody (the winner, `keep`) used a command on this boss: everyone else's offer is taken back
// (their press of it would be refused now: CarryOutUse).
void WithdrawOffers(Word bossNet, int keep, const char* why) {
    if (!SharedOffers()) return;
    for (int who = 0; who < kPlayerCount; ++who)
        if (who != keep) WithdrawOne(who, bossNet, why, true);
}

// Host: `winner` used `cmd` on this boss. Every other friend gets a "taken" note (the withdraw packet with the command in
// words[0]): their own-list and attack prompts for it go away at once, and the boss's attack offers to the others end. The
// host's refusal in CarryOutUse stays the authority (a lost packet only leaves the prompt up a little longer).
void AnnounceTaken(Word bossNet, Word bossInst, Word cmd, int winner, Dword attack) {
    if (!RcTakenOn() || !SharedOffers() || bossNet == 0 || cmd == 0) return;
    NoteAtkTaken(attack);
    if (winner != kHostId && PromptIsOf(bossNet, cmd)) PressFlashTaken(static_cast<unsigned>(winner));
    const unsigned players = std::min<unsigned>(NetLinkPlayerCount(), kPlayerCount);
    for (unsigned p = 0; p < players; ++p) {
        const int who = static_cast<int>(p);
        if (!IsFriendId(who) || who == winner || SeatIsEmpty(who)) continue;
        gAtkOffered[who].Taken(bossNet);
        const Word words[4] = {cmd, static_cast<Word>(winner + 1), 0, 0};
        Mail(who, kPktOffer, bossNet, bossInst, 0, words);
        ++cTakenSent;
    }
    static unsigned logs = 0;
    if (logs++ < 40)
        LogLine("reaction sync: command %u of host#%u taken by player %d: the others are told (%u sent so far)", cmd, bossNet,
            winner + 1, cTakenSent);
}

// A press of `player` that everybody's prompt lives on after: it flashes in every game that shows the command.
void TellPress(Word bossNet, Word bossInst, Word cmd, int player) {
    if (player != kHostId && PromptIsOf(bossNet, cmd)) PressFlash(static_cast<unsigned>(player));
    const unsigned players = std::min<unsigned>(NetLinkPlayerCount(), kPlayerCount);
    const Word words[4] = {cmd, static_cast<Word>(player + 1), 0, 0};
    for (unsigned p = 1; p < players; ++p)
        if (static_cast<int>(p) != player && !SeatIsEmpty(static_cast<int>(p))) Mail(static_cast<int>(p), kPktPress, bossNet, bossInst, 0, words);
}

// Host, every frame: what one player's game shows and the others may press for them goes to everybody near the boss or that player.
void OfferHelpCalls() {
    if (!SharedOffers()) return;
    for (const rc_rules::HelpCall& c : gHelp) {
        if (c.boss == 0 || gHelp.Find(c.boss, c.cmd, gTick, rc_rules::HelpCalls::kFresh) != &c) continue;
        const Ptr boss = HostWorldHostActor(c.boss, c.instance), held = ActorOfPlayer(c.holder);
        float bossAt[3], heldAt[3];
        if (!boss || !held || !ActorPlace(boss, bossAt) || !ActorPlace(held, heldAt)) continue;
        const float range = rc_rules::RcHelpRange(c.cmd, gRcRange);
        const Qword args[4] = {1, c.cmd, 0, 1};  // slot 1, as the held player's own prompt; the offer names the boss itself
        char why[48];
        std::snprintf(why, sizeof why, "player %d needs it", c.holder + 1);
        const unsigned players = std::min<unsigned>(NetLinkPlayerCount(), kPlayerCount);
        for (unsigned p = 0; p < players; ++p) {
            const int who = static_cast<int>(p);
            float gap = 0;
            if (who == c.holder || !(PlayerNearBoss(who, bossAt, gap, range) || PlayerNearBoss(who, heldAt, gap, range))) continue;
            if (who == kHostId)
                ShowHelpToOurselves(boss, c.cmd);
            else
                HoldForFriend(165, args, boss, c.boss, c.instance, who, why);
        }
        static Word lastBoss = 0, lastCmd = 0;
        static unsigned logs = 0;
        if ((c.boss != lastBoss || c.cmd != lastCmd) && logs++ < 60)
            LogLine("reaction sync: command %u of our %s goes round: player %d needs it, everybody near may press", c.cmd, ModelName(boss),
                c.holder + 1);
        lastBoss = c.boss, lastCmd = c.cmd;
    }
}

// Friend, every frame: the host learns of a command that only our game shows and that the others may press for us.
void TellOwnPrompt() {
    if (!gOwnPrompt.Now(gTick)) return;
    const bool same = gToldPrompt.target == gOwnPrompt.target && gToldPrompt.cmd == gOwnPrompt.cmd;
    if (same && gTick - gToldPrompt.tick < kResendGap) return;
    Word instance = 0;
    const Word netId = HostWorldBoundTo(gOwnPrompt.target, &instance);
    if (netId == 0 || !HostWorldSkipsBrain(gOwnPrompt.target)) return;
    const Word words[4] = {gOwnPrompt.cmd, gOwnPrompt.part, static_cast<Word>(gOwnPrompt.onAttack), 0};
    Mail(kHostId, kPktShown, netId, instance, 0, words);
    if (!same || gTick - gToldPrompt.tick > kPressLife)
        LogLine("reaction sync: our game shows us command %u of %s (host#%u): the host is told, the others may press it for us",
            gOwnPrompt.cmd, ModelName(gOwnPrompt.target), netId);
    gToldPrompt = gOwnPrompt;
}

// Host: that word from a friend.
void TakeShownPacket(const Wire& w) {
    const int sender = static_cast<int>(NetLinkReceivePlayerId());
    if (!IsFriendId(sender) || w.bossNet == 0 || !rc_rules::RcGoesRound(w.words[0])) return;
    gHelp.Shown(w.bossNet, w.bossInst, w.words[0], w.words[1], w.words[2] != 0, sender, gTick);
}

// Friend: somebody else pressed a command that our prompt shows too.
void TakePressPacket(const Wire& w) {
    if (w.words[1] != 0 && w.words[1] - 1u != NetLinkPlayerId() && PromptIsOf(w.bossNet, w.words[0])) PressFlash(w.words[1] - 1u);
}

// Is another player who stands on his feet near our own Sora?
bool SomebodyNearUs(float range) {
    float ours[3];
    if (!ActorPlace(OwnFieldSora(), ours)) return false;
    const unsigned players = std::min<unsigned>(NetLinkPlayerCount(), kPlayerCount);
    for (unsigned p = 0; p < players; ++p) {
        PeerPose pose{};
        float at[3];
        if (p == NetLinkPlayerId() || !NetLinkPlayerNow(p, pose) || !pose.hasActor || pose.downed || pose.gettingUp) continue;
        if (!ActorPlace(CopyActorOf(static_cast<int>(p)), at)) continue;
        const float dx = at[0] - ours[0], dy = at[1] - ours[1], dz = at[2] - ours[2];
        if (dx * dx + dy * dy + dz * dz <= range * range) return true;
    }
    return false;
}

// Host, shared offers: an offer that belongs to nobody in particular (no grab, no recent press: the script just offers it
// to "the player" it sees) goes to every player who is near the boss, our own player included, and the first one to
// press it wins (CarryOutUse, HostPressed). The player the script sees always gets it, as before. Returns what
// CommandShareHolds returns.
bool OfferToNearPlayers(int index, const Qword* args, Ptr boss, Word netId, Word instance, int seen) {
    if (netId == 0) return false;  // not bound to a world entry: nothing can be mailed, the script's player gets it
    const int scriptPlayer = seen >= 0 ? seen : kHostId;
    float bossAt[3];
    const bool haveBossAt = ActorPlace(boss, bossAt);
    unsigned mask = 0;
    char text[200];
    int len = 0;
    text[0] = 0;
    bool hostIn = false;
    const unsigned players = std::min<unsigned>(NetLinkPlayerCount(), kPlayerCount);
    // places, not players: PlayerNearBoss needs a fresh pose and a friend needs its copy, so an empty place is left out
    rc_rules::RcFacts facts;
    facts.range = rc_rules::RcOfferRange(static_cast<unsigned>(index == 237 ? args[0] : args[1]), gRcRange);
    facts.scriptSeesPlayer = true;
    facts.seenPlayer = scriptPlayer;
    float gaps[kPlayerCount];
    bool nears[kPlayerCount] = {};
    for (unsigned p = 0; p < players; ++p) {
        const int who = static_cast<int>(p);
        gaps[p] = -1.0f;
        nears[p] = haveBossAt && PlayerNearBoss(who, bossAt, gaps[p], facts.range);
        rc_rules::RcPlayerFacts& f = facts.p[p];
        f.present = true;
        f.copyExists = who == kHostId || (IsFriendId(who) && CopyActorOf(who) != 0);
        f.freshPose = gaps[p] >= 0.0f;  // PlayerNearBoss sets the gap only for a usable pose
        f.gap = gaps[p];
    }
    const unsigned recipients = rc_rules::RcRecipients(facts);
    for (unsigned p = 0; p < players; ++p) {
        const int who = static_cast<int>(p);
        const float gap = gaps[p];
        const bool isNear = nears[p];
        const bool included = (recipients >> p) & 1u;
        if (len < static_cast<int>(sizeof text) - 40) {
            if (included && isNear)
                len += std::snprintf(text + len, sizeof text - len, "%sP%d near (%.0f)", len ? ", " : "", who + 1, gap);
            else
                len += std::snprintf(text + len, sizeof text - len, "%sP%d %s", len ? ", " : "", who + 1,
                                     included ? "the script's player" : "out of range");
        }
        if (!included) {  // a held friend's command reaches farther (OfferHelpCalls), and a withdrawal would take it along
            if (!gHelp.AnyOf(netId, gTick)) WithdrawOne(who, netId, "out of range now", false);
            continue;
        }
        mask |= 1u << p;
        if (who == kHostId) {
            hostIn = true;
            continue;
        }
        char why[48];
        if (isNear)
            std::snprintf(why, sizeof why, "near the boss (%.0f away)", gap);
        else
            std::snprintf(why, sizeof why, "its script's player");
        HoldForFriend(index, args, boss, netId, instance, who, why);
    }

    CastNote* note = nullptr;
    for (CastNote& c : gCast)
        if (c.bossNet == netId) note = &c;
    if (!note) note = &gCast[gCastNext++ % kBossSlots];
    const bool fresh = note->bossNet != netId || note->mask != mask || gTick - note->tick > kOfferLife;
    note->bossNet = netId;
    note->mask = mask;
    note->tick = gTick;
    if (fresh && cCastLogLines < 60) {
        ++cCastLogLines;
        LogLine("reaction sync: %s (host#%u) offers command %u to every player near it, the first to press it wins: %s",
            ModelName(boss), netId, static_cast<unsigned>(index == 237 ? args[0] : args[1]), text);
    }

    if (!hostIn) return true;    // our own player is out of range: nothing goes into our menu
    if (seen < 0) return false;  // the script sees our Sora: its own call fills our menu
    void* trap = ScriptCensusTrapReal(1, index);
    if (!trap) return false;
    return CallTrapAsHostSora(trap, const_cast<Qword*>(args));  // false: no field Sora this frame
}

// Is `handle` one of the live attacks, owned by an enemy whose brain runs in the host's game? `netId` gets that enemy's
// world entry; `why` says what failed (for the log).
bool HostRunsAttack(Dword handle, Ptr& owner, Word& netId, const char*& why) {
    const Ptr attack = ResolveHandle(handle);
    why = "no such object";
    if (!attack) return false;
    why = "not a live attack";
    for (Ptr a = NextLiveAttack(0); a; a = NextLiveAttack(a)) {
        if (a != attack) continue;
        owner = ResolveHandle(RawRead<Dword>(a + kAtkOwnerAt));
        netId = owner ? HostWorldBoundTo(owner, nullptr) : 0;
        why = !owner ? "an attack with no owner" : !netId ? "its owner isn't bound to a host enemy"
            : !HostWorldSkipsBrain(owner) ? "its owner runs its own brain here" : "";
        return netId != 0 && HostWorldSkipsBrain(owner);
    }
    return false;
}

// Friend: our game's own prompt for a command that rides on an attack of an enemy the host runs is left out while the
// host's offer of another command for that same enemy is in our menu: our copy of the attack goes on after the host's
// is over, and its prompt would take the stronger slot (1) from the host's script offer (slot 0): at the Dancers,
// triangle would run our own 112 (refused by the host: its attack is gone) and never the host's 113. Without such a
// host offer our own prompt stays (the host judges the press). The game's own scan of the attacks around our Sora
// (exe+0x407B40: each live attack's command at +0x11C, its shape against ours) hands such a prompt to exe+0x408080
// every frame with target info {owner, 0, attack, -1} (exe+0x3BEE00); the detour below leaves it out there.
// Friend: a prompt (own list or on an attack) for a (boss, command) the host said another player took is left out.
bool TakenPromptLeftOut(std::uint32_t command, const void* info) {
    if (!gActive || gIsHost || info == nullptr || gShowingHostOffer || !RcTakenOn() || !CoopOn()) return false;
    Word netId = 0;
    Dword attack = 0;
    __try {
        const Dword* w = static_cast<const Dword*>(info);
        attack = w[2];
        Ptr target = ResolveHandle(w[0]);
        if (!target) target = ResolveHandle(w[2]);
        netId = target ? HostWorldBoundTo(target, nullptr) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    const Word cmd = static_cast<Word>(command);
    if (netId == 0) return false;
    if (gTaken.Has(netId, cmd, gTick)) {
        gSpentAttacks.Note(attack, cmd);
    } else {
        if (!gSpentAttacks.Has(attack, cmd)) return false;
        if (HostOffersUs(netId, cmd, kOfferLife)) {
            gSpentAttacks.Forget(attack, cmd);
            return false;
        }
    }
    ++cTakenLeftOut;
    static unsigned logs = 0;
    if (logs++ < 30)
        LogLine("reaction sync: our game's own prompt of command %u on host#%u left out: another player took it (%u so far)",
            command, netId, cTakenLeftOut);
    return true;
}

bool LeavesOutOwnPrompt(std::uint32_t command, const void* info) {
    if (!gActive || gIsHost || gShowingHostOffer || info == nullptr || !CoopOn()) return false;
    bool anyFresh = false;
    for (const OfferNote& r : gRecvOffers) anyFresh = anyFresh || (r.bossNet != 0 && gTick - r.tick <= kOfferLife);
    if (!anyFresh && !(gOwnUseCmd == command && gTick - gOwnUseTick <= kOwnUseQuiet)) return false;
    Ptr owner = 0;
    Word netId = 0;
    Dword attackHandle = 0;
    const char* why = "";
    bool attackOfHostBoss = false;
    __try {
        attackHandle = static_cast<const Dword*>(info)[2];
        attackOfHostBoss = attackHandle != 0 && HostRunsAttack(attackHandle, owner, netId, why);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        attackOfHostBoss = false;
        why = "unreadable";
    }
    if (attackOfHostBoss && netId == gOwnUseNet && command == gOwnUseCmd && !rc_rules::RcIsHammered(command) && gTick - gOwnUseTick <= kOwnUseQuiet) {
        if (cLocalAtkDropped++ < 20)
            LogLine("reaction sync: our game's own prompt of command %u (%s's attack) left out: we used it just now",
                command, ModelName(owner));
        return true;
    }
    const OfferNote* other = nullptr;
    bool hostHasIt = false;
    if (attackOfHostBoss) {
        hostHasIt = HostOffersUs(netId, static_cast<Word>(command), kOfferLife);  // the host offers this one itself
        for (const OfferNote& r : gRecvOffers)
            if (r.bossNet == netId && gTick - r.tick <= kOfferLife) other = &r;
    }
    if (!attackOfHostBoss || hostHasIt || !other) {
        // A prompt that rides on an attack, kept while a host offer is in our menu: why (first ones only).
        const char* reason = !attackOfHostBoss ? why : hostHasIt ? "the host offers it too" : "no host offer for that enemy";
        static const char* lastReason = nullptr;
        static std::uint32_t lastCommand = 0;
        if (attackHandle != 0 && (reason != lastReason || command != lastCommand) && cLocalAtkKept++ < 40)
            LogLine("reaction sync: our game's own prompt of command %u (attack %08X) kept: %s", command, attackHandle,
                reason);
        lastReason = reason;
        lastCommand = command;
        return false;
    }
    if (cLocalAtkDropped++ < 20)
        LogLine("reaction sync: our game's own prompt of command %u (%s's attack) left out: the host offers command %u of "
            "host#%u", command, ModelName(owner), other->callNo == 165 ? other->words[1] : other->words[0], netId);
    return true;
}

// The game's reaction candidate adder (state, command, target info, priority, distance) -> 1 when taken.
constexpr Ptr kRvaAddCandidate = 0x408080;
const Byte kAddCandidatePrologue[10] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10};
using CallAddCandidate = Qword(__fastcall*)(Ptr state, Dword cmd, const Dword* info, int priority, int distance);
CallAddCandidate gOrigAddCandidate = nullptr;
constexpr float kLeapRange = 3000.0f;  // a friend this near gets Leap first

void NotePromptOwner(Dword cmd, const Dword* info) {
    __try {
        const Ptr target = ResolveHandle(info[0]);
        if (!target) return;
        const Word netId = gIsHost ? HostWorldNetIdOf(target, nullptr) : HostWorldBoundTo(target, nullptr);
        if (netId) gPromptOwners.Seen(static_cast<Word>(cmd), netId, gTick);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

Qword __fastcall DetourAddCandidate(Ptr state, Dword cmd, const Dword* info, int priority, int distance) {
    if (TakenPromptLeftOut(cmd, info) || LeavesOutOwnPrompt(cmd, info)) return 0;
    if (gActive && cmd == rc_rules::kLeap && CoopOn() && gLeap.Waits(SomebodyNearUs(kLeapRange), gTick)) {
        static Qword last = 0;
        if (gTick - last > kPressLife) LogLine("reaction sync: Leap is a friend's first: we get it if nobody takes it");
        last = gTick;
        return 0;
    }
    const Qword taken = gOrigAddCandidate(state, cmd, info, priority, distance);
    if (gActive && taken && info && !gShowingHostOffer && CoopOn()) NotePromptOwner(cmd, info);
    // not one that shows only because of the chain we were given for the host's offer (GiveChainFor)
    if (gActive && taken && info && !gShowingHostOffer && rc_rules::RcGoesRound(cmd) && CoopOn() &&
        !(gGivenChain != 0 && gGivenChain == CmdChain(cmd))) {
        __try {
            if (cmd == rc_rules::kLeapAfter) gLeap.Held(gTick);
            if (const Ptr target = ResolveHandle(info[0]))
                gOwnPrompt = {target, static_cast<Word>(cmd), static_cast<Word>(info[1] + 1), info[2] != 0 && ResolveHandle(info[2]) != 0, gTick};
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    return taken;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// Public entry points
// ---------------------------------------------------------------------------------------------------------------
void CommandShareOnPeerRestart(unsigned playerId) {
    if (playerId < kPlayerCount) gLastUseSeq[playerId] = 0;  // its new game counts its packets from 1
}

void CommandShareSetRole(bool host) {
    if (!gActive) return;
    gIsHost = host;
    gTick = 0;
    gPacketSeq = 0;
    for (OfferNote& r : gRecvOffers) r = OfferNote();
    gGivenChain = 0;
    gOwnUseNet = gOwnUseCmd = 0;
    for (Dword& a : gAtkUsed) a = 0;
    for (Dword& a : gAtkTakenHandles) a = 0;
    gAtkTakenNext = 0;
    gTaken.Clear();
    gSpentAttacks = rc_rules::SpentAttacks();
    gTakenBack = rc_rules::TakenBack();
    gPromptOwners = rc_rules::PromptOwners();
    gHelp.Clear();
    gLeap.Clear();
    gOwnPrompt = gToldPrompt = OwnPrompt();
    for (Stunt& s : gStunts) s = Stunt();
    gStuntTurn = StuntTurn();
    gMushroomStarts.Clear();
    // not 0: a friend that restarts while the host runs must not reuse the numbers still in the host's ring
    gUseSeqOut = rc_rules::RcSessionSeqStart(GetTickCount64());
    for (rc_rules::RcUseSeqRing& r : gUseSeqSeen) r.Clear();
    for (int i = 0; i < kPlayerCount; ++i) {
        for (int k = 0; k < kRecvSlots; ++k) {
            gHeldBack[i][k] = OfferNote();
            gHeldSentAt[i][k] = 0;
        }
        gPendingUse[i] = UseNote();
        gFriendPress[i] = PressNote();
        gLastUseSeq[i] = 0;
        gAtkOffered[i] = rc_rules::AttackOffers();
        gAtkSentAt[i] = 0;
        gAtkWatch[i] = AtkWatchNote();
        cHeldLogLines[i] = 0;
    }
    for (CastNote& c : gCast) c = CastNote();
    gCastNext = 0;
    for (int i = 0; i < kBossSlots; ++i) gBusyBoss[i] = 0, gBusyAt[i] = 0;
    gHostPress = PressNote();
    gHostLater = HostLater();
    std::fill(gTargetInfo, gTargetInfo + 8, 0u);
    cAtkOffersSent = cAtkLogLines = cAtkAttached = cAtkFaults = 0;
    cHeldBack = cOfferPackets = cOffersApplied = cUsesSent = cUsesRun = cUsesRefused = 0;
    cOwnListRuns = cFirstDrops = 0;
    cWithdrawn = cCastLogLines = cWithdrawLogLines = 0;
    cTakenSent = cTakenApplied = cTakenLeftOut = cOwnerLockSkipped = cOwnListFar = cUseDup = 0;
    cOfferLogLines = cHookLogLines = 0;
    gStatsAt = 0;
    gOwnObject = 0;  // nothing is being run by its own brain any more
    gOwnStart = gOwnLastScene = 0;
    gOwnScenePrefix[0] = 0;
}

void CommandShareInit(bool host) {
    gIsHost = host;
    gActive = SettingInt("KH2COOP_REACTION_SYNC", 1) == 1;
    if (!gActive) return;
    gFieldOwnBrain = SettingInt("KH2COOP_FIELD_RC_LOCAL", 0) == 1;
    gRcRange = static_cast<float>(std::max(1, SettingInt("KH2COOP_RC_RANGE", 1500)));
    const bool hooked = InstallHook(kRvaReactionEvent, kReactionEventPrologue, sizeof kReactionEventPrologue,
                                     reinterpret_cast<void*>(&DetourReaction),
                                     reinterpret_cast<void**>(&gOrigReaction),
                                     "reaction command used -> its source's script (one player at a time)");
    if (!hooked) {
        gActive = false;
        LogLine("reaction sync: off (the function's bytes differ on this build)");
        return;
    }
    InstallHook(kRvaAddCandidate, kAddCandidatePrologue, sizeof kAddCandidatePrologue,
                reinterpret_cast<void*>(&DetourAddCandidate), reinterpret_cast<void**>(&gOrigAddCandidate),
                "reaction candidate (friend: our own attack prompt gives way to the host's offer)");
    InstallHook(kRvaMotionTrigger, kMotionTriggerPrologue, sizeof kMotionTriggerPrologue, reinterpret_cast<void*>(&DetourMotionTrigger),
                reinterpret_cast<void**>(&gOrigMotionTrigger), "a motion's trigger (a held friend's escape command stays theirs)");
    const char* roleText = host ? "a boss's reaction command for the friend's copy goes to the friend"
                                : "the host's offers go into our menu, our presses go to the host";
    const char* fieldText = (!host && gFieldOwnBrain) ? "; FIELD_RC_LOCAL: our field objects' own commands play in our game" : "";
    LogLine("reaction sync: on (%s)%s", roleText, fieldText);
    CommandShareSetRole(host);
}

void CommandShareFrame() {
    if (!gActive) return;
    ++gTick;
    TraceReactionState();
    if (gOwnObject) ReleaseOwnObjectIfDone();
    gLeap.Step(gTick);

    if (gIsHost) {
        if (gOwnPrompt.Now(gTick)) {
            Word instance = 0;
            if (const Word netId = HostWorldNetIdOf(gOwnPrompt.target, &instance))
                gHelp.Shown(netId, instance, gOwnPrompt.cmd, gOwnPrompt.part, gOwnPrompt.onAttack, kHostId, gTick);
        }
        RefreshIfHeld(gHostPress, RawRead<Ptr>(GameAddr(kListHead)), "our player's");
        for (int i = 0; i < kPlayerCount; ++i) {
            if (gFriendPress[i].boss == 0) continue;
            RefreshIfHeld(gFriendPress[i], CopyActorOf(gFriendPress[i].player), "their copy's");
        }
        PresentAttackCommands();
        for (int i = 0; i < kPlayerCount; ++i) {
            UseNote& use = gPendingUse[i];
            if (!use.waiting) continue;
            CarryOutUse(use);
            if (use.waiting || use.more == 0) continue;
            --use.more;
            use.waiting = true;
            use.since = 0;
        }
        CarryOutHostLater();
        OfferHelpCalls();
        ReleaseGivenChain();
        KeepStuntTurn();
    } else {
        ShowHostOffer();
        TellOwnPrompt();
        StartMushrooms();
        NoteRcDesync();
        ReleaseGivenChain();
    }

    const bool anyActivity = cHeldBack || cOffersApplied || cUsesSent || cUsesRun || cUsesRefused || cAtkOffersSent || cTakenSent || cTakenApplied;
    if (gTick - gStatsAt >= kStatsGap && anyActivity) {
        gStatsAt = gTick;
        LogLine("reaction sync: so far %u offers held back for the friend (%u packets), %u frames of offers put into our "
            "menu, uses sent %u, run %u (from the friend's own list %u, with our attack %u), refused %u, dropped for "
            "the other's first press %u; attack command offers sent %u; offers withdrawn after another player's first "
            "press %u",
            cHeldBack, cOfferPackets, cOffersApplied, cUsesSent, cUsesRun, cOwnListRuns, cAtkAttached, cUsesRefused,
            cFirstDrops, cAtkOffersSent, cWithdrawn);
        LogLine("reaction sync: taken sent %u, taken applied %u, own prompts left out %u, owner-lock skipped (non-chain) %u, "
            "own-list uses out of range (log only) %u, duplicate presses dropped %u, presses for a friend %u",
            cTakenSent, cTakenApplied, cTakenLeftOut, cOwnerLockSkipped, cOwnListFar, cUseDup, cHelped);
    }
}

void CommandShareOnPacket(const char* buf, int n) {
    if (!gActive || n != static_cast<int>(sizeof(Wire))) return;
    Wire w;
    std::memcpy(&w, buf, sizeof w);
    if (w.version != kWireVersion || w.build != NetLinkBuild()) return;

    if (w.kind == kPktOffer) {
        if (!gIsHost) TakeOfferPacket(w);
    } else if (w.kind == kPktUse) {
        if (gIsHost) TakeUsePacket(w);
    } else if (w.kind == kPktShown) {
        if (gIsHost) TakeShownPacket(w);
    } else if (w.kind == kPktPress) {
        if (!gIsHost) TakePressPacket(w);
    }
}

bool CommandShareLateReceiver(int table, int index, std::uint64_t* args) {
    if (table != 2 || index != 52 || !gLateReceiver || ResolveHandle(static_cast<Dword>(args[0]))) return false;
    __try {
        const Ptr receiver = ResolveHandle(gLateReceiver);
        if (!receiver) return false;
        args[0] = (static_cast<Qword>(freed_actor::kTagAddress) << 32) | MakeHandle(receiver);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CommandShareHolds(int table, int index, const std::uint64_t* args) {
    if (gStuntJoined && table == 1 && index == 8 && ActorFromArg(args[0]) == gStuntJoined) {  // trap_obj_act_start
        LogLine("reaction sync: another player joins the stunt of %s: its move goes on", ModelName(gStuntJoined));
        return true;
    }
    if (!gActive || table != 1 || (index != 237 && index != 165) || !CoopOn()) return false;
    const Ptr boss = ActorFromArg(args[index == 237 ? 4 : 2]);
    if (index == 165 && static_cast<Dword>(args[1]) == 655 && RideMovesHoldLaser(boss)) return true;
    if (!gIsHost || boss == 0) return false;
    MarkBossBusy(boss);
    const int seen = FriendBehindCopy(RawRead<Ptr>(GameAddr(kPlayer)));  // friend whose copy the script sees
    const char* why = "";
    const Dword offered = static_cast<Dword>(index == 237 ? args[0] : args[1]);
    const int owner = OfferOwner(boss, offered, why);
    // An offer nobody in particular owns is shown to every player near the boss, first press wins (SharedOffers).
    const bool toAllNear = owner == kScriptSeesId && SharedOffers();
    if (owner >= 0 && rc_rules::RcGoesRound(offered)) {
        Word inst = 0;
        if (const Word id = HostWorldNetIdOf(boss, &inst)) gHelp.Shown(id, inst, static_cast<Word>(offered), 0, false, owner, gTick);
    }
    NoteScriptOffer(boss, offered, toAllNear ? "shared with every player near it"
                                   : owner == kHostId ? "held for our Sora"
                                   : owner == kScriptSeesId && seen < 0 ? "to our Sora (the script's player)"
                                                                        : "for a friend's copy");
    if (owner == kScriptSeesId && seen < 0 && !toAllNear) return false;
    Word instance = 0;
    const Word netId = HostWorldNetIdOf(boss, &instance);

    if (toAllNear) return OfferToNearPlayers(index, args, boss, netId, instance, seen);
    if (owner == kHostId) return HoldForHostSora(index, args, boss, netId, seen, why);
    const int who = owner == kScriptSeesId ? seen : owner;
    return HoldForFriend(index, args, boss, netId, instance, who, why);
}

bool CommandShareBusy(std::uintptr_t boss) {
    for (int i = 0; i < kBossSlots; ++i) {
        if (gBusyBoss[i] == boss && gTick - gBusyAt[i] <= kBusyLife) return true;
    }
    return CommandShareHeldBy(boss) != 0;
}

bool CommandShareOwnBrain(std::uintptr_t actor) { return gActive && !gIsHost && actor != 0 && actor == gOwnObject; }

// For a field object's command (the prologue's "friend in the sack", F_TT110 command 507): a friend's press runs the
// object's script with their copy as the user (CarryOutUse), but the script's next steps ask for "the player" (the
// sack's capture 254 at pc 3989). Without these notes they get the host's own Sora, which stays held for good. A note
// counts while the script holds the copy (RefreshIfHeld keeps it fresh) and for kPressLife frames after the press.
// `held` only says the copy is held by SOME script, so a note also has to be younger than kFieldUserLife from its
// press (pressTick, never refreshed): a stale note on a freed object's reused address, or a copy held by an enemy or a
// cutscene afterwards, cannot keep the swap. The newest friend press wins, and the host's own newer press on the
// object takes it back (the script then carries out the host's command).
constexpr Qword kFieldUserLife = 1800;  // 30 s at 60 fps: the sack's ride and its end capture take about 6 s
std::uintptr_t CommandShareUserOf(std::uintptr_t object) {
    if (!gActive || !gIsHost || object == 0) return 0;
    const PressNote* best = nullptr;
    for (int i = 0; i < kPlayerCount; ++i) {
        const PressNote& note = gFriendPress[i];
        if (note.boss != object || !IsFriendId(note.player)) continue;
        if (gTick - note.pressTick > kFieldUserLife) continue;
        if (!note.held && gTick - note.tick > kPressLife) continue;
        if (!best || note.pressTick > best->pressTick) best = &note;
    }
    if (!best) return 0;
    if (gHostPress.boss == object && gHostPress.pressTick >= best->pressTick) return 0;
    return CopyActorOf(best->player);
}

bool CommandShareHostUses(std::uintptr_t object) {
    return gActive && gIsHost && object != 0 && gHostPress.boss == object && !HoldIsOver(gHostPress) &&
           (gHostPress.held || gTick - gHostPress.tick <= kPressLife);
}

bool CommandShareRunOn(std::uintptr_t object, std::uintptr_t user, std::uint32_t command) {
    return gActive && FireReaction(object, user, command, 0, 0);
}

std::uintptr_t CommandShareRiderOf(const char* model) {
    if (!gActive || !gIsHost) return 0;
    for (const PressNote& note : gFriendPress)
        if (note.held && HasPrefix(ModelName(note.boss), model)) return CopyActorOf(note.player);
    return 0;
}

std::uintptr_t CommandShareHeldBy(std::uintptr_t boss) {
    if (!gActive || !gIsHost || boss == 0) return 0;
    if (gHostPress.held && gHostPress.boss == boss) return OwnFieldSora();
    for (const PressNote& note : gFriendPress)
        if (note.held && note.boss == boss) return CopyActorOf(note.player);
    return 0;
}

void CommandShareOnScene(const char* name) {
    if (!gActive || gIsHost || gOwnObject == 0 || !name) return;
    if (HasPrefix(name, gOwnScenePrefix)) gOwnLastScene = gTick;
}

}  // namespace kh2coop
