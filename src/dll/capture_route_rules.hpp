// Who gets which motion-mirror events in one flush (pure, no game).
//
// A friend's replay of a grab the host already played on its copy is sent to the OTHER friends only (skipHost). Every
// event shares one per-sender number and the receiver drops anything <= the newest (peer_restart_rules.hpp JudgeSeq),
// so each receiver must see its events in number order. A broadcast packet followed by a peers-only packet in the same
// flush would break that: a peers-only event 5 after a broadcast event 6 reaches the third player as a repeat and is
// lost for good (every resend too). So the rule here builds ONE packet per destination from the flush's single due set,
// oldest first.
#pragma once
#include <cstdint>

namespace kh2coop::capture_route {

constexpr int kMaxEvents = 16;  // events in one packet
constexpr int kBroadcast = -1;  // everyone (the old single send)
constexpr int kMaxPackets = 16;

struct DueEvent {
    std::uint32_t seq;
    bool skipHost;
};

struct Packet {
    int dest;                 // kBroadcast, or a party player id
    int count;
    int idx[kMaxEvents];      // indexes into the due set, in due (oldest-first) order
};

// `due` is oldest first (at most kMaxEvents). Without a skipHost event: one broadcast of everything (the old behaviour; the
// whole 2-player path). With one: the host (id 0, unless that is us) gets only the events it has not played, and every other
// friend (not 0, not us) gets ALL of them in one packet, so nobody receives an event twice and each stream stays in order.
inline int BuildPackets(const DueEvent* due, int n, unsigned playerCount, unsigned selfId, Packet* out, int maxOut) {
    if (n <= 0 || maxOut <= 0) return 0;
    if (n > kMaxEvents) n = kMaxEvents;
    bool anySkip = false;
    for (int i = 0; i < n; ++i) anySkip = anySkip || due[i].skipHost;
    int made = 0;
    if (!anySkip) {
        out[0].dest = kBroadcast;
        out[0].count = n;
        for (int i = 0; i < n; ++i) out[0].idx[i] = i;
        return 1;
    }
    if (selfId != 0) {
        Packet& p = out[made];
        p.dest = 0;
        p.count = 0;
        for (int i = 0; i < n; ++i)
            if (!due[i].skipHost) p.idx[p.count++] = i;
        if (p.count > 0) ++made;
    }
    for (unsigned id = 1; id < playerCount && made < maxOut; ++id) {
        if (id == selfId) continue;
        Packet& p = out[made++];
        p.dest = static_cast<int>(id);
        p.count = n;
        for (int i = 0; i < n; ++i) p.idx[i] = i;
    }
    return made;
}

}  // namespace kh2coop::capture_route
