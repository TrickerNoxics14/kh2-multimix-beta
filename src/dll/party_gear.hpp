#pragma once
// Each player's equipment, sent to the other players for the pause menu. Players see each other's equipment; each changes
// only their own, the host can change everyone's, and it is saved.

#include <cstdint>

namespace kh2coop {

constexpr int kGearRecordSize = 0x114;  // Sora's record, save+0x24F0 (Keyblade, armor, accessories, abilities...)
constexpr int kGearForms = 5;           // the Drive Forms' records (save+0x32F4 + 0x38 * k): their Keyblades
constexpr int kGearStockCounts = 0x140, kGearStockFlags = 0x20;  // save+0x3580 / save+0x36C0: the party's stock

struct PartyGearView {
    std::uint8_t record[kGearRecordSize];
    std::uint16_t formWeapons[kGearForms];
    std::uint16_t shortcuts[4];
    std::uint8_t stockCounts[kGearStockCounts], stockFlags[kGearStockFlags];
    std::uint8_t level;   // our Sora's level (stat sheet)
    std::uint32_t revision;  // changes with any of the above
    std::uint32_t ageMs;     // since the last packet
};

// FormWeapon: a Drive Form's Keyblade (slot k = the form record save+0x32F4 + 0x38 * k).
enum class PartyGearSlot : std::uint8_t { Weapon, Armor, Accessory, FormWeapon };

// Our own Sora's level, Keyblade, armor and accessory ids from the save record (the one reader the status block uses; armor and
// accessory are 0 when the slot holds none). False when the save is not loaded. The caller guards against a faulting read.
bool ReadOwnGear(std::uint8_t& level, std::uint16_t& weapon, std::uint16_t& armor, std::uint16_t& accessory);
void PartyGearInit();                          // from NetLinkInit
void PartyGearSetRole(bool host);              // role change at the title (co-op off): clears the per-peer state
void PartyGearOnPeerRestart(unsigned playerId);  // that player's game is a new one: its revisions start at 1 again
void PartyGearOnPacket(const char* buf, int n);  // a "KH2q" packet
void PartyGearFrame();                         // each co-op frame (game thread)
// The latest equipment of that player (zero-based player id), false when none came yet.
bool PartyGearOf(unsigned playerId, PartyGearView& out);
// The host only: change one slot of another player's equipment (zero-based id): Keyblade, armor, accessory, form Keyblade. His game applies it the way its own
// equip does (his stock) when he's in the field with no menu open, and keeps it (own_gear.cpp). False: not sent.
bool PartyGearRequestEdit(unsigned playerId, PartyGearSlot kind, int slot, std::uint16_t expected, std::uint16_t item);
void PartyGearDebugRestart();          // test only: our edits count from 1 again, as in a restarted game
void PartyGearDebugEdit(int playerId);  // test only (host): a harmless edit the other game logs and refuses

}  // namespace kh2coop
