// Mickey rescue for co-op play.
//
// Idea: Mickey only shows up once every player in the room is down. While somebody is still standing, a lethal hit
// merely knocks a player over (see downed.cpp); the Game Over starts when the last one falls.
//
// How a party decides: the host draws once per party, early (the moment anybody in its room goes down). The odds are
// the game's own Mickey odds, taking the best value among the players whose game permits Mickey in this fight. If the
// draw succeeds, one of the eligible players in the room (two to five of them) is picked at random. That player's game
// runs the stock Mickey branch of the Game Over (the white screen with the choices). Everybody else's game parks at the
// Game Over step that would open those choices and then copies whatever the winner picks. If the winner picks "I won't
// give up", every other game spawns its own Mickey as a stand-in that mirrors the winner's Mickey, while its own Sora
// keeps lying on the floor. Mickey only gets his own player's Sora back up (Healing Light, or his last HP); all the
// other players remain down as ordinary downs (with a fresh timer), so the revived Sora can Cure them.
//
// Settings: KH2COOP_MICKEY_SYNC (default 1),
// KH2COOP_TEST_MICKEY_WINNER (host, friend = player 2, p1..p5; any other text = nobody; test aid: whenever a roll
// happens, that player is the winner).

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>

#include "actor_heading.hpp"
#include "avatar_link.hpp"
#include "common.hpp"
#include "downed.hpp"
#include "friend_leave_rules.hpp"
#include "game_over_rules.hpp"
#include "item_targets.hpp"
#include "mickey_sync.hpp"
#include "name_tags.hpp"
#include "packet_checks.hpp"
#include "party_link.hpp"
#include "puppet.hpp"
#include "reliable_link.hpp"
#include "offsets.hpp"

