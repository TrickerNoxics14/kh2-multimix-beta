#pragma once
#include <cstdint>

namespace kh2coop {
// A friend's cutscene text waits for the host's page. Its own presses work again once the host isn't showing this
// message: the host is in another room, plays none of this scene (10 s: room loads are held together, and a friend
// may run just ahead), or never announces the message (30 s). A host who sits on a page or pauses keeps us waiting,
// until the message is forgotten (dialogue_sync.cpp kKeepMs).
constexpr bool DialogueOwnPresses(bool hostHasMessage, bool hostElsewhere, bool hostShowsScene, std::uint64_t quietMs) {
    if (hostHasMessage) return hostElsewhere && quietMs > 30000;
    return hostElsewhere || (!hostShowsScene && quietMs > 10000) || quietMs > 30000;
}
void DialogueSyncInit(bool host);
void DialogueSyncSetRole(bool host);  // the role changed (title screen only): store it, drop cached pages
void DialogueSyncFrame();
void DialogueSyncOnPacket(const char* data, int size);
bool DialogueSyncMirrorOpen();  // a friend shows the host's field talk window (no talk of its own meanwhile)
}
