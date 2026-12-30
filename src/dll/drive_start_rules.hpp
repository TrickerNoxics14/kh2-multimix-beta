// When a friend's Drive starts, as their pose tells it: the rule without game, tested by tools/test_drive_start_rules.cpp.
//
// The driver's game sets the form byte at the command, plays the start (motion 52) on the old body, and makes the new body when
// that motion has ended, 0.6 to 0.8 s later. Between the two their copy here has time to get the new body's files.
#pragma once
#include <cstdint>

namespace kh2coop::drive_start {

constexpr int kFirstForm = 1, kLastForm = 6;       // Valor, Wisdom, Limit, Master, Final, Anti
constexpr std::uint64_t kLongestMs = 3000;         // no body by then: they were hit, or their game stopped

struct Start {
    int lastByte = -1;      // the form byte of their last pose, -1 before the first
    int form = 0;           // the form that is starting, 0 none
    std::uint64_t at = 0;
};

// One pose of theirs (seen = false: none now, or not in our room). `plainBody`: their body is no form's yet. The form whose start runs.
constexpr int Step(Start& s, bool seen, int formByte, bool plainBody, std::uint64_t now) {
    if (!seen) {
        s = Start{};
        return 0;
    }
    const bool isForm = formByte >= kFirstForm && formByte <= kLastForm;
    if (s.lastByte >= 0 && s.lastByte != formByte && isForm && plainBody) {
        s.form = formByte;
        s.at = now;
    }
    s.lastByte = formByte;
    if (s.form != 0 && (s.form != formByte || !plainBody || now - s.at > kLongestMs)) s.form = 0;
    return s.form;
}

}  // namespace kh2coop::drive_start
