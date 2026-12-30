// Lag simulator rules (stand-alone, no windows.h): config parsing, per-destination loss with bursts, jitter delay,
// and the release guard for delayed datagrams. Tested by tools/test_net_sim.cpp (tools/test_net_sim.cpp).
#pragma once
#include <cstdint>
#include <cstdlib>

namespace kh2coop::net_sim {

struct Config {
    int delayMs = 0, jitterMs = 0, lossPct = 0, burstLen = 0;
};

// "latency,jitter,loss[,burstLen]": missing or bad fields are 0, negatives are 0, loss is clamped to 0..100.
inline Config Parse(const char* text) {
    int v[4] = {0, 0, 0, 0};
    const char* p = text ? text : "";
    for (int i = 0; i < 4 && *p; ++i) {
        char* end = nullptr;
        const long n = std::strtol(p, &end, 10);
        if (end != p) {
            v[i] = n < 0 ? 0 : (n > 100000 ? 100000 : static_cast<int>(n));
            p = end;
        }
        while (*p && *p != ',') ++p;
        if (*p == ',') ++p;
    }
    Config c;
    c.delayMs = v[0];
    c.jitterMs = v[1];
    c.lossPct = v[2] > 100 ? 100 : v[2];
    c.burstLen = v[3];
    return c;
}

inline bool On(const Config& c) { return c.delayMs > 0 || c.jitterMs > 0 || c.lossPct > 0 || c.burstLen > 0; }

// xorshift32; seed 0 becomes 1
struct Rng {
    std::uint32_t s;
    explicit Rng(std::uint32_t seed) : s(seed ? seed : 1u) {}
    std::uint32_t Next() {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return s;
    }
};

// the burst state of one destination
struct Link {
    bool bad = false;
};

// true when this datagram is lost. burstLen <= 1: independent loss. Otherwise two states: in the bad state every
// packet is lost and the state ends with p = 1/B; from good it starts with p = L/(B(1-L)). Mean loss L, mean burst B.
inline bool Lose(const Config& c, Link& l, Rng& r) {
    if (c.lossPct <= 0) { l.bad = false; return false; }
    if (c.lossPct >= 100) { l.bad = true; return true; }
    const double u = (r.Next() >> 8) / 16777216.0;  // [0,1)
    if (c.burstLen <= 1) return u < c.lossPct / 100.0;
    const double L = c.lossPct / 100.0, B = c.burstLen;
    // the state moves first, then the packet is lost exactly when the state is bad
    if (l.bad) l.bad = !(u < 1.0 / B);
    else l.bad = u < L / (B * (1.0 - L));
    return l.bad;
}

// when a datagram queued at nowMs is due: now + max(0, delay + uniform integer in [-jitter, +jitter])
inline std::uint32_t DueAt(const Config& c, Rng& r, std::uint32_t nowMs) {
    long long d = c.delayMs;
    if (c.jitterMs > 0) d += static_cast<long long>(r.Next() % (2u * static_cast<std::uint32_t>(c.jitterMs) + 1u)) - c.jitterMs;
    if (d < 0) d = 0;
    return nowMs + static_cast<std::uint32_t>(d);
}

// a queued datagram may go out only to the same party member it was queued for (slot not freed and re-taken)
inline bool ShouldRelease(std::uint32_t queuedGeneration, std::uint32_t memberGeneration, bool memberBound) {
    return memberBound && queuedGeneration == memberGeneration;
}

}  // namespace kh2coop::net_sim
