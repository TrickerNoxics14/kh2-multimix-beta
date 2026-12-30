#pragma once
// Shared story scenes and fight endings for both players (details in scene_sync.cpp). Enabled unless SCENE_SYNC=0.

namespace kh2coop {

void StoryStepInit(bool host);                 // called by NetLinkInit after HostWorldInit (the spawn sync verifies bytes first)
void StoryStepSetRole(bool host);              // role picked while running (title menu): remembers it and discards parked scenes and endings
void StoryStepOnHostRestart();                 // the host's game is a new one: its note numbers start again
void StoryStepOnPacket(const char* buf, int n);  // feeds in a "KH2T" packet received from the other game
void StoryStepFrame();                         // once per frame, on the game thread
bool SceneSyncSceneBusy();                     // a scene directive / permit / event object / running signal is live here
std::uint32_t SceneSyncTalkSerial();                // serial of the live Talk directive, 0 when none (restarts follow's hold)
bool SceneSyncTalkPending();                   // the host's Talk scene waits to start here (follow.cpp holds its reload)
void StoryStepDebugCupComplete();              // diagnostic only, behind explicit environment switches: queues a cup mission-complete

}  // namespace kh2coop
