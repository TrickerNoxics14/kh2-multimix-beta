// Companion sync.
//
// 1. Party places. A Drive Form or a summon empties Donald's and Goofy's places. The same companions then step out in
//    every game and come back only when no player needs their places. Our own hold is read from who called the game's
//    leave (g_heldByUs). Another player's comes as a bitmask in a "KH2O" packet, trusted only while that player is in
//    our room.
//    The game lists places to rebuild later, and its leave appends to that list with no bound, so we save it before
//    every leave and repair it after. The bring-back is narrowed to places nobody holds. While another player is
//    already in another room we wait ten seconds: rebuilding right before our own room load crashes the game.
//
// 2. Companion status. The host's companions are the real ones. Their HP, MP, MP charge and KO travel to the friends
//    in "KH2S" packets, and the friends' copies stop thinking and mirror them. HP or MP a friend gives a copy (a Cure,
//    an item) travels back to the host.
//
// KH2COOP_COMPANION_SYNC=0 switches the module off; every PC should use the same value.

#include "companion_sync.hpp"

#include <windows.h>
#include <intrin.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "ally_leads.hpp"
#include "avatar_link.hpp"
#include "body_fx.hpp"
#include "common.hpp"
#include "companion_places.hpp"
#include "follow.hpp"
#include "form_look.hpp"
#include "freed_actor_rules.hpp"
#include "friend_leave_rules.hpp"
#include "friend_limbo_rules.hpp"
#include "friend_table.hpp"
#include "limit_pick_rules.hpp"
#include "limit_sync.hpp"
#include "summon_end_rules.hpp"
#include "mickey_sync.hpp"
#include "party_link.hpp"
#include "puppet.hpp"
#include "packet_checks.hpp"
#include "summon_start_rules.hpp"
#include "world_census.hpp"
#include "world_sync.hpp"
#include "offsets.hpp"

extern "C" IMAGE_DOS_HEADER __ImageBase;  // this DLL's own image, to tell which summon dismissals are ours

namespace kh2coop {

namespace {

using Byte = std::uint8_t;
using Word = std::uint16_t;
using Dword = std::uint32_t;
using Qword = std::uint64_t;
using Addr = std::uintptr_t;

// ---- Game facts ----------------------------------------------------------------------------------------------

// Packet tags (little-endian ASCII)
constexpr Dword kPlacesTag = 0x4F32484B;
constexpr Dword kStatusTag = 0x5332484B;
constexpr Word kWireVersion = 1;
constexpr Byte kKindStatus = 0;
constexpr Byte kKindGain = 1;

// Data, as offsets from the exe base
constexpr Addr kNow = static_cast<Addr>(::kh2coop::offsets::kNow);
constexpr Addr kFriend1Actor = static_cast<Addr>(::kh2coop::offsets::kFriend1Actor);
constexpr Addr kForm = static_cast<Addr>(::kh2coop::offsets::kForm);
constexpr Addr kSummonState = static_cast<Addr>(::kh2coop::offsets::kSummonState);
constexpr Addr kRebuildListRva = 0x2AE9788;
constexpr Addr kRebuildCountRva = 0x2AE9790;
constexpr int kRebuildCap = 2;
constexpr Addr kPartyTableRva = 0x2A252F0;
constexpr Addr kFadeSecondsRva = 0x623BC0;

// Fields inside an actor
constexpr Addr kActorObjectRow = 0x918;
constexpr Addr kActorStateFlags = 0x9B8;
constexpr Dword kFlagLeaving = 0x10;
constexpr Dword kFlagKnockedOut = 0x4;
constexpr Addr kActorStatBlock = 0x5C0;
constexpr Addr kActorReviveFlags = 0x6C8;
constexpr Dword kReviveViaHeal = 0x4000;

// Fields inside a stat block
constexpr Addr kStatHpNow = 0x0;
constexpr Addr kStatHpCap = 0x4;
constexpr Addr kStatMpNow = 0x180;
constexpr Addr kStatMpCap = 0x184;
constexpr Addr kStatMpRefill = 0x1C0;
constexpr int kGainStatHp = 0;
constexpr int kGainStatMp = 32;

// Game functions
constexpr Addr kFnCharKind = 0x3B5B20;
constexpr Addr kFnPlaceForKind = 0x3E31C0;
constexpr Addr kFnInActorList = 0x3BA720;
constexpr Addr kLeave = static_cast<Addr>(::kh2coop::offsets::kLeave);
constexpr Addr kFnLeaveBoth = 0x400A30;
constexpr Addr kBringBack = static_cast<Addr>(::kh2coop::offsets::kBringBack);
constexpr Addr kFnSummonEnd = 0x3DE080;
constexpr Addr kFnSummonDismiss = 0x3DE010;  // the game's summon dismissal
constexpr Addr kThink = static_cast<Addr>(::kh2coop::offsets::kThink);
constexpr Addr kFnRevive = 0x3C3C30;
// The stars over a knocked-out companion: effect 14 of the group every room has, kept in the actor, placed on its shape 16.
constexpr Addr kFnCreateEffect = 0x2C6B30;   // (group, id, 1, 1, 0, 0) -> effect instance
constexpr Addr kFnEffectPlace = 0x2BE970;    // (effect) -> float[4]
constexpr Addr kFnShape = static_cast<Addr>(::kh2coop::offsets::kCollision);   // (actor, kind, -1)
constexpr Addr kFnShapeOf = static_cast<Addr>(::kh2coop::offsets::kShapeOf);   // (out, actor, shape): the place is at out +0x18
constexpr Addr kFnFadeEffect = static_cast<Addr>(::kh2coop::offsets::kFadeEffect);
constexpr Addr kCommonEffects = 0x2AE7508;
constexpr Addr kActorStars = 0xDC8;
constexpr Addr kActorMotionId = 0x180;
constexpr int kStarsEffect = 14, kHeadShape = 16, kLyingMotion = 54;

// Return addresses (RVAs) that identify who called a hooked function
constexpr Dword kCallerDriveLeave = 0x400B92;
constexpr Dword kCallerSummonLeave = 0x3DE5B6;
constexpr Dword kCallerDriveEndFirst = 0x40CC6B;
constexpr Dword kCallerDriveEndSecond = 0x40CF96;

// Timing and pacing
constexpr Dword kStaleAfterMs = 1000;
constexpr Dword kAwayGraceMs = 10000;
constexpr Qword kFramesPerSend = 6;
// A released place must stay free this long before its member comes back, and a member just brought back is not sent
// away again until it settled. A one-packet release during a form change otherwise sends away a member whose formation
// index (actor +0xE0C) is not set yet, and the game crashes at exe+0x1B424F.
constexpr Qword kReleaseFrames = 20;
constexpr Qword kSettleFrames = 30;
constexpr Qword kFramesPerSummary = 600;
// A place whose member could not be built (no free friend-table cell) is retried every kRetryEvery frames, then every
// kRetrySlow frames after kPendingGiveUp. A Donald or Goofy place stays pending until it is built, has no party member
// or the room changes; the guest place (3) gets one retry.
constexpr Qword kRetryEvery = 10;
constexpr Qword kRetrySlow = 120;
constexpr Qword kPendingGiveUp = 3600;
constexpr Addr kActorFriendIndex = 0xDD0;   // the friend-table cell index the base constructor stored
constexpr Addr kActorFormationIndex = 0xE0C;  // 1 / 2 once the member constructor found the actor in cell 0 / 1
constexpr Dword kSeqJumpBack = 1000;

using LeaveOneFn = void(__fastcall*)(Addr, float);
using LeaveBothFn = void(__fastcall*)(float);
using PlainFn = void(__fastcall*)();
using ActorTaskFn = void(__fastcall*)(Addr);
using KindOfActorFn = int(__fastcall*)(Addr);
using PlaceOfKindFn = int(__fastcall*)(int);
using ListedFn = Byte(__fastcall*)(Addr);
using ReviveCallFn = int(__fastcall*)(Addr, int);

// Expected first bytes of the hooked functions
const Byte kBytesLeaveOne[10] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x30};
const Byte kBytesLeaveBoth[12] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x7C, 0x24, 0x18, 0x41, 0x56};
const Byte kBytesBringBack[10] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18};
const Byte kBytesSummonDismiss[6] = {0x48, 0x83, 0xEC, 0x48, 0x83, 0x3D};  // sub rsp,0x48; cmp [state],0
const Byte kBytesSummonEnd[9] = {0x40, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xF9};
const Byte kBytesThink[12] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x8B, 0x81, 0xB8, 0x09, 0x00, 0x00};

// ---- Packets -------------------------------------------------------------------------------------------------

#pragma pack(push, 1)
// Held places, sent by every player to everyone.
struct PlacesPacket {
    Dword tag;
    Word ver;
    Dword buildId;
    Dword counter;
    Word room;
    Byte placeMask;  // bit 0: Donald's place, bit 1: Goofy's place (held by the sender's form or summon)
    Byte formFlag;
    Byte summonFlag;
    Byte spare[3];
};

// One companion inside a status packet.
struct CompanionRecord {
    Dword objectId;
    std::int32_t hp;
    std::int32_t hpCap;
    std::int32_t mp;
    std::int32_t mpCap;
    float mpRefill;
    Byte knockedOut;
    Byte spare[3];
};

// Host to friends.
struct StatusPacket {
    Dword tag;
    Word ver;
    Dword buildId;
    Dword counter;
    Word room;
    Byte kind;
    Byte count;
    CompanionRecord rec[2];
};

// Friend to host.
struct GainPacket {
    Dword tag;
    Word ver;
    Dword buildId;
    Dword counter;
    Word room;
    Byte kind;
    Byte spare;
    Dword objectId;
    std::int32_t amount;
    std::int32_t stat;
    std::int32_t reaction;
};
#pragma pack(pop)

// Heals a friend gave our companions while our menu was open. Applied when it closes.
constexpr int kHeldGains = 4;
GainPacket g_heldGains[kHeldGains];
int g_heldGainCount = 0;

static_assert(sizeof(PlacesPacket) == 22, "PlacesPacket wire size");
static_assert(sizeof(CompanionRecord) == 28, "CompanionRecord wire size");
static_assert(sizeof(StatusPacket) == 74, "StatusPacket wire size");
static_assert(sizeof(GainPacket) == 34, "GainPacket wire size");

// A copy of the game's rebuild list.
struct RebuildList {
    Dword entry[kRebuildCap];
    int count;
};

// What one remote player last told us about the places their form or summon holds.
struct RemoteHold {
    PlacesPacket last = {};
    Dword heardMs = 0;  // 0 = nothing yet
    Dword awaySince = 0;
    Word awayRoom = 0;
};

// ---- State ---------------------------------------------------------------------------------------------------

bool g_enabled = false;
bool g_isHost = false;
bool g_statusEnabled = false;
Qword g_frameNo = 0;
Dword g_placesCounter = 0;

LeaveOneFn g_origLeaveOne = nullptr;
LeaveBothFn g_origLeaveBoth = nullptr;
PlainFn g_origBringBack = nullptr;
ActorTaskFn g_origSummonEnd = nullptr;
PlainFn g_origSummonDismiss = nullptr;
bool g_endSitesVerified = false;     // all 7 known call sites of exe+0x3DE010 read as 'call 3DE010'
Addr g_ourModuleLo = 0, g_ourModuleHi = 0;  // kh2coop.dll's image: a dismissal returning in here is OURS
std::uint32_t g_summonGen = 0;       // counts summon episodes (state 0/3 -> 1/2), seen by SummonEndRaceFrame
std::uint32_t g_summonGenState = 0;  // the state at the last frame
std::uint32_t g_skipLoggedGen = 0;   // the episode whose first skip was logged (0 = none)
std::uint32_t g_skipped = 0;         // asks skipped over the whole run
std::uint32_t g_endLogs = 0;
ActorTaskFn g_origThink = nullptr;

bool g_inSummonEnd = false;
Dword g_heldByUs = 0;
const char* g_heldByUsCause = "";
Dword g_sentAway = 0;
bool g_selfCall = false;
Addr g_sentActor[2] = {};          // per friend-table cell: the actor we sent away in this hold (the call is never repeated for it)
Dword g_listClamps = 0;            // times the game's rebuild list count was outside 0..2 and put back
Dword g_exactLeaves = 0;           // leaves where the game's own lookup would have flagged another actor
Dword g_loopStops = 0;             // sends refused because the same actor was sent once already and still stays
bool g_junkSeen[2] = {};

