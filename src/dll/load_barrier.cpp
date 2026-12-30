// Room-load barrier.
//
// When the host begins loading a room it keeps announcing the destination. The other game starts the same load
// on its own. Whoever finishes first reports "not ready" from the load task's polling call until the other side
// has caught up or a timeout runs out, so that scenes start at the same moment on every machine. If nobody else is
// standing in a room there is nothing to wait for and the load is never held.

#include "load_barrier.hpp"

#include <windows.h>
#include <intrin.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "follow.hpp"
#include "load_follow_rules.hpp"
#include "puppet.hpp"
#include "skip_sync.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

// ---- addresses (relative to the exe image base) ----
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;   // world, room, door, pad, then three u16 program ids
constexpr std::uintptr_t kInField = ::kh2coop::offsets::kInField;   // zero while a room is being loaded

constexpr std::uintptr_t kPollFnRva = 0x156770;
constexpr std::uint8_t kPollFnBytes[8] = {0x0F, 0xB6, 0x05, 0x41, 0x10, 0x5C, 0x00, 0xC3};
constexpr std::uintptr_t kPollCallSiteA = 0x1528E4;  // the two call sites in the load task that we care about
constexpr std::uintptr_t kPollCallSiteB = 0x1528FF;

// ---- timing ----
// A friend that says nothing at all this long counts as settled (its packets lost, or its game not running our frame).
// 2.5 s (was 1 s): a slow PC's reply in a heavy load came after the old grace and the host went in without it.
constexpr ULONGLONG kReplyGraceMs = 2500;
constexpr int kGoBurst = 30;
// A friend still in its cutscene when the host loads waits this long for its own script to move it there too (was
// 2 s: a friend one cutscene behind often needed 2-4 s). Kept under the hold limit (5 s by default).
constexpr ULONGLONG kCutsceneMoveMs = 4000;

// ---- wire format ----
constexpr std::uint32_t kWireMagic = 0x4C32484B;  // bytes "KH2L"
constexpr std::uint16_t kWireVersion = 1;

enum Msg : std::uint8_t { MsgLoading = 1, MsgAck = 2, MsgNack = 3, MsgReady = 4, MsgGo = 5 };

#pragma pack(push, 1)
struct WirePacket {
    std::uint32_t tag;
    std::uint16_t ver;
    std::uint32_t buildId;
    std::uint8_t type;
    std::uint8_t needMask;
    std::uint16_t serial;
    std::uint8_t worldId;
    std::uint8_t roomId;
    std::uint8_t doorId;
    std::uint8_t spare;
    std::uint16_t progs[3];
};
#pragma pack(pop)
static_assert(sizeof(WirePacket) == 24, "KH2L packet must be 24 bytes");
static_assert(offsetof(WirePacket, type) == 10, "type offset");
static_assert(offsetof(WirePacket, serial) == 12, "serial offset");
static_assert(offsetof(WirePacket, progs) == 18, "progs offset");

struct Target {
    std::uint8_t world = 0xFF;
    std::uint8_t room = 0;
    std::uint8_t door = 0;
    std::uint16_t programs[3] = {0, 0, 0};
};

// ---- state ----
struct HostSide {
    bool prevLoading = false;
    Target target;
    bool engaged = false;
    bool sawAck = false, sawNack = false, sawReady = false;
    std::uint8_t ackMask = 0, nackMask = 0, readyMask = 0, silentMask = 0;
    ULONGLONG startedAt = 0;
    ULONGLONG localReadyAt = 0;
    int goRemaining = 0;
    unsigned releases = 0;
    // Latency measurement (room-follow-latency A1): ms from the game's request to our detecting the load (-1: no request
    // seen for this room), and whether this load's first announce has been logged.
    long long requestToDetectMs = -1;
    bool announceLogged = false;
};

struct GuestSide {
    std::uint16_t serial = 0;
    bool haveSerial = false;
    Target target;
    std::uint8_t reply = 0;
    bool holding = false, goReceived = false, awaitingOwnMove = false, awaitingWindow = false;
    ULONGLONG lastHeard = 0, holdStart = 0, repliedAt = 0;
};

