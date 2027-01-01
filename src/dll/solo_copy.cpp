// Companion Sora actors for the other players.
//
// Whenever a room builds the local player's Sora (the placeholder object 0x236, or the body of a ride:
// player_body_rules.hpp), we intercept the game's per-entry spawn function and first build one extra Sora for
// every other player, using a copy of the record that describes ours. Allies in the party table are never touched.
//
// Ordering is essential: the game treats the Sora created last as the controlled one, so all the
// companions have to be built before the game builds ours.
#include "solo_copy.hpp"

#include <windows.h>

#include <cstdint>
#include <cstring>

#include "avatar_link.hpp"
#include "character_skin.hpp"
#include "common.hpp"
#include "copy_keyblade.hpp"
#include "map_ships.hpp"
#include "party_link.hpp"
#include "party_players.hpp"
#include "player_body_rules.hpp"
#include "puppet.hpp"
#include "ride_twin.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

// ---- game facts ----
constexpr std::uintptr_t kRvaSpawnFn = 0x3FE590;  // (record, group) -> actor, or 0
constexpr std::uint8_t kSpawnFnPrologue[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74,
                                             0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x30};

constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;  // three bytes: world, room, door
constexpr std::size_t kSpawnRecordBytes = 0x40;
constexpr std::uintptr_t kPlayer = ::kh2coop::offsets::kPlayer;
constexpr std::uintptr_t kListHead = ::kh2coop::offsets::kListHead;
constexpr std::uintptr_t kCameraTarget = ::kh2coop::offsets::kCameraTarget;
constexpr std::uintptr_t kRvaCharObjectTable = 0x2A25300;  // one u16 object id per character
constexpr std::uint8_t kWorldMapId = 0x0F;

// ---- our own limits and state ----
constexpr int kMaxCompanions = kPartyPlayerCount - 1;
constexpr unsigned kMaxMapSpawnLines = 60;

using SpawnFn = std::uintptr_t(__fastcall*)(std::uint32_t*, std::uintptr_t);

SpawnFn g_originalSpawn = nullptr;
// The game can keep pointing at a record until the room is left, so these buffers live forever.
alignas(16) std::uint8_t g_recordPool[kMaxCompanions][kSpawnRecordBytes] = {};
std::uint32_t g_companionsBuilt = 0;

// Builds the companion for `peerId` in pool slot `slot` from a copy of `source`; returns the actor or 0.
std::uintptr_t BuildCompanion(const std::uint32_t* source, std::uintptr_t group, int slot, int peerId) {
    const std::uintptr_t exe = GameBase();
    if (slot < 0 || slot >= kMaxCompanions) return 0;

    std::uint32_t* record = reinterpret_cast<std::uint32_t*>(g_recordPool[slot]);
    std::memcpy(record, source, kSpawnRecordBytes);

    // Never reuse the 0x236 placeholder: pick the character's own object instead.
    std::uint32_t objectId = *reinterpret_cast<const std::uint16_t*>(exe + kRvaCharObjectTable);
    if (PartyPlayersEnabled()) {
        objectId = CharacterSkinObjectForPlayer(objectId, static_cast<unsigned>(peerId));
    } else {
        objectId = CharacterSkinObject(objectId, true);
    }
    const bool ride = player_body::IsRide(source[0] & 0x0FFFFFFFu);
    objectId = player_body::CopyObject(source[0] & 0x0FFFFFFFu, objectId);
    record[0] = (record[0] & 0xF0000000u) | objectId;

    CopyKeybladeBuilding(peerId);
    RideTwinBuilding(ride);
    std::uintptr_t actor = 0;
    __try {
        actor = g_originalSpawn(record, group);
    } __finally {
        CopyKeybladeBuilt();
        RideTwinBuilding(false);
    }
    if (ride) RideTwinRider(slot, actor);

    if (PartyPlayersEnabled()) PartyPlayersRegisterActor(actor, peerId);
    ++g_companionsBuilt;

    const float* xyz = reinterpret_cast<const float*>(record) + 1;
    const volatile std::uint8_t* where = reinterpret_cast<const volatile std::uint8_t*>(exe + kNow);
    const char* outcome = actor ? "made" : "the game made nothing";
    const unsigned long long offset = static_cast<unsigned long long>(actor ? actor - exe : 0);
    LogLine("extra copy: 0x%02X/0x%02X: Sora copy for peer %d (object 0x%X) spawned beside the party at (%.0f, %.0f, %.0f), before our Sora: %s (actor exe+0x%llX, #%u)",
        where[0], where[1], peerId, objectId, xyz[0], xyz[1], xyz[2], outcome, offset, g_companionsBuilt);
    return actor;
}

