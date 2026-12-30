#pragma once
// One shared item stock for the whole party: with 6 Potions, one player equipping 2 and another 2, using 1 makes the
// total 5 for everyone. Every pickup goes to everyone and gear is in the stock too; what a player wears stays theirs.
// stock_sync.cpp has the design.
#include <cstdint>

namespace kh2coop {

void StockSyncInit(bool host);                   // from HostWorldInit, after ChestSyncInit (which may own the item get)
void StockSyncSetRole(bool host);                // role changed while co-op is off
void StockSyncFrame();                           // from HostWorldFrame (game thread)
void StockSyncOnPacket(const char* buf, int n);  // a "KH2i" packet
bool StockSyncOn();

// The item get (exe+0x3C3F00) runs through here (chest_sync.cpp's hook, or ours when chest sync is off). A give every
// game makes on its own (a chest's treasure call, a script's item trap) and an item a friend's join hands back (the
// host's, not the party's) are noted as not this game's change, so they are not sent to the host.
using StockItemGetFn = int(__fastcall*)(int item, int recipient, unsigned char equip);
int StockSyncItemGet(StockItemGetFn real, int item, int recipient, unsigned char equip, std::uintptr_t returnRva);
// The item take (exe+0x3C49C0) runs through here too (party_menu.cpp's hook): what the story takes in every game is not sent.
using StockItemTakeFn = std::uintptr_t(__fastcall*)(unsigned item, int owner);
std::uintptr_t StockSyncItemTake(StockItemTakeFn real, unsigned item, int owner, std::uintptr_t returnRva);

// chest_sync.cpp, a friend's own open: keep the chest's item in this friend's table until the host has given it too.
void StockSyncShowGive(std::uint16_t item);

// own_gear.cpp, a friend's join (the leader's save just loaded): a fresh baseline before its own gear is put back; the
// items handed back to the stock meanwhile are the host's copies, not the party's.
void StockSyncJoinBegin();
void StockSyncJoinEnd();
// A copy of the host's gear the friend keeps wearing (its own item wasn't in the stock): handing it back later is no
// gain for the party.
void StockSyncLoan(std::uint16_t item);
int StockSyncLentCount(std::uint16_t item);  // the loans of this item not handed back yet

// Debug command 45 (tools/debug_cmd.py stock show | set <cell> <count> | give <item> | global <item>).
void StockSyncDebug(int amount);

}  // namespace kh2coop
