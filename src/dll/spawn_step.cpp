// Spawn separation: for a short time after a room finishes loading, nudge our own Sora sideways so that
// the two (or more) players do not end up standing inside each other on the shared entry spot.
//
// Every game places its local Sora on the room's entry point. A partner's copy is solid and is moved to its
// owner's position each frame, so it pushes our character, and the push is reported back to the partner:
// the pair would drift apart on their own. Instead, for a limited number of frames after our Sora is
// controllable, we add to the game's per-frame displacement vector of the actor (the one the actor move
// routine consumes and then clears after terrain collision) until everyone is far enough away.
// Terrain stops these nudges exactly as it stops any other push. No hooks are installed here; the callers
// invoke the entry points below. The feature only acts while a partner has recently been heard from, and
// the environment variable KH2COOP_SPAWN_STEP=0 disables it.

#include "spawn_step.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>

#include "avatar_link.hpp"
#include "common.hpp"
#include "load_follow_rules.hpp"
#include "puppet.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

// Locations in the game's memory (offsets from the exe base, or from an actor).
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;     // two bytes: world, then room
constexpr std::uintptr_t kInField = ::kh2coop::offsets::kInField;     // byte, zero while a room is loading
constexpr std::uintptr_t kListHead = ::kh2coop::offsets::kListHead;   // 64-bit pointer, first entry is the player actor
constexpr std::uintptr_t kActorPosition = 0x670;        // three floats
constexpr std::uintptr_t kActorHeading = 0x640 + 0x4C;  // float, radians; forward is (sin, cos) on x,z
constexpr std::uintptr_t kActorPendingMove = 0xA48;     // three floats, movement applied this frame

// Tuning values.
constexpr float kMinGap = 110.0f;          // wanted distance between two players
constexpr float kStepCap = 12.0f;          // upper bound for the nudge added in one frame (the goal is known: no overshoot)
constexpr int kGoalFrames = 90;            // phase A (walk to our slot) gives up after this many frames
constexpr int kMaxFrames = 240;            // hard limit for a whole session
constexpr int kLateComerGrace = 15;        // frames the one already present waits before helping
constexpr int kQuietFrames = 10;           // phase B ends after this many frames with nobody too close
constexpr int kStallFrames = 5;            // a stall = less than kStallMove of movement over this many frames
constexpr float kStallMove = 0.5f;
constexpr float kArrivedRadius = 3.0f;     // goal reached within this distance
constexpr float kCoincideRadius = 20.0f;   // closer than this, the direction between players is meaningless
constexpr float kTravelCap = 400.0f;       // total distance from the entry spot a session may cause
constexpr float kMinRing = 60.0f;          // smallest slot ring radius
constexpr float kTwoPi = 6.28318530718f;
constexpr std::uint32_t kPartnerMaxAgeMs = 5000;
constexpr int kMaxLogLines = 100;
constexpr unsigned kMaxPlayers = 8;

enum class Trigger { OwnSpawn, PartnerJoined };

// Module state.
bool s_enabled = false;
bool s_prevLoading = true;
bool s_wantSpawn = false;
bool s_wantJoin = false;
std::uint64_t s_partnerSeenMs = 0;  // last frame another Sora was in our room (0: not since it loaded)
bool s_running = false;
bool s_hasGoal = false;
bool s_goalPhase = false;       // phase A (walk to our slot) is still running
bool s_stalled = false;         // terrain stopped us before the slot
std::uintptr_t s_actor = 0;
Trigger s_trigger = Trigger::OwnSpawn;
int s_framesDone = 0;
int s_quiet = 0;                // consecutive frames of phase B with nobody too close
int s_stallCount = 0;           // frames since the stall reference was taken
unsigned s_presentAtBegin = 0;  // bit per player id that was in the room when we arrived (OwnSpawn only)
float s_slotDir[2] = {0.0f, 0.0f};  // direction (x, z) toward our slot
float s_goal[2] = {0.0f, 0.0f};     // goal point (x, z)
float s_entry[2] = {0.0f, 0.0f};    // where our Sora stood when the session began
float s_stallRef[2] = {0.0f, 0.0f};
int s_logCount = 0;