namespace kh2coop {

namespace {

using Byte = std::uint8_t;
using Word = std::uint16_t;
using Dword = std::uint32_t;
using Qword = std::uint64_t;
using Addr = std::uintptr_t;
using Int32 = std::int32_t;

// ===============================================================================================================
// Network messages

constexpr Dword kWireMagic = 0x5A32484B;  // reads "KH2Z" in memory
constexpr Word kWireVersion = 1;

enum MsgType : Byte {
    kMsgInfo = 0,         // periodic: may the sender's game give Mickey here, with which odds; is it at a Game Over
    kMsgRoll = 1,         // the host announces its draw
    kMsgChoice = 2,       // the winner clicked something on the white screen
    kMsgRevived = 3,      // the winner's Sora is on her feet again
    kMsgMickeyDown = 4,   // the winner's Mickey was defeated
    kMsgMickeyPose = 5,   // where the winner's Mickey is, sent each frame
};
constexpr Byte kReviveHealingLight = 0;
constexpr Byte kReviveLastHp = 1;

#pragma pack(push, 1)
struct WireHead {
    Dword magic;
    Word version;
    Dword build;
    Byte type;
    Dword epoch;
};
struct Message {
    WireHead head;
    Byte value;
    Byte eligible;
    float chance;
};
struct PoseMessage {
    WireHead head;
    float pos[3];
    float angle;
    Dword motion;
    Byte otherBank;
    Int32 hp;
    Int32 maxHp;
};
#pragma pack(pop)
static_assert(sizeof(Message) == 21, "Message must stay 21 bytes");
static_assert(sizeof(Message) <= kReliableMaxInner, "Message rides the reliable channel");
static_assert(sizeof(PoseMessage) == 44, "PoseMessage must stay 44 bytes");

// ===============================================================================================================
// Locations in the game (offsets from the exe base)

constexpr Addr kNow = static_cast<Addr>(::kh2coop::offsets::kNow);      // byte world, byte room
constexpr Addr kInField = static_cast<Addr>(::kh2coop::offsets::kInField);    // byte; zero while a room is loading
constexpr Addr kAntiInBattle = static_cast<Addr>(::kh2coop::offsets::kAntiInBattle);        // dword
constexpr Addr kListHead = static_cast<Addr>(::kh2coop::offsets::kListHead);     // qword
constexpr Addr kAddrSoraHp = 0x2A23598;        // int hp, then int max hp
constexpr Addr kAddrGameOver = 0x2AE8050;      // qword
constexpr Addr kAddrOddsTable = 0x2AE5760;     // qword; float base at +0xD8, float minimum at +0xDC
constexpr Addr kAddrMickeyUses = 0x9AD660;     // word, with a second word right behind it
constexpr Addr kAddrFade = 0xABB290;
constexpr Addr kPlayer = static_cast<Addr>(::kh2coop::offsets::kPlayer);        // current player (Mickey while he is out)
constexpr Addr kAddrSetAsideSora = 0x2A11268;  // Sora, parked by the game while Mickey plays
constexpr Addr kCameraTarget = static_cast<Addr>(::kh2coop::offsets::kCameraTarget);
constexpr Addr kHudParty = static_cast<Addr>(::kh2coop::offsets::kHudParty);

constexpr Addr kActorObjRow = 0x918;      // actor -> row of the object table
constexpr Addr kOffActorEntityBlock = 0x640;      // actor -> entity block
constexpr Addr kOffEntityPosition = 0x30;
constexpr Addr kOffEntityYaw = 0x4C;
constexpr Addr kOffActorMotionBlock = 0x180;
constexpr Addr kActorAltBank = 0x2B8;
constexpr Addr kOffActorVelocityVec = 0xB98;
constexpr Addr kOffActorCarriedRef = 0x690;
constexpr Addr kOffActorAcceleration = 0xA48;
constexpr Addr kOffActorStatBlock = 0x5C0;
constexpr Addr kOffMenuOwnerPtr = 0xAE0;

// fields of the Game Over object
constexpr Addr kOverStep = 0x10;
constexpr Addr kOverMickeyFlag = 0x14;
constexpr Addr kOverCallback = 0x48;

constexpr int kStepChoices = 5;
constexpr int kStepLeave = 7;
constexpr int kStepGaveUp = 8;
constexpr int kChoiceAllOver = 8;
constexpr int kChoiceKeepGoing = 9;

constexpr int kMotionLying = 252;
constexpr Word kPadStart = 0x0008;
constexpr Word kPadBlockExceptStart = static_cast<Word>(~kPadStart);
constexpr int kFadeLength = 15;
constexpr int kFramesToSettle = 60;
constexpr Dword kSilenceLimitMs = 5000;
constexpr Byte kInfoNoGameOver = 1;  // kMsgInfo's value: the sender's game shows no Game Over
constexpr Dword kPoseMaxAgeMs = 500;

// Game functions: where they live
constexpr Addr kFnGameOverCtor = 0x3FC7A0;
constexpr Addr kFnMissionEnd = 0x3A3460;
constexpr Addr kFnGameOverUpdate = 0x3FCEC0;
constexpr Addr kFnMickeySpawn = 0x4158C0;
constexpr Addr kFnWhiteChoice = 0x3FCC50;
constexpr Addr kFnMickeyLeave = 0x416100;
constexpr Addr kFnReraise = 0x42E1E0;
constexpr Addr kFnCommandSet = 0x3DB140;
constexpr Addr kFnMenuBuild = 0x3F29E0;
constexpr Addr kFnMenuSlot = 0x3B25C0;
// called only, never hooked
constexpr Addr kFnMickeyAllowed = 0x3A3BD0;
constexpr Addr kFnFadeIn = 0x156C90;
constexpr Addr kBringBack = static_cast<Addr>(::kh2coop::offsets::kBringBack);
constexpr Addr kSoraRevive = static_cast<Addr>(::kh2coop::offsets::kSoraRevive);
constexpr Addr kCameraSet = static_cast<Addr>(::kh2coop::offsets::kCameraSet);
constexpr Addr kHudSet = static_cast<Addr>(::kh2coop::offsets::kHudSet);
constexpr Addr kFnLastHpLeave = 0x416030;

// Prologue bytes each function must start with
const Byte kSigGameOverCtor[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18};
const Byte kSigMissionEnd[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20};
const Byte kSigGameOverUpdate[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x63, 0x41, 0x10};
const Byte kSigMickeySpawn[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18};
const Byte kSigWhiteChoice[] = {0x40, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xFA, 0x83, 0xE9, 0x08};
const Byte kSigMickeyLeave[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0xF9};
const Byte kSigReraise[] = {0x48, 0x83, 0xEC, 0x28, 0x8B, 0x09, 0xE8};
const Byte kSigCommandSet[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10,
                               0x48, 0x89, 0x74, 0x24, 0x18, 0x48, 0x89, 0x7C, 0x24, 0x20};
const Byte kSigMenuBuild[] = {0x40, 0x57, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x8B, 0x91, 0xD8, 0x0B, 0x00, 0x00};
const Byte kSigMenuSlot[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10,
                             0x48, 0x89, 0x74, 0x24, 0x18, 0x57};
const Byte kSigMickeyAllowed[] = {0x48, 0x8B, 0x05, 0x91, 0xC3, 0x66, 0x02, 0x48, 0x85, 0xC0};
const Byte kSigFadeIn[] = {0x44, 0x88, 0x81, 0x00, 0x01, 0x00, 0x00, 0xC7, 0x81, 0x08, 0x01};
const Byte kSigBringBack[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18};
const Byte kSigRevive[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x30,
                           0x83, 0xA1, 0xB8, 0x09, 0x00, 0x00, 0xFB};
const Byte kSigCameraSet[] = {0x48, 0x83, 0xEC, 0x28, 0x83, 0x3D};
const Byte kSigHudSet[] = {0x48, 0x63, 0xC1, 0x48, 0x8D, 0x0D};
const Byte kSigLastHpLeave[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0xD9};

// ===============================================================================================================
// Calling conventions of the game functions

using GameOverCtorFn = int*(__fastcall*)(int*, std::intptr_t, int);
using PlainFn = void(__fastcall*)();
using GameOverUpdateFn = Qword(__fastcall*)(int*);
using WhiteChoiceFn = void(__fastcall*)(int, Addr);
using ActorFn = void(__fastcall*)(Addr);
using ReraiseFn = void(__fastcall*)(Qword*);
using CommandSetFn = void(__fastcall*)(Addr, int);
using MenuBuildFn = void(__fastcall*)(Addr);
using MenuSlotFn = Addr(__fastcall*)(Addr, int, Dword, void*, Dword, int);
using AllowedFn = bool(__fastcall*)();
using FadeFn = void(__fastcall*)(Addr, int, Byte);
using CameraFn = void(__fastcall*)(Addr, int);
using HudFn = void(__fastcall*)(int, Addr);

// originals returned by the hook installer
GameOverCtorFn sRealCtor = nullptr;
PlainFn sRealMissionEnd = nullptr;
GameOverUpdateFn sRealUpdate = nullptr;
PlainFn sRealSpawn = nullptr;
WhiteChoiceFn sRealChoice = nullptr;
ActorFn sRealLeave = nullptr;
ActorFn sRealLastHpLeave = nullptr;  // the last-HP exit is hooked too, so the stand-in can wait with it
ReraiseFn sRealReraise = nullptr;
CommandSetFn sRealCommandSet = nullptr;
MenuBuildFn sRealMenuBuild = nullptr;
MenuSlotFn sRealMenuSlot = nullptr;
ActorFn sRealRevive = nullptr;

// ===============================================================================================================
// Mutable state

enum class Flow { Vanilla, MickeyBranch, PlainOver };
enum class Seat { Idle, Winner, Loser };

bool sEnabled = false;
bool sIsHost = false;
bool sStandInEnabled = true;
Qword sFrameNo = 0;

// what each player last told us about his Mickey odds (indexed by player id)
struct PeerInfo {
    bool eligible = false;
    float chance = 0.0f;
    bool noGameOver = false;  // that game shows no Game Over
    Dword ms = 0;
};
PeerInfo sPeerInfo[kPartyPlayerCount];

// the draw currently in force
Dword sRollId = 0;
Byte sRollWinner = 0;  // 0 = nobody, otherwise player id + 1 (1 is the host)
Dword sWinnerUpFrom = 0;  // game_over::StepWinnerUp
Dword sRollHeardMs = 0;
Qword sCalmFrom = 0;
Dword sRollCounter = 0;
std::mt19937 sRandom;
int sForcedWinner = -1;

// the Game Over that is in progress
Flow sCtorMode = Flow::Vanilla;
Seat sSeat = Seat::Idle;
Dword sOverRoll = 0;
Byte sOverWinner = 0;    // the winner this Game Over follows (player id + 1); only his messages count
Dword sOverStartMs = 0;  // when it began; the winner's silence is measured from here at the earliest
bool sWinnerRestarted = false;  // the winner's game is a new one since this Game Over began: it knows nothing of it
Qword sWaitFrame = 0;    // the last frame in which our white screen waited for the winner's choice
constexpr int kWaitSlot = 48, kWaitY = 200;  // where the winner's screen has the choices
constexpr Qword kWaitFrames = 3;
constexpr Dword kWaitColor = 0x80303030;
Dword sChoiceRoll = 0;
int sChoiceValue = 0;
bool sSuppressSpawn = false;
bool sInjectingChoice = false;
Addr sGaveUpObj = 0;

// the rescue itself
bool sRescue = false;
bool sOtherMickeyOut = false;
Addr sWinnerSora = 0;
bool sHoldWanted = false;

// room tracking and our own odds
Byte sRoomSeen[2] = {0, 0};
int sLoadFrames = 0;
int sSettledFrames = 0;
bool sChanceKnown = false;
bool sCanHaveMickey = false;
bool sInBattle = false;
float sMickeyChance = 0.0f;

Dword sLastSeen[5] = {0, 0, 0, 0, 0};

// the loser's stand-in
Addr sStandIn = 0;
Addr sLoserSora = 0;
bool sStandInSpawning = false;
Addr sSpawnSora = 0;
PoseMessage sPose = {};
Dword sPoseMs = 0;
Dword sPoseCount = 0;
Dword sMotionCount = 0;
Dword sMotionMiss = 0;
Dword sLastMotion = 0xFFFFFFFF;
bool sReleaseAfterHold = false;
bool sEndAfterHold = false;

// the winner's hand-back
Addr sBackSora = 0;
Addr sBackMickey = 0;
Addr sLyingSora = 0;

Dword sHeldExits = 0;
Dword sMenuBuilds = 0;
Dword sSlotsDropped = 0;
Dword sCmdSkipped = 0;
bool sCameraOk = false;
bool sHudOk = false;
Dword sCameraSets = 0;
Dword sHudSets = 0;
bool sMenuHooked = false;

// ===============================================================================================================
// Memory and game helpers

template <typename T>
T ReadExe(Addr offset) {
    return *reinterpret_cast<volatile const T*>(GameBase() + offset);
}
template <typename T>
T ReadAt(Addr where) {
    return *reinterpret_cast<volatile const T*>(where);
}
template <typename T>
void WriteAt(Addr where, T v) {
    *reinterpret_cast<volatile T*>(where) = v;
}

Addr ActorHead() { return static_cast<Addr>(ReadExe<Qword>(kListHead)); }
Addr GameOverObject() { return static_cast<Addr>(ReadExe<Qword>(kAddrGameOver)); }
Byte MyTag() { return static_cast<Byte>(NetLinkPlayerId() + 1); }
Int32 CurrentHp() { return static_cast<Int32>(ReadExe<Dword>(kAddrSoraHp)); }
Int32 CurrentMaxHp() { return static_cast<Int32>(ReadExe<Dword>(kAddrSoraHp + 4)); }
bool FieldLoaded() { return ReadExe<Byte>(kInField) != 0; }
Addr CurrentPlayer() { return static_cast<Addr>(ReadExe<Qword>(kPlayer)); }

bool PrologueMatches(Addr offset, const Byte* expected, std::size_t count) {
    const Addr base = GameBase();
    if (base == 0) return false;
    return kh2coop::ExeCodeIs(offset, expected, count);
}

// Install a hook; the detour and the "call the original" slot are cast to what the installer expects.
template <std::size_t N, typename Detour, typename Original>
bool Install(Addr offset, const Byte (&expected)[N], Detour detour, Original& original, const char* label) {
    return InstallHook(offset, expected, N, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(&original),
                        label);
}

bool PeerInOurRoom(const PeerPose& peer) {
    const Byte world = ReadExe<Byte>(kNow);
    const Byte room = ReadExe<Byte>(kNow + 1);
    return peer.world == world && peer.room == room;
}

// Counts the other players that share our room (fresh poses only). *anyDown tells whether any of them is down.
int CountPeersHere(bool* anyDown = nullptr) {
    int count = 0;
    bool someoneDown = false;
    const unsigned total = NetLinkPlayerCount();
    // places, not players: a place with no fresh pose (nobody there) is skipped below
    for (unsigned id = 0; id < total; ++id) {
        PeerPose peer{};
        const bool known = NetLinkPlayerNow(id, peer);
        if (!known || !PeerInOurRoom(peer)) continue;  // we are never "known" to ourselves
        ++count;
        if (peer.downed || peer.hp <= 0) someoneDown = true;
    }
    if (anyDown) *anyDown = someoneDown;
    return count;
}

// Calls into game code, each wrapped in SEH. None of these owns an object needing unwinding.
bool ReadOwnOdds(float& odds) {
    odds = 0.0f;
    __try {
        const AllowedFn allowed = reinterpret_cast<AllowedFn>(GameBase() + kFnMickeyAllowed);
        if (!allowed()) return false;
        const Addr table = static_cast<Addr>(ReadExe<Qword>(kAddrOddsTable));
        if (table == 0) return false;
        const float minimum = ReadAt<float>(table + 0xDC);
        const float base = ReadAt<float>(table + 0xD8);
        const float uses = static_cast<float>(ReadExe<Word>(kAddrMickeyUses));
        odds = std::pow(base, uses);
        if (odds < minimum) odds = minimum;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

Dword ObjectIdOf(Addr actor) {
    __try {
        const Addr row = static_cast<Addr>(ReadAt<Qword>(actor + kActorObjRow));
        if (!IsObjectEntry(row)) return 0;
        return ReadAt<Dword>(row);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

const char* ModelNameOf(Addr actor) {
    __try {
        Addr row = 0;
        if (actor) row = static_cast<Addr>(ReadAt<Qword>(actor + kActorObjRow));
        if (!IsObjectEntry(row)) return "?";
        return reinterpret_cast<const char*>(row + 8);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return "?";
    }
}

bool GuardedActorCall(ActorFn fn, Addr actor) {
    __try {
        fn(actor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

bool GuardedBringBack() {
    __try {
        const PlainFn bringBack = reinterpret_cast<PlainFn>(GameBase() + kBringBack);
        bringBack();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

bool GuardedCamera(Addr sora) {
    __try {
        const CameraFn setCamera = reinterpret_cast<CameraFn>(GameBase() + kCameraSet);
        setCamera(sora, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

bool GuardedHud(Addr sora) {
    __try {
        const HudFn setHud = reinterpret_cast<HudFn>(GameBase() + kHudSet);
        setHud(0, sora);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// ===============================================================================================================
// Sending

void FillHead(WireHead& head, Byte type, Dword epoch) {
    head.magic = kWireMagic;
    head.version = kWireVersion;
    head.build = NetLinkBuild();
    head.type = type;
    head.epoch = epoch;
}

void SendOnce(Byte type, Dword epoch, Byte value, Byte eligible = 0, float chance = 0.0f) {
    Message msg = {};
    FillHead(msg.head, type, epoch);
    msg.value = value;
    msg.eligible = eligible;
    msg.chance = chance;
    NetLinkSendRaw(&msg, sizeof(msg));
}

// An event (roll, choice, revived, Mickey down) is must-arrive: one reliable broadcast. Receivers still drop an old
// epoch (sLastSeen), a second guard.
void SendRepeated(Byte type, Dword epoch, Byte value) {
    Message msg = {};
    FillHead(msg.head, type, epoch);
    msg.value = value;
    ReliableBroadcast("mickey", &msg, sizeof(msg));
}

const char* DescribePlayer(Byte tag) {
    static char ring[8][16];
    static unsigned next = 0;
    if (tag == 0) return "nobody";
    if (tag == MyTag()) return "us";
    char* slot = ring[next++ % 8];
    std::snprintf(slot, sizeof ring[0], "player %u", static_cast<unsigned>(tag));
    return slot;
}

// ===============================================================================================================
// The draw (host only)

// Draws once for the whole party. Odds: the game's own Mickey odds, the best among the players here whose game
// allows him. On success a player is chosen uniformly among those who may have him.
void DrawForParty() {
    Byte eligibleTags[kPartyPlayerCount] = {};
    int eligibleCount = 0;
    float odds = 0.0f;
    if (sChanceKnown && sCanHaveMickey) {
        eligibleTags[eligibleCount++] = MyTag();
        odds = sMickeyChance;
    }
    const Dword now = NetLinkNowMs();
    const unsigned limit = NetLinkPlayerCount();
    for (unsigned id = 0; id < limit && id < kPartyPlayerCount; ++id) {
        PeerPose peer{};
        if (!NetLinkPlayerNow(id, peer) || !PeerInOurRoom(peer)) continue;
        const PeerInfo& info = sPeerInfo[id];
        if (!info.eligible || now - info.ms >= 3000) continue;
        eligibleTags[eligibleCount++] = static_cast<Byte>(id + 1);
        if (info.chance > odds) odds = info.chance;
    }
    std::uniform_real_distribution<float> zeroToOne(0.0f, 1.0f);
    const float roll = zeroToOne(sRandom);
    Byte picked = 0;
    if (eligibleCount > 0 && roll < odds) {
        std::uniform_int_distribution<int> which(0, eligibleCount - 1);
        picked = eligibleTags[which(sRandom)];
    }

    sRollId = ++sRollCounter;
    sRollWinner = picked;
    if (sForcedWinner >= 0) sRollWinner = static_cast<Byte>(sForcedWinner);
    LogLine("mickey: roll %u: %d player%s here can have Mickey, his chance %.2f, drew %.2f -> %s gets Mickey (if the whole "
        "party goes down)",
        sRollId, eligibleCount, eligibleCount == 1 ? "" : "s", odds, roll, DescribePlayer(sRollWinner));
    if (sForcedWinner >= 0) LogLine("mickey: (test setting KH2COOP_TEST_MICKEY_WINNER: the winner is set, not drawn)");
    SendRepeated(kMsgRoll, sRollId, sRollWinner);
}

bool DrawIsCurrent() {
    if (sRollId == 0) return false;
    return sIsHost || NetLinkNowMs() - sRollHeardMs < 1500;
}

// What this game should do when a Game Over starts (kind 0 is the ordinary one).
Flow ChooseFlow(int kind) {
    if (kind != 0 || !sEnabled || !CoopOn() || CountPeersHere() == 0) return Flow::Vanilla;
    if (sRescue) return Flow::PlainOver;
    if (!DrawIsCurrent()) {
        LogLine("mickey: Game Over without a roll (no word from the host?): the game's own roll");
        return Flow::Vanilla;
    }
    if (sRollWinner == 0) return Flow::PlainOver;
    // The draw belongs to the host's room. A winner who is somewhere else (party split across rooms) cannot answer our
    // Game Over, so we take the plain one.
    PeerPose winnerPose{};
    // A winner whose game is busy for a moment is still here (with too short a limit, games split between Mickey and the
    // plain Game Over).
    const bool awayFromUs = sRollWinner != MyTag() &&
                            (!NetLinkPlayerRecent(sRollWinner - 1u, winnerPose, kPresentPoseMs) ||
                             !PeerInOurRoom(winnerPose));
    if (awayFromUs) {
        LogLine("mickey: Game Over: %s won Mickey but isn't in our room: the normal Game Over",
            DescribePlayer(sRollWinner));
        return Flow::PlainOver;
    }
    return Flow::MickeyBranch;
}

// Host: this draw has served its purpose (or Mickey was declined). The next down starts a new draw with a new epoch,
// so a second wipe in the same fight does not follow the old winner and his choices.
void RetireDraw(const char* reason) {
    if (!sIsHost || sRollId == 0) return;
    LogLine("mickey: roll %u used (%s): the next down gets a new one", sRollId, reason);
    sRollId = 0;
    sRollWinner = 0;
}

// ===============================================================================================================
// The loser's stand-in

// Our Sora lies, so the camera watches their Mickey (our stand-in of him, where the game puts it by itself), with his
// player's name; on our own Sora when SPECTATE is off. The game's exit of Mickey takes it back to Sora.
void AimCamera() {
    const bool watch = KnockDownWatchMickey(static_cast<int>(sOverWinner) - 1);
    const Addr target = watch ? sStandIn : sLoserSora;
    const Addr now = static_cast<Addr>(ReadExe<Qword>(kCameraTarget));
    if (!sCameraOk || target == 0 || now == target) return;
    if (watch && now != sLoserSora) return;  // only SPECTATE switched on meanwhile; any other target is the game's choice
    if (!GuardedCamera(target)) {
        sCameraOk = false;
        LogLine("mickey: exception setting the camera: left as it is");
        return;
    }
    if (sCameraSets++ < 5)
        LogLine("mickey: the camera on %s", watch ? "their Mickey (our stand-in)" : "our own Sora (not on our stand-in Mickey)");
}

void KeepHudOnSora() {
    if (!sHudOk || sLoserSora == 0) return;
    if (static_cast<Addr>(ReadExe<Qword>(kHudParty)) == sLoserSora) return;
    if (!GuardedHud(sLoserSora)) {
        sHudOk = false;
        LogLine("mickey: exception setting the HUD on our Sora: left on Mickey");
        return;
    }
    if (sHudSets++ < 5) LogLine("mickey: the HUD's player gauge on our own Sora (not on our stand-in Mickey)");
}

void DropStandIn() {
    PadBlock(PadOwner::Mickey, 0);
    KnockDownWatchMickey(-1);
    if (sStandIn != 0) {
        LogLine("mickey: our Mickey stand-in done (%u poses, %u motions set, %u not in his set)", sPoseCount,
            sMotionCount, sMotionMiss);
    }
    sStandIn = 0;
    sLoserSora = 0;
    sLastMotion = 0xFFFFFFFF;
}

void ResetRescue(const char* reason) {
    const bool wasActive = sSeat != Seat::Idle || sRescue || sHoldWanted;
    if (wasActive) LogLine("mickey: reset (%s)", reason);
    sSeat = Seat::Idle;
    sRescue = false;
    sOtherMickeyOut = false;
    sWinnerSora = 0;
    sHoldWanted = false;
    sReleaseAfterHold = false;
    sEndAfterHold = false;
    sOverWinner = 0;
    sWinnerRestarted = false;
    sChoiceValue = 0;
    sChoiceRoll = 0;
    sLyingSora = 0;
    sBackSora = 0;
    sBackMickey = 0;
    sSuppressSpawn = false;
    sGaveUpObj = 0;
    DropStandIn();
}

// Our stand-in Mickey exits through the game's own routine. Returns false when he was not the player, the routine is
// not available, or it threw.
bool SubstituteExits(bool viaLastHp) {
    const Addr mickey = sStandIn;
    const bool isPlayer = mickey != 0 && CurrentPlayer() == mickey;
    DropStandIn();
    if (!isPlayer) return false;

    ActorFn exitFn = sRealLeave;
    if (viaLastHp && sRealLastHpLeave != nullptr) exitFn = sRealLastHpLeave;
    if (exitFn == nullptr) {
        LogLine("mickey: Mickey's leave (exe+0x416100) isn't hooked (other build?): our Mickey stays");
        return false;
    }
    if (!GuardedActorCall(exitFn, mickey)) {
        LogLine("mickey: exception in Mickey's leave");
        return false;
    }
    const Addr nowPlayer = CurrentPlayer();
    sBackSora = nowPlayer;
    sBackMickey = mickey;
    const char* exitName = (exitFn == sRealLeave) ? "Healing Light" : "last-HP";
    const char* who = (nowPlayer == ActorHead()) ? "our Sora" : ModelNameOf(nowPlayer);
    LogLine("mickey: our Mickey left (the game's %s exit): the player is %s again", exitName, who);
    return true;
}

void KeepSoraLying(Addr sora) {
    if (sora == 0) return;
    if (!ProxyHasMotion(sora, kMotionLying)) return;
    sLyingSora = sora;
    ProxySetMotion(sora, kMotionLying);
    PadBlock(PadOwner::Mickey, kPadBlockExceptStart);
    LogLine("mickey: our Sora kept lying (motion %d) until the down takes over", kMotionLying);
}

// ===============================================================================================================
// Messages from the winner

const char* RetireReasonFor(Byte type) {
    if (type == kMsgRevived) return "his player's Sora is back";
    if (type == kMsgMickeyDown) return "Mickey is down";
    return "'It's all over'";
}

void WinnerSoraRevived(Byte how, Byte winnerTag) {
    // The winner's Mickey returned their own Sora (Healing Light, or his last HP at half health). We stay down as an
    // ordinary down with a restarted timer, so their Sora can Cure us up.
    if (!sRescue) return;
    sRescue = false;
    sOtherMickeyOut = false;
    const bool lastHp = (how == kReviveLastHp);
    const char* label = lastHp ? "his last HP" : "Healing Light";

    if (sStandIn != 0) {
        const Addr sora = sLoserSora;
        const bool exited = SubstituteExits(lastHp);
        sHoldWanted = true;
        sReleaseAfterHold = true;
        if (exited || CurrentHp() <= 0) KeepSoraLying(sora);
        if (!GuardedBringBack()) LogLine("mickey: bringing our allies back failed (exception)");
        LogLine("mickey: %s's Mickey brought their Sora back (%s): our Mickey %s, we stay down for their Cure "
            "allies back",
            DescribePlayer(winnerTag), label, exited ? "left" : "had already left");
        return;
    }

    sReleaseAfterHold = sHoldWanted;  // the down may not be applied yet
    KnockDownMickeyRelease();
    if (!GuardedBringBack()) {
        LogLine("mickey: bringing our allies back failed (exception)");
        return;
    }
    LogLine("mickey: %s's Mickey brought their Sora back (%s): we stay down for their Cure, our "
        "allies are back",
        DescribePlayer(winnerTag), label);
}

void WinnerMickeyDefeated(Byte winnerTag) {
    if (!sRescue) return;
    if (sStandIn != 0) {
        const Addr sora = sLoserSora;
        if (SubstituteExits(true)) KeepSoraLying(sora);
        sHoldWanted = true;
        sEndAfterHold = true;
        LogLine("mickey: %s's Mickey is down: our Mickey leaves, then our Game Over too", DescribePlayer(winnerTag));
        return;
    }
    sEndAfterHold = sHoldWanted;
    KnockDownMickeyEnd();
    LogLine("mickey: %s's Mickey is down: our Game Over too", DescribePlayer(winnerTag));
}

void HandleWinnerMessage(const Message& msg, unsigned sender) {
    const Byte type = msg.head.type;
    if (type > kMsgMickeyDown || msg.head.epoch <= sLastSeen[type]) return;
    // Only the Mickey player counts: the one this Game Over follows, or before it the draw's winner.
    const Byte winner = (sOverWinner != 0) ? sOverWinner : sRollWinner;
    if (winner == 0 || sender + 1 != winner) return;
    sLastSeen[type] = msg.head.epoch;

    if (type == kMsgChoice) {
        sChoiceRoll = msg.head.epoch;
        sChoiceValue = msg.value;
        LogLine("mickey: %s chose %s (roll %u)", DescribePlayer(winner),
            msg.value == kChoiceKeepGoing ? "'I won't give up'" : "'It's all over'", msg.head.epoch);
    } else if (type == kMsgRevived) {
        WinnerSoraRevived(msg.value, winner);
    } else if (type == kMsgMickeyDown) {
        WinnerMickeyDefeated(winner);
    }

    // Mickey's turn in this draw is finished once Sora is back, he fell, or the winner gave up: the next down gets a
    // fresh draw and the winner's messages stop counting.
    const bool finished = type == kMsgRevived || type == kMsgMickeyDown ||
                          (type == kMsgChoice && msg.value != kChoiceKeepGoing);
    if (finished) {
        RetireDraw(RetireReasonFor(type));
        if (type != kMsgChoice) sOverWinner = 0;
    }
}

// How long the Mickey player has been silent (his heartbeat comes twice a second), counted from this Game Over at the earliest.
Dword WinnerSilentMs() {
    const Dword now = NetLinkNowMs();
    Dword heard = 0;
    if (sOverWinner != 0 && sOverWinner - 1u < kPartyPlayerCount) heard = sPeerInfo[sOverWinner - 1u].ms;
    const bool heardAfterStart = heard != 0 && now - heard < now - sOverStartMs;
    return now - (heardAfterStart ? heard : sOverStartMs);
}

void DropTheirMickeyIfPlayerLeft() {
    if (!friend_leave::MickeyPlayerGone(sRescue && sOtherMickeyOut, sOverWinner, NetLinkPartyMask(), sWinnerRestarted,
            WinnerSilentMs()))
        return;
    LogLine("mickey: %s is gone while their Mickey was out (left, restarted or silent)", DescribePlayer(sOverWinner));
    WinnerSoraRevived(kReviveHealingLight, sOverWinner);
    RetireDraw("the Mickey player left");
    sOverWinner = 0;
}

// ===============================================================================================================
// Hooks on the Game Over

void MarkMickeyBranch(Addr branchFlag, Addr callbackSlot, Addr sora) {
    const bool gameRolledMickey = ReadAt<Byte>(branchFlag) != 0;
    WriteAt<Byte>(branchFlag, 1);
    WriteAt<Qword>(callbackSlot, GameBase() + kFnWhiteChoice);
    sSeat = (sRollWinner == MyTag()) ? Seat::Winner : Seat::Loser;
    sOverRoll = sRollId;
    sOverWinner = sRollWinner;
    sOverStartMs = NetLinkNowMs();
    sWinnerRestarted = false;
    sWinnerUpFrom = 0;
    sWinnerSora = (sSeat == Seat::Winner) ? sora : 0;
    const char* gameSaid = gameRolledMickey ? "Mickey" : "no Mickey";
    if (sSeat == Seat::Winner) {
        LogLine("mickey: Game Over, roll %u: we won Mickey: the white screen with its choices (the game's own roll "
            "said %s)",
            sOverRoll, gameSaid);
    } else {
        LogLine("mickey: Game Over, roll %u: %s won Mickey: the white screen without choices, we wait for theirs (the "
            "game's own roll said %s)",
            sOverRoll, DescribePlayer(sOverWinner), gameSaid);
    }
}

int* __fastcall HookGameOverCtor(int* obj, std::intptr_t arg2, int kind) {
    sGaveUpObj = 0;
    const Flow flow = ChooseFlow(kind);
    const bool ourMickeyFell = sRescue && sWinnerSora != 0;
    const Addr sora = ActorHead();

    sCtorMode = flow;
    int* const created = sRealCtor(obj, arg2, kind);
    sCtorMode = Flow::Vanilla;
    sOverWinner = 0;  // a new Game Over follows the draw's winner only if it takes the Mickey branch
    if (flow == Flow::Vanilla) return created;

    const Addr over = reinterpret_cast<Addr>(obj);
    const Addr branchFlag = over + kOverMickeyFlag;
    const Addr callbackSlot = over + kOverCallback;

    if (flow == Flow::MickeyBranch) {
        MarkMickeyBranch(branchFlag, callbackSlot, sora);
        return created;
    }

    // ordinary Game Over in every game
    if (ReadAt<Byte>(branchFlag) != 0) {
        WriteAt<Byte>(branchFlag, 0);
        WriteAt<Qword>(callbackSlot, 0);
        sRealMissionEnd();
    }
    sSeat = Seat::Idle;
    if (ourMickeyFell) {
        sWinnerSora = 0;
        SendRepeated(kMsgMickeyDown, sOverRoll, 0);
        RetireDraw("our Mickey is down");
        LogLine("mickey: our Mickey is down: the normal Game Over (the others' too)");
    } else {
        const char* why = sRescue ? "after the other player's Mickey" : "nobody won Mickey";
        LogLine("mickey: Game Over, %s: the normal Game Over", why);
    }
    return created;
}

void __fastcall HookMissionEnd() {
    if (sCtorMode == Flow::MickeyBranch) {
        LogLine("mickey: the room's mission stays (the Mickey branch)");
        return;
    }
    sRealMissionEnd();
}

void __fastcall OnMickeySpawn() {
    if (sSuppressSpawn) {
        LogLine("mickey: no Mickey in our game (the other player has him)");
        return;
    }
    sRealSpawn();
}

void __fastcall HookWhiteChoice(int option, Addr menu) {
    const bool isOurPick = !sInjectingChoice && sSeat == Seat::Winner &&
                           (option == kChoiceAllOver || option == kChoiceKeepGoing);
    if (isOurPick) {
        SendRepeated(kMsgChoice, sOverRoll, static_cast<Byte>(option));
        sSeat = Seat::Idle;
        if (option == kChoiceKeepGoing) {
            sRescue = true;
            LogLine("mickey: we chose 'I won't give up': Mickey comes; the others' games go back to the field (they stay "
                "down)");
        } else {
            sWinnerSora = 0;
            RetireDraw("we chose 'It's all over'");
            LogLine("mickey: we chose 'It's all over': the normal Game Over in every game");
        }
    }
    sRealChoice(option, menu);
}

int OverStepOf(int* obj) { return ReadAt<int>(reinterpret_cast<Addr>(obj) + kOverStep); }

// The loser's Game Over step: the winner chose to continue. Let the game's own leave step run so the world resumes and
// Mickey is spawned.
Qword LoserContinues(int* obj, Addr self) {
    WriteAt<int>(self + kOverStep, kStepLeave);
    const Addr sora = ActorHead();
    const Word usesA = ReadExe<Word>(kAddrMickeyUses);
    const Word usesB = ReadExe<Word>(kAddrMickeyUses + 2);
    sSuppressSpawn = !sStandInEnabled;
    sStandInSpawning = sStandInEnabled;
    sSpawnSora = sora;
    const Qword more = sRealUpdate(obj);
    sSuppressSpawn = false;
    sStandInSpawning = false;
    sSeat = Seat::Idle;
    sRescue = true;
    sOtherMickeyOut = true;

    const Addr newPlayer = CurrentPlayer();
    if (sStandInEnabled && newPlayer != 0 && newPlayer != sora) {
        // The spawn bumped the game's Mickey counter for an appearance that did not take place here.
        WriteAt<Word>(GameBase() + kAddrMickeyUses, usesA);
        WriteAt<Word>(GameBase() + kAddrMickeyUses + 2, usesB);
        sStandIn = newPlayer;
        sLoserSora = static_cast<Addr>(ReadExe<Qword>(kAddrSetAsideSora));
        sPoseCount = 0;
        sMotionCount = 0;
        sMotionMiss = 0;
        sLastMotion = 0xFFFFFFFF;
        PadBlock(PadOwner::Mickey, kPadBlockExceptStart);
        sCameraSets = 0;
        sHudSets = 0;
        AimCamera();
        KeepHudOnSora();
        LogLine("mickey: %s chose 'I won't give up': back to the field with our own Mickey (%s, object %#x, "
            "exe+0x%llX) standing in for theirs; our Sora (%s) lies; our buttons blocked but Start",
            DescribePlayer(sOverWinner), ModelNameOf(newPlayer), ObjectIdOf(newPlayer),
            static_cast<unsigned long long>(newPlayer - GameBase()),
            sLoserSora == sora ? "kept by the game" : "NOT the one the game kept");
        return more;
    }
    if (sStandInEnabled)
        LogLine("mickey: Mickey's spawn made no new player here: the step 2 way (no Mickey on our screen)");
    const FadeFn fadeIn = reinterpret_cast<FadeFn>(GameBase() + kFnFadeIn);
    fadeIn(GameBase() + kAddrFade, kFadeLength, 1);
    sHoldWanted = true;
    LogLine("mickey: %s chose 'I won't give up': back to the field (white fades in), our Sora stays down",
        DescribePlayer(sOverWinner));
    return more;
}

// The winner got up before their Game Over began (or never had one): their white screen will not come.
bool WinnerIsUpAgain() {
    if (sOverWinner == 0 || sOverWinner - 1u >= kPartyPlayerCount) return false;
    PeerPose pose{};
    const bool known = NetLinkPlayerRecent(sOverWinner - 1u, pose, kPresentPoseMs);
    return game_over::StepWinnerUp(sWinnerUpFrom, sPeerInfo[sOverWinner - 1u].noGameOver, known, pose.downed, pose.hp,
        NetLinkNowMs());
}

// The loser's Game Over step: the plain Game Over takes over (winner chose "It's all over", or no choice is coming:
// `why`).
Qword LoserEnds(int* obj, Addr self, const char* why) {
    const Qword more = sRealUpdate(obj);
    if (OverStepOf(obj) == kStepChoices) return more;  // the white menu is not up yet; retry next frame
    sSeat = Seat::Idle;
    sInjectingChoice = true;
    sRealChoice(kChoiceAllOver, 0);
    sInjectingChoice = false;
    sGaveUpObj = self;
    LogLine("mickey: %s: the normal Game Over", why);
    return 1;
}

Qword __fastcall HookGameOverUpdate(int* obj) {
    const Addr self = reinterpret_cast<Addr>(obj);

    // After "It's all over" the loser keeps the Continue / Load menu open.
    if (sGaveUpObj != 0 && self == sGaveUpObj && OverStepOf(obj) == kStepGaveUp) return 1;

    const bool notWaiting = sSeat != Seat::Loser || self != GameOverObject() || OverStepOf(obj) != kStepChoices;
    if (notWaiting) return sRealUpdate(obj);

    const bool answered = sChoiceRoll == sOverRoll && sChoiceValue != 0;
    // No word from the Mickey player for 5 s since this Game Over began, or from the host, or his game restarted: the
    // plain Game Over applies.
    const bool quiet = sWinnerRestarted || NetLinkPartyAgeMs() > kSilenceLimitMs || WinnerSilentMs() > kSilenceLimitMs;

    if (answered && sChoiceValue == kChoiceKeepGoing) return LoserContinues(obj, self);
    if (answered && sChoiceValue == kChoiceAllOver)
        return LoserEnds(obj, self, "the Mickey player chose 'It's all over'");
    if (quiet) return LoserEnds(obj, self, "no word from the other players");
    if (WinnerIsUpAgain()) return LoserEnds(obj, self, "the Mickey player is up again");
    sWaitFrame = sFrameNo;
    return 1;  // nothing yet: the white screen stays up without choices
}

// ===============================================================================================================
// Hooks that keep the stand-in quiet

// The stand-in plays the winner's motions. His last-HP exit would run the game's exit in our game and raise our Sora
// before the winner's game reports it, so it is held back until the winner's word arrives (same for Healing Light).
void __fastcall HookLastHpLeave(Addr mickey) {
    const bool ours = sStandIn != 0 && mickey == sStandIn;
    if (!ours) {
        sRealLastHpLeave(mickey);
        return;
    }
    if (sHeldExits++ < 5)
        LogLine("mickey: our Mickey's last-HP exit held: it runs when the Mickey player's Sora is up");
}

void __fastcall OnMickeyLeave(Addr mickey) {
    const bool ours = sStandIn != 0 && mickey == sStandIn;
    if (!ours) {
        sRealLeave(mickey);
        return;
    }
    if (sHeldExits++ < 5)
        LogLine("mickey: our Mickey's Healing Light exit held: it runs when the Mickey player's Sora is up");
}

void __fastcall OnMickeyReraise(Qword* args) {
    if (sStandIn == 0) {
        sRealReraise(args);
        return;
    }
    if (sHeldExits++ < 5)
        LogLine("mickey: Healing Light's Sora revive (trap_obj_reraise) held: it runs with our Mickey's exit");
}

void __fastcall OnMickeyMenuBuild(Addr menu) {
    const Addr ownerField = menu + kOffMenuOwnerPtr;
    const bool buildForSora = sStandIn != 0 && sLoserSora != 0 && ReadAt<Qword>(ownerField) == sStandIn;
    if (!buildForSora) {
        sRealMenuBuild(menu);
        ItemTargetsMenuBuilt(menu);
        return;
    }
    WriteAt<Qword>(ownerField, sLoserSora);
    sRealMenuBuild(menu);
    WriteAt<Qword>(ownerField, sStandIn);
    ItemTargetsMenuBuilt(menu);
    if (sMenuBuilds++ == 0) LogLine("mickey: the command menu built for our own Sora (not our stand-in Mickey)");
}

void __fastcall OnMickeyCommandSet(Addr actor, int mode) {
    const bool isStandIn = sStandIn != 0 && actor == sStandIn;
    const bool inSpawn = sStandInSpawning && actor != sSpawnSora;
    if (isStandIn || inSpawn) {
        if (sCmdSkipped++ < 3)
            LogLine("mickey: our stand-in Mickey's own command set skipped (%s): the menu stays our Sora's",
                sStandIn != 0 ? "his first update" : "in his spawn");
        return;
    }
    sRealCommandSet(actor, mode);
}

Addr __fastcall HookMenuSlot(Addr menu, int slot, Dword command, void* source, Dword arg5, int priority) {
    const bool dropIt = sStandIn != 0 && static_cast<Addr>(ReadAt<Qword>(menu + kOffMenuOwnerPtr)) == sStandIn;
    if (!dropIt) return sRealMenuSlot(menu, slot, command, source, arg5, priority);
    if (sSlotsDropped++ == 0) LogLine("mickey: our Mickey's menu slot %d command %u dropped", slot, command);
    return 0;
}

// ===============================================================================================================
// Per-frame work

void TrackRoomAndOdds() {
    const Byte room[2] = {ReadExe<Byte>(kNow), ReadExe<Byte>(kNow + 1)};
    const bool loaded = FieldLoaded();
    sLoadFrames = loaded ? 0 : sLoadFrames + 1;
    const bool moved = room[0] != sRoomSeen[0] || room[1] != sRoomSeen[1];
    if (moved || sLoadFrames == 30) {
        if (GameOverObject() == 0) ResetRescue(sLoadFrames == 30 ? "a room load" : "room change");
        sRoomSeen[0] = room[0];
        sRoomSeen[1] = room[1];
    }
    sSettledFrames = (loaded && !moved) ? sSettledFrames + 1 : 0;
    if (moved) sChanceKnown = false;
    const bool battle = ReadExe<Dword>(kAntiInBattle) != 0;
    if (battle != sInBattle) {
        sInBattle = battle;
        sChanceKnown = false;
    }
    if (!sChanceKnown && sSettledFrames >= kFramesToSettle) {
        sCanHaveMickey = ReadOwnOdds(sMickeyChance);
        sChanceKnown = true;
    }
}

void HostDrawLogic() {
    bool othersDown = false;
    const bool together = CountPeersHere(&othersDown) > 0 && FieldLoaded() && ActorHead() != 0;
    const bool weAreDown = KnockDownIsLying() || CurrentHp() <= 0 || GameOverObject() != 0;
    const bool theyAreDown = together && othersDown;
    if (together && (weAreDown || theyAreDown) && sRollId == 0) DrawForParty();
    const bool calm = !weAreDown && !theyAreDown && !sRescue && sSeat == Seat::Idle;
    if (!calm)
        sCalmFrom = 0;
    else if (sCalmFrom == 0)
        sCalmFrom = sFrameNo;
    if (sRollId != 0 && sCalmFrom != 0 && sFrameNo - sCalmFrom > 120) {
        LogLine("mickey: everyone is up: roll %u dropped", sRollId);
        sRollId = 0;
    }
    if (sFrameNo % 10 == 0) SendOnce(kMsgRoll, sRollId, sRollWinner);
}

void PutSoraDownWhenBack() {
    const bool soraIsPlayer = ActorHead() != 0 && ActorHead() == CurrentPlayer();
    if (!(sHoldWanted && FieldLoaded() && soraIsPlayer)) return;
    sHoldWanted = false;
    sLyingSora = 0;
    PadBlock(PadOwner::Mickey, 0);  // the down takes over
    KnockDownMickeyHold();
    if (sReleaseAfterHold) KnockDownMickeyRelease();
    if (sEndAfterHold) KnockDownMickeyEnd();
    sReleaseAfterHold = false;
    sEndAfterHold = false;
}

void WatchStandIn() {
    if (sStandIn != 0 && (CurrentPlayer() != sStandIn || !sRescue)) {
        LogLine("mickey: our Mickey is no longer the player (player now %s): stand-in over",
            ModelNameOf(CurrentPlayer()));
        DropStandIn();
    }
    if (sStandIn == 0) return;
    AimCamera();
    KeepHudOnSora();
}

void SendWinnerMickeyPose() {
    const bool mickeyOut = sRescue && sWinnerSora != 0 && ActorHead() != 0 && ActorHead() != sWinnerSora &&
                           GameOverObject() == 0;
    if (!mickeyOut) return;
    const Addr mickey = ActorHead();
    PoseMessage pose = {};
    FillHead(pose.head, kMsgMickeyPose, sOverRoll);
    for (int axis = 0; axis < 3; ++axis)
        pose.pos[axis] = ReadAt<float>(mickey + kOffActorEntityBlock + kOffEntityPosition + 4 * axis);
    pose.angle = ReadAt<float>(mickey + kOffActorEntityBlock + kOffEntityYaw);
    pose.motion = ReadAt<Dword>(mickey + kOffActorMotionBlock);
    pose.otherBank = (ReadAt<Qword>(mickey + kActorAltBank) != 0) ? 1 : 0;
    const Addr stats = static_cast<Addr>(ReadAt<Qword>(mickey + kOffActorStatBlock));
    pose.hp = stats ? ReadAt<Int32>(stats) : 0;
    pose.maxHp = stats ? ReadAt<Int32>(stats + 4) : 0;
    NetLinkSendRaw(&pose, sizeof(pose));
}

void ReportSoraRevived() {
    if (sBackSora != 0 && ActorHead() != sBackMickey) {
        sBackSora = 0;
        sBackMickey = 0;
    }
    const Int32 hp = CurrentHp();
    const bool soraBack = sRescue && sWinnerSora != 0 && GameOverObject() == 0 &&
                          CurrentPlayer() == sWinnerSora && hp > 0;
    if (!soraBack) return;
    if (ActorHead() != sWinnerSora) {
        sBackSora = sWinnerSora;
        sBackMickey = ActorHead();
    }
    const bool fullHealth = hp >= CurrentMaxHp();
    if (fullHealth)
        LogLine("mickey: Healing Light: our Sora is up; the others stay down: Cure gets them up");
    else
        LogLine("mickey: Mickey's last HP got our Sora up with HP %d: the others stay down: Cure gets "
            "them up",
            hp);
    SendRepeated(kMsgRevived, sOverRoll, fullHealth ? kReviveHealingLight : kReviveLastHp);
    RetireDraw("our Sora is back");
    sRescue = false;
    sWinnerSora = 0;
}

// Our white screen has no choices: without a word on it the game looks frozen.
void ShowWhoDecides() {
    static bool shown = false;
    const bool now = sWaitFrame != 0 && sFrameNo - sWaitFrame <= kWaitFrames;
    if (now == shown) return;
    shown = now;
    if (!now) {
        ScreenTextClear(kWaitSlot);
        return;
    }
    char name[32] = "", line[48];
    NameTagsPlayerName(sOverWinner - 1u, name, sizeof name);
    std::snprintf(line, sizeof line, "%s decides...", name);
    ScreenTextSet(kWaitSlot, line, 256, kWaitY, kWaitColor, 0x18, 2, kScreenTextOverFade);
    LogLine("mickey: our white screen says that %s decides", DescribePlayer(sOverWinner));
}

void RunFrame() {
    ShowWhoDecides();
    TrackRoomAndOdds();

    if (sFrameNo % 30 == 0)
        SendOnce(kMsgInfo, 0, GameOverObject() == 0 ? kInfoNoGameOver : 0, (sChanceKnown && sCanHaveMickey) ? 1 : 0,
            sMickeyChance);

    // The host draws ahead of time: Game Overs only begin once every player here is down, and each game decides its
    // own at that moment.
    if (sIsHost) HostDrawLogic();

    DropTheirMickeyIfPlayerLeft();
    PutSoraDownWhenBack();
    WatchStandIn();
    SendWinnerMickeyPose();
    ReportSoraRevived();
}

}  // namespace

// ===============================================================================================================
// Public interface

namespace {

void ReadTestWinnerSetting() {
    char text[16];
    if (!SettingText("KH2COOP_TEST_MICKEY_WINNER", text, sizeof(text))) return;
    if (_stricmp(text, "host") == 0) {
        sForcedWinner = 1;
    } else if (_stricmp(text, "friend") == 0) {
        sForcedWinner = 2;
    } else {
        const bool isPlayerN = (text[0] == 'p' || text[0] == 'P') && text[1] >= '1' && text[1] <= static_cast<char>('0' + kPartyPlayerCount) && text[2] == 0;
        sForcedWinner = isPlayerN ? text[1] - '0' : 0;
    }
}

void HookStandInSupport() {
    if (PrologueMatches(kSoraRevive, kSigRevive, sizeof(kSigRevive)))
        sRealRevive = reinterpret_cast<ActorFn>(GameBase() + kSoraRevive);
    sCameraOk = PrologueMatches(kCameraSet, kSigCameraSet, sizeof(kSigCameraSet));
    sHudOk = PrologueMatches(kHudSet, kSigHudSet, sizeof(kSigHudSet));
    if (!sHudOk) LogLine("mickey sync: the HUD setter doesn't match this build: the loser's HUD shows Mickey");
    if (!sCameraOk) LogLine("mickey sync: the camera setter doesn't match this build: SPECTATE off can't keep the camera on our Sora");

    bool exitsOk = sRealRevive != nullptr;
    exitsOk = exitsOk && Install(kFnMickeyLeave, kSigMickeyLeave, &OnMickeyLeave, sRealLeave, "Mickey's Healing Light exit");
    exitsOk = exitsOk && Install(kFnReraise, kSigReraise, &OnMickeyReraise, sRealReraise,
                                 "trap_obj_reraise (Healing Light's revive)");
    exitsOk = exitsOk &&
              Install(kFnLastHpLeave, kSigLastHpLeave, &HookLastHpLeave, sRealLastHpLeave, "Mickey's last-HP exit");
    if (!exitsOk) {
        sStandInEnabled = false;
        LogLine("mickey sync: Mickey's exit / the Sora revive don't match this build: no Mickey in the loser's "
            "game");
        return;
    }

    bool menusOk = Install(kFnCommandSet, kSigCommandSet, &OnMickeyCommandSet, sRealCommandSet,
                           "an actor's own command set");
    if (menusOk) {
        sMenuHooked = Install(kFnMenuBuild, kSigMenuBuild, &OnMickeyMenuBuild, sRealMenuBuild, "command menu build");
        menusOk = sMenuHooked;
    }
    if (menusOk) menusOk = Install(kFnMenuSlot, kSigMenuSlot, &HookMenuSlot, sRealMenuSlot, "command menu slot");
    if (!menusOk) LogLine("mickey sync: the command menu hooks don't match this build: the loser's menu shows Mickey's");
}

}  // namespace

void RescueShareInit(bool host) {
    if (SettingInt("KH2COOP_MICKEY_SYNC", 1) != 1) return;
    sRandom.seed(static_cast<Dword>(GetTickCount64() ^ GetCurrentProcessId()));
    ReadTestWinnerSetting();

    const bool callTargetsOk = PrologueMatches(kFnMickeyAllowed, kSigMickeyAllowed, sizeof(kSigMickeyAllowed)) &&
                               PrologueMatches(kFnFadeIn, kSigFadeIn, sizeof(kSigFadeIn)) &&
                               PrologueMatches(kBringBack, kSigBringBack, sizeof(kSigBringBack));
    if (!callTargetsOk) {
        LogLine("mickey sync: OFF: function bytes differ (other game build?)");
        return;
    }

    bool core = Install(kFnGameOverCtor, kSigGameOverCtor, &HookGameOverCtor, sRealCtor,
                        "Game Over start (Mickey roll)");
    core = core && Install(kFnMissionEnd, kSigMissionEnd, &HookMissionEnd, sRealMissionEnd, "mission end (Game Over)");
    core = core && Install(kFnGameOverUpdate, kSigGameOverUpdate, &HookGameOverUpdate, sRealUpdate,
                           "Game Over update");
    core = core && Install(kFnMickeySpawn, kSigMickeySpawn, &OnMickeySpawn, sRealSpawn, "Mickey's spawn");
    core = core && Install(kFnWhiteChoice, kSigWhiteChoice, &HookWhiteChoice, sRealChoice,
                           "Mickey's white screen choice");
    sEnabled = core;

    if (sEnabled && sStandInEnabled) HookStandInSupport();

    const char* headline = sEnabled ? "on (Mickey only when the whole party is down: one roll for the party; the "
                                      "winner plays Mickey, the others wait down, then their Sora can Cure them)"
                                    : "OFF: a hook could not be installed";
    const char* detail = "";
    if (sEnabled)
        detail = sStandInEnabled ? "; the loser's game shows its own Mickey, driven by the winner's"
                                 : "; no Mickey in the loser's game (its hooks failed)";
    LogLine("mickey sync: %s%s", headline, detail);
    RescueShareSetRole(host);
}

void RescueShareOnPeerRestart(unsigned id) {
    if (sOverWinner == id + 1) sWinnerRestarted = true;  // the next frame (or the white screen) frees us
}

// The Mickey player's messages carry the host's roll number, so a new host's numbers are not above the ones seen.
void RescueShareOnHostRestart() {
    for (Dword& seen : sLastSeen) seen = 0;
    sChoiceRoll = 0;
    sChoiceValue = 0;
}

void RescueShareSetRole(bool host) {
    if (!sEnabled) return;
    sIsHost = host;
    // Back to the values of a fresh start: no draw, no Game Over, no rescue, no stand-in.
    for (PeerInfo& slot : sPeerInfo) slot = PeerInfo{};
    sRollId = 0;
    sRollWinner = 0;
    sRollHeardMs = 0;
    sCalmFrom = 0;
    sRollCounter = 0;
    sCtorMode = Flow::Vanilla;
    sSeat = Seat::Idle;
    sOverRoll = 0;
    sOverWinner = 0;
    sOverStartMs = 0;
    sWinnerRestarted = false;
    sChoiceRoll = 0;
    sChoiceValue = 0;
    sSuppressSpawn = false;
    sInjectingChoice = false;
    sGaveUpObj = 0;
    sRescue = false;
    sOtherMickeyOut = false;
    sWinnerSora = 0;
    sHoldWanted = false;
    for (Dword& seen : sLastSeen) seen = 0;
    PadBlock(PadOwner::Mickey, 0);
    sStandIn = 0;
    sLoserSora = 0;
    sStandInSpawning = false;
    sSpawnSora = 0;
    sPose = {};
    sPoseMs = 0;
    sReleaseAfterHold = false;
    sEndAfterHold = false;
    sBackSora = 0;
    sBackMickey = 0;
    sLyingSora = 0;
}

void RescueShareOnPacket(const char* buf, int n) {
    if (!sEnabled) return;

    if (n == static_cast<int>(sizeof(PoseMessage))) {
        PoseMessage pose;
        std::memcpy(&pose, buf, sizeof(pose));
        const bool wrong = pose.head.version != kWireVersion || pose.head.build != NetLinkBuild() ||
                           pose.head.type != kMsgMickeyPose;
        if (wrong) return;
        if (sOverWinner == 0 || NetLinkReceivePlayerId() + 1 != sOverWinner) return;  // only the Mickey player
        if (!packet_checks::PositionOk(pose.pos) || !packet_checks::YawOk(pose.angle)) return;
        sPose = pose;
        sPoseMs = NetLinkNowMs();
        if (sStandIn != 0 && sPoseCount++ == 0)
            LogLine("mickey: first pose of their Mickey: (%.0f, %.0f, %.0f), motion %u, HP %d/%d", pose.pos[0],
                pose.pos[1], pose.pos[2], pose.motion, pose.hp, pose.maxHp);
        return;
    }

    if (n != static_cast<int>(sizeof(Message))) return;
    Message msg;
    std::memcpy(&msg, buf, sizeof(msg));
    if (msg.head.version != kWireVersion || msg.head.build != NetLinkBuild()) return;

    const unsigned sender = NetLinkReceivePlayerId();
    switch (msg.head.type) {
    case kMsgInfo: {
        if (sender >= kPartyPlayerCount) return;
        PeerInfo& info = sPeerInfo[sender];
        info.eligible = msg.eligible != 0;
        info.chance = msg.chance;
        info.noGameOver = msg.value == kInfoNoGameOver;
        info.ms = NetLinkNowMs();
        return;
    }
    case kMsgRoll:
        if (sIsHost || sender != 0) return;  // only the host announces draws
        if (msg.head.epoch != sRollId && msg.head.epoch != 0)
            LogLine("mickey: the host's roll %u: %s gets Mickey", msg.head.epoch, DescribePlayer(msg.value));
        sRollId = msg.head.epoch;
        sRollWinner = msg.value;
        sRollHeardMs = NetLinkNowMs();
        return;
    default:
        HandleWinnerMessage(msg, sender);
        return;
    }
}

void RescueShareFrame() {
    if (!sEnabled) return;
    ++sFrameNo;
    __try {
        RunFrame();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

std::uintptr_t RescueTakeSora() {
    if (!sEnabled || !sRescue) return 0;
    if (sStandIn != 0 && sLoserSora != 0) return ActorHead() != sLoserSora ? sLoserSora : 0;
    if (sWinnerSora == 0) return 0;
    return ActorHead() != sWinnerSora ? sWinnerSora : 0;
}

std::uintptr_t RescueHandBackSora() {
    if (!sEnabled || sBackSora == 0) return 0;
    return ActorHead() == sBackMickey ? sBackSora : 0;
}

void RescueAfterUpdate(std::uintptr_t actor) {
    if (sStandIn == 0 || actor != sStandIn) return;
    if (NetLinkNowMs() - sPoseMs > kPoseMaxAgeMs) return;
    const Addr entity = actor + kOffActorEntityBlock;
    const Addr position = entity + kOffEntityPosition;

    float delta[3];
    for (int axis = 0; axis < 3; ++axis) delta[axis] = sPose.pos[axis] - ReadAt<float>(position + 4 * axis);
    const float distSq = delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2];
    const float blend = (distSq > 300.0f * 300.0f) ? 1.0f : 0.5f;
    for (int axis = 0; axis < 3; ++axis)
        WriteAt<float>(position + 4 * axis, ReadAt<float>(position + 4 * axis) + delta[axis] * blend);
    WriteHeading(actor, sPose.angle);
    std::memset(reinterpret_cast<void*>(actor + kOffActorVelocityVec), 0, 3 * sizeof(float));
    std::memset(reinterpret_cast<void*>(actor + kOffActorCarriedRef), 0, 3 * sizeof(float));
    std::memset(reinterpret_cast<void*>(actor + kOffActorAcceleration), 0, 0x18);

    if (sPose.motion == sLastMotion) return;
    sLastMotion = sPose.motion;
    const int motion = static_cast<int>(sPose.motion);
    if (sPose.otherBank != 0 || !ProxyHasMotion(actor, motion)) {
        if (sMotionMiss++ < 20)
            LogLine("mickey: their Mickey's motion %u isn't in our Mickey's set%s: not played", sPose.motion,
                sPose.otherBank != 0 ? " (from another file)" : "");
        return;
    }
    ProxySetMotion(actor, motion);
    if (sMotionCount++ < 60) LogLine("mickey: our Mickey plays their Mickey's motion %u", sPose.motion);
}

bool RescueSubstitute(std::uintptr_t actor) {
    if (actor == 0) return false;
    return actor == sStandIn || actor == sLyingSora;
}

bool RescueTheirsOut() { return sEnabled && sOtherMickeyOut; }

// Our own Mickey rescue is running (the stand-in is out, or its hold was asked for).
bool RescueOwnRunning() { return sStandIn != 0 || sHoldWanted; }

bool RescueShareHooksMenuBuild() { return sMenuHooked; }

}  // namespace kh2coop