bool gEnabled = false;
bool gIsHost = false;
int gHoldLimitMs = 5000;
bool gLatencyLog = true;  // KH2COOP_LATENCY_LOG: the request-to-announce line (follow.cpp has the friend's)
std::uint16_t gSerial = 0;
std::uint64_t gTicks = 0;
std::uint8_t gNeedMask = 0;
HostSide gHost;
GuestSide gGuest;

using PollFn = std::uint8_t(__fastcall*)();
PollFn gPollOriginal = nullptr;

// ---- reading the game ----
std::uint8_t PeekU8(std::uintptr_t rva) {
    return *reinterpret_cast<const volatile std::uint8_t*>(GameBase() + rva);
}

std::uint16_t PeekU16(std::uintptr_t rva) {
    return *reinterpret_cast<const volatile std::uint16_t*>(GameBase() + rva);
}

bool RoomIsLive() { return PeekU8(kInField) != 0; }

Target CurrentTarget() {
    Target t;
    t.world = PeekU8(kNow);
    t.room = PeekU8(kNow + 1);
    t.door = PeekU8(kNow + 2);
    for (int i = 0; i < 3; ++i) t.programs[i] = PeekU16(kNow + 4 + 2 * i);
    return t;
}

// The door is deliberately not part of the comparison.
bool SameTarget(const Target& x, const Target& y) {
    if (x.world != y.world || x.room != y.room) return false;
    return x.programs[0] == y.programs[0] && x.programs[1] == y.programs[1] && x.programs[2] == y.programs[2];
}

unsigned long long Wide(ULONGLONG v) { return static_cast<unsigned long long>(v); }

void Transmit(std::uint8_t type, std::uint16_t serial, const Target& t) {
    WirePacket pkt;
    std::memset(&pkt, 0, sizeof(pkt));
    pkt.tag = kWireMagic;
    pkt.ver = kWireVersion;
    pkt.buildId = NetLinkBuild();
    pkt.type = type;
    pkt.needMask = gNeedMask;
    pkt.serial = serial;
    pkt.worldId = t.world;
    pkt.roomId = t.room;
    pkt.doorId = t.door;
    pkt.spare = 0;
    for (int i = 0; i < 3; ++i) pkt.progs[i] = t.programs[i];
    NetLinkSendRaw(&pkt, static_cast<int>(sizeof(pkt)));
}

bool InPartyMode() { return NetLinkPlayerCount() >= 3; }

// ======================= host side =======================

// Who the host waits for: every friend whose game is in a world right now (fresh pose, not the title). It used to be
// only a friend standing in a room (with its Sora), so in a cutscene chain, where every game is in a cutscene, nobody
// was waited for ("no party peers in a room") and the slowest game came in late. A friend in a cutscene answers too
// (it waits for its own cutscene to move it, see kCutsceneMoveMs); one that can't follow says so; the host never waits
// longer than the hold limit either way.
bool InAWorld(const PeerPose& pose) { return pose.world != 0xFF; }

// A friend counts when its last pose came within this long. A friend whose game is still busy in its own load sends no
// pose, so a short window (500 ms) would leave the slower of two friends out of the need mask: it ignores the host's
// loading notice ("not in the mask") and loads the room on its own, out of step with the party. The reply grace and the
// hold limit still let the host go in without a friend that really is gone.
constexpr unsigned kNeedPoseMs = 5000;

bool PeerStandsInRoom() {
    PeerPose pose{};
    if (!NetLinkPeerRecent(pose, kNeedPoseMs)) return false;
    return InAWorld(pose);
}

std::uint8_t PartyInRoomMask() {
    std::uint8_t bits = 0;
    const unsigned total = NetLinkPlayerCount();
    const unsigned limit = (total > 8) ? 8 : total;
    for (unsigned slot = 1; slot < limit; ++slot) {
        PeerPose pose{};
        if (!NetLinkPlayerRecent(slot, pose, kNeedPoseMs)) continue;
        if (InAWorld(pose)) bits = static_cast<std::uint8_t>(bits | (1u << slot));
    }
    return bits;
}

