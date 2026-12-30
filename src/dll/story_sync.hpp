#pragma once
// Story progress sync, check + safe fix: see story_sync.cpp.

namespace kh2coop {

void StorySyncInit(bool host);                   // the world sync init, once the role is known
void StorySyncSetRole(bool host);                // the role changed
void StorySyncFrame();                           // each co-op frame (game thread)
void StorySyncOnPacket(const char* buf, int n);  // a "KH2w" packet

}  // namespace kh2coop
