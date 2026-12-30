#pragma once
// A drawing in the game's own 2D format (SEQD): flat pieces of one picture on rectangles, each with a colour per corner,
// drawn one after another. The game's menus are made this way: the whole main menu is one 256 x 256 picture with a solid
// dot, two rounded corners and a light in it, and colours on their corners. No game calls: tools/test_menu_drawing.cpp
// runs it. (face_fit.hpp's Layout is the short form for one or two tinted pictures.) Pieces reads the game's own layouts, so
// that a drawing of ours is made of its menu's parts, out of the player's own files.

#include <cstdint>
#include <cstring>
#include <vector>

#include "face_fit.hpp"

namespace kh2coop::menu2d {

using face_fit::Cut;
using face_fit::kFine;
using face_fit::Rect;

// Colours are A B G R, a channel 0x80 = as it is, 0xFF = twice as light; alpha 0x80 = solid.
struct Corners {
    std::uint32_t leftTop, rightTop, leftBottom, rightBottom;
};
constexpr Corners All(std::uint32_t c) { return {c, c, c, c}; }
constexpr Corners Down(std::uint32_t top, std::uint32_t bottom) { return {top, top, bottom, bottom}; }
constexpr Corners Across(std::uint32_t left, std::uint32_t right) { return {left, right, left, right}; }
constexpr std::uint32_t Alpha(std::uint32_t c, unsigned a) { return (c & 0x00FFFFFFu) | a << 24; }
constexpr std::uint32_t Shown(std::uint32_t c, float part) { return Alpha(c, static_cast<unsigned>(static_cast<float>(c >> 24) * part + 0.5f)); }

// Back and forth along a line, over and over, as the menus' hand goes: so far to each side, so many half swings in so many frames.
struct Sway {
    float wide = 0;  // units of the screen, whole ones are shown
    int halves = 0, frames = 0;
    bool operator==(const Sway&) const = default;
};

class Drawing {
public:
    // A rectangle whose right is left of its left draws the piece mirrored, as the game's own do. What sways in one drawing
    // has the same frames: a look has one clock.
    void Quad(const Cut& cut, const Rect& at, const Corners& c, bool light = false, const Sway& sway = {}) {
        if (quads_.empty() || !quads_.back().With(light, sway)) ++groups_;
        quads_.push_back({cut, at, c, light, sway});
    }
    std::size_t Quads() const { return quads_.size(); }
    // Everything from piece `from` on, moved by this and so much of it there (0 to 1): a menu's page on its way in or out.
    void Change(std::size_t from, float dx, float dy, float shown) {
        for (std::size_t i = from; i < quads_.size(); ++i) {
            One& q = quads_[i];
            q.at.left += dx, q.at.right += dx, q.at.top += dy, q.at.bottom += dy;
            for (std::uint32_t* c : {&q.c.leftTop, &q.c.rightTop, &q.c.leftBottom, &q.c.rightBottom}) *c = Shown(*c, shown);
        }
    }
    bool Empty() const { return quads_.empty(); }
    template <typename F>
    void Each(F&& f) const {
        for (const One& q : quads_) f(q.cut, q.at, q.c, q.light);
    }
    void Clear() {
        quads_.clear();
        groups_ = 0;
    }