void HostLetGo(const char* reason) {
    const ULONGLONG t = GetTickCount64();
    const ULONGLONG heldFor = gHost.localReadyAt ? t - gHost.localReadyAt : 0;
    LogLine("load barrier: released 0x%02X/0x%02X (load #%u): %s; held %llu ms, load to release %llu ms",
        gHost.target.world, gHost.target.room, static_cast<unsigned>(gSerial), reason, Wide(heldFor),
        Wide(t - gHost.startedAt));
    gHost.engaged = false;
    gHost.localReadyAt = 0;
    gHost.goRemaining = kGoBurst;
    ++gHost.releases;
}

// Party flavour of the hold decision.
void HostDecideParty(ULONGLONG t) {
    if (t - gHost.startedAt >= kReplyGraceMs) {
        const std::uint8_t replied = static_cast<std::uint8_t>(gHost.ackMask | gHost.nackMask | gHost.readyMask);
        const std::uint8_t unheard = static_cast<std::uint8_t>(gNeedMask & ~replied);
        if (unheard != 0 && (gHost.silentMask & unheard) == 0) {
            gHost.silentMask = static_cast<std::uint8_t>(gHost.silentMask | unheard);
            LogLine("load barrier: no reply from party mask %#x within %llu ms", static_cast<unsigned>(unheard),
                Wide(kReplyGraceMs));
        }
    }
    const std::uint8_t settled = static_cast<std::uint8_t>(gHost.readyMask | gHost.nackMask | gHost.silentMask);
    if ((settled & gNeedMask) == gNeedMask) {
        const bool everyoneReady = (gHost.readyMask & gNeedMask) == gNeedMask;
        HostLetGo(everyoneReady ? "all party members are ready"
                                : "all other party members are ready, unable, or timed out");
        return;
    }
    if (t - gHost.localReadyAt >= static_cast<ULONGLONG>(gHoldLimitMs))
        HostLetGo("time limit, going in without every party response");
}

// Two-player flavour of the hold decision.
void HostDecidePair(ULONGLONG t) {
    if (gHost.sawReady) {
        HostLetGo("the friend is ready");
        return;
    }
    if (gHost.sawNack) {
        HostLetGo("the friend can't follow right now");
        return;
    }
    if (!gHost.sawAck && t - gHost.startedAt >= kReplyGraceMs) {
        HostLetGo("no answer from the friend");
        return;
    }
    if (t - gHost.localReadyAt >= static_cast<ULONGLONG>(gHoldLimitMs)) HostLetGo("time limit, going in alone");
}

bool HostShouldHold() {
    if (!gHost.engaged) return false;
    const ULONGLONG t = GetTickCount64();

    if (gHost.localReadyAt == 0) {
        gHost.localReadyAt = t;
        const char* status;
        if (gHost.sawReady)
            status = "is ready too";
        else if (gHost.sawNack)
            status = "can't follow";
        else if (gHost.sawAck)
            status = "is still loading: waiting";
        else
            status = "hasn't answered yet: waiting";
        LogLine("load barrier: our room 0x%02X/0x%02X is ready after %llu ms; the friend %s", gHost.target.world,
            gHost.target.room, Wide(t - gHost.startedAt), status);
    }

    if (InPartyMode())
        HostDecideParty(t);
    else
        HostDecidePair(t);
    return gHost.engaged;
}