template <typename T>
T Peek(std::uintptr_t address) {
    return *reinterpret_cast<const volatile T*>(address);
}

std::uint16_t CurrentRoom() {
    const std::uintptr_t at = GameBase() + kNow;
    const std::uint8_t lo = Peek<std::uint8_t>(at);
    const std::uint8_t hi = Peek<std::uint8_t>(at + 1);
    return static_cast<std::uint16_t>(lo | (hi << 8));
}

void FetchPosition(std::uintptr_t actor, float (&xyz)[3]) {
    for (int axis = 0; axis < 3; ++axis) xyz[axis] = Peek<float>(actor + kActorPosition + 4 * axis);
}

// Finds a remote player that is in our room and has a real position. When `origin` is given the closest one
// (on the x,z plane) wins; without it the first usable one is returned.
bool FindPartner(PeerPose& out, const float* origin = nullptr) {
    const std::uint16_t here = CurrentRoom();
    const unsigned count = NetLinkPlayerCount();
    bool any = false;
    float bestSq = 0.0f;
    for (unsigned slot = 0; slot < count; ++slot) {
        PeerPose cand{};
        if (!NetLinkPlayerNow(slot, cand) || !cand.hasActor) continue;
        const bool atOrigin = cand.pos[0] == 0.0f && cand.pos[1] == 0.0f && cand.pos[2] == 0.0f;
        if (atOrigin) continue;
        if (cand.world != (here & 0xFF) || cand.room != (here >> 8)) continue;
        float sq = 0.0f;
        if (origin) {
            const float ex = cand.pos[0] - origin[0];
            const float ez = cand.pos[2] - origin[2];
            sq = ex * ex + ez * ez;
        }
        if (!any || sq < bestSq) {
            out = cand;
            bestSq = sq;
            any = true;
        }
        if (!origin) break;
    }
    return any;
}

// Adds (dx, dz) to the actor's pending move for this frame, limited to kStepCap in length.
void Nudge(std::uintptr_t actor, float dx, float dz) {
    const float length = std::sqrt(dx * dx + dz * dz);
    if (length > kStepCap) {
        const float scale = kStepCap / length;
        dx *= scale;
        dz *= scale;
    }
    volatile float* pending = reinterpret_cast<volatile float*>(actor + kActorPendingMove);
    pending[0] = pending[0] + dx;
    pending[2] = pending[2] + dz;
}

// One partner in our room with a usable position.
struct Mate {
    unsigned id;
    float x, z;
};

// Collects every remote player that is in our room and has a real position (same checks as FindPartner).
unsigned GatherMates(Mate (&out)[kMaxPlayers]) {
    const std::uint16_t here = CurrentRoom();
    const unsigned count = NetLinkPlayerCount();
    unsigned n = 0;
    for (unsigned slot = 0; slot < count && slot < kMaxPlayers; ++slot) {
        PeerPose cand{};
        if (!NetLinkPlayerNow(slot, cand) || !cand.hasActor) continue;
        if (cand.pos[0] == 0.0f && cand.pos[1] == 0.0f && cand.pos[2] == 0.0f) continue;
        if (cand.world != (here & 0xFF) || cand.room != (here >> 8)) continue;
        out[n++] = Mate{slot, cand.pos[0], cand.pos[2]};
    }
    return n;
}

// Ends the session and writes the one summary line.
void Finish(const float (&me)[3]) {
    s_running = false;
    if (s_logCount++ >= kMaxLogLines) return;
    Mate mates[kMaxPlayers];
    const unsigned n = GatherMates(mates);
    float nearest = -1.0f;
    for (unsigned i = 0; i < n; ++i) {
        const float d = std::hypot(mates[i].x - me[0], mates[i].z - me[2]);
        if (nearest < 0.0f || d < nearest) nearest = d;
    }
    char nearText[32];
    if (nearest < 0.0f)
        std::snprintf(nearText, sizeof nearText, "none here");
    else
        std::snprintf(nearText, sizeof nearText, "%.0f", nearest);
    LogLine("spawn step: player %u settled at (%.0f, %.0f) goal (%.0f, %.0f) after %d frames; nearest partner %s%s",
        NetLinkPlayerId(), me[0], me[2], s_goal[0], s_goal[1], s_framesDone, nearText,
        s_stalled ? " (stopped by a wall)" : "");
}

