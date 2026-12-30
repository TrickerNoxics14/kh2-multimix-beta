// Stand-in actors for a captured peer. When the remote player is held by a boss (a die, a card), the local copy
// that represents them is hidden and a second actor, built from the object the peer turned into, is shown on top
// of it. The file also notices when OUR player is captured so the outgoing pose packet can say so. There are no
// hooks here; the four functions declared in stand_in.hpp are called from other modules.

#include "stand_in.hpp"

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <initializer_list>

#include "common.hpp"
#include "party_link.hpp"
#include "spawn_sync.hpp"
#include "world_census.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

// ---- game facts: RVAs (relative to GameBase()) and structure offsets ----
constexpr std::uintptr_t kFactory = ::kh2coop::offsets::kFactory;
constexpr std::uintptr_t kRvaActorToHandle = 0x4AD240;
constexpr std::uintptr_t kRvaHandleToActor = 0x4AD270;
constexpr std::uintptr_t kListHead = ::kh2coop::offsets::kListHead;  // holds our Sora; that actor also starts the actor chain
constexpr std::uint32_t kFactoryCutsceneBit = 0x40000000;
constexpr std::uint64_t kActorArgTag = 0x52444140ull << 32;
constexpr std::uintptr_t kActorObjRow = 0x918;       // actor -> row of the object table, first u32 is the id
constexpr std::uintptr_t kActorChainNext = 0xA90;    // actor -> handle of the following actor
constexpr std::uintptr_t kActorBody = 0x640;         // actor -> body block that holds transform data
constexpr std::uintptr_t kBodyPos = 0x30;            // x, y, z, w floats
constexpr std::uintptr_t kBodySin = 0x40;
constexpr std::uintptr_t kBodyCos = 0x48;
constexpr std::uintptr_t kBodyYaw = 0x4C;
constexpr int kTrapGroup = 1;
constexpr int kTrapIdHide = 133;
constexpr int kTrapIdShow = 134;
constexpr int kTrapIdFadeIn = 20;  // trap_sysobj_fadein(actor, frames)
constexpr std::uint64_t kGraceTicks = 120;
constexpr int kChainStepLimit = 512;

using ActorFactory = std::uintptr_t(__fastcall*)(std::uint32_t, const float*, float);
using ActorToHandle = std::uint32_t(__fastcall*)(std::uintptr_t);
using HandleToActor = std::uintptr_t(__fastcall*)(std::uint32_t);
using TrapEntry = void(__fastcall*)(std::uint64_t*);

template <class T>
T ReadMem(std::uintptr_t where) {
    return *reinterpret_cast<const volatile T*>(where);
}

template <class T>
void WriteMem(std::uintptr_t where, T value) {
    *reinterpret_cast<volatile T*>(where) = value;
}

// ---- module state ----
// One stand-in per other player, by player id: with one only, a third or later player captured would keep his plain
// copy.
struct StandSlot {
    std::uintptr_t actor = 0;            // the stand-in actor built in this room
    std::uint32_t actorObj = 0;          // object id of that actor
    bool actorShown = false;             // whether we believe it is visible
    std::uintptr_t hiddenPeerCopy = 0;   // peer copy that we hid
    std::uint32_t queuedObj = 0;         // object to build at the next spawn step
    float queuedPos[4] = {0, 0, 0, 0};
    float queuedYaw = 0;
    std::uint32_t failedObj = 0;         // last object the factory refused in this room
    int motion = -1;                     // the card's or die's own motion played last (its hop, its attack)
    copy_clock::ClockState clock{};
};
struct SubstituteState {
    std::uint32_t builtCount = 0;
    std::uint32_t hideCount = 0;
    std::uint64_t ticks = 0;             // incremented once a frame (SubstituteTick)
    StandSlot slot[kPartyPlayerCount];
};
SubstituteState g_st;

