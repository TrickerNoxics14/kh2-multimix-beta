#pragma once
// Spawn step: after a room loads, our Sora moves a little aside, the host's Sora to one side and the
// friend's to the other, so the two Soras don't spawn on one spot and slide apart (see spawn_step.cpp).

#include <cstdint>

namespace kh2coop {

void EntryStepInit(bool host);                     // from NetLinkInit, once the role is known
void EntryStepSetRole(bool host);                  // role change at the title (co-op off)
void EntryStepFrame();                           // from OnFrame: notices the end of a room load
void EntryStepBeforeUpdate(std::uintptr_t actor);  // from the per-entity update hook, before the game's update
void EntryStepCancel();  // our Sora was put back where he stood (save_look.cpp): no step from the entry spot

}  // namespace kh2coop
