#pragma once
#include <cstddef>
#include <cstdint>
namespace kh2coop {
// Online parties: the other players' equipment in the Items / Equipment picker, read-only (party_gear.cpp's data).
void PartyMenuInstallOnline();
// Once per frame: finishes the seven-card main page build.
void PartyMenuFrame();
// The main page's cards while it is up: whose card (a player id, -1: a companion) and where its HP / MP block shows its
// name (the text's middle, in the menu's 512 x 416 space), drawn at `scale`. Returns how many (0: the game's own page).
struct PartyMenuCard {
    int player;
    int nameX, nameY;
    float scale;
};
int PartyMenuMainCards(PartyMenuCard* out, int capacity);
// The next main page has one row more (ready_menu.cpp's Ready), which reaches down beside the HP / MP blocks: with four or
// more cards the blocks and models are drawn smaller, all of them to the right of the list.
void PartyMenuBesideList(bool on);
// Used by the existing shared-progress item hook so only one detour owns the
// native item-return function. callerRva is the original native caller.
bool PartyMenuBlockLocalInventory(std::uintptr_t callerRva,unsigned item);
// Native-menu backing storage. These helpers do not replace live party slots.
struct PartyMenuMember {
    std::uint8_t row[0x20];
    std::uint8_t player; // 0 = native companion, 1/2 = actual human owner
    bool remote;
};
// Sora, the other players, then the companions (up to five entries).
// Reads native rows without changing count, footer, or live party data.
std::size_t PartyMenuMembers(const void* nativeRoster, PartyMenuMember* out,
                             std::size_t capacity);
// These rows are a shadow model. Never memcpy them over the original native
// roster: its destructor has exactly four slots and owns the native sheets.
} // namespace kh2coop
