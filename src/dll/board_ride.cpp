// Each game's skateboard is its own (world_sync.cpp OwnEach): the one in a room is for that game's player to hop on. A
// copy of a riding player therefore rode on nothing. It gets a board of its own here: a second actor of our board's
// object, built as a cutscene actor (factory id bit 30: no script, so nobody can hop on it) and attached to the copy's
// bone as the game attaches a ridden board to Sora. motion_mirror.cpp passes on the first motion of a ride, the only one a
// script starts; the pushes, jumps and tricks are the game's own code, so the copy and its board follow the rider's pose here.
// The board is hidden when the ride ends and reused; the game frees it with the room.

#include "board_ride.hpp"

#include <windows.h>

#include <cstring>

#include "board_ride_rules.hpp"
#include "common.hpp"
#include "dead_parent_rules.hpp"
#include "draw_number.hpp"
#include "follow.hpp"
#include "motion_mirror.hpp"
#include "offsets.hpp"
#include "party_link.hpp"
#include "spawn_sync.hpp"
#include "stand_in.hpp"
#include "world_sync.hpp"

namespace kh2coop {
namespace {

constexpr std::uint32_t kFactoryCutsceneBit = 0x40000000;
constexpr std::uintptr_t kActorObjRow = 0x918;   // actor -> row of the object table, first u32 is the id
constexpr std::uintptr_t kActorParent = 0x6A0;   // the handle of what it is attached to, 0 none
constexpr std::uintptr_t kActorMotionSet = 0x158;  // the motion controller, whose first field is the actor's own motion set
constexpr int kRideBone = 16386;                 // where the game's script attaches the board to Sora
constexpr float kMoveBlend = 4.0f;               // frames

using ActorFactory = std::uintptr_t(__fastcall*)(std::uint32_t, const float*, float);
using AttachFn = std::uintptr_t(__fastcall*)(std::uintptr_t, std::uintptr_t, int, int);
using DetachFn = void(__fastcall*)(std::uintptr_t);
using CaptureFn = int(__fastcall*)(std::uintptr_t, std::uintptr_t, int, float);
using SetLookupFn = std::uintptr_t(__fastcall*)(std::uintptr_t, int);

struct Slot {
    std::uintptr_t actor = 0;  // the board we made
    std::uintptr_t copy = 0;   // the copy it is attached to, 0 none (then it is hidden)
    std::uint32_t object = 0;
    std::uint32_t queued = 0;  // the object to make at the next spawn step
    float pos[3] = {};
    float yaw = 0.0f;
    bool failed = false;
    std::uint64_t frame = 0;  // the last frame its player was looked at
    const char* missing = nullptr;
    bool moves = false;     // the copy shows its rider's ride motion, set by us
    bool movesOff = false;  // the game didn't take one: the first motion of the ride stays
    float moveTime = 0.0f;  // the rider's motion clock when last looked at
};
Slot g_slot[kPartyPlayerCount];
std::uint64_t g_frame = 0;
std::uintptr_t g_ours = 0;    // a skateboard of our own game in this room (never one we made)
std::uintptr_t g_ridden = 0;  // the one last attached to our Sora
std::uint32_t g_boardObject = 0;
unsigned g_logs = 0;

template <class T>
T Read(std::uintptr_t a) {
    return *reinterpret_cast<const volatile T*>(a);
}

bool LiveAs(std::uintptr_t actor, std::uint32_t object) {
    if (!actor || !StandInActorLive(actor)) return false;
    __try {
        const std::uintptr_t row = Read<std::uintptr_t>(actor + kActorObjRow);
        return row && Read<std::uint32_t>(row) == object;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::uintptr_t OurSora() {
    __try {
        return Read<std::uintptr_t>(GameBase() + offsets::kListHead);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// The copy can carry a board. A scene removes the copies while their players still ride, and the pointer we are given is a
// frame old: the game updates a carried actor only after its carrier, so a board on a removed copy holds the frame for ever.
bool Carries(std::uintptr_t copy) {
    if (!StandInActorLive(copy)) return false;
    __try {
        return (Read<std::uint32_t>(copy + dead_parent::kOffFlags120) & dead_parent::kDeadBits) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool Attached(std::uintptr_t board, std::uintptr_t copy) {
    return copy && ActorAttachedParent(board) == copy;
}

bool HasClip(std::uintptr_t board, int motion) {
    const std::uintptr_t set = Read<std::uintptr_t>(board + kActorMotionSet);
    return set && motion >= 0 && reinterpret_cast<SetLookupFn>(GameBase() + offsets::kSetLookup)(set, motion) != 0;
}

// The copy on its board shows the move its rider makes, as the game plays it: captured from a board. The one we made has no
// motion set (a cutscene actor), so the room's own board lends its set to both.
void FollowMove(Slot& s, int player, std::uintptr_t copy, const PeerPose& pose) {
    if (WorldBehindMenu()) return;  // our menu holds the world: a move put on the copy there faults in the game's call
    const bool followed = s.moves;  // the first one is played even when the copy shows it: the board has its part to play
    s.moves = false;
    if (!pose.otherBank || s.movesOff || !LiveAs(g_ours, g_boardObject)) return;
    __try {
        const std::uintptr_t from = g_ours + kActorMotionSet;
        const int motion = static_cast<int>(pose.motion);
        if (!HasClip(g_ours, motion)) return;
        const bool shown = followed && Read<int>(copy + actor_field::kMotionId) == motion &&
                           Read<std::uintptr_t>(copy + actor_field::kMotionBank) == Read<std::uintptr_t>(from);
        const bool play = board_ride::PlayMove(shown, s.moveTime, pose.motionTime);
        s.moveTime = pose.motionTime;
        s.moves = true;
        if (!play) return;
        MoveEchoMute(true);  // the rider's own game showed it to everybody already
        const auto capture = reinterpret_cast<CaptureFn>(GameBase() + offsets::kCapture);
        capture(from, copy, motion, kMoveBlend);
        if (HasClip(g_ours, motion - board_ride::kBoardLess)) capture(from, s.actor, motion - board_ride::kBoardLess, kMoveBlend);
        MoveEchoMute(false);
        if (Read<int>(copy + actor_field::kMotionId) != motion) s.movesOff = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        MoveEchoMute(false);
        s.movesOff = true;
    }
    if (s.movesOff) {
        s.moves = false;
        LogLine("board ride: player %d's copy didn't take motion %u: its moves on the board stay unseen in this room", player + 1, pose.motion);
    }
}

// Off the copy and hidden. Only ever a board we made.
void Drop(Slot& s, int player) {
    __try {
        if (LiveAs(s.actor, s.object)) {
            if (Read<std::uint32_t>(s.actor + kActorParent) != 0)
                reinterpret_cast<DetachFn>(GameBase() + offsets::kDetach)(s.actor);
            StandInShowActor(s.actor, false);
            if (g_logs++ < 60) LogLine("board ride: player %d's copy no longer rides: its board is hidden", player + 1);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("board ride: exception taking player %d's board off", player + 1);
        StandInShowActor(s.actor, false);
        s.failed = true;
    }
    s.copy = 0;
    s.moves = false;
}

void Attach(Slot& s, int player, std::uintptr_t copy) {
    __try {
        if (Read<std::uint32_t>(s.actor + kActorParent) != 0)
            reinterpret_cast<DetachFn>(GameBase() + offsets::kDetach)(s.actor);
        StandInShowActor(s.actor, true);
        reinterpret_cast<AttachFn>(GameBase() + offsets::kAttach)(s.actor, copy, kRideBone, 0);
        s.copy = copy;
        const bool held = Attached(s.actor, copy);
        if (g_logs++ < 60)
            LogLine("board ride: player %d's copy rides: board %p attached to it (bone %d, draw number %#x): %s", player + 1,
                reinterpret_cast<void*>(s.actor), kRideBone, Read<std::uint16_t>(s.actor + kActorDrawNumber),
                held ? "yes" : "NO, hidden for this room");
        if (!held) {  // not tried again: a board that stays put would stand in the way
            StandInShowActor(s.actor, false);
            s.actor = 0;
            s.copy = 0;
            s.failed = true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("board ride: exception attaching player %d's board: none for them in this room", player + 1);
        StandInShowActor(s.actor, false);
        s.failed = true;
        s.actor = 0;
    }
}

}  // namespace

void BoardRideNote(std::uintptr_t board, std::uint32_t objectId) {
    for (const Slot& s : g_slot)
        if (s.actor == board) return;
    g_ours = board;
    g_boardObject = objectId;
    if (ActorAttachedParent(board) == OurSora()) g_ridden = board;
}

bool BoardRideOwn() {
    const std::uintptr_t sora = OurSora();
    return sora && LiveAs(g_ridden, g_boardObject) && ActorAttachedParent(g_ridden) == sora;
}

bool BoardRideMoves(std::uintptr_t copy) {
    for (const Slot& s : g_slot)
        if (s.moves && s.copy == copy) return true;
    return false;
}

void BoardRideTick(bool roomGone) {
    if (roomGone) {  // the room's actors are gone, ours with them: forget, never call into them
        for (Slot& s : g_slot) s = Slot{};
        g_ours = g_ridden = 0;
        return;
    }
    // A player no longer looked at (they left) keeps no board, and none is made for them.
    for (unsigned p = 0; p < kPartyPlayerCount; ++p) {
        if (g_slot[p].frame == g_frame) continue;
        g_slot[p].queued = 0;
        if (g_slot[p].copy) Drop(g_slot[p], static_cast<int>(p));
    }
    ++g_frame;
}

void BoardRideFrame(int player, std::uintptr_t copy, const PeerPose* pose) {
    if (player < 0 || player >= static_cast<int>(kPartyPlayerCount)) return;
    Slot& s = g_slot[player];
    s.frame = g_frame;
    if (s.actor && !LiveAs(s.actor, s.object)) {  // gone inside the room: not made again (never one per frame)
        if (g_logs++ < 60) LogLine("board ride: player %d's board left the actor list: none for them in this room", player + 1);
        s.actor = 0;
        s.copy = 0;
        s.failed = true;
    }
    board_ride::Seen seen{};
    seen.rides = pose && pose->rides;
    seen.copy = seen.rides && Carries(copy);
    seen.downed = pose && pose->downed;
    seen.captured = pose && pose->captured;
    if (!board_ride::Wanted(seen)) s.queued = 0;  // the ride ended before its board was made
    seen.boardHere = seen.rides && LiveAs(g_ours, g_boardObject);
    seen.factoryOk = SpawnShareFactoryOk();
    seen.makeFailed = s.failed;
    seen.made = s.actor != 0;
    // Still ours to hide once the ride is over; during one, only while it hangs on this very copy.
    seen.onCopy = seen.made && s.copy != 0 && (!board_ride::Wanted(seen) || (s.copy == copy && Attached(s.actor, copy)));

    const char* missing = board_ride::Missing(seen);
    if (missing && missing != s.missing && g_logs++ < 60)
        LogLine("board ride: player %d's copy rides without a board: %s", player + 1, missing);
    s.missing = missing;

    switch (board_ride::Decide(seen)) {
        case board_ride::Act::Make:
            s.queued = g_boardObject;
            std::memcpy(s.pos, pose->pos, sizeof(s.pos));
            s.yaw = pose->angle;
            break;
        case board_ride::Act::Attach:
            Attach(s, player, copy);
            break;
        case board_ride::Act::Drop:
            Drop(s, player);
            break;
        case board_ride::Act::Keep:
            FollowMove(s, player, copy, *pose);
            break;
        default:
            break;
    }
}

void BoardRideSpawnStep() {
    for (unsigned p = 0; p < kPartyPlayerCount; ++p) {
        Slot& s = g_slot[p];
        if (!s.queued) continue;
        const std::uint32_t object = s.queued;
        s.queued = 0;
        if (s.actor) continue;
        std::uintptr_t built = 0;
        std::uint32_t madeAs = 0;  // the id in the made actor's row, what LiveAs compares
        __try {
            const float at[4] = {s.pos[0], s.pos[1], s.pos[2], 1.0f};
            built = reinterpret_cast<ActorFactory>(GameBase() + offsets::kFactory)(object | kFactoryCutsceneBit, at, s.yaw);
            if (built) madeAs = Read<std::uint32_t>(Read<std::uintptr_t>(built + kActorObjRow));
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            madeAs = 0;
        }
        s.actor = madeAs ? built : 0;
        s.object = madeAs;
        s.failed = s.actor == 0;
        // A new actor starts out visible: hidden until a frame attaches it to the copy.
        if (s.actor && !StandInShowActor(s.actor, false))
            LogLine("board ride: player %u's new board could not be hidden", p + 1);
        if (g_logs++ < 60)
            LogLine("board ride: player %u's board (object %#x) %s (row id %#x, in the actor list: %s)", p + 1, object,
                s.actor ? "made" : "not made: the factory gave nothing usable", madeAs,
                StandInActorLive(s.actor) ? "yes" : "no");
    }
}

}  // namespace kh2coop