void HostTick() {
    const bool loadingNow = !RoomIsLive();
    const Target cur = CurrentTarget();

    const bool newLoad = loadingNow && cur.world != 0xFF && (!gHost.prevLoading || !SameTarget(cur, gHost.target));
    if (newLoad) {
        gHost.target = cur;
        ++gSerial;
        const bool party = InPartyMode();
        if (party) {
            gNeedMask = PartyInRoomMask();
            gHost.engaged = (gNeedMask != 0);
            gHost.ackMask = gHost.nackMask = gHost.readyMask = gHost.silentMask = 0;
        } else {
            gNeedMask = 0;
            gHost.engaged = PeerStandsInRoom();
        }
        gHost.sawAck = gHost.sawNack = gHost.sawReady = false;
        gHost.startedAt = GetTickCount64();
        gHost.localReadyAt = 0;
        gHost.goRemaining = 0;
        gHost.announceLogged = false;
        {
            std::uint64_t sinceRequest = 0;
            gHost.requestToDetectMs = RoomFollowRequestAgeMs(cur.world, cur.room, 15000, &sinceRequest)
                ? static_cast<long long>(sinceRequest) : -1LL;
        }

        const char* suffix;
        if (gHost.engaged)
            suffix = party ? "; telling the party" : "; telling the friend";
        else
            suffix = party ? "; no party peers in a room: no waiting" : "; the friend isn't in a room: no waiting";
        LogLine("load barrier: loading world 0x%02X room 0x%02X (programs %u/%u/%u, load #%u)%s (need mask %#x)",
            gHost.target.world, gHost.target.room, static_cast<unsigned>(gHost.target.programs[0]),
            static_cast<unsigned>(gHost.target.programs[1]), static_cast<unsigned>(gHost.target.programs[2]),
            static_cast<unsigned>(gSerial), suffix, static_cast<unsigned>(gNeedMask));
    }
    gHost.prevLoading = loadingNow;

    if (gHost.engaged && (gTicks % 3) == 0) {
        Transmit(MsgLoading, gSerial, gHost.target);
        if (!gHost.announceLogged) {
            gHost.announceLogged = true;
            std::uint64_t sinceRequest = 0;
            const bool seen = gHost.requestToDetectMs >= 0 &&
                RoomFollowRequestAgeMs(gHost.target.world, gHost.target.room, 15000, &sinceRequest);
            if (gLatencyLog)
                LogLine("load barrier: latency: host request-to-announce ms=%lld detect=%lld load=%u",
                    seen ? static_cast<long long>(sinceRequest) : -1LL, gHost.requestToDetectMs, static_cast<unsigned>(gSerial));
        }
    }
    if (gHost.goRemaining > 0) {
        Transmit(MsgGo, gSerial, gHost.target);
        --gHost.goRemaining;
    }
}

// Records a party member's reply in the matching mask and logs the first time it is seen.
void HostNotePartyReply(const WirePacket& pkt, unsigned sender, std::uint8_t bit, unsigned long long sinceMs) {
    switch (pkt.type) {
        case MsgAck:
            if ((gHost.ackMask & bit) == 0) {
                gHost.ackMask = static_cast<std::uint8_t>(gHost.ackMask | bit);
                LogLine("load barrier: P%u is loading too (%llu ms after our load started)", sender + 1, sinceMs);
            }
            break;
        case MsgNack:
            if ((gHost.nackMask & bit) == 0) {
                gHost.nackMask = static_cast<std::uint8_t>(gHost.nackMask | bit);
                LogLine("load barrier: P%u can't follow this load right now", sender + 1);
            }
            break;
        case MsgReady:
            if ((gHost.readyMask & bit) == 0) {
                gHost.readyMask = static_cast<std::uint8_t>(gHost.readyMask | bit);
                gHost.ackMask = static_cast<std::uint8_t>(gHost.ackMask | bit);
                LogLine("load barrier: P%u is ready (%llu ms after our load started)", sender + 1, sinceMs);
            }
            break;
        default:
            break;
    }
}

void HostHear(const WirePacket& pkt) {
    if (!gHost.engaged || pkt.serial != gSerial) return;
    const unsigned long long sinceMs = Wide(GetTickCount64() - gHost.startedAt);

    if (InPartyMode()) {
        const unsigned sender = NetLinkReceivePlayerId();
        const unsigned total = NetLinkPlayerCount();
        if (sender == 0 || sender >= total || sender >= 8) return;
        const std::uint8_t bit = static_cast<std::uint8_t>(1u << sender);
        if ((gNeedMask & bit) == 0) return;

        HostNotePartyReply(pkt, sender, bit, sinceMs);
        gHost.sawAck = (gHost.ackMask & gNeedMask) == gNeedMask;
        gHost.sawNack = (gHost.nackMask & gNeedMask) != 0;
        gHost.sawReady = (gHost.readyMask & gNeedMask) == gNeedMask;
        return;
    }

    switch (pkt.type) {
        case MsgAck:
            if (!gHost.sawAck) {
                gHost.sawAck = true;
                LogLine("load barrier: the friend is loading it too (%llu ms after our load started)", sinceMs);
            }
            break;
        case MsgNack:
            if (!gHost.sawNack) {
                gHost.sawNack = true;
                LogLine("load barrier: the friend can't follow this load right now");
            }
            break;
        case MsgReady:
            if (!gHost.sawReady) {
                gHost.sawReady = true;
                gHost.sawAck = true;
                LogLine("load barrier: the friend's room is ready (%llu ms after our load started)", sinceMs);
            }
            break;
        default:
            break;
    }
}

