#pragma once
// The visible part of a face in a character's face picture, and the layout (SEQD) that draws it in the middle of a
// circle. Every character's art sits somewhere else in its picture (Mickey's leans right, Roxas's sits high), so a
// face put down by its picture's own middle looks off-center. No game calls: tools/test_face_fit.cpp runs it.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace kh2coop::face_fit {

struct Rect {
    float left = 0, top = 0, right = 0, bottom = 0;
    float W() const { return right - left; }
    float H() const { return bottom - top; }
};
struct Cut {  // the face on show in the picture (its texels)
    int u0 = 0, v0 = 0, u1 = 0, v1 = 0;
};

inline std::uint32_t Word(const std::uint8_t* p, std::size_t at) {
    std::uint32_t v;
    std::memcpy(&v, p + at, 4);
    return v;
}
inline int Half(const std::uint8_t* p, std::size_t at) {
    std::uint16_t v;
    std::memcpy(&v, p + at, 2);
    return v;
}

// SEQD: a signature and a word, then (count, place) of sprites (44 bytes), parts (20), groups (4), animations (144) and
// animation groups (36).
constexpr std::uint32_t kSeqd = 0x44514553, kImgd = 0x44474D49;
constexpr int kSpriteBytes = 44, kPartBytes = 20, kGroupBytes = 4, kAnimBytes = 144, kAnimGroupBytes = 36;

// Where animation group `ag` (3: the face at rest) takes its first picture part from. False: not a layout we can read.
inline bool RestingCut(const std::uint8_t* seqd, std::size_t size, int ag, Cut& out) {
    if (!seqd || size < 48 || Word(seqd, 0) != kSeqd) return false;
    const auto row = [&](int table, int bytes, std::uint32_t i) -> const std::uint8_t* {
        const std::uint32_t count = Word(seqd, 8 + table * 8), place = Word(seqd, 12 + table * 8);
        if (i >= count || static_cast<std::uint64_t>(place) + (static_cast<std::uint64_t>(i) + 1) * bytes > size) return nullptr;
        return seqd + place + i * bytes;
    };
    const std::uint8_t* g = row(4, kAnimGroupBytes, static_cast<std::uint32_t>(ag));
    if (!g) return false;
    const std::uint8_t* a = row(3, kAnimBytes, static_cast<std::uint32_t>(Half(g, 0)));
    if (!a) return false;
    const std::uint8_t* gr = row(2, kGroupBytes, Word(a, 4));
    if (!gr) return false;
    const std::uint8_t* part = row(1, kPartBytes, static_cast<std::uint32_t>(Half(gr, 0)));
    if (!part) return false;
    const std::uint8_t* s = row(0, kSpriteBytes, Word(part, 16));
    if (!s) return false;
    out = {static_cast<int>(Word(s, 4)), static_cast<int>(Word(s, 8)), static_cast<int>(Word(s, 12)), static_cast<int>(Word(s, 16))};
    return out.u0 >= 0 && out.v0 >= 0 && out.u1 > out.u0 && out.v1 > out.v0 && out.u1 <= 4096 && out.v1 <= 4096;
}

// Where pixel (x, y) of a 256-colour picture is in its data: row after row, or (IMGD +0x3C bit 2) in the order the PS2
// sent such pictures in.
inline std::size_t PixelAt(int x, int y, int width, bool ps2Order) {
    if (!ps2Order) return static_cast<std::size_t>(y) * width + x;
    const std::size_t block = static_cast<std::size_t>(y & ~0xF) * width + static_cast<std::size_t>(x & ~0xF) * 2;
    const int swap = (((y + 2) >> 2) & 1) * 4;
    const std::size_t column = static_cast<std::size_t>(((((y & ~3) >> 1) + (y & 1)) & 7)) * width * 2 + ((x + swap) & 7) * 4;
    return block + column + ((y >> 1) & 1) + ((x >> 2) & 2);
}

// The box of what shows (alpha over a sixth) in `cut`, in texels. False: a picture we can't read, or nothing shows.
// The game writes its handles over the two places in the header (+8, +0x10) once it has the picture; the data stays.
inline bool ArtBox(const std::uint8_t* imgd, std::size_t size, const Cut& cut, Rect& out) {
    if (!imgd || size < 0x40 || Word(imgd, 0) != kImgd) return false;
    const int w = Half(imgd, 0x1C), h = Half(imgd, 0x1E), format = Half(imgd, 0x26);
    const std::size_t pixels = static_cast<std::size_t>(w) * h;
    if (format != 0x13 || w <= 0 || h <= 0 || Word(imgd, 0x0C) != pixels || Word(imgd, 0x14) != 0x400) return false;
    if (0x40 + pixels + 0x400 > size || cut.u1 > w || cut.v1 > h) return false;
    const std::uint8_t* data = imgd + 0x40;
    const std::uint8_t* colours = data + pixels;
    const bool ps2 = (Word(imgd, 0x3C) & 4) != 0;
    int l = cut.u1, t = cut.v1, r = cut.u0 - 1, b = cut.v0 - 1;
    for (int y = cut.v0; y < cut.v1; ++y)
        for (int x = cut.u0; x < cut.u1; ++x) {
            const std::size_t at = PixelAt(x, y, w, ps2);
            if (at >= pixels) return false;
            int c = data[at];
            if ((c & 0x18) == 0x08) c += 8;        // the colours' own PS2 order: rows of eight, the middle two swapped
            else if ((c & 0x18) == 0x10) c -= 8;
            if (colours[c * 4 + 3] <= 0x15) continue;  // 0x80 is solid
            l = std::min(l, x);
            r = std::max(r, x);
            t = std::min(t, y);
            b = std::max(b, y);
        }
    if (r < l || b < t) return false;
    out = {static_cast<float>(l), static_cast<float>(t), static_cast<float>(r + 1), static_cast<float>(b + 1)};
    return true;
}

