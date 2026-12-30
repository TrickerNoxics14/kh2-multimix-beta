// What a friend's bound boss copy sees as "the player", pure rules, no game; tested by tools/test_boss_stand.cpp. The
// boss's own script places things around that player, so a friend's copy must see the host's pick, not the local Sora.
//
// hostSays = HostWorldHostTargetOf(enemy) = 1 + the player id the host's enemy chases, 0 = no opinion (not bound, killed, parked,
// stale host data). The mode switch is 0 off, 1 act, 2 log only (the verdict is computed and logged, the caller keeps its old answer).
#pragma once
#include <cstdint>

namespace kh2coop::boss_stand {

constexpr int kModeOff = 0;
constexpr int kModeAct = 1;
constexpr int kModeLog = 2;
// KH2COOP_FRIEND_BOSS_STAND_IN: acts by default; 2 = log only, 0 = off.
constexpr int kBossDefault = kModeAct;
// KH2COOP_FRIEND_ENEMY_STAND_IN: ordinary friend enemies in 3+ games; nothing measured behind it, so off.
constexpr int kEnemyDefault = kModeOff;

enum class Kind { NoOpinion, OwnSora, Peer };
struct Verdict {
    Kind kind = Kind::NoOpinion;
    unsigned peer = 0;
};

constexpr bool Computes(int mode) { return mode == kModeAct || mode == kModeLog; }
constexpr bool Acts(int mode) { return mode == kModeAct; }

// NoOpinion: the host, the last Xemnas (his grab of a copy crashed the game), mode off, or the host has no pick.
// OwnSora: the host's enemy chases this friend. Peer: it chases another player (the host is player 0).
inline Verdict FriendStandIn(bool isHost, bool lastXemnas, int hostSays, unsigned myPlayerId, int mode) {
    Verdict v;
    if (isHost || lastXemnas || !Computes(mode) || hostSays <= 0) return v;
    const unsigned id = static_cast<unsigned>(hostSays - 1);
    if (id == myPlayerId) {
        v.kind = Kind::OwnSora;
        return v;
    }
    v.kind = Kind::Peer;
    v.peer = id;
    return v;
}

// Where the stand-in actor of a peer comes from: the party registry's copy, else the host's proxy clone when the peer is the
// canonical peer (on every friend the host, peer 0, is the canonical peer and may have no registry entry yet). With two players
// there is no registry: the other one's copy is the proxy clone.
enum class Source { Registry, ProxyClone, None };
constexpr Source StandSource(bool registryFound, bool party, unsigned peer, int canonicalPeer) {
    if (!party) return Source::ProxyClone;
    if (registryFound) return Source::Registry;
    if (canonicalPeer >= 0 && peer == static_cast<unsigned>(canonicalPeer)) return Source::ProxyClone;
    return Source::None;
}

// The log-only check of skeptic C1: the friend's Lord copy must be bound to the same host Lord that spawned the ring. The ring's
// centre is the arm's host target (hostSays - 1, or -1 when the arm has no pick yet); the spawner verdicts are the picks of the
// non-arm bosses seen in the last second (-1 = none). Agree when any spawner chases the ring's centre.
enum class Agreement { NoData, Agree, Disagree };
inline Agreement SpawnerAgreement(int ringCentre, const int* spawnerPicks, unsigned count) {
    if (ringCentre < 0) return Agreement::NoData;
    bool any = false;
    for (unsigned i = 0; i < count; ++i) {
        if (spawnerPicks[i] < 0) continue;
        any = true;
        if (spawnerPicks[i] == ringCentre) return Agreement::Agree;
    }
    return any ? Agreement::Disagree : Agreement::NoData;
}

// Fix round (review of batch 22): the log-only bookkeeping must not lose data.
// NoteSlot: the slot of a small table keyed on an actor address (linear search, NOT direct-mapped, so two actors can never reset each
// other): the actor's own slot, else the first empty one (actor 0), else the one with the oldest time (evicted).
inline unsigned NoteSlot(const uint64_t* actors, const uint64_t* ats, unsigned count, uint64_t actor) {
    unsigned empty = count, oldest = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (actors[i] == actor) return i;
        if (actors[i] == 0 && empty == count) empty = i;
        if (ats[i] < ats[oldest]) oldest = i;
    }
    return empty < count ? empty : oldest;
}

// RingSeenFresh: was this arm already counted as a ring a moment ago? A freed arm's heap address is reused by a later ring's arm,
// so an entry only counts while it is younger than ttlMs.
inline bool RingSeenFresh(uint64_t seenActor, uint64_t seenAt, uint64_t arm, uint64_t now, uint64_t ttlMs) {
    return seenActor != 0 && seenActor == arm && now - seenAt <= ttlMs;
}

// NoteRing: true when `arm` is a NEW ring (then noted in the next slot). A fresh hit refreshes its entry, so a live arm that is
// looked at every script step stays one ring for its whole life; only an address unseen for ttlMs counts again (reused heap).
inline bool NoteRing(uint64_t* seen, uint64_t* at, unsigned count, unsigned& next, uint64_t arm, uint64_t now, uint64_t ttlMs) {
    for (unsigned i = 0; i < count; ++i)
        if (RingSeenFresh(seen[i], at[i], arm, now, ttlMs)) {
            at[i] = now;
            return false;
        }
    const unsigned slot = next++ % count;
    seen[slot] = arm;
    at[slot] = now;
    return true;
}

}  // namespace kh2coop::boss_stand
