#pragma once

#include <cstdint>

#include "puppet.hpp"

namespace kh2coop {

// The party's other network players (3 to 5 players). All remote actors are
// registered; the two-player path continues to use the original puppet singleton.
// The canonical peer is the one the puppet singleton follows; the extra peers are
// the others (one with three players, two with four, three with five).
void PartyPlayersInit();
void PartyPlayersGrow();  // the party got more places; who is here stays known
void PartyPlayersFrame();
void PartyPlayersBeginSpawn();
void PartyPlayersRegisterActor(std::uintptr_t actor, int peerId);
void PartyPlayersOnPose(unsigned peerId, const PeerPose& pose);
std::uintptr_t PartyPlayerForPeer(unsigned peerId);
int PartyPeerForActor(std::uintptr_t actor);
bool PartyPlayerPoseForActor(std::uintptr_t actor, PeerPose& pose);
bool PartyPlayersEnabled();
// That player is in the party now: his game sent us something in the last 8 s (any room, a load included). A place of
// the party's size that nobody has taken is never here. False for our own id.
bool PartyPlayerHere(unsigned peerId);
// Three to five players only: -1 with two (PartyPlayersEnabled() is false), where the other player's id is the link's
// (1 - NetLinkPlayerId()). Don't use it as "the other player" without that case (copy_keyblade.cpp's CanonicalPlayer).
int PartyPlayersCanonicalPeer();
int PartyPlayersExtraPeer(unsigned index = 0);  // -1 past the last extra peer
unsigned PartyPlayersExtraCount();
// A player who stands in our room without a Sora copy, because the party got its place after the room was built; -1: none.
// The next room load builds the copy; PartyPlayersReloaded() says that one was asked for (once per room).
int PartyPlayersMissingCopy();
void PartyPlayersReloaded();

}  // namespace kh2coop
