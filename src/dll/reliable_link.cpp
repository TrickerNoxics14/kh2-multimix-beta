// Reliable link (wire v10): see reliable_link.hpp. Sends only through NetLinkSendRaw / NetLinkSendRawTo, so the lag
// simulator (WireOut, below those) hits the wrapper and the ack-only packets like everything else.
#include "reliable_link.hpp"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "desync_log.hpp"

namespace kh2coop {
namespace {

constexpr int kIndexCount = 7;       // members 0-5 and index 6 = the two-player peer
constexpr int kPeerIndex = 6;
constexpr int kRing = reliable::kWindow;
constexpr int kHeldMax = kRing - reliable::kMaxInFlight;  // a queue for a destination of unknown nonce refuses past this
constexpr std::uint64_t kAckGapMs = 50;
constexpr std::uint64_t kStatsMs = 10000;

struct Slot {
    std::uint16_t len;
    std::uint16_t seq;
    bool sentOnce;
    unsigned char bytes[kReliableMaxInner];
};

struct Peer {
    reliable::Sender snd;
    reliable::Receiver rcv;
    Slot ring[kRing];
    std::uint32_t peerNonce;  // 0 = not learned yet
    std::uint32_t held;       // pushed while the nonce was unknown
    bool ackPending;
    std::uint64_t lastAckMs;
    unsigned sent, resent, acked, givenUp, stale;
};
Peer g_peer[kIndexCount];
std::uint32_t g_ownNonce = 0;
std::uint64_t g_statsAtMs = 0;

std::uint32_t PickNonce() {
    static std::uint32_t salt = 0;
    LARGE_INTEGER q {};
    QueryPerformanceCounter(&q);
    std::uint64_t x = static_cast<std::uint64_t>(q.QuadPart) ^ (GetTickCount64() << 20) ^ (std::uint64_t(GetCurrentProcessId()) << 40) ^
                      (std::uint64_t(++salt) * 0x9E3779B97F4A7C15ull);
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    x ^= x >> 31;
    const std::uint32_t v = static_cast<std::uint32_t>(x ^ (x >> 32));
    return v ? v : 1u;
}

// The state index of a destination / sender in this mode; -1 = not addressable.
int IndexOf(int memberId) {
    if (!NetLinkPartyOnline()) return kPeerIndex;
    if (memberId < 0 || memberId >= kPeerIndex) return -1;
    return memberId;
}

bool NoPeer(int idx) { return idx == kPeerIndex && ReliableNobodyThere(g_peer[idx].peerNonce, NetLinkPeerAgeMs()); }

unsigned PlayerNumber(int idx) {  // log player number = member id + 1
    if (idx == kPeerIndex) return NetLinkPlayerId() == 0 ? 2u : 1u;
    return static_cast<unsigned>(idx) + 1u;
}

void ResetIndex(Peer& p) {
    p.snd.Reset();
    p.rcv.Reset();
    p.held = 0;
    p.ackPending = false;
    p.lastAckMs = 0;
    p.sent = p.resent = p.acked = p.givenUp = p.stale = 0;
    for (auto& r : p.ring) r.len = 0;
}

void Transmit(int idx, Peer& p, const unsigned char* inner, int innerLen, std::uint16_t seq, std::uint64_t now) {
    reliable::Header h {};
    h.seq = seq;
    h.ackSeq = p.rcv.AckSeq();
    h.ackBits = p.rcv.AckBits();
    unsigned char out[kReliableWrapperBytes + kReliableMaxInner];
    int size = 0;
    if (!ReliablePack(h, NetLinkBuild(), ReliableAddress(p.peerNonce, ReliableOwnNonce()), inner, innerLen, out, sizeof(out), size)) return;
    if (idx == kPeerIndex) NetLinkSendRaw(out, size);
    else NetLinkSendRawTo(static_cast<unsigned>(idx), out, size);
    p.ackPending = false;
    p.lastAckMs = now;
}

void SendSlot(int idx, Peer& p, std::uint16_t slot, std::uint64_t now) {
    Slot& s = p.ring[slot];
    if (s.len == 0) return;
    if (s.sentOnce) ++p.resent;
    else ++p.sent;
    s.sentOnce = true;
    Transmit(idx, p, s.bytes, s.len, s.seq, now);
}

// Every slot the Sender gave up (unacked too long or pushed out by the 256 limit): a desync line and a count. Their order is
// not relied on.
void DrainGivenUp(int idx, Peer& p, std::uint64_t now) {
    std::uint16_t out[32];
    for (;;) {
        const int got = p.snd.GivenUp(now, out, 32);
        for (int i = 0; i < got; ++i) {
            const Slot& s = p.ring[out[i] & (kRing - 1)];
            std::uint32_t tag = 0;
            if (s.len >= 4) std::memcpy(&tag, s.bytes, 4);
            ++p.givenUp;
            char key[24];
            std::snprintf(key, sizeof(key), "P%u:%08X", PlayerNumber(idx), tag);
            DesyncNote(desync::Domain::Link, key, "sent", "unacked", static_cast<int>(PlayerNumber(idx)) - 1, 0);
        }
        if (got < 32) break;
    }
}

// ---- the debug selftest (KH2COOP_DEBUG=1 and KH2COOP_RELIABLE_SELFTEST=1) ----
struct SelfMsg {
    std::uint32_t tag, from, counter, pad;
};
static_assert(sizeof(SelfMsg) == 16, "selftest message is 16 bytes");
constexpr int kSelfMax = 1024;
constexpr std::uint64_t kSelfEveryMs = 100, kSelfRunMs = 60000;
unsigned g_selfSent[kIndexCount], g_selfRecv[kIndexCount], g_selfDup[kIndexCount];
bool g_selfSeen[kIndexCount][kSelfMax];
std::uint64_t g_selfStartMs = 0, g_selfLastMs = 0;
bool g_selfDone = false;

bool SelftestOn() {
    static const bool on = SettingInt("KH2COOP_DEBUG", 0) == 1 && SettingInt("KH2COOP_RELIABLE_SELFTEST", 0) == 1;
    return on;
}

void SelftestLog(const char* what) {
    for (int i = 0; i < kIndexCount; ++i)
        if (g_selfSent[i] || g_selfRecv[i])
            LogLine("reliable selftest%s: to P%u sent %u, from P%u received %u (duplicates %u)", what, PlayerNumber(i), g_selfSent[i],
                PlayerNumber(i), g_selfRecv[i], g_selfDup[i]);
}

void SelftestFrame(std::uint64_t now) {
    if (!SelftestOn() || g_selfDone) return;
    int target = -1;
    if (NetLinkPartyOnline()) {
        const unsigned own = NetLinkPlayerId(), mask = NetLinkPartyMask();
        for (unsigned k = 1; k < 6 && target < 0; ++k) {
            const unsigned id = (own + k) % 6;
            if (mask & (1u << id)) target = static_cast<int>(id);
        }
    } else if (NetLinkPlayerCount() >= 2) {
        target = kReliablePeer;
    }
    if (target < 0) return;
    if (g_selfStartMs == 0) g_selfStartMs = g_selfLastMs = now;
    if (now - g_selfStartMs >= kSelfRunMs) {
        g_selfDone = true;
        SelftestLog(" done");
        return;
    }
    if (now - g_selfLastMs < kSelfEveryMs) return;
    g_selfLastMs = now;
    const int idx = IndexOf(target);
    if (idx < 0 || g_selfSent[idx] >= kSelfMax) return;
    SelfMsg m { kReliableSelftestTag, NetLinkPlayerId(), g_selfSent[idx], 0 };
    if (ReliableSendTo(target, &m, sizeof(m))) ++g_selfSent[idx];
}

}  // namespace

std::uint32_t ReliableOwnNonce() {
    if (g_ownNonce == 0) g_ownNonce = PickNonce();
    return g_ownNonce;
}

void ReliableRepickNonce() { g_ownNonce = PickNonce(); }

bool ReliableSendTo(int memberId, const void* payload, int n) {
    if (!payload || n <= 0 || n > kReliableMaxInner) return false;
    const int idx = IndexOf(memberId);
    if (idx < 0) return false;
    if (idx != kPeerIndex && (static_cast<unsigned>(idx) == NetLinkPlayerId() || !(NetLinkPartyMask() & (1u << idx)))) return false;
    Peer& p = g_peer[idx];
    if (p.peerNonce == 0 && p.held >= static_cast<unsigned>(kHeldMax)) return false;
    if (NoPeer(idx)) return false;
    const std::uint64_t now = GetTickCount64();
    const std::uint16_t slot = p.snd.NextSlot();
    p.snd.SetHeld(p.peerNonce == 0);  // held: the give-up clock starts at the first transmission
    const std::uint16_t seq = p.snd.Push(now, slot);
    DrainGivenUp(idx, p, now);  // before the ring slot is overwritten: an evicted oldest message shares this slot
    Slot& s = p.ring[slot];
    s.len = static_cast<std::uint16_t>(n);
    s.seq = seq;
    s.sentOnce = false;
    std::memcpy(s.bytes, payload, static_cast<std::size_t>(n));
    if (p.peerNonce == 0) ++p.held;
    else if (p.snd.InWindow(seq)) SendSlot(idx, p, slot, now);  // else ReliableFrame sends it once acks open the window
    return true;
}

bool ReliableSendNoted(const char* kind, int memberId, const void* payload, int n) {
    if (ReliableSendTo(memberId, payload, n)) return true;
    const int idx = IndexOf(memberId);
    if (idx >= 0 && NoPeer(idx)) return false;  // nobody to tell: not a fault
    const char* why = (!payload || n <= 0 || n > kReliableMaxInner) ? "bad size" : idx < 0 ? "no such member" : "not a member or queue full";
    const unsigned pn = idx < 0 ? 0u : PlayerNumber(idx);
    static std::uint64_t lastMs[64];  // a caller that retries every frame logs once a second per (kind, player)
    unsigned h = pn;
    for (const char* c = kind ? kind : "?"; *c; ++c) h = h * 31u + static_cast<unsigned char>(*c);
    std::uint64_t& last = lastMs[h & 63u];
    const std::uint64_t now = GetTickCount64();
    if (last != 0 && now - last < 1000) return false;
    last = now;
    LogLine("reliable: %s to P%u not queued (%s)", kind ? kind : "?", pn, why);
    char key[40];
    std::snprintf(key, sizeof(key), "nq:%.20s:P%u", kind ? kind : "?", pn);
    DesyncNote(desync::Domain::Link, key, "queued", "refused", idx < 0 ? 0 : static_cast<int>(pn) - 1, 0);
    return false;
}

bool ReliableBroadcast(const char* kind, const void* payload, int n) {
    if (!NetLinkPartyOnline()) return NoPeer(kPeerIndex) || ReliableSendNoted(kind, kReliablePeer, payload, n);
    bool all = true;
    const unsigned own = NetLinkPlayerId(), mask = NetLinkPartyMask();
    for (unsigned id = 0; id < 6; ++id)
        if (id != own && (mask & (1u << id)) && !ReliableSendNoted(kind, static_cast<int>(id), payload, n)) all = false;
    return all;
}

int ReliableWaiting(int memberId) {
    const int idx = IndexOf(memberId);
    if (idx < 0 || g_peer[idx].peerNonce == 0) return -1;
    if (idx != kPeerIndex && (static_cast<unsigned>(idx) == NetLinkPlayerId() || !(NetLinkPartyMask() & (1u << idx)))) return -1;
    return g_peer[idx].snd.Pending();
}

std::uint64_t ReliableOldestAt(int memberId) { return ReliableWaiting(memberId) > 0 ? g_peer[IndexOf(memberId)].snd.OldestAt() : 0; }

void ReliableBroadcastSpare(const char* kind, const void* payload, int n, int waiting) {
    for (int id = 0; id < (NetLinkPartyOnline() ? 6 : 1); ++id) {
        const int now = ReliableWaiting(id);
        if (now >= 0 && now < waiting) ReliableSendNoted(kind, id, payload, n);
    }
}

void ReliableFrame(std::uint64_t nowMs) {
    SelftestFrame(nowMs);
    const bool party = NetLinkPartyOnline();
    const unsigned own = NetLinkPlayerId();
    for (int idx = 0; idx < kIndexCount; ++idx) {
        if (party ? (idx == kPeerIndex || static_cast<unsigned>(idx) == own) : idx != kPeerIndex) continue;
        Peer& p = g_peer[idx];
        DrainGivenUp(idx, p, nowMs);
        if (p.peerNonce == 0) continue;  // the queue waits for the capability datagram (ReliableSetPeerNonce)
        std::uint16_t due[reliable::kMaxInFlight];
        const int n = p.snd.Due(nowMs, due, reliable::kMaxInFlight);
        for (int i = 0; i < n; ++i) SendSlot(idx, p, due[i], nowMs);
        if (p.ackPending && nowMs - p.lastAckMs >= kAckGapMs) Transmit(idx, p, nullptr, 0, 0, nowMs);
    }
    if (nowMs - g_statsAtMs >= kStatsMs) {
        if (g_statsAtMs != 0) {
            for (int idx = 0; idx < kIndexCount; ++idx) {
                const Peer& p = g_peer[idx];
                if (p.sent || p.resent || p.acked || p.givenUp || p.stale)
                    LogLine("reliable link: P%u sent %u resent %u acked %u given up %u stale %u srtt %u ms", PlayerNumber(idx), p.sent,
                        p.resent, p.acked, p.givenUp, p.stale, static_cast<unsigned>(p.snd.SrttMs()));
            }
            if (SelftestOn()) SelftestLog("");
        }
        g_statsAtMs = nowMs;
    }
}

void ReliableSetPeerNonce(int memberId, std::uint32_t nonce) {
    const int idx = IndexOf(memberId);
    if (idx < 0 || nonce == 0) return;
    Peer& p = g_peer[idx];
    if (p.peerNonce == nonce) return;
    if (p.peerNonce != 0) {  // a changed nonce: a new occupant; nothing of the old one carries over
        if (p.snd.Pending() > 0) LogLine("reliable: P%u is new: %d unacked messages for the game before it dropped", PlayerNumber(idx), p.snd.Pending());
        ResetIndex(p);
    }
    p.peerNonce = nonce;
    p.held = 0;
    p.snd.SetHeld(false);  // the queue is released: the in-window entries go out now, not at the next RTO
    const std::uint64_t now = GetTickCount64();
    std::uint16_t due[reliable::kMaxInFlight];
    const int n = p.snd.Due(now, due, reliable::kMaxInFlight);
    for (int i = 0; i < n; ++i) SendSlot(idx, p, due[i], now);
}

bool ReliableOnPacket(const unsigned char* buf, int n, int fromMember) {
    const int idx = IndexOf(fromMember);
    if (idx < 0) return false;
    std::uint32_t dst = 0;
    reliable::Header h {};
    const unsigned char* inner = nullptr;
    int innerLen = 0;
    if (!ReliableUnpack(buf, n, NetLinkBuild(), dst, h, inner, innerLen)) return false;
    Peer& p = g_peer[idx];
    if (!ReliableDstOk(dst, ReliableOwnNonce(), p.peerNonce)) {
        ++p.stale;  // for or from a game we do not know (yet): no ack, no apply; a live sender resends
        return true;
    }
    const std::uint64_t now = GetTickCount64();
    p.acked += static_cast<unsigned>(p.snd.OnAck(h.ackSeq, h.ackBits, now));
    if (innerLen == 0 || h.seq == 0) return true;
    if (p.rcv.Accept(h.seq)) NetLinkDispatchInner(inner, innerLen, static_cast<unsigned>(fromMember));
    p.ackPending = true;  // a duplicate is acked again too: our ack may be what was lost
    return true;
}

void ReliableForgetMember(int memberId) {
    const int idx = memberId == kReliablePeer ? kPeerIndex : memberId;
    if (idx < 0 || idx >= kIndexCount) return;
    Peer& p = g_peer[idx];
    p.snd.Reset();
    p.rcv.Reset();
    ResetIndex(p);  // the counters too
    p.peerNonce = 0;  // the next occupant's nonce is learned again from its capability datagram
    p.snd.SetHeld(true);
}

void ReliableSelftestOnPacket(const char* buf, int n, int fromMember) {
    if (!SelftestOn() || n != static_cast<int>(sizeof(SelfMsg))) return;
    SelfMsg m;
    std::memcpy(&m, buf, sizeof(m));
    const int idx = IndexOf(fromMember);
    if (idx < 0 || m.counter >= static_cast<std::uint32_t>(kSelfMax)) return;
    if (g_selfSeen[idx][m.counter]) ++g_selfDup[idx];
    else {
        g_selfSeen[idx][m.counter] = true;
        ++g_selfRecv[idx];
    }
}

}  // namespace kh2coop
