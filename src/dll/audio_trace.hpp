#pragma once

namespace kh2coop {

// Opt-in trace of the game's BGM filename request function. Must be called
// after the hook engine is initialized (StartSaveGuard does that in our startup).
void AudioTraceInit();

}  // namespace kh2coop
