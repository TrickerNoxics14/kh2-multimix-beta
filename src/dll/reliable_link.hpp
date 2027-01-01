#pragma once
// Reliable link (wire v10): the reliable_rules.hpp channel on both link paths (the two-player peer and the party, end to
// end through the host relay). The pure wire helpers at the top have no windows.h.
//
// Wire: {u32 kReliableTag, u16 version, u32 build, u32 dstNonce, Header (8), u16 innerLen, inner[innerLen]}; 24 header
// bytes. innerLen 0 = ack only. The wrapper rides inside the payload.
#include <cstdint>
#include <cstring>

#include "reliable_rules.hpp"

namespace kh2coop {

constexpr std::uint32_t kReliableTag = 0x5032484B;  // "KH2P"
constexpr std::uint16_t kReliableVersion = 1;
constexpr std::uint32_t kReliableSelftestTag = 0x3132484B;  // "KH21": the KH2COOP_DEBUG selftest message
constexpr int kReliableWrapperBytes = 24;           // tag 4, version 2, build 4, dstNonce 4, Header 8, innerLen 2
constexpr int kReliableMaxInner = 1176;             // the 1200 byte world-part budget minus the wrapper
static_assert(kReliableMaxInner == 1200 - kReliableWrapperBytes, "wrapper budget");
constexpr int kReliablePeer = -1;                   // the two-player peer

// The dstNonce field names both ends, so a wrapper counts only between the two games that know each other now: one from a
// restarted sender whose new nonce we have not heard yet would otherwise be taken for a repeat of its old numbers and acked.
constexpr std::uint32_t ReliableAddress(std::uint32_t dstNonce, std::uint32_t srcNonce) { return dstNonce ^ (srcNonce * 0x9E3779B1u); }
// The two-player link with no peer: its nonce unknown and nothing heard from it lately. A message for it is not held (it
// would be replayed to whoever joins first); a peer that is there but has not announced its nonce yet keeps the queue.
constexpr std::uint32_t kPeerHeardMs = 10000;
constexpr bool ReliableNobodyThere(std::uint32_t peerNonce, std::uint32_t peerAgeMs) {
    return peerNonce == 0 && peerAgeMs >= kPeerHeardMs;
}
constexpr bool ReliableDstOk(std::uint32_t field, std::uint32_t ownNonce, std::uint32_t peerNonce) {
    return ownNonce != 0 && peerNonce != 0 && field == ReliableAddress(ownNonce, peerNonce);
}

inline bool ReliablePack(const reliable::Header& h, std::uint32_t build, std::uint32_t dstNonce, const void* inner,
                         int innerLen, unsigned char* out, int cap, int& size) {
    if (innerLen < 0 || innerLen > kReliableMaxInner || (innerLen > 0 && !inner)) return false;
    const int total = kReliableWrapperBytes + innerLen;
    if (!out || cap < total) return false;
    const std::uint16_t len = static_cast<std::uint16_t>(innerLen);
    std::memcpy(out + 0, &kReliableTag, 4);
    std::memcpy(out + 4, &kReliableVersion, 2);
    std::memcpy(out + 6, &build, 4);
    std::memcpy(out + 10, &dstNonce, 4);
    std::memcpy(out + 14, &h, 8);
    std::memcpy(out + 22, &len, 2);
    if (innerLen > 0) std::memcpy(out + kReliableWrapperBytes, inner, static_cast<std::size_t>(innerLen));
    size = total;
    return true;
}

// False on a wrong tag, version or build, or a length that does not fit. The nonce is returned, not judged.
inline bool ReliableUnpack(const unsigned char* buf, int n, std::uint32_t build, std::uint32_t& dstNonce,
                           reliable::Header& h, const unsigned char*& inner, int& innerLen) {
    if (!buf || n < kReliableWrapperBytes) return false;
    std::uint32_t tag, b;
    std::uint16_t ver, len;
    std::memcpy(&tag, buf + 0, 4);
    std::memcpy(&ver, buf + 4, 2);
    std::memcpy(&b, buf + 6, 4);
    if (tag != kReliableTag || ver != kReliableVersion || b != build) return false;
    std::memcpy(&dstNonce, buf + 10, 4);
    std::memcpy(&h, buf + 14, 8);
    std::memcpy(&len, buf + 22, 2);
    if (len > kReliableMaxInner || kReliableWrapperBytes + static_cast<int>(len) > n) return false;
    inner = buf + kReliableWrapperBytes;
    innerLen = len;
    return true;
}

// The kind of the message in a wrapper: 0 = none, only acks; kReliableTag = a wrapper we can't read.
inline std::uint32_t ReliableInnerKind(const unsigned char* buf, int n, std::uint32_t build) {
    std::uint32_t dst = 0, kind = 0;
    reliable::Header h {};
    const unsigned char* inner = nullptr;
    int len = 0;
    if (!ReliableUnpack(buf, n, build, dst, h, inner, len) || (len > 0 && len < 4)) return kReliableTag;
    if (len > 0) std::memcpy(&kind, inner, 4);
    return kind;
}

// ---- the link (reliable_link.cpp) ----
// memberId 0-5 = party member, kReliablePeer = the two-player peer (outside a party every id means the peer).
// False: bad size, not a member, no two-player peer there, or the queue for a member of unknown nonce is full.
bool ReliableSendTo(int memberId, const void* payload, int n);
// The senders of must-arrive kinds never lose a refused send silently: ReliableSendNoted is ReliableSendTo plus, on false, one
// log line `reliable: <kind> to P<n> not queued (<why>)` and a Link DesyncNote; the caller still gets the bool to keep the
// record pending where it can retry. ReliableBroadcast does that per present member and returns true when every one queued.
bool ReliableSendNoted(const char* kind, int memberId, const void* payload, int n);
// For what may be missed: skips a member with `waiting` or more unacked messages, so a member who answers nothing (a load) does
// not push chests and story out of the queue.
int ReliableWaiting(int memberId);                   // unacked messages for this member, -1 = not there
std::uint64_t ReliableOldestAt(int memberId);        // since when the oldest of them waits, 0 = none
void ReliableBroadcastSpare(const char* kind, const void* payload, int n, int waiting);
bool ReliableBroadcast(const char* kind, const void* payload, int n);  // one reliable send per present member (none = true)
void ReliableFrame(std::uint64_t nowMs);             // every frame, after the incoming datagrams: give-ups, resends, acks, stats
std::uint32_t ReliableOwnNonce();                    // our random nonzero link nonce (new per session / restart)
void ReliableRepickNonce();                          // a new session or restart: pick a new one
// The destination's nonce as learned from its capability datagram: the first value releases the queue, a changed value
// is a new occupant (the index is reset first).
void ReliableSetPeerNonce(int memberId, std::uint32_t nonce);
// A kReliableTag datagram (the whole payload) from `fromMember` (the original sender). True when handled.
bool ReliableOnPacket(const unsigned char* buf, int n, int fromMember);
void ReliableForgetMember(int memberId);             // the member's slot got a new generation: both ends reset
// KH2COOP_DEBUG selftest receipt (KH2COOP_RELIABLE_SELFTEST=1): counts a kRxDebugSelftest message.
void ReliableSelftestOnPacket(const char* buf, int n, int fromMember);

}  // namespace kh2coop