RemoteHold g_remote[kPartyPlayerCount];
Dword g_remoteWas = 0;
const char* g_remoteCause = "Drive Form";
Word g_lastRoom = 0;
int g_keptLogs = 0;
int g_repairLogs = 0;

Dword g_statusCounter = 0;
Dword g_gainCounter = 0;
Dword g_friendGainCounter[kPartyPlayerCount] = {};
Dword g_friendGainMs[kPartyPlayerCount] = {};
// Test switches (KH2COOP_DEBUG=1): pretend our Drive Form holds Goofy's place for a while, and go silent for a while.
Qword g_benchHoldUntil = 0;
Dword g_pendingPlaces = 0;   // places the bring-back could not build (friend table full): retried
Qword g_pendingSince[4] = {};     // per place (1 Donald, 2 Goofy, 3 a world guest; friend_table::PendingBit): when it was first refused
Qword g_pendingLastTry[4] = {};
bool g_pendingLoud[4] = {};       // the "still missing" line was logged
std::uint32_t g_guestTries = 0;   // retry builds of place 3 since it was last newly refused (at most one)
bool g_guestGaveUpLogged = false;
bool g_inRetry = false;
int g_retryPlace = 0;             // the place our own retry is building now (0 = none)
Dword g_releaseWait = 0;     // places let go, waiting kReleaseFrames before ours come back
Qword g_releaseSince = 0;
bool g_releaseDeferLogged = false;  // the 'ours come back after its end' line of this wait was logged
int g_releaseDeferLogs = 0;
Dword g_settling = 0;        // places whose members were just brought back
Qword g_settleUntil = 0;
Qword g_benchFlickerAt = 0, g_benchFlickerUntil = 0;  // formhold -N: held again one frame after the release
Qword g_benchSilentUntil = 0;
Dword g_koMaskSent = 0;
StatusPacket g_hostStatus = {};
Dword g_hostStatusMs = 0;

Dword g_thinksSkipped = 0;
Dword g_koCopies = 0;
Dword g_reviveCopies = 0;
Dword g_gainsForwarded = 0;
Dword g_gainsReceived = 0;
Dword g_mpCopies = 0;
Dword g_gainsRefused = 0;

// ---- Memory helpers ------------------------------------------------------------------------------------------

template <class T>
T Peek(Addr where) {
    return *reinterpret_cast<const volatile T*>(where);
}

Addr CompanionActor(int index) { return Peek<Addr>(GameBase() + kFriend1Actor + 8 * static_cast<Addr>(index)); }
Word CurrentRoom() { return Peek<Word>(GameBase() + kNow); }
bool IsKnockedOut(Addr actor) { return (Peek<Dword>(actor + kActorStateFlags) & kFlagKnockedOut) != 0; }