    // One look (animation group 0) that shows everything; the quads next to each other that mix the same way are one group.
    std::vector<std::uint8_t> Bytes() const {
        using namespace face_fit;
        const std::size_t n = quads_.size(), g = groups_;
        const std::size_t sprites = 48, parts = sprites + n * kSpriteBytes, groups = parts + n * kPartBytes, an = groups + g * kGroupBytes,
                          ag = an + g * kAnimBytes;
        std::vector<std::uint8_t> out(ag + kAnimGroupBytes, 0);
        const auto put = [&](std::size_t at, std::uint32_t v) { std::memcpy(out.data() + at, &v, 4); };
        const auto u = [](std::size_t v) { return static_cast<std::uint32_t>(v); };
        const std::uint32_t head[12] = {kSeqd, 0x150, u(n), u(sprites), u(n), u(parts), u(g), u(groups), u(g), u(an), 1, u(ag)};
        for (int i = 0; i < 12; ++i) put(i * 4, head[i]);
        std::uint32_t frames = 0;  // of the swing; 0: nothing moves, the look rests on its last frame
        for (const One& q : quads_) frames = q.sway.frames > 0 ? static_cast<std::uint32_t>(q.sway.frames) : frames;
        std::size_t group = 0, first = 0;
        for (std::size_t i = 0; i < n; ++i) {
            const One& q = quads_[i];
            const std::size_t s = sprites + i * kSpriteBytes, p = parts + i * kPartBytes;
            put(s + 4, u(q.cut.u0));
            put(s + 8, u(q.cut.v0));
            put(s + 12, u(q.cut.u1));
            put(s + 16, u(q.cut.v1));
            put(s + 28, q.c.leftTop);
            put(s + 32, q.c.rightTop);
            put(s + 36, q.c.leftBottom);
            put(s + 40, q.c.rightBottom);
            put(p, Fine(q.at.left));
            put(p + 4, Fine(q.at.top));
            put(p + 8, Fine(q.at.right));
            put(p + 12, Fine(q.at.bottom));
            put(p + 16, u(i));
            if (i + 1 < n && quads_[i + 1].With(q.light, q.sway)) continue;
            put(groups + group * kGroupBytes, u(first) | u(i + 1 - first) << 16);
            const std::size_t a = an + group * kAnimBytes;
            put(a, q.sway.frames ? 0xE1 : 0xF1);  // it stays as it is: no curve, no move, no turn; 0x10: no swing
            put(a + 4, u(group));
            put(a + 12, frames ? frames : 60);
            for (int k = 18; k < 24; ++k) put(a + k * 4, 0x3F800000);
            if (q.sway.frames) {
                // not in sixteenths: the game adds it to the row's place on the screen, which a sprite's size leaves as it is (exe+0x1929DB)
                std::memcpy(out.data() + a + 0x70, &q.sway.wide, 4);  // at its start and at its end
                std::memcpy(out.data() + a + 0x74, &q.sway.wide, 4);
                put(a + 0x80, static_cast<std::uint32_t>(q.sway.halves) & 0xFFFF);
            }
            put(a + 33 * 4, q.light ? 1 : 0);  // 1: its light is added to what is there
            put(a + 34 * 4, 0x80808080);
            put(a + 35 * 4, 0x80808080);
            ++group;
            first = i + 1;
        }
        put(ag, u(g) << 16);
        put(ag + 8, frames ? 0 : 60);  // where it goes on from after its last frame
        return out;
    }

private:
    struct One {
        Cut cut;
        Rect at;
        Corners c;
        bool light;
        Sway sway;
        bool With(bool l, const Sway& s) const { return light == l && sway == s; }  // one group with the next
    };
    static std::uint32_t Fine(float v) {
        const float f = v * kFine;
        return static_cast<std::uint32_t>(static_cast<std::int32_t>(f < 0 ? f - 0.5f : f + 0.5f));
    }
    std::vector<One> quads_;
    std::size_t groups_ = 0;
};

// Pieces out of a layout of the game's own (one SEQD), put into a Drawing: what an animation shows once it rests.
class Pieces {
public:
    struct Put {
        float x = 0, y = 0;            // added to the piece's own place
        std::uint32_t tint = 0;        // instead of its own colour; 0: its own
        float wider = 0;               // everything right of `from` moves by this: a bar gets longer, its ends keep their shape
        float from = 50;
        float scale = 1;               // about the piece's own origin, after `wider`
        bool sways = false;            // it swings from side to side as its own row says; else it rests
    };

    // False: not a SEQD, or a table of it runs past the end.
    bool Read(const std::uint8_t* seqd, std::size_t size) {
        using namespace face_fit;
        d_ = nullptr;
        if (!seqd || size < 48 || Word(seqd, 0) != kSeqd) return false;
        constexpr int bytes[5] = {kSpriteBytes, kPartBytes, kGroupBytes, kAnimBytes, kAnimGroupBytes};
        for (int t = 0; t < 5; ++t) {
            count_[t] = Word(seqd, 8 + t * 8);
            at_[t] = Word(seqd, 12 + t * 8);
            if (at_[t] + static_cast<std::uint64_t>(count_[t]) * bytes[t] > size) return false;
        }
        d_ = seqd;
        return true;
    }

