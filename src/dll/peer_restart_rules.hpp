// What a receiver does with a per-sender event number when the sender's game restarts (pure, no game).
//
// Every per-sender stream keeps "the newest number seen" and drops anything <= it (each event goes out up to three times).
// When a friend's game restarts and rejoins, its numbers start at 1 again, so every event up to the old maximum would be
// dropped until the new game caught up (spells, Limits and captures stop showing). So a restart notice from the party link
// (avatar_link's PlayerGameIsNew) zeroes that sender's number; the gap test below is only the fallback when no notice
// comes, and it is the same gap for every stream.
#pragma once
#include <cstdint>

#include "reliable_rules.hpp"

namespace kh2coop::peer_restart {

// A number this far below the newest one is a restarted sender, not a late copy (events are sent up to three times, a reordered
// copy is a few numbers behind). Same as the avatar link's pose stream.
constexpr std::uint32_t kSeqRestartGap = 600;

constexpr bool SeqRestarted(std::uint32_t seq, std::uint32_t newest) {
    return newest > kSeqRestartGap && seq < newest - kSeqRestartGap;
}

enum class SeqVerdict { Take, Repeat, Full };

// Judge one event number. Take: new, and `newest` moves to it. Repeat: already seen, leave it out. Full: new, but the queue is
// full: turn it away and DO NOT move `newest`, so its repeat can still enter (dropping the oldest waiting event instead could
// lose a Limit start that is about to play).
inline SeqVerdict JudgeSeq(std::uint32_t& newest, std::uint32_t seq, bool queueFull) {
    if (SeqRestarted(seq, newest)) newest = 0;
    if (seq <= newest) return SeqVerdict::Repeat;
    if (queueFull) return SeqVerdict::Full;
    newest = seq;
    return SeqVerdict::Take;
}

// A member's capability datagram carries its game's link nonce (new per session). Another one than we knew = a new game in
// that slot (restart or rejoin), even when the slot itself never changed. 0 = not known / an old layout.
constexpr bool NewOccupant(std::uint32_t known, std::uint32_t heard) { return known != 0 && heard != 0 && known != heard; }

// The party link's notice: that sender's game restarted, its numbering starts again.
inline void PeerRestarted(std::uint32_t& newest) { newest = 0; }

// A party's capability slots are its player ids. A two-player link keeps the other game in slot 0, and `other` is its id
// (1 at the host, 0 at the friend).
constexpr unsigned PlayerIdOf(bool party, unsigned slot, unsigned other) { return party ? slot : other; }
// Numbers only the host counts (kept by friends outside any per-player table) start again only when it is the host.
constexpr bool HostIsNew(unsigned playerId, bool weAreHost) { return !weAreHost && playerId == 0; }

// The member slots here to be served: a party's mask without the host; a two-player link keeps its friend in slot 0.
constexpr unsigned HeardSlots(bool party, unsigned partyMask, bool peerHeard) { return party ? partyMask & ~1u : peerHeard ? 1u : 0u; }

// The host sends a change once, to whoever is there then: a member that was silent long enough to drop out (or to outlast the
// reliable link's resends) missed it. The members back since the last look whose game we know (a new game has no caps yet; its caps serve it).
constexpr unsigned CameBack(unsigned maskBefore, unsigned maskNow, unsigned capsKnown) { return maskNow & ~maskBefore & capsKnown; }

// Remove every queued item of one sender (member `from`), keeping the others in order. Returns the new count.
template <class T>
int DropQueuedFrom(T* items, int count, unsigned from) {
    int kept = 0;
    for (int i = 0; i < count; ++i)
        if (items[i].from != from) items[kept++] = items[i];
    return kept;
}

// Insert `item` into the ascending-`.seq` queue `items[0..count)` (capacity `cap`) at its place; returns the new count, or
// `count` unchanged when the queue is full (the caller decides what to do with the dropped item). Wraps of the 32-bit seq are
// not handled: the restart rule SeqRestarted already resets `newest`. Used for records that arrive on the reliable channel
// (each exactly once, but possibly after a later one).
template <class T>
int InsertBySeq(T* items, int count, int cap, const T& item) {
    if (count >= cap) return count;
    int at = count;
    while (at > 0 && items[at - 1].seq > item.seq) {
        items[at] = items[at - 1];
        --at;
    }
    items[at] = item;
    return count + 1;
}

// A state with a rising revision goes reliably, so an old one can be resent after a newer one. The newer one is repeated
// every few seconds; once it has been quiet for the channel's give-up time, a lower number is a restarted sender.
constexpr bool StaleState(std::uint32_t revision, std::uint32_t held, std::uint32_t heldAgeMs) {
    return static_cast<std::int32_t>(revision - held) < 0 && heldAgeMs < reliable::kGiveUpMs;
}

// Records that reach us on the reliable channel can still come twice: a broadcast one member refused goes to everybody
// again. A number seen within the give-up time is such a repeat (each repeat renews it); later, the same number is a
// restarted sender's. Numbers start at 1; zero-initialised is empty.
struct RecentSeqs {
    static constexpr int kSize = 64;
    std::uint32_t seq[kSize];
    std::uint64_t atMs[kSize];
    int next;
    bool Repeat(std::uint32_t s, std::uint64_t nowMs) {
        for (int i = 0; i < kSize; ++i)
            if (seq[i] == s && nowMs - atMs[i] < reliable::kGiveUpMs) {
                atMs[i] = nowMs;
                return true;
            }
        return false;
    }
    void Add(std::uint32_t s, std::uint64_t nowMs) {
        seq[next] = s;
        atMs[next] = nowMs;
        next = (next + 1) % kSize;
    }
};

}  // namespace kh2coop::peer_restart