// State for our own capture.
struct OwnCapture {
    bool active = false;
    bool sawChange = false;
    std::uint32_t before = 0;     // object id of our body when the capture call came
    std::uint64_t callTick = 0;   // tick of the most recent capture call
};
OwnCapture g_own;

std::uintptr_t OurPlayerActor() { return ReadMem<std::uintptr_t>(GameBase() + kListHead); }

std::uint32_t ObjectIdOf(std::uintptr_t actor) {
    std::uint32_t id = 0;
    __try {
        const std::uintptr_t row = ReadMem<std::uintptr_t>(actor + kActorObjRow);
        if (IsObjectEntry(row)) id = ReadMem<std::uint32_t>(row);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        id = 0;
    }
    return id;
}

std::uint32_t OurObjectId() {
    const std::uintptr_t a = OurPlayerActor();
    return a != 0 ? ObjectIdOf(a) : 0;
}

// Actors may be freed by the game at any time, so before touching a stored pointer we check that it is still
// on the actor chain.
bool IsLive(std::uintptr_t actor) {
    if (actor == 0) return false;
    bool found = false;
    __try {
        const auto toActor = reinterpret_cast<HandleToActor>(GameBase() + kRvaHandleToActor);
        std::uintptr_t node = ReadMem<std::uintptr_t>(GameBase() + kListHead);
        int steps = 0;
        while (steps < kChainStepLimit && node != 0) {
            if (node == actor) {
                found = true;
                break;
            }
            node = toActor(ReadMem<std::uint32_t>(node + kActorChainNext));
            ++steps;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        found = false;
    }
    return found;
}

// Returns whether the trap call went out; the game may still ignore it.
bool CallOnActor(int trapId, std::uintptr_t actor) {
    const auto trap = reinterpret_cast<TrapEntry>(ScriptCensusTrapReal(kTrapGroup, trapId));
    if (trap == nullptr) return false;
    if (!IsLive(actor)) return false;
    bool sent = false;
    __try {
        std::uint64_t argv[16] = {};
        const auto toHandle = reinterpret_cast<ActorToHandle>(GameBase() + kRvaActorToHandle);
        argv[0] = kActorArgTag | toHandle(actor);
        trap(argv);
        sent = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        sent = false;
    }
    return sent;
}
bool ShowActor(std::uintptr_t actor, bool show) { return CallOnActor(show ? kTrapIdShow : kTrapIdHide, actor); }

}  // namespace

bool StandInShowActor(std::uintptr_t actor, bool show) { return ShowActor(actor, show); }
void StandInFadeIn(std::uintptr_t actor) { CallOnActor(kTrapIdFadeIn, actor); }
bool StandInActorLive(std::uintptr_t actor) { return IsLive(actor); }

bool StandInHidesCopy(std::uintptr_t actor) {
    if (actor == 0) return false;
    for (const StandSlot& st : g_st.slot)
        if (st.hiddenPeerCopy == actor) return true;
    return false;
}

