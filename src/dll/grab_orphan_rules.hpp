// When is our own Sora left in a grabber's motion, and may a dying copy take a host enemy? (pure rules, no game)
// The grabber can be gone before the game lets go of our Sora: then bit 14 of +0x18C (grab motion) is already clear
// while the shared motion file pointer +0x2B8 is still set and the motion is 253. Looking only at the bit would leave
// the Sora in motion 253 with a frozen clock for several seconds, so both are checked. Setting it idle (motion 0)
// clears it.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>

#include "freed_actor_rules.hpp"
#include "packet_checks.hpp"
#include "peer_restart_rules.hpp"

namespace kh2coop::grab_orphan {

// What a grab record makes a friend's game do (the wire's record kinds).
enum OpKind : std::uint8_t {
    OP_NONE = 0,
    OP_IDLE = 1,
    OP_CAPTURE = 2,
    OP_POS = 3,
    OP_DIR = 4,
    OP_ATTACH = 5,
    OP_DETACH = 6,
    OP_MOVE_SPACE = 7,
    OP_CAMERA = 8,
    OP_SCREEN = 9,
    OP_RELEASE = 10,
    OP_CAMERA_RESET = 11,
    OP_ARENA_PLACE = 12,
    OP_HELD_PLACE = 13,
    OP_PLAYER_CALL = 14,
    OP_SCOPE = 15,
    OP_FALL_MOTION = 16,
    OP_RIDE = 17,
    OP_FLY = 18,
    OP_JUMP = 19,
    OP_TOTAL = 20,
};

// The only script calls a host may name for our own Sora: capture form (1/242) and its end (1/243), die (6/27, 6/28) and
// card (6/29, 6/30).
inline bool IsPlayerFormEntry(int table, int index) {
    if (table == 1) return index == 242 || index == 243;
    if (table == 6) return index >= 27 && index <= 30;
    return false;
}

constexpr int kMaxMotion = 1023;           // the game searches the number in the model's own list; 256 is the highest seen
constexpr int kMaxBone = 0x1FF;            // the game reads model + bone * 64 every frame, unchecked
constexpr int kAttachPlace = 0x4000;       // 0x4000..0x4009: the actor's own places (centre, floor ...), no bone
constexpr int kAttachPlaces = 10;
constexpr std::uint32_t kCaptureCard = 0x601, kCaptureDie = 0x602;  // the only bodies made for a captured player

inline float BitsToFloat(std::uint32_t bits) {
    float v = 0.0f;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
}
inline bool FloatBitsOk(std::uint32_t bits) { return packet_checks::FiniteWithin(BitsToFloat(bits), packet_checks::kMaxCoord); }

// May this record of a host act on our game? Every number the game uses as a function, index, motion or size is range
// checked: a broken host, or one that isn't our game, must not reach the rest of the script table or memory past a list.
// Numbers the call doesn't use become 0. A NaN in a place or direction is 0, as the game's own calls take it.
template <class R>
bool CleanRecord(R& r) {
    using packet_checks::IntWithin;
    float vec[4];
    std::memcpy(vec, r.vec, sizeof(vec));
    if (r.kind != OP_HELD_PLACE)  // its own gate wants to see the NaN
        for (float& v : vec)
            if (std::isnan(v)) v = 0.0f;
    std::memcpy(r.vec, vec, sizeof(vec));
    const bool vecOk = packet_checks::AllFiniteWithin(vec, 4, packet_checks::kMaxCoord);
    switch (r.kind) {
        case OP_IDLE:
        case OP_DETACH:
        case OP_RELEASE: return true;
        case OP_POS: return vecOk && IntWithin(r.argA, 0, 1);  // argA 1: trap_obj_set_pos_trans
        case OP_DIR:
        case OP_ARENA_PLACE: return vecOk;
        case OP_HELD_PLACE: return vecOk && IntWithin(r.argA, 0, 1);  // argA 1: the copy falls in its own motion
        case OP_CAPTURE: return IntWithin(r.argA, 0, kMaxMotion) && FloatBitsOk(static_cast<std::uint32_t>(r.argB));
        case OP_ATTACH:
        case OP_RIDE:
            return (IntWithin(r.argA, 0, kMaxBone) || IntWithin(r.argA, kAttachPlace, kAttachPlace + kAttachPlaces - 1)) &&
                   IntWithin(r.argB, 0, 0xFFFF);
        case OP_MOVE_SPACE: return FloatBitsOk(static_cast<std::uint32_t>(r.argA));
        case OP_CAMERA: return IntWithin(r.argB, 0, 2);
        case OP_CAMERA_RESET: return (r.argA == 223 && IntWithin(r.argB, 0, 1)) || (r.argA == 295 && r.argB == 0);
        case OP_SCREEN:
            r.rawArg &= 0xFFFFFFFFu;  // the fade time, a float
            return (r.argA == 31 || r.argA == 32) && FloatBitsOk(static_cast<std::uint32_t>(r.rawArg));
        case OP_PLAYER_CALL: {
            if (!IsPlayerFormEntry(r.argA, r.argB)) return false;
            const bool capture = r.argA == 1 && r.argB == 242;
            const int floats = r.argA != 6 ? 0 : r.argB == 28 ? 4 : r.argB == 30 ? 7 : 0;
            for (int k = 0; k < 7; ++k) {
                std::uint32_t v = r.extra[k];
                if (k >= floats && !(capture && k == 0)) v = 0;
                r.extra[k] = v;
                if (k < floats && !FloatBitsOk(v)) return false;
            }
            const std::uint32_t body = r.extra[0];
            return !capture || body == 0 || body == kCaptureCard || body == kCaptureDie;  // 0: the game's own choice
        }
        case OP_SCOPE: return (r.argA == 281 || r.argA == 283 || r.argA == 312 || r.argA == 313) && vecOk;
        case OP_FALL_MOTION: return IntWithin(r.argA, -1, kMaxMotion);
        case OP_FLY: return FloatBitsOk(static_cast<std::uint32_t>(r.argA)) && vecOk;
        case OP_JUMP: return IntWithin(r.argA, 0, kMaxMotion) && vecOk;
        default: return false;
    }
}

// Which argument of a grab or filming script call (table 1) names the copy: 0, 1 or 2; -1 for the global camera (names no
// copy); -3 when the call is not one of these.
inline int CopyArgIndex(int index) {
    // 179 trap_obj_set_fall_motion: a grab switches the fall motion off, or the held player's fall replaces the grab motion.
    // 58 trap_obj_fly: no gravity and no floor for the held player, or it drops out of a grab motion that leads below the floor.
    // 55 method_obj_jump: the bag's rider leaves the ground, or it plays the jump standing and then falls.
    // 217 trap_obj_set_pos_trans: the place Final Xemnas throws a player to. The held places bring our Sora there too, but some
    // frames later, and by then his scene camera had taken our old place for the middle of its shot: it showed the floor.
    if (index == 74 || index == 153 || index == 217 || index == 79 || index == 102 || index == 220 || index == 179 || index == 58 ||
        index == 55)
        return 0;
    if (index == 29 || index == 18) return 1;
    if (index == 157 || index == 219) return 2;
    if (index == 164) return -1;
    return -3;
}

// 18 trap_obj_attach(child, parent): a grabber sticks to the copy (OP_ATTACH: ours sticks to our Sora), or the copy
// rides the object (OP_RIDE: our Sora rides our copy of it, so its riding motions hold instead of falling).
inline OpKind AttachOp(bool childIsCopy, bool parentIsCopy) {
    if (parentIsCopy) return OP_ATTACH;
    return childIsCopy ? OP_RIDE : OP_NONE;
}

// An attached Sora is placed by what carries it: its own place is an offset from there, not a world position.
inline bool MayFollowHeldPlace(bool ourSoraAttached) { return !ourSoraAttached; }

// A grab that began with a place of its own: from there our Sora's motion carries it just as the host's copy, a few frames
// apart. Going after the copy in a fast start (Final Xemnas's throw: 1900 units in three frames) added the copy's way to ours.
constexpr std::uint64_t kPlacedLeadFrames = 12;
inline bool OwnMotionLeads(std::uint64_t placedFrame, std::uint64_t captureFrame, std::uint64_t frame) {
    return placedFrame != 0 && placedFrame == captureFrame && frame - captureFrame < kPlacedLeadFrames;
}

// How a player the host's script made fly gets its weight back at the let go. The strike that ends Final Xemnas's throw comes
// a moment before it: the game then has the player in "hit while flying", another action than the one the fly began, and goes
// back to flying after it. The player stood in the air for the rest of the fight.
enum class FlyEnd { Nothing, Idle, Drop };
inline FlyEnd EndOfFly(std::uint32_t flyAction, std::uint32_t action, bool actionFlies) {
    if (flyAction == 0) return FlyEnd::Nothing;  // no script made it fly
    if (action == flyAction) return FlyEnd::Idle;
    return actionFlies ? FlyEnd::Drop : FlyEnd::Nothing;
}

// How our Sora goes after the held copy. Near it, it plays its own part of the grab. Once it was too far away it is put there
// and from then on led along gently. Farther from the held copy than the place it was just put at, something here pushes it
// out: only then it passes through what stands there. Passing through also takes the ground away, so it must not come first:
// in Shan-Yu's clash of swords the copy slides over the ground, our Sora fell out of the grab's motion and had one push
// instead of all of them. A copy that only moves fast is no push either: in the Twilight Thorn's Reversal our Sora "landed"
// after a few frames of the dodge, and nothing kept the blows off it any more.
struct HeldFollow {
    std::uint64_t hold = 0;  // which hold this is
    bool on = false;
    std::uint64_t farFrame = 0;
    float put[3] = {};  // where it was put last
};
enum class HeldStep { Keep, Lead, Put, PutThrough };
constexpr std::uint64_t kPushedBackFrames = 3;
constexpr float kLeadShare = 0.35f;  // of the way, each frame
// `held`: where the copy is now, `distance`: how far our Sora is from there.
inline HeldStep FollowStep(HeldFollow& f, std::uint64_t hold, const float (&held)[3], float distance, float tolerance,
                           std::uint64_t frame) {
    if (f.hold != hold) f = HeldFollow{hold};
    if (distance > tolerance) {
        float gone = 0.0f;  // how far the copy went since our Sora was put there
        for (int k = 0; k < 3; ++k) gone += (held[k] - f.put[k]) * (held[k] - f.put[k]);
        const bool pushed = f.on && frame - f.farFrame <= kPushedBackFrames && distance > std::sqrt(gone) + tolerance * 0.5f;
        f.on = true;
        f.farFrame = frame;
        for (int k = 0; k < 3; ++k) f.put[k] = held[k];
        return pushed ? HeldStep::PutThrough : HeldStep::Put;
    }
    return f.on && distance > 2.0f ? HeldStep::Lead : HeldStep::Keep;
}

// While it passes through what stands there, as its copy does in the host's game: the Groundshaker, leapt over with its own
// command, pushed it up to 1060 units out of its body every frame. The bit it had comes back at the let go, or once no held
// place has come for this long.
constexpr std::uint8_t kPassBit = 0x40;  // actor +0x18C: no collision with actors and the ground
constexpr std::uint64_t kPassFramesWithoutPlace = 30;
struct PassThrough {
    std::uintptr_t sora = 0;  // 0: not passing
    std::uint32_t handle = 0;
    bool had = false;
    std::uint64_t placeFrame = 0;
};
inline void PassStart(PassThrough& p, std::uintptr_t sora, std::uint32_t handle, std::uint8_t& bits, std::uint64_t frame) {
    if (p.sora != sora || p.handle != handle) p = PassThrough{sora, handle, (bits & kPassBit) != 0, frame};
    p.placeFrame = frame;
    bits = static_cast<std::uint8_t>(bits | kPassBit);
}
inline bool PassEnds(const PassThrough& p, bool letGo, std::uint64_t frame) {
    return p.sora != 0 && (letGo || frame - p.placeFrame > kPassFramesWithoutPlace);
}
// bits: our Sora's now; another actor (a new room, a Drive Form) never had it changed.
inline void PassStop(PassThrough& p, std::uintptr_t sora, std::uint32_t handle, std::uint8_t* bits) {
    if (bits && sora == p.sora && handle == p.handle && !p.had) *bits = static_cast<std::uint8_t>(*bits & ~kPassBit);
    p = PassThrough{};
}

// A ride ends with the host's let go. That never comes from a host that is gone (silent this long), or once we host.
constexpr std::uint32_t kRideHostSilentMs = 3000;
inline bool RideEndsHere(bool weHost, std::uint32_t hostSilentMs, std::uint64_t rideFrames, std::uint64_t maxFrames) {
    return weHost || hostSilentMs >= kRideHostSilentMs || rideFrames > maxFrames;
}

// Our own Sora's fall motion while a host script has it changed.
struct FallMotion {
    bool changed = false;
    std::int32_t ours = 0, hosts = 0;
};

inline void ChangeFallMotion(FallMotion& f, std::int32_t current, std::int32_t wanted) {
    if (!f.changed || current != f.hosts) f.ours = current;
    f.changed = true;
    f.hosts = wanted;
}

// At the let go: true with the value to put back, only while the actor still carries what the host's script set (the game,
// or a new actor, may already have its own).
inline bool RestoreFallMotion(FallMotion& f, std::int32_t current, std::int32_t& out) {
    const bool restore = f.changed && current == f.hosts;
    if (restore) out = f.ours;
    f.changed = false;
    return restore;
}

// The host sends a facing record every frame of a hold: logging each one spends the room's log budget and drops the
// later grab and let go lines.
inline bool LogsEachRecord(std::uint8_t kind) { return kind != OP_DIR; }

// Does this record only undo something that may already run on us (let go, detach, camera back, scope end, white-in,
// capture end)?
inline bool EndsAHold(std::uint8_t kind, int argA, int argB) {
    switch (kind) {
        case OP_RELEASE:
        case OP_DETACH:
        case OP_CAMERA_RESET: return true;
        case OP_SCOPE: return argA == 283;                        // trap_camera_end_scope
        case OP_SCREEN: return argA == 32;                        // whitein
        case OP_PLAYER_CALL: return argA == 1 && argB == 243;     // capture end
        default: return false;
    }
}

// The reliable channel hands records over as they arrive: a lost one is resent and can come after the record that ends
// it, and nothing would end it again. All records share the host's numbering, so a start with a lower number than the
// last end of its kind is left out.
struct Endings {
    struct Mark {
        std::uint32_t seq = 0;
        std::uint64_t atMs = 0;
    };
    Mark release, detach, cameraReset, scopeEnd, whitein, captureEnd;
};

// False: an ending that came first already undid this record. An ending is noted and always runs. After the channel's
// give-up time nothing late can still arrive, so a mark stops counting (the host may number from 1 again).
inline bool TakeInOrder(Endings& e, std::uint8_t kind, int argA, int argB, std::uint32_t seq, std::uint64_t nowMs) {
    const auto note = [&](Endings::Mark& m) {
        if (seq > m.seq || nowMs - m.atMs >= reliable::kGiveUpMs) m = {seq, nowMs};
        return true;
    };
    const auto after = [&](const Endings::Mark& m) { return seq > m.seq || nowMs - m.atMs >= reliable::kGiveUpMs; };
    switch (kind) {
        case OP_RELEASE: return note(e.release);
        case OP_DETACH: return note(e.detach);
        case OP_CAMERA_RESET: return note(e.cameraReset);
        case OP_CAPTURE:
        case OP_ATTACH:
        case OP_FLY:
        case OP_JUMP:
        case OP_FALL_MOTION: return after(e.release);
        case OP_RIDE: return after(e.release) && after(e.detach);
        case OP_CAMERA: return after(e.cameraReset);
        case OP_SCOPE:
            if (argA == 283) return note(e.scopeEnd);
            return argA != 281 || after(e.scopeEnd);  // trap_camera_begin_scope
        case OP_SCREEN:
            if (argA == 32) return note(e.whitein);  // noted even when KeepWhitein then drops it
            return after(e.whitein);
        case OP_PLAYER_CALL:
            if (argA == 1 && argB == 243) return note(e.captureEnd);
            // capture (1/242), die (6/27) and card (6/29): the capture end is what takes our Sora back out
            if ((argA == 1 && argB == 242) || (argA == 6 && (argB == 27 || argB == 29))) return after(e.captureEnd);
            return true;
        default: return true;
    }
}

// The screen fade of one game. A whitein (32) fades in from white, so on a screen that is not white it flashes.
struct ScreenWhite {
    bool white = false;     // a whiteout (31) ran here and no whitein has ended it
    bool heldBack = false;  // a whiteout was kept from this screen
};

inline void Whiteout(ScreenWhite& s, bool ran) {
    if (ran) s.white = true;
    s.heldBack = !s.white;
}

// May this whitein run here? strict: only on a white screen. Otherwise also when no whiteout was kept from us (the
// game may have faded out by a way we don't see, and dropping its end would leave the screen white).
inline bool KeepWhitein(ScreenWhite& s, bool strict) {
    const bool keep = s.white || (!strict && !s.heldBack);
    if (keep) s.white = false;
    s.heldBack = false;
    return keep;
}

// The inbox while our own pause window is open: nothing may act on our frozen Sora, but a lost ending would leave it
// held. Only endings wait, the newest of each, so a repeating boss cannot fill the queue. Returns the new count.
template <class R>
int KeepForAfterWindow(R* items, int count, int cap, const R& r) {
    if (!EndsAHold(r.kind, r.argA, r.argB)) return count;
    int kept = 0;
    for (int i = 0; i < count; ++i) {
        const R& q = items[i];
        if (q.kind != r.kind || q.netId != r.netId || q.instance != r.instance || q.argA != r.argA || q.argB != r.argB)
            items[kept++] = q;
    }
    return peer_restart::InsertBySeq(items, kept, cap, r);
}

constexpr int kGrabMotionFirst = 250;  // grabber-file motions seen on our Sora: 252, 253, 254, 256
constexpr int kGrabMotionLast = 256;

// A script that makes a held player jump lets the game end its motion at the top of the jump: there the player falls in their
// own motion. A held friend is pulled along by the host's places and never gets to the top, so the host says when.
constexpr int kFallMotion = 4;
constexpr int kFallsTold = 3;  // that many places in a row

constexpr bool FallsOnItsOwn(bool grabBit, int motion) { return !grabBit && motion == kFallMotion; }

// Count one place; true once, when our Sora still plays the grabber's motion and has to fall now.
constexpr bool FallNow(int& told, bool copyFalls, bool ourGrabBit) {
    told = copyFalls ? told + 1 : 0;
    return told == kFallsTold && ourGrabBit;
}

inline bool InGrabMotionRange(int motion) { return motion >= kGrabMotionFirst && motion <= kGrabMotionLast; }

// The script that holds a copy waits until the copy's next motion starts (1/238 reads +0x184). When the grabber's motion
// is over, the game starts the fall in the air; on the ground the actor's own AI would choose, and a copy's is off. So
// after a clash with Final Xemnas that ends just as the player lands, the script and the copy would wait for each other
// for a long time. True when the grabber's file is gone and its motion hasn't moved for a quarter of a second: the
// player's own motion has to show again, and that is the one the script waits for.
struct EndedHold {
    int motion = -1;
    float clock = 0.0f;
    std::uint64_t since = 0;
};
constexpr std::uint64_t kEndedFrames = 15;
inline bool HeldMotionEnded(EndedHold& e, bool grabBit, std::uint64_t bankPtr, int motion, float clock, std::uint64_t frame) {
    if (grabBit || bankPtr != 0 || motion < kGrabMotionFirst) {
        e = {};
        return false;
    }
    if (motion != e.motion || clock != e.clock) e = {motion, clock, frame};
    return frame - e.since >= kEndedFrames;
}

enum class Verdict {
    Free,       // nothing to undo
    Stuck,      // undo it (set idle + motion 0)
    RangeOnly,  // grab-range motion but neither the grab bit nor a bank pointer: logged, not acted on (episode 3 later state)
};

// bit14 = +0x18C bit 14 (the game's grab-motion bit); bankPtr = +0x2B8; ownLimitOrReaction = our own Limit / reaction
// command is running (a bank pointer is legitimate then); attached = our Sora is attached to something right now;
// capturedAfterRelease = a newer capture than the let go (a new hold began).
inline Verdict OrphanVerdict(bool bit14, std::uint64_t bankPtr, int motion, bool ownLimitOrReaction, bool attached,
                             bool capturedAfterRelease) {
    if (capturedAfterRelease) return Verdict::Free;
    if (bit14) return Verdict::Stuck;  // the old rule: the bit is grab-only, so no guard
    if (ownLimitOrReaction || attached) return Verdict::Free;
    if (InGrabMotionRange(motion)) return bankPtr != 0 ? Verdict::Stuck : Verdict::RangeOnly;
    return Verdict::Free;
}

// KH2COOP_GRAB_ORPHAN_FIX: 1 = act on the new rule, 2 = log the new rule but act only as before (bit 14), 0 = the old
// behaviour (bit 14 only, no new log).
inline bool ShouldAct(int mode, Verdict v, bool bit14) {
    if (mode == 1) return v == Verdict::Stuck;
    return bit14 && v == Verdict::Stuck;
}

// A log line for the new rule is due when the verdict fired without the old trigger.
inline bool ShouldLogNew(int mode, Verdict v, bool bit14) { return mode != 0 && !bit14 && v != Verdict::Free; }

// The game is taking an actor away (exe+0x3B4700 sets bit 28 of +0x120, the teardown exe+0x3B45C0 swaps it for bit 19; the free
// (exe+0x3B4E80) sets bit 6 of +0x9B8; freed memory holds 0xEFACCAFE).
constexpr std::uint32_t kShutdownFlagBits = freed_actor::kDyingBits;
constexpr std::uint32_t kActorFreedBit = 0x40;
constexpr std::uint32_t kFreedFill = 0xEFACCAFE;
inline bool ActorBeingRemoved(std::uint32_t f120, std::uint32_t f9b8) {
    return (f120 & kShutdownFlagBits) != 0 || (f9b8 & kActorFreedBit) != 0 || f120 == kFreedFill || f9b8 == kFreedFill;
}

// May a free local copy take a host enemy? Not when the game is removing it: the host's enemy would stay invisible.
inline bool CopyCanBeBound(std::uint32_t f120, std::uint32_t f9b8, bool killDone) {
    return !killDone && !ActorBeingRemoved(f120, f9b8);
}

// The actor free ran on `actor` (a room built again keeps its world and room bytes): its camera links, its running scope and
// its hooks must not pass to the next actor at that address. True when a camera link or the scope went.
template <class Films, class Victims, class Ptr>
inline bool ForgetGrabber(Films& films, Victims& victims, Ptr& scopeBoss, Ptr actor) {
    if (actor == 0) return false;
    bool dropped = false;
    for (auto& f : films)
        if (f.by == actor) {
            f = {};
            dropped = true;
        }
    for (auto& v : victims)
        if (v.grabber == actor) v = {};
    if (scopeBoss == actor) {
        scopeBoss = 0;
        dropped = true;
    }
    return dropped;
}

// A camera shot a host's script handed to the friend it films. Scripts ask the game whether their shot still runs
// (trap_event_is_exec): the MCP's wall ends it only then, others wait for its end. Nothing runs in the host's game, so the answer
// comes from the friend's, whose avatar packet says whether an event runs there.
struct Shot {
    std::uint64_t startMs;  // 0 = none, or over
    bool seen;              // the friend's game has shown it
};
constexpr std::uint64_t kShotShowsWithinMs = 1000;  // the order's way there and the packet's way back
constexpr std::uint64_t kShotLimitMs = 30000;       // no script waits longer for a shot whose end never comes

// Once per frame: false = none, or it is over (and stays so until the next one).
inline bool ShotGoesOn(Shot& s, bool friendPlaysOne, std::uint64_t nowMs) {
    if (s.startMs == 0) return false;
    s.seen = s.seen || friendPlaysOne;
    const std::uint64_t age = nowMs - s.startMs;
    const bool on = s.seen ? friendPlaysOne : age < kShotShowsWithinMs;
    if (!on || age >= kShotLimitMs) s = Shot{0, false};
    return s.startMs != 0;
}

// The hold a boss's camera shot or white screen belongs to, or null. `player`: whose reaction command the boss carries out (0: none
// known). A hold lasts about a second after its player is free, so with two of them the newest counts: Axel's duel with player 2,
// begun right after player 3's Burst Frontier, was filmed on player 3's screen.
template <class Hold, int N, class Ptr>
inline Hold* HoldToFilm(Hold (&holds)[N], Ptr boss, Ptr player) {
    Hold* newest = nullptr;
    for (Hold& h : holds) {
        if (boss == 0 || h.copy == 0 || h.grabber != boss) continue;
        if (player != 0 && h.copy != player) continue;
        if (newest == nullptr || h.startFrame > newest->startFrame) newest = &h;
    }
    return newest;
}

}  // namespace kh2coop::grab_orphan
