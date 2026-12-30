#include "party_players.hpp"

#include <windows.h>

#include <cstdio>

#include "avatar_link.hpp"
#include "common.hpp"
#include "downed.hpp"
#include "form_look.hpp"
#include "freed_actor_rules.hpp"
#include "party_link.hpp"

namespace kh2coop {
namespace {

constexpr int kMaxPeers = kPartyPlayerCount - 1;  // the other players: the canonical one and the extra ones
constexpr DWORD kPoseStaleMs = 600;

struct RemoteActor {
    int peerId = -1;
    std::uintptr_t actor = 0;
    PeerPose pose{};
    ULONGLONG poseAt = 0;
    std::uint16_t room = 0xFFFF;
    bool loadBorn = false;  // registered while a room was loading (the room-ready byte 0): this load's copy
};

// While a room loads (the room-ready byte exe+0x9BA8D0 is 0), the actors registered before that load are the ones its
// teardown frees; reloading the same room keeps the room bytes, so PartyPlayersFrame's room check doesn't see it, and the
// game's file layout runs inside the load. Without this, form_look.cpp SnapshotWeaponPointers reads a friend's freed
// copy.
bool RoomLoadingNow() {
    __try {
        return *reinterpret_cast<const volatile std::uint8_t*>(GameBase() + 0x9BA8D0) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

RemoteActor g_remote[kMaxPeers];

// A copy that stands in the bind pose (a T-pose, without its Keyblade), which a quick room round trip can leave behind.
// Logged once per copy: shown for 1 s of running world with no motion at all (+0x180 below 0: the bind pose), or playing
// a motion its sets lack, or with no motion set (+0x158); with whether form_look holds it and its Keyblade (+0xD60). A
// stopped motion clock alone is no sign (a finished motion holds its last frame).
struct PoseWatch {
    std::uintptr_t actor = 0;
    float clock = 0;
    unsigned still = 0;
    bool logged = false;
};
PoseWatch g_poseWatch[kMaxPeers];
constexpr unsigned kStillFrames = 60;

// Our own Sora's motion clock moved since the last frame: the world runs (no menu or pause holds every clock).
float g_ownClock = 0;
bool g_worldRan = false;
void NoteWorldRuns() {
    __try {
        const std::uintptr_t sora = *reinterpret_cast<const volatile std::uintptr_t*>(GameBase() + 0x2A171C8);
        const float clock = sora ? *reinterpret_cast<const volatile float*>(sora + 0x19C) : g_ownClock;
        g_worldRan = clock != g_ownClock;
        g_ownClock = clock;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_worldRan = false;
    }
}

void WatchCopyPose(const RemoteActor& remote, PoseWatch& w) {
    if (w.actor != remote.actor) w = PoseWatch{remote.actor};
    if (!remote.actor || w.logged || ProxyCopyHidden(remote.actor)) return;
    // A held copy's sets name the old files until the layout is repaired; ProxyHasMotion below would read them.
    if (FormSkinReadSkipped(remote.actor, "the pose watch", 0)) return;
    __try {
        const int motion = *reinterpret_cast<const volatile int*>(remote.actor + 0x180);
        const float clock = *reinterpret_cast<const volatile float*>(remote.actor + 0x19C);
        const std::uintptr_t set = *reinterpret_cast<const volatile std::uintptr_t*>(remote.actor + 0x158);
        if (g_worldRan) w.still = motion < 0 ? w.still + 1 : 0;
        w.clock = clock;
        const bool lacks = motion >= 0 && !ProxyHasMotion(remote.actor, motion);
        if (!(w.still >= kStillFrames || lacks || set == 0)) return;
        w.logged = true;
        LogLine("party players: peer %d's copy (exe+0x%llX) may stand in the bind pose: %s; motion %d, clock %.0f, motion "
                "set %p, held by form look %s, Keyblade %p",
            remote.peerId, static_cast<unsigned long long>(remote.actor - GameBase()),
            set == 0 ? "it has no motion set" : lacks ? "it plays a motion its sets lack" : "it has played no motion for 1 s",
            motion, clock, reinterpret_cast<void*>(set), FormSkinActorPending(remote.actor) ? "yes" : "no",
            reinterpret_cast<void*>(*reinterpret_cast<const volatile std::uintptr_t*>(remote.actor + 0xD60)));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        w.logged = true;
        static unsigned faults = 0;  // no silent catch: the watch read a copy whose memory faulted
        if (++faults <= 8) LogLine("party players: the pose watch faulted reading peer %d's copy %p (total %u)", remote.peerId,
                                   reinterpret_cast<void*>(remote.actor), faults);
    }
}
bool g_enabled = false;
bool g_spawnPending = false;
bool g_wasInField = false;
int g_canonicalPeer = -1;
int g_extraPeers[kMaxPeers];  // the other players after the canonical one, by player id (PartyPlayersInit fills -1)
unsigned g_extraCount = 0;
unsigned g_extraBuilt = 0;  // the first so many of g_extraPeers have a copy in this room

bool IsRemote(int peerId) {
    if (peerId == g_canonicalPeer) return true;
    for (unsigned i = 0; i < g_extraCount; ++i)
        if (g_extraPeers[i] == peerId) return true;
    return false;
}

RemoteActor* ByPeer(int peerId) {
    for (auto& remote : g_remote)
        if (remote.peerId == peerId) return &remote;
    return nullptr;
}

}  // namespace

void PartyPlayersInit() {
    for (auto& remote : g_remote) remote = RemoteActor{};
    PartyPlayersGrow();
}

void PartyPlayersGrow() {
    const unsigned count = NetLinkPlayerCount();
    g_enabled = count >= 3;
    const int local = NetLinkPlayerId();
    g_canonicalPeer = local == 0 ? 1 : 0;
    g_extraCount = 0;
    for (auto& peer : g_extraPeers) peer = -1;
    // places, not players: the ids a remote player may have (a table); who is there is PartyPlayerHere's
    for (unsigned id = 0; id < count && id < kPartyPlayerCount && g_extraCount < kMaxPeers; ++id)
        if (static_cast<int>(id) != local && static_cast<int>(id) != g_canonicalPeer)
            g_extraPeers[g_extraCount++] = static_cast<int>(id);
    if (g_enabled) {
        // Every extra peer, so the log shows all of them.
        char extras[48] = {};
        size_t used = 0;
        for (unsigned i = 0; i < g_extraCount && used + 8 < sizeof(extras); ++i)
            used += static_cast<size_t>(
                std::snprintf(extras + used, sizeof(extras) - used, i == 0 ? "%d" : ", %d", g_extraPeers[i]));
        LogLine("party players: %u-player actor tracking on (local %d, canonical %d, %s %s)", count, local,
            g_canonicalPeer, g_extraCount > 1 ? "extras" : "extra", extras);
    }
}

void PartyPlayersFrame() {
    if (!g_enabled) return;
    const bool inField = *reinterpret_cast<const volatile std::uint8_t*>(GameBase() + 0x9BA8D0) != 0;
    if (inField)
        for (auto& remote : g_remote) remote.loadBorn = false;  // the room is up: the next load's teardown frees them
    if (inField) g_wasInField = true;
    else if (g_wasInField) {
        g_wasInField = false;
        g_spawnPending = false;
    }
    if (inField) NoteWorldRuns();
    for (int i = 0; inField && i < kMaxPeers; ++i) WatchCopyPose(g_remote[i], g_poseWatch[i]);
    for (auto& remote : g_remote) {
        if (!remote.actor) continue;
        // The game reuses actor addresses between room loads. Don't let the next
        // room inherit an old identity or pose.
        __try {
            if (*reinterpret_cast<const volatile std::uint16_t*>(GameBase() + 0x717008) != remote.room ||
                !*reinterpret_cast<const volatile std::uint32_t*>(remote.actor + 8) ||
                freed_actor::IsDying(*reinterpret_cast<const volatile std::uint32_t*>(remote.actor + 0x120)) ||
                !ProxyIsFieldPlayer(remote.actor)) {
                remote.actor = 0;
                remote.poseAt = 0;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            remote.actor = 0;
            remote.poseAt = 0;
        }
    }
}

void PartyPlayersBeginSpawn() {
    if (!g_enabled || g_spawnPending) return;
    g_spawnPending = true;
    g_extraBuilt = g_extraCount;
    for (auto& remote : g_remote) remote = RemoteActor{};
}

void PartyPlayersRegisterActor(std::uintptr_t actor, int peerId) {
    if (!g_enabled || !actor || !IsRemote(peerId)) return;
    RemoteActor* remote = ByPeer(peerId);
    if (!remote) {
        for (auto& candidate : g_remote)
            if (candidate.peerId < 0 || !candidate.actor) {
                remote = &candidate;
                break;
            }
    }
    if (!remote) return;
    remote->peerId = peerId;
    remote->actor = actor;
    remote->poseAt = 0;
    remote->room = *reinterpret_cast<const volatile std::uint16_t*>(GameBase() + 0x717008);
    remote->loadBorn = RoomLoadingNow();
    ProxyPartyCopyBorn(peerId);  // the address may be the last room's copy's: nothing of that one carries over
    KnockDownCopyBorn(actor);    // so is a spectate "removed" note for this address
    g_poseWatch[remote - g_remote] = PoseWatch{};  // so is the bind-pose watch's note
    LogLine("party players: peer %d actor registered (exe+0x%llX)", peerId,
        static_cast<unsigned long long>(actor - GameBase()));
}

void PartyPlayersOnPose(unsigned peerId, const PeerPose& pose) {
    if (!g_enabled || !IsRemote(static_cast<int>(peerId))) return;
    RemoteActor* remote = ByPeer(peerId);
    if (!remote) {
        for (auto& candidate : g_remote)
            if (candidate.peerId < 0) {
                remote = &candidate;
                remote->peerId = peerId;
                break;
            }
    }
    if (!remote) return;
    remote->pose = pose;
    remote->poseAt = GetTickCount64();
    if (peerId == static_cast<unsigned>(g_canonicalPeer)) ProxyOnPeerPose(pose);
}

std::uintptr_t PartyPlayerForPeer(unsigned peerId) {
    RemoteActor* remote = g_enabled ? ByPeer(peerId) : nullptr;
    if (!remote || !remote->actor) return 0;
    if (!RoomLoadingNow()) {
        remote->loadBorn = false;  // the room is up (also when no frame saw it between two loads): an old copy from here
        return remote->actor;
    }
    if (remote->loadBorn) return remote->actor;
    // From before this load: being freed (see RoomLoadingNow). Logged a few times, so the log shows the gate at work.
    static std::uint32_t hidden = 0;
    if (hidden++ < 12)
        LogLine("party players: peer %d's copy from before this room load left out while the room loads (exe+0x%llX"
            ")", remote->peerId, static_cast<unsigned long long>(remote->actor - GameBase()));
    return 0;
}

int PartyPeerForActor(std::uintptr_t actor) {
    if (!g_enabled || !actor) return -1;
    for (const auto& remote : g_remote)
        if (remote.actor == actor) return remote.peerId;
    return -1;
}

bool PartyPlayerPoseForActor(std::uintptr_t actor, PeerPose& pose) {
    int peerId = PartyPeerForActor(actor);
    if (peerId < 0) return false;
    RemoteActor* remote = ByPeer(peerId);
    if (!remote || !remote->poseAt || GetTickCount64() - remote->poseAt > kPoseStaleMs || !remote->pose.hasActor)
        return false;
    const auto world = *reinterpret_cast<const volatile std::uint8_t*>(GameBase() + 0x717008);
    const auto room = *reinterpret_cast<const volatile std::uint8_t*>(GameBase() + 0x717009);
    if (remote->pose.world != world || remote->pose.room != room) return false;
    pose = remote->pose;
    return true;
}

bool PartyPlayersEnabled() { return g_enabled; }

bool PartyPlayerHere(unsigned peerId) {
    constexpr ULONGLONG kAbsentMs = 8000;
    static ULONGLONG s_seen[kPartyPlayerCount] = {};
    if (peerId >= kPartyPlayerCount || peerId == NetLinkPlayerId()) return false;
    const ULONGLONG now = GetTickCount64();
    PeerPose pose{};
    if (NetLinkPlayerNow(peerId, pose)) s_seen[peerId] = now;
    return s_seen[peerId] != 0 && now - s_seen[peerId] <= kAbsentMs;
}
int PartyPlayersCanonicalPeer() { return g_enabled ? g_canonicalPeer : -1; }
int PartyPlayersExtraPeer(unsigned index) { return g_enabled && index < g_extraCount ? g_extraPeers[index] : -1; }
unsigned PartyPlayersExtraCount() { return g_enabled ? g_extraCount : 0; }

int PartyPlayersMissingCopy() {
    if (!g_enabled || RoomLoadingNow()) return -1;
    const auto world = *reinterpret_cast<const volatile std::uint8_t*>(GameBase() + 0x717008);
    const auto room = *reinterpret_cast<const volatile std::uint8_t*>(GameBase() + 0x717009);
    for (unsigned i = g_extraBuilt; i < g_extraCount; ++i) {  // places are only added, at the end
        PeerPose pose{};
        if (NetLinkPlayerNow(static_cast<unsigned>(g_extraPeers[i]), pose) && pose.hasActor && pose.world == world && pose.room == room)
            return g_extraPeers[i];
    }
    return -1;
}

void PartyPlayersReloaded() { g_extraBuilt = g_extraCount; }

}  // namespace kh2coop
