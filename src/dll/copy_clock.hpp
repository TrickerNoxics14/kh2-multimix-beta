// The clock rules for a player's copy (pure arithmetic, no game).
// The owner's motion frame (actor+0x19C) rides in every pose packet. The copy plays the owner's motion id through the
// game's SetMotion, so its own clock starts at 0 whenever it starts here: it is out of step after a room entry, a look
// change, or when the owner plays the same id twice (nothing restarts it). The clip gets a start frame only on a
// motion-id change or an id restart (a clock drop on the same id). There is no continuous seeking, and never backward:
// a backward seek re-crosses motion triggers (voice, footstep, weapon show).
// The owner's idle clock wraps 299 -> 0, so a drop from near the loop end is a wrap, not a restart.
#pragma once
#include <cmath>
#include <cstdint>

namespace kh2coop::copy_clock {

constexpr float kFramesPerMs = 0.06f;      // the clock counts game frames (60 per second)
constexpr float kAgeCapFrames = 6.0f;      // never extrapolate the owner's clock more than this past a sample
constexpr float kRestartDrop = 8.0f;       // a same-id clock drop bigger than this (frames) is a restart; must stay above kAgeCapFrames: a slow owner clock makes the next real packet lower than the extrapolated one by up to the cap
constexpr float kLoopGuardFrame = 290.0f;  // a drop from at least this frame is the clip looping (idle wraps at 299)
constexpr float kMaxStartFrame = 600.0f;   // a start frame beyond this is a wrong clock: capped
constexpr float kLoopWrapMinFrame = 80.0f; // a same-id drop from at least this frame is a clip looping; real restarts drop from <= 45
constexpr std::int32_t kIdleMotion = 0;   // the idle clip loops by itself (its wraps: 85-140, 190, 299 frames), so it never restarts

// Whether `actor` shows another player: the main copy, or one with a party peer (players 3 and up have only that).
inline bool PlayerCopy(std::uintptr_t actor, std::uintptr_t mainCopy, int partyPeer) {
    return actor != 0 && (actor == mainCopy || partyPeer >= 0);
}

constexpr std::int32_t kStanceMotion = 6;  // the fighting stance, a loop
constexpr int kMaxStanceResets = 3;        // per motion wanted: never a restart every frame
constexpr std::uint64_t kStanceResetGapMs = 100;  // so the tries are not all spent in three frames

struct StanceState {
    int resets = 0;
    std::uint64_t nextMs = 0;
};

// SetMotion(idle) on a copy leaving an attack or a run seems able to start the stance instead, and a copy is only set
// again when its owner's motion changes. True = set idle again, in the hope that a later set takes.
inline bool StanceOverIdle(bool same, std::int32_t wanted, std::int32_t playing, std::uint64_t nowMs, StanceState& s) {
    if (!same) s = StanceState{};
    if (!same || wanted != kIdleMotion || playing != kStanceMotion || s.resets >= kMaxStanceResets || nowMs < s.nextMs) return false;
    ++s.resets;
    s.nextMs = nowMs + kStanceResetGapMs;
    return true;
}

// SetMotion with a blend length B (actor+0x1A0 > 0) turns the clock (actor+0x19C) into a counter that starts at 2.0
// and runs to B (the cross-fade); only then does it become the clip frame (counter - B) + parked start (actor+0x1A4).
// The clip really begins B - 2 frames after the call, so a copy started at the owner's raw value plays ahead of the
// owner's drawn clip, and the counter-to-clip drop at the blend end can read as a restart. The sender therefore sends
// one continuous clip timeline (ClipTimeline): negative while the cross-fade runs, the raw clip frame otherwise.
constexpr float kBlendCounterStart = 2.0f;  // SetMotion starts the counter here (3C8A40)
constexpr float kMaxBlend = 32.0f;          // longest cross-fade accepted from the game / the wire; also the lowest timeline value
constexpr float kMinBlendLead = 0.5f;       // a clip that begins in less than this many frames is started at once, no cross-fade

inline bool Sane(float v) { return std::isfinite(v) && v >= -kMaxBlend; }

// The sender's value: clock = actor+0x19C, blend = +0x1A0, parked = +0x1A4. Anything odd (NaN, no blend, blend out of range, a
// clock already past the blend = a clip frame) stays the raw clock, which is today's wire value.
inline float ClipTimeline(float clock, float blend, float parked) {
    if (!std::isfinite(clock) || !std::isfinite(blend) || !std::isfinite(parked)) return clock;
    if (blend <= 0.0f || blend > kMaxBlend || parked < 0.0f || parked > 600.0f) return clock;
    if (clock >= blend) return clock;
    return clock - blend + parked;
}

// The receiver: the owner's clip starts in -expected frames (expected < 0): the copy's SetMotion cross-fade is 2 - expected, so its
// counter reaches the blend length (and the clip frame 0) just then. 0 = no cross-fade (start at the frame as before).
inline float ReceiverBlend(float expected) {
    if (!std::isfinite(expected) || expected > -kMinBlendLead || expected < -kMaxBlend + kBlendCounterStart) return 0.0f;
    return kBlendCounterStart - expected;
}

// The copy's own actor+0x1A0: above 0 its clock is a counter, not a clip frame (no seek / ahead / first-read comparison then).
inline bool MidBlend(float copyBlend) { return std::isfinite(copyBlend) && copyBlend > 0.0f; }

inline float Capped(float since) { return since < 0.0f ? 0.0f : (since * kFramesPerMs > kAgeCapFrames ? kAgeCapFrames : since * kFramesPerMs); }

// The owner's clock at the playback target, from the two raw samples around it. sinceOlder = target - older sample's
// time, span = newer - older sample's time (ms). 0 on a bad value.
inline float ExpectedMotionTime(std::uint32_t olderMotion, float olderTime, std::uint32_t newerMotion, float newerTime,
                                int sinceOlderMs, int spanMs) {
    if (!Sane(olderTime) || !Sane(newerTime)) return 0.0f;
    if (spanMs <= 0 || sinceOlderMs <= 0) return olderTime;
    if (olderMotion == newerMotion && newerTime >= olderTime - 1.0f) {
        const float t = sinceOlderMs >= spanMs ? 1.0f : static_cast<float>(sinceOlderMs) / static_cast<float>(spanMs);
        return olderTime + (newerTime - olderTime) * t;
    }
    // another clip (or the same one restarted) begins after the older sample: the target is still in the older one
    return olderTime + Capped(static_cast<float>(sinceOlderMs));
}

// The party path: the latest packet's clock plus the time since it arrived.
inline float AgedTime(float time, int ageMs) {
    if (!Sane(time)) return 0.0f;
    return time + Capped(static_cast<float>(ageMs));
}

// Diagnostic only, never acts: frames a young clip of the copy runs ahead of the owner's expected frame, when that is
// in the band [kAheadMin, kAheadMax] (a bigger gap is a wrap window or another clip phase). 0 = not ahead / not
// reportable. Nothing seeks backward on this: a backward SetMotion re-fires footstep and voice triggers.
constexpr float kAheadMin = 4.0f;
constexpr float kAheadMax = 12.0f;
constexpr float kAheadYoungFrame = 60.0f;
inline float AheadBy(float copyFrame, float expected, std::int32_t motion) {
    if (motion == kIdleMotion || !Sane(copyFrame) || copyFrame < 0.0f || !Sane(expected) || copyFrame > kAheadYoungFrame) return 0.0f;
    const float d = copyFrame - expected;
    return (d >= kAheadMin && d <= kAheadMax) ? d : 0.0f;
}

inline float StartFrame(float expected) {
    if (!Sane(expected) || expected < 0.0f) return 0.0f;  // a negative timeline = the clip has not begun: frame 0 after the cross-fade
    return expected > kMaxStartFrame ? kMaxStartFrame : expected;
}

// A clip that starts at a later frame, or jumps ahead, never reaches the moments before it, and the lights they start (a Drive's
// glow at frame 0) would show in the owner's game only. The moments are the clip's one-shot list: its light (exe+0x40DD70's kind
// 1) and the Keyblade's flash (0x1D). `from` = the frame the copy had reached, -1 for a clip that begins.
constexpr float kLightsBack = 45.0f;       // an older one has had its time
constexpr bool SkippedLight(unsigned kind, float frame, float from, float to) {
    return (kind == 0x01 || kind == 0x1D) && frame > from && frame <= to && frame >= to - kLightsBack;
}

enum class Act { None, Start, Restart, Wrap };

// What the copy last played and the clock it was expected at.
struct ClockState {
    std::int32_t motion = -1;
    float lastExpected = 0.0f;
    // SeekDue: catch-up bookkeeping, all reset together with the state at a gate refusal
    float lastCopyFrame = -1.0f;      // the copy's own clock at the previous evaluation
    std::uint64_t nextSeekMs = 0;     // no seek before this tick (cooldown / back-off)
    std::uint32_t seekFail = 0;       // consecutive seeks that did not take
    std::uint8_t lagCount = 0;        // consecutive evaluations over the threshold
    bool verifyPending = false;       // the next evaluation checks that the last seek took
    // OneShotEnded: the post-wrap watch
    float wrapWatchFrame = -1.0f;     // the copy's clip frame at the previous evaluation
    std::uint8_t wrapStuck = 0;       // consecutive evaluations with that frame unchanged
    // ClipHeld: the frame the copy stands on, since when, and the owner's clock then
    float heldFrame = -1.0f;
    float heldExpected = 0.0f;
    std::uint64_t heldSinceMs = 0;
    float shortEnd = 0.0f;            // the frame the copy's clip ends on, before its owner's does (0 = not seen)
    std::uint8_t heldPlays = 0;       // how often ClipHeld had the clip played again
    float standFrame = -1.0f;         // OwnerLies: the frame the owner's clock stands on, and since when
    std::uint64_t standSinceMs = 0;
    // The evaluation clock of this copy and the short lowered dead-band after a gap
    std::uint64_t aheadSinceMs = 0;   // since when the copy has been far ahead of a young owner clip (0 = not)
    std::uint64_t lastEvalMs = 0;     // the previous evaluation (0 = none since the clip began: the first one is no gap)
    std::uint64_t creditUntilMs = 0;  // a gap was seen: SeekDue may use the lowered limit until this tick
    float creditFrames = 0.0f;        // the frames the gaps of the open credit can explain (gap ms * 0.06, summed)
    float gapEmaMs = 0.0f;            // this copy's normal gap between two evaluations (an average of the gaps that were no stall)
    std::uint8_t gapSamples = 0;      // gaps that fed the average (a credit opens only after kGapSeed of them)
    float loopLen = 0.0f;             // the clip's loop length learned from a wrap (0 = unknown)
    float verifyMinLag = 0.0f;        // the limit the last seek is verified against
    bool lastGoStall = false;         // the last Go used the stall credit's lowered limit (read by the caller for its counter)
    // The lag-growth path. lagMin = the smallest lag seen since this clip began (floored at -1: a hit-stop lead or a wrap
    // window must not poison it); lag - lagMin = the frames the copy has lost since then, whatever the evaluation gaps were.
    float lagMin = 1.0e9f;            // 1e9 = no evaluation yet
    bool lastGoDrift = false;         // the last Go used the lowered limit because of lost frames (not a credit)
};

// A new clip (or a restart of the same id) begins: the catch-up bookkeeping belongs to the old clip. nextSeekMs stays (cooldown).
inline void ResetClip(ClockState& s) {
    s.lagCount = 0;
    s.verifyPending = false;
    s.lastCopyFrame = -1.0f;
    s.seekFail = 0;
    s.wrapWatchFrame = -1.0f;
    s.wrapStuck = 0;
    s.heldFrame = -1.0f;
    s.shortEnd = 0.0f;
    s.heldPlays = 0;
    s.standFrame = -1.0f;
    s.aheadSinceMs = 0;
    s.lastEvalMs = 0;      // a new clip begins at the owner's frame: a lag of the old clip, and the time since the last
    s.creditUntilMs = 0;   // evaluation of the old one (idle seconds, a gate), say nothing about this clip
    s.creditFrames = 0.0f;
    s.loopLen = 0.0f;
    s.lagMin = 1.0e9f;     // the lag-growth floor belongs to the clip
}

// Called once per frame per copy with the motion it shows and the owner's expected clock. Start = a new motion id begins
// (play it at StartFrame); Restart = the same id begins again (the clock dropped); None = leave the clip alone.
inline Act Decide(ClockState& s, std::int32_t motion, float expected) {
    if (motion != s.motion) {
        s.motion = motion;
        s.lastExpected = Sane(expected) ? expected : 0.0f;
        ResetClip(s);
        return Act::Start;
    }
    if (!Sane(expected)) return Act::None;
    const bool dropped = expected + kRestartDrop < s.lastExpected && s.lastExpected < kLoopGuardFrame;
    s.lastExpected = expected;
    if (dropped) ResetClip(s);
    return dropped ? Act::Restart : Act::None;
}

// The same decision, but a same-id clock drop that is a loop wrap is left to the copy's own clip.
// Most same-id drops are loop wraps (idle wraps at 85 to 299 frames); real same-id restarts drop from about 45 frames
// or less. Act::Wrap = the clock dropped like a loop wrap: the caller counts it and does nothing.
inline Act DecideLoopAware(ClockState& s, std::int32_t motion, float expected) {
    if (motion != s.motion) {
        s.motion = motion;
        s.lastExpected = Sane(expected) ? expected : 0.0f;
        ResetClip(s);
        return Act::Start;
    }
    if (!Sane(expected)) return Act::None;
    const bool dropped = expected + kRestartDrop < s.lastExpected;
    const bool wrap = dropped && (motion == kIdleMotion || s.lastExpected >= kLoopWrapMinFrame);
    const float before = s.lastExpected;
    s.lastExpected = expected;
    if (!dropped) return Act::None;
    if (wrap && motion != kIdleMotion) s.loopLen = before;  // the clip loops at about this frame (the seek's wrap veto)
    if (!wrap) ResetClip(s);
    return wrap ? Act::Wrap : Act::Restart;
}

enum class Gate { Ok, OwnPlayer, OtherBody, OtherBank, NoMotion, Held, Mirror, KnockedDown, FormPending };

// May the clock of this copy be touched? Only when nothing else owns its motion. The own player is never touched.
inline Gate GateReason(bool sameBody, bool otherBank, bool noMotion, bool scriptHeld, bool mirrorKeeps, bool knockedDown,
                       bool formPending, bool ownPlayer) {
    if (ownPlayer) return Gate::OwnPlayer;
    if (!sameBody) return Gate::OtherBody;
    if (otherBank) return Gate::OtherBank;
    if (noMotion) return Gate::NoMotion;
    if (scriptHeld) return Gate::Held;
    if (mirrorKeeps) return Gate::Mirror;
    if (knockedDown) return Gate::KnockedDown;
    if (formPending) return Gate::FormPending;
    return Gate::Ok;
}

// ---- in-loop catch-up ----
// A hold of the viewer's game (form look / Drive / layout) stops the update of every party copy for 47-250 ms, and the
// clip clock (actor+0x19C) is a frame counter that only the update advances. The owner's clock keeps running, the id does
// not change and the clock does not drop, so without this each hold adds a permanent lag to a same-id loop.
// SeekDue asks for one forward SetMotion on the same id at the owner's frame. Forward only, 8..90 frames, two evaluations
// in a row, only while the copy's clock is advancing, cooled down, and every seek is checked on the next evaluation.
struct SeekCfg {
    float minLag = 8.0f;              // below this the copy stays (the capped-age path and the playback path differ by up to ~6)
    float maxLag = 90.0f;             // beyond this: counted as far, never seeked (a wrap window or a different clip phase)
    std::uint8_t confirm = 2;
    std::uint64_t cooldownMs = 500;
    std::uint64_t backoffMs = 2000;   // after a seek that did not take; doubles per failure
    std::uint64_t backoffMaxMs = 8000;
    // A hold of the viewer's game leaves the copy 3-7 frames behind for the rest of the clip, under the dead-band above.
    // After a gap between two evaluations of that copy the limit is stallMinLag for stallCreditMs. The drift rule covers
    // what that credit cannot see: lags of 3, slips made of gaps under 40 ms, or a slow drift.
    bool drift = true;                // KH2COOP_COPY_SEEK_DRIFT (0 = off: today's rules)
    float driftMinLag = 3.0f;         // KH2COOP_COPY_SEEK_DRIFT_MIN (clamped to 3 or more)
    float driftRise = 2.5f;           // the lag must have GROWN by this much since the lowest lag of the clip: a lag that was always there is not a loss
    std::uint64_t driftCooldownMs = 1000;  // between two lag-growth seeks (footstep/voice triggers re-fire on every seek)
    bool stall = true;                // KH2COOP_COPY_SEEK_STALL (0 = off: today's rule)
    float stallMinLag = 4.0f;         // KH2COOP_COPY_SEEK_STALL_MIN (clamped to 3 or more): the baseline lag is 1-2 (only 2.4 % of quiet pairs are 4+)
    std::uint64_t stallCreditMs = 1500;
    unsigned stallGapMs = 40;         // a gap counts from this long, and from stallGapRel times the copy's normal gap (a low frame rate has long gaps)
    float stallGapRel = 2.5f;
    float stallSlack = 3.0f;          // a lowered-limit seek needs lag <= the frames the gaps explain + this
};
enum class Seek { None, Go, Far };

constexpr std::uint8_t kGapSeed = 8;           // normal gaps needed before a gap can open a credit
constexpr unsigned kGapSeedMaxMs = 100;        // while seeding, a longer gap is not part of the average

// Call on every evaluation of a same-id clip, before any idle / mid-blend / switch return (a skipped evaluation would
// look like a gap). The first call after ResetClip only records the time. True = this gap opened (or extended) a stall
// credit.
inline bool NoteEvaluation(ClockState& s, std::uint64_t nowMs, const SeekCfg& cfg = SeekCfg{}) {
    bool opened = false;
    if (s.lastEvalMs != 0 && nowMs >= s.lastEvalMs) {
        const float gap = static_cast<float>(nowMs - s.lastEvalMs);
        float limit = static_cast<float>(cfg.stallGapMs);
        const float rel = cfg.stallGapRel * s.gapEmaMs;
        if (rel > limit) limit = rel;
        const bool seeded = s.gapSamples >= kGapSeed;
        if (cfg.stall && seeded && gap >= limit) {
            if (nowMs >= s.creditUntilMs) s.creditFrames = 0.0f;
            s.creditFrames += gap * kFramesPerMs;
            s.creditUntilMs = nowMs + cfg.stallCreditMs;
            opened = true;
        } else if (seeded ? gap < limit : gap <= static_cast<float>(kGapSeedMaxMs)) {
            const float w = s.gapSamples < kGapSeed ? 1.0f / static_cast<float>(s.gapSamples + 1) : 0.125f;
            s.gapEmaMs += (gap - s.gapEmaMs) * w;
            if (s.gapSamples < 255) ++s.gapSamples;
        }
    }
    s.lastEvalMs = nowMs;
    return opened;
}

// copyFrame = the copy's own clock now (and its clip id must already equal `motion`: the caller checks +0x180). expected = the
// owner's clock. On Go, `target` = the frame to SetMotion at.
inline Seek SeekDue(ClockState& s, std::int32_t motion, float copyFrame, float expected, std::uint64_t nowMs, float& target,
                    const SeekCfg& cfg = SeekCfg{}) {
    target = 0.0f;
    if (motion == kIdleMotion || !Sane(copyFrame) || copyFrame < 0.0f || !Sane(expected)) {
        s.lagCount = 0;
        return Seek::None;
    }
    const bool advancing = s.lastCopyFrame < 0.0f || copyFrame != s.lastCopyFrame;  // first sight: unknown, a stuck clip is caught on the next one
    s.lastCopyFrame = copyFrame;
    const float lag = expected - copyFrame;
    const bool stallOpen = cfg.stall && nowMs < s.creditUntilMs && cfg.stallMinLag < cfg.minLag;
    // The lowest lag this clip has had (floored at -1: a lead or a wrap window says nothing about lost frames); the lag has
    // grown by lag - lagMin since then. A lag there from the first evaluation (a start offset) has no growth: left alone.
    const float lagFloor = lag < -1.0f ? -1.0f : lag;
    if (lagFloor < s.lagMin) s.lagMin = lagFloor;
    const bool drifted = cfg.drift && cfg.driftMinLag < cfg.minLag && lag - s.lagMin >= cfg.driftRise;
    float effMin = stallOpen ? cfg.stallMinLag : cfg.minLag;
    if (drifted && cfg.driftMinLag < effMin) effMin = cfg.driftMinLag;
    if (s.shortEnd > 0.0f && expected > s.shortEnd) {  // ClipHeld: the copy's clip has no frame to seek to
        s.verifyPending = false;
        s.lagCount = 0;
        return Seek::None;
    }
    if (s.verifyPending) {  // the previous evaluation seeked: did the copy land near the owner's clock?
        s.verifyPending = false;
        if (std::fabs(lag) <= s.verifyMinLag) {
            s.seekFail = 0;
        } else {
            ++s.seekFail;
            std::uint64_t back = cfg.backoffMs;
            for (std::uint32_t i = 1; i < s.seekFail && back < cfg.backoffMaxMs; ++i) back *= 2;
            if (back > cfg.backoffMaxMs) back = cfg.backoffMaxMs;
            if (nowMs + back > s.nextSeekMs) s.nextSeekMs = nowMs + back;
        }
        s.lagCount = 0;
        return Seek::None;
    }
    if (nowMs < s.nextSeekMs) {
        s.lagCount = 0;
        return Seek::None;
    }
    if (lag < effMin) {  // in step, ahead, or a wrap window (negative): leave it
        s.lagCount = 0;
        return Seek::None;
    }
    if (s.loopLen > 0.0f && lag > s.loopLen * 0.5f) {  // more than half a known loop = a wrap window (a copy just ahead across the seam)
        s.lagCount = 0;
        return Seek::None;
    }
    const bool lowered = lag < cfg.minLag;  // only the lowered limit lets this one through
    const bool viaStall = stallOpen && lag >= cfg.stallMinLag && lag <= s.creditFrames + cfg.stallSlack;
    const bool viaDrift = drifted && lag >= cfg.driftMinLag;
    if (lowered && !viaStall && !viaDrift) {  // more than the gaps (or the lost frames) can explain: not a hold's doing, leave it
        s.lagCount = 0;
        return Seek::None;
    }
    if (!advancing) {  // a clip stuck at its end keeps its frame: a SetMotion every 500 ms would only flicker
        s.lagCount = 0;
        return Seek::None;
    }
    if (lag > cfg.maxLag) {
        s.lagCount = 0;
        s.nextSeekMs = nowMs + cfg.cooldownMs;  // counted once per cooldown
        return Seek::Far;
    }
    if (++s.lagCount < cfg.confirm) return Seek::None;
    s.lagCount = 0;
    s.verifyPending = true;
    s.verifyMinLag = lowered ? effMin : cfg.minLag;
    s.lastGoStall = lowered && viaStall;
    s.lastGoDrift = lowered && !viaStall;
    if (lowered) {  // one seek per credit
        s.creditUntilMs = 0;
        s.creditFrames = 0.0f;
    }
    s.nextSeekMs = nowMs + (s.lastGoDrift && cfg.driftCooldownMs > cfg.cooldownMs ? cfg.driftCooldownMs : cfg.cooldownMs);
    target = StartFrame(expected);
    return Seek::Go;
}

// ---- a one-shot replayed by the owner under the same id ----
// Motion 154 of the dual-wield Roxas look is a ~120-frame one-shot. When the owner plays it again the same-id clock drop
// reads as a loop wrap (DecideLoopAware: a drop from >= 80 is the clip looping by itself), and at the drop the copy is
// still advancing, so nothing can tell the two apart then. The copy then runs to the end and stays on the last frame while
// the owner replays, and nothing else re-evaluates (no more drop; SeekDue returns early on a negative lag). So the
// decision is made after the wrap, by a watch on the copy's own clip frame. A loop keeps advancing and idle is excluded;
// a clip held at its end together with the owner has no gap.
constexpr float kOneShotGap = kRestartDrop;           // the copy must be this many frames AHEAD of the owner's clock to count as stuck at an end
constexpr std::uint8_t kOneShotConfirm = 2;           // evaluations in a row with the copy's frame unchanged
constexpr std::uint64_t kOneShotCooldownMs = 500;     // after a restart nothing acts again for this long (shares nextSeekMs with SeekDue)

// Only after a wrap (loopLen): a paused owner also leaves a finished copy far ahead, but its clock never drops.
// Once per evaluation of a same-id clip that is NOT mid-blend (copyFrame = the copy's own clip frame, its clip id == motion).
// True = restart the clip now at StartFrame(expected) (the caller does the SetMotion, counts and logs).
inline bool OneShotEnded(ClockState& s, std::int32_t motion, float copyFrame, float expected, std::uint64_t nowMs) {
    if (motion == kIdleMotion || !Sane(copyFrame) || copyFrame < 0.0f || !Sane(expected)) {
        s.wrapWatchFrame = -1.0f;
        s.wrapStuck = 0;
        return false;
    }
    if (s.wrapWatchFrame >= 0.0f && copyFrame == s.wrapWatchFrame) {
        if (s.wrapStuck < 255) ++s.wrapStuck;
    } else {
        s.wrapStuck = 0;
    }
    s.wrapWatchFrame = copyFrame;
    if (s.wrapStuck < kOneShotConfirm) return false;
    if (copyFrame - expected <= kOneShotGap) return false;  // in step, behind (SeekDue's case) or held at the end together with the owner
    if (s.loopLen <= 0.0f) return false;
    if (nowMs < s.nextSeekMs) return false;
    s.nextSeekMs = nowMs + kOneShotCooldownMs;
    ResetClip(s);
    return true;
}

// ---- the copy's clip ends before the owner's ----
// The game picks one of several variants of a motion from facts of the actor at the SetMotion, so a copy can get a shorter clip
// than its owner (the stance: the copy stands at frame 26, the owner runs on to 66). The copy is behind and does not advance, which
// SeekDue leaves alone. Play it again: the first time at the owner's frame, and if that one ends early too from frame 0, each time
// it reaches its end while the owner's motion goes on. The stance: the owner's fight is over and puts the Keyblade away, but the
// copy still counts as fighting here (+0x120 bit 0x100000), so that bit is off while the clip is set again (puppet.cpp).
constexpr float kHeldGap = 12.0f;             // the owner must be this far past the frame the copy stands on (a hit-stop is shorter), and
                                              // have played this many frames since it stands: a freeze of the whole game stops both
constexpr std::uint64_t kHeldMs = 250;        // and the copy must have stood this long the first time (holds of the viewer's game are up to 250)
constexpr float kHeldSame = 0.5f;             // a clip's frame within this of the known end is that end
constexpr float kEndedGap = kAgeCapFrames + 1.0f;  // a clip that stands on its own last frame is no freeze: only past what the owner's clock is guessed ahead

// The frame the clip is played again from, after ClipHeld said so.
inline float HeldStart(const ClockState& s, float expected) { return s.heldPlays == 1 ? StartFrame(expected) : 0.0f; }

// Once per evaluation of a same-id clip that is NOT mid-blend. True = SetMotion again at HeldStart.
inline bool ClipHeld(ClockState& s, std::int32_t motion, float copyFrame, float expected, std::uint64_t nowMs, bool ended = false) {
    if (motion == kIdleMotion || !Sane(copyFrame) || copyFrame < 0.0f || !Sane(expected)) {
        s.heldFrame = -1.0f;
        return false;
    }
    if (s.shortEnd > 0.0f && copyFrame > s.shortEnd + kHeldSame) s.shortEnd = 0.0f;  // a longer clip after all
    if (copyFrame != s.heldFrame) {
        s.heldFrame = copyFrame;
        s.heldExpected = expected;
        s.heldSinceMs = nowMs;
        return false;
    }
    if (s.shortEnd > 0.0f && copyFrame >= s.shortEnd - kHeldSame) {  // the known end: no waiting, only the owner must go on
        if (expected == s.heldExpected) return false;
    } else if (ended) {
        if (expected == s.heldExpected || expected - copyFrame <= kEndedGap) return false;
    } else if (nowMs - s.heldSinceMs < kHeldMs || expected - copyFrame <= kHeldGap ||
               expected - s.heldExpected <= kHeldGap) {
        return false;
    }
    s.shortEnd = copyFrame;
    s.heldFrame = -1.0f;
    if (s.heldPlays < 255) ++s.heldPlays;
    return true;
}

// ---- a player knocked out in a body without motions for lying down (the lion of the Pride Lands) ----
// Their game shows the fall's clip and writes its clock back to one frame for as long as they are down (downed.cpp,
// MotFallen). Without this the copy's clip runs on and loops. True = the copy's clock goes back to the owner's frame, as
// in the owner's game. A fall that is only passing never stands on one frame for this long.
constexpr std::int32_t kFallenMotion = 54;
constexpr std::uint64_t kLieMs = 150;
constexpr float kLieSlack = 1.5f;             // the owner's clock steps between two frames while it is written back
inline bool OwnerLies(ClockState& s, std::int32_t motion, float copyFrame, float expected, std::uint64_t nowMs) {
    if (motion != kFallenMotion || !Sane(copyFrame) || !Sane(expected) || expected < 0.0f) {
        s.standFrame = -1.0f;
        return false;
    }
    if (s.standFrame < 0.0f || std::fabs(expected - s.standFrame) > kLieSlack) {
        s.standFrame = expected;
        s.standSinceMs = nowMs;
        return false;
    }
    return nowMs - s.standSinceMs >= kLieMs && copyFrame > expected + kLieSlack;
}

// ---- a copy far ahead of a young owner clip ----
// When a replay's same-id drop reads as a loop wrap, the owner's clip is only a few frames old while the copy plays on
// past 100 until it reaches its end and OneShotEnded can see it stuck. A copy 60+ frames ahead of an owner clip under
// 40 frames old is not clock jitter: it plays another run of the clip. Restart it once the gap has lasted
// kAheadFarHoldMs: a loop seam (copy 2 frames behind the wrap) and a hit-stop (copy +3..+21) never reach the gap, and
// the hold keeps one odd sample from acting.
constexpr float kAheadFarGap = 60.0f;
constexpr float kAheadFarYoung = 40.0f;
constexpr std::uint64_t kAheadFarHoldMs = 150;

// Once per evaluation of a same-id clip that is NOT mid-blend. True = restart the clip now at StartFrame(expected).
// Only after a wrap (loopLen), as for OneShotEnded.
inline bool AheadFarYoung(ClockState& s, std::int32_t motion, float copyFrame, float expected, std::uint64_t nowMs) {
    const bool tooFar = s.loopLen > 0.0f && motion != kIdleMotion && Sane(copyFrame) && copyFrame >= 0.0f && Sane(expected) && expected >= 0.0f &&
                     expected < kAheadFarYoung && copyFrame - expected >= kAheadFarGap;
    if (!tooFar) {
        s.aheadSinceMs = 0;
        return false;
    }
    if (s.aheadSinceMs == 0) s.aheadSinceMs = nowMs;
    if (nowMs - s.aheadSinceMs < kAheadFarHoldMs) return false;
    if (nowMs < s.nextSeekMs) return false;
    s.nextSeekMs = nowMs + kOneShotCooldownMs;
    ResetClip(s);
    return true;
}

// ---- diagnostic only, never acts: a hit storm on one copy ----
// The game's hit reaction can run on a copy many times a second without end (the copy's air bit stays set on the ground,
// and every hit is forwarded to its owner). This counts hits per 1-second window per copy: kStormHitsPerWindow or more in
// kStormWindows windows in a row = a storm (one line); the first window below the limit afterwards ends it.
constexpr unsigned kStormHitsPerWindow = 30;
constexpr std::uint8_t kStormWindows = 3;
constexpr std::uint64_t kStormWindowMs = 1000;
enum class StormEvent { None, Began, Ended };
struct HitStorm {
    std::uint64_t windowStart = 0;
    unsigned inWindow = 0;     // hits in the open window
    unsigned lastWindow = 0;   // hits in the last closed window (what the line reports as hits/s)
    unsigned total = 0;        // hits since this storm began
    std::uint8_t highRun = 0;  // consecutive windows at or over the limit
    bool active = false;
};

// Closes every finished window up to `nowMs`; returns the transition (at most one is reported per call).
inline StormEvent StormClose(HitStorm& h, std::uint64_t nowMs) {
    StormEvent ev = StormEvent::None;
    while (h.windowStart != 0 && nowMs >= h.windowStart + kStormWindowMs) {
        h.lastWindow = h.inWindow;
        if (h.active) h.total += h.inWindow;
        const bool busy = h.inWindow >= kStormHitsPerWindow;
        h.inWindow = 0;
        h.windowStart += kStormWindowMs;
        if (busy) {
            if (h.highRun < 255) ++h.highRun;
            if (!h.active && h.highRun >= kStormWindows) {
                h.active = true;
                h.total = h.lastWindow;
                ev = StormEvent::Began;
            }
        } else {
            h.highRun = 0;
            if (h.active) {
                h.active = false;
                ev = StormEvent::Ended;
            }
        }
        if (nowMs >= h.windowStart + 64 * kStormWindowMs) h.windowStart = nowMs;  // a long silence: skip the empty windows
    }
    return ev;
}
inline StormEvent StormNote(HitStorm& h, std::uint64_t nowMs) {
    if (h.windowStart == 0) h.windowStart = nowMs;
    const StormEvent ev = StormClose(h, nowMs);
    ++h.inWindow;
    return ev;
}
inline StormEvent StormPoll(HitStorm& h, std::uint64_t nowMs) { return StormClose(h, nowMs); }

}  // namespace kh2coop::copy_clock
