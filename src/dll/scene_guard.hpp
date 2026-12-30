#pragma once
// Keeps the co-op hooks out of scenes they were not written for (the Gummi Ship mission; see scene_guard.cpp).

namespace kh2coop {

void SceneGuardInput(void* input);  // from the input hook: on the World Map the friend's game plays the host's buttons
bool SceneGuardRelayArmed();        // the friend's game is playing the host's World Map buttons now (its Start too)
void SceneGuardFrame();  // from OnFrame (every frame)
// "KH2J" packets (a Gummi mission is running here): the other game keeps the link alive while it hears them.
void SceneGuardOnPacket(const char* buf, int n);
bool SceneGuardPeerInMission();  // the other game said it is in a special scene within the last 2 s
bool SceneGuardCoopPaused();     // co-op is off only because a special scene runs (it comes back with the field)

}  // namespace kh2coop