// For a member that is in the actor list (KO'd or not): the address of its stat block, otherwise 0.
Addr StatBlockOf(Addr actor) {
    Addr block = 0;
    __try {
        if (actor != 0) {
            const bool listed = reinterpret_cast<ListedFn>(GameBase() + kFnInActorList)(actor) != 0;
            if (listed) block = Peek<Addr>(actor + kActorStatBlock);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        block = 0;
    }
    return block;
}

Dword ObjectIdOf(Addr actor) {
    Dword result = 0;
    __try {
        const Addr entry = *reinterpret_cast<const Addr*>(actor + kActorObjectRow);
        if (IsObjectEntry(entry)) result = *reinterpret_cast<const Dword*>(entry);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        result = 0;
    }
    return result;
}

const char* ModelNameOf(Addr actor) {
    const char* text = "?";
    __try {
        const Addr entry = *reinterpret_cast<const Addr*>(actor + kActorObjectRow);
        if (IsObjectEntry(entry)) text = reinterpret_cast<const char*>(entry + 8);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        text = "?";
    }
    return text;
}

// ---- Places --------------------------------------------------------------------------------------------------

// Place 1 is Donald's, place 2 is Goofy's; every other number has no bit.
Dword PlaceBit(int place) { return CompanionPlaceBit(place); }

const char* PlaceLabel(int place) {
    switch (place) {
        case 1:
            return "Donald's place";
        case 2:
            return "Goofy's place";
        case 3:
            return "the guest's place";
        default:
            return "another place";
    }
}

// The party place the game assigns to an actor, as is; -1 if the game call faults.
int GamePlaceOf(Addr actor) {
    int place = -1;
    __try {
        const int kind = reinterpret_cast<KindOfActorFn>(GameBase() + kFnCharKind)(actor);
        place = reinterpret_cast<PlaceOfKindFn>(GameBase() + kFnPlaceForKind)(kind);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        place = -1;
    }
    return place;
}

// Only Donald's (1) and Goofy's (2) places count; anything else becomes 0.
int CompanionPlaceOf(Addr actor) {
    const int place = GamePlaceOf(actor);
    if (place != 1 && place != 2) return 0;
    return place;
}

bool InActorList(Addr actor) {
    bool listed = false;
    __try {
        listed = reinterpret_cast<ListedFn>(GameBase() + kFnInActorList)(actor) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        listed = false;
    }
    return listed;
}

// In the actor list and not already leaving.
bool StaysInParty(Addr actor) {
    if (actor == 0) return false;
    bool result = false;
    __try {
        if (reinterpret_cast<ListedFn>(GameBase() + kFnInActorList)(actor) != 0) {
            const Dword flags = *reinterpret_cast<const Dword*>(actor + kActorStateFlags);
            result = (flags & kFlagLeaving) == 0;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        result = false;
    }
    return result;
}

Dword ObjectIdOfPlace(int place) {
    Dword result = 0;
    __try {
        if (place >= 0 && place < 4) result = Peek<Word>(GameBase() + kPartyTableRva + 0x10 + 2 * static_cast<Addr>(place));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        result = 0;
    }
    return result;
}

Dword RvaOfAddress(void* address) { return static_cast<Dword>(reinterpret_cast<Addr>(address) - GameBase()); }

// ---- What the other players hold -----------------------------------------------------------------------------

bool IsRecent(const RemoteHold& hold) {
    if (hold.heardMs == 0) return false;
    return NetLinkNowMs() - hold.heardMs < kStaleAfterMs;
}

// Union of the places held by other players who are in our room.
Dword RemotePlaces() {
    const Word room = CurrentRoom();
    Dword mask = 0;
    for (const RemoteHold& hold : g_remote) {
        if (!IsRecent(hold)) continue;
        if (hold.last.room != room) continue;
        mask |= hold.last.placeMask;
    }
    return mask;
}

extern summon_start::CellView g_cellView[2];  // defined below (WatchStuckFriend's view of the cells)

// A companion cell holds a leaving actor, so a leave is in flight. A cell stuck LEAVING with a finished fade does not
// count: it would refuse every party Limit for good.
bool AnyCompanionLeaving() {
    for (int i = 0; i < 2; ++i) {
        const Addr actor = CompanionActor(i);
        if (actor == 0) continue;
        const bool stuck = summon_start::CellStuckLeaving(g_cellView[i]);
        bool leaving = false;
        __try {
            leaving = (*reinterpret_cast<const Dword*>(actor + kActorStateFlags) & kFlagLeaving) != 0;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            leaving = false;
        }
        if (limit_pick::CellLeaveInFlight(leaving, stuck)) return true;
    }
    return false;
}

// The first player in our room whose form or summon holds any of the given places, or nullptr.
const RemoteHold* FirstHolderOf(Dword mask) {
    const Word room = CurrentRoom();
    for (const RemoteHold& hold : g_remote) {
        if (!IsRecent(hold) || hold.last.room != room) continue;
        if ((hold.last.placeMask & mask) != 0) return &hold;
    }
    return nullptr;
}

// True while some player reports another room, for kAwayGraceMs counted from the first frame we noticed it (every
// player has their own clock). Stores that player's room in *roomOut.
bool SomeoneElsewhere(Word* roomOut) {
    const Dword now = NetLinkNowMs();
    const Word room = CurrentRoom();
    bool found = false;
    for (RemoteHold& hold : g_remote) {
        const bool sameOrSilent = !IsRecent(hold) || hold.last.room == room;
        if (sameOrSilent) {
            hold.awaySince = 0;
            continue;
        }
        const bool newlyAway = hold.awaySince == 0 || hold.awayRoom != hold.last.room;
        if (newlyAway) {
            hold.awaySince = (now != 0) ? now : 1;
            hold.awayRoom = hold.last.room;
        }
        if (now - hold.awaySince < kAwayGraceMs) {
            found = true;
            *roomOut = hold.last.room;
        }
    }
    return found;
}

// Should this place stay away from the party? ownEnd = the end being processed is our own form or summon.
bool PlaceStillNeeded(int place, bool ownEnd) {
    const Dword bit = PlaceBit(place);
    if ((RemotePlaces() & bit) != 0) return true;
    if (LimitSharePeerHolds(ObjectIdOfPlace(place))) return true;
    if (ownEnd) return false;
    return (g_heldByUs & bit) != 0;
}

// ---- The game's rebuild list ---------------------------------------------------------------------------------

// A count outside 0..2 means the game's unbounded append walked past the list. Read the two real slots, each place
// once: treating it as empty would drop places that are waiting.
void NoteListClamp(const char* where, int rawCount, int keptCount) {
    ++g_listClamps;
    static std::uint32_t logs = 0;
    if (friend_table::ShouldLogBudget(logs++, 20, 100))
        LogLine("companion sync: LIST GUARD: the game's rebuild list count was %d (valid 0..%d) at %s: read as %d entries "
            "(time %u)", rawCount, kRebuildCap, where, keptCount, g_listClamps);
}

RebuildList SnapshotList() {
    RebuildList snap = {};
    const int count = Peek<std::int32_t>(GameBase() + kRebuildCountRva);
    Dword raw[kRebuildCap] = {};
    for (int i = 0; i < kRebuildCap; ++i) raw[i] = Peek<Dword>(GameBase() + kRebuildListRva + 4 * static_cast<Addr>(i));
    bool corrupt = false;
    const friend_leave::List sane = friend_leave::Sanitize(raw, count, &corrupt);
    for (int i = 0; i < sane.count; ++i) snap.entry[i] = sane.entry[i];
    snap.count = sane.count;
    if (corrupt) NoteListClamp("a snapshot", count, sane.count);
    return snap;
}

void StoreList(const Dword* entries, int count) {
    for (int i = 0; i < count; ++i) *reinterpret_cast<Dword*>(GameBase() + kRebuildListRva + 4 * static_cast<Addr>(i)) = entries[i];
    *reinterpret_cast<std::int32_t*>(GameBase() + kRebuildCountRva) = count;
}

bool ListContains(const RebuildList& list, Dword value) {
    for (int i = 0; i < list.count; ++i) {
        if (list.entry[i] == value) return true;
    }
    return false;
}

bool LiveListEquals(const RebuildList& want) {
    if (Peek<std::int32_t>(GameBase() + kRebuildCountRva) != want.count) return false;
    for (int i = 0; i < want.count; ++i) {
        if (Peek<Dword>(GameBase() + kRebuildListRva + 4 * static_cast<Addr>(i)) != want.entry[i]) return false;
    }
    return true;
}

// After a leave call: the live list must equal the earlier one plus the newly added places, each once.
void RepairRebuildList(const RebuildList& earlier, const int* newPlaces, int howMany) {
    RebuildList want = earlier;
    bool lostOne = false;
    for (int k = 0; k < howMany; ++k) {
        if (newPlaces[k] < 0) continue;
        const Dword value = static_cast<Dword>(newPlaces[k]);
        if (ListContains(want, value)) continue;
        if (want.count >= kRebuildCap) {
            lostOne = true;
            continue;
        }
        want.entry[want.count] = value;
        want.count += 1;
    }
    if (LiveListEquals(want)) return;
    StoreList(want.entry, want.count);
    if (g_repairLogs++ < 10) {
        LogLine("companion sync: the bring-back list got a place twice%s: kept once (%d entries)",
            lostOne ? " or a third" : "", want.count);
    }
}

// ---- The game's leave, bounded and exact ------------------------------------------------------------------------

// The game's leave (exe+0x400990) flags the first friend-table cell holding the member's object, which is not always
// the member itself.
friend_leave::LeaveTarget LeaveTargetOf(Addr member) {
    const Addr cell0 = CompanionActor(0);
    const Addr cell1 = CompanionActor(1);
    return friend_leave::TargetOfLeave(cell0, cell1, cell0 != 0 ? ObjectIdOf(cell0) : 0, cell1 != 0 ? ObjectIdOf(cell1) : 0,
                                        member);
}

// Hands the game's leave an empty rebuild list, so its unbounded append can only write dword 0 (never the count slot, never
// the globals behind it); the caller puts the real list back with RepairRebuildList.
void EmptyListForGameCall() {
    *reinterpret_cast<std::int32_t*>(GameBase() + kRebuildCountRva) = 0;
}

// Runs the game's leave on exactly `member`. When an earlier cell holds the same object the game's lookup would flag that
// one and never `member`, so the two cells are swapped around the call (the game's own code does the flagging and the
// fade). False if the call faults.
bool LeaveExact(Addr member, float fade, bool* swapped) {
    Addr* table = reinterpret_cast<Addr*>(GameBase() + kFriend1Actor);
    const Addr cell0 = table[0];
    const Addr cell1 = table[1];
    const bool swap = LeaveTargetOf(member) == friend_leave::LeaveTarget::GameFlagsAnother;
    if (swapped) *swapped = swap;
    // Every game leave appends to the rebuild list with no bound: empty it for this call too (the caller repairs it).
    EmptyListForGameCall();
    bool ok = true;
    __try {
        if (swap) {
            table[0] = cell1;
            table[1] = cell0;
        }
        g_origLeaveOne(member, fade);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    if (swap) {
        table[0] = cell0;
        table[1] = cell1;
    }
    return ok;
}

void DescribeCell(int index, char* out, std::size_t cap);

void NoteExactLeave(Addr member, const char* who) {
    ++g_exactLeaves;
    static std::uint32_t logs = 0;
    if (friend_table::ShouldLogBudget(logs++, 20, 50)) {
        char a[120], b[120];
        DescribeCell(0, a, sizeof(a));
        DescribeCell(1, b, sizeof(b));
        LogLine("companion sync: LEAVE GUARD (%s): object %u stands in two friend-table cells, the game's leave would flag "
            "the other one: flagged exactly %s exe+0x%llX by swapping the cells around the call; %s; %s (time %u)",
            who, ObjectIdOf(member), ModelNameOf(member), static_cast<unsigned long long>(member - GameBase()), a, b,
            g_exactLeaves);
    }
}

// ---- Hooks ---------------------------------------------------------------------------------------------------

void __fastcall HookLeaveOne(Addr member, float fade) {
    const Dword caller = RvaOfAddress(_ReturnAddress());
    if (!g_selfCall && caller == kCallerDriveLeave) {
        const int place = CompanionPlaceOf(member);
        g_heldByUs |= PlaceBit(place);
        g_heldByUsCause = "our Drive Form";
        LogLine("companion sync: our Drive Form sends our %s (%s) away: the other game sends its own away too",
            ModelNameOf(member), PlaceLabel(place));
    }
    const RebuildList earlier = SnapshotList();
    int leaving = GamePlaceOf(member);
    EmptyListForGameCall();
    g_origLeaveOne(member, fade);
    // With two cells holding the member's object the game flagged the other one, so flag this very member too.
    if (friend_leave::NeedsExactLeave(LeaveTargetOf(member) != friend_leave::LeaveTarget::NotInTable, StaysInParty(member))) {
        bool swapped = false;
        if (LeaveExact(member, fade, &swapped) && swapped) {
            NoteExactLeave(member, "the game's own leave");
        } else if (!swapped) {
            static std::uint32_t plainRepeats = 0;
            if (friend_table::ShouldLogBudget(plainRepeats++, 10, 100))
                LogLine("companion sync: LEAVE GUARD: %s still stayed after the game's own leave: plain second leave (no cell swap; time %u)",
                    ModelNameOf(member), plainRepeats);
        }
    }
    RepairRebuildList(earlier, &leaving, 1);
}

// What each friend cell's actor went through, for the FRIEND STUCK probe: last KO, last revive, and its fields at the
// moment the game's both-leave (exe+0x400A30) is called. A revive is the heal at exe+0x3C0C90.
struct CellHistory {
    Addr actor = 0;
    int lastHp = -1;
    std::uint64_t zeroAtMs = 0, reviveAtMs = 0, seenAtMs = 0;
    unsigned zeroCount = 0, reviveCount = 0;
    bool snap = false;
    std::uint64_t snapAtMs = 0;
    Dword snap9B8 = 0, snap120 = 0, snap6C8 = 0;
    Byte snap64C = 0;
    int snapHp = -1;
};
CellHistory g_cellHist[2];
unsigned g_hpReadFaults = 0;  // HP reads that faulted (counted; the probe line prints them)

int ReadActorHp(Addr actor, int* hpCap) {
    *hpCap = -1;
    const Addr block = StatBlockOf(actor);
    if (block == 0) return -1;
    __try {
        *hpCap = Peek<std::int32_t>(block + kStatHpCap);
        return Peek<std::int32_t>(block + kStatHpNow);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ++g_hpReadFaults;
        return -2;
    }
}

void UpdateCellHistory(int i, Addr actor, std::uint64_t now) {
    CellHistory& h = g_cellHist[i];
    if (actor != h.actor) h = CellHistory{};  // another actor in the cell: a fresh history
    h.actor = actor;
    if (actor == 0) return;
    int cap = 0;
    const int hp = ReadActorHp(actor, &cap);
    if (hp < 0) return;
    if (hp == 0 && h.lastHp != 0) {
        ++h.zeroCount;
        h.zeroAtMs = now;
    }
    if (hp > 0 && h.lastHp == 0) {
        ++h.reviveCount;
        h.reviveAtMs = now;
    }
    h.lastHp = hp;
    h.seenAtMs = now;
}

void NoteLeaveSnapshot() {
    const std::uint64_t now = GetTickCount64();
    for (int i = 0; i < 2; ++i) {
        const Addr actor = CompanionActor(i);
        if (actor == 0) continue;
        UpdateCellHistory(i, actor, now);
        CellHistory& h = g_cellHist[i];
        int cap = 0;
        h.snapHp = ReadActorHp(actor, &cap);
        __try {
            h.snap9B8 = Peek<Dword>(actor + kActorStateFlags);
            h.snap120 = Peek<Dword>(actor + 0x120);
            h.snap6C8 = Peek<Dword>(actor + kActorReviveFlags);
            h.snap64C = Peek<Byte>(actor + 0x64C);
            h.snap = true;
            h.snapAtMs = now;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ++g_hpReadFaults;
            h.snap = false;
        }
    }
}

void __fastcall OnBothCompanionsLeave(float fade) {
    const Dword caller = RvaOfAddress(_ReturnAddress());
    const bool ourSummon = !g_selfCall && caller == kCallerSummonLeave;
    Dword sent = 0;
    if (ourSummon) {
        for (int i = 0; i < 2; ++i) {
            const Addr actor = CompanionActor(i);
            if (StaysInParty(actor)) sent |= PlaceBit(CompanionPlaceOf(actor));
        }
    }
    NoteLeaveSnapshot();  // the cells as they were when the game was asked to send both friends away
    const RebuildList earlier = SnapshotList();
    int leaving[2] = {-1, -1};
    for (int i = 0; i < 2; ++i) {
        const Addr actor = CompanionActor(i);
        if (actor == 0) continue;
        if (InActorList(actor)) leaving[i] = GamePlaceOf(actor);
    }
    EmptyListForGameCall();
    g_origLeaveBoth(fade);
    // A cell that still stays after the both-leave was never flagged (two cells, one object): flag it.
    for (int i = 0; i < 2; ++i) {
        const Addr actor = CompanionActor(i);
        if (actor == 0 || !StaysInParty(actor)) continue;
        bool swapped = false;
        if (LeaveExact(actor, fade, &swapped) && swapped) NoteExactLeave(actor, "the game's summon leave");
    }
    RepairRebuildList(earlier, leaving, 2);
    if (ourSummon) {
        // A companion another player's form sent away is only in the rebuild list, so this leave found nobody. Our
        // summon must hold its place too, or that player's Revert rebuilds it mid-summon (crash exe+0x1B424F).
        const RebuildList now = SnapshotList();
        const Dword held = SummonHeldPlaces(sent, now.entry, now.count);
        g_heldByUs |= held;
        g_heldByUsCause = "our summon";
        LogLine("companion sync: our summon sends our party away (places 0x%X): the other game sends its own away too%s",
            g_heldByUs, held != sent ? " (some were away already: they wait for our summon's end too)" : "");
    }
}

// Explains why places in `kept` stay away (called only for logging).
void LogKeptPlaces(const Dword* kept, int count) {
    for (int i = 0; i < count; ++i) {
        const int place = static_cast<int>(kept[i]);
        const Dword bit = PlaceBit(place);
        const char* why;
        if ((RemotePlaces() & bit) != 0) {
            why = "the other player's form or summon holds it";
        } else if ((g_heldByUs & bit) != 0) {
            why = "our own form or summon holds it";
        } else {
            why = "the other player's Limit holds it";
        }
        LogLine("companion sync: the bring-back keeps %s away: %s", PlaceLabel(place), why);
    }
}

// One friend-table cell as text for the log.
void DescribeCell(int index, char* out, std::size_t cap) {
    const Addr actor = CompanionActor(index);
    if (actor == 0) {
        std::snprintf(out, cap, "cell %d: empty", index);
        return;
    }
    Dword object = 0;
    std::int32_t cellIndex = -1;
    Dword formation = 0;
    Dword flags = 0;
    bool ok = true;
    __try {
        object = ObjectIdOf(actor);
        cellIndex = Peek<std::int32_t>(actor + kActorFriendIndex);
        formation = Peek<Dword>(actor + kActorFormationIndex);
        flags = Peek<Dword>(actor + kActorStateFlags);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    if (!ok) {
        std::snprintf(out, cap, "cell %d: exe+0x%llX (unreadable)", index, static_cast<unsigned long long>(actor - GameBase()));
        return;
    }
    std::snprintf(out, cap, "cell %d: exe+0x%llX object %u %s idx %d formation %#x%s", index,
        static_cast<unsigned long long>(actor - GameBase()), object, ModelNameOf(actor), cellIndex, formation,
        (flags & friend_table::kLeavingFlag) != 0 ? " LEAVING" : "");
}

// Logs both cells around a bring-back.
void LogFriendCells(const char* when, Dword caller, int listed) {
    // Separate budgets for "before" and "after" so one cannot starve the other: the first 200 of each, then one in 20.
    static int logged[2] = {};
    int& count = logged[when[0] == 'a' ? 1 : 0];
    if (count >= 200 && (count - 200) % 20 != 0) {
        ++count;
        return;
    }
    ++count;
    char a[120], b[120];
    DescribeCell(0, a, sizeof(a));
    DescribeCell(1, b, sizeof(b));
    LogLine("companion sync: friend table %s the bring-back (caller exe+0x%X%s, %d listed): %s; %s", when, caller,
        g_selfCall ? ", ours" : "", listed, a, b);
}

__declspec(noinline) void __fastcall OnBringBackCompanion() {
    const Dword caller = RvaOfAddress(_ReturnAddress());
    const bool driveEnd = caller == kCallerDriveEndFirst || caller == kCallerDriveEndSecond;
    const bool ownEnd = !g_selfCall && (driveEnd || g_inSummonEnd);

    int listed = Peek<std::int32_t>(GameBase() + kRebuildCountRva);
    if (listed < 0 || listed > kRebuildCap) {
        // The list was walked past its end. The game would build one actor per junk entry, so put the two real slots back.
        const RebuildList fixed = SnapshotList();  // logs the clamp
        StoreList(fixed.entry, fixed.count);
        listed = fixed.count;
    }

    // Split the list: places someone still holds stay out, the others are rebuilt now.
    Dword stay[kRebuildCap] = {};
    Dword rebuild[kRebuildCap] = {};
    int stayCount = 0;
    int rebuildCount = 0;
    for (int i = 0; i < listed; ++i) {
        const Dword place = Peek<Dword>(GameBase() + kRebuildListRva + 4 * static_cast<Addr>(i));
        const bool keep = PlaceStillNeeded(static_cast<int>(place), ownEnd);
        if (keep && (RemotePlaces() & PlaceBit(static_cast<int>(place))) == 0 &&
            LimitSharePeerHolds(ObjectIdOfPlace(static_cast<int>(place))))
            LimitShareBringBackHeld();  // the Limit's end brings it back (limit_sync RecallAllies)
        Dword* target = keep ? &stay[stayCount++] : &rebuild[rebuildCount++];
        *target = place;
    }

    if (ownEnd) {
        LogLine("companion sync: %s ended: places 0x%X come back%s", g_heldByUsCause, g_heldByUs,
            stayCount > 0 ? ", except those the other player still holds" : "");
        g_heldByUs = 0;
    }

    if (stayCount > 0) {
        if (g_keptLogs++ < 20) LogKeptPlaces(stay, stayCount);
        StoreList(rebuild, rebuildCount);
    }
    LogFriendCells("before", caller, rebuildCount);
    g_origBringBack();
    LogFriendCells("after", caller, rebuildCount);
    StoreList(stay, stayCount);
}

// The game's dismissal (exe+0x3DE010) can misfire while the summon's start task has built no actor yet; only the
// tick's call is skipped (summon_end_rules.hpp). The caller is told by the return address.
const char* DismissCallerName(summon_end::DismissCaller c) {
    switch (c) {
        case summon_end::DismissCaller::Tick: return "the game's tick";
        case summon_end::DismissCaller::Death: return "a death path";
        case summon_end::DismissCaller::Command: return "command 0x13C";
        case summon_end::DismissCaller::Wrapper: return "the 405AE0 wrapper";
        case summon_end::DismissCaller::PeterPan: return "the Peter Pan rescue";
        case summon_end::DismissCaller::Ours: return "our own call";
        default: return "an unknown caller";
    }
}

bool InsideOurModule(void* address) {
    const Addr a = reinterpret_cast<Addr>(address);
    return g_ourModuleLo != 0 && a >= g_ourModuleLo && a < g_ourModuleHi;
}

__declspec(noinline) void __fastcall OnSummonDismiss() {
    void* const returnAddress = _ReturnAddress();
    const Dword caller = RvaOfAddress(returnAddress);
    const summon_end::DismissCaller kind = summon_end::ClassifyCaller(caller, InsideOurModule(returnAddress), g_endSitesVerified);
    const Dword state = Peek<Dword>(GameBase() + kSummonState);
    const bool taskAlive = Peek<Addr>(GameBase() + 0x2A24EF8) != 0;
    const bool slot0Built = Peek<Addr>(GameBase() + 0x2A24EE8) != 0;
    const summon_end::DismissDecision d = summon_end::DecideDismiss(state, taskAlive, slot0Built, kind);
    // Not called: the game's tick asks again by itself, and after the build its gauge timer is above 0.
    const bool skip = d == summon_end::DismissDecision::Skip && kind == summon_end::DismissCaller::Tick;
    if (skip) ++g_skipped;
    if (d != summon_end::DismissDecision::Pass && g_skipLoggedGen != g_summonGen + 1 && g_endLogs++ < 40) {
        g_skipLoggedGen = g_summonGen + 1;  // once per summon episode (the tick asks every frame)
        LogLine("summon end race: a dismissal from %s (exe+0x%X; state %u, start task %s, actor %s): %s (skipped so far: %u"
            ")", DismissCallerName(kind), caller, state, taskAlive ? "alive" : "gone", slot0Built ? "built" : "none",
            skip ? "SKIPPED (the tick's gauge timer is still 0; it asks again)" : "goes through", g_skipped);
    }
    if (!skip) g_origSummonDismiss();
}

// Every frame: count summon episodes.
void SummonEndRaceFrame() {
    const Dword state = Peek<Dword>(GameBase() + kSummonState);
    if ((state == 1 || state == 2) && (g_summonGenState == 0 || g_summonGenState == 3)) ++g_summonGen;
    g_summonGenState = state;
}

void __fastcall OnSummonFinished(Addr task) {
    g_inSummonEnd = true;
    g_origSummonEnd(task);
    g_inSummonEnd = false;
}

void __fastcall HookCompanionThink(Addr self) {
    const bool frozen = g_statusEnabled && HostWorldSkipAi(self);
    if (!frozen) {
        g_origThink(self);
    } else {
        ++g_thinksSkipped;
    }
}

// ---- Sending our own state -----------------------------------------------------------------------------------

void SendPlaces() {
    PlacesPacket pkt;
    std::memset(&pkt, 0, sizeof(pkt));
    pkt.tag = kPlacesTag;
    pkt.ver = kWireVersion;
    pkt.buildId = NetLinkBuild();
    pkt.counter = ++g_placesCounter;
    pkt.room = CurrentRoom();
    const bool pretending = g_frameNo < g_benchHoldUntil || (g_frameNo >= g_benchFlickerAt && g_frameNo < g_benchFlickerUntil);
    const Dword mask = g_heldByUs | (pretending ? PlaceBit(2) : 0u);
    pkt.placeMask = static_cast<Byte>(mask);
    pkt.formFlag = pretending ? static_cast<Byte>(1) : Peek<Byte>(GameBase() + kForm);
    pkt.summonFlag = (Peek<Dword>(GameBase() + kSummonState) == 2) ? 1 : 0;
    NetLinkSendRaw(&pkt, static_cast<int>(sizeof(pkt)));
}

// Copies one companion's numbers into rec. False if reading memory faults.
bool CaptureRecord(Addr actor, Addr block, CompanionRecord& rec) {
    __try {
        rec.objectId = ObjectIdOf(actor);
        rec.hp = *reinterpret_cast<const std::int32_t*>(block + kStatHpNow);
        rec.hpCap = *reinterpret_cast<const std::int32_t*>(block + kStatHpCap);
        rec.mp = *reinterpret_cast<const std::int32_t*>(block + kStatMpNow);
        rec.mpCap = *reinterpret_cast<const std::int32_t*>(block + kStatMpCap);
        rec.mpRefill = *reinterpret_cast<const float*>(block + kStatMpRefill);
        rec.knockedOut = IsKnockedOut(actor) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// Fills the record list of a status packet; koMask gets one bit per companion slot that is KO'd.
bool CaptureCompanions(StatusPacket& pkt, Dword& koMask) {
    for (int slot = 0; slot < 2; ++slot) {
        const Addr actor = CompanionActor(slot);
        const Addr block = StatBlockOf(actor);
        if (block == 0) continue;
        CompanionRecord rec;
        std::memset(&rec, 0, sizeof(rec));
        if (!CaptureRecord(actor, block, rec)) return false;
        pkt.rec[pkt.count++] = rec;
        if (rec.knockedOut != 0) koMask |= 1u << slot;
    }
    return true;
}

// Host only: sends our companions' numbers every sixth frame, and immediately when a KO appears or ends.
void SendCompanionStatus() {
    StatusPacket pkt;
    std::memset(&pkt, 0, sizeof(pkt));
    pkt.tag = kStatusTag;
    pkt.ver = kWireVersion;
    pkt.buildId = NetLinkBuild();
    pkt.room = CurrentRoom();
    pkt.kind = kKindStatus;
    Dword koMask = 0;
    if (!CaptureCompanions(pkt, koMask)) return;
    const bool koChanged = koMask != g_koMaskSent;
    if (g_frameNo % kFramesPerSend != 0 && !koChanged) return;
    if (koChanged) {
        LogLine("companion sync: our companions' KO now 0x%X (bit per party slot): sent to the friend at once", koMask);
    }
    g_koMaskSent = koMask;
    pkt.counter = ++g_statusCounter;
    NetLinkSendRaw(&pkt, static_cast<int>(sizeof(pkt)));
}

// ---- Friend side: mirroring the host's companions ------------------------------------------------------------

void MirrorOneCompanion(Addr actor, const CompanionRecord& rec) {
    const Addr block = StatBlockOf(actor);
    if (block == 0) return;
    const char* model = ModelNameOf(actor);
    const bool koNow = IsKnockedOut(actor);

    if (rec.knockedOut != 0 && !koNow) {
        // The host's companion went down: knock our copy out by dealing its remaining HP (at least 1).
        const int hpBefore = Peek<std::int32_t>(block + kStatHpNow);
        const int damage = hpBefore > 0 ? hpBefore : 1;
        const int hpAfter = ProxyApplyHp(actor, -damage, 0);
        ++g_koCopies;
        LogLine("companion sync: the host's %s is KO'd: ours too (HP %d -> %d, KO %s)", model, hpBefore, hpAfter,
            IsKnockedOut(actor) ? "yes" : "NO (the game didn't take it)");
    } else if (rec.knockedOut == 0 && koNow && rec.hp > 0) {
        // The host's companion got up: raise our copy, through a heal where the game allows it.
        if ((Peek<Dword>(actor + kActorReviveFlags) & kReviveViaHeal) != 0) ProxyApplyHp(actor, rec.hp, 0);
        const bool stillDown = IsKnockedOut(actor);
        if (stillDown) reinterpret_cast<ReviveCallFn>(GameBase() + kFnRevive)(actor, rec.hp);
        *reinterpret_cast<std::int32_t*>(block + kStatHpNow) = rec.hp;
        ++g_reviveCopies;
        LogLine("companion sync: the host's %s got up: ours too, HP %d (%s)%s", model, static_cast<int>(rec.hp),
            stillDown ? "the game's revive call" : "an HP gain, the game's way",
            IsKnockedOut(actor) ? ", STILL KO'd" : "");
    }

    const bool mpDiffers = Peek<std::int32_t>(block + kStatMpNow) != rec.mp ||
                           Peek<std::int32_t>(block + kStatMpCap) != rec.mpCap ||
                           Peek<float>(block + kStatMpRefill) != rec.mpRefill;
    if (mpDiffers) {
        *reinterpret_cast<std::int32_t*>(block + kStatMpNow) = rec.mp;
        *reinterpret_cast<std::int32_t*>(block + kStatMpCap) = rec.mpCap;
        *reinterpret_cast<float*>(block + kStatMpRefill) = rec.mpRefill;
        ++g_mpCopies;
    }
}

// As the brain does it, but tied to the lying motion the host sends instead of the brain's own conditions.
void ShowStars(Addr actor) {
    using CreateFn = Addr(__fastcall*)(Addr, int, int, int, int, Addr);
    using ShapeFn = Addr(__fastcall*)(Addr, int, int);
    using ShapeOfFn = void(__fastcall*)(void*, Addr, Addr);
    using PlaceFn = float*(__fastcall*)(Addr);
    using FadeFn = void(__fastcall*)(Addr);
    const Addr base = GameBase();
    Addr& stars = *reinterpret_cast<Addr*>(actor + kActorStars);
    if (stars && !FormLookEffectInstanceLive(stars, base + kCommonEffects)) stars = 0;
    if (!IsKnockedOut(actor) || Peek<int>(actor + kActorMotionId) != kLyingMotion) {
        if (stars) reinterpret_cast<FadeFn>(base + kFnFadeEffect)(stars);
        stars = 0;
        return;
    }
    if (!stars && Peek<Addr>(base + kCommonEffects)) {
        stars = reinterpret_cast<CreateFn>(base + kFnCreateEffect)(base + kCommonEffects, kStarsEffect, 1, 1, 0, 0);
        LogLine("companion sync: stars over the knocked-out %s", ModelNameOf(actor));
    }
    const Addr head = stars ? reinterpret_cast<ShapeFn>(base + kFnShape)(actor, kHeadShape, -1) : 0;
    if (!head) return;
    alignas(16) Byte shape[0x40] = {};
    reinterpret_cast<ShapeOfFn>(base + kFnShapeOf)(shape, actor, head);
    std::memcpy(reinterpret_cast<PlaceFn>(base + kFnEffectPlace)(stars), shape + 0x18, 4 * sizeof(float));
}

bool MirrorOneCompanionSafe(Addr actor, const CompanionRecord& rec) {
    bool ok = true;
    __try {
        MirrorOneCompanion(actor, rec);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    return ok;
}

void MirrorHostCompanions() {
    // Not behind our menu (WorldBehindMenu): a KO or a get-up there is the game's death or revive behind a still
    // world. The host's status comes every frame, so ours catches up when the menu closes.
    if (WorldBehindMenu()) return;
    if (NetLinkNowMs() - g_hostStatusMs > kStaleAfterMs) return;
    if (g_hostStatus.room != CurrentRoom()) return;
    const int total = (g_hostStatus.count > 2) ? 2 : g_hostStatus.count;
    for (int i = 0; i < total; ++i) {
        const CompanionRecord rec = g_hostStatus.rec[i];
        const Addr actor = HostWorldMirroredCompanion(rec.objectId);
        if (actor == 0) continue;
        if (MirrorOneCompanionSafe(actor, rec)) continue;
        static int failures = 0;
        if (failures++ < 10) LogLine("companion sync: applying the host's status to our companion failed (exception)");
    }
}

// ---- Host side: heals that friends gave to their copies -------------------------------------------------------

// The game's apply-stat on a companion; -1 when it faults (a stale actor, a stat it has no slot for).
int ApplyGainGuarded(Addr actor, const GainPacket& gain) {
    __try {
        return ProxyApplyStat(actor, gain.amount, gain.stat, gain.reaction);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

void ApplyFriendGain(const GainPacket& gain) {
    for (int slot = 0; slot < 2; ++slot) {
        const Addr actor = CompanionActor(slot);
        if (StatBlockOf(actor) == 0) continue;
        if (ObjectIdOf(actor) != gain.objectId) continue;
        const bool wasKo = IsKnockedOut(actor);
        const int result = ApplyGainGuarded(actor, gain);
        ++g_gainsReceived;
        const char* note = "";
        if (wasKo) note = IsKnockedOut(actor) ? " (KO'd: it stays down)" : " (it gets up)";
        LogLine("companion sync: the friend's %s +%d on our %s -> %d%s", gain.stat == kGainStatHp ? "HP" : "MP",
            static_cast<int>(gain.amount), ModelNameOf(actor), result, note);
        return;
    }
    LogLine("companion sync: the friend's gain (+%d, stat %d) for a companion we don't have (object 0x%X): dropped",
        static_cast<int>(gain.amount), static_cast<int>(gain.stat), static_cast<unsigned>(gain.objectId));
}

// ---- Acting on other players' places -------------------------------------------------------------------------

// Calls the game's leave on one of our members, marking the call as ours. False if it faults.
bool LeaveByOurselves(Addr member) {
    bool ok = true;
    g_selfCall = true;
    // The list is emptied for the call and repaired after it, since this call never reaches HookLeaveOne. LeaveExact
    // flags the right actor even when two cells hold the same object.
    const RebuildList earlier = SnapshotList();
    const int leaving = GamePlaceOf(member);
    bool swapped = false;
    EmptyListForGameCall();
    __try {
        ok = LeaveExact(member, Peek<float>(GameBase() + kFadeSecondsRva), &swapped);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    if (swapped) NoteExactLeave(member, "our send-away");
    RepairRebuildList(earlier, &leaving, 1);
    g_selfCall = false;
    return ok;
}

// Sends our members away from the places in `mask`. firstTime: these places just became held.
void SendMembersAway(Dword mask, bool firstTime) {
    if (ProxyOurLimitRunning()) {
        if (firstTime) {
            LogLine("companion sync: the other player's form or summon started while our Limit runs: our partner stays");
        }
        return;
    }
    for (int slot = 0; slot < 2; ++slot) {
        const Addr actor = CompanionActor(slot);
        const bool stays = StaysInParty(actor);
        if (!stays) {
            g_sentActor[slot] = 0;  // it left (or is gone): the record is only for an actor that stays after our call
            continue;
        }
        const int place = CompanionPlaceOf(actor);
        const bool placeHeld = (mask & PlaceBit(place)) != 0;
        // One call per actor and hold: a leave that flags another cell would otherwise repeat every frame and walk the list.
        const friend_leave::SendAwayAction action =
            friend_leave::DecideSendAway(true, placeHeld, LeaveTargetOf(actor), g_sentActor[slot] == actor);
        if (action == friend_leave::SendAwayAction::Skip) continue;
        const char* model = ModelNameOf(actor);
        if (action == friend_leave::SendAwayAction::AlreadySent) {
            ++g_loopStops;
            static std::uint32_t stopLogs = 0;
            if (friend_table::ShouldLogBudget(stopLogs++, 10, 100))
                LogLine("companion sync: LOOP GUARD: our %s (%s, cell %d, exe+0x%llX) still stays after we sent it away once "
                    "in this hold (flags 0x%X): NOT calling the leave again (it walked the game's rebuild list; "
                    "time %u)", model, PlaceLabel(place), slot, static_cast<unsigned long long>(actor - GameBase()),
                    Peek<Dword>(actor + kActorStateFlags), g_loopStops);
            continue;
        }
        if (!LeaveByOurselves(actor)) {
            LogLine("companion sync: sending our %s away failed (exception)", model);
            continue;
        }
        g_sentActor[slot] = actor;
        g_sentAway |= PlaceBit(place);
        LogLine("companion sync: our %s (%s) leaves: the other player's %s holds it%s", model, PlaceLabel(place),
            g_remoteCause, firstTime ? "" : " (it came back meanwhile)");
    }
}

// Runs the hooked bring-back routine as our own call. False if it faults.
bool BringBackByOurselves() {
    bool ok = true;
    g_selfCall = true;
    __try {
        OnBringBackCompanion();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    g_selfCall = false;
    return ok;
}

// Our own summon or Drive Form owns the party: its end brings the members back, and a member rebuilt in the middle of
// it is never set up (crash exe+0x1B424F).
bool OwnFlowHoldsParty() {
    return OwnFlowHolds(Peek<Dword>(GameBase() + kSummonState), Peek<Byte>(GameBase() + kForm));
}

void ReturnMembers(Dword released) {
    const RebuildList waiting = SnapshotList();
    const Dword back = PlacesToBringBack(released, g_heldByUs, Peek<Dword>(GameBase() + kSummonState),
        Peek<Byte>(GameBase() + kForm), waiting.entry, waiting.count);
    const Dword ours = released & g_heldByUs & ListedPlaceBits(waiting.entry, waiting.count);
    g_sentAway &= ~released;
    if (ours != 0) {
        static int logged = 0;
        if (logged++ < 10)
            LogLine("companion sync: the other player's %s let places 0x%X go: they stay away, %s holds them (its end "
                "brings them back)", g_remoteCause, ours, g_heldByUsCause);
    }
    if (back == 0) return;
    if (!BringBackByOurselves()) {
        LogLine("companion sync: bringing our members back failed (exception)");
        return;
    }
    LogLine("companion sync: the other player's %s let places 0x%X go: ours brought back (the game's own call)",
        g_remoteCause, back);
}

// True if the place's member stands in a friend-table cell and is not leaving (a leaving one counts as gone).
bool PlaceHasMember(int place) {
    const Dword object = ObjectIdOfPlace(place);
    if (object == 0) return false;  // an empty row matches nothing (an unreadable actor reads as id 0)
    for (int cell = 0; cell < friend_table::kCells; ++cell) {
        const Addr actor = CompanionActor(cell);
        if (actor != 0 && StaysInParty(actor) && ObjectIdOf(actor) == object) return true;
    }
    return false;
}

// Builds refused places again once a cell is free and nothing holds them. The game's bring-back callers leave the list
// empty afterwards, so a refused place would otherwise be lost.
void RetryRefusedPlaces() {
    if (g_pendingPlaces == 0) return;
    // Our own Mickey rescue (the stand-in) and the other player's Mickey hold the party like a summon does.
    if (OwnFlowHoldsParty() || LimitShareAnyLimit() || RescueTheirsOut() || RescueOwnRunning()) return;
    // No room load, menu or cutscene (GameCalm): a member built then is never set up, and the build reads the player's
    // position.
    const bool ready = GameCalm(nullptr);
    for (int place = 1; place <= friend_table::kPlaces; ++place) {
        const Dword bit = friend_table::PendingBit(place);
        if ((g_pendingPlaces & bit) == 0) continue;
        const Qword waited = g_frameNo - g_pendingSince[place];
        if (friend_table::PastFastBound(waited, kPendingGiveUp) && !g_pendingLoud[place]) {
            g_pendingLoud[place] = true;
            LogLine("companion sync: MEMBER STILL MISSING: %s has waited %llu frames for a friend-table cell; tried "
                "every %llu frames while it stays pending (the guest: once)", PlaceLabel(place),
                static_cast<unsigned long long>(waited), static_cast<unsigned long long>(kRetrySlow));
        }
        // Not ready (room load, menu, cutscene): nothing is dropped and no interval is burnt.
        if (!ready) continue;
        if (g_frameNo - g_pendingLastTry[place] < friend_table::RetryInterval(waited, kPendingGiveUp, kRetryEvery, kRetrySlow))
            continue;
        g_pendingLastTry[place] = g_frameNo;
        if (ObjectIdOfPlace(place) == 0) {
            g_pendingPlaces &= ~bit;
            LogLine("companion sync: %s has no party member any more: no retry", PlaceLabel(place));
            continue;
        }
        if (PlaceHasMember(place)) {
            g_pendingPlaces &= ~bit;
            LogLine("companion sync: %s was built meanwhile: no retry", PlaceLabel(place));
            continue;
        }
        const bool held = PlaceStillNeeded(place, false) || (g_releaseWait & PlaceBit(place)) != 0;
        const int free = friend_table::FreeCells(CompanionActor(0), CompanionActor(1));
        if (!friend_table::RetryNow(true, free, held, ready)) continue;
        // Only this place goes into the game's list for the call; the others waiting there are put back after it.
        const RebuildList before = SnapshotList();
        const Dword one[1] = {static_cast<Dword>(place)};
        StoreList(one, 1);
        g_pendingPlaces &= ~bit;
        g_inRetry = true;
        g_retryPlace = place;
        if (place == 3) ++g_guestTries;
        const bool ok = BringBackByOurselves();
        g_inRetry = false;
        g_retryPlace = 0;
        RebuildList others = {};
        for (int i = 0; i < before.count; ++i)
            if (before.entry[i] != static_cast<Dword>(place)) others.entry[others.count++] = before.entry[i];
        StoreList(others.entry, others.count);
        static std::uint32_t retriedLogs = 0;
        if (friend_table::ShouldLogBudget(retriedLogs++, 20, 20))
            LogLine("companion sync: %s retried now a friend-table cell is free%s (retry %u)", PlaceLabel(place),
                ok ? "" : ": the call failed (exception)", retriedLogs);
        // The call came back without a member (an exception, or the game skipped the build): the place stays pending.
        // A refusal inside the call already marked the place again (and gave the attempt back, see AllyPlaceBuildRefused).
        const bool refusedAgain = (g_pendingPlaces & bit) != 0;
        if (!refusedAgain && (!ok || !PlaceHasMember(place))) {
            if (friend_table::RetryAllowed(place, g_guestTries)) {
                g_pendingPlaces |= bit;
            } else if (!g_guestGaveUpLogged) {
                g_guestGaveUpLogged = true;
                LogLine("companion sync: guest place: retried once, not again");
            }
        }
    }
}

// ---- Per frame -----------------------------------------------------------------------------------------------

void OnRoomChange(Word room) {
    if (room == g_lastRoom) return;
    if (g_pendingPlaces != 0) {
        LogLine("companion sync: room changed: places 0x%X that waited for a friend-table cell forgotten",
            g_pendingPlaces);
        g_pendingPlaces = 0;
        std::memset(g_pendingLoud, 0, sizeof(g_pendingLoud));
    }
    g_guestTries = 0;
    g_guestGaveUpLogged = false;
    if (g_sentAway != 0 || g_remoteWas != 0) {
        LogLine("companion sync: room changed: places we sent away forgotten (0x%X)", g_sentAway);
    }
    g_lastRoom = room;
    g_sentAway = 0;
    g_sentActor[0] = g_sentActor[1] = 0;
    g_remoteWas = 0;
    g_releaseWait = 0;
    g_settling = 0;
}

// Watches the rebuild list every frame. A count outside 0..2 is put back at once. Once a second it checks two live
// globals the walk overwrites (exe+0x2AEA388, exe+0x2AEA8A0), and every two seconds it logs two cells holding one
// object (what lets the walk start).
void WatchRebuildList() {
    const int count = Peek<std::int32_t>(GameBase() + kRebuildCountRva);
    if (count < 0 || count > kRebuildCap) {
        const RebuildList fixed = SnapshotList();  // counts + logs
        StoreList(fixed.entry, fixed.count);
    }
    if (g_frameNo % 60 != 0) return;
    static const Addr kJunkRva[2] = {0x2AEA388, 0x2AEA8A0};
    for (int i = 0; i < 2; ++i) {
        if (g_junkSeen[i]) continue;
        if (friend_leave::IsWalkJunk(Peek<Qword>(GameBase() + kJunkRva[i]))) {
            g_junkSeen[i] = true;
            LogLine("companion sync: JUNK: exe+0x%llX reads %#llx (the send-away walk's value; rebuild count now %d, clamps %u, "
                "exact leaves %u, loop stops %u)", static_cast<unsigned long long>(kJunkRva[i]),
                static_cast<unsigned long long>(Peek<Qword>(GameBase() + kJunkRva[i])), count, g_listClamps, g_exactLeaves,
                g_loopStops);
        }
    }
    if (g_frameNo % 120 != 0) return;
    const Addr cell0 = CompanionActor(0);
    const Addr cell1 = CompanionActor(1);
    if (cell0 == 0 || cell1 == 0 || ObjectIdOf(cell0) != ObjectIdOf(cell1)) return;
    static std::uint32_t dupLogs = 0;
    if (!friend_table::ShouldLogBudget(dupLogs++, 40, 30)) return;
    char text[2][200];
    for (int i = 0; i < 2; ++i) {
        const Addr actor = i == 0 ? cell0 : cell1;
        Dword flags = 0, fade0 = 0, fade1 = 0;
        __try {
            flags = Peek<Dword>(actor + kActorStateFlags);
            fade0 = Peek<Dword>(actor + 0xA08);
            fade1 = Peek<Dword>(actor + 0xA0C);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            flags = 0xFFFFFFFF;
        }
        std::snprintf(text[i], sizeof(text[i]), "cell %d exe+0x%llX flags 0x%X fade words 0x%X 0x%X", i,
            static_cast<unsigned long long>(actor - GameBase()), flags, fade0, fade1);
    }
    LogLine("companion sync: DUPLICATE: object %u stands in both friend-table cells: %s; %s; rebuild count %d (why the "
        "old leaving actor stays is still unproven; this line shows its fade state over time)", ObjectIdOf(cell0), text[0],
        text[1], count);
}

// The friend cells as the last frame saw them, and the stuck-friend probe. A friend that stays LEAVING with its fade
// finished holds its cell, and the summon start task (exe+0x3DE610) waits for both cells to empty. Which gate of the
// update (exe+0x3BFD30) keeps the actor is unproven. Log only.
summon_start::CellView g_cellView[2] = {};
Addr g_cellTrackAddr[2] = {0, 0};
std::uint64_t g_cellTrackSince[2] = {0, 0};
std::uint64_t g_stallSince = 0, g_probeLastAt = 0;
unsigned g_probeReports = 0;

void ProbeCell(int i, Addr actor, char* out, std::size_t cap) {
    if (actor == 0) {
        std::snprintf(out, cap, "cell %d empty", i);
        return;
    }
    Dword flags = 0, fade0 = 0, fade1 = 0, f120 = 0, f6c8 = 0, aac = 0;
    Byte b64c = 0;
    int hp = -1, hpCap = -1;
    __try {
        flags = Peek<Dword>(actor + kActorStateFlags);
        fade0 = Peek<Dword>(actor + 0xA08);
        fade1 = Peek<Dword>(actor + 0xA0C);
        f120 = Peek<Dword>(actor + 0x120);
        b64c = Peek<Byte>(actor + 0x64C);
        f6c8 = Peek<Dword>(actor + 0x6C8);
        aac = Peek<Dword>(actor + 0xAAC);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        std::snprintf(out, cap, "cell %d exe+0x%llX unreadable", i, static_cast<unsigned long long>(actor - GameBase()));
        return;
    }
    hp = ReadActorHp(actor, &hpCap);  // -1 = no stat block, -2 = the read faulted (counted in g_hpReadFaults)
    const CellHistory& h = g_cellHist[i];
    const std::uint64_t now = GetTickCount64();
    char hist[200];
    if (h.actor == actor) {
        std::snprintf(hist, sizeof(hist), "history: KO x%u (last %lld ms ago), revived x%u (last %lld ms ago)",
            h.zeroCount, h.zeroCount ? static_cast<long long>(now - h.zeroAtMs) : -1LL, h.reviveCount,
            h.reviveCount ? static_cast<long long>(now - h.reviveAtMs) : -1LL);
    } else {
        std::snprintf(hist, sizeof(hist), "history: none");
    }
    char snap[160];
    if (h.actor == actor && h.snap)
        std::snprintf(snap, sizeof(snap), "at the both-leave %lld ms ago: hp %d +9B8 %#x +120 %#x +64C %#x +6C8 %#x",
            static_cast<long long>(now - h.snapAtMs), h.snapHp, h.snap9B8, h.snap120, static_cast<unsigned>(h.snap64C), h.snap6C8);
    else
        std::snprintf(snap, sizeof(snap), "at the both-leave: no snapshot");
    std::snprintf(out, cap, "cell %d exe+0x%llX object %u hp %d/%d +9B8 %#x fade %#x/%#x +120 %#x +64C %#x +6C8 %#x +AAC %#x; %s; %s",
        i, static_cast<unsigned long long>(actor - GameBase()), ObjectIdOf(actor), hp, hpCap, flags, fade0, fade1, f120,
        static_cast<unsigned>(b64c), f6c8, aac, hist, snap);
}

// When a friend cell stops holding an actor, that actor is being freed: remember its address so enemy scripts that
// still hold the handle are caught (world_census.cpp SwallowFreedActor). A live member that only changed cell is not.
// Fallback for the actor-free hook, which is not proven to fire for a faded-out friend.
void WatchFriendCellsForFreed() {
    static Addr prev[2] = {0, 0};
    for (int i = 0; i < 2; ++i) {
        Addr now = 0;
        __try {
            now = CompanionActor(i);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            now = prev[i];
        }
        if (prev[i] != 0 && now != prev[i]) ScriptCensusNoteFreedActor(prev[i], "friend cell cleared", true);
        prev[i] = now;
    }
}

// A leaving friend with a finished fade and +0x120 bit 28 has had the game's removal slot run already. Only the
// ready-to-free test (exe+0x3C28F0 -> 3DAC30, both child weapons) holds it. This logs the inputs of every clause
// (reads only).
void ProbeLimbo(int i, Addr actor, unsigned report, std::uint64_t leavingForMs) {
    if (actor == 0) return;
    friend_limbo::View v;
    Addr parent = 0;
    char records[200];
    if (!HostWorldReadFreeTest(actor, v, parent, records)) {
        ++g_hpReadFaults;
        LogLine("companion sync: FRIEND LIMBO (report %u): cell %d exe+0x%llX unreadable (a read of its free-test inputs faulted)",
            report, i, static_cast<unsigned long long>(actor - GameBase()));
        return;
    }
    if (!friend_limbo::Reportable(v, leavingForMs)) return;
    const int mask = friend_limbo::Clauses(v);
    char names[260] = {};
    int used = 0;
    for (int bit = 1; bit <= friend_limbo::kClauseScriptRoot; bit <<= 1)
        if ((mask & bit) != 0) used += std::snprintf(names + used, sizeof(names) - used, "%s%s", used ? "; " : "", friend_limbo::ClauseName(bit));
    if (!used) std::snprintf(names, sizeof(names), "%s", friend_limbo::ClauseName(0));
    char weapons[2][100];
    for (int k = 0; k < 2; ++k) {
        if (!v.weapon[k].present)
            std::snprintf(weapons[k], sizeof(weapons[k]), "none");
        else
            std::snprintf(weapons[k], sizeof(weapons[k]), "class %#x +120 %#x +9B8 %#x", v.weapon[k].classId, v.weapon[k].f120, v.weapon[k].f9b8);
    }
    std::uint32_t fxRefused = 0, fxEnded = 0, fxSlot = 0;
    ScriptCensusEffectKillsOf(actor, &fxRefused, &fxEnded, &fxSlot);
    LogLine("companion sync: FRIEND LIMBO effect kills of this actor: %u refused (newest refused slot exe+0x%X), %u let through on an "
        "effect the game had ended; records' effect addresses are the 'fx ...@' values below", fxRefused, fxSlot, fxEnded);
    LogLine("companion sync: FRIEND LIMBO (report %u, %llu ms): cell %d exe+0x%llX object %u: the game's removal slot already ran "
        "(+120 %#x has bit 28, +9B8 %#x, fade done), so only the ready-to-free test (exe+0x3C28F0) holds it; first false clause: %s; all: %s; "
        "script threads %d (+5B0 %s), effect records +80 %s +98 %s,%s voice slot id %#x, weapons [%s] [%s], parent %s (reads only"
        ")",
        report, static_cast<unsigned long long>(leavingForMs), i, static_cast<unsigned long long>(actor - GameBase()), ObjectIdOf(actor),
        v.f120, v.f9b8, friend_limbo::ClauseName(friend_limbo::FirstClause(mask)), names, v.scriptCount, v.scriptRoot ? "set" : "none",
        v.fxFirst ? "set" : "none", v.fxNewest ? "set" : "none", records, v.voiceId, weapons[0], weapons[1], parent ? "yes" : "none");
}

void WatchStuckFriend() {
    const std::uint64_t now = GetTickCount64();
    for (int i = 0; i < 2; ++i) {
        const Addr actor = CompanionActor(i);
        UpdateCellHistory(i, actor, now);
        Dword flags = 0, fade0 = 0xFFFFFFFF;
        std::uint32_t object = 0;
        if (actor != 0) {
            __try {
                flags = Peek<Dword>(actor + kActorStateFlags);
                fade0 = Peek<Dword>(actor + 0xA08);
                object = ObjectIdOf(actor);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                flags = 0;
                fade0 = 0xFFFFFFFF;
                ++g_hpReadFaults;  // counted, printed by the FRIEND STUCK line
            }
        }
        const bool finished = actor != 0 && (flags & summon_start::kLeavingFlag) != 0 && fade0 == 0;
        if (finished && g_cellTrackAddr[i] == actor && now - g_cellTrackSince[i] >= 250 && freed_actor::IsDying(Peek<Dword>(actor + 0x120)))
            if (const int ended = BodyFxFreeLeaving(actor))
                LogLine("companion sync: object %u has left and %d effect%s without particles still held it: ended", object, ended, ended == 1 ? "" : "s");
        if (!finished) {
            g_cellTrackAddr[i] = 0;
            g_cellTrackSince[i] = 0;
        } else if (g_cellTrackAddr[i] != actor) {
            g_cellTrackAddr[i] = actor;
            g_cellTrackSince[i] = now;
        }
        g_cellView[i] = summon_start::CellView{actor != 0, object, flags, fade0, g_cellTrackSince[i] ? now - g_cellTrackSince[i] : 0};
    }
    const Dword state = Peek<Dword>(GameBase() + kSummonState);
    const Addr slot0 = Peek<Addr>(GameBase() + 0x2A24EE8);
    const Addr task = Peek<Addr>(GameBase() + 0x2A24EF8);
    const summon_start::StartVerdict verdict = summon_start::ClassifyStart(state, slot0 == 0, task != 0, g_cellView[0], g_cellView[1]);
    const bool stuck = summon_start::CellStuckLeaving(g_cellView[0]) || summon_start::CellStuckLeaving(g_cellView[1]);
    const bool startStalled = verdict == summon_start::StartVerdict::StallFriend || verdict == summon_start::StartVerdict::CancelOwed;
    if (!stuck && !startStalled) {
        g_probeReports = 0;
        g_stallSince = 0;
        g_probeLastAt = 0;
        return;
    }
    if (g_stallSince == 0) g_stallSince = now;
    std::uint64_t age = now - g_stallSince;
    for (int i = 0; i < 2; ++i)
        if (g_cellView[i].leavingForMs > age) age = g_cellView[i].leavingForMs;
    if (!summon_start::ProbeDue(age, g_probeLastAt ? now - g_probeLastAt : 0, g_probeReports)) return;
    ++g_probeReports;
    g_probeLastAt = now;
    char text[2][520];
    ProbeCell(0, CompanionActor(0), text[0], sizeof(text[0]));
    ProbeCell(1, CompanionActor(1), text[1], sizeof(text[1]));
    Dword gate = 0;
    Addr uiBase = 0, ui[4] = {};
    bool gateReadFailed = false;  // a fault below: the line says UNREADABLE instead of printing zeros as real values
    __try {
        gate = Peek<Dword>(GameBase() + 0x2A11400);
        uiBase = Peek<Addr>(GameBase() + 0xBF2AC8);
        if (uiBase != 0)
            for (int k = 0; k < 4; ++k) ui[k] = Peek<Addr>(uiBase + 0x50 + 8 * static_cast<Addr>(k));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        gateReadFailed = true;
        ++g_hpReadFaults;  // counted with the HP read faults (printed at the end of the line)
    }
    LogLine("companion sync: FRIEND STUCK (report %u, %llu ms): summon state %u, actor %s, start task %p (%s); %s; %s; globals "
        "exe+0x2A11400 %#x (bit 5 %s), UI slots %p %p %p %p (a cell LEAVING with a finished fade is never deleted; "
        "the start task waits for the cells to empty. With +120 bit 28 (0x10000000) SET the game's removal slot already ran and only the "
        "ready-to-free test holds the actor: see the FRIEND LIMBO line (bit 28 is NOT a gate); with bit 28 clear the deletion "
        "line is gated by +64C bit 0, +120 bit 19 (0x80000), the global bit or a UI slot; hp -2 = the read faulted, %u read faults so far)",
        g_probeReports, static_cast<unsigned long long>(age), state, slot0 ? "built" : "none",
        reinterpret_cast<void*>(task - (task ? GameBase() : 0)),
        verdict == summon_start::StartVerdict::StallFriend ? "stalled on a friend cell"
        : verdict == summon_start::StartVerdict::CancelOwed ? "state 3 with a task and no actor (an end task, or a start task never cancelled)" : "no summon waiting",
        text[0], text[1], gate, gateReadFailed ? "UNREADABLE: the global / UI read faulted" : (gate & 0x20) ? "SET" : "clear", reinterpret_cast<void*>(ui[0]), reinterpret_cast<void*>(ui[1]),
        reinterpret_cast<void*>(ui[2]), reinterpret_cast<void*>(ui[3]), g_hpReadFaults);
    for (int i = 0; i < 2; ++i)
        if (summon_start::CellStuckLeaving(g_cellView[i])) ProbeLimbo(i, CompanionActor(i), g_probeReports, g_cellView[i].leavingForMs);
}

void RunFrame() {
    ++g_frameNo;

    SummonEndRaceFrame();
    OnRoomChange(CurrentRoom());
    WatchRebuildList();
    WatchStuckFriend();
    WatchFriendCellsForFreed();

    const bool silent = g_frameNo < g_benchSilentUntil;
    const bool placesDue = g_frameNo % kFramesPerSend == 0 || g_heldByUs != 0 || g_frameNo <= g_benchHoldUntil ||
                           (g_frameNo >= g_benchFlickerAt && g_frameNo <= g_benchFlickerUntil);
    if (!silent && placesDue) SendPlaces();
    if (!silent && g_statusEnabled && g_isHost) SendCompanionStatus();
    if (g_statusEnabled && !g_isHost) MirrorHostCompanions();

    const bool anyCounter = g_thinksSkipped || g_koCopies || g_reviveCopies || g_gainsForwarded || g_gainsReceived ||
                            ScriptCensusDeadEffectKills() != 0;
    if (g_statusEnabled && g_frameNo % kFramesPerSummary == 0 && anyCounter) {
        if (ScriptCensusDeadEffectKills() != 0)
            LogLine("companion sync: effect-ending calls: %u refused (no longer live), %u let through, %u of those on an effect the game "
                "had ended itself",
                ScriptCensusDeadEffectKills(), ScriptCensusLiveEffectKills(), ScriptCensusEndedEffectKills());
        LogLine("companion sync: status so far: %u thinks skipped, %u KOs and %u get-ups copied, %u MP writes, "
            "gains %u dropped here, %u sent / %u applied",
            g_thinksSkipped, g_koCopies, g_reviveCopies, g_mpCopies, g_gainsRefused, g_gainsForwarded,
            g_gainsReceived);
    }

    Word elsewhereRoom = 0;
    if (SomeoneElsewhere(&elsewhereRoom)) {
        static Word announcedRoom = 0;
        if (g_remoteWas != 0 && announcedRoom != elsewhereRoom) {
            announcedRoom = elsewhereRoom;
            LogLine("companion sync: another player is in room %02X/%02X already: our members wait for our own load "
                "(places 0x%X kept)",
                elsewhereRoom & 0xFF, elsewhereRoom >> 8, g_remoteWas);
        }
        return;
    }

    const Dword held = RemotePlaces();
    if (held == 0) g_sentActor[0] = g_sentActor[1] = 0;  // a new hold starts with no record
    // Behind our menu nobody is sent away or brought back. g_remoteWas keeps what we last acted on, so the change is
    // acted on when it closes.
    static bool waitedForMenu = false;
    if (WorldBehindMenu()) {
        if (held != g_remoteWas && !waitedForMenu) {
            waitedForMenu = true;
            LogLine("companion sync: other players now hold places 0x%X (were 0x%X) while our menu is open: our members "
                "leave or come back when it closes", held, g_remoteWas);
        }
        return;
    }
    if (waitedForMenu) {
        waitedForMenu = false;
        LogLine("companion sync: our menu closed: acting on places 0x%X (were 0x%X)", held, g_remoteWas);
    }
    RetryRefusedPlaces();
    for (int i = 0; i < g_heldGainCount; ++i)
        if (g_heldGains[i].room == CurrentRoom()) ApplyFriendGain(g_heldGains[i]);
    g_heldGainCount = 0;
    const Dword newlyHeld = held & ~g_remoteWas;
    const RemoteHold* holder = FirstHolderOf(newlyHeld != 0 ? newlyHeld : held);
    if (newlyHeld != 0 && holder != nullptr) g_remoteCause = holder->last.summonFlag ? "summon" : "Drive Form";
    const Dword settling = g_frameNo < g_settleUntil ? g_settling : 0u;
    if ((held & ~settling) != 0) SendMembersAway(held & ~settling, newlyHeld != 0);
    const Dword released = g_remoteWas & ~held;
    if (released != 0) {
        if (g_releaseWait == 0) {
            g_releaseSince = g_frameNo;
            g_releaseDeferLogged = false;
        }
        g_releaseWait |= released;
    }
    const Dword heldAgain = g_releaseWait & held;
    if (heldAgain != 0) {  // let go for a moment only (a form change): nobody comes back
        static int logged = 0;
        if (logged++ < 10)
            LogLine("companion sync: the other player let places 0x%X go for %llu frames only: ours stay away", heldAgain,
                static_cast<unsigned long long>(g_frameNo - g_releaseSince));
        g_releaseWait &= ~held;
    }
    if (g_releaseWait != 0 &&  // the frames count again once a scene or load is over
        ReleaseWaitsForGame(GameCalm(nullptr), Peek<Dword>(GameBase() + ::kh2coop::offsets::kSceneState)))
        g_releaseSince = g_frameNo;
    if (g_releaseWait != 0 && g_frameNo - g_releaseSince >= kReleaseFrames) {
        const bool ownLimitActing = ProxyOurLimitActive();
        if (ReleaseWaitsForOwnAction(OwnFlowHoldsParty(), ownLimitActing)) {
            // Counted again from the end of our summon or Drive Form, so its own bring-back runs first. Our own Limit
            // waits the same way: nobody is rebuilt under it.
            if (!g_releaseDeferLogged && g_releaseDeferLogs++ < 10)
                LogLine("companion sync: the other player's %s let places 0x%X go while our own %s "
                    "runs: ours come back after its end", g_remoteCause, g_releaseWait,
                    ownLimitActing ? "Limit" : "summon or Drive Form");
            g_releaseDeferLogged = true;
            g_releaseSince = g_frameNo;
        } else {
            ReturnMembers(g_releaseWait);
            g_settling = g_releaseWait;
            g_settleUntil = g_frameNo + kSettleFrames;
            g_releaseWait = 0;
        }
    }
    if (held != g_remoteWas) {
        const unsigned who = holder ? static_cast<unsigned>(holder - g_remote) + 1 : 0u;
        const unsigned form = holder ? static_cast<unsigned>(holder->last.formFlag) : 0u;
        const unsigned summon = holder ? static_cast<unsigned>(holder->last.summonFlag) : 0u;
        LogLine("companion sync: other players hold places 0x%X (P%u: form %u, summon %u)", held, who, form, summon);
    }
    g_remoteWas = held;
}

// ---- Receiving -----------------------------------------------------------------------------------------------

// Friend: a status packet from the host.
void TakeStatusPacket(const char* buf) {
    StatusPacket pkt;
    std::memcpy(&pkt, buf, sizeof(pkt));
    if (pkt.ver != kWireVersion || pkt.buildId != NetLinkBuild() || pkt.kind != kKindStatus) return;
    const Dword now = NetLinkNowMs();
    // After silence or a big fall of the counter the host has restarted and counts from 1 again: take any number.
    const bool restarted = g_hostStatusMs == 0 || now - g_hostStatusMs > kStaleAfterMs ||
                           pkt.counter + kSeqJumpBack < g_hostStatus.counter;
    if (restarted) g_hostStatus.counter = 0;
    if (pkt.counter <= g_hostStatus.counter) return;
    g_hostStatus = pkt;
    g_hostStatusMs = now;
}

// Host: a gain packet from one of the friends.
void TakeGainPacket(const char* buf) {
    GainPacket pkt;
    std::memcpy(&pkt, buf, sizeof(pkt));
    if (pkt.ver != kWireVersion || pkt.buildId != NetLinkBuild() || pkt.kind != kKindGain) return;
    // These values go straight into the game's apply-stat, so only the HP / MP gains our senders make are carried out.
    if (!packet_checks::GainOk(pkt.stat, pkt.amount, pkt.reaction)) {
        static unsigned logs = 0;
        if (logs++ < 10)
            LogLine("companion sync: a gain packet with stat %d, amount %d, reaction %d dropped (out of range)", pkt.stat,
                pkt.amount, pkt.reaction);
        return;
    }
    const unsigned sender = NetLinkReceivePlayerId();
    if (sender >= kPartyPlayerCount) return;
    Dword& lastCounter = g_friendGainCounter[sender];
    const Dword now = NetLinkNowMs();
    // Gains are rare, so after a quiet spell the friend may have restarted and counts from 1 again.
    const bool restarted = g_friendGainMs[sender] == 0 || now - g_friendGainMs[sender] > kStaleAfterMs ||
                           pkt.counter + kSeqJumpBack < lastCounter;
    if (restarted) lastCounter = 0;
    if (pkt.counter <= lastCounter) return;
    lastCounter = pkt.counter;
    g_friendGainMs[sender] = (now != 0) ? now : 1;
    if (pkt.room != CurrentRoom()) return;
    // Behind our menu (WorldBehindMenu) the heal, with its reaction, waits for the menu to close (RunFrame).
    if (WorldBehindMenu()) {
        if (g_heldGainCount == kHeldGains) {
            std::memmove(&g_heldGains[0], &g_heldGains[1], sizeof(GainPacket) * (kHeldGains - 1));
            --g_heldGainCount;
        }
        g_heldGains[g_heldGainCount++] = pkt;
        LogLine("companion sync: the friend's heal (+%d) on our companion waits: our menu is open",
            static_cast<int>(pkt.amount));
        return;
    }
    ApplyFriendGain(pkt);
}

void TakePlacesPacket(const char* buf) {
    PlacesPacket pkt;
    std::memcpy(&pkt, buf, sizeof(pkt));
    if (pkt.ver != kWireVersion || pkt.buildId != NetLinkBuild()) return;
    const unsigned sender = NetLinkReceivePlayerId();
    if (sender >= kPartyPlayerCount || sender == NetLinkPlayerId()) return;
    RemoteHold& hold = g_remote[sender];
    const Dword now = NetLinkNowMs();
    // Same restart handling as for the status packets: after silence or a big fall, take the counter as it comes.
    const bool restarted = hold.heardMs == 0 || now - hold.heardMs > kStaleAfterMs ||
                           pkt.counter + kSeqJumpBack < hold.last.counter;
    if (restarted) hold.last.counter = 0;
    if (pkt.counter <= hold.last.counter) return;
    hold.last = pkt;
    hold.heardMs = (now != 0) ? now : 1;
}

}  // namespace

// ---- Public interface ----------------------------------------------------------------------------------------

void AllyPlaceSetRole(bool host) {
    if (!g_enabled) return;
    g_isHost = host;
    g_frameNo = 0;
    g_placesCounter = 0;
    g_inSummonEnd = false;
    g_skipLoggedGen = 0;
    g_heldByUs = 0;
    g_heldByUsCause = "";
    g_sentAway = 0;
    g_sentActor[0] = g_sentActor[1] = 0;
    g_selfCall = false;
    g_pendingPlaces = 0;
    std::memset(g_pendingLoud, 0, sizeof(g_pendingLoud));
    g_guestTries = 0;
    g_guestGaveUpLogged = false;
    g_inRetry = false;
    g_retryPlace = 0;
    for (RemoteHold& hold : g_remote) hold = RemoteHold{};
    g_remoteWas = 0;
    g_remoteCause = "Drive Form";
    g_lastRoom = 0;
    g_keptLogs = 0;
    g_repairLogs = 0;
    g_statusCounter = 0;
    g_gainCounter = 0;
    for (Dword& counter : g_friendGainCounter) counter = 0;
    for (Dword& stamp : g_friendGainMs) stamp = 0;
    g_benchHoldUntil = 0;
    g_koMaskSent = 0;
    g_hostStatus = StatusPacket{};
    g_hostStatusMs = 0;
    g_thinksSkipped = 0;
    g_koCopies = 0;
    g_reviveCopies = 0;
    g_gainsForwarded = 0;
    g_gainsReceived = 0;
    g_mpCopies = 0;
    g_gainsRefused = 0;
}

void AllyPlaceInit(bool host) {
    g_isHost = host;
    if (SettingInt("KH2COOP_COMPANION_SYNC", 1) != 1) {
        LogLine("companion sync: off (COMPANION_SYNC=0)");
        return;
    }
    bool hooked = InstallHook(kLeave, kBytesLeaveOne, sizeof(kBytesLeaveOne), reinterpret_cast<void*>(&HookLeaveOne),
                               reinterpret_cast<void**>(&g_origLeaveOne), "party member leave (Drive Form, Limit)");
    if (hooked) {
        hooked = InstallHook(kFnLeaveBoth, kBytesLeaveBoth, sizeof(kBytesLeaveBoth),
                              reinterpret_cast<void*>(&OnBothCompanionsLeave), reinterpret_cast<void**>(&g_origLeaveBoth),
                              "both party members leave (summon)");
    }
    if (hooked) {
        hooked = InstallHook(kBringBack, kBytesBringBack, sizeof(kBytesBringBack),
                              reinterpret_cast<void*>(&OnBringBackCompanion), reinterpret_cast<void**>(&g_origBringBack),
                              "party bring-back");
    }
    if (hooked) {
        hooked = InstallHook(kFnSummonEnd, kBytesSummonEnd, sizeof(kBytesSummonEnd),
                              reinterpret_cast<void*>(&OnSummonFinished), reinterpret_cast<void**>(&g_origSummonEnd),
                              "summon end");
    }
    g_enabled = hooked;
    if (g_enabled) {
        {
            // Our own image: a dismissal that returns in here is ours (EndOurSummon / KeepOneSummon), told by address, not by flag.
            const Addr lo = reinterpret_cast<Addr>(&__ImageBase);
            const IMAGE_NT_HEADERS* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(lo + __ImageBase.e_lfanew);
            g_ourModuleLo = lo;
            g_ourModuleHi = lo + nt->OptionalHeader.SizeOfImage;
            // The caller table is by return address, so the 7 call sites of exe+0x3DE010 must read 'call 3DE010'.
            static const Dword kSites[7] = {0x404B44, 0x405421, 0x404E26, 0x4052A3, 0x4055F0, 0x405AE9, 0x3FCFE7};
            int verified = 0;
            for (const Dword site : kSites) {
                unsigned char bytes[5] = {};
                __try {
                    std::memcpy(bytes, reinterpret_cast<const void*>(GameBase() + site), sizeof(bytes));
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    continue;
                }
                if (summon_end::CallSiteTargets(site, bytes, static_cast<Dword>(kFnSummonDismiss))) ++verified;
            }
            g_endSitesVerified = verified == 7;
            LogLine("summon end race: caller table verified %d/7 call sites of exe+0x3DE010%s", verified,
                g_endSitesVerified ? "" : " (NOT all: returns inside the tick functions still count as the tick)");
        }
        if (!InstallHook(kFnSummonDismiss, kBytesSummonDismiss, sizeof(kBytesSummonDismiss), reinterpret_cast<void*>(&OnSummonDismiss),
                         reinterpret_cast<void**>(&g_origSummonDismiss), "summon dismissal")) {
            LogLine("summon end race: the dismissal hook could not be installed: off");
        }
        LogLine("companion sync: %s", "on: a Drive Form or summon in either game sends the same companions away in both");
    } else {
        LogLine("companion sync: %s", "OFF: a hook could not be installed");
        return;
    }

    g_statusEnabled = InstallHook(kThink, kBytesThink, sizeof(kBytesThink),
                                   reinterpret_cast<void*>(&HookCompanionThink),
                                   reinterpret_cast<void**>(&g_origThink), "companion think");
    const char* statusText;
    if (!g_statusEnabled) {
        statusText = "OFF: the think hook could not be installed";
    } else if (g_isHost) {
        statusText = "on: our companions' HP, MP and KO go to the friend";
    } else {
        statusText = "on: our companions take the host's HP, MP and KO; they don't think";
    }
    LogLine("companion sync: status %s", statusText);
    AllyPlaceSetRole(host);
}

bool AllyPlaceRetryRuns() { return g_enabled && CoopOn() && HostWorldOn(); }

void FriendCellViews(summon_start::CellView* cell0, summon_start::CellView* cell1) {
    if (cell0) *cell0 = g_cellView[0];
    if (cell1) *cell1 = g_cellView[1];
}

void AllyPlaceBuildRefused(int objectId, bool listWalk) {
    static int logged = 0;
    // The place is told from the party table's rows (and the list during the bring-back's walk). If it cannot be told,
    // mark nothing: never guess.
    std::uint16_t rows[4] = {};
    for (int p = 0; p < 4; ++p) rows[p] = static_cast<std::uint16_t>(ObjectIdOfPlace(p));
    const RebuildList listed = SnapshotList();
    const int place = friend_table::PlaceOfRefusedBuild(rows, objectId, listed.entry, listed.count, listWalk);
    if (place == 0) {
        // Lost until the next party change: said loudly, every time (it must not happen).
        static std::uint32_t noRowLogs = 0;
        if (friend_table::ShouldLogBudget(noRowLogs++, 20, 50))
            LogLine("companion sync: object %d's build was refused (both friend-table cells taken) but NO party row 1..3 "
                "names it (rows %u/%u/%u/%u, %d listed): the place cannot be told, NOTHING is marked, the member stays "
                "missing (time %u)", objectId, rows[0], rows[1], rows[2], rows[3], listed.count, noRowLogs);
        return;
    }
    if (logged++ < 50)
        LogLine("companion sync: object %d's build was refused (both friend-table cells taken): %s, tried again once a "
            "cell is free and nothing holds it", objectId, PlaceLabel(place));
    // Recorded whether or not co-op is on (the hook is always installed; it refuses only while the retry can run).
    const Dword bit = friend_table::PendingBit(place);
    // A refusal during our own retry of this place keeps its clocks, so the wait is not extended.
    if (friend_table::InitClocks((g_pendingPlaces & bit) != 0, g_inRetry, g_retryPlace, place)) {
        g_pendingSince[place] = g_frameNo;
        g_pendingLastTry[place] = g_frameNo;
        g_pendingLoud[place] = false;
        if (place == 3) {
            g_guestTries = 0;
            g_guestGaveUpLogged = false;
        }
    }
    // A refused build inside our own retry of place 3 built nothing: the attempt is given back.
    if (g_inRetry && g_retryPlace == place && place == 3 && g_guestTries > 0) --g_guestTries;
    g_pendingPlaces |= bit;
}

void AllyPlaceFrame() {
    if (!g_enabled) return;
    __try {
        RunFrame();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static int reported = 0;
        if (reported++ < 10) LogLine("companion sync: exception in frame update");
    }
}

void AllyPlaceOnPacket(const char* buf, int n) {
    Dword tag = 0;
    if (n >= 4) std::memcpy(&tag, buf, sizeof(tag));

    if (tag == kStatusTag) {
        if (!g_statusEnabled) return;
        if (!g_isHost && n == static_cast<int>(sizeof(StatusPacket))) {
            TakeStatusPacket(buf);
        } else if (g_isHost && n == static_cast<int>(sizeof(GainPacket))) {
            TakeGainPacket(buf);
        }
        return;
    }

    if (!g_enabled || n != static_cast<int>(sizeof(PlacesPacket))) return;
    TakePlacesPacket(buf);
}

// Test only: our packets count from 1 again after two quiet seconds, as in a game that restarted and rejoined.
void AllyPlaceDebugRestart() {
    LogLine("companion sync: debug: our packets count from 1 again (holds %u, status %u, gains %u) after 2 s of quiet",
        g_placesCounter, g_statusCounter, g_gainCounter);
    g_placesCounter = 0;
    g_statusCounter = 0;
    g_gainCounter = 0;
    g_benchSilentUntil = g_frameNo + 120;
}

// Test only: as a friend, send +hp for party slot 0 (Donald) to the host, like a Cure on that companion would.
void AllyPlaceDebugGain(int hp) {
    if (!g_statusEnabled || g_isHost) return;
    const Addr actor = CompanionActor(0);
    LogLine("companion sync: debug: sending +%d HP on our %s to the host", hp, actor ? ModelNameOf(actor) : "(none)");
    if (actor) AllyPlaceForwardGain(actor, hp, kGainStatHp, 0);
}

// Test only: announce that our Drive Form holds Goofy's place for the given number of seconds.
void AllyPlaceDebugHold(int seconds) {
    if (!g_enabled) return;
    // -N: hold N s, release for one frame (a one-packet release), then hold N s again.
    const Qword secs = static_cast<Qword>(seconds > 0 ? seconds : -seconds);
    g_benchHoldUntil = g_frameNo + secs * 60;
    g_benchFlickerAt = seconds < 0 ? g_benchHoldUntil + 1 : 0;
    g_benchFlickerUntil = seconds < 0 ? g_benchFlickerAt + secs * 60 : 0;
    LogLine("companion sync: debug: announcing that our Drive Form holds Goofy's place for %d s%s", static_cast<int>(secs),
        seconds < 0 ? ", then lets it go for one frame and holds it again" : "");
}

bool AllyPlaceHostOwns(std::uintptr_t actor) {
    if (!g_statusEnabled || g_isHost) return false;
    if (!HostWorldSkipAi(actor)) return false;
    if (NetLinkNowMs() - g_hostStatusMs > kStaleAfterMs) return false;
    ++g_gainsRefused;
    return true;
}

void AllyPlaceStars(std::uintptr_t actor) {
    static int failures = 0;
    __try {
        ShowStars(actor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (failures++ < 10) LogLine("companion sync: the stars over a companion failed (exception)");
    }
}

void AllyPlaceForwardGain(std::uintptr_t actor, int delta, int stat, int react) {
    if (!g_statusEnabled || g_isHost || delta <= 0) return;
    if (stat != kGainStatHp && stat != kGainStatMp) return;
    if (!HostWorldSkipAi(actor)) return;
    const Dword objectId = ObjectIdOf(actor);
    if (objectId == 0) return;

    GainPacket pkt;
    std::memset(&pkt, 0, sizeof(pkt));
    pkt.tag = kStatusTag;
    pkt.ver = kWireVersion;
    pkt.buildId = NetLinkBuild();
    pkt.counter = ++g_gainCounter;
    pkt.room = CurrentRoom();
    pkt.kind = kKindGain;
    pkt.objectId = objectId;
    pkt.amount = delta;
    pkt.stat = stat;
    pkt.reaction = react;
    NetLinkSendRaw(&pkt, static_cast<int>(sizeof(pkt)));

    if (g_gainsForwarded++ < 40) {
        LogLine("companion sync: %s +%d on our %s: sent to the host's game (its companion takes it)",
            stat == kGainStatHp ? "HP" : "MP", delta, ModelNameOf(actor));
    }
}

bool AllyPlaceBlocksLimit(const char** why, unsigned* mask, int* leaving) {
    limit_pick::PartnerFacts f{};
    f.remoteMask = static_cast<unsigned>(RemotePlaces());
    f.anyLeaving = AnyCompanionLeaving();
    f.ownLimitRunning = ProxyOurLimitRunning();
    f.exempt = false;
    f.presentMask = 0;
    for (int i = 0; i < 2; ++i) {
        const Addr actor = CompanionActor(i);
        if (actor != 0) f.presentMask |= static_cast<unsigned>(PlaceBit(CompanionPlaceOf(actor)));
    }
    const limit_pick::PartnerRefusal r = limit_pick::DecidePartner(f, 1);
    if (r == limit_pick::PartnerRefusal::None) return false;
    if (why) *why = limit_pick::PartnerText(r);
    if (mask) *mask = f.remoteMask;
    if (leaving) *leaving = f.anyLeaving ? 1 : 0;
    return true;
}

}  // namespace kh2coop
