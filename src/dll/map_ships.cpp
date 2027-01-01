// The other players' ships on the World Map.
//
// Every game flies one ship there: its player actor, object 0x3A1 WM_CURSOR (a worldmap::Player); a friend's ship sits
// where the host's is and turns as it turns (scene_guard.cpp). So each game builds one more ship for every other player
// in the same spawn pass as its own: a dk::WM_DUMMY (World Map object sub-type 3: the worldmap factory exe+0x393F50
// builds it with exe+0x3977D0, a standard object with a model and its motions and nothing else: no input, no camera, no
// gate prompts) from our own object row kMapShipRow, a copy of WM_CURSOR's row with sub-type 3, so it wears the same
// model and motions (the files are found by name in the map's group, already loaded for our ship). The spawn goes
// through the game's spawn of one entry, exe+0x3FE590, with a copy of our ship's record.
//
// They fly in formation around our ship, each following its place and heading a moment behind (map_ship_ease.hpp):
// players 2 and 3 behind it to the left and to the right, player 4 behind it (with five players, players 4 and 5 side by
// side behind them). The host flies the ship in the middle in every game (the friends' ships follow it), so every game
// shows the same formation: the middle ship is the host's, the others are players 2 to 5 in their places (a friend's own
// place is one of the built ships).

#include "map_ships.hpp"

#include <windows.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "map_ship_ease.hpp"
#include "party_link.hpp"
#include "puppet.hpp"
#include "scene_guard.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;          // u8 world, room
constexpr std::uint8_t kWorldMap = 0x0F;
constexpr std::uintptr_t kListHead = ::kh2coop::offsets::kListHead;    // the actor list: on the World Map, our ship first
constexpr std::uintptr_t kNextActor = 0xA90;       // handle of the next actor (exe+0x4AD270 decodes it)
constexpr std::uintptr_t kHandle = 0x4AD270;
constexpr std::uintptr_t kPos = 0x670;             // f32 x, y, z
constexpr std::uintptr_t kSin = 0x680, kCos = 0x688, kAngle = 0x68C;  // the facing (entity +0x40 / +0x48 / +0x4C)
constexpr std::uint32_t kRecordSize = 0x40;
constexpr unsigned kShips = kPartyPlayerCount - 1;  // everyone but us (six players: five others)
static_assert(kShips == 5, "kSlots has a place for each of five other players");

// The formation, in gaps: (to the side, behind). Up to four players the last ship sits alone in the middle of the
// back row; with five, the last two share it, one either side of the middle; with six, three in the back row, one gap
// apart (a ship is about 630 wide, a gap 700).
constexpr float kSlots[kShips][2] = {{-1.0f, 0.8f}, {1.0f, 0.8f}, {0.0f, 1.6f}, {0.0f, 1.6f}, {0.0f, 1.6f}};
constexpr float kSlotsFive[kShips][2] = {{-1.0f, 0.8f}, {1.0f, 0.8f}, {-0.5f, 1.6f}, {0.5f, 1.6f}, {0.0f, 1.6f}};
constexpr float kSlotsSix[kShips][2] = {{-1.0f, 0.8f}, {1.0f, 0.8f}, {-1.0f, 1.6f}, {0.0f, 1.6f}, {1.0f, 1.6f}};

alignas(16) std::uint8_t g_records[kShips][kRecordSize] = {};  // the actor may keep a pointer to its record
std::uintptr_t g_ours = 0;
struct Ship {
    std::uintptr_t actor;
    std::uint32_t object;
    unsigned slot;  // its player's place (player 2 + slot)
    bool placed;    // `pose` holds where we last put it
    ShipPose pose;
};
Ship g_ships[kShips] = {};
unsigned g_count = 0;
unsigned g_flying = 0;  // how many other players are in the game now: that many ships fly (and it picks the formation)
constexpr std::uintptr_t kSetObjId = 0x914;  // set at its spawn: an actor built later at the same address carries another

// Distance between ships, map units: a ship is about 630 wide, and at 140 the others were drawn inside ours.
constexpr float kGap = 700.0f;

constexpr float kOutOfSight = 100000.0f;  // a ship of a place nobody is in waits this far off the map

// During a Gummi mission the others are silent on purpose: whoever was there still is.
void CountFlying() {
    if (SceneGuardPeerInMission()) return;
    unsigned n = 0;
    for (unsigned mask = NetLinkPlayersInGame(); mask; mask &= mask - 1) ++n;
    g_flying = n < kShips ? n : kShips;
}

const float (*Formation())[2] { return g_flying >= 5 ? kSlotsSix : g_flying >= 4 ? kSlotsFive : kSlots; }

bool OnMap() { return *reinterpret_cast<const volatile std::uint8_t*>(GameBase() + kNow) == kWorldMap; }

bool InActorList(std::uintptr_t actor) {
    auto handle = reinterpret_cast<std::uintptr_t(__fastcall*)(std::uint32_t)>(GameBase() + kHandle);
    std::uintptr_t a = *reinterpret_cast<const volatile std::uintptr_t*>(GameBase() + kListHead);
    for (int n = 0; a && n < 512; ++n, a = handle(*reinterpret_cast<const volatile std::uint32_t*>(a + kNextActor)))
        if (a == actor) return true;
    return false;
}

}  // namespace

