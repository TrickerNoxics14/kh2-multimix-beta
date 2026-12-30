#pragma once
// The host's Sora wears the gold crown and the friend's wears none, so the two players can be told apart
// (see crown.cpp).

#include <cstdint>

namespace kh2coop {

void CrownMarkInit(bool host);  // from NetLinkInit, once the role is known
void CrownSetRole(bool host);  // role change at the title (co-op off)
void CrownMarkFrame();          // from OnFrame while co-op is on

}  // namespace kh2coop