// ======================= guest side =======================

void GuestHearLoading(const WirePacket& pkt) {
    if (InPartyMode() && pkt.needMask != 0) {
        const std::uint8_t myBit = static_cast<std::uint8_t>(1u << NetLinkPlayerId());
        if ((pkt.needMask & myBit) == 0) return;
    }

    const ULONGLONG t = GetTickCount64();

    if (gGuest.haveSerial && pkt.serial == gGuest.serial) {
        gGuest.lastHeard = t;
        Transmit(gGuest.reply, gGuest.serial, gGuest.target);
        return;
    }

    Target dest;
    dest.world = pkt.worldId;
    dest.room = pkt.roomId;
    dest.door = pkt.doorId;
    for (int i = 0; i < 3; ++i) dest.programs[i] = pkt.progs[i];

    gGuest.haveSerial = true;
    gGuest.serial = pkt.serial;
    gGuest.target = dest;
    gGuest.lastHeard = t;
    gGuest.holding = gGuest.goReceived = gGuest.awaitingOwnMove = gGuest.awaitingWindow = false;
    gGuest.repliedAt = t;

    const char* reason = nullptr;
    // The same number as the last message returned above; a number we followed earlier (a resend after a later load) or
    // the load a pose follow just did is not new: no second reload (load_follow::HostLoadIsNew).
    const bool hostLoadIsNew = RoomFollowLoadIsNew(gGuest.serial, dest.world, dest.room);
    const int outcome = RoomFollowLoadNow(dest.world, dest.room, dest.door, dest.programs, hostLoadIsNew, &reason);
    if (outcome == 1 || outcome == 2 || outcome == 3 || outcome == 4) RoomFollowNoteLoad(gGuest.serial);
    const unsigned num = static_cast<unsigned>(gGuest.serial);

    switch (outcome) {
        case 4:
            gGuest.reply = MsgAck;
            gGuest.awaitingWindow = true;
            Transmit(MsgAck, gGuest.serial, gGuest.target);
            LogLine("load barrier: the host is loading world 0x%02X room 0x%02X (load #%u) while our item window is up: "
                "the host waits while it ends (up to %d ms)",
                dest.world, dest.room, num, gHoldLimitMs);
            break;
        case 3:
            gGuest.reply = MsgAck;
            gGuest.awaitingOwnMove = true;
            Transmit(MsgAck, gGuest.serial, gGuest.target);
            LogLine("load barrier: the host is loading world 0x%02X room 0x%02X (load #%u) while our cutscene runs: "
                "waiting up to %llu ms for it to move us too",
                dest.world, dest.room, num, Wide(kCutsceneMoveMs));
            break;
        case 2:
            gGuest.reply = MsgAck;
            Transmit(MsgAck, gGuest.serial, gGuest.target);
            Transmit(MsgReady, gGuest.serial, gGuest.target);
            gGuest.goReceived = true;
            // RoomFollowLoadNow returns 2 only when load_follow::Decide says AlreadyThere.
            LogLine("load barrier: the host reloads 0x%02X/0x%02X; we're already there (load #%u)", dest.world,
                dest.room, num);
            break;
        default: {
            const bool following = (outcome == 1);
            gGuest.reply = following ? MsgAck : MsgNack;
            Transmit(gGuest.reply, gGuest.serial, gGuest.target);
            const char* detail = following ? "loading it too; we'll wait for each other"
                                           : (reason ? reason : "can't follow");
            LogLine("load barrier: the host is loading world 0x%02X room 0x%02X (load #%u): %s", dest.world, dest.room,
                num, detail);
            break;
        }
    }
}

