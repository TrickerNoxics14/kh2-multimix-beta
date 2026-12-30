// Log-only rule for a Drive look that stays on a copy (no game access).
#pragma once

namespace kh2coop {

// A form worn over 30 s warns once (a stuck revert, or a really long form).
inline bool FormHeldTooLong(unsigned long long wornMs, bool alreadyWarned) {
    return wornMs > 30000ULL && !alreadyWarned;
}

}  // namespace kh2coop
