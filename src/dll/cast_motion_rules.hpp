// Pure rules for "does our player's body have the motion this spell cast asks for".
//
// The game's cast function exe+0x3C5170 picks a cast motion from the spell record (shorts at +0x28 ground, +0x2C air,
// +0x30 reaction state) and hands it to the motion controller. If the body's motion sets (Limit Form's P_EX100_KH1F has
// no spell motions) have no clip for it, the controller drops the running clip and starts none: bind pose, frame
// counter stopped, and the cast state waits for a frame trigger that never comes, so the player stands frozen.
#pragma once

namespace kh2coop::cast_motion {

struct SpellMotions {
    int ground;    // record +0x28
    int air;       // record +0x2C (< 0 = none)
    int reaction;  // record +0x30
};

// Mirrors exe+0x3C5170: in the reaction state (exe+0x3BA9A0 true) the +0x30 motion, else the air motion when the cast
// is airborne and the record has one, else the ground motion.
inline int ChosenMotion(const SpellMotions& r, bool airFlag, bool reactionState) {
    if (reactionState) return r.reaction;
    if (airFlag && r.air >= 0) return r.air;
    return r.ground;
}

// The game's clip lookup (exe+0x3C8CD0): the mapped index must be >= 0 and the weapon's or the body's set must hold a clip.
inline bool MotionAvailable(int mappedIndex, bool weaponSetHasClip, bool bodySetHasClip) {
    return mappedIndex >= 0 && (weaponSetHasClip || bodySetHasClip);
}

enum class Verdict { Allow, NoRecord, MissingMotion };

inline Verdict Decide(bool haveRecord, int chosenMotion, bool motionAvailable) {
    if (!haveRecord) return Verdict::NoRecord;
    if (chosenMotion < 0) return Verdict::Allow;  // asks for no motion
    return motionAvailable ? Verdict::Allow : Verdict::MissingMotion;
}

// KH2COOP_CAST_MOTION_GUARD: 0 off, 1 log only, 2 refuse. Unset (-1): debug-origin casts refuse, real ones only log.
inline int EffectiveMode(int env, bool debugOrigin) {
    if (env >= 0 && env <= 2) return env;
    return debugOrigin ? 2 : 1;
}

enum class Action { Pass, LogOnly, Refuse };

inline Action ActionFor(Verdict v, int mode) {
    if (v == Verdict::Allow || mode <= 0) return Action::Pass;
    return mode >= 2 ? Action::Refuse : Action::LogOnly;
}

}  // namespace kh2coop::cast_motion
