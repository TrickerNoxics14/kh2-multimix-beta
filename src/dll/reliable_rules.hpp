#pragma once
// Reliable channel rules (wire v10): 16-bit message sequence per
// destination, 32-bit ack bits, resend after RTT x 1.5 clamped to [50, 500] ms,
// give up after 30 s of link time, de-duplication window 256, at most 32 unacked
// messages in flight. Header-only, plain arrays, no windows.h.
#include <cstdint>

namespace kh2coop::reliable {

constexpr int kWindow = 256;
constexpr std::uint32_t kMinRtoMs = 50;
constexpr std::uint32_t kMaxRtoMs = 500;
constexpr std::uint32_t kGiveUpMs = 30000;  // longer than a friend's room or world load, during which it acks nothing
// Link time is the time this game spent running frames: one call never adds more than this, so our own stall (load, hitch)
// does not age what is in flight.
constexpr std::uint32_t kMaxTickMs = 250;
constexpr int kMaxInFlight = 32;
constexpr std::uint32_t kInitialSrttMs = 100;

#pragma pack(push, 1)
// seq is 1..65535 (wraps 65535 -> 1; 0 = ack only / nothing received yet).
// ackSeq = newest seq received from the peer; bit i of ackBits = seq ackSeq-1-i.
struct Header {
    std::uint16_t seq;
    std::uint16_t ackSeq;
    std::uint32_t ackBits;
};
#pragma pack(pop)
static_assert(sizeof(Header) == 8, "reliable header is 8 bytes");

inline bool SeqNewer(std::uint16_t a, std::uint16_t b) {
    return a != b && static_cast<std::uint16_t>(a - b) < 0x8000;
}

inline std::uint32_t RtoMs(std::uint32_t srttMs) {
    const std::uint32_t v = srttMs * 3 / 2;
    return v < kMinRtoMs ? kMinRtoMs : (v > kMaxRtoMs ? kMaxRtoMs : v);
}

class Receiver {
public:
    Receiver() { Reset(); }
    void Reset() {
        for (auto& b : seen_) b = false;
        newest_ = 0;
        any_ = false;
    }
    // false = duplicate (or too old to tell)
    bool Accept(std::uint16_t seq) {
        if (!any_) {
            any_ = true;
            newest_ = seq;
            seen_[seq & (kWindow - 1)] = true;
            return true;
        }
        if (SeqNewer(seq, newest_)) {
            const std::uint16_t step = static_cast<std::uint16_t>(seq - newest_);
            if (step >= kWindow) {
                for (auto& b : seen_) b = false;
            } else {
                for (std::uint16_t i = 1; i <= step; ++i)
                    seen_[static_cast<std::uint16_t>(newest_ + i) & (kWindow - 1)] = false;
            }
            newest_ = seq;
            seen_[seq & (kWindow - 1)] = true;
            return true;
        }
        if (static_cast<std::uint16_t>(newest_ - seq) >= kWindow || seen_[seq & (kWindow - 1)]) return false;
        seen_[seq & (kWindow - 1)] = true;
        return true;
    }
    std::uint16_t AckSeq() const { return any_ ? newest_ : 0; }
    std::uint32_t AckBits() const {
        if (!any_) return 0;
        std::uint32_t bits = 0;
        for (int i = 0; i < 32; ++i)
            if (seen_[static_cast<std::uint16_t>(newest_ - 1 - i) & (kWindow - 1)]) bits |= 1u << i;
        return bits;
    }

private:
    bool seen_[kWindow];
    std::uint16_t newest_;
    bool any_;
};

class Sender {
public:
    Sender() { Reset(); }
    void Reset() {
        for (auto& e : e_) e.active = false;
        count_ = 0;
        givenN_ = 0;
        // next_ goes on: a peer that did not reset its window must not take our next messages for repeats
        srtt_ = kInitialSrttMs;
        haveSample_ = false;
    }

    // Held = the destination cannot be sent to yet (its link nonce is unknown). A message pushed while held starts its
    // give-up clock at its FIRST transmission, not at the push; Due() sends nothing while held. SetHeld(false) releases
    // the queue: the next Due() sends the in-window entries at once. Reset() keeps the flag.
    void SetHeld(bool held) { held_ = held; }
    bool Held() const { return held_; }
    int Pending() const { return count_; }
    // When the oldest unacked message was pushed (first sent, if the queue was held); 0 = nothing waits.
    std::uint64_t OldestAt() const {
        const int o = OldestIdx();
        return o < 0 ? 0 : e_[o].firstMs;
    }
    // The payload slot the next Push may use without touching an unacked message's bytes: the entry it will take.
    std::uint16_t NextSlot() const {
        if (count_ >= kWindow) return e_[OldestIdx()].slot;
        int idx = 0;
        while (e_[idx].active) ++idx;
        return static_cast<std::uint16_t>(idx);
    }

    // Returns the new seq. With 256 in flight the oldest is moved to the given-up list.
    std::uint16_t Push(std::uint64_t nowMs, std::uint16_t slot) {
        if (count_ >= kWindow) {
            const int o = OldestIdx();
            if (o >= 0) {
                if (givenN_ < kWindow) given_[givenN_++] = e_[o].slot;
                e_[o].active = false;
                --count_;
            }
        }
        int idx = 0;
        while (e_[idx].active) ++idx;  // count_ < kWindow guarantees a free entry
        Entry& e = e_[idx];
        e.active = true;
        e.seq = next_;
        e.slot = slot;
        e.firstMs = e.lastMs = nowMs;
        e.born = run_;
        e.resent = false;
        ++count_;
        next_ = next_ == 65535 ? std::uint16_t(1) : std::uint16_t(next_ + 1);
        e.deferFirst = held_;
        e.unsent = held_ || !InWindow(e.seq);
        return e.seq;
    }

