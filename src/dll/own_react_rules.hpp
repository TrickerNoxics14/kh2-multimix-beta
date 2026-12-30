// A friend's own hit makes the host's enemy react at once on the friend's screen (world_sync.cpp HostWorldBlocksMotion,
// FollowOwnReaction). Pure rules, tested by tools/test_own_react_rules.cpp.
//
// The host's answer to the same hit is shown about 0.3 s later (the copy's swing there, then the way back). By then our
// reaction is well under way, so the answer is only counted, never played again: neither from its start nor with the clock
// pulled back. Two games also alternate the stagger numbers (10 and 11, 14 and 15) on their own, so any stagger answers any other.
#pragma once
#include <cstdint>

namespace kh2coop::own_react {

constexpr bool IsStagger(int motion) { return motion >= 10 && motion <= 15; }  // the short flinches every enemy has
constexpr bool IsCommon(int motion) { return motion >= 0 && motion <= 15; }    // standing, walking, flinching: no attack of its own
constexpr bool Answers(int host, int ours) { return host == ours || (IsStagger(host) && IsStagger(ours)); }

struct Ahead {
    int motion = -1;           // our own hit's reaction that plays now; -1 = none
    std::uint8_t unanswered = 0;  // how many of ours the host has not answered yet
    std::uint64_t ms = 0;      // when the newest one started
};

enum class Step {
    None,      // nothing of ours plays: the host's motion is followed as usual
    Keep,      // ours goes on, and its clock is left alone
    Answered,  // the same, and the host's new motion counts as shown
    PutBack,   // the host's enemy did not react at all: its current motion is put back
};

inline void Start(Ahead& a, int motion, std::uint64_t now) {
    a.motion = motion;
    a.ms = now;
    if (a.unanswered < 8) ++a.unanswered;
}

inline Step Follow(Ahead& a, int playing, int host, bool hostNew, std::uint64_t now, std::uint64_t waitMs) {
    if (a.motion < 0) return Step::None;
    if (playing != a.motion) {  // another motion has taken over
        a = Ahead{};
        return Step::None;
    }
    if (hostNew) {
        if (a.unanswered > 0 && Answers(host, a.motion)) {
            --a.unanswered;
            return Step::Answered;
        }
        a = Ahead{};  // the host's enemy does something else, or another player hit it
        return Step::None;
    }
    if (a.unanswered == 0 || now - a.ms <= waitMs) return Step::Keep;
    a.unanswered = 0;
    if (Answers(host, a.motion)) return Step::Keep;  // it was staggering already: no second twitch
    a = Ahead{};
    return Step::PutBack;
}

// May a boss start `asked` at once? Only a short flinch, and only from a moment in which neither game shows it in an attack, a
// duel or a held motion: there its reactions hang on the host's game.
constexpr bool BossMayStart(int asked, int playing, int hostNewest) {
    return IsStagger(asked) && IsCommon(playing) && IsCommon(hostNewest);
}

}  // namespace kh2coop::own_react
