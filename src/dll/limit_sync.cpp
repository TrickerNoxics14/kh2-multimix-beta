// Limit sync.
//
// While a Limit is playing, the party allies are sent away, except for the partners that Limit uses. In the game of
// the player who uses the Limit, the game's own Limit start already does this. The other games run none of it, so
// this module tells them through a small "KH2I" packet for as long as the Limit lasts. A game that receives it sends
// its own allies away with the game's leave routine, and calls the game's bring-back routine when the Limit is over.
// Without allies the game offers no Limit to a second player, so only one Limit runs at a time (two pressed in the
// same instant may both start; that is accepted).
//
// While another player's Limit runs, this game also holds back its own Limit-file reload (see LimitFilesDetour).

#include "limit_sync.hpp"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "companion_places.hpp"
#include "companion_sync.hpp"
#include "drive_start.hpp"
#include "eternal_session.hpp"
#include "follow.hpp"
#include "form_look.hpp"
#include "file_release_rules.hpp"
#include "friend_leave_rules.hpp"
#include "limit_preload.hpp"
#include "hit_storm_rules.hpp"
#include "limit_run.hpp"
#include "limit_pick_rules.hpp"
#include "limit_stage0.hpp"
#include "live_menu.hpp"
#include "room_shade_rules.hpp"
#include "party_link.hpp"
#include "puppet.hpp"
#include "offsets.hpp"

namespace kh2coop {

namespace {

// ---- Wire format ---------------------------------------------------------------------------------------------

constexpr std::uint32_t kPacketTag = 0x4932484B;  // the bytes "KH2I"
constexpr std::uint16_t kPacketVersion = 2;

#pragma pack(push, 1)
struct LimitPacket {
    std::uint32_t tag;
    std::uint16_t ver;
    std::uint32_t buildId;
    std::uint32_t counter;
    std::uint8_t active;
    std::uint8_t generation;  // never 0; changes whenever the sender starts or switches role, restarting its counter
    std::uint16_t roomId;
    std::uint32_t keep[2];    // object ids of the Limit's partners
    std::uint32_t shade;      // the light it darkens the room with (room_shade_rules.hpp), kNone while it has none
    std::uint8_t shadeFrames; // its frames to full strength
};
#pragma pack(pop)
static_assert(sizeof(LimitPacket) == 31, "KH2I packet must stay 31 bytes");

// ---- Game addresses (offsets from the exe base) --------------------------------------------------------------

constexpr std::uintptr_t kCurrentLimit = ::kh2coop::offsets::kCurrentLimit;    // pointer to the live Limit object (0 when none)
constexpr std::uintptr_t kLimitObjLight = 0x4C;          // its light over the room's own (a handle)
constexpr std::uintptr_t kRoomLights = 0x2AE76C0, kRoomLightSize = 0x28;  // the 32 lights a room can have over its own (F585)
constexpr std::uintptr_t kLimitObjFlags = 0x54;          // u32 inside that object; the Limit end sets bit 2 (value 4)
constexpr std::uintptr_t kFriend1Actor = ::kh2coop::offsets::kFriend1Actor;      // two 64-bit pointers to the party member actors
constexpr std::uintptr_t kSummonState = ::kh2coop::offsets::kSummonState;     // u32; the value 2 means a summon is present
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;          // u16, id of the current room

constexpr std::uintptr_t kActorObjRow = 0x918;           // actor field: pointer to its object table row
constexpr std::uintptr_t kActorRemoval = 0x9B8;          // actor field: removal flags
constexpr std::uint32_t kRemovalPending = 0x10;          // bit meaning the actor is being removed

constexpr std::uintptr_t kLeave = ::kh2coop::offsets::kLeave;            // void __fastcall(uintptr_t member, float fade)
constexpr std::uintptr_t kBringBack = ::kh2coop::offsets::kBringBack;        // void __fastcall()
constexpr std::uintptr_t kFnActorLive = 0x3BA720;        // uint8 __fastcall(uintptr_t actor)
constexpr std::uintptr_t kFnLimitFiles = 0x3E7650;       // void __fastcall(), loads the Limit files

constexpr std::uint32_t kSilenceMs = 1000;
// Our allies come back only after no remote Limit has run for kReleaseFrames, and are not sent away again for
// kSettleFrames after: sending a just-rebuilt member off before it is set up crashes the game (exe+0x1B424F).
constexpr std::uint64_t kReleaseFrames = 20;
constexpr std::uint64_t kSettleFrames = 30;

const std::uint8_t kSigLeave[10] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x30};
const std::uint8_t kSigBringBack[10] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18};
const std::uint8_t kSigLimitFiles[9] = {0x40, 0x55, 0x56, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x30};

using LeaveCall = void(__fastcall*)(std::uintptr_t, float);
using BringBackCall = void(__fastcall*)();
using LiveCall = std::uint8_t(__fastcall*)(std::uintptr_t);
using PlainCall = void(__fastcall*)();

// ---- State ---------------------------------------------------------------------------------------------------

// What we last accepted from one remote player.
struct RemoteLimit {
    LimitPacket last = {};
    std::uint32_t stamp = 0;  // arrival time of `last` (0 = nothing yet)
};

bool gEnabled = false;
std::uint64_t gTicks = 0;           // frames seen since start or role change
std::uint32_t gCounter = 0;         // counter of the last packet we sent
std::uint8_t gGeneration = 0;
bool gMineLastFrame = false;        // our own Limit was moving on the previous frame
std::uint64_t gLastEmitMs = 0;      // wall-clock time of the last KH2I packet (cadence is time-based)
room_shade::Shade gShade;            // our Limit's light, as last sent
std::uint32_t gLightsBefore = 0;     // the lights that were there before our Limit (room_shade::MadeByLimit)
int gStopRepeats = 0;               // "stopped" packets still owed after our Limit ended
RemoteLimit gRemote[kPartyPlayerCount];
unsigned gLiveRemotes = 0;          // bit per player whose Limit is running in our room
bool gRemoteLastFrame = false;      // some remote Limit counted as running on the previous frame
int gAlliesAway = 0;                // allies we have sent away because of a remote Limit
bool gBringBackOwed = false;        // the game's bring-back of our allies was held for a remote Limit (companion_sync)
std::uint16_t gLastRoom = 0;
bool gSlotPresent[2] = {true, true};
std::uint32_t gHeldReloads = 0;
bool gRecallWaiting = false;        // every remote Limit ended: waiting kReleaseFrames before our allies come back
std::uint64_t gRecallSince = 0;
const char* gRecallCause = "its end";
std::uint64_t gSettleUntil = 0;     // our allies were just brought back: nobody is sent away before this frame
// Per ally slot, the actor we already sent away for this remote Limit. The game's leave finds its target by object id, so
// with two friend-table cells holding one object the member can keep staying, and calling leave again every frame walks
// the game's unbounded rebuild list. The handle (+8) is kept too: a rebuilt actor can reuse the address.
std::uintptr_t gSentAlly[2] = {};
std::uint32_t gSentAllyHandle[2] = {};
std::uint32_t gAllyLoopStops = 0;
PlainCall gOriginalLimitFiles = nullptr;
// Test aid (needs KH2COOP_DEBUG=1): pretend our Limit is running, with party slot 0 as its only partner, until the
// frame counter reaches this value.
std::uint64_t gFakeUntil = 0;
bool gFakeAlone = false;  // limitsync 1000+N: a Limit without a partner, as in Limit Form: every ally leaves
// Test aid (limitsync -N): after that, no Limit for kFakeGapFrames frames, then a Limit again until gFakeResumeUntil.
constexpr std::uint64_t kFakeGapFrames = 7;  // longer than the 6 frames between packets: the "stopped" packet goes out
std::uint64_t gFakeGapEnd = 0, gFakeResumeUntil = 0;
bool FakeLimitOn() { return gTicks < gFakeUntil || (gTicks >= gFakeGapEnd && gTicks < gFakeResumeUntil); }

// Starts a fresh packet generation; it is never 0 and never equal to the previous one.
void RollGeneration() {
    const std::uint8_t previous = gGeneration;
    for (;;) {
        const std::uint64_t mixed = (GetTickCount64() * 2654435761ull) ^ GetCurrentProcessId() ^ (gGeneration * 131u);
        gGeneration = static_cast<std::uint8_t>(mixed >> 7);
        if (gGeneration != 0 && gGeneration != previous) break;
    }
}

// ---- Safe memory access ----------------------------------------------------------------------------------------

std::uintptr_t ReadAllySlot(int index) {
    std::uintptr_t found = 0;
    __try {
        const std::uint64_t* cell = reinterpret_cast<const std::uint64_t*>(GameBase() + kFriend1Actor + 8 * index);
        found = static_cast<std::uintptr_t>(*cell);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        found = 0;
    }
    return found;
}

std::uint16_t ReadRoomId() {
    std::uint16_t id = 0;
    __try {
        id = *reinterpret_cast<const std::uint16_t*>(GameBase() + kNow);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        id = 0;
    }
    return id;
}

std::uint32_t ReadObjectId(std::uintptr_t actor) {
    std::uint32_t id = 0;
    __try {
        const std::uintptr_t row = *reinterpret_cast<const std::uintptr_t*>(actor + kActorObjRow);
        if (IsObjectEntry(row)) id = *reinterpret_cast<const std::uint32_t*>(row);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        id = 0;
    }
    return id;
}

