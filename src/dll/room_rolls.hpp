#pragma once
// Room script random picks, the same in every game of the party (room_rolls.cpp).

namespace kh2coop {

void RoomRollsInit();                          // from OnInit, after NetLinkInit
void RoomRollsFrame();                         // from OnFrame while co-op is on: the host's sends
void RoomRollsOnPacket(const char* buf, int n);  // "KH2o" packets from the host

}  // namespace kh2coop
