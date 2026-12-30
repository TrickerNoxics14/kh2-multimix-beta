// The players in the lobby and what each one does. Plain logic, no game calls.
// Every game hears every other game's state (party_save.cpp SendState), so a friend's lobby shows the whole party.
#pragma once
#include <cstdint>

namespace kh2coop::lobby_party {

// party_save.cpp's State, as it goes over the link.
enum State : std::uint8_t { kReady = 0, kGettingReady = 1, kLoading = 2, kPlaying = 3, kStartingUp = 4, kAlone = 5 };

struct Seat {
    bool here = false, host = false, mismatch = false;
    std::uint8_t state = kStartingUp;
};

// A host in the lobby is "Host": the friends wait for its pick. A friend in the lobby is ready, whatever its title is busy
// with (there is no ready system): a save picked now reaches it as soon as its title can load.
constexpr const char* StateText(const Seat& s) {
    if (!s.here) return "";
    if (s.mismatch) return "Other Version";
    if (s.state == kLoading) return "Loading";
    if (s.state == kPlaying) return "Playing";
    if (s.state == kAlone) return "Playing Alone";
    if (s.host) return "Host";
    return "Ready";
}

}  // namespace kh2coop::lobby_party
