// The order in which a friend's game plays the host's enemy script calls (world_mirror.cpp), stand-alone.
//
// A call goes out three times within 50 ms, and once more in a copy on the reliable link. When the connection drops out for a
// moment all three are lost, and the copy comes a little later than the calls after it. So a call waits for the ones before it,
// at most kWaitMs. Without the copy a light ball's end was lost for good: Data Roxas's hung in the friends' air until the room
// was left. Blows, flashes, shakes and sounds pass a gap instead of waiting, and are left out when they come late.
#pragma once
#include <cstddef>
#include <cstdint>

#include "peer_restart_rules.hpp"

namespace kh2coop::replay_order {

constexpr std::uint32_t kWaitMs = 1000;
constexpr int kFreshMs = 300;    // a copied blow, flash, shake or sound older than this is not played
constexpr int kStartOldMs = 3000;    // nor an effect's start, unless the host says it still runs: they would all come at once

enum class Way { InOrder, PassGaps, TooLate };
enum class Verdict { Play, Keep, Leave, Late };

template <class Event, int kRoom = 512, int kMemory = 2048>
class Inbox {
public:
    // Play: now. Keep: it is in here, Next gives it out in its turn. Leave: played already. Late: never played, and
    // its turn is over.
    // `mattersLate`: an effect's end counts also after its turn was given up. `copy`: from the reliable link, where a low
    // number is a copy that was long on its way, not a host whose game began anew. While Full, take one out first.
    Verdict Put(const Event& e, std::uint32_t seq, Way way, bool mattersLate, std::uint64_t now, bool copy = false) {
        if (peer_restart::SeqRestarted(seq, newest_)) {
            if (copy) {
                std::uint32_t& seen = seen_[seq % kMemory];
                if (seen == seq) return Verdict::Leave;
                if (seen < seq) seen = seq;
                return mattersLate ? Verdict::Play : Verdict::Late;
            }
            Restart();
        }
        if (newest_ == 0) turn_ = seq;
        if (seen_[seq % kMemory] == seq) return Verdict::Leave;
        seen_[seq % kMemory] = seq;
        if (seq > newest_) newest_ = seq;
        if (way == Way::TooLate) return Verdict::Late;
        if (seq < turn_) return mattersLate || way == Way::PassGaps ? Verdict::Play : Verdict::Late;
        if (Full()) return Verdict::Play;
        int at = count_++;
        for (; at > 0 && kept_[at - 1].seq > seq; --at) kept_[at] = kept_[at - 1];
        kept_[at] = {seq, way == Way::PassGaps, now, e};
        return Verdict::Keep;
    }

    // The next one whose turn it is. waitMs 0: a gap is not waited for (a host that sends no copies). The wait counts from when
    // the first one behind the gap came, so one gap after another doesn't add up.
    bool Next(std::uint64_t now, std::uint32_t waitMs, Event& out) {
        while (count_ == 0 || kept_[0].seq != turn_) {
            if (turn_ <= newest_ && turn_ != 0 && seen_[turn_ % kMemory] == turn_) {    // it passed the gap
                ++turn_;
                continue;
            }
            if (count_ == 0) return false;
            if (now - kept_[0].at < waitMs) {
                for (int i = 0; i < count_; ++i)
                    if (kept_[i].passes) return Take(i, out);
                return false;
            }
            ++gaps_;
            turn_ = kept_[0].seq;
        }
        ++turn_;
        return Take(0, out);
    }

    void Restart() {
        for (std::uint32_t& s : seen_) s = 0;
        newest_ = turn_ = 0;
        count_ = 0;
    }
    bool BeginsAnew(std::uint32_t seq) const { return peer_restart::SeqRestarted(seq, newest_); }    // not for a copy
    bool Full() const { return count_ >= kRoom; }
    bool Past(std::uint32_t seq) const { return turn_ > seq; }
    std::uint32_t Gaps() const { return gaps_; }    // turns given up

private:
    struct Kept {
        std::uint32_t seq;
        bool passes;
        std::uint64_t at;
        Event e;
    };
    bool Take(int i, Event& out) {
        out = kept_[i].e;
        --count_;
        for (; i < count_; ++i) kept_[i] = kept_[i + 1];
        return true;
    }
    Kept kept_[kRoom];
    std::uint32_t seen_[kMemory];
    std::uint32_t newest_, turn_, gaps_;
    int count_;
};

// The host's side: how long after its last change an effect's place, size or colour is told again.
constexpr std::uint32_t kRestTellMs[] = {300, 1500};
constexpr int kRestTells = 2;

// How long calls are gathered for one copy. A friend who doesn't answer has copies waiting: then fewer and fuller ones, so
// that kCopiesWaiting of them reach over about three seconds. Not longer: the other friends' copies wait with them.
constexpr int kCopiesWaiting = 16;
constexpr std::uint32_t GatherMs(int waiting) { return waiting < 4 ? 50 : 250; }

// A friend with this many copies waiting, or one waiting longer than a gap is waited for, may miss some for good. When they are
// answered it gets the starts of what still runs from then on, and a list of all that runs.
constexpr int kBehind = 8;
constexpr bool FallsBehind(int waiting, std::uint64_t oldestAt, std::uint64_t now) {
    return waiting >= kBehind || (waiting > 0 && now - oldestAt >= kWaitMs);
}
constexpr bool CaughtUp(int waiting, std::uint64_t oldestAt, std::uint64_t now) { return waiting < 4 && !FallsBehind(waiting, oldestAt, now); }

}  // namespace kh2coop::replay_order
