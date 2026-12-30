#pragma once

namespace kh2coop {

// Where an actor is drawn, as x, y, z: its place field, or row 3 of its world matrix (actor+0x40) when the field reads
// exactly (0,0,0). A script-held actor (attached to a grabber, or in another set's motion) reads that while drawn right.
inline const float* ShownPlace(const float* place, const float* worldMatrix) {
    return place[0] == 0.0f && place[1] == 0.0f && place[2] == 0.0f ? worldMatrix + 12 : place;
}

// Does the pose we send take the drawn place? A script-held Sora reads exactly (0,0,0): in another set's motion, or
// attached to an object in any motion (a hit during a ride). The others would take (0,0,0) for a room still loading.
inline bool SendsDrawnPlace(const float* place, bool otherBank, bool attached) {
    return (otherBank || attached) && place[0] == 0.0f && place[1] == 0.0f && place[2] == 0.0f;
}

// A place that is really the middle of the room. Roxas pulls the player there for his clash, and the other games take exactly
// (0,0,0) for a room still loading: the copy froze where it stood until the clash was over. A hair above says it is a place.
inline void NameTheMiddle(float* place) {
    if (place[0] == 0.0f && place[1] == 0.0f && place[2] == 0.0f) place[1] = -0.01f;
}

}  // namespace kh2coop
