// Several players in one move of a boss's script (dodge_share.cpp), without the game: tools/test_own_words.cpp.
//
// The Twilight Thorn's Reversal and Final Xemnas's write where the dodging player goes, and how fast, into the script's one
// shared memory. Alone that is enough. With two players in it, the second press would send the first one to the second's place.
// So the newest player keeps the shared memory, as in the plain game, and each earlier one gets a copy of the words that such a
// move writes. The copy is put in only while that player's own step runs.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace kh2coop::own_words {

constexpr std::size_t kMaxWords = 8192;  // a script's whole memory: the largest one that has such a move holds 5 KB
constexpr int kUsers = 6;

class Share {
public:
    // Around a press by `user`: the words it writes belong to that player, and everybody else who is still in the move
    // keeps what stood there before. A follow-up press reads words of its own first press: with a copy, that one is put in.
    void PressBegins(std::uint32_t* area, std::size_t words, int user) {
        size_ = words <= kMaxWords ? words : 0;
        std::memcpy(before_, area, size_ * 4);
        if (!Owns(user)) return;
        for (std::size_t i = 0; i < size_; ++i)
            if (theirs_[i]) area[i] = copy_[user][i];
    }
    void PressEnds(const std::uint32_t* area, int user) {
        if (size_ == 0 || user < 0 || user >= kUsers) return;
        Learn(area);
        for (int u = 0; u < kUsers; ++u)
            if (u != user && in_[u] && !own_[u]) {
                std::memcpy(copy_[u], before_, size_ * 4);
                own_[u] = true;
            }
        in_[user] = true;
        own_[user] = false;
    }
    // Around one step of `user`'s move.
    void StepBegins(std::uint32_t* area, int user) {
        if (size_ == 0 || !In(user)) return;
        if (own_[user] && Alone(user)) {  // the others are out: the shared memory is this player's again
            for (std::size_t i = 0; i < size_; ++i)
                if (theirs_[i]) area[i] = copy_[user][i];
            own_[user] = false;
        }
        if (own_[user])
            for (std::size_t i = 0; i < size_; ++i)
                if (theirs_[i]) {
                    const std::uint32_t shared = area[i];
                    area[i] = copy_[user][i];
                    copy_[user][i] = shared;
                }
        std::memcpy(before_, area, size_ * 4);
    }
    void StepEnds(std::uint32_t* area, int user, bool stillIn) {
        if (size_ == 0 || !In(user)) return;
        if (!stillIn && Alone(user)) {  // nobody needs the words any more, and the script's memory may be gone with the last one
            Leave(user);
            return;
        }
        if (own_[user]) {
            for (std::size_t i = 0; i < size_; ++i) {
                const std::uint32_t now = area[i];
                if (theirs_[i]) {
                    area[i] = copy_[user][i];
                    copy_[user][i] = now;
                } else if (now != before_[i]) {  // the first time that a step writes this word: a player's own from now on
                    area[i] = before_[i];
                    copy_[user][i] = now;
                    theirs_[i] = true;
                    for (int u = 0; u < kUsers; ++u)
                        if (u != user && in_[u] && own_[u]) copy_[u][i] = before_[i];
                }
            }
        } else {
            Learn(area);
        }
        if (!stillIn) Leave(user);
    }
    void Leave(int user) {
        if (In(user)) in_[user] = own_[user] = false;
    }
    bool In(int user) const { return user >= 0 && user < kUsers && in_[user]; }
    bool Owns(int user) const { return In(user) && own_[user]; }  // has a copy of its own words
    bool Any() const {
        for (const bool b : in_)
            if (b) return true;
        return false;
    }
    void Clear() {
        size_ = 0;
        std::memset(theirs_, 0, sizeof theirs_);
        for (int u = 0; u < kUsers; ++u) in_[u] = own_[u] = false;
    }

private:
    // The words that changed since `before_` are a player's own; those who hold a copy keep the old value there.
    void Learn(const std::uint32_t* area) {
        for (std::size_t i = 0; i < size_; ++i)
            if (area[i] != before_[i] && !theirs_[i]) {
                theirs_[i] = true;
                for (int u = 0; u < kUsers; ++u)
                    if (in_[u] && own_[u]) copy_[u][i] = before_[i];
            }
    }
    bool Alone(int user) const {
        for (int u = 0; u < kUsers; ++u)
            if (u != user && in_[u]) return false;
        return true;
    }

    std::size_t size_ = 0;
    std::uint32_t before_[kMaxWords] = {};
    bool theirs_[kMaxWords] = {};
    std::uint32_t copy_[kUsers][kMaxWords] = {};
    bool in_[kUsers] = {}, own_[kUsers] = {};
};

}  // namespace kh2coop::own_words
