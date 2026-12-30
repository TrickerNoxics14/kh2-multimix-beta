#pragma once

namespace kh2coop {
void PartyLineupInit(bool host);                // from HostWorldInit, once the role is known
void PartyLineupSetRole(bool host);             // role changed while co-op is off (docs/ONLINE_INGAME.md)
void PartyLineupOnPacket(const char* buf, int n);  // a "KH2y" packet: the host's party entry, or the friend's request
void PartyLineupFrame();                        // from OnFrame while co-op is on (game thread)
}
