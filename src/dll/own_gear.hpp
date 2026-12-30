#pragma once
// Each player's own equipment and shortcuts (own_gear.cpp; who owns what: own_rules.hpp).

#include <cstddef>
#include <cstdint>

#include "own_rules.hpp"
#include "stock_swap_rules.hpp"

namespace kh2coop {

void OwnGearInit();
void OwnGearFrame();  // every frame (co-op on or off: the join's load starts before co-op is on)
// Our worn look changed (a save point's pick, at the room preload before our Sora is built): the old look's gear is kept
// and the new look's put on, through the stock.
void OwnGearLookChanged(unsigned before, unsigned after);
// What our Sora wears now, by own_rules.hpp's slots (0 for an empty one).
void OwnGearWorn(std::uint16_t (&out)[own_rules::kWornSlots]);
// The same as the player's own: a put-away Endless Void (endless_void.hpp) counts, not the stand-in worn for it.
void OwnGearOwnWorn(std::uint16_t (&out)[own_rules::kWornSlots]);
// Everything our Sora takes out of the stock: the worn slots, then the 8 battle item slots (stock_swap_rules.hpp).
void OwnGearSlots(std::uint16_t (&out)[stock_swap::kSlots]);
// Writes one of those slots, the stock left as it is (a refused trade: stock_sync.cpp).
void OwnGearSetSlot(unsigned slot, std::uint16_t item);
// The folder our kept files go in (the game's, or KH2COOP_PROFILE_DIR for a second game on this PC).
const char* OwnGearDir();
// Has a kept file written, whole or not at all, by a thread of its own (kept_files.hpp).
bool OwnGearWriteFile(const char* path, const void* data, std::size_t size);
// Waits for those writes: before a kept file is read.
void OwnGearSettleFiles();
void OwnGearExitDrain();  // the process is ending: writes what is left
// Renames a kept file that can't be read to "<path>.bad", so nothing is written over it.
void OwnGearSetAside(const char* path);
// The last written of kh2coop_<kind>_<id>_<look>.bin over every look; false when there is none.
bool OwnGearNewestFile(const char* kind, std::uint32_t id, char* out, std::size_t size);
// A friend: the host wrote a save (its sum, own_rules.hpp "an older save"): what we wear now is kept with it, if our
// game is the one of the host's load number `load`.
void OwnGearHostSaved(std::uint32_t save, std::uint32_t playthrough, std::uint32_t load);
// A friend: the load our title is about to run is the host's load number `load`, of the save with sum `save` (0: a new game).
void OwnGearHostSaveLoading(std::uint32_t save, std::uint32_t load);
std::uint32_t OwnGearRunLoad();  // the host's load number our running game came from (0: our own save)
// Goes up by one each time a save has just been loaded from the title (the detection OwnGearFrame uses for a friend's
// put-back, for every game: the save is in memory, the title's rows gone, our Sora not built yet). 0 before the first.
unsigned OwnGearLoadSerial();

}  // namespace kh2coop
