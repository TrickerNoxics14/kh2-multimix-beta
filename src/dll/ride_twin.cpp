// The rides have one carpet, bike, glider, sled or balloon for the one player the game knows. The carpet follows the player pointer every
// frame; the bike is taken by each light cycle Sora as it starts (the first bike the game finds), so the last one to start
// got it. With the other players on the ride too, their Soras flew without a carpet and ours ran beside its own bike.
// So every other player's Sora gets one of its own: another actor of the room's own spawn record. Its carpet is updated
// with that Sora as the player, and a light cycle Sora finds its own bike.
//
// The games of the 100 Acre Wood have a kind of Sora each, which starts the game's menu, collects honey and offers Pooh.
// Only ours may do that: another player's runs the plain Sora code in its place (it only has to stand where its pose says).
#include "ride_twin.hpp"

#include <windows.h>

#include <cstring>

#include "common.hpp"
#include "offsets.hpp"
#include "party_link.hpp"
#include "player_body_rules.hpp"
#include "stand_in.hpp"

namespace kh2coop {
namespace {

constexpr int kMaxTwins = kPartyPlayerCount - 1;
constexpr std::size_t kRecordBytes = 0x40;
constexpr std::uint32_t kEscapeCarpet = 0x5EA;    // AL14_CARPET: laid along the course, which only knows our own Sora
constexpr std::uint32_t kGlider = 0x841;          // B_EX270_SIDECAR: the ship fight steers it, and only our own
constexpr std::uint32_t kLightCycle = 0x654;      // P_EX100_TR_LIGHTCYCLE
constexpr std::uintptr_t kPassThrough = 0x18C;    // u8, bit 6: no actor is pushed by this one
constexpr std::uint8_t kPassThroughBit = 0x40;
constexpr std::uintptr_t kFnCycleStart = 0x402FE0;  // (class, actor): a light cycle Sora starts and mounts the bike
constexpr std::uint8_t kSigCycleStart[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x30,
                                           0x48, 0x8B, 0xCA, 0x48, 0x8B, 0xDA};
constexpr std::uintptr_t kFnFindActor = 0x3B4110;   // (object) -> the first actor of that kind
constexpr std::uint8_t kSigFindActor[] = {0x48, 0x83, 0xEC, 0x28, 0x81, 0xF9, 0x36, 0x02, 0x00, 0x00, 0x74, 0x53};
constexpr std::uintptr_t kFnSetPos = 0x3B64D0;      // (actor, const float[4])
constexpr std::uintptr_t kFnPosOf = 0x3B5B40;       // (actor) -> float[4]
constexpr std::uintptr_t kFacing = 0x680;           // x, y, z, angle; as three angles when kStateFlags has bit 3
constexpr std::uint32_t kThreeAngles = 0x8;
constexpr std::uintptr_t kHiddenWord = 0x7B8;       // bit 6
constexpr std::uint32_t kHiddenBit = 0x40;

constexpr std::uintptr_t kFnPlainStart = 0x3A8E70;   // (actor): what every kind of Sora starts with
constexpr std::uintptr_t kFnPlainUpdate = 0x2E2E10;  // (actor): what those three update with
constexpr std::uintptr_t kFnPlainAfter = 0x3A89A0;   // (actor): and end their frame with
constexpr std::uintptr_t kFnSetMotion = 0x3C86A0;    // (motion controller, motion, blend, start)
constexpr std::uintptr_t kMotions = 0x158;           // the motion controller in an actor
constexpr std::uint32_t kRoot = 0x4000;              // the game's own place for the sled on Sora
constexpr std::uintptr_t kHangsOn = 0x6A0;           // handle of the actor this one is attached to
constexpr std::uintptr_t kHangsOnBone = 0x6A4;       // u16: where on it
constexpr std::uint32_t kSled = 0x661;

using ActorFn = void(__fastcall*)(std::uintptr_t);
using ClassActorFn = void(__fastcall*)(std::uintptr_t cls, std::uintptr_t actor);
using AttachFn = void(__fastcall*)(std::uintptr_t child, std::uintptr_t parent, std::uint32_t bone, std::uint32_t flag);
using SetMotionFn = void(__fastcall*)(std::uintptr_t controller, std::uint32_t motion, float blend, float start);
using OfHandleFn = std::uintptr_t(__fastcall*)(std::uint32_t);
using FindActorFn = std::uintptr_t(__fastcall*)(std::uint32_t);
using SetPosFn = void(__fastcall*)(std::uintptr_t, const float*);
using PosOfFn = const float*(__fastcall*)(std::uintptr_t);
ClassActorFn g_cycleStart = nullptr;
FindActorFn g_findActor = nullptr;

// The game can keep pointing at a record until the room is left.
alignas(16) std::uint8_t g_records[kMaxTwins][kRecordBytes] = {};
std::uintptr_t g_twin[kMaxTwins] = {}, g_rider[kMaxTwins] = {};
std::uintptr_t g_ourVehicle = 0;
std::uintptr_t g_carrier = 0;  // our own Sora with Pooh on his head
std::uint32_t g_vehicleObject = 0;
int g_starting = -1;      // which other player's light cycle Sora is starting
bool g_building = false;  // another player's Sora is being made for a ride

template <class T>
T& At(std::uintptr_t a) {
    return *reinterpret_cast<T*>(a);
}

bool Hidden(std::uintptr_t actor) { return (At<const std::uint32_t>(actor + kHiddenWord) & kHiddenBit) != 0; }

bool ObjectIs(std::uintptr_t actor, std::uint32_t object) {
    if (!actor || !StandInActorLive(actor)) return false;
    __try {
        const std::uintptr_t row = At<const std::uintptr_t>(actor + actor_field::kObjectRow);
        return row && At<const std::uint32_t>(row) == object;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool IsVehicle(std::uintptr_t actor) { return ObjectIs(actor, g_vehicleObject); }

int IndexIn(const std::uintptr_t (&list)[kMaxTwins], std::uintptr_t actor) {
    for (int n = 0; actor && n < kMaxTwins; ++n)
        if (list[n] == actor) return n;
    return -1;
}

// The game looks the room's bike or carpet up by its object and takes the first one: each Sora must get its own.
std::uintptr_t __fastcall OnFindActor(std::uint32_t object) {
    const std::uintptr_t found = g_findActor(object);
    if (!found || object != g_vehicleObject || (found != g_ourVehicle && IndexIn(g_twin, found) < 0)) return found;
    const std::uintptr_t own = g_starting >= 0 ? g_twin[g_starting] : g_ourVehicle;
    if (IsVehicle(own)) return own;
    return g_starting >= 0 ? 0 : found;
}

void __fastcall OnCycleStart(std::uintptr_t cls, std::uintptr_t actor) {
    g_starting = IndexIn(g_rider, actor);
    g_cycleStart(cls, actor);
    LogLine("rides: %s starts its light cycle", g_starting >= 0 ? "another player's Sora" : "our Sora");
    g_starting = -1;
}

bool OtherPlayers(std::uintptr_t actor) { return g_building || IndexIn(g_rider, actor) >= 0; }
void Plain(std::uintptr_t fn, std::uintptr_t actor) { reinterpret_cast<ActorFn>(GameBase() + fn)(actor); }

// The sled and the balloon hang on their Sora. The balloon hangs itself on the player as it starts (bone 0x55); the sled is
// hung by the player and makes the same moves.
void Carries(std::uintptr_t rider) {
    const int n = IndexIn(g_rider, rider);
    if (n < 0 || !IsVehicle(g_twin[n])) return;
    const std::uintptr_t twin = g_twin[n];
    const std::uint32_t parent = At<const std::uint32_t>(twin + kHangsOn);
    if (!parent || reinterpret_cast<OfHandleFn>(GameBase() + offsets::kDecodeHandle)(parent) != rider) {
        const std::uint32_t bone = parent ? At<const std::uint16_t>(twin + kHangsOnBone) : kRoot;
        float turn[4];
        std::memcpy(turn, &At<float>(twin + kFacing), sizeof(turn));
        reinterpret_cast<AttachFn>(GameBase() + offsets::kAttach)(twin, rider, bone, 0);
        if (parent) {  // the call turns it to 0: the balloon's own turn points its string at the hand
            std::memcpy(&At<float>(twin + kFacing), turn, sizeof(turn));
            At<std::uint32_t>(twin + actor_field::kStateFlags) |= kThreeAngles;
        }
    }
    if (g_vehicleObject != kSled) return;
    const std::uint32_t motion = At<const std::uint32_t>(rider + actor_field::kMotionId);
    if (At<const std::uint32_t>(twin + actor_field::kMotionId) != motion)
        reinterpret_cast<SetMotionFn>(GameBase() + kFnSetMotion)(twin + kMotions, motion, 0.0f, 0.0f);
}

// One of the 100 Acre Wood's Soras: the hooks on its start, its update and the end of its frame.
template <int Game>
struct PoohSora {
    static inline ClassActorFn start = nullptr, after = nullptr;
    static inline ActorFn update = nullptr;
    static void __fastcall OnStart(std::uintptr_t cls, std::uintptr_t actor) {
        if (OtherPlayers(actor)) Plain(kFnPlainStart, actor);
        else start(cls, actor);
    }
    static void __fastcall OnUpdate(std::uintptr_t actor) {
        if (!OtherPlayers(actor)) return update(actor);
        Plain(kFnPlainUpdate, actor);
        Carries(actor);
    }
    static void __fastcall OnAfter(std::uintptr_t cls, std::uintptr_t actor) {
        if (OtherPlayers(actor)) Plain(kFnPlainAfter, actor);
        else after(cls, actor);
    }
};

constexpr std::uintptr_t kRescueStart = 0x549AD0, kRescueUpdate = 0x54AE70, kRescueAfter = 0x549B80;
constexpr std::uintptr_t kSliderStart = 0x54BE80, kSliderUpdate = 0x54CA90, kSliderAfter = 0x54BF10;
constexpr std::uintptr_t kBounceStart = 0x54D680, kBounceAfter = 0x54D710;  // its update (0x54D6D0) is harmless
constexpr std::uint8_t kSigRescueStart[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x8B, 0xCA, 0x48, 0x8B, 0xDA, 0xE8};
constexpr std::uint8_t kSigSliderStart[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0xCA, 0x48, 0x8B, 0xDA, 0xE8};
constexpr std::uint8_t kSigBounceStart[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xCA, 0x48, 0x8B, 0xDA, 0xE8};
constexpr std::uint8_t kSigUpdate[] = {0x48, 0x89, 0x74, 0x24, 0x18, 0x48, 0x89, 0x7C, 0x24, 0x20, 0x55, 0x48, 0x8D};
constexpr std::uint8_t kSigRescueAfter[] = {0x40, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0xCA, 0x48, 0x8B, 0xFA, 0xE8};
constexpr std::uint8_t kSigSliderAfter[] = {0x40, 0x57, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x8B, 0xCA, 0x48, 0x8B, 0xFA, 0xE8};
constexpr std::uint8_t kSigBounceAfter[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74};

template <class Fn>
void* Ptr(Fn* f) { return reinterpret_cast<void*>(f); }
template <class Fn>
void** Out(Fn*& f) { return reinterpret_cast<void**>(&f); }

void InstallPoohSoras() {
    using Rescue = PoohSora<0>;
    using Slider = PoohSora<1>;
    using Bounce = PoohSora<2>;
    InstallHook(kRescueStart, kSigRescueStart, sizeof(kSigRescueStart), Ptr(&Rescue::OnStart), Out(Rescue::start), "Blustery Rescue: Sora starts");
    InstallHook(kRescueUpdate, kSigUpdate, sizeof(kSigUpdate), Ptr(&Rescue::OnUpdate), Out(Rescue::update), "Blustery Rescue: Sora");
    InstallHook(kRescueAfter, kSigRescueAfter, sizeof(kSigRescueAfter), Ptr(&Rescue::OnAfter), Out(Rescue::after), "Blustery Rescue: Sora's end");
    InstallHook(kSliderStart, kSigSliderStart, sizeof(kSigSliderStart), Ptr(&Slider::OnStart), Out(Slider::start), "Hunny Slider: Sora starts");
    InstallHook(kSliderUpdate, kSigUpdate, sizeof(kSigUpdate), Ptr(&Slider::OnUpdate), Out(Slider::update), "Hunny Slider: Sora");
    InstallHook(kSliderAfter, kSigSliderAfter, sizeof(kSigSliderAfter), Ptr(&Slider::OnAfter), Out(Slider::after), "Hunny Slider: Sora's end");
    InstallHook(kBounceStart, kSigBounceStart, sizeof(kSigBounceStart), Ptr(&Bounce::OnStart), Out(Bounce::start), "Balloon Bounce: Sora starts");
    InstallHook(kBounceAfter, kSigBounceAfter, sizeof(kSigBounceAfter), Ptr(&Bounce::OnAfter), Out(Bounce::after), "Balloon Bounce: Sora's end");
}

}  // namespace

void RideTwinInit() {
    InstallHook(kFnFindActor, kSigFindActor, sizeof(kSigFindActor), Ptr(&OnFindActor), Out(g_findActor), "find actor by object");
    InstallHook(kFnCycleStart, kSigCycleStart, sizeof(kSigCycleStart), Ptr(&OnCycleStart), Out(g_cycleStart), "light cycle start");
    InstallPoohSoras();
}

std::uintptr_t RideTwinSpawn(std::uint32_t* record, std::uintptr_t group, RideSpawnFn spawn, int others) {
    g_vehicleObject = record[0] & 0x0FFFFFFFu;
    int made = 0;
    for (int n = 0; n < kMaxTwins; ++n) {
        g_twin[n] = 0;
        if (n >= others) continue;
        std::memcpy(g_records[n], record, kRecordBytes);
        __try {
            g_twin[n] = spawn(reinterpret_cast<std::uint32_t*>(g_records[n]), group);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        made += g_twin[n] != 0;
    }
    g_ourVehicle = spawn(record, group);  // last: the game keeps the newest carpet as the player's
    LogLine("rides: object %#x: %d of %d more made for the other players", g_vehicleObject, made, others);
    return g_ourVehicle;
}

void RideTwinBegin() {
    std::memset(g_rider, 0, sizeof(g_rider));
    g_carrier = 0;
}
void RideTwinForget(std::uintptr_t actor) {
    if (!actor) return;
    for (int n = 0; n < kMaxTwins; ++n) {
        if (g_twin[n] == actor) g_twin[n] = 0;
        if (g_rider[n] == actor) g_rider[n] = 0;
    }
    if (g_ourVehicle == actor) g_ourVehicle = 0;
    if (g_carrier == actor) g_carrier = 0;
}
void RideTwinSetOwnSora(std::uint32_t object, std::uintptr_t actor) { g_carrier = object == player_body::kCarriesThePlayer ? actor : 0; }
std::uintptr_t RideTwinOwnSora() { return g_carrier && ObjectIs(g_carrier, player_body::kCarriesThePlayer) ? g_carrier : 0; }
void RideTwinBuilding(bool on) { g_building = on; }
void RideTwinRider(int n, std::uintptr_t actor) {
    if (n >= 0 && n < kMaxTwins) g_rider[n] = actor;
}

std::uintptr_t RideTwinRiderOf(std::uintptr_t vehicle) {
    const int n = IndexIn(g_twin, vehicle);
    return n >= 0 && IsVehicle(vehicle) && StandInActorLive(g_rider[n]) ? g_rider[n] : 0;
}

std::uintptr_t RideTwinOf(std::uintptr_t rider) {
    const int n = IndexIn(g_rider, rider);
    return n >= 0 && IsVehicle(g_twin[n]) ? g_twin[n] : 0;
}
bool RideTwinIsOurs(std::uintptr_t vehicle) { return vehicle && vehicle == g_ourVehicle && IsVehicle(vehicle); }

std::uintptr_t RideTwinBefore(std::uintptr_t actor) {
    const int n = IndexIn(g_rider, actor);
    if (n < 0 || !player_body::IsCarpet(g_vehicleObject) || !IsVehicle(g_twin[n])) return 0;
    std::uintptr_t& carpet = At<std::uintptr_t>(GameBase() + offsets::kPlayerCarpet);
    const std::uintptr_t ours = carpet;
    carpet = g_twin[n];
    return ours;
}

void RideTwinAfter(std::uintptr_t actor, std::uintptr_t ours) {
    if (ours) At<std::uintptr_t>(GameBase() + offsets::kPlayerCarpet) = ours;
    if (IndexIn(g_twin, actor) < 0 || !IsVehicle(actor)) return;
    const std::uintptr_t rider = RideTwinRiderOf(actor);
    __try {
        // Hidden with its Sora, once that player is gone, and while the game hides ours (before the start).
        const bool placed = g_vehicleObject == kEscapeCarpet || g_vehicleObject == kGlider;
        const bool hidden = !rider || Hidden(rider) || (placed && IsVehicle(g_ourVehicle) && Hidden(g_ourVehicle));
        std::uint32_t& word = At<std::uint32_t>(actor + kHiddenWord);
        word = (word & ~kHiddenBit) | (hidden ? kHiddenBit : 0);
        // It stands where its rider was a moment ago. All start on one spot, so with three players two of them pushed each
        // other away from it, 750 units a second for as long as the opening scene played.
        if (g_vehicleObject == kLightCycle) At<std::uint8_t>(actor + kPassThrough) |= kPassThroughBit;
        if (!rider || !placed) return;
        const std::uintptr_t exe = GameBase();
        reinterpret_cast<SetPosFn>(exe + kFnSetPos)(actor, reinterpret_cast<PosOfFn>(exe + kFnPosOf)(rider));
        std::memcpy(&At<float>(actor + kFacing), &At<float>(rider + kFacing), 4 * sizeof(float));
        std::uint32_t& state = At<std::uint32_t>(actor + actor_field::kStateFlags);
        state = (state & ~kThreeAngles) | (At<std::uint32_t>(rider + actor_field::kStateFlags) & kThreeAngles);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("rides: exception placing another player's ride");
    }
}

}  // namespace kh2coop