void GuestHear(const WirePacket& pkt) {
    if (InPartyMode() && NetLinkReceivePlayerId() != 0) return;

    if (pkt.type == MsgLoading) {
        GuestHearLoading(pkt);
        return;
    }
    if (pkt.type != MsgGo) return;
    if (!(gGuest.haveSerial && pkt.serial == gGuest.serial && !gGuest.goReceived)) return;

    gGuest.goReceived = true;
    LogLine("load barrier: GO from the host%s", gGuest.holding ? "" : " (we weren't holding yet)");
    if (gGuest.holding) LogLine("load barrier: released after holding %llu ms", Wide(GetTickCount64() - gGuest.holdStart));
    gGuest.holding = false;
}

bool GuestShouldHold() {
    if (!gGuest.haveSerial || gGuest.reply != MsgAck || gGuest.goReceived) return false;
    const Target cur = CurrentTarget();
    if (cur.world != gGuest.target.world || cur.room != gGuest.target.room) return false;

    const ULONGLONG t = GetTickCount64();
    if (!gGuest.holding) {
        gGuest.holding = true;
        gGuest.holdStart = t;
        LogLine("load barrier: our room 0x%02X/0x%02X is ready; waiting for the host (load #%u)", gGuest.target.world,
            gGuest.target.room, static_cast<unsigned>(gGuest.serial));
    }
    const ULONGLONG waitedMs = t - gGuest.holdStart;
    if (load_follow::SilentHostEndsHold(gGuest.holding, t - gGuest.lastHeard, waitedMs) ||
        waitedMs >= static_cast<ULONGLONG>(gHoldLimitMs) + 1000) {
        LogLine("load barrier: no GO from the host after %llu ms: going in", Wide(waitedMs));
        gGuest.goReceived = true;
        gGuest.holding = false;
        return false;
    }
    return true;
}

void GuestTick() {
    const ULONGLONG t = GetTickCount64();

    if (gGuest.holding && (gTicks % 2) == 0) Transmit(MsgReady, gGuest.serial, gGuest.target);

    if (gGuest.awaitingWindow) {
        const ULONGLONG waited = t - gGuest.repliedAt;
        const char* reason = nullptr;
        const int outcome = RoomFollowLoadNow(gGuest.target.world, gGuest.target.room, gGuest.target.door,
                                          gGuest.target.programs, true, &reason);
        if (outcome == 4 && waited < static_cast<ULONGLONG>(gHoldLimitMs)) return;
        gGuest.awaitingWindow = false;
        if (outcome == 1) {
            LogLine("load barrier: our item window is gone after %llu ms: loading it now (load #%u)", Wide(waited),
                static_cast<unsigned>(gGuest.serial));
        } else if (outcome == 2) {
            Transmit(MsgReady, gGuest.serial, gGuest.target);
            gGuest.goReceived = true;
            LogLine("load barrier: our item window is gone; we're already there (load #%u)",
                static_cast<unsigned>(gGuest.serial));
        } else {
            gGuest.reply = MsgNack;
            gGuest.goReceived = true;
            Transmit(MsgNack, gGuest.serial, gGuest.target);
            LogLine("load barrier: can't follow after our item window (%llu ms): %s; the host goes in alone",
                Wide(waited), reason ? reason : "?");
        }
    }

    if (gGuest.awaitingOwnMove) {
        const Target cur = CurrentTarget();
        const bool arrived = !RoomIsLive() && cur.world == gGuest.target.world && cur.room == gGuest.target.room;
        if (arrived) {
            gGuest.awaitingOwnMove = false;
            LogLine("load barrier: our cutscene moved us there too (load #%u)", static_cast<unsigned>(gGuest.serial));
        } else if (t - gGuest.repliedAt > kCutsceneMoveMs) {
            gGuest.awaitingOwnMove = false;
            gGuest.goReceived = true;
            // No Ready is sent for this load by the late-loaded friend: the host's wait for Ready ends by its own timeout,
            // so the host has gone in alone by now and a Ready for a load it has finished would only be ignored.
            // A freeze that is not the host's own scene is not worth waiting for any longer (a friend can stay
            // behind for ~55 s): load the host's room now, late, instead of leaving the host alone.
            load_follow::LoadInputs in = {};
            RoomFollowFreezeState(&in.weAreFrozen, &in.frozenByHostScene, &in.frozenMs);
            in.hostLoadIsNew = true;  // we never followed this load (outcome 3 held us); Decide says whether the freeze is over
            if (load_follow::Decide(in) == load_follow::Act::Reload) {
                const char* reason = nullptr;
                const int outcome = RoomFollowLoadNow(gGuest.target.world, gGuest.target.room, gGuest.target.door,
                                                  gGuest.target.programs, true, &reason);
                if (outcome == 1) {
                    LogLine("load barrier: our freeze (%u ms) isn't the host's scene: loading 0x%02X/0x%02X now, late (load #%u)",
                        static_cast<unsigned>(in.frozenMs), gGuest.target.world, gGuest.target.room,
                        static_cast<unsigned>(gGuest.serial));
                    return;
                }
            }
            gGuest.reply = MsgNack;
            Transmit(MsgNack, gGuest.serial, gGuest.target);
            LogLine("load barrier: our cutscene didn't move us within %llu ms: the host goes in alone",
                Wide(kCutsceneMoveMs));
            // Our copy of the scene would stay up with the host gone and our Skip Scene refused: end it ourselves.
            char why[64];
            std::snprintf(why, sizeof(why), "the host loaded 0x%02X/0x%02X", gGuest.target.world, gGuest.target.room);
            SkipShareHostLeftScene(why);
        }
    }
}