std::uintptr_t MapShipsSpawn(std::uint32_t* record, std::uintptr_t group, MapShipsSpawnFn spawn) {
    const std::uintptr_t ours = spawn(record, group);
    g_ours = ours;
    g_count = 0;
    // The map after a Gummi mission is built while co-op is still off for the mission.
    if (!ours || !OnMap() || !(CoopOn() || SceneGuardCoopPaused()) || !ProxyEnabled() || ProxySolo()) return ours;
    // A ship for every place in the party, so one is there for a friend who joins on the map. MapShipsFrame flies only as
    // many as there are players (else an empty ship flies beside ours).
    const unsigned players = NetLinkPlayerCount();
    const unsigned others = players > 1 ? (players - 1 < kShips ? players - 1 : kShips) : 0;
    CountFlying();
    for (unsigned i = 0; i < others; ++i) {
        std::memcpy(g_records[i], record, kRecordSize);
        auto* rec = reinterpret_cast<std::uint32_t*>(g_records[i]);
        rec[0] = (rec[0] & 0xF0000000u) | kMapShipRow;
        std::uintptr_t ship = 0;
        __try {
            ship = spawn(rec, group);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ship = 0;
        }
        LogLine("map ships: player %u's ship %s (actor exe+0x%llX) beside ours (exe+0x%llX)", i + 2,
            ship ? "made" : "NOT made", static_cast<unsigned long long>(ship ? ship - GameBase() : 0),
            static_cast<unsigned long long>(ours - GameBase()));
        if (ship) g_ships[g_count++] = {ship, *reinterpret_cast<const volatile std::uint32_t*>(ship + kSetObjId), i};
    }
    // The friend's follow and the pad relay take the list head for our ship (scene_guard.cpp): it must stay ours.
    const std::uintptr_t head = *reinterpret_cast<const volatile std::uintptr_t*>(GameBase() + kListHead);
    const std::uintptr_t player = *reinterpret_cast<const volatile std::uintptr_t*>(GameBase() + 0x2A105D0);
    LogLine("map ships: after them the list head is %s, the player pointer %s", head == ours ? "our ship" : "NOT our ship",
        player == ours ? "our ship" : player ? "another actor" : "empty");
    return ours;
}

void MapShipsFrame() {
    if (!g_count || !GameBase()) return;
    __try {
        if (!OnMap()) {
            g_count = 0;
            g_ours = 0;
            return;
        }
        std::uintptr_t ours = g_ours;
        if (!ours || !InActorList(ours)) return;
        const float* at = reinterpret_cast<const float*>(ours + kPos);
        const float angle = *reinterpret_cast<const float*>(ours + kAngle);
        const float s = std::sin(angle), c = std::cos(angle);
        static std::chrono::steady_clock::time_point last;
        const auto now = std::chrono::steady_clock::now();
        const float seconds = std::chrono::duration<float>(now - last).count();
        last = now;
        static bool logged = false;
        CountFlying();
        for (unsigned i = 0; i < g_count; ++i) {
            const std::uintptr_t ship = g_ships[i].actor;
            const unsigned slot = g_ships[i].slot;
            if (!InActorList(ship) ||
                *reinterpret_cast<const volatile std::uint32_t*>(ship + kSetObjId) != g_ships[i].object)
                continue;
            if (slot >= g_flying) {
                *reinterpret_cast<float*>(ship + kPos + 4) = at[1] + kOutOfSight;
                g_ships[i].placed = false;
                continue;
            }
            const float (*slots)[2] = Formation();
            const float side = slots[slot][0] * kGap, back = slots[slot][1] * kGap;
            const ShipPose place{at[0] - s * back + c * side, at[1], at[2] - c * back - s * side, angle};
            ShipPose& pose = g_ships[i].pose;
            if (g_ships[i].placed) ShipEase(pose, place, seconds, slot);
            else pose = place;
            g_ships[i].placed = true;
            float* pos = reinterpret_cast<float*>(ship + kPos);
            pos[0] = pose.x;
            pos[1] = pose.y;
            pos[2] = pose.z;
            *reinterpret_cast<float*>(ship + kAngle) = pose.angle;
            *reinterpret_cast<float*>(ship + kSin) = std::sin(pose.angle);
            *reinterpret_cast<float*>(ship + kCos) = std::cos(pose.angle);
            if (!logged)
                LogLine("map ships: player %u's ship flies at (%.0f, %.0f, %.0f), ours at (%.0f, %.0f, %.0f) facing %.2f",
                    slot + 2, pos[0], pos[1], pos[2], at[0], at[1], at[2], angle);
        }
        logged = true;
        // How far the first ship trails its place while ours moves: says whether the lags suit the ship's speed.
        static float wasX = 0, wasZ = 0;
        static unsigned frames = 0, trails = 0;
        if (++frames % 120 == 0 && trails < 20 && g_ships[0].placed && (at[0] != wasX || at[2] != wasZ)) {
            ++trails;
            const unsigned slot = g_ships[0].slot;
            const float (*slots)[2] = Formation();
            const float side = slots[slot][0] * kGap, back = slots[slot][1] * kGap;
            LogLine("map ships: player %u's ship trails its place by %.0f", slot + 2,
                std::hypot(g_ships[0].pose.x - (at[0] - s * back + c * side), g_ships[0].pose.z - (at[2] - c * back - s * side)));
        }
        wasX = at[0];
        wasZ = at[2];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_count = 0;
    }
}

}  // namespace kh2coop