namespace {

void DropStandInActor(StandSlot& st) {
    st.actor = 0;
    st.actorObj = 0;
    st.actorShown = false;
}

void ResetForNewRoom(StandSlot& st) {
    DropStandInActor(st);
    st.hiddenPeerCopy = 0;
    st.queuedObj = 0;
    st.failedObj = 0;
}

// Nothing should stand in any more: park the stand-in actor hidden (it is reused later) and un-hide the copy.
void StandDown(StandSlot& st, int player, std::uintptr_t copy) {
    if (st.actor != 0 && st.actorShown) {
        ShowActor(st.actor, false);
        st.actorShown = false;
    }
    if (st.hiddenPeerCopy != 0) {
        const bool sameCopy = st.hiddenPeerCopy == copy;
        if (sameCopy) ShowActor(copy, true);
        LogLine("stand-in: player %d's copy shows as Sora again (%s)", player + 1,
            sameCopy ? "the peer's body is Sora's" : "copy gone");
        st.hiddenPeerCopy = 0;
    }
    st.queuedObj = 0;
}

void WatchOwnCapture(bool roomGone) {
    if (!g_own.active) return;
    if (roomGone) {
        g_own.active = false;
        LogLine("stand-in: our capture ended (room changed)");
        return;
    }
    const std::uint32_t current = OurObjectId();
    if (current == 0) return;  // our body is being swapped right now
    if (current != g_own.before) {
        g_own.sawChange = true;
        return;
    }
    if (g_own.sawChange) {
        g_own.active = false;
        LogLine("stand-in: our capture ended: our body is object %#x again", current);
        return;
    }
    if (g_st.ticks - g_own.callTick > kGraceTicks) {
        g_own.active = false;
        LogLine("stand-in: our capture ended: our body never changed (refused?)");
    }
}

// Which object should the peer's copy be replaced by? 0 means none. Only a capture into something other than the
// copy's own object counts.
std::uint32_t WantedBody(std::uintptr_t copy, const PeerPose* pose) {
    if (copy == 0 || pose == nullptr) return 0;
    if (!pose->hasActor || !pose->captured || pose->body == 0) return 0;
    const std::uint32_t ownId = ObjectIdOf(copy);
    if (ownId != 0 && pose->body != ownId) return pose->body;
    return 0;
}

enum class PlaceResult { Done, Wait, Fault };

// Either queues the build of the stand-in (when none exists) or mirrors the copy's transform onto it.
PlaceResult PlaceStandIn(StandSlot& st, int player, std::uintptr_t copy, std::uint32_t want) {
    __try {
        const std::uintptr_t from = copy + kActorBody;
        if (st.actor == 0) {
            // The build itself happens in SubstituteSpawnStep later this frame; placement begins on the next one.
            if (st.queuedObj == 0 && want != st.failedObj) {
                for (int axis = 0; axis < 3; ++axis) st.queuedPos[axis] = ReadMem<float>(from + kBodyPos + 4 * axis);
                st.queuedPos[3] = 1.0f;
                st.queuedYaw = ReadMem<float>(from + kBodyYaw);
                st.queuedObj = want;
                LogLine("stand-in: player %d is captured as object %#x: making it on their copy", player + 1, want);
            }
            return PlaceResult::Wait;
        }
        const std::uintptr_t to = st.actor + kActorBody;
        const std::uintptr_t fields[] = {kBodyPos, kBodyPos + 4, kBodyPos + 8, kBodySin, kBodyCos, kBodyYaw};
        for (const std::uintptr_t field : fields) WriteMem<float>(to + field, ReadMem<float>(from + field));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("stand-in: exception placing player %d's stand-in, forgotten", player + 1);
        ResetForNewRoom(st);
        return PlaceResult::Fault;
    }
    return PlaceResult::Done;
}

// The card hops and strikes on the other screens as on its player's.
void MoveStandIn(StandSlot& st, const PeerPose& pose) {
    __try {
        const int motion = static_cast<int>(pose.motion);
        if (pose.otherBank || !ProxyHasMotion(st.actor, motion)) return;
        ProxyFollowMotion(st.actor, motion, pose.motionTime, st.motion, st.clock);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

}  // namespace

void SubstituteOurCapture() {
    if (g_own.active) {
        g_own.callTick = g_st.ticks;
        LogLine("stand-in: a capture call on our Sora while already captured: still waiting for object %#x", g_own.before);
        return;
    }
    g_own.before = OurObjectId();
    g_own.active = g_own.before != 0;
    g_own.sawChange = false;
    g_own.callTick = g_st.ticks;
    LogLine("stand-in: a capture call on our Sora (object %#x): the other game shows our new body", g_own.before);
}

bool SubstituteWeAreCaptured() { return g_own.active; }

void SubstituteTick(bool roomGone) {
    ++g_st.ticks;
    WatchOwnCapture(roomGone);
}

void SubstituteFrame(int player, std::uintptr_t copy, const PeerPose* pose, bool roomGone) {
    if (player < 0 || player >= static_cast<int>(kPartyPlayerCount)) return;
    StandSlot& st = g_st.slot[player];

    if (roomGone) {
        if (st.actor != 0 || st.hiddenPeerCopy != 0) LogLine("stand-in: room changed, player %d's stand-in forgotten", player + 1);
        ResetForNewRoom(st);
        return;
    }

    if (st.actor != 0 && !IsLive(st.actor)) {
        LogLine("stand-in: player %d's stand-in (object %#x) is no longer in the game's actor list "
            "(a Game Over or cutscene freed it?): forgotten",
            player + 1, st.actorObj);
        DropStandInActor(st);
    }

    if (copy == 0) {
        // No copy or no fresh pose this frame (the player mid-load, a late packet): park the stand-in but keep the note
        // that we hid their copy, so it is shown again once the capture is over (forgetting it here would
        // leave a player invisible until the next room if the capture ends during the gap).
        if (st.actor != 0 && st.actorShown) {
            ShowActor(st.actor, false);
            st.actorShown = false;
        }
        st.queuedObj = 0;
        return;
    }
    if (st.hiddenPeerCopy != 0 && st.hiddenPeerCopy != copy) {  // another actor is their copy now: the old one shown again
        ShowActor(st.hiddenPeerCopy, true);                     // (ShowActor skips an actor that is gone)
        st.hiddenPeerCopy = 0;
    }

    const std::uint32_t want = WantedBody(copy, pose);
    if (want == 0) {
        if (st.hiddenPeerCopy != 0 || st.actorShown || st.queuedObj != 0) StandDown(st, player, copy);
        return;
    }

    if (st.actor != 0 && st.actorObj != want) {
        if (st.actorShown) ShowActor(st.actor, false);
        st.actor = 0;
        st.actorShown = false;
    }

    if (PlaceStandIn(st, player, copy, want) != PlaceResult::Done) return;

    if (!st.actorShown) st.actorShown = ShowActor(st.actor, true);
    MoveStandIn(st, *pose);

    if (st.hiddenPeerCopy != copy) {
        if (ShowActor(copy, false)) st.hiddenPeerCopy = copy;
        ++g_st.hideCount;
        LogLine("stand-in: player %d's copy hidden%s, object %#x shows in its place (%u times so far)", player + 1,
            st.hiddenPeerCopy == copy ? "" : " (hide failed)", st.actorObj, g_st.hideCount);
    }
}

void SubstituteSpawnStep() {
    for (unsigned player = 0; player < kPartyPlayerCount; ++player) {  // every queued one: two captured at once
        StandSlot& st = g_st.slot[player];
        if (st.queuedObj == 0) continue;
        const std::uint32_t objId = st.queuedObj;
        st.queuedObj = 0;

        if (!SpawnShareFactoryOk()) {
            st.failedObj = objId;
            LogLine("stand-in: player %u's object %#x not made: the actor factory didn't match at start", player + 1, objId);
            continue;
        }

        std::uintptr_t built = 0;
        __try {
            const auto factory = reinterpret_cast<ActorFactory>(GameBase() + kFactory);
            built = factory(objId | kFactoryCutsceneBit, st.queuedPos, st.queuedYaw);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            built = 0;
        }
        if (built == 0) {
            st.failedObj = objId;
            LogLine("stand-in: the factory made nothing for player %u's object %#x (not loaded here?): the copy stays Sora",
                player + 1, objId);
            continue;
        }

        st.actor = built;
        st.actorObj = objId;
        st.motion = -1;
        st.clock = {};
        st.actorShown = true;  // a new actor starts out visible
        ++g_st.builtCount;
        LogLine("stand-in: made player %u's object %#x as a cutscene actor at exe+0x%llX (%u made; in the game's actor list: %s)",
            player + 1, objId, static_cast<unsigned long long>(built - GameBase()), g_st.builtCount,
            IsLive(built) ? "yes" : "NO, so it stays unused");
    }
}

}  // namespace kh2coop
