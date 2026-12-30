// Which build of KH2 this is, by the exe's PE time stamp, and what a player is told when the mod can't work with it.
#pragma once

namespace kh2coop {

constexpr unsigned long kSteamExeStamp = 0x669E384A;  // the addresses in this DLL are this build's
constexpr unsigned long kEpicExeStamp = 0x669E44D8;

// The text for the player, or null when the mod works with this exe.
constexpr const wchar_t* ExeRefusal(unsigned long stamp) {
    if (stamp == kSteamExeStamp) return nullptr;
    if (stamp == kEpicExeStamp)
        return L"Multimix works with the Steam version of KH2 only. The game runs without co-op.";
    return L"Multimix does not know this version of KH2. The game runs without co-op.\n\n"
           L"Update the game in Steam or get the newest Multimix.";
}

}  // namespace kh2coop
