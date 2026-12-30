#pragma once
// Companion Sora actors for the other players, built in every room's spawn pass (see solo_copy.cpp).

namespace kh2coop {

void ExtraCopiesInit();  // called from NetLinkInit; the actual work runs inside the spawn hook
void ExtraCopiesSetRole(bool host);  // role or party change at the title (co-op off): recomputes the companion slots

}  // namespace kh2coop
