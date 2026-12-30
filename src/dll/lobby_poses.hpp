#pragma once

// How the lobby's characters stand: one of the poses in lobby_poses.inc (tools/make_lobby_poses.py), with the animation made for
// it, or breathing by a formula where there is none.
// No game code in here: tools/test_lobby_poses.cpp runs it as it is.

#include <cstddef>
#include <cstdint>

namespace kh2coop {

enum LobbyJoint : std::uint8_t {  // the order of tools/make_lobby_poses.py PARTS; the left side, then the right one
    kHips, kPelvis, kSpine, kChest, kHead, kShoulder, kElbow, kWrist, kLeg, kKnee, kAnkle, kJointsOfASide = 6, kLobbyJoints = kShoulder + 2 * kJointsOfASide
};
enum LobbyHold : std::uint8_t { kHoldNothing, kHoldPlace, kHoldHead, kHoldHips };  // what a hand rests on

struct LobbyMoves {                        // an animation of a pose, kLobbyKeyRate keys a second; the key after the last is the first
    const std::int16_t (*keys)[7];         // how far a track is from the pose: turn (x y z w), shift; key by key, all tracks of one key together
    std::uint8_t track[kLobbyJoints];      // of each joint; kLobbyStill: it does not move
    std::uint8_t tracks;
    std::uint16_t count;                   // keys
};
struct LobbyCloth {                        // a bone the wind takes: the hem of a jacket, a hood, a strand of hair
    std::int16_t bone;
    std::int16_t hangs[3];                 // the place it hangs from (128 = 1)
    std::int16_t out[3];                   // away from the body, where it cannot go (128 = 1); 0: it is free on all sides
    std::int16_t lift;                     // degrees in a full gust
};
struct LobbyPose {
    const std::int16_t (*bones)[8];        // its turn (x y z w), its place, its size
    const std::uint8_t* leads;             // the joint each bone goes with
    std::uint8_t joints[kLobbyJoints];     // the bone of each joint
    int count;
    LobbyHold left, right;
    bool sits;                             // the seat is at height 0, else the feet are
    const LobbyMoves* moves;               // null: it breathes
    const LobbyCloth* cloth;
    int cloths;
};
struct LobbyStand {
    const LobbyPose* pose;                 // null: this character has none, the game's own stance then
    float turn;                            // degrees, to the character's left
    float size;
    float look[2];                         // the two glances of a round: how far the head turns, degrees to the character's left
    float nod;                             // and how far it goes down with the second one
};

constexpr int kLobbyKeyRate = 10;
constexpr std::uint8_t kLobbyStill = 255;
constexpr int kLobbyFrameRate = 20;         // what the game plays of it: the hem of a jacket flutters twice a second
constexpr float kLobbyPoseSeconds = 16.0f;  // of the breathing: four breaths, two sways, two glances; then it starts over without a seam. No animation is longer
constexpr int kLobbyPoseBones = 240;       // no pose has more

// The pose of a character (characters.inc) on the lobby's stand n: 0 the host's in the middle, then in the order players come.
LobbyStand LobbyStandOf(const char* character, int stand);
// How long a round of its movement takes.
float LobbySecondsOf(const LobbyStand& stand);
// Every bone's matrix at a time, as the game keeps them: rows, in the character's own space. `out` has pose.count of them.
void LobbyPoseAt(const LobbyStand& stand, float seconds, float (*out)[4][4]);

}  // namespace kh2coop
