#pragma once
#include <cstdint>
namespace kh2coop {
void CharacterSkinInit();
bool CharacterSkinEntry(std::uintptr_t row);
std::uint32_t CharacterSkinObject(std::uint32_t object,bool peer);
std::uint32_t CharacterSkinObjectForPlayer(std::uint32_t object,unsigned playerId);
// The base body of a character of characters.inc, whoever wears it (Sora's when its files are missing).
std::uint32_t CharacterLookObject(unsigned character);
bool CharacterModelHeld(std::uint32_t object);  // its model file is read and stays: a group of the game's file list holds it
// The main pause page builds another player's card (party_menu.cpp SetCard): a menu model of his look's object is
// built as it is (not as our own look) when its model file is loaded (his copy's in the room), else as before.
void CharacterSkinRemoteCard(bool on);
std::uint32_t CharacterBaseObject(std::uint32_t object);
std::uint16_t CharacterBaseForm(int form);
// Online: our own look (CHARACTER, kh2coop_player.ini; 0 = Sora) goes to the other games in the link's features
// packet (avatar_link.cpp), and theirs comes back here. playerId: the sender in three-player mode, else -1.
unsigned CharacterSkinOwnLook();
void CharacterSkinPeerLook(int playerId,unsigned look);
// What this game shows for a look another game names: the beta's stand-in, Sora when its files aren't here.
unsigned CharacterSkinShownLook(unsigned look);
// Our look picked at a save point (save_look.cpp): worn from the next room preload on and saved as CHARACTER. False
// when the looks are off or that look isn't installed.
bool CharacterSkinSetOwnLook(unsigned look);
unsigned CharacterSkinNextOwnLook();  // the look we wear from the next room on (that pick, else the current one)
bool CharacterSkinAnyRikuLook();      // we or another player wear a Riku look (this room's or the next room's looks)
bool CharacterSkinReady();            // the look hooks are in
void CharacterSkinPartyOn();  // a friend's game switched to the online three-player party (avatar_link.cpp)
void CharacterSkinSetParty(bool on);  // a role from the title's ONLINE menu: a party of 3 or 4, or not (forgets their looks)
bool CharacterSkinInstalled(unsigned look);  // the look's files are in the mod folder (Sora: always)
const char* CharacterSkinAssetRoot();        // the mod folder (<mod_path>\kh2), "" before CharacterSkinInit
bool CharacterBodyRow(std::uint32_t object);  // a body character's player row (Riku): no party AI script on it
// That body character's own weapon object (Riku's Way to the Dawn), 0 for any other object.
std::uint32_t CharacterBodyWeapon(std::uint32_t object);
// The game object whose voice a look speaks with (look_voice.cpp): Riku's 0x819 for the body character Riku and for
// his look on Sora's moves; 0 for Sora and his looks (their own voice). By actor object id, or for our own look (the
// one we wear from the next room on).
std::uint32_t CharacterVoiceObject(std::uint32_t object);
std::uint32_t CharacterOwnVoiceObject();
std::uint32_t CharacterVoiceObjectOfRow(std::uintptr_t row);
// Each frame (alone or in co-op): a dual-wield look's actors (ours and the other players' copies) keep the game's
// dual-wield form only while it builds them; then their form is 0 (no Drive Form), so Magic and Drive work.
void CharacterSkinDualFrame();
bool CharacterDualActor(std::uintptr_t actor);  // the actor is built from a dual-wield look's row  // by the actor's row (a skin's actor has Sora's id)
}