    // Animation `anim` of animation group `look`. False, and nothing drawn: there is no such piece.
    bool Take(Drawing& to, unsigned look, unsigned anim, const Put& put) const {
        using namespace face_fit;
        if (!d_ || look >= count_[4]) return false;
        const std::uint8_t* g = d_ + at_[4] + look * kAnimGroupBytes;
        if (static_cast<int>(anim) >= Half(g, 2)) return false;
        const std::uint32_t row = Half(g, 0) + anim;
        if (row >= count_[3]) return false;
        const std::uint8_t* a = d_ + at_[3] + row * kAnimBytes;
        const std::uint32_t group = Word(a, 4);
        if (group >= count_[2]) return false;
        const std::uint8_t* gr = d_ + at_[2] + group * kGroupBytes;
        const std::uint32_t first = Half(gr, 0), n = Half(gr, 2);
        if (first + n > count_[1]) return false;
        const float x = static_cast<float>(Int(a, 0x14)), y = static_cast<float>(Int(a, 0x1C));  // where its move ends
        const float sx = Float(a, 0x4C) * Float(a, 0x54), sy = Float(a, 0x4C) * Float(a, 0x5C);
        const std::uint32_t tint = put.tint ? put.tint : Word(a, 0x8C);
        const bool light = Word(a, 0x84) == 1;
        Sway sway;
        if (put.sways && !(Word(a, 0) & 0x10)) sway = {Float(a, 0x70) * put.scale, Half(a, 0x80), Int(a, 0x0C) - Int(a, 0x08)};
        const auto across = [&](std::uint32_t v) {
            const float f = static_cast<float>(static_cast<std::int32_t>(v));
            return (x + (f + (f >= put.from ? put.wider : 0.0f)) * sx) * put.scale + put.x;
        };
        const auto down = [&](std::uint32_t v) { return (y + static_cast<float>(static_cast<std::int32_t>(v)) * sy) * put.scale + put.y; };
        for (std::uint32_t i = first; i < first + n; ++i) {
            const std::uint8_t* q = d_ + at_[1] + i * kPartBytes;
            if (Word(q, 16) >= count_[0]) continue;
            const std::uint8_t* s = d_ + at_[0] + Word(q, 16) * kSpriteBytes;
            to.Quad({Int(s, 4), Int(s, 8), Int(s, 12), Int(s, 16)}, {across(Word(q, 0)), down(Word(q, 4)), across(Word(q, 8)), down(Word(q, 12))},
                {Times(Word(s, 28), tint), Times(Word(s, 32), tint), Times(Word(s, 36), tint), Times(Word(s, 40), tint)}, light, sway);
        }
        return true;
    }
    // Every animation of a group, one over another.
    bool TakeAll(Drawing& to, unsigned look, const Put& put) const {
        if (!d_ || look >= count_[4]) return false;
        const unsigned n = face_fit::Half(d_ + at_[4] + look * face_fit::kAnimGroupBytes, 2);
        for (unsigned i = 0; i < n; ++i)
            if (!Take(to, look, i, put)) return false;
        return n != 0;
    }

private:
    static int Int(const std::uint8_t* p, std::size_t at) { return static_cast<int>(face_fit::Word(p, at)); }
    static float Float(const std::uint8_t* p, std::size_t at) {
        float v;
        std::memcpy(&v, p + at, 4);
        return v;
    }
    static std::uint32_t Times(std::uint32_t a, std::uint32_t b) {
        std::uint32_t out = 0;
        for (int s = 0; s < 32; s += 8) {
            const std::uint32_t v = (a >> s & 0xFF) * (b >> s & 0xFF) / 0x80;
            out |= (v > 0xFF ? 0xFF : v) << s;
        }
        return out;
    }
    const std::uint8_t* d_ = nullptr;
    std::uint32_t count_[5] {}, at_[5] {};
};

// The picture (IMGD) and one layout (SEQD) of a menu file (menu/<language>/<name>.2ld: a BAR with an IMGZ and a LAYD).
struct MenuFile {
    std::size_t picture = 0, pictureBytes = 0;  // places in the file
    std::size_t second = 0;                     // its second picture; 0: none
    std::size_t layout = 0, layoutBytes = 0;
};
inline bool FindMenu(const std::uint8_t* file, std::size_t size, unsigned which, MenuFile& out) {
    using face_fit::Word;
    if (!file || size < 0x20 || std::memcmp(file, "BAR", 3) != 0) return false;
    out = {};
    const std::uint32_t entries = Word(file, 4);
    for (std::uint32_t i = 0; i < entries && 0x10 + (static_cast<std::uint64_t>(i) + 1) * 0x10 <= size; ++i) {
        const std::size_t at = Word(file, 0x18 + i * 0x10), bytes = Word(file, 0x1C + i * 0x10);
        if (at + static_cast<std::uint64_t>(bytes) > size || bytes < 0x20) continue;
        const std::uint8_t* e = file + at;
        if (std::memcmp(e, "IMGZ", 4) == 0) {  // +0xC: how many pictures, then (place, bytes) of each
            const auto there = [&](std::uint32_t n, std::size_t& first, std::size_t& size_) {
                if (Word(e, 0x0C) <= n) return false;
                first = Word(e, 0x10 + n * 8);
                size_ = Word(e, 0x14 + n * 8);
                return size_ >= 0x40 && first + static_cast<std::uint64_t>(size_) <= bytes && Word(e, first) == face_fit::kImgd;
            };
            std::size_t first = 0, long_ = 0;
            if (there(0, first, long_)) {
                out.picture = at + first;
                out.pictureBytes = long_;
            }
            if (there(1, first, long_)) out.second = at + first;
        } else if (std::memcmp(e, "LAYD", 4) == 0) {  // +0x18: how many layouts, +0x1C: the table of their places
            const std::uint32_t n = Word(e, 0x18), table = Word(e, 0x1C);
            if (which >= n || table + (static_cast<std::uint64_t>(which) + 1) * 4 > bytes) continue;
            const std::size_t first = Word(e, table + which * 4);
            const std::size_t end = which + 1 < n && table + (static_cast<std::uint64_t>(which) + 2) * 4 <= bytes ? Word(e, table + (which + 1) * 4) : bytes;
            if (first + 48 > end || end > bytes) continue;
            out.layout = at + first;
            out.layoutBytes = end - first;
        }
    }
    return out.picture && out.layout;
}

}  // namespace kh2coop::menu2d
