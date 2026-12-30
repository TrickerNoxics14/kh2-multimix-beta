// The lobby characters' poses and their movement (lobby_poses.hpp).
//
// Where a pose has an animation, that is played. The others breathe: a breath straightens the back, lifts the chest and the
// shoulders and tips the head the other way, so it stays level; the weight goes slowly from side to side. The feet stay where they are, and so does a hand that rests on something: legs and
// arms are bent to fit. A leg or an arm that is straight in the pose is never bent for it: the hips or the shoulder give way.
// Legs that hang swing: crossed ones together, others by turns. Twice a round everyone looks round: the host at both friends,
// a friend at the host.
// Over it all goes the wind, from the left of the screen to the right, as on the box art: hems, hoods and hair follow it.

#include "lobby_poses.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace kh2coop {
namespace {

#include "lobby_poses.inc"

struct Spot {
    const LobbyPose* pose;
    float turn;
    float look[2], nod;  // LobbyStand
};
struct Stand {
    const char* character;
    float size;
    Spot middle, left, right;
};
// On the box art Roxas stands on the left with his hands in his pockets, Riku on the right with his back to us. The one with
// his hand over his eyes looks along the horizon; the others stand as in the game itself.
constexpr Spot kSora = {&kSoraSit, 0, {-20, 20}, 0}, kStance = {&kSoraStand, 0, {13, 0}, 0}, kLookout = {&kSoraStand2, 0, {-20, 16}, 0};
constexpr Spot kRoxas = {&kRoxasSit, 0, {-16, 16}, -4}, kSideways = {&kRoxasStand, 0, {16, 0}, -7}, kSidewaysIn = {&kRoxasStand, 50, {10, 0}, -7};
constexpr Stand kStands[] = {
    {"sora", 1, kSora, kStance, kLookout},
    {"sora_kh3", 1, kSora, kStance, kLookout},
    {"sora_kh1", 1, {&kKh1Sit, 0, {-22, 22}, 0}, {&kKh1Stand, 0, {13, 0}, 0}, {&kKh1Stand2, 0, {-20, 16}, 0}},
    {"roxas", 1, kRoxas, kSideways, kSidewaysIn},
    {"roxas_dual", 1, kRoxas, kSideways, kSidewaysIn},
    {"riku_sora", 1, kSora, {&kRikuSkinStand, 205, {8, 0}, 5}, {&kRikuSkinStand, 0, {8, 0}, 5}},
    {"riku", 0.92f, {&kRikuSit, 0, {-14, 14}, 0}, {&kRikuStand, 205, {8, 0}, 5}, {&kRikuStand, 0, {8, 0}, 5}},
};
constexpr float kTipped = 10;  // degrees towards us: the pillars are seen from 12 degrees above (tools/make_lobby_figures.py), the menu looks from 2
constexpr bool kLeftPose[] = {false, true, false, false, true, true};  // stands 1 to 5: no two neighbours the same

struct Vec {
    float x, y, z;
};
Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec operator-(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec operator*(Vec a, float k) { return {a.x * k, a.y * k, a.z * k}; }
float Dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec Cross(Vec a, Vec b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float Length(Vec a) { return std::sqrt(Dot(a, a)); }
Vec Unit(Vec a) { return a * (1.0f / Length(a)); }

struct Move {  // row vectors: p * turn + shift
    float r[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    Vec t {0, 0, 0};
};
Vec Turned(Vec p, const Move& m) {
    return {p.x * m.r[0][0] + p.y * m.r[1][0] + p.z * m.r[2][0], p.x * m.r[0][1] + p.y * m.r[1][1] + p.z * m.r[2][1], p.x * m.r[0][2] + p.y * m.r[1][2] + p.z * m.r[2][2]};
}
Vec operator*(Vec p, const Move& m) { return Turned(p, m) + m.t; }
Move operator*(const Move& a, const Move& b) {  // first a, then b
    Move out;
    for (int i = 0; i < 3; ++i) {
        const Vec v = Turned({a.r[i][0], a.r[i][1], a.r[i][2]}, b);
        out.r[i][0] = v.x, out.r[i][1] = v.y, out.r[i][2] = v.z;
    }
    out.t = a.t * b;
    return out;
}
Move Shift(Vec by) {
    Move m;
    m.t = by;
    return m;
}
Move About(Vec p, Vec axis, float radians) {  // counter-clockwise, looking against the axis
    const Vec a = Unit(axis);
    const float c = std::cos(radians), s = std::sin(radians), k = 1 - c;
    Move m;
    const float r[3][3] = {{c + a.x * a.x * k, a.y * a.x * k + a.z * s, a.z * a.x * k - a.y * s},
                           {a.x * a.y * k - a.z * s, c + a.y * a.y * k, a.z * a.y * k + a.x * s},
                           {a.x * a.z * k + a.y * s, a.y * a.z * k - a.x * s, c + a.z * a.z * k}};
    std::memcpy(m.r, r, sizeof(r));
    m.t = p - Turned(p, m);
    return m;
}
constexpr float kPi = 3.14159265f, kDegree = kPi / 180;
Move Onto(Vec p, Vec from, Vec to) {  // the least turn about p that brings one direction onto the other
    const Vec u = Unit(from), v = Unit(to), axis = Cross(u, v);
    const float s = Length(axis);
    return s < 1e-6f ? Move{} : About(p, axis, std::atan2(s, Dot(u, v)));
}

constexpr float kNearlyStraight = 0.985f;
struct Limb {  // its three joints in the pose
    Vec a, b, c;
    float upper, lower, longest;
    Limb(Vec a_, Vec b_, Vec c_) : a(a_), b(b_), c(c_), upper(Length(b_ - a_)), lower(Length(c_ - b_)) { longest = (std::max)(Length(c_ - a_), kNearlyStraight * (upper + lower)); }
    // its two parts, carried by `root`, with the end at `goal`, bent the way they were
    void Reach(Move root, Vec goal, Move& first, Move& second) const {
        const float missing = Length(goal - a * root) - longest;
        if (missing > 0) root = root * Shift(Unit(goal - a * root) * missing);
        const Vec a1 = a * root, b1 = b * root, c1 = c * root, way = Unit(goal - a1);
        const float far = Length(goal - a1);
        Vec out = (b1 - a1) - way * Dot(b1 - a1, way);
        out = Length(out) > 1e-4f ? Unit(out) : Unit(Vec{0, 0, 1} - way * way.z);
        const float x = (upper * upper - lower * lower + far * far) / (2 * far);
        const Vec bend = a1 + way * x + out * std::sqrt((std::max)(0.0f, upper * upper - x * x));
        first = root * Onto(a1, b1 - a1, bend - a1);
        second = first * Onto(b * first, c * first - b * first, goal - b * first);
        (void)c1;
    }
};

Move MoveOf(const float (&v)[7]) {  // turn (x y z w, any length), shift
    const float x = v[0], y = v[1], z = v[2], w = v[3], n = 2 / (x * x + y * y + z * z + w * w);
    Move m;
    const float r[3][3] = {{1 - n * (y * y + z * z), n * (x * y + z * w), n * (x * z - y * w)},
                           {n * (x * y - z * w), 1 - n * (x * x + z * z), n * (y * z + x * w)},
                           {n * (x * z + y * w), n * (y * z - x * w), 1 - n * (x * x + y * y)}};
    std::memcpy(m.r, r, sizeof(r));
    m.t = {v[4], v[5], v[6]};
    return m;
}
void Numbers(const std::int16_t* v, float (&out)[7]) {
    for (int i = 0; i < 7; ++i) out[i] = v[i] / (i < 4 ? 32767.0f : 128.0f);
}
Move BoneOf(const std::int16_t (&v)[8]) {
    float n[7];
    Numbers(v, n);
    return MoveOf(n);
}

void Play(const LobbyMoves& a, float seconds, Move (&m)[kLobbyJoints]) {
    const float at = seconds * kLobbyKeyRate, key = std::floor(at + 1e-3f), t = (std::max)(0.0f, at - key);
    const int from = static_cast<int>(key) % a.count, to = (from + 1) % a.count;
    for (int j = 0; j < kLobbyJoints; ++j) {
        if (a.track[j] == kLobbyStill) continue;
        float x[7], y[7];
        Numbers(a.keys[from * a.tracks + a.track[j]], x);
        Numbers(a.keys[to * a.tracks + a.track[j]], y);
        for (int i = 0; i < 7; ++i) x[i] += (y[i] - x[i]) * t;
        m[j] = MoveOf(x);
    }
}

// How far the wind has taken a piece of cloth. It comes in gusts that reach the left side first; what hangs on the side away from
// it is lifted, what it blows against the body stays there. It is sewn on: it goes sideways only a little.
void Blow(const LobbyCloth& c, const Move& joint, float seconds, float round, Move& m) {
    constexpr Vec wind {1, 0, 0};
    const Vec from = Vec{c.hangs[0] / 128.0f, c.hangs[1] / 128.0f, c.hangs[2] / 128.0f} * joint, hangs = m.t - from;
    const Vec out = Turned({c.out[0] / 128.0f, c.out[1] / 128.0f, c.out[2] / 128.0f}, joint);
    const float wind_out = Dot(wind, out);
    const auto wave = [&](float hertz, float late) {  // a whole number of times a round
        return std::sin(2 * kPi * (std::max)(1.0f, std::round(hertz * round)) * seconds / round - late);
    };
    const float gust = 0.55f + 0.26f * wave(0.16f, 0.01f * m.t.x) + 0.19f * wave(0.41f, 1.7f + 0.02f * m.t.x);
    const float flutter = gust * (0.6f * wave(1.7f, 0.11f * m.t.x + 0.07f * m.t.z) + 0.4f * wave(2.6f, 0.9f + 0.17f * m.t.x - 0.05f * m.t.z));
    const Vec push = out.x == 0 && out.y == 0 && out.z == 0 ? wind * (gust + 0.3f * flutter)
                   : (wind - out * wind_out) * (0.28f * gust) + out * (std::max)(0.0f, wind_out * gust + 0.16f * gust + 0.3f * flutter);
    const Vec axis = Cross(hangs, push);
    if (Length(axis) > 1e-3f) m = m * About(from, axis, c.lift * kDegree * Length(push));
}

float Glance(float seconds, float from) {  // 0, then 1 for a while, then 0 again
    constexpr float turns = 1.2f, stays = 1.6f;
    const auto ease = [](float t) {
        t = (std::min)(1.0f, (std::max)(0.0f, t));
        return t * t * (3 - 2 * t);
    };
    return ease((seconds - from) / turns) - ease((seconds - from - turns - stays) / turns);
}

void Breathe(const LobbyPose& pose, float breath, float sway, float look, float nod, Move (&m)[kLobbyJoints]) {
    Vec at[kLobbyJoints];
    for (int i = 0; i < kLobbyJoints; ++i) at[i] = BoneOf(pose.bones[pose.joints[i]]).t;
    const Vec* right = at + kJointsOfASide;  // right[kShoulder] is the right shoulder
    const Vec up {0, 1, 0}, side = Unit({at[kShoulder].x - right[kShoulder].x, 0, at[kShoulder].z - right[kShoulder].z}), ahead = Cross(side, up);
    const Limb legs[2] = {{at[kLeg], at[kKnee], at[kAnkle]}, {right[kLeg], right[kKnee], right[kAnkle]}};

    Vec hips {0, 0, 0};
    if (!pose.sits) {
        hips = side * (1.6f * sway);
        float down = 0.5f * breath;
        for (const Limb& l : legs) {  // a straight leg goes round its foot as it is
            const Vec d = l.a + hips - l.c;
            const float flat = d.x * d.x + d.z * d.z;
            if (Length(l.a - l.c) > kNearlyStraight * (l.upper + l.lower)) down = (std::max)(down - 0.5f * breath, d.y - std::sqrt((std::max)(0.0f, l.longest * l.longest - flat)));
        }
        hips.y = -down;
    }
    m[kHips] = Shift(hips);
    m[kPelvis] = pose.sits ? m[kHips] : About(at[kPelvis], ahead, 0.9f * kDegree * sway) * m[kHips];
    m[kSpine] = About(at[kSpine], ahead, -1.6f * kDegree * sway) * About(at[kSpine], side, -2.3f * kDegree * breath) * m[kHips];
    m[kChest] = About(at[kChest], side, -2.1f * kDegree * breath) * m[kSpine];
    m[kHead] = About(at[kHead], ahead, 1.2f * kDegree * sway) * About(at[kHead], side, kDegree * nod) * About(at[kHead], up, kDegree * (3.0f * sway + look)) * About(at[kHead], side, 3.4f * kDegree * breath) * m[kChest];
    const bool hangs[2] = {at[kKnee].y - at[kAnkle].y > 20, right[kKnee].y - right[kAnkle].y > 20};
    const bool crossed = Dot(at[kAnkle] - right[kAnkle], side) < 0.5f * Dot(at[kKnee] - right[kKnee], side);
    const Move root = m[kChest] * Shift(up * (0.9f * breath));
    for (int s = 0; s < 2; ++s) {
        Move* o = m + s * kJointsOfASide;
        const Vec* j = at + s * kJointsOfASide;
        const LobbyHold hold = s ? pose.right : pose.left;
        if (hold != kHoldNothing) {
            o[kWrist] = hold == kHoldHead ? m[kHead] : hold == kHoldHips ? m[kHips] : Move{};
            Limb(j[kShoulder], j[kElbow], j[kWrist]).Reach(root, j[kWrist] * o[kWrist], o[kShoulder], o[kElbow]);
        } else {
            o[kShoulder] = About(j[kShoulder], ahead, (s ? -1.5f : 1.5f) * kDegree * breath) * root;
            o[kElbow] = o[kWrist] = About(j[kElbow], side, -2.4f * kDegree * breath) * o[kShoulder];
        }
        if (!pose.sits) {
            legs[s].Reach(m[kHips], j[kAnkle], o[kLeg], o[kKnee]);
            o[kAnkle] = {};
        } else {  // from where it hangs forward, away from the pillar
            o[kLeg] = {};
            const float turn = hangs[0] && hangs[1] && !crossed ? 9.0f * (s ? 1 - breath : breath) : 3.0f * (1 + sway);
            o[kKnee] = o[kAnkle] = hangs[s] ? About(j[kKnee], side, -turn * kDegree) : Move{};
        }
    }
}

}  // namespace

LobbyStand LobbyStandOf(const char* character, int stand) {
    for (const Stand& s : kStands) {
        if (std::strcmp(s.character, character) != 0) continue;
        const Spot& at = stand <= 0 ? s.middle : kLeftPose[stand % 6] ? s.left : s.right;
        return {at.pose, at.turn, s.size, {at.look[0], at.look[1]}, at.nod};
    }
    return {nullptr, 0, 1, {0, 0}, 0};
}

float LobbySecondsOf(const LobbyStand& stand) {
    return stand.pose->moves ? static_cast<float>(stand.pose->moves->count) / kLobbyKeyRate : kLobbyPoseSeconds;
}

void LobbyPoseAt(const LobbyStand& stand, float seconds, float (*out)[4][4]) {
    const LobbyPose& pose = *stand.pose;
    seconds = std::fmod(seconds, LobbySecondsOf(stand));
    const float round = seconds * 2 * kPi / kLobbyPoseSeconds, first = Glance(seconds, 3), second = Glance(seconds, 10.5f);
    Move joints[kLobbyJoints];
    if (pose.moves) Play(*pose.moves, seconds, joints);
    else Breathe(pose, 0.5f - 0.5f * std::cos(4 * round), std::sin(2 * round), stand.look[0] * first + stand.look[1] * second, stand.nod * second, joints);
    const Move turn = About({0, 0, 0}, {0, 1, 0}, stand.turn * kDegree) * About({0, 0, 0}, {1, 0, 0}, kTipped * kDegree);
    for (Move& m : joints) m = m * turn;
    const LobbyCloth* cloth = pose.cloth;  // in the order of the bones
    for (int i = 0; i < pose.count; ++i) {
        const Move& joint = joints[pose.leads[i]];
        Move m = BoneOf(pose.bones[i]) * joint;
        if (cloth != pose.cloth + pose.cloths && cloth->bone == i) Blow(*cloth++, joint, seconds, LobbySecondsOf(stand), m);
        const float size = pose.bones[i][7] / 16384.0f;
        for (int k = 0; k < 3; ++k) {
            for (int c = 0; c < 3; ++c) out[i][k][c] = m.r[k][c] * size;
            out[i][k][3] = 0;
        }
        out[i][3][0] = m.t.x, out[i][3][1] = m.t.y, out[i][3][2] = m.t.z, out[i][3][3] = 1;
    }
}

}  // namespace kh2coop
