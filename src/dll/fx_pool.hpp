#pragma once
// Provides a larger effect pool and logs each room's peak usage (see fx_pool.cpp).

namespace kh2coop {

void EffectPoolInit();   // from NetLinkInit
void EffectPoolFrame();  // from OnFrame while co-op is on (game thread)

}  // namespace kh2coop