// Where to draw `cut` (around 0, 0 = the ring's middle) so that its art `box` lies on the ring as Sora's face lies on the
// HP ring: from `above` ring radii over the middle to `below` radii under it, in the middle from side to side. A wide
// face (Mickey's ears) is made smaller, to be no wider than that is high. The radii are in screen units (not square).
inline Rect FitOnRing(const Cut& cut, const Rect& box, float radiusX, float radiusY, float above, float below) {
    // The faces are drawn for the same screen units, so one factor for both ways keeps them in shape.
    const float s = (above + below) * std::min(radiusX / box.W(), radiusY / box.H());
    const float cx = (box.left + box.right) / 2, cy = (box.top + box.bottom) / 2 - (below - above) / 2 * radiusY / s;
    return {(cut.u0 - cx) * s, (cut.v0 - cy) * s, (cut.u1 - cx) * s, (cut.v1 - cy) * s};
}

// A layout of still pictures: each part is one piece of the picture on a rectangle, times a colour (0x80 a channel: as
// it is); each look shows some parts, the first one furthest back. The rectangles are kept in 1/kFine units: the sprite
// is drawn at 1/kFine size, so a part can sit between two units.
constexpr float kFine = 16.0f;
class Layout {
public:
    int AddPart(const Cut& cut, const Rect& at, std::uint32_t colour) {
        parts_.push_back({cut, at, colour});
        return static_cast<int>(parts_.size()) - 1;
    }
    int AddLook(std::initializer_list<int> parts) {
        looks_.emplace_back(parts);
        return static_cast<int>(looks_.size()) - 1;
    }
    std::vector<std::uint8_t> Bytes() const {
        std::size_t anims = 0;
        for (const auto& l : looks_) anims += l.size();
        const std::size_t n = parts_.size();
        const std::size_t sprites = 48, parts = sprites + n * kSpriteBytes, groups = parts + n * kPartBytes,
                          an = groups + n * kGroupBytes, ag = an + anims * kAnimBytes;
        std::vector<std::uint8_t> out(ag + looks_.size() * kAnimGroupBytes, 0);
        const auto put = [&](std::size_t at, std::uint32_t v) { std::memcpy(out.data() + at, &v, 4); };
        const std::uint32_t head[12] = {kSeqd, 0x150, U(n), U(sprites), U(n), U(parts), U(n), U(groups), U(anims), U(an), U(looks_.size()), U(ag)};
        for (int i = 0; i < 12; ++i) put(i * 4, head[i]);
        for (std::size_t i = 0; i < n; ++i) {
            const Part& p = parts_[i];
            const std::size_t s = sprites + i * kSpriteBytes, q = parts + i * kPartBytes;
            put(s + 4, U(p.cut.u0));
            put(s + 8, U(p.cut.v0));
            put(s + 12, U(p.cut.u1));
            put(s + 16, U(p.cut.v1));
            for (int c = 0; c < 4; ++c) put(s + 28 + c * 4, p.colour);
            put(q, Fine(p.at.left));
            put(q + 4, Fine(p.at.top));
            put(q + 8, Fine(p.at.right));
            put(q + 12, Fine(p.at.bottom));
            put(q + 16, U(i));
            put(groups + i * kGroupBytes, U(i) | 1u << 16);  // group i: part i alone
        }
        std::size_t k = 0;
        for (std::size_t l = 0; l < looks_.size(); ++l) {
            put(ag + l * kAnimGroupBytes, U(k) | U(looks_[l].size()) << 16);
            put(ag + l * kAnimGroupBytes + 8, 60);  // frames 0 to 60, again and again, as the faces at rest
            for (const int part : looks_[l]) {
                const std::size_t a = an + k++ * kAnimBytes;
                put(a, 0xF1);
                put(a + 4, U(part));
                put(a + 12, 60);
                for (int i = 18; i < 24; ++i) put(a + i * 4, 0x3F800000);  // size 1, from the first frame to the last
                put(a + 34 * 4, 0x80808080);
                put(a + 35 * 4, 0x80808080);
            }
        }
        return out;
    }

private:
    struct Part {
        Cut cut;
        Rect at;
        std::uint32_t colour;
    };
    template <typename T>
    static std::uint32_t U(T v) { return static_cast<std::uint32_t>(v); }
    static std::uint32_t Fine(float v) {
        const float f = v * kFine;
        return static_cast<std::uint32_t>(static_cast<std::int32_t>(f < 0 ? f - 0.5f : f + 0.5f));
    }
    std::vector<Part> parts_;
    std::vector<std::vector<int>> looks_;
};

}  // namespace kh2coop::face_fit
