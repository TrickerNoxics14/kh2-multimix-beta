#pragma once
// Tips for a first-time player that nobody asked for: one at a time, each up long enough to be read.
#include <cstdint>

namespace kh2coop {

constexpr unsigned kTipMs = 8000;

// Gives `text` to `show` (InfoPanelNotice). False while an earlier tip is still up: ask again later. Game thread only.
inline bool ShowTip(const wchar_t* text, std::uint64_t now, void (*show)(const wchar_t*, unsigned)) {
    static std::uint64_t until = 0;
    if (now < until) return false;
    show(text, kTipMs);
    until = now + kTipMs;
    return true;
}

}  // namespace kh2coop