std::uint32_t ReadActorHandle(std::uintptr_t actor) {
    std::uint32_t handle = 0;
    __try {
        handle = *reinterpret_cast<const std::uint32_t*>(actor + 8);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        handle = 0;
    }
    return handle;
}

const char* ReadModelName(std::uintptr_t actor) {
    const char* text = "?";
    __try {
        const std::uintptr_t row = *reinterpret_cast<const std::uintptr_t*>(actor + kActorObjRow);
        if (IsObjectEntry(row)) text = reinterpret_cast<const char*>(row + 8);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        text = "?";
    }
    return text;
}

// True when the actor is registered with the game and is not being removed.
bool ActorStays(std::uintptr_t actor) {
    if (actor == 0) return false;
    bool result = false;
    __try {
        const LiveCall isLive = reinterpret_cast<LiveCall>(GameBase() + kFnActorLive);
        if (isLive(actor) != 0) {
            const std::uint32_t removal = *reinterpret_cast<const std::uint32_t*>(actor + kActorRemoval);
            result = (removal & kRemovalPending) == 0;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        result = false;
    }
    return result;
}

bool SignatureOk(std::uintptr_t offset, const std::uint8_t* expected, std::size_t len, const char* label) {
    if (kh2coop::ExeCodeIs(offset, expected, len)) return true;
    LogLine("limit sync: %s at exe+0x%llX isn't the expected code: off", label, static_cast<unsigned long long>(offset));
    return false;
}

// True while the moves of our own Limit are playing. The Limit pointer stays set for about a second after the
// Limit is over, so the end flag in the object is what counts, not the pointer.
bool OwnLimitPlaying() {
    if (!ProxyOurLimitRunning()) return false;
    bool playing = false;
    __try {
        const std::uintptr_t object = *reinterpret_cast<const std::uintptr_t*>(GameBase() + kCurrentLimit);
        if (object != 0) {
            const std::uint32_t flags = *reinterpret_cast<const std::uint32_t*>(object + kLimitObjFlags);
            playing = (flags & 4) == 0;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        playing = false;
    }
    return playing;
}

// The light our own Limit darkens the room with now: its own, or one its script made. Every frame, with a Limit of ours or not.
room_shade::Shade OwnLimitShade(bool playing) {
    __try {
        const auto decode = reinterpret_cast<std::uintptr_t(__fastcall*)(std::uint32_t)>(GameBase() + offsets::kDecodeHandle);
        std::uint32_t used = 0;
        std::uintptr_t at = *reinterpret_cast<const std::uintptr_t*>(GameBase() + offsets::kRoomLightFirst);
        for (int k = 0; at && k < 32; ++k) {
            const std::uintptr_t slot = (at - (GameBase() + kRoomLights)) / kRoomLightSize;
            if (slot < 32 && at != DriveStartLight()) used |= 1u << slot;  // a friend's Limit is not ours to send back
            at = decode(*reinterpret_cast<const std::uint32_t*>(at + 4));
        }
        const std::uint32_t made = room_shade::MadeByLimit(gLightsBefore, used, playing);
        if (!playing) return {};
        const auto shadeOf = [](std::uintptr_t light) {
            const float* const fade = reinterpret_cast<const float*>(light + 8);  // strength, step
            return room_shade::Of(*reinterpret_cast<const std::uint32_t*>(light + 0x14), fade[0], fade[1], gShade);
        };
        const std::uintptr_t object = *reinterpret_cast<const std::uintptr_t*>(GameBase() + kCurrentLimit);
        const std::uint32_t handle = object ? *reinterpret_cast<const std::uint32_t*>(object + kLimitObjLight) : 0;
        const std::uintptr_t light = handle ? decode(handle) : 0;
        room_shade::Shade shade = light ? shadeOf(light) : room_shade::Shade{};
        for (unsigned slot = 0; slot < 32 && !shade.Dark(); ++slot) {
            const std::uintptr_t other = GameBase() + kRoomLights + slot * kRoomLightSize;
            if (((made >> slot) & 1u) && *reinterpret_cast<const std::uint32_t*>(other) == 0) shade = shadeOf(other);  // kind 0: a color, no fog
        }
        return shade;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return {};
    }
}

// True when the object id belongs to a partner of a Limit that runs in another game.
bool BelongsToRemotePartners(std::uint32_t objectId) {
    if (objectId == 0) return false;
    for (unsigned player = 0; player < kPartyPlayerCount; ++player) {
        if (!((gLiveRemotes >> player) & 1u)) continue;
        const LimitPacket& pk = gRemote[player].last;
        if (objectId == pk.keep[0] || objectId == pk.keep[1]) return true;
    }
    return false;
}

// Our summon's state (exe+0x2A24EDC: 0 none, 1 appear, 2 out, 3 leaving), 0 when unreadable.
std::uint32_t SummonState() {
    std::uint32_t value = 0;
    __try {
        value = *reinterpret_cast<const volatile std::uint32_t*>(GameBase() + kSummonState);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        value = 0;
    }
    return value;
}

// Calls into the game, guarded by SEH; false means the call faulted.
bool InvokeLeave(std::uintptr_t actor) {
    __try {
        const LeaveCall leave = reinterpret_cast<LeaveCall>(GameBase() + kLeave);
        leave(actor, 0.0f);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

bool InvokeBringBack() {
    __try {
        const BringBackCall back = reinterpret_cast<BringBackCall>(GameBase() + kBringBack);
        back();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// ---- Sending -------------------------------------------------------------------------------------------------

void EmitPacket(bool active) {
    LimitPacket out = {};
    out.tag = kPacketTag;
    out.ver = kPacketVersion;
    out.buildId = NetLinkBuild();
    ++gCounter;
    out.counter = gCounter;
    out.active = active ? 1 : 0;
    out.generation = gGeneration;
    out.roomId = ReadRoomId();
    out.keep[0] = 0;
    out.keep[1] = 0;
    out.shade = gShade.color;
    out.shadeFrames = gShade.frames;
    if (active) {
        // The game's Limit start already sent the other members away, so any member that still stays is a partner.
        // A faked Limit reports slot 0 only, like a Limit with a single partner.
        const bool faked = FakeLimitOn() && !OwnLimitPlaying();
        const int slots = !faked ? 2 : gFakeAlone ? 0 : 1;
        for (int slot = 0; slot < slots; ++slot) {
            const std::uintptr_t actor = ReadAllySlot(slot);
            if (ActorStays(actor)) out.keep[slot] = ReadObjectId(actor);
        }
    }
    NetLinkSendRaw(&out, static_cast<int>(sizeof(out)));
}

// ---- Reacting to a remote Limit ---------------------------------------------------------------------------------

// Runs every frame while a remote Limit is active, so an ally that was rebuilt in the meantime leaves again.
void SendAlliesAway(bool justStarted) {
    if (OwnLimitPlaying()) {
        // Our own Limit is playing too (both were pressed together), so it decides what happens to our allies.
        if (justStarted) LogLine("limit sync: the other player's Limit started while ours runs (pressed together): our allies left as they are");
        return;
    }
    if (gTicks < gSettleUntil) {  // a member rebuilt a moment ago isn't set up yet: it leaves once it is
        static std::uint64_t loggedFor = 0;
        if (loggedFor != gSettleUntil) {
            loggedFor = gSettleUntil;
            LogLine("limit sync: a Limit started right after our allies came back: they leave in %llu frames, once set up",
                static_cast<unsigned long long>(gSettleUntil - gTicks));
        }
        return;
    }
    // Our own summon (state exe+0x2A24EDC: 1 appear, 2 out, 3 leaving) takes a party slot and our allies are away for it
    // already. Sending it away leaves it stuck in 'leaving' and the game later aborts (pure call at exe+0x3C8B0C).
    // Our Summon is greyed during a friend's Limit, but both can still start within a packet's time.
    const std::uint32_t summonState = SummonState();
    if (summonState != 0) {
        static std::uint64_t loggedAt = 0;  // a line at the Limit's start, then once in 600 frames at most
        static bool logged = false;
        if (justStarted || !logged || gTicks - loggedAt > 600) {
            logged = true;
            loggedAt = gTicks;
            LogLine("limit sync: the other player's Limit runs while our summon is out (state %u): our summon stays (our "
                    "allies are away for it already)", summonState);
        }
        return;
    }
    for (int slot = 0; slot < 2; ++slot) {
        const std::uintptr_t actor = ReadAllySlot(slot);
        if (!ActorStays(actor)) {
            gSentAlly[slot] = 0;
            gSentAllyHandle[slot] = 0;
            continue;
        }
        if (friend_leave::DecideSendAway(true, true, friend_leave::LeaveTarget::GameFlagsIt,
                                                          friend_leave::SentThisHold(gSentAlly[slot], gSentAllyHandle[slot], actor, ReadActorHandle(actor))) ==
                             friend_leave::SendAwayAction::AlreadySent) {
            ++gAllyLoopStops;
            if (gAllyLoopStops <= 10 || gAllyLoopStops % 100 == 0)
                LogLine("limit sync: LOOP GUARD: our %s still stays after we sent it away once for this Limit: NOT calling "
                        "the leave again (it walked the game's rebuild list; time %u)", ReadModelName(actor),
                        gAllyLoopStops);
            continue;
        }
        if (BelongsToRemotePartners(ReadObjectId(actor))) {
            if (justStarted) LogLine("limit sync: our %s stays: it plays the other player's Limit partner", ReadModelName(actor));
            continue;
        }
        if (!InvokeLeave(actor)) {
            LogLine("limit sync: sending our %s away failed (exception)", ReadModelName(actor));
            continue;
        }
        gSentAlly[slot] = actor;
        gSentAllyHandle[slot] = ReadActorHandle(actor);
        ++gAlliesAway;
        LogLine("limit sync: our %s leaves for the other player's Limit (the game's own leave)%s", ReadModelName(actor),
            justStarted ? "" : " (came back while it runs)");
    }
}

void RecallAllies(const char* cause) {
    if (gAlliesAway == 0 && !gBringBackOwed) return;
    gAlliesAway = 0;
    gBringBackOwed = false;
    gSentAlly[0] = gSentAlly[1] = 0;
    gSentAllyHandle[0] = gSentAllyHandle[1] = 0;
    if (OwnLimitPlaying()) {
        LogLine("limit sync: the other player's Limit ended (%s) while ours runs: our Limit's end brings our allies back", cause);
        return;
    }
    // Any non-zero summon state (appearing and leaving too): the game's bring-back while the summon holds a party slot
    // rebuilds members around it and crashes (exe+0x1B424F). The summon's own end brings them back, and is not held then
    // because gRemoteLastFrame is already down.
    if (const std::uint32_t summonState = SummonState()) {
        LogLine("limit sync: the other player's Limit ended (%s) while our summon is out (state %u): the summon's end "
                "brings them back", cause, summonState);
        return;
    }
    if (!InvokeBringBack()) {
        LogLine("limit sync: bringing our allies back failed (exception)");
        return;
    }
    gSettleUntil = gTicks + kSettleFrames;
    LogLine("limit sync: the other player's Limit ended (%s): our allies brought back (the game's own call)", cause);
}

// Replaces the game's Limit-file loader. When allies leave, the set of Limits on offer changes; reloading then would
// destroy motions still in use and end in a pure virtual call, so the reload is skipped until the remote Limit is over.
void __fastcall LimitFilesDetour() {
    if (gEnabled && gRemoteLastFrame) {
        const bool logIt = gHeldReloads < 5;
        ++gHeldReloads;
        if (logIt) LogLine("limit sync: our Limit files stay as they are while the other player's Limit runs");
        return;
    }
    // The reload drops every file from group 5000 up, the menu's own (5100: its text, its models) with them. A menu that is
    // just opening then reads a file that is gone. The game never reloads behind a menu: here it waits until ours is closed.
    if (LiveMenuStepping()) return;
    if (FormLookLimitReloadWaits()) return;  // the copies' looks must leave before the reload's drop(5000)
    gOriginalLimitFiles();
}

// ---- Per-frame work ----------------------------------------------------------------------------------------------

// The game destroys an ended Limit object only when none of the limit_run::Blockers holds; the logging below names them.
// Game object handle: bit 31 valid, bits 25..30 pick a base from the table at exe+0x2B0D720, bits 0..24 the offset.
// Same rule as puppet.cpp's private UnpackHandle.
std::uintptr_t LimitHandleAddress(std::uint32_t h) {
    if (!(h >> 31)) return 0;
    const auto* table = reinterpret_cast<const std::uintptr_t*>(GameBase() + 0x2B0D720);
    const std::uintptr_t base = table[(h >> 25) & 0x3F];
    if (base == 0 || base == static_cast<std::uintptr_t>(-1)) return 0;
    return base | static_cast<std::uintptr_t>(h & 0x1FFFFFF);
}

// Whether `effect` is in the game's effect list, as exe+0x166E20 answers it: head *(exe+0xABCD20), first *(head+8), next
// the handle at +8. Returns 1 yes, 0 no, -1 the walk faulted. That the game resolves these handles like
// LimitHandleAddress (its resolver at exe+0x4AD270) is unverified.
int EffectInGameList(std::uintptr_t effect) {
    if (effect == 0) return 0;
    int answer = 0;
    __try {
        const std::uintptr_t head = *reinterpret_cast<const volatile std::uintptr_t*>(GameBase() + 0xABCD20);
        std::uintptr_t node = head ? *reinterpret_cast<const volatile std::uintptr_t*>(head + 8) : 0;
        for (int k = 0; node != 0 && k < 4096; ++k) {
            if (node == effect) { answer = 1; break; }
            node = LimitHandleAddress(*reinterpret_cast<const volatile std::uint32_t*>(node + 8));
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        answer = -1;
    }
    return answer;
}

// Logs up to 8 nodes of the object's +0x30 list (node +0x74 next handle, +0x40 effect record; record +0xC flags, +0x30
// particle system). A record with +0xC 0x10000 or 0x30000 and +0x30 = 0 may be what holds the object (unproven).
void LogLimitNodeList(std::uintptr_t object) {
    std::uintptr_t node = 0;
    __try { node = *reinterpret_cast<const volatile std::uintptr_t*>(object + 0x30); } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("limit sync: Limit object %p: its +0x30 could not be read (fault)", reinterpret_cast<void*>(object));
        return;
    }
    if (node == 0) {
        LogLine("limit sync: Limit object %p: +0x30 node list is empty", reinterpret_cast<void*>(object));
        return;
    }
    for (int k = 0; node != 0 && k < 8; ++k) {
        std::uintptr_t record = 0, ps = 0;
        std::uint32_t flags = 0, next = 0;
        bool recordRead = false, nodeRead = true;
        __try {
            next = *reinterpret_cast<const volatile std::uint32_t*>(node + 0x74);
            record = *reinterpret_cast<const volatile std::uintptr_t*>(node + 0x40);
        } __except (EXCEPTION_EXECUTE_HANDLER) { nodeRead = false; }
        if (nodeRead && record) {
            __try {
                flags = *reinterpret_cast<const volatile std::uint32_t*>(record + 0xC);
                ps = *reinterpret_cast<const volatile std::uintptr_t*>(record + 0x30);
                recordRead = true;
            } __except (EXCEPTION_EXECUTE_HANDLER) { recordRead = false; }
        }
        if (!nodeRead) {
            LogLine("limit sync: Limit object %p +0x30 node %d %p could not be read (fault)", reinterpret_cast<void*>(object), k,
                    reinterpret_cast<void*>(node));
            return;
        }
        if (recordRead)
            LogLine("limit sync: Limit object %p +0x30 node %d %p: record %p +0xC 0x%X, +0x30 %llX (%s)",
                    reinterpret_cast<void*>(object), k, reinterpret_cast<void*>(node), reinterpret_cast<void*>(record), flags,
                    static_cast<unsigned long long>(ps),
                    (flags & 0x10000) && !(flags & 1) && ps == 0 ? "ZOMBIE: ended without bit 0, never reaped" : "not a zombie");
        else
            LogLine("limit sync: Limit object %p +0x30 node %d %p: record %p (not readable or none)",
                    reinterpret_cast<void*>(object), k, reinterpret_cast<void*>(node), reinterpret_cast<void*>(record));
        node = LimitHandleAddress(next);
    }
}

void LogLimitBlockers(std::uintptr_t object) {
    limit_run::Fields f;
    std::uint32_t counter = 0, flags = 0;
    std::uintptr_t partner[2] = {0, 0};
    __try {
        f.subObject = *reinterpret_cast<const volatile std::uint64_t*>(object + 0x30);
        f.waitCounter = *reinterpret_cast<const volatile std::uint32_t*>(object + 0x50);
        f.effectA = *reinterpret_cast<const volatile std::uint64_t*>(object + 0x88 + 0x40);
        f.effectB = *reinterpret_cast<const volatile std::uint64_t*>(object + 0xE0 + 0x40);
        counter = f.waitCounter;
        flags = *reinterpret_cast<const volatile std::uint32_t*>(object + kLimitObjFlags);
        for (int i = 0; i < 2; ++i) {
            partner[i] = LimitHandleAddress(*reinterpret_cast<const volatile std::uint32_t*>(object + 0x10 + 4 * i));
            if (partner[i]) f.partnerFlags[i] = *reinterpret_cast<const volatile std::uint32_t*>(partner[i] + 0x120);
            // the game's member test reads the party table (exe+0x3C3270), not the partner handles
            const std::uintptr_t slot = ReadAllySlot(i);
            if (slot) f.slotFlags[i] = *reinterpret_cast<const volatile std::uint32_t*>(slot + 0x120);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("limit sync: the Limit object %p could not be read for its blockers (fault)", reinterpret_cast<void*>(object));
        return;
    }
    // an effect blocks only while it is in the effect list (exe+0x166E20), not merely while its pointer is set
    const int listedA = EffectInGameList(static_cast<std::uintptr_t>(f.effectA));
    const int listedB = EffectInGameList(static_cast<std::uintptr_t>(f.effectB));
    f.effectAListed = listedA == 1;
    f.effectBListed = listedB == 1;
    char text[128];
    limit_run::BlockerText(limit_run::BlockerMask(f), text, sizeof text);
    LogLine("limit sync: what keeps the Limit object %p alive after its end: %s (flags 0x%X, +0x30 %llX, +0x50 %u, effects "
            "%llX/%llX, partner %p flags 0x%X, partner %p flags 0x%X; the game's member test reads party slots 0 and 1: slot flags 0x%X / 0x%X; effects in the effect list: +0x88 %d, +0xE0 %d "
            "(1 yes, 0 no, -1 unreadable; a set pointer alone blocks nothing))",
            reinterpret_cast<void*>(object), text, flags, static_cast<unsigned long long>(f.subObject), counter,
            static_cast<unsigned long long>(f.effectA), static_cast<unsigned long long>(f.effectB),
            reinterpret_cast<void*>(partner[0]), f.partnerFlags[0], reinterpret_cast<void*>(partner[1]), f.partnerFlags[1], f.slotFlags[0], f.slotFlags[1], listedA, listedB);
    LogLimitNodeList(object);
    // The reads of the game's destroy test (exe+0x400840 per party slot 0 and 1, then its tail). They tell apart two
    // holders: a party slot stuck away (+0x120 bit 28) and the Limit's own effects (all blockers: limit_run.hpp).
    std::uint32_t slotFlags[2] = {0, 0}, user194 = 0, global2A11400 = 0, partner194[2] = {0, 0};
    std::uintptr_t slotActor[2] = {0, 0};
    __try {
        for (int i = 0; i < 2; ++i) {
            slotActor[i] = ReadAllySlot(i);
            if (slotActor[i]) slotFlags[i] = *reinterpret_cast<const volatile std::uint32_t*>(slotActor[i] + 0x120);
        }
        for (int i = 0; i < 2; ++i)  // the fade of the +0xE0 effect returns early when any partner has +0x194 bit 0
            if (partner[i]) partner194[i] = *reinterpret_cast<const volatile std::uint32_t*>(partner[i] + 0x194);
        const std::uintptr_t user = *reinterpret_cast<const volatile std::uintptr_t*>(GameBase() + 0x2A171C8);
        if (user) user194 = *reinterpret_cast<const volatile std::uint32_t*>(user + 0x194);
        global2A11400 = *reinterpret_cast<const volatile std::uint32_t*>(GameBase() + 0x2A11400);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("limit sync: the party slots could not be read for the Limit object's blockers (fault)");
        return;
    }
    LogLine("limit sync: Limit object %p blockers, party slots: slot 0 %p flags 0x%X (%s), slot 1 %p flags 0x%X (%s); user +0x194 bit 0 %u "
            "(the game fades the +0xE0 effect only if clear), exe+0x2A11400 bit 5 %u (the fade returns early if set), partners' +0x194 bit 0 %u / %u (the fade returns early if either is set; "
            "the user clause 3E0160 & 8 is not called from here)",
            reinterpret_cast<void*>(object), reinterpret_cast<void*>(slotActor[0]), slotFlags[0],
            limit_run::MemberAway(slotFlags[0]) ? "AWAY: holds the object" : "not away", reinterpret_cast<void*>(slotActor[1]),
            slotFlags[1], limit_run::MemberAway(slotFlags[1]) ? "AWAY: holds the object" : "not away", user194 & 1u,
            (global2A11400 >> 5) & 1u, partner194[0] & 1u, partner194[1] & 1u);
}

// Logs when the game's Limit pointer is still set kStaleNoteMs after the Limit's end flag went up. The pointer alone
// does not mean a Limit runs: read the flag.
void NoteLimitPointerLeft() {
    static std::uint64_t leftSince = 0;
    static std::uint64_t lastRepeat = 0;  // the blockers are logged again every 30 s while the pointer stays
    static bool noted = false;
    std::uintptr_t object = 0;
    std::uint32_t flags = 0;
    __try {
        object = *reinterpret_cast<const volatile std::uintptr_t*>(GameBase() + kCurrentLimit);
        if (object) flags = *reinterpret_cast<const volatile std::uint32_t*>(object + kLimitObjFlags);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        object = 0;
    }
    if (limit_run::PhaseOf(object, flags) != limit_run::Phase::PointerLeft) {
        leftSince = 0;
        lastRepeat = 0;
        noted = false;
        return;
    }
    const std::uint64_t now = GetTickCount64();
    if (leftSince == 0) leftSince = now;
    if (noted && now - lastRepeat >= 30000) {
        lastRepeat = now;
        LogLine("limit sync: the game's Limit pointer %p is STILL set %llu ms after the Limit's end flag", reinterpret_cast<void*>(object),
                static_cast<unsigned long long>(now - leftSince));
        LogLimitBlockers(object);
    }
    if (limit_run::StaleNoteDue(now - leftSince, noted)) {
        noted = true;
        lastRepeat = now;
        LogLine("limit sync: the game's Limit pointer %p is still set %llu ms after the Limit's end flag (a Limit does not run "
                "now; the probe's lim= says 0)", reinterpret_cast<void*>(object), static_cast<unsigned long long>(now - leftSince));
        LogLimitBlockers(object);
    }
}

// The game sets the user's +0x126 bit 0 (unhittable) when it builds the Limit object (exe+0x3D809B) and clears it only when
// the object is destroyed (exe+0x3D8240), which can be minutes after the end flag. Past hit_storm::kStuckMs we clear the
// bit on our own Sora (user = handle at object+0xC) as that handler does; never free the object, that crashes the game.
// The game sets the bit only at the build, so one clear is enough; the partners' bits are left alone.
struct UnstickRead {
    std::uintptr_t object = 0, user = 0, own = 0;
    std::uint32_t flags = 0, dword124 = 0;
};

// Reads the Limit object, its user and our Sora; no unwinding objects here (__try).
UnstickRead ReadUnstick() {
    constexpr std::uintptr_t kListHead = ::kh2coop::offsets::kListHead;  // the same slot as kRvaOwnSora below
    UnstickRead r;
    std::uintptr_t& object = r.object;
    std::uintptr_t& user = r.user;
    std::uintptr_t& own = r.own;
    std::uint32_t& flags = r.flags;
    std::uint32_t& dword124 = r.dword124;
    __try {
        object = *reinterpret_cast<const volatile std::uintptr_t*>(GameBase() + kCurrentLimit);
        if (object) {
            flags = *reinterpret_cast<const volatile std::uint32_t*>(object + kLimitObjFlags);
            user = LimitHandleAddress(*reinterpret_cast<const volatile std::uint32_t*>(object + 0xC));
            own = *reinterpret_cast<const volatile std::uintptr_t*>(GameBase() + kListHead);
            if (user) dword124 = *reinterpret_cast<const volatile std::uint32_t*>(user + 0x124);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        object = 0;
    }
    return r;
}

bool WriteProtectDword(std::uintptr_t user, std::uint32_t value) {
    __try {
        *reinterpret_cast<volatile std::uint32_t*>(user + 0x124) = value;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

void UnstickLimitProtection() {
    static hit_storm::StuckTracker tracker;
    static unsigned acted = 0, skippedNotOurs = 0;
    static std::uintptr_t notedForeign = 0;
    const UnstickRead read = ReadUnstick();
    const std::uintptr_t object = read.object, user = read.user, own = read.own;
    const std::uint32_t flags = read.flags, dword124 = read.dword124;
    const bool ours = user != 0 && user == own;
    const bool bitSet = ours && (dword124 & hit_storm::kProtectDwordMask) != 0;
    const std::uint64_t now = GetTickCount64();
    const bool endUp = (flags & limit_run::kEndFlag) != 0;
    if (!ours && object && endUp && notedForeign != object && ++skippedNotOurs <= 5) {
        notedForeign = object;
        LogLine("limit sync: Limit object %p has ended but its user %p is not our Sora %p: its protection bit is left alone",
                reinterpret_cast<void*>(object), reinterpret_cast<void*>(user), reinterpret_cast<void*>(own));
    }
    if (hit_storm::StuckNote(tracker, ours ? object : 0, endUp, bitSet, now) != hit_storm::StuckAct::Clear) return;
    const bool ok = WriteProtectDword(user, hit_storm::ClearedProtect(dword124));
    ++acted;
    LogLine("limit sync: the Limit object %p outlived its end flag by more than %llu ms: its protection on our Sora (+0x126 bit 0, "
            "dword +0x124 %08X -> %08X) is cleared now, as the Limit's end handler would%s; the object is left alone "
            "(time %u)",
            reinterpret_cast<void*>(object), static_cast<unsigned long long>(hit_storm::kStuckMs), dword124,
            hit_storm::ClearedProtect(dword124), ok ? "" : " (WRITE FAILED)", acted);
    LogLimitBlockers(object);
}

// Announces our own Limit to the others, and repeats the "stopped" packet a few times after it ends.
bool TickOwnLimit() {
    NoteLimitPointerLeft();
    UnstickLimitProtection();
    const bool mine = OwnLimitPlaying() || FakeLimitOn();

    if (mine && !gMineLastFrame) {
        LogLine("limit sync: our Limit started: the other game sends its allies away too");
    } else if (gMineLastFrame && !mine) {
        LogLine("limit sync: our Limit's end ran (our allies come back): the other game brings its allies back too");
    }

    // Every 100 ms of wall clock, not every N frames: at low frame rates the packets would arrive about kSilenceMs apart
    // and the remote Limit would flap.
    const std::uint64_t nowMs = GetTickCount64();
    const bool due = limit_stage0::CadenceDue(nowMs, gLastEmitMs, 100);
    const room_shade::Shade shade = OwnLimitShade(mine && OwnLimitPlaying());
    const bool shaded = shade.color != gShade.color;  // told at once: friends see the room change with us
    gShade = shade;
    if (mine) {
        if (due || shaded || !gMineLastFrame) {
            EmitPacket(true);
            gLastEmitMs = nowMs;
        }
        gStopRepeats = 5;
    } else if (gStopRepeats > 0 && due) {
        EmitPacket(false);
        gLastEmitMs = nowMs;
        --gStopRepeats;
    }
    gMineLastFrame = mine;
    return mine;
}

void TrackSlotPresence(bool mine) {
    for (int slot = 0; slot < 2; ++slot) {
        const std::uintptr_t actor = ReadAllySlot(slot);
        const bool present = ActorStays(actor);
        const bool changed = present != gSlotPresent[slot];
        if (changed && (mine || gRemoteLastFrame || ProxyOurLimitActive())) {
            LogLine("limit sync: party slot %d (%s) %s (our Limit moves %d, the other's %d)", slot, ReadModelName(actor),
                present ? "is back" : "is gone", mine ? 1 : 0, gRemoteLastFrame ? 1 : 0);
        }
        gSlotPresent[slot] = present;
    }
}

// Debug command (limit <id hex>): our Sora picks that Limit as the command menu's selection does (exe+0x3B1E90:
// the request exe+0x3D7F30(menu+8, command, no target, 0), then menu+0xD = the row's +0x1C); the player's command step
// carries it out like a menu pick, with the game's own checks (battle, full MP). The menus don't always lead to the Limit
// page (it is the Drive menu's other page).
int gDebugLimitCommand = 0;
constexpr std::uintptr_t kEventObject = ::kh2coop::offsets::kEventObject;  // non-zero while an event or scene runs (dialogue_sync.cpp kEventOn)
constexpr std::uintptr_t kRvaOwnSora = ::kh2coop::offsets::kListHead, kFnCommandRow = 0x3B68B0, kFnSetRequest = 0x3D7F30,
                          kFnPlayerCommand = 0x405440;
// What the player's command step (exe+0x3A89A0) does with a menu pick, in its order: actor +0xDD8 = the command (0 when the
// pick has no +0xC bit 4 or the row's +0xC bit 9 is set), the event exe+0x3AABE0(0x1F, command), the shared command runner
// exe+0x3D6FC0(actor, menu+8) (it copies the request into the actor, checks it, and calls the class's +0x138 = exe+0x405440),
// then on success the actor's +0x124 bit 1 is cleared and exe+0x3A3740(row) tells the command history. The menu's own frame
// (exe+0x3D7F00) empties the request at its start.
constexpr std::uintptr_t kFnRunCommand = 0x3D6FC0, kFnCommandEvent = 0x3AABE0, kFnCommandHistory = 0x3A3740,
                          kFnClearRequest = 0x3D7F00;

// The game's own "may this Limit start" tests, read as its Limit page does (exe+0x3E7B30: row = exe+0x3E7800(command), file
// name = exe+0x3E80E0(row), greyed when !exe+0x3E75D0 or !exe+0x3E7E10(row)). Also FindFile exe+0x39E1E0(name, -1) == 0:
// the start then faults, as exe+0x39CC40 copies from entry+4 without a null check.
constexpr std::uintptr_t kFnLimitRow = 0x3E7800, kFnLimitFileName = 0x3E80E0, kFnLimitPageOpen = 0x3E75D0,
                          kFnLimitRowReady = 0x3E7E10, kFnFindFile = 0x39E1E0;

struct LimitFacts {
    limit_pick::PickFacts f{};
    std::uintptr_t row = 0;
    const char* name = nullptr;
};

// false = the facts could not be read (a fault): the caller lets the start run (a broken guard must not block real Limits).
bool ReadLimitFacts(std::uint32_t command, LimitFacts* out) {
    __try {
        const std::uintptr_t row = reinterpret_cast<std::uintptr_t(__fastcall*)(std::uint32_t)>(GameBase() + kFnLimitRow)(
            command & 0xFFFF);
        out->row = row;
        out->f.rowFound = row != 0;
        out->f.fileFound = true;
        out->f.pageOpen = true;
        out->f.rowReady = true;
        if (!row || !limit_pick::OpensAFile(*reinterpret_cast<const std::uint16_t*>(row + 0x2A))) return true;
        const char* name = reinterpret_cast<const char*(__fastcall*)(std::uintptr_t)>(GameBase() + kFnLimitFileName)(row);
        out->name = name;
        if (!name) return true;  // nothing to look up: the game's own code will not either
        out->f.fileFound = reinterpret_cast<std::uintptr_t(__fastcall*)(const char*, int)>(GameBase() + kFnFindFile)(name, -1) != 0;
        out->f.pageOpen = reinterpret_cast<char(__fastcall*)()>(GameBase() + kFnLimitPageOpen)() != 0;
        out->f.rowReady = reinterpret_cast<char(__fastcall*)(std::uintptr_t)>(GameBase() + kFnLimitRowReady)(row) != 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static unsigned faults = 0;
        if (faults++ < 5)
            LogLine("limit sync: the Limit start guard could not read the game's facts for command 0x%X (fault #%u): the "
                    "start runs unguarded", command, faults);
        return false;
    }
}

unsigned gLimitPickRefusals = 0;
constexpr int kLimitFileGuard = 2;  // the file and the game's row gate (limit_pick_rules.hpp)

const char* RefusalText(limit_pick::Refusal r) {
    return r == limit_pick::Refusal::FileMissing ? "its Limit file is not in the game's file list (the start would copy from a "
                                                   "NULL entry)"
           : r == limit_pick::Refusal::RowGreyed ? "the game's row gate (file loaded and idle, partners alive) says no"
                                                  : "the game's Limit page gate (battle state) says no";
}

// Right after a Revert the old form body and Keyblade still hold Drive files, and a summon start drops the Drive area
// under them. A person can't open the menu that fast, so a debug pick waits (bounded) until our old actors are gone.
// True = skip this pick (the caller asks again).
bool BenchPickWaitsForOldActors(int command, std::int32_t form) {
    constexpr std::uint64_t kPickSettleMs = 3000;
    static std::uint64_t waitSince = 0;
    const std::size_t lingering = form == 0 ? FormLookOwnLingeringFiles() : 0;
    const std::uint64_t nowTick = GetTickCount64();
    if (lingering == 0) {
        waitSince = 0;
        return false;
    }
    if (waitSince == 0) waitSince = nowTick;
    const auto verdict = kh2coop::file_release::DebugPickSettle(lingering, nowTick - waitSince, kPickSettleMs);
    static unsigned settleLogs = 0;
    if (verdict != kh2coop::file_release::PickSettle::Go && kh2coop::file_release::ShouldLogOwnLingering(++settleLogs))
        LogLine("limit sync: debug: command 0x%X waits: our old body or Keyblade still holds %u Drive file(s) %llu ms after "
                "the form change%s (#%u)", command, static_cast<unsigned>(lingering),
                static_cast<unsigned long long>(nowTick - waitSince),
                verdict == kh2coop::file_release::PickSettle::GiveUp ? ": gives up and picks anyway" : "", settleLogs);
    return verdict == kh2coop::file_release::PickSettle::Wait;
}

void RunDebugLimitPick() {
    const int command = gDebugLimitCommand;
    gDebugLimitCommand = 0;
    __try {
        const std::uintptr_t sora = *reinterpret_cast<const std::uintptr_t*>(GameBase() + kRvaOwnSora);
        // A story scene frees the field Sora while the global still points at it, so a non-null menu pointer proves nothing
        // (it can read 0xDEADBEEF and SetRequest writes through it). ProxyIsFieldPlayer tests for a live field Sora; the
        // event flag keeps picks out of a running scene.
        limit_pick::ActorFacts af{};
        af.soraNonNull = sora != 0;
        af.fieldPlayer = sora != 0 && ProxyIsFieldPlayer(sora);
        af.eventOn = *reinterpret_cast<const volatile std::uint32_t*>(GameBase() + kEventObject) != 0;
        constexpr int kActorGuard = 2;  // Sora test and event test
        const limit_pick::ActorRefusal ar = limit_pick::DecideActor(af, kActorGuard);
        if (ar != limit_pick::ActorRefusal::None) {
            static unsigned refused = 0;
            static DWORD lastSay = 0;
            ++refused;
            const DWORD now = GetTickCount();
            if (refused <= 3 || now - lastSay > 2000) {  // rate-limited: the caller retries every few seconds
                lastSay = now;
                LogLine("limit sync: debug: command 0x%X refused: %s (Sora global %p, event flag %d; refusal #%u)",
                        command,
                        ar == limit_pick::ActorRefusal::NoSora ? "no Sora of ours"
                        : ar == limit_pick::ActorRefusal::NotFieldPlayer
                            ? "the Sora global is not a live field player (freed, reused or a cutscene actor)"
                            : "an event or scene runs",
                        reinterpret_cast<void*>(sora), af.eventOn ? 1 : 0, refused);
            }
            return;
        }
        const std::uintptr_t menu = sora ? *reinterpret_cast<const std::uintptr_t*>(sora + 0xDD0) : 0;
        const std::uintptr_t row = reinterpret_cast<std::uintptr_t(__fastcall*)(int)>(GameBase() + kFnCommandRow)(command);
        if (!menu || !row) {
            LogLine("limit sync: debug: no menu or no command row 0x%X: no pick", command);
            return;
        }
        const std::uint16_t record[2] = {*reinterpret_cast<const std::uint16_t*>(row),
                                         *reinterpret_cast<const std::uint16_t*>(row + 2)};
        // Pick a Limit (type 0x51, or Limit Form's own 0x2C3) only as the menu offers one; its check (exe+0x3D88E0) is
        // skipped here for its MP rule. The game's Limit start (exe+0x3D8B40) overwrites a running Limit (exe+0x2A24CC0)
        // without ending it, and Limit Form's Limit (form +0xDE0 3) never ends on another form: the next Drive then crashes
        // (exe+0x41C690, via exe+0x3D8710 -> exe+0x3E1840).
        const bool limitType = record[1] == 0x51 || record[1] == 0x2C3;
        const std::uintptr_t runningLimit = *reinterpret_cast<const volatile std::uintptr_t*>(GameBase() + 0x2A24CC0);
        const std::int32_t form = *reinterpret_cast<const std::int32_t*>(sora + 0xDE0);
        if (limitType && runningLimit) {
            LogLine("limit sync: debug: command 0x%X is a Limit and one runs (%p): refused, as the game's menu does",
                command, reinterpret_cast<void*>(runningLimit));
            return;
        }
        if (record[1] == 0x2C3 && form != 3) {
            LogLine("limit sync: debug: command 0x%X is Limit Form's own Limit and our Sora wears form %d: refused, as "
                    "the game's menu does (only Limit Form lists it)", command, form);
            return;
        }
        // No summon (type 0x48) while ours is out (state exe+0x2A24EDC: 1 appear, 2 out, 3 leaving): the game's summon start
        // does not check, and a second start moves the files under the live summon (pure call at exe+0x3C8B0C). Refuse
        // before anything of the pick is written to the menu.
        const std::uint32_t summonState = *reinterpret_cast<const volatile std::uint32_t*>(GameBase() + 0x2A24EDC);
        if (record[1] == 0x48 && summonState != 0) {
            LogLine("limit sync: debug: command 0x%X is a summon and ours is still out (state %u): refused, as the "
                    "game's menu does", command, summonState);
            return;
        }
        // No summon while our own Limit plays (the menu has no Summon row then): the Limit's end takes the summon away, and a
        // later Dismiss crashes the summon gauge (exe+0x3B57D9). The end flag goes up before the Limit is over, so the
        // running-Limit pointer counts too.
        if (record[1] == 0x48 && (runningLimit != 0 || OwnLimitPlaying())) {
            LogLine("limit sync: debug: command 0x%X is a summon and our own Limit runs: refused, as the game's menu does"
                    "", command);
            return;
        }
        // No Limit while our summon is out in any state: the menu holds the summon's commands then, with no Limit row.
        if (limitType && summonState != 0) {
            LogLine("limit sync: debug: command 0x%X is a Limit and our summon is out (state %u): refused, as the game's menu does"
                    "", command, summonState);
            return;
        }
        // No Dismiss (0x13C) with no summon of ours (state 0): the menu has no such row then, and it crashes the game.
        // Dismiss in the appear and leaving states is left to the game.
        if ((record[1] == 0x13C || (command & 0xFFFF) == 0x13C) && summonState == 0) {
            LogLine("limit sync: debug: command 0x%X is the summon's Dismiss and no summon of ours is out (state %u): refused, as "
                    "the game's menu does", command, summonState);
            return;
        }
        // The game's summon start task waits for both friend cells to empty, so with a cell stuck leaving or an earlier task
        // alive the summon never gets an actor. The game's own menu does not check this; debug picks avoid the game bug.
        if (record[1] == 0x48) {
            summon_start::CellView c0{}, c1{};
            FriendCellViews(&c0, &c1);
            const bool taskAlive = *reinterpret_cast<const volatile std::uintptr_t*>(GameBase() + 0x2A24EF8) != 0;
            if (summon_start::DebugSummonRefused(c0, c1, taskAlive)) {
                // exe+0x2A24EF8 is assumed null whenever no summon task lives. If it lingers, every later debug summon is
                // refused, so the refusals are counted and logged.
                static unsigned refusedSummons = 0;
                ++refusedSummons;
                LogLine("limit sync: debug: command 0x%X is a summon and a friend-table cell is still leaving for good or an "
                        "earlier summon task is alive (task %d, summon state %u%s): refused (%u such refusals so "
                        "far)", command, taskAlive ? 1 : 0, summonState,
                        (taskAlive && summonState == 0) ? ", the task pointer outlives the summon: its null-when-idle assumption is wrong"
                                                        : "", refusedSummons);
                return;
            }
        }
        // No summon while another player's Limit runs in our room (our Summon is greyed then): it crashes at exe+0x1B424F.
        if (record[1] == 0x48 && LimitShareGreysOurSummon()) {
            LogLine("limit sync: debug: command 0x%X is a summon and another player's Limit runs in our room: refused, "
                    "as the game's menu does", command);
            return;
        }
        if ((record[1] == 0x48 || record[1] == 0x51) && BenchPickWaitsForOldActors(command, form)) return;
        // No summon or party Limit in a Drive Form (form +0xDE0 not 0): the menu greys both, but the Limit page still lists
        // greyed rows. The summon start drops the Drive area (exe+0x3DE715 -> drop(5000)) under the form's files (crash
        // exe+0x1D0814); the Limit start copies from a member the form sent away (fault exe+0x39CC89).
        // Form 7 is the lion of the Pride Lands, who has Simba's Limit (the game's list, exe+0x3E81A0, only leaves Donald's and Goofy's out).
        if ((record[1] == 0x48 || record[1] == 0x51) && form != 0 && !(form == 7 && record[1] == 0x51)) {
            LogLine("limit sync: debug: command 0x%X is a %s and our Sora wears form %d: refused, as the game's menu does "
                    "(it greys Summon and the party's Limits in a Drive Form)", command,
                    record[1] == 0x48 ? "summon" : "Limit", form);
            return;
        }
        // another player's Drive Form or summon holds our partner's place (or it is leaving): the menu greys the row
        if ((record[1] == 0x51 || record[1] == 0x2C3) && (command & 0xFFFF) != 0x239 &&
            !EternalSessionOurCommand(static_cast<std::uint16_t>(command)) && !ProxyOurLimitRunning()) {
            const char* why = nullptr;
            unsigned mask = 0;
            int leaving = 0;
            if (AllyPlaceBlocksLimit(&why, &mask, &leaving)) {
                LogLine("limit sync: debug: command 0x%X is a Limit and %s (places held 0x%X, leaving %d): refused, as the game's menu does",
                        command, why ? why : "?", mask, leaving);
                return;
            }
        }
        // Only a Limit the Limit page lists (page menu+0x4A8, count +0x10, rows of 0xC from +0x14, command at +2). Trinity
        // (0x1E4) is listed only while the game's conditions hold; picked unlisted it faults in the game's Limit start
        // (exe+0x3D8C61) and later summons get no stand-ins in the other game.
        if (record[1] == 0x51) {
            const std::uintptr_t page = menu + 0x4A8;
            const int count = *reinterpret_cast<const std::int32_t*>(page + 0x10);
            bool listed = false;
            for (int i = 0; i < count && i < 8 && !listed; ++i)
                listed = *reinterpret_cast<const std::uint16_t*>(page + 0x14 + static_cast<std::uintptr_t>(i) * 0xC + 2) ==
                         command;
            if (!listed) {
                LogLine("limit sync: debug: command 0x%X is a Limit the Limit page does not list now (%d rows): refused, "
                        "as the game's menu does", command, count);
                return;
            }
        }
        // The menu greys a Limit whose file is not loaded (exe+0x3E7E10), so the pick must too: the page lists greyed rows
        // and its +5 can be stale. The page gate (battle state) is not checked: effect tests pick out of battle.
        if (limitType) {
            LimitFacts lf;
            if (ReadLimitFacts(static_cast<std::uint32_t>(command), &lf)) {
                const limit_pick::Refusal r = limit_pick::Decide(lf.f, kLimitFileGuard);
                if (lf.f.rowFound && (!lf.f.pageOpen || !lf.f.rowReady || !lf.f.fileFound)) {
                    static unsigned diag = 0;
                    if (diag++ < 20)
                        LogLine("limit sync: debug: command 0x%X facts: file %s found %d, row gate %d, page gate %d",
                            command, lf.name ? lf.name : "?", lf.f.fileFound ? 1 : 0, lf.f.rowReady ? 1 : 0, lf.f.pageOpen ? 1 : 0);
                }
                if (r != limit_pick::Refusal::None) {
                    ++gLimitPickRefusals;
                    LogLine("limit sync: debug: command 0x%X refused, as the game's menu does: %s (file %s; refusal #%u)",
                        command, RefusalText(r), lf.name ? lf.name : "?", gLimitPickRefusals);
                    return;
                }
            }
        }
        reinterpret_cast<void(__fastcall*)(std::uintptr_t, int, const void*, std::uintptr_t)>(GameBase() + kFnSetRequest)(
            menu + 8, *reinterpret_cast<const std::uint16_t*>(row), nullptr, 0);
        *reinterpret_cast<volatile std::uint8_t*>(menu + 0xD) = *reinterpret_cast<const std::uint8_t*>(row + 0x1C);
        // A Limit goes through the game's own consumer of the menu request (see kFnRunCommand), or the game's Limit pointer
        // stays set for minutes; other commands are called directly. Always pass the real table row, not a copy: a summon
        // reads its MP cost at row +0x1C.
        if (limitType) {
            *reinterpret_cast<volatile std::uint8_t*>(menu + 0xC) |= 0x10;  // the pick's own flag (exe+0x3B2340 sets it)
            const std::uint16_t id = *reinterpret_cast<const std::uint16_t*>(row);
            const bool noName = (*reinterpret_cast<const std::uint32_t*>(row + 0xC) >> 9 & 1) != 0;
            *reinterpret_cast<volatile std::uint32_t*>(sora + 0xDD8) = noName ? 0 : id;
            reinterpret_cast<std::uintptr_t(__fastcall*)(int, int)>(GameBase() + kFnCommandEvent)(0x1F, id);
            const std::uintptr_t ran = reinterpret_cast<std::uintptr_t(__fastcall*)(std::uintptr_t, std::uintptr_t)>(
                GameBase() + kFnRunCommand)(sora, menu + 8);
            if (ran) {
                *reinterpret_cast<volatile std::uint32_t*>(sora + 0x124) &= ~2u;
                reinterpret_cast<void(__fastcall*)(std::uintptr_t)>(GameBase() + kFnCommandHistory)(ran);
            }
            // the menu's frame empties the request before the step reads it; ours is used up, so it goes now (a step later
            // in this frame would start the Limit a second time)
            reinterpret_cast<void(__fastcall*)(std::uintptr_t)>(GameBase() + kFnClearRequest)(menu + 8);
            LogLine("limit sync: debug: our Sora picks command 0x%X (type 0x%X) through the game's command step, as the menu "
                    "does: %s", command, record[1], ran ? "run" : "the step refused it");
        } else {
            // and carries it out as a usable pick would (exe+0x405440 reads the Limit at menu+0xA, set by the request)
            reinterpret_cast<void(__fastcall*)(std::uintptr_t, const std::uint16_t*)>(GameBase() + kFnPlayerCommand)(
                sora, reinterpret_cast<const std::uint16_t*>(row));
            LogLine("limit sync: debug: our Sora picks command 0x%X (type 0x%X) as from the command menu and carries it out",
                command, record[1]);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // the guard above should have refused a dead Sora, so a fault here is a hole in it
        LogLine("limit sync: debug: the pick of command 0x%X faulted AFTER the actor guard: a guard hole", command);
    }
}

void FrameWork() {
    if (gDebugLimitCommand) RunDebugLimitPick();
    ++gTicks;
    const bool mine = TickOwnLimit();

    const std::uint16_t room = ReadRoomId();
    if (room != gLastRoom) {
        // Loading a room rebuilds the party, so everything we did to it is void.
        gLastRoom = room;
        gAlliesAway = 0;
        gBringBackOwed = false;
        gRemoteLastFrame = false;
        gLiveRemotes = 0;
        gRecallWaiting = false;
        gSettleUntil = 0;
        gSentAlly[0] = gSentAlly[1] = 0;  // the party was rebuilt: no actor we sent away is the same one
        gSentAllyHandle[0] = gSentAllyHandle[1] = 0;
    }

    TrackSlotPresence(mine);

    // Collect the remote Limits in our room. Our allies leave, except for the partners of any of them.
    const std::uint32_t nowMs = NetLinkNowMs();
    unsigned liveNow = 0;
    bool wentQuiet = false;  // a running Limit stopped talking without announcing its end
    for (unsigned player = 0; player < kPartyPlayerCount; ++player) {
        const RemoteLimit& entry = gRemote[player];
        const bool fresh = entry.last.active != 0 && entry.last.roomId == room && nowMs - entry.stamp < kSilenceMs;
        if (fresh) {
            liveNow |= 1u << player;
        } else if (((gLiveRemotes >> player) & 1u) && entry.last.active != 0) {
            wentQuiet = true;
        }
    }
    const unsigned newcomers = liveNow & ~gLiveRemotes;
    for (unsigned player = 0; player < kPartyPlayerCount; ++player) {
        if ((newcomers >> player) & 1u) LogLine("limit sync: player %u's Limit runs in our room", player + 1);
    }
    gLiveRemotes = liveNow;
    const bool remoteNow = liveNow != 0;
    // Behind our menu the world stands still: our allies leave or come back once it closes (WorldBehindMenu); the
    // flags keep what we last acted on, so the change is acted on then.
    static bool waitedForMenu = false;
    if (WorldBehindMenu()) {
        if (remoteNow != gRemoteLastFrame && !waitedForMenu) {
            waitedForMenu = true;
            LogLine("limit sync: the other player's Limit %s while our menu is open: our allies %s when it closes",
                remoteNow ? "started" : "ended", remoteNow ? "leave" : "come back");
        }
        return;
    }
    if (waitedForMenu) {
        waitedForMenu = false;
        LogLine("limit sync: our menu closed: a remote Limit runs %d, our allies away %d", remoteNow ? 1 : 0, gAlliesAway);
    }
    if (remoteNow && gRecallWaiting) {  // a Limit right after the last one: nobody came back, nobody has to leave
        LogLine("limit sync: the other player's Limit ended for %llu frames only: our allies stay away",
            static_cast<unsigned long long>(gTicks - gRecallSince));
        gRecallWaiting = false;
    }
    if (remoteNow) SendAlliesAway(newcomers != 0);

    // Allies our Drive Form or summon sent away count too: if it ended during the remote Limit, the hold kept them out of
    // the game's bring-back and only we can bring them back before the next room.
    if (!remoteNow && gRemoteLastFrame && (gAlliesAway > 0 || gBringBackOwed)) {
        // Every remote Limit ended: our allies come back once none has run for kReleaseFrames. Until then the flag
        // stays up, so the Limit files and the companion holds (LimitSharePeerHolds) stay as they are.
        if (!gRecallWaiting) {
            gRecallWaiting = true;
            gRecallSince = gTicks;
            gRecallCause = wentQuiet ? "no word from the other game" : "its end";
        }
        const auto sceneState = *reinterpret_cast<const volatile std::uint32_t*>(GameBase() + offsets::kSceneState);
        if (ReleaseWaitsForGame(GameCalm(nullptr), sceneState)) gRecallSince = gTicks;  // counted again after it
        if (gTicks - gRecallSince < kReleaseFrames) return;
        gRecallWaiting = false;
        // The flag must drop before the allies are recalled: the companion bring-back filter consults
        // LimitSharePeerHolds and would keep a member away while the flag is still up.
        gRemoteLastFrame = false;
        RecallAllies(gRecallCause);
        return;
    }
    gRecallWaiting = false;
    gRemoteLastFrame = remoteNow;
}

}  // namespace

bool LimitStartRefused(std::uint32_t command, std::uintptr_t user, const char* who) {
    __try {
        // our own Sora's start only: a remote copy passes through the same function (its file is the other game's business)
        const std::uintptr_t own = *reinterpret_cast<const std::uintptr_t*>(GameBase() + kRvaOwnSora);
        if (user && user != own) return false;
        // Backstop for every path to the game's Limit start: refuse while another player's Drive Form or summon holds our
        // companion place (or one is leaving). Exempt: Eternal Session (Riku's Session 0x239 and its Dark Cannon), which
        // takes no companion place, and a Limit that already runs.
        if ((command & 0xFFFF) != 0x239 &&
            !EternalSessionOurCommand(static_cast<std::uint16_t>(command)) &&
            !ProxyOurLimitRunning()) {
            const char* why = nullptr;
            unsigned mask = 0;
            int leaving = 0;
            if (AllyPlaceBlocksLimit(&why, &mask, &leaving)) {
                static unsigned partnerRefusals = 0;
                ++partnerRefusals;
                static DWORD lastPartnerSay = 0;
                const DWORD nowMs = GetTickCount();
                if (nowMs - lastPartnerSay > 1000 || partnerRefusals <= 3) {
                    lastPartnerSay = nowMs;
                    LogLine("limit sync: the Limit start of command 0x%X (%s) is refused: %s (places held 0x%X, leaving %d, refusal #%u)",
                        command & 0xFFFF, who ? who : "?", why ? why : "?", mask, leaving, partnerRefusals);
                }
                return true;
            }
        }
        LimitFacts lf;
        if (!ReadLimitFacts(command, &lf)) return false;
        const limit_pick::Refusal r = limit_pick::DecideStart(lf.f.fileFound, lf.f.rowFound, kLimitFileGuard);
        if (r == limit_pick::Refusal::None) return false;
        ++gLimitPickRefusals;
        static DWORD lastSay = 0;
        const DWORD now = GetTickCount();
        if (now - lastSay > 1000 || gLimitPickRefusals <= 3) {
            lastSay = now;
            LogLine("limit sync: the Limit start of command 0x%X (%s) is refused: its file %s is not in the game's file list, "
                    "the game's start would copy from a NULL entry (refusal #%u)",
                command & 0xFFFF, who ? who : "?", lf.name ? lf.name : "?", gLimitPickRefusals);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static unsigned faults = 0;
        if (faults++ < 5) LogLine("limit sync: the Limit start guard faulted (#%u): the start runs unguarded", faults);
        return false;
    }
}


// The module does not depend on the role; a role change just discards what it knew about the other games.
void LimitShareSetRole(bool /*host*/) {
    if (!gEnabled) return;
    gTicks = 0;
    gLastEmitMs = 0;
    gCounter = 0;
    RollGeneration();
    gMineLastFrame = false;
    gStopRepeats = 0;
    for (RemoteLimit& entry : gRemote) entry = RemoteLimit{};
    gLiveRemotes = 0;
    gRemoteLastFrame = false;
    gAlliesAway = 0;
    gBringBackOwed = false;
    gSentAlly[0] = gSentAlly[1] = 0;
    gSentAllyHandle[0] = gSentAllyHandle[1] = 0;
    gRecallWaiting = false;
    gSettleUntil = 0;
    gLastRoom = 0;
    gSlotPresent[1] = true;
    gSlotPresent[0] = true;
}

void LimitShareInit(bool host) {
    gEnabled = SignatureOk(kLeave, kSigLeave, sizeof(kSigLeave), "Limit leave") &&
               SignatureOk(kBringBack, kSigBringBack, sizeof(kSigBringBack), "bring back");
    if (!gEnabled) return;
    LogLine("limit sync: on: a Limit in either game sends the allies away in both, except its partner");
    LimitPreloadInit();
    InstallHook(kFnLimitFiles, kSigLimitFiles, sizeof(kSigLimitFiles), reinterpret_cast<void*>(&LimitFilesDetour),
                 reinterpret_cast<void**>(&gOriginalLimitFiles), "Limit files (held during the other player's Limit)");
    LimitShareSetRole(host);
}

void LimitShareFrame() {
    if (!gEnabled) return;
    static int sFaultsLogged = 0;
    __try {
        FrameWork();
        LimitPreloadFrame(OwnLimitPlaying() || LimitShareAnyLimit(), gRemoteLastFrame || gLiveRemotes != 0, SummonState());
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (sFaultsLogged < 10) {
            ++sFaultsLogged;
            LogLine("limit sync: exception in frame update");
        }
    }
}

void LimitShareOnPacket(const char* buf, int n) {
    if (!gEnabled || n != static_cast<int>(sizeof(LimitPacket))) return;
    LimitPacket in;
    std::memcpy(&in, buf, sizeof(in));
    if (in.ver != kPacketVersion || in.buildId != NetLinkBuild()) return;
    const unsigned from = NetLinkReceivePlayerId();  // every player's packets are tracked separately
    if (from >= kPartyPlayerCount || from == NetLinkPlayerId()) return;
    RemoteLimit& entry = gRemote[from];
    const std::uint32_t nowMs = NetLinkNowMs();
    // If that game began a new packet generation (restart or role change), or has been silent for a while (Limit
    // packets only flow while a Limit runs), its counter starts over, so forget the old one.
    const bool startedOver = in.generation != entry.last.generation || entry.stamp == 0 || nowMs - entry.stamp > kSilenceMs;
    if (startedOver) entry.last.counter = 0;
    if (in.counter <= entry.last.counter) return;  // repeated or late packet of the same Limit
    entry.last = in;
    entry.stamp = nowMs;
}

// Test aid: our packet counter restarts, as it would in a restarted game.
void LimitShareDebugRestart() {
    if (!gEnabled) return;
    LogLine("limit sync: debug: our Limit packets start again from 1 (was %u), as in a restarted game", gCounter);
    gCounter = 0;
    RollGeneration();
}

void LimitShareDebugUse(int command) {
    if (!gEnabled) return;
    gDebugLimitCommand = command;
}

void LimitShareDebugPage(int arg) {
    constexpr std::uintptr_t kMenuOf = 0xDD0, kPage = 0x4A8, kNumbers = 0x5C0, kMp = 0x180, kMpMax = 0x184, kRecharge = 0x1C0;
    __try {
        const std::uintptr_t own = *reinterpret_cast<const std::uintptr_t*>(GameBase() + kRvaOwnSora);
        const std::uintptr_t stats = own ? *reinterpret_cast<const std::uintptr_t*>(own + kNumbers) : 0;
        if (!stats) {
            LogLine("limit page: no Sora of ours here");
            return;
        }
        auto* mp = reinterpret_cast<volatile std::int32_t*>(stats + kMp);
        if (arg & 0x10000) {
            *reinterpret_cast<volatile float*>(stats + kRecharge) = 0.0f;
            *mp = (arg & 0xFFFF) == 0xFFFF ? *reinterpret_cast<const std::int32_t*>(stats + kMpMax) : arg & 0xFFFF;
            LogLine("limit page: our MP set to %d (recharge ended)", *mp);
            return;
        }
        const std::uintptr_t menu = *reinterpret_cast<const std::uintptr_t*>(own + kMenuOf), page = menu + kPage;
        const int count = menu ? *reinterpret_cast<const std::int32_t*>(page + 0x10) : 0;
        char text[128] = {};
        int len = 0;
        for (int i = 0; i < count && i < 8; ++i) {
            const std::uintptr_t row = page + 0x14 + 0xCull * i;
            len += std::snprintf(text + len, sizeof(text) - len, " %#x/%u", *reinterpret_cast<const std::uint16_t*>(row + 2),
                                 *reinterpret_cast<const std::uint8_t*>(row + 5));
        }
        LogLine("limit page: %d row(s) (command/state):%s; MP %d", count, text, *mp);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("limit page: faulted");
    }
}

void LimitShareDebugAnnounce(int seconds) {
    if (!gEnabled) return;
    // -N: a Limit for N s, none for kFakeGapFrames frames (its "stopped" packet goes out), then a Limit for N s again
    gFakeAlone = seconds > 1000;
    if (gFakeAlone) seconds -= 1000;
    const std::uint64_t secs = static_cast<std::uint64_t>(seconds > 0 ? seconds : -seconds);
    gFakeUntil = gTicks + secs * 60;
    gFakeGapEnd = seconds < 0 ? gFakeUntil + kFakeGapFrames : 0;
    gFakeResumeUntil = seconds < 0 ? gFakeGapEnd + secs * 60 : 0;
    LogLine("limit sync: debug: announcing a Limit (partner: %s) for %d s%s", gFakeAlone ? "none" : "party slot 0", static_cast<int>(secs),
        seconds < 0 ? ", then none for a few frames and again" : "");
}

bool LimitSharePeerLimit() { return gEnabled && gRemoteLastFrame; }

bool LimitSharePeerShade(std::uint32_t* color, int* frames) {
    if (!gEnabled) return false;
    for (unsigned player = 0; player < kPartyPlayerCount; ++player) {
        const LimitPacket& pk = gRemote[player].last;
        if (!((gLiveRemotes >> player) & 1u) || !room_shade::Shade{pk.shade, pk.shadeFrames}.Dark()) continue;
        *color = pk.shade;
        *frames = pk.shadeFrames;
        return true;
    }
    return false;
}

int LimitShareUserOfPartner(int slot) {
    const std::uintptr_t actor = gEnabled && slot >= 0 && slot < 2 ? ReadAllySlot(slot) : 0;
    if (!ActorStays(actor)) return -1;
    if (gMineLastFrame) return static_cast<int>(NetLinkPlayerId());
    const std::uint32_t object = ReadObjectId(actor);
    for (unsigned player = 0; player < kPartyPlayerCount && object != 0; ++player) {
        const LimitPacket& pk = gRemote[player].last;
        if (((gLiveRemotes >> player) & 1u) && (object == pk.keep[0] || object == pk.keep[1])) return static_cast<int>(player);
    }
    return -1;
}

bool LimitSharePeerHolds(std::uint32_t objId) {
    return gEnabled && gRemoteLastFrame && objId != 0 && !BelongsToRemotePartners(objId);
}

void LimitShareBringBackHeld() {
    if (!gEnabled || gBringBackOwed) return;
    gBringBackOwed = true;
    LogLine("limit sync: the game's bring-back of our allies waits for the other player's Limit: its end brings them back");
}

bool LimitShareOwnLimitPlaying() { return gEnabled && OwnLimitPlaying(); }

bool LimitShareGreysOurSummon() {
    // gLiveRemotes: this frame's view even behind our menu (FrameWork returns before gRemoteLastFrame is set then);
    // gRemoteLastFrame stays up until our allies are recalled after the Limit's end.
    return gEnabled && (gRemoteLastFrame || gLiveRemotes != 0);
}

bool LimitShareAnyLimit() {
    if (!gEnabled) return false;
    bool any = false;
    __try {
        any = *reinterpret_cast<const std::uintptr_t*>(GameBase() + kCurrentLimit) != 0 || gRemoteLastFrame;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        any = false;
    }
    return any;
}

}  // namespace kh2coop
