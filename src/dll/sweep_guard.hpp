// A spin-breaker for the game's actor-removal sweep (exe+0x3BEEC0). The rules are in sweep_guard_rules.hpp.
#pragma once

namespace kh2coop::sweep_guard {

void SweepGuardInit();   // from OnInit: reads the switch and starts the watcher thread
void SweepGuardFrame();  // from the always-on frame work: tells the watcher that the game thread is alive

}  // namespace kh2coop::sweep_guard
