// The no-clip watchdog for our own Sora (pure rules, no game access).
// After a room change in a Drive Form the first jump can ask a motion id the form's sets lack (201 / 209, base Sora's):
// exe+0x3C8CD0 drops the controller's clip ([ctrl+0x18] = 0, exe+0x3C8A40) and nothing re-requests, so our Sora stands in
// its last pose for seconds to the whole form. A lack line alone is no proof (some arrivals recover by themselves), so the
// trigger is the outcome: the clip pointer stays null for kNullFramesToAct frames while the player is in the field with
// nothing that legitimately has no clip. One recovery per episode, then a check.
#pragma once

namespace kh2coop::noclip {

constexpr unsigned kNullFramesToAct = 20;   // clip-less frames before the watchdog acts (a new actor / a 1-2 frame gap is quieter)
constexpr unsigned kCheckAfterFrames = 30;  // frames after the restart when 'still no clip' is reported (once)

enum class Action {
    None,
    Restart,       // idle must be set now (STOP_ACTION + SET_ACTION 0 + SetMotion 0), once per episode
    WouldRestart,  // the same, but only logged (no form and no lacking request seen: the evidence is for forms)
    Recovered,     // the clip is back after our restart
    StillStuck,    // no clip kCheckAfterFrames after our restart: nothing more is tried
};

struct Input {
    bool eligible;  // own Sora, in the field, hp > 0, no menu / scene / Limit / summon / grab, not a held end clip
    bool clipNull;  // [ctrl+0x18] == 0
    bool mayAct;    // a Drive Form is on, or a lacking request was seen lately
};

struct Watch {
    unsigned nullFrames = 0;  // clip-less frames in a row
    unsigned sinceAct = 0;    // frames since our restart
    bool acted = false;       // restarted in this episode (a check is pending)
    bool told = false;        // 'would restart' said in this episode
};

inline Action Step(Watch& w, const Input& in) {
    if (!in.eligible) {
        w = Watch{};
        return Action::None;
    }
    if (!in.clipNull) {
        const Action out = w.acted ? Action::Recovered : Action::None;
        w = Watch{};
        return out;
    }
    ++w.nullFrames;
    if (w.acted) {
        if (++w.sinceAct == kCheckAfterFrames) return Action::StillStuck;
        return Action::None;
    }
    if (w.nullFrames < kNullFramesToAct || w.told) return Action::None;
    if (!in.mayAct) {
        w.told = true;
        return Action::WouldRestart;
    }
    w.acted = true;
    w.sinceAct = 0;
    return Action::Restart;
}

}  // namespace kh2coop::noclip
