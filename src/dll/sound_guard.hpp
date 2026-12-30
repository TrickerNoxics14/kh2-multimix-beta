#pragma once

#include <cstdint>

namespace kh2coop {

// The game's sound fiber (exe+0x1DF7B0) reads the +0x20 pointer of an "ORIGIN" message with no check; a dangling one
// faults in memcmp. Installs the guard and the probe rings (the last 32 messages and the last 32 registry destroys).
// Call after the hook engine starts.
void SoundGuardInit();
// Logs both rings (rate-limited): at Game Over, and from the crash handler.
void SoundGuardDump(const char* why);
// Crash handler: when the stack holds the sound fiber's frames (exe+0x1DF835 and 0x13B32F), says so and dumps the rings.
void SoundGuardCrashNote(std::uintptr_t rsp, std::uintptr_t faultAddress);

}  // namespace kh2coop