const char* Describe(std::uintptr_t pointer, std::uintptr_t ours, std::uintptr_t companion) {
    if (pointer == ours) return "our Sora";
    if (pointer != companion) return "other";
    return "THE COPY";
}

// After both spawns, log which actor the three global pointers ended up on.
void LogFinalPointers(std::uintptr_t ours, std::uintptr_t companion) {
    const std::uintptr_t exe = GameBase();
    const auto readPtr = [exe](std::uintptr_t rva) { return *reinterpret_cast<const std::uintptr_t*>(exe + rva); };
    const std::uintptr_t player = readPtr(kPlayer);
    const std::uintptr_t head = readPtr(kListHead);
    const std::uintptr_t camera = readPtr(kCameraTarget);
    LogLine("extra copy: after our Sora: player pointer = %s, list head = %s, camera target = %s",
        Describe(player, ours, companion), Describe(head, ours, companion), Describe(camera, ours, companion));
}

std::uint32_t ReadObjectId(const std::uint32_t* record) {
    std::uint32_t id = 0;
    __try {
        id = record[0] & 0x0FFFFFFFu;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        id = 0;
    }
    return id;
}

void LogWorldMapSpawn(const std::uint32_t* record, std::uint32_t objectId, std::uintptr_t group) {
    static unsigned lines = 0;
    const std::uintptr_t exe = GameBase();
    if (*reinterpret_cast<const volatile std::uint8_t*>(exe + kNow) != kWorldMapId) return;
    if (lines >= kMaxMapSpawnLines) return;
    ++lines;
    const float* xyz = reinterpret_cast<const float*>(record) + 1;
    LogLine("map spawn: object %#x (record %08X %08X) at (%.0f, %.0f, %.0f), group %#llx",
        objectId, record[0], record[4], xyz[0], xyz[1], xyz[2], static_cast<unsigned long long>(group));
}

std::uintptr_t __fastcall SpawnHook(std::uint32_t* record, std::uintptr_t group) {
    const std::uint32_t objectId = ReadObjectId(record);
    LogWorldMapSpawn(record, objectId, group);

    if (objectId == kMapShipObject) return MapShipsSpawn(record, group, g_originalSpawn);  // the map after a Gummi mission too
    if (!CoopOn()) return g_originalSpawn(record, group);
    const bool coop = ProxyEnabled() && !ProxySolo();
    const auto world = *reinterpret_cast<const volatile std::uint8_t*>(GameBase() + kNow);
    if (coop && player_body::IsVehicle(objectId, world))
        return RideTwinSpawn(record, group, g_originalSpawn, static_cast<int>(PartyPlayersExtraCount()) + 1);
    if (!player_body::IsPlayer(objectId)) return g_originalSpawn(record, group);
    RideTwinBegin();  // alone too: our Sora can be built where another player's was
    if (!coop) return g_originalSpawn(record, group);

    PartyPlayersBeginSpawn();

    std::uintptr_t newest = 0;
    __try {
        const int firstPeer = PartyPlayersEnabled() ? PartyPlayersCanonicalPeer() : -1;
        newest = BuildCompanion(record, group, 0, firstPeer);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("extra copy: adding the Sora copy failed (exception)");
    }

    for (unsigned n = 0; n < PartyPlayersExtraCount(); ++n) {
        const int slot = static_cast<int>(n) + 1;
        if (slot >= kMaxCompanions) break;
        __try {
            const std::uintptr_t built = BuildCompanion(record, group, slot, PartyPlayersExtraPeer(n));
            if (built) newest = built;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            LogLine("extra copy: adding player %d's Sora actor failed (exception)", PartyPlayersExtraPeer(n) + 1);
        }
    }

    const std::uintptr_t ours = g_originalSpawn(record, group);
    RideTwinSetOwnSora(objectId, ours);

    __try {
        LogFinalPointers(ours, newest);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return ours;
}

}  // namespace

void ExtraCopiesInit() {
    PartyPlayersInit();
    RideTwinInit();
    const bool installed =
        InstallHookAlways(kRvaSpawnFn, kSpawnFnPrologue, sizeof(kSpawnFnPrologue), reinterpret_cast<void*>(&SpawnHook),
                     reinterpret_cast<void**>(&g_originalSpawn), "spawn entry");
    const char* text = installed ? "on (every room that spawns our Sora also spawns the other player's Sora)"
                                 : "OFF: the hook failed (no Sora copy)";
    LogLine("extra copy: %s", text);
}

void ExtraCopiesSetRole(bool host) {
    (void)host;  // unused: role and player count are read from avatar_link
    PartyPlayersInit();  // rebuild the companion slots; must run before the field loads
}

}  // namespace kh2coop
