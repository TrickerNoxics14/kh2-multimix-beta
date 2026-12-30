// Which spawn records are the player's own body, and which body another player's copy gets there.
// Most rooms spawn the placeholder 0x236, which the game turns into the character we play. Four rides spawn a body of their
// own in its place: Jafar and the flight out of the ruins (the magic carpet), the light cycle, the dragon ship's sidecar;
// three games of the 100 Acre Wood do too. Counting only the placeholder would hide the other players there.
// Pure rules.
#pragma once

#include <cstdint>

namespace kh2coop::player_body {

constexpr std::uint32_t kPlaceholder = 0x236;
constexpr std::uint32_t kRideBodies[] = {
    0x4FF,  // P_EX100_AL_CARPET: Jafar (07/05), the ruins (07/0E)
    0x5E9,  // AL14_PLAYER: the race through the ruins (07/0E program 61)
    0x5F5,  // P_EX100_TR_LIGHTCYCLE (11/02)
    0x840,  // P_EX100_SIDECAR (12/16)
    0x35B,  // PO06_PLAYER: A Blustery Rescue (09/06)
    0x35C,  // PO07_PLAYER: Hunny Slider (09/07)
    0x35D,  // PO08_PLAYER: Balloon Bounce (09/08)
};

constexpr bool IsRide(std::uint32_t object) {
    for (const std::uint32_t ride : kRideBodies)
        if (object == ride) return true;
    return false;
}

// The game heads its actor list with the player, except here: it's Pooh, who sits on Sora's head.
constexpr std::uint32_t kCarriesThePlayer = 0x35D;

constexpr bool IsPlayer(std::uint32_t object) { return object == kPlaceholder || IsRide(object); }

// On a ride everybody has the ride's body; elsewhere the copy is `character`, the body of the player it stands for.
constexpr std::uint32_t CopyObject(std::uint32_t object, std::uint32_t character) { return IsRide(object) ? object : character; }

// What they ride where that is an object of its own. Another player's Sora needs one more (ride_twin.cpp).
constexpr bool IsCarpet(std::uint32_t object) { return object == 0x168 || object == 0x5EA; }  // N_AL010_BTL, AL14_CARPET
constexpr bool IsVehicle(std::uint32_t object, std::uint8_t world) {
    return (IsCarpet(object) && world == 7) ||  // a carpet also lies in Atlantica
           object == 0x654 ||                    // F_TR140, the bike
           object == 0x841 ||                    // B_EX270_SIDECAR, the dragon ship's glider: each player steers their own
           object == 0x661 || object == 0x65C;   // PO07_F_PO080, the slider's sled; PO06_F_PO060_S, the balloon of 09/06
}

// What a game must not take for a shared enemy: each player has their own. Besides the vehicles that is the pot on Pooh's head in
// The Hunny Pot (F_PO080 in 09/01): shared, a friend's own pot was hidden and the host's shown, and the friend struck at nothing.
// And what the wind throws in A Blustery Rescue (PO06_F_PO040 in 09/06), for under a second each: every game throws at its player.
// And the light cycles' walls (F_TR100 in 11/02): they rise around the player and go once it is past. Shared, a friend further along
// the track saw none.
constexpr bool IsEachPlayersOwn(std::uint32_t object, std::uint8_t world, std::uint8_t room) {
    return IsVehicle(object, world) || (object == 0x6DC && world == 9 && room == 1) || (object == 0x65A && world == 9 && room == 6) ||
           (object == 0x3FA && world == 0x11 && room == 2);
}

}  // namespace kh2coop::player_body
