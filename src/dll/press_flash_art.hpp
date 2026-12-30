#pragma once
// The picture and the layout of the flash a press of a reaction command gives (press_flash.cpp): ten spikes around the
// button's sign, and the prompt's triangle on its way out, each in the player's color. Our own drawing, made when the game
// starts. No game calls.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "face_fit.hpp"

namespace kh2coop::press_art {

constexpr int kPictureW = 1024, kPictureH = 512, kPlayers = 6;
constexpr int kStarCell = 256, kTriangleW = 640, kTriangleH = 512;

// Sizes in pixels of a 1280 x 720 screen, where they were drawn.
constexpr float kPixelsPerUnitX = 1.875f, kPixelsPerUnitY = 720.0f / 416.0f;  // the 2D space is 512 x 416 on the middle 4:3
constexpr int kSpikes = 10;
constexpr float kSpikeIn = 44, kSpikeOut = 88, kSpikeWidth = 0.13f, kSpikeTurn = 0.16f;
constexpr float kStarHalf = 116;  // the cell's half side
constexpr float kSide = 150, kSideUp = 158, kSideDown = 97, kLine = 2.5f, kTriangleEdge = 30;

enum Look { kWhole = 0, kEven = 1, kOdd = 2, kLeaving = 3, kLooks = 4 };
constexpr int LookOf(int player, Look look) { return player * kLooks + look; }

struct Point {
    float x, y;
};

inline float FromLine(Point p, Point a, Point b) {
    const float dx = b.x - a.x, dy = b.y - a.y;
    const float t = std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / (dx * dx + dy * dy), 0.0f, 1.0f);
    return std::hypot(p.x - a.x - t * dx, p.y - a.y - t * dy);
}
// How far `p` is outside a triangle; inside it, below 0.
inline float FromTriangle(Point p, const Point (&t)[3]) {
    bool left = true, right = true;
    float d = 1e9f;
    for (int i = 0; i < 3; ++i) {
        const Point a = t[i], b = t[(i + 1) % 3];
        const float side = (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
        left = left && side >= 0;
        right = right && side <= 0;
        d = std::min(d, FromLine(p, a, b));
    }
    return left || right ? -d : d;
}
// A clean edge with a soft light around it (0 to 1).
inline float Lit(float outside, float glow, float reach) {
    if (outside > 3 * reach) return 0;
    const float edge = std::clamp(0.5f - outside, 0.0f, 1.0f), light = glow * std::exp(-outside * outside / (reach * reach));
    return outside <= 0 ? 1.0f : std::max(edge, light);
}

// 256 greys as the game keeps such pictures (IMGD, row after row): each shade is white, as solid as its number says.
inline std::vector<std::uint8_t> Picture() {
    constexpr std::uint32_t kPixels = static_cast<std::uint32_t>(kPictureW) * kPictureH;
    const std::uint32_t head[16] = {face_fit::kImgd, 0x100, 0x40, kPixels, 0x40 + kPixels, 0x400, 0xFFFFFFFF, kPictureW | kPictureH << 16,
                                    10 | 9 << 16 /* 2^10 x 2^9 */, kPictureW / 64 | 0x13 << 16, 0xFFFFFFFF, 0x100010, 1, 0x30005, 0, 3};
    std::vector<std::uint8_t> out(0x40 + kPixels + 0x400, 0);
    std::memcpy(out.data(), head, sizeof head);
    const auto put = [&](int x, int y, float v) { out[0x40 + static_cast<std::size_t>(y) * kPictureW + x] = static_cast<std::uint8_t>(v * 255 + 0.5f); };
    for (int half = 0; half < 2; ++half) {
        Point spikes[kSpikes / 2][3];
        for (int i = 0; i < kSpikes / 2; ++i) {
            const float a = 6.2831853f * (i * 2 + half) / kSpikes - 1.5707963f + kSpikeTurn;
            spikes[i][0] = {kSpikeIn * std::cos(a - kSpikeWidth), kSpikeIn * std::sin(a - kSpikeWidth)};
            spikes[i][1] = {kSpikeOut * std::cos(a), kSpikeOut * std::sin(a)};
            spikes[i][2] = {kSpikeIn * std::cos(a + kSpikeWidth), kSpikeIn * std::sin(a + kSpikeWidth)};
        }
        for (int y = 0; y < kStarCell; ++y)
            for (int x = 0; x < kStarCell; ++x) {
                const Point p = {((x + 0.5f) / kStarCell * 2 - 1) * kStarHalf, ((y + 0.5f) / kStarCell * 2 - 1) * kStarHalf};
                float d = 1e9f;
                for (const auto& s : spikes) d = std::min(d, FromTriangle(p, s));
                put(x, half * kStarCell + y, Lit(d, 0.42f, 9));
            }
    }
    const Point corners[3] = {{0, -kSideUp}, {-kSide, kSideDown}, {kSide, kSideDown}};
    for (int y = 0; y < kTriangleH; ++y)
        for (int x = 0; x < kTriangleW; ++x) {
            const Point p = {((x + 0.5f) / kTriangleW * 2 - 1) * (kSide + kTriangleEdge),
                             (y + 0.5f) / kTriangleH * (kSideUp + kSideDown + 2 * kTriangleEdge) - kSideUp - kTriangleEdge};
            float d = 1e9f;
            for (int i = 0; i < 3; ++i) d = std::min(d, FromLine(p, corners[i], corners[(i + 1) % 3]));
            put(kStarCell + x, y, Lit(d - kLine, 0.5f, 8));
        }
    for (int c = 0; c < 256; ++c) {
        // in the file each block of 32 has its two middle rows of eight swapped, as the PS2 kept them
        const int place = (c & 0x18) == 0x08 ? c + 8 : (c & 0x18) == 0x10 ? c - 8 : c;
        std::uint8_t* p = out.data() + 0x40 + kPixels + place * 4;
        p[0] = p[1] = p[2] = 255;
        p[3] = static_cast<std::uint8_t>((c + 1) / 2);  // 0x80 is solid
    }
    return out;
}

// Four looks a player (LookOf). `colors`: A B G R, 0xFF a channel is full.
inline std::vector<std::uint8_t> Layout(const std::uint32_t (&colors)[kPlayers]) {
    face_fit::Layout l;
    const float sx = kStarHalf / kPixelsPerUnitX, sy = kStarHalf / kPixelsPerUnitY;
    const face_fit::Rect star = {-sx, -sy, sx, sy};
    const face_fit::Rect triangle = {-(kSide + kTriangleEdge) / kPixelsPerUnitX, -(kSideUp + kTriangleEdge) / kPixelsPerUnitY,
                                     (kSide + kTriangleEdge) / kPixelsPerUnitX, (kSideDown + kTriangleEdge) / kPixelsPerUnitY};
    for (const std::uint32_t c : colors) {
        std::uint32_t tint = 0x80000000u;
        for (int s = 0; s < 24; s += 8) tint |= ((c >> s & 0xFF) * 128 / 255) << s;  // 0x80 is the picture's own
        const int even = l.AddPart({0, 0, kStarCell, kStarCell}, star, tint);
        const int odd = l.AddPart({0, kStarCell, kStarCell, 2 * kStarCell}, star, tint);
        const int out = l.AddPart({kStarCell, 0, kStarCell + kTriangleW, kTriangleH}, triangle, tint);
        l.AddLook({even, odd});
        l.AddLook({even});
        l.AddLook({odd});
        l.AddLook({out});
    }
    return l.Bytes();
}

// Which stars burn now. Everybody has their own; the one who presses again starts it anew. When two burn together each takes
// every other spike, so both colors are seen.
class Stars {
public:
    static constexpr int kCount = 3;
    static constexpr std::uint64_t kBurns = 230;  // ms
    struct Star {
        int player = -1;
        std::uint64_t since = 0;
        Look look = kWhole;
        bool changed = false;  // its look has to be set
    };
    void Press(int player, std::uint64_t now) {
        Star* s = nullptr;
        for (Star& c : s_)
            if (c.player == player) s = &c;
        for (Star& c : s_)
            if (!s && !Burns(c, now)) s = &c;
        if (!s) s = &*std::min_element(s_, s_ + kCount, [](const Star& a, const Star& b) { return a.since < b.since; });
        *s = {player, now, kWhole, true};
        Star* other = nullptr;  // the newest of the others
        for (Star& c : s_)
            if (&c != s && Burns(c, now) && (!other || c.since > other->since)) other = &c;
        if (!other) return;
        if (other->look == kWhole) other->look = kEven, other->changed = true;
        s->look = other->look == kEven ? kOdd : kEven;
    }
    static bool Burns(const Star& s, std::uint64_t now) { return s.player >= 0 && now - s.since < kBurns; }
    Star& operator[](int i) { return s_[i]; }
    void Clear() {
        for (Star& s : s_) s = Star{};
    }

private:
    Star s_[kCount];
};

struct Shape {
    float size, solid;
};
// A star jumps out of the button and fades; the triangle grows as it goes. `t`: 0 to 1.
inline Shape StarAt(float t) { return {0.72f + 0.36f * (1 - (1 - t) * (1 - t)), t < 0.4f ? 1.0f : (1 - t) / 0.6f}; }
inline Shape LeavingAt(float t) { return {1.0f + 0.3f * (1 - (1 - t) * (1 - t)), 1 - t}; }
constexpr std::uint64_t kLeaves = 300;  // ms

}  // namespace kh2coop::press_art