    // Is seq less than kMaxInFlight ahead of the oldest unacked message?
    bool InWindow(std::uint16_t seq) const {
        const int o = OldestIdx();
        if (o < 0) return true;
        const std::uint16_t oldest = e_[o].seq;
        if (seq == oldest || !SeqNewer(seq, oldest)) return true;
        return Dist(oldest, seq) < kMaxInFlight;
    }

    // Returns how many messages this ack settled.
    int OnAck(std::uint16_t ackSeq, std::uint32_t ackBits, std::uint64_t nowMs) {
        if (ackSeq == 0) return 0;
        const int before = count_;
        Ack(ackSeq, nowMs);
        for (int i = 0; i < 32; ++i)
            if (ackBits & (1u << i)) Ack(static_cast<std::uint16_t>(ackSeq - 1 - i), nowMs);
        return before - count_;
    }

    // Slots to (re)send now, oldest first. Marks them sent at nowMs.
    int Due(std::uint64_t nowMs, std::uint16_t* out, int cap) {
        int order[kWindow];
        const int n = Sorted(order);
        const std::uint64_t rto = RtoMs(srtt_);
        int w = 0;
        if (held_) return 0;
        for (int k = 0; k < n && w < cap; ++k) {
            Entry& e = e_[order[k]];
            if (Dist(e_[order[0]].seq, e.seq) >= kMaxInFlight) break;
            if (e.unsent) {
                e.unsent = false;
                if (e.deferFirst) { e.deferFirst = false; e.firstMs = nowMs; e.born = run_; }
                e.lastMs = nowMs;
                out[w++] = e.slot;
            } else if (nowMs - e.lastMs >= rto) {
                e.lastMs = nowMs;
                e.resent = true;
                out[w++] = e.slot;
            }
        }
        return w;
    }

    // Slots given up (kGiveUpMs of link time unacked, or pushed out by the 256 limit); each is returned once. Call it every
    // frame: it advances the link time.
    int GivenUp(std::uint64_t nowMs, std::uint16_t* out, int cap) {
        if (ticked_) {
            const std::uint64_t dt = nowMs - tickMs_;
            run_ += dt < kMaxTickMs ? dt : kMaxTickMs;
        }
        ticked_ = true;
        tickMs_ = nowMs;
        int w = 0;
        while (givenN_ > 0 && w < cap) out[w++] = given_[--givenN_];
        for (int i = 0; i < kWindow && w < cap; ++i) {
            Entry& e = e_[i];
            if (e.active && !e.deferFirst && run_ - e.born >= kGiveUpMs) {
                out[w++] = e.slot;
                e.active = false;
                --count_;
            }
        }
        return w;
    }

    std::uint32_t SrttMs() const { return srtt_; }

private:
    struct Entry {
        bool active;
        bool resent;
        bool unsent;
        bool deferFirst;  // pushed while held: firstMs is set when it is first transmitted
        std::uint16_t seq;
        std::uint16_t slot;
        std::uint64_t firstMs;
        std::uint64_t lastMs;
        std::uint64_t born;  // link time at its first transmission (or push)
    };

    // Steps from `from` to `to` (to newer or equal), skipping the never-used seq 0.
    static int Dist(std::uint16_t from, std::uint16_t to) {
        int d = static_cast<std::uint16_t>(to - from);
        if (to < from) --d;
        return d;
    }
    int OldestIdx() const {
        int best = -1;
        for (int i = 0; i < kWindow; ++i) {
            if (!e_[i].active) continue;
            if (best < 0 || SeqNewer(e_[best].seq, e_[i].seq)) best = i;
        }
        return best;
    }
    // active entry indexes, oldest seq first
    int Sorted(int* order) const {
        int n = 0;
        const int o = OldestIdx();
        if (o < 0) return 0;
        for (int i = 0; i < kWindow; ++i) {
            if (!e_[i].active) continue;
            const int d = Dist(e_[o].seq, e_[i].seq);
            int j = n++;
            while (j > 0 && Dist(e_[o].seq, e_[order[j - 1]].seq) > d) {
                order[j] = order[j - 1];
                --j;
            }
            order[j] = i;
        }
        return n;
    }
    void Ack(std::uint16_t seq, std::uint64_t nowMs) {
        if (seq == 0) return;
        for (int i = 0; i < kWindow; ++i) {
            Entry& e = e_[i];
            if (!e.active || e.seq != seq) continue;
            if (!e.resent && !e.unsent) {
                const std::uint32_t sample = static_cast<std::uint32_t>(nowMs - e.firstMs);
                if (!haveSample_) { srtt_ = sample; haveSample_ = true; }
                else srtt_ = (7 * srtt_ + sample) / 8;
            }
            e.active = false;
            --count_;
            return;
        }
    }

    Entry e_[kWindow];
    std::uint16_t given_[kWindow];
    int givenN_;
    int count_;
    std::uint16_t next_ = 1;
    std::uint32_t srtt_;
    bool haveSample_;
    bool held_ = false;
    bool ticked_ = false;
    std::uint64_t tickMs_ = 0, run_ = 0;
};

}  // namespace kh2coop::reliable