// Phase A: walk to our slot. Returns true while still walking.
bool GoalStep(std::uintptr_t actor, const float (&me)[3]) {
    const float gx = s_goal[0] - me[0];
    const float gz = s_goal[1] - me[2];
    if (std::sqrt(gx * gx + gz * gz) < kArrivedRadius) return false;
    if (s_framesDone > kGoalFrames) return false;
    if (++s_stallCount >= kStallFrames) {
        const float moved = std::hypot(me[0] - s_stallRef[0], me[2] - s_stallRef[1]);
        s_stallRef[0] = me[0];
        s_stallRef[1] = me[2];
        s_stallCount = 0;
        if (moved < kStallMove) {
            s_stalled = true;  // terrain: keep the point we reached; another side would disagree between games
            return false;
        }
    }
    Nudge(actor, gx, gz);
    return true;
}

void RunFrame(std::uintptr_t actor) {
    s_framesDone += 1;
    float me[3];
    FetchPosition(actor, me);
    if (s_framesDone > kMaxFrames || std::hypot(me[0] - s_entry[0], me[2] - s_entry[1]) > kTravelCap) {
        Finish(me);
        return;
    }
    if (s_goalPhase) {
        if (GoalStep(actor, me)) return;
        s_goalPhase = false;
    }
    // Phase B: yield. Only partners that are not walking away from us count: those with a lower id, and (when
    // we are the one who just arrived) those already standing in the room.
    if (s_trigger == Trigger::PartnerJoined && s_framesDone <= kLateComerGrace) return;
    const unsigned myId = NetLinkPlayerId();
    Mate mates[kMaxPlayers];
    const unsigned n = GatherMates(mates);
    float sx = 0.0f, sz = 0.0f;
    bool tooClose = false;
    for (unsigned i = 0; i < n; ++i) {
        const bool yieldTo = mates[i].id < myId || ((s_presentAtBegin >> mates[i].id) & 1u) != 0;
        if (!yieldTo) continue;
        const float ax = me[0] - mates[i].x;
        const float az = me[2] - mates[i].z;
        const float dist = std::sqrt(ax * ax + az * az);
        if (dist >= kMinGap) continue;
        tooClose = true;
        if (dist < kCoincideRadius) {
            sx += s_slotDir[0];
            sz += s_slotDir[1];
        } else {
            sx += ax / dist;
            sz += az / dist;
        }
    }
    if (!tooClose) {
        if (++s_quiet >= kQuietFrames) Finish(me);
        return;
    }
    s_quiet = 0;
    const float len = std::sqrt(sx * sx + sz * sz);
    if (len < 0.001f) return;
    Nudge(actor, sx / len * kStepCap, sz / len * kStepCap);
}

