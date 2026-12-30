// How far in the past another player's game is shown (pure, no game; tools/test_playback_delay.cpp).
//
// Two received frames are needed around the moment on the screen. How late the next one comes depends on the connection, so
// the age of the newest one is measured whenever another arrives. The longest of the last minutes, and a little more, is the
// delay; the longest counts once a second time has come near it, or one late packet would make everything late for minutes.
// A game that sends nothing (a load) or stands still says nothing about the connection. One that is always slow does: its
// frames are far apart, and the delay must cover that.
#pragma once

#include <cstdint>

namespace kh2coop::playback_delay {

constexpr float kLeast = 36.0f, kMost = 150.0f, kSpare = 4.0f;
constexpr float kForget = 0.0008f;             // ms a ms: 50 ms less in a minute
constexpr float kUp = 0.06f, kDown = 0.006f;   // ms a ms: the picture runs at most 6 % slower, never faster than anyone sees
constexpr float kStill = 50.0f;                // a frame longer than this, and than two usual ones, is a standstill

struct Delay {
    float ms = 100.0f;
    float longest = 96.0f, second = 96.0f, now = 0.0f;  // `now`: of the second that runs
    int nowMs = 0;
    float usualSent = 16.0f, usualOurs = 16.0f;  // how long a frame of theirs and of ours takes

    // A newer frame is here. `age`: how old the last one is by now, against the fastest delivery seen; `sentApart`: ms between
    // the two in their game, `frames`: how many frames apart they were; `ours`: how long our last frame took.
    void Heard(int age, int sentApart, int frames, int ours) {
        const bool still = Stands(static_cast<float>(sentApart) / static_cast<float>(frames), usualSent);
        if (Stands(static_cast<float>(ours), usualOurs) || still) return;
        const float shown = static_cast<float>(age - ours);  // as our last frame showed it
        if (shown > now) now = shown < kMost ? shown : kMost;
    }
    static bool Stands(float frame, float& usual) {
        const bool still = frame > kStill && frame > 2.0f * usual;
        usual += ((frame < kMost ? frame : kMost) - usual) * 0.05f;
        return still;
    }
    void Step(int passed) {
        if (passed <= 0 || passed > 1000) return;
        longest -= kForget * passed;
        second -= kForget * passed;
        if ((nowMs += passed) >= 1000) {
            if (now > longest) second = longest, longest = now;
            else if (now > second) second = now;
            now = 0.0f;
            nowMs = 0;
        }
        float want = second + kSpare;
        want = want < kLeast ? kLeast : want > kMost ? kMost : want;
        const float up = kUp * passed, down = kDown * passed;
        const float d = want - ms;
        ms += d > up ? up : d < -down ? -down : d;
    }
};

}  // namespace kh2coop::playback_delay
