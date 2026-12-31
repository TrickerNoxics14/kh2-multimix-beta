// Drain and Laser are commands the glider's own script carries out: the bubble round the ship, the shots and their target
// search. Every player's glider in our game is one of the room's own (ride_twin.cpp), so a friend's command is handed to its
// glider here as the game does for ours. What those shots hit doesn't count here: that player's game claims it (world_sync.cpp).
#include "ride_moves.hpp"

#include <windows.h>

#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "party_link.hpp"
#include "party_players.hpp"
#include "puppet.hpp"
#include "reaction_sync.hpp"
#include "reliable_link.hpp"
#include "ride_twin.hpp"

namespace kh2coop {
namespace {

constexpr std::uint32_t kTag = 0x3432484B;  // "KH24"

#pragma pack(push, 1)
struct Packet {
    std::uint32_t magic, build;
    std::uint16_t command, pad;
};
#pragma pack(pop)
static_assert(sizeof(Packet) == 12, "ride move packet layout");

constexpr bool Shown(std::uint32_t command) { return command == 617 || command == 618; }

// The laser moves its player and Riku, fires, and empties the gauge that everybody shares. Each player's runs in that player's own
// game; the others are only told, and offer none until it is over. A second one lost the glow it fires from with the gauge: crash.
constexpr std::uint32_t kLaser = 655;
constexpr std::uint64_t kLaserMs = 6000;  // from the press to the empty gauge: 4 s
std::uint64_t g_laserUntil = 0;

// Frames of ours that can still wait for the other glider: a room that is just starting.
constexpr int kPatience = 30;
struct Waiting {
    std::uint16_t command = 0;
    int frames = 0;
} g_waiting[kPartyPlayerCount];

std::uintptr_t CopyOf(unsigned player) {
    return PartyPlayersEnabled() && static_cast<int>(player) != PartyPlayersCanonicalPeer() ? PartyPlayerForPeer(player) : ProxyCloneActor();
}

}  // namespace

void RideMovesOurs(std::uintptr_t ride, std::uint32_t command) {
    if ((!Shown(command) && command != kLaser) || !RideTwinIsOurs(ride)) return;
    if (command == kLaser) g_laserUntil = GetTickCount64() + kLaserMs;
    const Packet pkt {kTag, NetLinkBuild(), static_cast<std::uint16_t>(command), 0};
    ReliableBroadcast("ride move", &pkt, sizeof(pkt));
}

void RideMovesOnPacket(const char* buf, int n) {
    Packet pkt;
    if (n != static_cast<int>(sizeof(pkt))) return;
    std::memcpy(&pkt, buf, sizeof(pkt));
    const unsigned sender = NetLinkReceivePlayerId();
    if (pkt.build != NetLinkBuild() || sender >= kPartyPlayerCount || sender == NetLinkPlayerId()) return;
    if (pkt.command == kLaser) {
        g_laserUntil = GetTickCount64() + kLaserMs;
        LogLine("rides: player %u fires the laser: no other one until the gauge is empty", sender + 1);
    }
    if (!Shown(pkt.command)) return;
    g_waiting[sender] = {pkt.command, kPatience};
}

bool RideMovesHoldLaser(std::uintptr_t ride) { return RideTwinRiderOf(ride) || GetTickCount64() < g_laserUntil; }

void RideMovesFrame() {
    for (unsigned p = 0; p < kPartyPlayerCount; ++p) {
        Waiting& w = g_waiting[p];
        if (!w.command) continue;
        const std::uintptr_t copy = CopyOf(p), ride = copy ? RideTwinOf(copy) : 0;
        if (!ride && --w.frames > 0) continue;
        const bool done = ride && CommandShareRunOn(ride, copy, w.command);
        static unsigned told = 0;
        if (told++ < 40) LogLine("rides: player %u's command %u %s", p + 1, w.command, done ? "runs on its own glider" : "has no glider here");
        w = Waiting {};
    }
}

}  // namespace kh2coop
