// Adds the ONLINE button to a loaded title layout. Formats (checked against the game's parser at exe+0x194D60 /
// 0x190AE0 / 0x192EB0 and the files themselves): a LAYD holds three tables and the sequences:
//   header (32 bytes): "LAYD", 0x100, L1 count, L1 offset, L2 count, L2 offset, sequence count, sequence-offset table offset
//   L1: 24-byte entries {texture, sequence, animation group, show at frame, x, y}: one picture to draw
//   L2: 20-byte groups {first L1 entry (i16), entry count (i16), 4 unknown ints}: what one title state draws
//   sequence offsets (i32 each), then the sequences ("SEQD", one per picture family), packed one after the other.
// A SEQD (header of 12 words, then five contiguous tables) holds sprites (UV boxes), parts (screen boxes using a sprite),
// sprite groups (parts drawn together), animations (what a group does between two frames) and animation groups.
// GAME SETTINGS is L1 entries {tex 8, seq 7, animation group 23/24/25, frame 0 or 360, 344 (413 in fm), 14 (13)} in the L2
// groups of the title states; this adds, beside each, an entry with a copy of its animation group that draws our strip.

#include "title_layout.hpp"

#include <algorithm>
#include <cstring>

namespace kh2coop {
namespace {

constexpr std::uint32_t kLaydMagic = 0x4459414C;  // "LAYD"
constexpr std::uint32_t kSeqdMagic = 0x44514553;  // "SEQD"
constexpr std::size_t kL1Size = 24, kL2Size = 20;
constexpr std::size_t kSize[5] = {44, 20, 4, 144, 36};  // sprite, part, sprite group, animation, animation group
constexpr int kGameSettingsGroups[3] = {23, 24, 25};     // fade in after a delay, shown, fade out
constexpr std::size_t kMaxLayout = 1u << 20;

struct L1 {
    std::int32_t texture, sequence, group, frame, x, y;
};
struct L2 {
    std::int16_t first, count;
    std::int32_t unknown[4];
};
static_assert(sizeof(L1) == kL1Size && sizeof(L2) == kL2Size);

bool Fail(std::string& why, const char* text) {
    why = text;
    return false;
}

class View {
public:
    View(const std::uint8_t* p, std::size_t n) : p_(p), n_(n) {}
    bool Has(std::size_t off, std::size_t len) const { return off <= n_ && len <= n_ - off; }
    std::int32_t Int(std::size_t off) const {
        std::int32_t v = 0;
        if (Has(off, 4)) std::memcpy(&v, p_ + off, 4);
        return v;
    }
    const std::uint8_t* At(std::size_t off) const { return p_ + off; }

private:
    const std::uint8_t* p_;
    std::size_t n_;
};

void Put(std::vector<std::uint8_t>& out, const void* data, std::size_t n) {
    const auto* b = static_cast<const std::uint8_t*>(data);
    out.insert(out.end(), b, b + n);
}
void PutInt(std::vector<std::uint8_t>& out, std::int32_t v) { Put(out, &v, 4); }

// One sequence (SEQD) as five raw tables.
struct Seqd {
    std::uint32_t magic = 0, version = 0;
    std::vector<std::uint8_t> table[5];
    std::size_t count[5] = {};
};

bool ParseSeqd(const std::uint8_t* p, std::size_t n, Seqd& s, std::string& why) {
    View v(p, n);
    if (!v.Has(0, 0x30) || static_cast<std::uint32_t>(v.Int(0)) != kSeqdMagic) return Fail(why, "a sequence is not a SEQD");
    s.magic = static_cast<std::uint32_t>(v.Int(0));
    s.version = static_cast<std::uint32_t>(v.Int(4));
    std::size_t expect = 0x30;
    for (int i = 0; i < 5; ++i) {
        const std::int32_t count = v.Int(8 + 8 * i), off = v.Int(12 + 8 * i);
        if (count < 0 || count > 4000 || static_cast<std::size_t>(off) != expect) return Fail(why, "SEQD tables are not contiguous");
        const std::size_t bytes = static_cast<std::size_t>(count) * kSize[i];
        if (!v.Has(expect, bytes)) return Fail(why, "SEQD table is cut off");
        s.table[i].assign(v.At(expect), v.At(expect) + bytes);
        s.count[i] = static_cast<std::size_t>(count);
        expect += bytes;
    }
    if (expect != n) return Fail(why, "SEQD has trailing bytes");
    return true;
}

// Size of a SEQD from its own header (the last sequence has no next offset to tell).
bool SeqdSize(const View& v, std::size_t off, std::size_t& size, std::string& why) {
    if (!v.Has(off, 0x30) || static_cast<std::uint32_t>(v.Int(off)) != kSeqdMagic) return Fail(why, "the last sequence is not a SEQD");
    const std::int32_t count = v.Int(off + 0x28), at = v.Int(off + 0x2C);
    if (count < 0 || count > 4000 || at < 0x30) return Fail(why, "the last SEQD header is odd");
    size = static_cast<std::size_t>(at) + static_cast<std::size_t>(count) * kSize[4];
    if (!v.Has(off, size)) return Fail(why, "the last SEQD is cut off");
    return true;
}

std::int16_t Short(const std::vector<std::uint8_t>& t, std::size_t rec, std::size_t size, std::size_t at) {
    std::int16_t v;
    std::memcpy(&v, t.data() + rec * size + at, 2);
    return v;
}
std::int32_t Word(const std::vector<std::uint8_t>& t, std::size_t rec, std::size_t size, std::size_t at) {
    std::int32_t v;
    std::memcpy(&v, t.data() + rec * size + at, 4);
    return v;
}

std::vector<std::uint8_t> BuildSeqd(const Seqd& s) {
    std::vector<std::uint8_t> out;
    PutInt(out, static_cast<std::int32_t>(s.magic));
    PutInt(out, static_cast<std::int32_t>(s.version));
    std::int32_t off = 0x30;
    for (int i = 0; i < 5; ++i) {
        PutInt(out, static_cast<std::int32_t>(s.count[i]));
        PutInt(out, off);
        off += static_cast<std::int32_t>(s.table[i].size());
    }
    for (int i = 0; i < 5; ++i) out.insert(out.end(), s.table[i].begin(), s.table[i].end());
    return out;
}

// Adds the strip's sprite, part, group, and copies of the GAME SETTINGS animations that draw it. mapping[k] = the new
// animation group for kGameSettingsGroups[k].
bool AddStrip(Seqd& s, const OnlineButtonArt& art, std::int32_t (&mapping)[3], std::string& why) {
    std::int32_t oldGroup = -1;
    for (int k = 0; k < 3; ++k) {
        const int ag = kGameSettingsGroups[k];
        if (static_cast<std::size_t>(ag) >= s.count[4]) return Fail(why, "no GAME SETTINGS animation group");
        const int first = Short(s.table[4], static_cast<std::size_t>(ag), kSize[4], 0);
        const int count = Short(s.table[4], static_cast<std::size_t>(ag), kSize[4], 2);
        if (first < 0 || count < 1 || static_cast<std::size_t>(first + count) > s.count[3]) return Fail(why, "GAME SETTINGS animations out of range");
        for (int a = first; a < first + count; ++a) {
            const std::int32_t group = Word(s.table[3], static_cast<std::size_t>(a), kSize[3], 4);
            if (oldGroup >= 0 && group != oldGroup) return Fail(why, "GAME SETTINGS animations use different sprite groups");
            oldGroup = group;
        }
    }
    if (oldGroup < 0 || static_cast<std::size_t>(oldGroup) >= s.count[2]) return Fail(why, "GAME SETTINGS sprite group out of range");
    const int start = Short(s.table[2], static_cast<std::size_t>(oldGroup), kSize[2], 0);
    const int parts = Short(s.table[2], static_cast<std::size_t>(oldGroup), kSize[2], 2);
    if (parts < 1 || start < 0 || static_cast<std::size_t>(start + parts) > s.count[1]) return Fail(why, "GAME SETTINGS parts out of range");
    const std::int32_t refSprite = Word(s.table[1], static_cast<std::size_t>(start + parts - 1), kSize[1], 16);
    if (refSprite < 0 || static_cast<std::size_t>(refSprite) >= s.count[0]) return Fail(why, "GAME SETTINGS sprite out of range");

    const std::int32_t newSprite = static_cast<std::int32_t>(s.count[0]);
    std::vector<std::uint8_t> sprite(s.table[0].begin() + refSprite * kSize[0], s.table[0].begin() + (refSprite + 1) * kSize[0]);
    const std::int32_t uv[4] = {art.u, art.v, art.u + art.width, art.v + art.height};
    std::memcpy(sprite.data() + 4, uv, sizeof(uv));  // palette word stays; the colours are the plain 0x80808080 of the original
    s.table[0].insert(s.table[0].end(), sprite.begin(), sprite.end());
    ++s.count[0];

    const std::int32_t part[5] = {0, 0, art.width, art.height, newSprite};
    Put(s.table[1], part, sizeof(part));
    ++s.count[1];

    const std::int16_t group[2] = {static_cast<std::int16_t>(s.count[1] - 1), 1};
    Put(s.table[2], group, sizeof(group));
    const std::int32_t newGroup = static_cast<std::int32_t>(s.count[2]);
    ++s.count[2];

    for (int k = 0; k < 3; ++k) {
        const std::size_t ag = static_cast<std::size_t>(kGameSettingsGroups[k]);
        const int first = Short(s.table[4], ag, kSize[4], 0);
        const int count = Short(s.table[4], ag, kSize[4], 2);
        const std::int16_t base = static_cast<std::int16_t>(s.count[3]);
        for (int a = first; a < first + count; ++a) {
            std::vector<std::uint8_t> anim(s.table[3].begin() + a * kSize[3], s.table[3].begin() + (a + 1) * kSize[3]);
            std::memcpy(anim.data() + 4, &newGroup, 4);
            s.table[3].insert(s.table[3].end(), anim.begin(), anim.end());
            ++s.count[3];
        }
        std::vector<std::uint8_t> agroup(s.table[4].begin() + ag * kSize[4], s.table[4].begin() + (ag + 1) * kSize[4]);
        std::memcpy(agroup.data(), &base, 2);
        mapping[k] = static_cast<std::int32_t>(s.count[4]);
        s.table[4].insert(s.table[4].end(), agroup.begin(), agroup.end());
        ++s.count[4];
    }
    return true;
}

bool IsGameSettings(const L1& e, std::int32_t texture, std::int32_t sequence) {
    return e.texture == texture && e.sequence == sequence && e.x > 300 && (e.y == 13 || e.y == 14) &&
           (e.group == kGameSettingsGroups[0] || e.group == kGameSettingsGroups[1] || e.group == kGameSettingsGroups[2]);
}

}  // namespace

bool BuildTitleLayoutWithButton(const std::uint8_t* layd, std::size_t available, const OnlineButtonArt& art,
                                std::vector<std::uint8_t>& out, std::string& why) {
    available = std::min(available, kMaxLayout);
    View v(layd, available);
    if (!v.Has(0, 32) || static_cast<std::uint32_t>(v.Int(0)) != kLaydMagic || v.Int(4) != 0x100) return Fail(why, "not a LAYD");
    const std::int32_t l1c = v.Int(8), l1o = v.Int(12), l2c = v.Int(16), l2o = v.Int(20), sc = v.Int(24), so = v.Int(28);
    if (l1o != 0x20 || l1c < 1 || l1c > 2000 || l2c < 1 || l2c > 200 || sc < 1 || sc > 32) return Fail(why, "not the title's layout (counts)");
    if (l2o != l1o + static_cast<std::int32_t>(kL1Size) * l1c || so != l2o + static_cast<std::int32_t>(kL2Size) * l2c)
        return Fail(why, "not the title's layout (tables)");
    if (!v.Has(static_cast<std::size_t>(so), 4u * static_cast<std::size_t>(sc))) return Fail(why, "offset table cut off");

    std::vector<std::int32_t> offs(static_cast<std::size_t>(sc));
    for (std::int32_t i = 0; i < sc; ++i) offs[static_cast<std::size_t>(i)] = v.Int(static_cast<std::size_t>(so + 4 * i));
    if (offs[0] != so + 4 * sc) return Fail(why, "sequences do not follow the offset table");
    for (std::int32_t i = 1; i < sc; ++i)
        if (offs[static_cast<std::size_t>(i)] <= offs[static_cast<std::size_t>(i - 1)]) return Fail(why, "sequence offsets not ascending");
    std::size_t lastSize = 0;
    if (!SeqdSize(v, static_cast<std::size_t>(offs.back()), lastSize, why)) return false;

    std::vector<L1> l1(static_cast<std::size_t>(l1c));
    std::memcpy(l1.data(), v.At(static_cast<std::size_t>(l1o)), kL1Size * static_cast<std::size_t>(l1c));
    std::vector<L2> l2(static_cast<std::size_t>(l2c));
    std::memcpy(l2.data(), v.At(static_cast<std::size_t>(l2o)), kL2Size * static_cast<std::size_t>(l2c));

    // Which picture is GAME SETTINGS?
    std::int32_t texture = -1, sequence = -1;
    for (const L1& e : l1) {
        if (e.x <= 300 || (e.y != 13 && e.y != 14)) continue;
        if (e.group != kGameSettingsGroups[0] && e.group != kGameSettingsGroups[1] && e.group != kGameSettingsGroups[2]) continue;
        if (texture >= 0 && (e.texture != texture || e.sequence != sequence)) return Fail(why, "GAME SETTINGS entries differ");
        texture = e.texture;
        sequence = e.sequence;
    }
    if (texture < 0) return Fail(why, "no GAME SETTINGS entry");
    if (sequence >= sc) return Fail(why, "GAME SETTINGS sequence out of range");
    for (const L1& e : l1)
        if (e.texture == texture && e.sequence == sequence && e.x == art.x && e.y == art.y && e.group > kGameSettingsGroups[2])
            return Fail(why, "already has the button");

    // The sequence that holds the GAME SETTINGS animations gets the strip.
    std::vector<std::vector<std::uint8_t>> seqs(static_cast<std::size_t>(sc));
    for (std::int32_t i = 0; i < sc; ++i) {
        const std::size_t a = static_cast<std::size_t>(offs[static_cast<std::size_t>(i)]);
        const std::size_t z = i + 1 < sc ? static_cast<std::size_t>(offs[static_cast<std::size_t>(i + 1)]) : a + lastSize;
        if (z < a || !v.Has(a, z - a)) return Fail(why, "sequence out of range");
        seqs[static_cast<std::size_t>(i)].assign(v.At(a), v.At(z));
    }
    Seqd target;
    if (!ParseSeqd(seqs[static_cast<std::size_t>(sequence)].data(), seqs[static_cast<std::size_t>(sequence)].size(), target, why)) return false;
    std::int32_t mapping[3] = {};
    if (!AddStrip(target, art, mapping, why)) return false;
    seqs[static_cast<std::size_t>(sequence)] = BuildSeqd(target);

    // The layout entries: beside every GAME SETTINGS entry, one for the strip with the matching animation group.
    std::vector<L1> newL1;
    std::vector<L2> newL2;
    std::int32_t expect = 0;
    for (const L2& g : l2) {
        if (g.first != expect || g.count < 0 || static_cast<std::size_t>(g.first) + static_cast<std::size_t>(g.count) > l1.size())
            return Fail(why, "layout groups are not contiguous");
        expect = g.first + g.count;
        L2 ng = g;
        ng.first = static_cast<std::int16_t>(newL1.size());
        for (std::int32_t i = g.first; i < g.first + g.count; ++i) {
            const L1& e = l1[static_cast<std::size_t>(i)];
            newL1.push_back(e);
            if (!IsGameSettings(e, texture, sequence)) continue;
            L1 ne = e;
            for (int k = 0; k < 3; ++k)
                if (e.group == kGameSettingsGroups[k]) ne.group = mapping[k];
            ne.x = art.x;
            ne.y = art.y;
            newL1.push_back(ne);
        }
        ng.count = static_cast<std::int16_t>(newL1.size() - static_cast<std::size_t>(ng.first));
        newL2.push_back(ng);
    }
    if (expect != l1c) return Fail(why, "some layout entries belong to no group");
    if (newL1.size() == l1.size()) return Fail(why, "no GAME SETTINGS entry in any group");

    out.clear();
    const std::int32_t newL2Off = 0x20 + static_cast<std::int32_t>(kL1Size * newL1.size());
    const std::int32_t newSo = newL2Off + static_cast<std::int32_t>(kL2Size * newL2.size());
    PutInt(out, static_cast<std::int32_t>(kLaydMagic));
    PutInt(out, 0x100);
    PutInt(out, static_cast<std::int32_t>(newL1.size()));
    PutInt(out, 0x20);
    PutInt(out, static_cast<std::int32_t>(newL2.size()));
    PutInt(out, newL2Off);
    PutInt(out, sc);
    PutInt(out, newSo);
    Put(out, newL1.data(), kL1Size * newL1.size());
    Put(out, newL2.data(), kL2Size * newL2.size());
    std::int32_t pos = newSo + 4 * sc;
    for (const auto& s : seqs) {
        PutInt(out, pos);
        pos += static_cast<std::int32_t>(s.size());
    }
    for (const auto& s : seqs) out.insert(out.end(), s.begin(), s.end());
    return true;
}

}  // namespace kh2coop