// ======================= hook =======================

std::uint8_t __fastcall PollDetour() {
    const std::uint8_t original = gPollOriginal();
    if (original == 0) return original;

    const std::uintptr_t site = reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - GameBase();
    if (site != kPollCallSiteA && site != kPollCallSiteB) return original;

    const bool hold = gIsHost ? HostShouldHold() : GuestShouldHold();
    return hold ? 0 : original;
}

// Frame work runs under a structured-exception guard; this function owns no objects with destructors.
void RunTickGuarded() {
    __try {
        if (gIsHost)
            HostTick();
        else
            GuestTick();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

}  // namespace

void LoadGateInit(bool host) {
    gEnabled = SettingInt("KH2COOP_LOAD_BARRIER", 1) == 1 && SettingInt("KH2COOP_WORLD_SYNC", 1) == 1;
    gHoldLimitMs = SettingInt("KH2COOP_LOAD_BARRIER_MS", 5000);
    gLatencyLog = SettingInt("KH2COOP_LATENCY_LOG", 1) == 1;
    gSerial = static_cast<std::uint16_t>(GetTickCount64() * 7);
    if (!gEnabled) return;

    const bool hooked = InstallHook(kPollFnRva, kPollFnBytes, sizeof(kPollFnBytes),
                                     reinterpret_cast<void*>(&PollDetour), reinterpret_cast<void**>(&gPollOriginal),
                                     "room ready (load barrier)");
    if (!hooked) {
        gEnabled = false;
        return;
    }
    LoadGateSetRole(host);
}

void LoadGateSetRole(bool host) {
    if (!gEnabled) return;
    gIsHost = host;
    // Both sides start from a clean slate: nothing held, nothing heard.
    gNeedMask = 0;
    gHost = HostSide();
    gGuest = GuestSide();
    LogLine("load barrier: on (%s): both games leave a room load together; longest wait %d ms",
        host ? "host" : "friend", gHoldLimitMs);
}

bool LoadGateHeld() { return gEnabled && (gIsHost ? gHost.engaged : gGuest.holding); }

void LoadGateFrame() {
    if (!gEnabled) return;
    ++gTicks;
    RunTickGuarded();
}

void LoadGateOnPacket(const char* buf, int n) {
    if (!gEnabled || n != static_cast<int>(sizeof(WirePacket))) return;
    WirePacket pkt;
    std::memcpy(&pkt, buf, sizeof(pkt));
    // Only KH2L packets are routed here, so the tag is not checked again.
    if (pkt.ver != kWireVersion || pkt.buildId != NetLinkBuild()) return;
    if (gIsHost)
        HostHear(pkt);
    else
        GuestHear(pkt);
}

}  // namespace kh2coop