void Begin(std::uintptr_t actor, Trigger trigger) {
    const float heading = Peek<float>(actor + kActorHeading);
    const unsigned myId = NetLinkPlayerId();
    // Slot ring: every game computes the same slots from its own id, the party size and its own
    // Sora's heading (all games enter a room facing the same way), so nobody has to agree on anything over
    // the network. L is the player's left, F forward; id 0 goes left, id 1 right (n = 2), the rest spread evenly.
    const unsigned n = std::max(NetLinkPlayerCount(), 2u);
    const float phi = kTwoPi * static_cast<float>(myId) / static_cast<float>(n);
    const float lx = std::cos(heading), lz = -std::sin(heading);
    const float fx = std::sin(heading), fz = std::cos(heading);
    s_slotDir[0] = lx * std::cos(phi) + fx * std::sin(phi);
    s_slotDir[1] = lz * std::cos(phi) + fz * std::sin(phi);
    const float radius = std::max(kMinGap / (2.0f * std::sin(3.14159265f / static_cast<float>(n))) + 8.0f, kMinRing);

    s_actor = actor;
    s_trigger = trigger;
    s_framesDone = 0;
    s_quiet = 0;
    s_stallCount = 0;
    s_stalled = false;
    s_running = true;

    float me[3];
    FetchPosition(actor, me);
    s_entry[0] = me[0];
    s_entry[1] = me[2];
    s_stallRef[0] = me[0];
    s_stallRef[1] = me[2];

    Mate mates[kMaxPlayers];
    const unsigned count = GatherMates(mates);
    s_presentAtBegin = 0;
    float nearest = -1.0f;
    for (unsigned i = 0; i < count; ++i) {
        if (trigger == Trigger::OwnSpawn) s_presentAtBegin |= 1u << mates[i].id;
        const float d = std::hypot(mates[i].x - me[0], mates[i].z - me[2]);
        if (nearest < 0.0f || d < nearest) nearest = d;
    }

    // A partner that walked into our room does not make us walk to a slot: only phase B (yield) runs.
    s_goalPhase = trigger == Trigger::OwnSpawn;
    if (s_goalPhase) {
        s_goal[0] = me[0] + s_slotDir[0] * radius;
        s_goal[1] = me[2] + s_slotDir[1] * radius;
        s_hasGoal = true;
    }

    if (s_logCount++ < kMaxLogLines) {
        const char* who = trigger == Trigger::OwnSpawn ? "our Sora appeared" : "the other Sora came in";
        LogLine("spawn step: %s at (%.0f, %.0f, %.0f) facing %.0f deg, id %u of %u, slot radius %.0f, %u partner(s) here, "
                "nearest %.0f",
            who, me[0], me[1], me[2], heading * 57.2957795f, myId, n, radius, count, nearest);
    }
}

}  // namespace

void EntryStepInit(bool host) {
    s_enabled = SettingInt("KH2COOP_SPAWN_STEP", 1) == 1;
    if (!s_enabled) {
        LogLine("spawn step: off (KH2COOP_SPAWN_STEP=0)");
        return;
    }
    EntryStepSetRole(host);
}

void EntryStepSetRole(bool host) {
    if (!s_enabled) return;
    EntryStepCancel();  // drop any session that belonged to the previous role
    LogLine("spawn step: on (%s side)", host ? "host" : "friend");
}

void EntryStepFrame() {
    if (!s_enabled) return;
    const bool loading = Peek<std::uint8_t>(GameBase() + kInField) == 0;
    if (loading) {
        s_running = false;
        s_wantJoin = false;
        s_partnerSeenMs = 0;
    } else if (s_prevLoading) {
        s_wantSpawn = true;
    }
    s_prevLoading = loading;

    bool present = false;
    if (!loading) {
        PeerPose other{};
        present = FindPartner(other);
    }
    const std::uint64_t now = GetTickCount64();
    if (load_follow::PartnerCameIn(present, s_partnerSeenMs, now) && !s_wantSpawn) s_wantJoin = true;
    if (present) s_partnerSeenMs = now;
}

void EntryStepCancel() {
    s_running = false;
    s_wantSpawn = false;
    s_hasGoal = false;
}

void EntryStepBeforeUpdate(std::uintptr_t actor) {
    if (!s_enabled) return;
    if (s_running && actor == s_actor) {
        RunFrame(actor);
        return;
    }
    if (s_prevLoading) return;
    if (!s_wantSpawn && !s_wantJoin) return;
    if (actor != Peek<std::uint64_t>(GameBase() + kListHead)) return;
    // During story scenes the list head belongs to a scene actor; keep the requests until our Sora is there.
    if (!ProxyIsFieldPlayer(actor)) return;

    const Trigger trigger = s_wantSpawn ? Trigger::OwnSpawn : Trigger::PartnerJoined;
    s_wantSpawn = false;
    s_wantJoin = false;
    if (NetLinkPartyAgeMs() >= kPartnerMaxAgeMs) return;  // alone in the party: nothing to separate from

    Begin(actor, trigger);
    if (s_running) RunFrame(actor);
}

}  // namespace kh2coop
