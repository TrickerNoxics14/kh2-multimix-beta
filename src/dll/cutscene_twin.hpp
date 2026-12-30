#pragma once
// Other players' Sora shown in story cutscenes (see cutscene_twin.cpp).
// CUTSCENE_TWIN in kh2coop_player.ini (per player, default 1); 0 turns the feature off.

namespace kh2coop {

void SceneDoubleInit();   // called from OnInit, after NetLinkInit
void SceneDoubleFrame();  // called from OnFrame (debug trace only, KH2COOP_TWIN_TRACE=1)
bool SceneDoubleIsTwin(int actorId);  // true when this scene actor id is a stand-in for another player's Sora

}  // namespace kh2coop
