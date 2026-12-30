// How the party decides to skip a scene, on the choice at Game Over and on a mission's Retry / Quit (party_vote.cpp, docs/PARTY_VOTE.md).
// Pure: tested by tools/test_party_vote_rules.cpp.
#pragma once

#include <cstdint>

namespace kh2coop::party_vote {

enum class Kind : std::uint8_t { kNone, kSkip, kGameOver, kResult };

// The rows of the game's small menu (menu 8).
constexpr int kLoad = 1, kContinue = 2, kRetry = 3, kQuit = 4, kSkipScene = 5;
constexpr int kSkipSceneToo = 19;  // the game's second Skip row: it runs the same code (exe+0x31E330)

constexpr int OptionOf(int row) { return row == kSkipSceneToo ? kSkipScene : row; }

struct Topic {
    Kind kind = Kind::kNone;
    std::uint32_t key = 0;  // which scene or mission; 0 for a mission that is gone already
};

// A lost mission's list may come up after its mission is gone in one game and not in the other.
constexpr bool Same(const Topic& a, const Topic& b) {
    return a.kind == b.kind && a.kind != Kind::kNone && (a.key == b.key || (a.kind == Kind::kResult && (!a.key || !b.key)));
}

constexpr bool Votable(Kind kind, int option) {
    if (kind == Kind::kSkip) return option == kSkipScene;
    if (kind == Kind::kGameOver) return option == kContinue || option == kRetry || option == kQuit;  // Load is the host's own
    return kind == Kind::kResult && (option == kRetry || option == kQuit);
}

struct Ballot {
    Topic topic;
    std::uint8_t option = 0;  // 0: no vote
    std::uint8_t press = 0;   // counts the player's picks, so a pick that was carried out is not carried out again
};

// More than half: 2 players both, 3 two, 4 three.
constexpr unsigned Needed(unsigned players) { return players / 2 + 1; }

inline unsigned VotesFor(const Topic& topic, int option, const Ballot* ballots, int count) {
    unsigned votes = 0;
    for (int i = 0; i < count; ++i) votes += ballots[i].option == option && option && Same(ballots[i].topic, topic);
    return votes;
}

// The option enough players picked, or 0.
inline int Winner(const Topic& topic, const Ballot* ballots, int count, unsigned players) {
    for (int i = 0; i < count; ++i)
        if (ballots[i].option && VotesFor(topic, ballots[i].option, ballots, count) >= Needed(players)) return ballots[i].option;
    return 0;
}

// The host's own picks: the first is a vote like any other, the same one again decides for everybody. A button held or mashed
// is one pick: the second one comes after the button was left alone this long.
constexpr std::uint64_t kAgainMs = 700;

class HostPicks {
public:
    bool Again(const Topic& topic, int option, std::uint64_t now) {
        const bool again = option_ == option && Same(topic_, topic) && now - at_ >= kAgainMs;
        topic_ = topic;
        option_ = option;
        at_ = now;
        return again;
    }
    bool Picked(const Topic& topic, int option) const { return option_ == option && Same(topic_, topic); }
    void Clear() { *this = HostPicks(); }

private:
    Topic topic_;
    int option_ = 0;
    std::uint64_t at_ = 0;
};

// The scenes the host was in lately, as a friend heard them. A friend that is behind sees a scene the host has passed: nobody is
// left to vote with, so its own pick skips it.
class HostScenes {
public:
    static constexpr std::uint64_t kPassedMs = 30000;  // later the same scene is a new one (a fight tried again)

    void Named(std::uint32_t key, std::uint64_t now) {
        Entry* slot = &seen_[0];
        for (Entry& e : seen_) {
            if (e.key == key) {
                slot = &e;
                break;
            }
            if (e.at < slot->at) slot = &e;
        }
        *slot = {key, now};
    }
    // Our own copy of it is over.
    void Ended(std::uint32_t key) {
        for (Entry& e : seen_)
            if (e.key == key) e = Entry{};
    }
    // `hostNow`: what the host votes on now, `fresh`: heard a moment ago.
    bool Passed(const Topic& ours, const Topic& hostNow, bool fresh, std::uint64_t now) const {
        if (ours.kind != Kind::kSkip || !ours.key || (fresh && Same(ours, hostNow))) return false;
        for (const Entry& e : seen_)
            if (e.key == ours.key) return now - e.at <= kPassedMs;
        return false;
    }

private:
    struct Entry {
        std::uint32_t key = 0;
        std::uint64_t at = 0;
    };
    Entry seen_[8];
};

}  // namespace kh2coop::party_vote
