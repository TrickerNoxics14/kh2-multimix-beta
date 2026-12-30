// A body character's moves (playable Riku). Riku's player row
// (character_skin.cpp) is Sora's, so the game runs Sora's player code on him and asks for Sora's motion slots: the jump
// start 201, the combo 151-155, the guard 41, the spells 56-73 and so on. Riku's own set (P_EH000.mset, his party
// member's) has 39 motions, and Sora's code waits on triggers his motions don't carry (Sora's combo window, type 0x0B,
// and the swing's end, 0x10): with his set alone he freezes after his first jump or swing.
// The game looks a motion up in a second set first (motion controller +8 = actor +0x160, exe+0x3C7C50) and plays it from
// there. Here: a composite set in our memory with Sora's slot layout. Each slot Riku lacks, and each of Sora's attack,
// jump, guard and spell slots, is a small ANB of two entries: Riku's own animation (the game's object in his set, by its
// handle: the loader builds a live object over each animation, vtable first, so it can't be copied) and Sora's triggers
// for that slot, their frames scaled to the length of Riku's animation. Riku's idle, walk, run and damage motions stay
// his own: the composite leaves those slots empty, so the lookup falls through to his set.
// A motion from any other set (a Limit's or a reaction command's file, a grab) is made for Sora's skeleton: on Riku's
// the game faults (exe+0x13F91D). The motion setter (exe+0x3C8A40) refuses those on a body character's actor; he keeps
// his current motion. His command menu: body_commands.cpp.

#include "body_motion.hpp"

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstring>

#include "character_skin.hpp"
#include "common.hpp"
#include "eternal_session.hpp"
#include "motion_life.hpp"
#include "motion_mirror.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kListHead = ::kh2coop::offsets::kListHead, kNextActor = 0xA90, kObjectId = 0x914;
constexpr std::uintptr_t kWaitCounter = 0x1B0;  // controller: the Limit counter its motion holds (i32*), or 0
constexpr std::uintptr_t kMotCtrl = 0x158;          // actor: motion controller (+0 its set, +8 the second set, +0x10 actor)
constexpr std::uintptr_t kHandleBases = 0x2B0D720;  // u64[64]: bases of the game's compressed handles
constexpr std::uintptr_t kEncode = 0x4AD240;        // (pointer) -> handle (adds the pointer's 32 MB base if new)
constexpr std::uintptr_t kImageBytes = 0x3000000;    // the exe's image (motion_mirror.cpp's bound): live vtables are in it
constexpr std::uintptr_t kResHead = 0x29F33C8;      // file list: +1 state (3 = in), +4 name, +0x58 data, next handle +0x70
constexpr std::uintptr_t kSetAnb = 0x3C8A40;        // (controller, ANB, start, blend) -> u8: plays that ANB
constexpr std::uint8_t kSetAnbBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x56};
constexpr std::uintptr_t kAnimEnd = 0x124;          // animation object: f32 its last frame, then f32 its frame rate
constexpr std::uint16_t kTypeAnb = 17, kTypeAnim = 9, kTypeTriggers = 16;
// Every row of the Sora motion set we ship (tools/test_composite_slots.py checks it): the mod's P_EX100.mset has 1125.
// Rows past the cut are missing from the composite, without a word.
constexpr unsigned kMaxSlots = 1280;
constexpr std::size_t kRegion = 1 << 20;            // composite, small ANBs and triggers (Sora's are under 300 bytes)

struct BarEntry {
    std::uint16_t type, dup;
    char name[4];
    std::uint32_t offset, size;  // offset: a handle once the game has loaded the file
};
static_assert(sizeof(BarEntry) == 16);
struct BarHead {
    char magic[4];
    std::uint32_t count, self, flags;
};
struct TinyAnb {
    BarHead head;
    BarEntry e[2];
};

unsigned char* g_region = nullptr;
std::size_t g_used = 0;
// A composite set: Riku's (a body character: his animations in most of Sora's slots) and dual-wield Roxas's (a skin
// with a motion set of its own, character_skin.cpp: the slots his set lacks, the spells, the guard and some of Sora's
// combo slots, play Sora's own motion).
struct Comp {
    const char* who;
    bool dual;
    BarHead* bar;      // BarHead + kMaxSlots entries
    TinyAnb* tiny;     // one per slot
    std::uint8_t* trig[kMaxSlots];  // Sora's triggers for that slot, scaled (built once, kept for good)
    std::uint32_t trigSize[kMaxSlots];
    std::uintptr_t builtFor;  // the own set the composite was built on (it moves with the game's layout)
    std::uintptr_t builtSora;  // the same for Sora's: the dual one borrows slots that point into it
    unsigned slots, mapped;
    std::uint32_t attached;
};
Comp g_riku{"Riku", false}, g_dual{"dual-wield Roxas", true};
std::uint32_t g_refused = 0, g_waitLogs = 0, g_foreignLogs = 0;

// The setter's fourth argument is a float (the blend time, read from xmm3 at exe+0x3C8A5B). Declared as an integer it
// came in r9 and went out in r9, while the game's float rode along in xmm3 only as long as nothing in the hook used it.
using PFN_SetAnb = std::uint64_t(__fastcall*)(std::uintptr_t, std::uintptr_t, float, float);
PFN_SetAnb g_realSetAnb = nullptr;

template <typename T>
T Read(std::uintptr_t a) {
    return *reinterpret_cast<const volatile T*>(a);
}

std::uintptr_t Decode(std::uint32_t handle) {
    if (!(handle & 0x80000000u)) return 0;
    const std::uintptr_t base = Read<std::uintptr_t>(GameBase() + kHandleBases + 8 * ((handle >> 25) & 0x3F));
    return base ? (base | (handle & 0x1FFFFFFu)) : 0;
}

std::uint32_t Encode(const void* p) {
    return static_cast<std::uint32_t>(
        reinterpret_cast<std::uint64_t(__fastcall*)(const void*)>(GameBase() + kEncode)(p));
}

std::uint32_t Count(std::uintptr_t bar) { return Read<std::uint32_t>(bar + 4); }
const BarEntry& Entry(std::uintptr_t bar, unsigned i) {
    return reinterpret_cast<const BarEntry*>(bar + sizeof(BarHead))[i];
}
std::uintptr_t EntryData(std::uintptr_t bar, unsigned i) {
    if (i >= Count(bar)) return 0;
    const BarEntry& e = Entry(bar, i);
    return e.size ? Decode(e.offset) : 0;
}
const BarEntry* Sub(std::uintptr_t anb, std::uint16_t type) {
    if (!anb) return nullptr;
    const unsigned n = Count(anb);
    for (unsigned i = 0; i < n && i < 8; ++i)
        if (Entry(anb, i).type == type && Entry(anb, i).size) return &Entry(anb, i);
    return nullptr;
}
// An animation's length in seconds: its frames at its own rate (Sora's swings are 30 fps, Riku's first one 60).
float AnimSeconds(std::uintptr_t anb) {
    const BarEntry* a = Sub(anb, kTypeAnim);
    const std::uintptr_t obj = a ? Decode(a->offset) : 0;
    if (!obj) return 0.0f;
    const float end = Read<float>(obj + kAnimEnd), fps = Read<float>(obj + kAnimEnd + 4);
    return end >= 1.0f && end <= 4000.0f && fps >= 10.0f && fps <= 120.0f ? end / fps : 0.0f;
}

std::uintptr_t NextFile(std::uintptr_t r) { return Decode(Read<std::uint32_t>(r + 0x70)); }
std::uintptr_t LoadedFile(const char* name) {
    for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kResHead); r; r = NextFile(r))
        if (Read<std::uint8_t>(r + 1) == 3 && _stricmp(reinterpret_cast<const char*>(r + 4), name) == 0)
            return Read<std::uintptr_t>(r + 0x58);
    return 0;
}

void* Take(std::size_t n) {
    n = (n + 15) & ~std::size_t(15);
    if (!g_region || g_used + n > kRegion) {
        static bool logged = false;
        if (!logged) LogLine("body motions: the composite's memory is full: slots past it keep Riku's own motions");
        logged = true;
        return nullptr;
    }
    void* p = g_region + g_used;
    g_used += n;
    return p;
}

bool SameName(const char* a, const char* b) { return std::memcmp(a, b, 4) == 0; }

// Riku's slot for one of Sora's motions (by Sora's motion name). Riku's set names its motions the way Sora's does
// (A000 idle .. A214 damage, A300 / A301 his swings, A330 / A331 his long attacks, A400-A404 his shield and counter).
struct Pick {
    char sora[5], riku[5];
};
constexpr Pick kPicks[] = {
    {"B003", "A003"},                                     // Sora's jump start: Riku's jump
    {"A302", "A300"}, {"A303", "A301"}, {"A304", "A331"},  // far ground combo: his two swings, then his long attack
    {"A310", "A300"}, {"A311", "A301"}, {"A312", "A300"}, {"A313", "A301"}, {"A314", "A300"}, {"A315", "A301"},
    {"A316", "A300"}, {"A317", "A301"}, {"A318", "A330"}, {"A319", "A331"},  // air combo and its finishers
    {"A320", "A200"}, {"A321", "A201"},                    // a swing bounced off a wall (Sora's 41, 42): a flinch
    {"A322", "A400"},                                     // guard (Sora's 173): Dark Shield, his barrier raised
    // Sora's other ground moves (close to an enemy 181, 182, then 194 to finish;
    // 192 at one a little off the ground). His combo hits (a combo window, trigger 0x0B): Riku's two swings; his
    // own A330 / A331 (Dark Aura, his long attack) run 4 and 2 s and would be cut off by the next swing. The finishers
    // (none): Dark Aura (194), his long attack, his counter dash. A344 (172, beside the guard; its Keyblade motion
    // hits twice): the guard's counter, Dark Shield's.
    {"A330", "A300"}, {"A331", "A301"}, {"A340", "A300"}, {"A341", "A301"}, {"A342", "A300"}, {"A345", "A301"},
    {"A343", "A330"}, {"A333", "A331"}, {"A332", "A402"}, {"A346", "A402"}, {"A344", "A402"},
    {"A350", "A110"},                                     // dodge roll
    {"A212", "A211"},
};

int FindByName(std::uintptr_t riku, const char* name, unsigned prefer) {
    if (EntryData(riku, prefer) && SameName(Entry(riku, prefer).name, name)) return static_cast<int>(prefer);
    const unsigned n = Count(riku);
    for (unsigned i = 0; i < n && i < kMaxSlots; ++i)
        if (Entry(riku, i).size && Entry(riku, i).type == kTypeAnb && SameName(Entry(riku, i).name, name))
            return static_cast<int>(i);
    return -1;
}

int PickRiku(std::uintptr_t riku, unsigned soraSlot, const char* soraName) {
    const unsigned motion = soraSlot / 4;
    // A pick first (A330 / A331: Riku has motions of those names, not the moves Sora's are), then the same name.
    const char* wanted[4] = {nullptr, soraName, nullptr, "A000"};
    for (const Pick& p : kPicks)
        if (SameName(p.sora, soraName)) wanted[0] = p.riku;
    if (motion == 252) wanted[0] = "A214";  // the rescue's lying down (make_mset.py)
    if (motion == 253) wanted[0] = "A005";  // and getting up
    // By kind, from Sora's names: A36x / A37x his spells, A3xx his attacks, A15x / A16x / A18x his jumps and dodges,
    // A17x his glide, other A1xx his other moves, A2xx his damage. Riku's A100 / A101 run 3 s: a 0.2 s move of Sora's
    // stretched that long would hold the player 15 times as long.
    const char kind = soraName[0] == 'A' ? soraName[1] : 0, sub = soraName[2];
    if (kind == '3' && (sub == '6' || sub == '7')) wanted[2] = "A402";
    else if (kind == '3') wanted[2] = "A300";
    else if (kind == '1' && (sub == '5' || sub == '6' || sub == '8')) wanted[2] = "A003";
    else if (kind == '1' && sub == '7') wanted[2] = "A004";
    else if (kind == '1') wanted[2] = "A110";
    else if (kind == '2') wanted[2] = "A210";
    for (const char* w : wanted) {
        if (!w) continue;
        const int i = FindByName(riku, w, soraSlot);
        if (i >= 0) return i;
    }
    return -1;
}

// Riku keeps his own idle, walk, run, fall and damage motions (their triggers are state flags and footsteps, the same
// in both sets).
bool KeepOwn(unsigned motion) {
    return motion <= 2 || motion == 4 || motion == 6 || (motion >= 10 && motion <= 19) || motion == 133 ||
           motion == 139;
}

// Trigger layout (read from the game's motion files): u8 range count, u8 frame count, u16 offset of the frame triggers; range =
// s16 start, s16 end (-1 = to the end), u8 type, u8 param count, s16 params; frame = s16 frame, u8 type, u8 count, params.
// Their frames count in 60ths of a second whatever the animation's rate (Sora's 30 fps A300 ends its triggers at 48).
std::int16_t Scaled(std::int16_t v, float k) {
    if (v < 0) return v;
    const long r = std::lround(v * k);
    return static_cast<std::int16_t>(r > 32767 ? 32767 : r);
}
void ScaleTriggers(std::uint8_t* d, std::uint32_t size, float k) {
    if (size < 4) return;
    const unsigned ranges = d[0], frames = d[1], at = static_cast<unsigned>(d[2]) | (static_cast<unsigned>(d[3]) << 8);
    unsigned p = 4;
    for (unsigned i = 0; i < ranges && p + 6 <= size; ++i) {
        auto* s = reinterpret_cast<std::int16_t*>(d + p);
        s[0] = Scaled(s[0], k);
        s[1] = Scaled(s[1], k);
        p += 6 + 2 * d[p + 5];
    }
    p = at;
    for (unsigned i = 0; i < frames && p + 4 <= size; ++i) {
        auto* f = reinterpret_cast<std::int16_t*>(d + p);
        f[0] = Scaled(f[0], k);
        p += 4 + 2 * d[p + 3];
    }
}

// Riku's own triggers that some of Sora's motions get on top of Sora's: his moves as his party member does them. Their
// frames are in 60ths of Riku's animation, which they come from, so they aren't scaled. end kFrame: a frame trigger.
struct Extra {
    char sora[13];  // the Sora motions that get it: one to three names
    std::int16_t start, end;
    std::uint8_t type, count;
    std::int16_t p[4];
};
constexpr std::int16_t kFrame = -2;
constexpr Extra kExtras[] = {
    // Dark Shield. The guard (A322, his A400) raises his barrier: his own effects 0 and 1 (P_EH000.mset A400).
    {"A322", 2, kFrame, 0x01, 1, {0}}, {"A322", 18, kFrame, 0x01, 1, {1}},
    // The guard's counter (A344) and two finishers (A332, A346), his A402: his counter dash's hit (attack 1532 on his
    // counter's spheres, his body group 3: group 24 on the body table below) and invincibility from frame 24.
    {"A344A332A346", 24, -1, 0x0A, 2, {1532, 24}}, {"A344A332A346", 24, -1, 0x04, 1, {4}},
    // Dark Aura. The close combo's finisher (A343, his A330), and the air combo's (A318), which plays the same
    // animation: his 13 hits (W_EH000.mset A330, on his sword's spheres there; here on the body's group 2, 150 around
    // his chest), his sword's swing sounds (type 0x08: sound 34-39 of bank 593, his sword's), his dashes (type 0x16)
    // and no flinching from frame 20 (P_EH000.mset A330).
    {"A343A318", 13, 29, 0x0A, 2, {1499, 2}},   {"A343A318", 39, 51, 0x0A, 2, {1500, 2}},
    {"A343A318", 57, 66, 0x0A, 2, {1501, 2}},   {"A343A318", 74, 82, 0x0A, 2, {1502, 2}},
    {"A343A318", 89, 98, 0x0A, 2, {1503, 2}},   {"A343A318", 108, 119, 0x0A, 2, {1504, 2}},
    {"A343A318", 120, 129, 0x0A, 2, {1505, 2}}, {"A343A318", 135, 144, 0x0A, 2, {1506, 2}},
    {"A343A318", 147, 156, 0x0A, 2, {1507, 2}}, {"A343A318", 172, 179, 0x0A, 2, {1508, 2}},
    {"A343A318", 181, 187, 0x0A, 2, {1509, 2}}, {"A343A318", 189, 195, 0x0A, 2, {1510, 2}},
    {"A343A318", 220, 250, 0x0A, 2, {1511, 2}}, {"A343A318", 20, -1, 0x03, 0, {}},
    {"A343A318", 18, kFrame, 0x08, 4, {593, 34}},  {"A343A318", 40, kFrame, 0x08, 4, {593, 35}},
    {"A343A318", 58, kFrame, 0x08, 4, {593, 34}},  {"A343A318", 74, kFrame, 0x08, 4, {593, 37}},
    {"A343A318", 108, kFrame, 0x08, 4, {593, 38}}, {"A343A318", 174, kFrame, 0x08, 4, {593, 39}},
    {"A343A318", 218, kFrame, 0x08, 4, {593, 36}},
    {"A343A318", 0, 6, 0x16, 1, {30}},     {"A343A318", 29, 37, 0x16, 1, {30}},   {"A343A318", 66, 74, 0x16, 1, {22}},
    {"A343A318", 82, 88, 0x16, 1, {30}},   {"A343A318", 98, 108, 0x16, 1, {22}},  {"A343A318", 128, 135, 0x16, 1, {30}},
    {"A343A318", 155, 172, 0x16, 1, {15}}, {"A343A318", 178, 220, 0x16, 1, {15}},
    // His long attack. The far combo's finisher (A304), another (A333) and the air combo's second finisher (A319),
    // his A331: his 5 hits and swing sounds (W_EH000.mset A331) and no flinching (P_EH000.mset A331).
    {"A304A333A319", 17, 34, 0x0A, 2, {1512, 2}},   {"A304A333A319", 45, 55, 0x0A, 2, {1513, 2}},
    {"A304A333A319", 69, 77, 0x0A, 2, {1514, 2}},   {"A304A333A319", 82, 92, 0x0A, 2, {1515, 2}},
    {"A304A333A319", 108, 122, 0x0A, 2, {1516, 2}}, {"A304A333A319", 20, -1, 0x03, 0, {}},
    {"A304A333A319", 20, kFrame, 0x08, 4, {593, 35}}, {"A304A333A319", 44, kFrame, 0x08, 4, {593, 36}},
    {"A304A333A319", 68, kFrame, 0x08, 4, {593, 37}}, {"A304A333A319", 110, kFrame, 0x08, 4, {593, 34}},
};

bool ExtraFor(const Extra& x, const char* soraName) {
    for (unsigned i = 0; i + 4 <= sizeof(x.sora) && x.sora[i]; i += 4)
        if (SameName(x.sora + i, soraName)) return true;
    return false;
}

unsigned PutTrigger(std::uint8_t* d, const Extra& x) {
    unsigned p = 0;
    std::memcpy(d + p, &x.start, 2);
    p += 2;
    if (x.end != kFrame) {
        std::memcpy(d + p, &x.end, 2);
        p += 2;
    }
    d[p++] = x.type;
    d[p++] = x.count;
    std::memcpy(d + p, x.p, 2u * x.count);
    return p + 2u * x.count;
}

// Sora's triggers with Riku's extras for this motion: his ranges after Sora's ranges, his frames after Sora's frames.
// Null when it has none (or the blob doesn't parse).
std::uint8_t* WithExtras(const std::uint8_t* d, std::uint32_t& size, const char* soraName) {
    unsigned addRanges = 0, addFrames = 0, addBytes = 0;
    for (const Extra& x : kExtras) {
        if (!ExtraFor(x, soraName)) continue;
        ++(x.end == kFrame ? addFrames : addRanges);
        addBytes += (x.end == kFrame ? 4u : 6u) + 2u * x.count;
    }
    if (!addBytes || size < 4) return nullptr;
    const unsigned ranges = d[0], frames = d[1], at = static_cast<unsigned>(d[2]) | (static_cast<unsigned>(d[3]) << 8);
    if (ranges + addRanges > 255 || frames + addFrames > 255 || at > size) return nullptr;
    unsigned rangeEnd = 4, frameEnd = at;  // walked, not taken from the offsets: a blob may be padded
    for (unsigned i = 0; i < ranges; ++i) {
        if (rangeEnd + 6 > size) return nullptr;
        rangeEnd += 6 + 2u * d[rangeEnd + 5];
    }
    for (unsigned i = 0; i < frames; ++i) {
        if (frameEnd + 4 > size) return nullptr;
        frameEnd += 4 + 2u * d[frameEnd + 3];
    }
    if (rangeEnd > at || frameEnd > size) return nullptr;
    auto* out = static_cast<std::uint8_t*>(Take((rangeEnd - 4) + (frameEnd - at) + addBytes + 4));
    if (!out) return nullptr;
    out[0] = static_cast<std::uint8_t>(ranges + addRanges);
    out[1] = static_cast<std::uint8_t>(frames + addFrames);
    std::memcpy(out + 4, d + 4, rangeEnd - 4);
    unsigned p = rangeEnd;
    for (const Extra& x : kExtras)
        if (ExtraFor(x, soraName) && x.end != kFrame) p += PutTrigger(out + p, x);
    out[2] = static_cast<std::uint8_t>(p & 0xFF);
    out[3] = static_cast<std::uint8_t>(p >> 8);
    unsigned dropped = 0;
    for (unsigned q = at; q < frameEnd; q += 4 + 2u * d[q + 3]) {
        if (d[q + 2] == 0x01) {  // Sora's effect, by its number in his effect file: on Riku it's one of Riku's
            ++dropped;
            continue;
        }
        std::memcpy(out + p, d + q, 4 + 2u * d[q + 3]);
        p += 4 + 2u * d[q + 3];
    }
    out[1] = static_cast<std::uint8_t>(frames - dropped + addFrames);
    for (const Extra& x : kExtras)
        if (ExtraFor(x, soraName) && x.end == kFrame) p += PutTrigger(out + p, x);
    LogLine("body motions: Sora's %.4s gets Riku's own triggers: %u ranges, %u frames, %u of Sora's effects out (%u bytes "
        "-> %u)", soraName, addRanges, addFrames, dropped, size, p);
    size = p;
    return out;
}

// Sora's triggers for his slot, frames scaled by Riku's length over Sora's (in seconds), with Riku's extras; built once
// per slot.
const std::uint8_t* Triggers(Comp& c, unsigned slot, std::uintptr_t soraAnb, float k, std::uint32_t& size,
                             const char* soraName) {
    if (c.trig[slot]) {
        size = c.trigSize[slot];
        return c.trig[slot];
    }
    const BarEntry* t = Sub(soraAnb, kTypeTriggers);
    const std::uintptr_t src = t ? Decode(t->offset) : 0;
    if (!src || t->size > 4096) return nullptr;
    auto* d = static_cast<std::uint8_t*>(Take(t->size));
    if (!d) return nullptr;
    std::memcpy(d, reinterpret_cast<const void*>(src), t->size);
    ScaleTriggers(d, t->size, k);
    std::uint32_t n = t->size;
    if (std::uint8_t* x = WithExtras(d, n, soraName)) d = x;
    c.trig[slot] = d;
    c.trigSize[slot] = size = n;
    return d;
}

bool Build(Comp& c, std::uintptr_t riku, std::uintptr_t sora) {
    if (!c.bar) {
        c.bar = static_cast<BarHead*>(Take(sizeof(BarHead) + kMaxSlots * sizeof(BarEntry)));
        c.tiny = static_cast<TinyAnb*>(Take(kMaxSlots * sizeof(TinyAnb)));
        if (!c.bar || !c.tiny) return false;
    }
    const unsigned n = Count(sora) < kMaxSlots ? Count(sora) : kMaxSlots;
    if (Count(sora) > kMaxSlots) {
        static bool logged = false;
        if (!logged)
            LogLine("body motions: Sora's set has %u rows, the composite holds %u: the motions past them keep the look's own",
                    Count(sora), kMaxSlots);
        logged = true;
    }
    auto* entries = reinterpret_cast<BarEntry*>(c.bar + 1);
    std::memset(entries, 0, kMaxSlots * sizeof(BarEntry));
    unsigned mapped = 0;
    for (unsigned motion = 0; motion * 4 < n; ++motion) {
        int soraFirst = -1;
        bool rikuHas = false;
        for (unsigned v = 0; v < 4; ++v) {
            if (soraFirst < 0 && EntryData(sora, motion * 4 + v)) soraFirst = static_cast<int>(motion * 4 + v);
            rikuHas = rikuHas || EntryData(riku, motion * 4 + v) != 0;
        }
        if (soraFirst < 0 || (KeepOwn(motion) && rikuHas)) continue;
        if (c.dual && rikuHas) continue;  // his own motion: the lookup falls through to his set
        // Every variant either set has: the composite shadows Riku's own entries of this motion (the lookup tries the
        // variants in an order of its own, the second set first at each).
        for (unsigned v = 0; v < 4; ++v) {
            const unsigned slot = motion * 4 + v;
            if (slot >= n) break;
            const unsigned soraSlot = EntryData(sora, slot) ? slot : static_cast<unsigned>(soraFirst);
            if (!EntryData(sora, slot) && !EntryData(riku, slot)) continue;
            const std::uintptr_t soraAnb = EntryData(sora, soraSlot);
            // Dual-wield Roxas's model is on Sora's rig (228 bones): a slot his set lacks plays
            // Sora's own motion, animation and triggers.
            if (c.dual) {
                if (!soraAnb) continue;
                BarEntry& e = entries[slot];
                e = Entry(sora, soraSlot);
                e.dup = 0;
                ++mapped;
                continue;
            }
            const int rikuSlot = PickRiku(riku, soraSlot, Entry(sora, soraSlot).name);
            const std::uintptr_t rikuAnb = rikuSlot >= 0 ? EntryData(riku, static_cast<unsigned>(rikuSlot)) : 0;
            const BarEntry* anim = Sub(rikuAnb, kTypeAnim);
            if (!soraAnb || !anim) continue;
            const float soraLength = AnimSeconds(soraAnb), rikuLength = AnimSeconds(rikuAnb);
            const float k = soraLength > 0.0f && rikuLength > 0.0f ? rikuLength / soraLength : 1.0f;
            std::uint32_t trigSize = 0;
            const std::uint8_t* trig = Triggers(c, soraSlot, soraAnb, k, trigSize, Entry(sora, soraSlot).name);
            TinyAnb& t = c.tiny[slot];
            std::memset(&t, 0, sizeof(t));
            std::memcpy(t.head.magic, "BAR\x01", 4);
            t.head.count = trig ? 2 : 1;
            t.head.self = Encode(&t);
            t.e[0] = *anim;  // Riku's animation object, by the game's own handle
            t.e[0].dup = 0;
            if (trig) {
                t.e[1].type = kTypeTriggers;
                std::memcpy(t.e[1].name, anim->name, 4);
                t.e[1].offset = Encode(trig);
                t.e[1].size = trigSize;
            }
            BarEntry& e = entries[slot];
            e.type = kTypeAnb;
            std::memcpy(e.name, Entry(sora, soraSlot).name, 4);
            e.offset = Encode(&t);
            e.size = sizeof(TinyAnb);
            ++mapped;
        }
    }
    std::memcpy(c.bar->magic, "BAR\x01", 4);
    c.bar->count = n;
    c.bar->self = Encode(c.bar);
    c.bar->flags = Read<std::uint32_t>(riku + 0xC);
    if (c.builtFor != riku || mapped != c.mapped)
        LogLine("body motions: the composite set (%u of Sora's %u slots, %s's animations with Sora's triggers) on his "
            "set %p, Sora's %p", mapped, n, c.who, reinterpret_cast<void*>(riku), reinterpret_cast<void*>(sora));
    c.builtFor = riku;
    c.builtSora = sora;
    c.slots = n;
    c.mapped = mapped;
    return mapped != 0;
}

bool Ours(std::uintptr_t p) {
    const auto r = reinterpret_cast<std::uintptr_t>(g_region);
    return g_region && p >= r && p < r + kRegion;
}

bool IsBody(std::uintptr_t actor) { return actor && CharacterBodyRow(Read<std::uint32_t>(actor + kObjectId)); }

// One of the actor's own set's motions. His set's place, not the one the composite was built on: in a new room the
// game plays his idle from the new set before our frame builds the composite again.
bool InSet(std::uintptr_t set, std::uintptr_t anb) {
    if (!set) return false;
    for (unsigned i = 0, n = Count(set); i < n && i < kMaxSlots; ++i)
        if (EntryData(set, i) == anb) return true;
    return false;
}

// Why the game's setter would crash on this ANB, or nullptr when it would not. The setter takes the first entry of type
// 9 (exe+0x3A6420(anb, 9, 0)), turns the handle at its +8 into the motion object (exe+0x4AD270) and calls that
// object's vtable +8 with no null check (exe+0x3C8AF7 to 0x3C8B09), then reads the first entry of type 0x10 with no
// check either (0x3C8B27). The game's own motion queue checks the first two before it plays a motion (exe+0x3C8994 to
// 0x3C89B3); the setter doesn't. An ANB in a file the mod or the game let go but did not zero passes the zeroed test
// below: its entries read as anything (crash exe+0x3C8B06 on handle 0). Pure reads; the caller
// holds the __try.
// A destroyed motion object (the file mover destroys the objects of a file's old place; the old image keeps its
// entry table) holds the abstract kn::Motion vtable, whose slots are _purecall: the setter's call aborts the game
// (exe+0x3C8B0C), and abort() is not an SEH exception.
const char kDestroyedWhy[] = "its motion object was destroyed (abstract kn::Motion)";
std::uintptr_t g_whyVtable = 0, g_whySlot8 = 0;  // what the last WhyAnbWouldCrash read (for the refusal line)

// The verdict for the motion object at `object`, whose vtable lies in the image. Reads under the caller's __try.
motion_life::Life MotionObjectLife(std::uintptr_t object, std::uintptr_t& vtable, std::uintptr_t& slot8) {
    vtable = Read<std::uintptr_t>(object);
    slot8 = Read<std::uintptr_t>(vtable + 8);
    const std::uintptr_t slot20 = Read<std::uintptr_t>(vtable + 0x20);
    return motion_life::VtableVerdict(vtable, GameBase(), MotionSlotIsPurecall(slot8), MotionSlotIsPurecall(slot20));
}

const char* WhyAnbWouldCrash(std::uintptr_t anb) {
    g_whyVtable = g_whySlot8 = 0;
    const std::int32_t count = Read<std::int32_t>(anb + 4);
    if (count <= 0 || count > 4096) return "no entry table";
    std::uintptr_t motion = 0, events = 0;
    for (std::int32_t i = 0; i < count && !(motion && events); ++i) {
        const std::uintptr_t entry = anb + 0x10 + 0x10 * static_cast<std::uintptr_t>(i);
        const std::uint16_t type = Read<std::uint16_t>(entry);
        if (type == 9 && !motion) motion = entry;
        if (type == 0x10 && !events) events = entry;
    }
    if (!motion) return "no motion entry";
    if (!events) return "no event entry";
    const std::uintptr_t object = Decode(Read<std::uint32_t>(motion + 8));
    if (object < 0x10000) return "its motion's handle leads nowhere";
    const std::uintptr_t vtable = Read<std::uintptr_t>(object);
    if (vtable < GameBase() || vtable >= GameBase() + kImageBytes) return "its motion object is not a live one";
    std::uintptr_t v = 0, slot8 = 0;
    const motion_life::Life life = MotionObjectLife(object, v, slot8);
    g_whyVtable = v;
    g_whySlot8 = slot8;
    if (life == motion_life::Life::Dead) return kDestroyedWhy;
    return nullptr;
}

// The motion object of an ANB's first type-9 entry: its verdict, or Unknown when the ANB doesn't lead to one.
motion_life::Life AnbLife(std::uintptr_t anb, std::uintptr_t& vtable) {
    if (!anb) return motion_life::Life::Unknown;
    const std::int32_t count = Read<std::int32_t>(anb + 4);
    if (count <= 0 || count > 4096) return motion_life::Life::Unknown;
    for (std::int32_t i = 0; i < count; ++i) {
        const std::uintptr_t entry = anb + 0x10 + 0x10 * static_cast<std::uintptr_t>(i);
        if (Read<std::uint16_t>(entry) != 9) continue;
        const std::uintptr_t object = Decode(Read<std::uint32_t>(entry + 8));
        if (object < 0x10000) return motion_life::Life::Unknown;
        const std::uintptr_t v = Read<std::uintptr_t>(object);
        if (v < GameBase() || v >= GameBase() + kImageBytes) return motion_life::Life::Unknown;
        std::uintptr_t slot8 = 0;
        return MotionObjectLife(object, vtable, slot8);
    }
    return motion_life::Life::Unknown;
}

std::uint64_t __fastcall HookSetAnb(std::uintptr_t ctrl, std::uintptr_t anb, float start, float blend) {
    MoveEchoDropDeadMotion(ctrl);  // its old motion is let go with a call into it
    // A motion whose file the game took back: the game's top-block allocator (exe+0x39D300) marks the files under a new
    // block as unloaded and zeroes their memory, but an actor that is already built keeps pointing into it. The setter
    // then finds no animation entry in the zeroed BAR and reads through a null (exe+0x3C8AF7).
    // Such a motion is refused like one from another set below: the actor keeps its current motion. So is one the setter
    // would crash on (WhyAnbWouldCrash).
    if (anb) {
        bool wiped = false;
        const char* why = nullptr;
        __try {
            wiped = Read<std::uint32_t>(anb) == 0 && Read<std::uint32_t>(anb + 4) == 0;
            if (!wiped) why = WhyAnbWouldCrash(anb);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            why = "its memory can't be read";
        }
        if (wiped || why) {
            static int logged = 0;
            static unsigned refused = 0, destroyedSeen = 0;
            ++refused;
            // The "destroyed" refusals have a budget of their own: the first 20, then one per 50 (20 more lines at most).
            bool say;
            if (why == kDestroyedWhy) {
                say = destroyedSeen < 20 || (destroyedSeen < 20 + 50 * 20 && (destroyedSeen - 20) % 50 == 0);  // 40 lines at most
                ++destroyedSeen;
            } else {
                say = logged++ < 20;
            }
            if (say) {
                if (wiped)
                    LogLine("body motions: a motion whose file was taken back (ANB %p is zeroed memory) refused on "
                        "controller %p", reinterpret_cast<void*>(anb), reinterpret_cast<void*>(ctrl));
                else
                    LogLine("body motions: a motion the game's setter would crash on (ANB %p: %s; motion vtable %p, "
                        "its slot +8 %p) refused on controller %p (%u refused so far)", reinterpret_cast<void*>(anb), why,
                        reinterpret_cast<void*>(g_whyVtable), reinterpret_cast<void*>(g_whySlot8),
                        reinterpret_cast<void*>(ctrl), refused);
            }
            __try {
                if (std::int32_t* waiting = Read<std::int32_t*>(ctrl + kWaitCounter)) {
                    --*waiting;
                    *reinterpret_cast<std::int32_t**>(ctrl + kWaitCounter) = nullptr;
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
            return 0;
        }
    }
    if (anb && g_riku.builtFor && !Ours(anb)) {
        __try {
            const std::uintptr_t actor = Read<std::uintptr_t>(ctrl + 0x10);
            if (ctrl == actor + kMotCtrl && IsBody(actor)) {
                // A Limit's own motions for its partner (Riku in Eternal Session, eternal_session.cpp) are made for
                // his skeleton: they play.
                if (!InSet(Read<std::uintptr_t>(ctrl), anb) && !EternalSessionLimitPartner(actor)) {
                    if (g_refused++ < 20)
                        LogLine("body motions: a motion from another set (ANB %p) refused on %p: made for Sora's skeleton",
                            reinterpret_cast<void*>(anb), reinterpret_cast<void*>(actor));
                    // The setter would let the old motion's wait counter go (+0x1B0, a Limit's pending motions;
                    // exe+0x3C8A82); the caller sets the new one next (exe+0x3C672C). Without this the Limit waits
                    // for ever.
                    if (std::int32_t* waiting = Read<std::int32_t*>(ctrl + kWaitCounter)) {
                        --*waiting;
                        *reinterpret_cast<std::int32_t**>(ctrl + kWaitCounter) = nullptr;
                    }
                    return 0;
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    return g_realSetAnb(ctrl, anb, start, blend);
}

// Sora's body hit spheres (P_EX100.mdlx, groups 2-23): his moves' attacks and guards name them (the guard's block,
// attack 406, is group 6). Riku's own body table has his party member's groups there (3: his counter's spheres; 1 and
// 2: 10000-wide shapes of another kind), so with it his guard never blocks and the wide moves' areas are missing.
// A body actor gets a table of his own group 0 (where he is hit)
// and Sora's 2-23, Sora's spine bone 67 (under the chest) as Riku's 35, and his own counter's spheres as group 24 (the
// Dark Shield counter's hit, kExtras). Table (actor +0xAB8, walked by exe+0x3B6250):
// u32 count, u32 groups on by default, entries from +0x40, 0x14 each: group, 3 bytes, kind bit, shape, u16 bone, ...
constexpr std::uintptr_t kSpheres = 0xAB8;
constexpr std::uint8_t kSoraSpine = 0x43, kRikuSpine = 0x23;  // bone numbers (u16, under 256)
constexpr std::uint8_t kRikuCounter = 3, kCounterGroup = 24;   // his counter's spheres, kept under a group Sora lacks
constexpr std::uint8_t kSoraBody[][0x14] = {
    {0x02, 0x00, 0x00, 0x00, 0x06, 0x03, 0x43, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x96, 0x00, 0x96, 0x00},
    {0x03, 0x00, 0x00, 0x00, 0x06, 0x03, 0x43, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x90, 0x01, 0x90, 0x01},
    {0x06, 0x00, 0x00, 0x00, 0x06, 0x03, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x50, 0x00, 0x50, 0x00},
    {0x09, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xC8, 0x00, 0x7C, 0x01, 0xC8, 0x00},
    {0x08, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x64, 0x00, 0x2C, 0x01, 0x64, 0x00},
    {0x0A, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x40, 0x5E, 0x01, 0xC4, 0x00, 0x00, 0x00, 0x90, 0x01, 0xDC, 0x05, 0x90, 0x01},
    {0x0B, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0xB6, 0xFF, 0xFA, 0x00, 0x82, 0x00, 0xFA, 0x00},
    {0x0C, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x2C, 0x01, 0xB0, 0x04, 0x2C, 0x01},
    {0x0D, 0x00, 0x00, 0x00, 0x06, 0x03, 0x43, 0x00, 0x0A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x64, 0x00, 0x64, 0x00},
    {0x0E, 0x00, 0x00, 0x00, 0x06, 0x00, 0x43, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x64, 0x00, 0x78, 0x00},
    {0x0F, 0x00, 0x00, 0x00, 0x01, 0x03, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x32, 0x00, 0x46, 0x00, 0x28, 0x00, 0x28, 0x00},
    {0x0F, 0x00, 0x00, 0x00, 0x01, 0x03, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0xC4, 0xFF, 0x46, 0x00, 0x28, 0x00, 0x28, 0x00},
    {0x10, 0x00, 0x00, 0x00, 0x06, 0x00, 0x43, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x64, 0x00, 0x78, 0x00},
    {0x11, 0x00, 0x00, 0x00, 0x01, 0x03, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0x00, 0x5A, 0x00, 0x5A, 0x00},
    {0x12, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0x00, 0x5E, 0x01, 0xB4, 0x00},
    {0x13, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0x00, 0x5E, 0x01, 0xB4, 0x00},
    {0x14, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFA, 0x00, 0xEE, 0x02, 0x2C, 0x01},
    {0x15, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0xC2, 0x01, 0x96, 0x00},
    {0x16, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x50, 0x00, 0xEE, 0x02, 0xC2, 0x01},
    {0x17, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x5A, 0x00, 0x82, 0x00, 0xA0, 0x00},
};
constexpr int kSoraBodyCount = sizeof(kSoraBody) / sizeof(kSoraBody[0]), kSphereMax = 64;
alignas(16) std::uint8_t g_bodySpheres[0x40 + 0x14 * kSphereMax];
std::uintptr_t g_bodySource = 0;  // the body's own table ours was made from (the same model's each room)

// The kinds (row byte +4) the game keeps a per-frame shape list of: when it builds an actor (exe+0x3B3200) it sizes
// [actor+0xA00] for the rows of kind 1 and [actor+0x640] for those of kind 2 (exe+0x40A9E0: 0x18 + 0x28 per row,
// counted by exe+0x3C9B30 in the table +0xAB8 holds then), and every frame it refills them from the table +0xAB8 holds
// now, one entry per row of that kind whose group is on, with no bound (exe+0x40B140). So ours may hold no more rows
// of those kinds than the body's own table: Sora's kind-1 rows (groups 15 and 17) went past Riku's one-row list when
// his lying motion 252 (the downed rule's) turns group 15 on, over the next block, and the next hit on the downed
// Riku-look Sora reads a broken shape list (crash exe+0x3D17A6). Other kinds (6: attacks, guards) have no
// such list.
constexpr std::uint8_t kListedKinds[] = {1, 2};
int ListedKindIndex(std::uint8_t kind) {
    for (int k = 0; k < static_cast<int>(sizeof(kListedKinds)); ++k)
        if (kListedKinds[k] == kind) return k;
    return -1;
}

void WidenBody(std::uintptr_t actor) {
    const std::uintptr_t table = Read<std::uintptr_t>(actor + kSpheres);
    const auto ours = reinterpret_cast<std::uintptr_t>(g_bodySpheres);
    if (!table || table == ours) return;
    const int count = Read<int>(table);
    if (count <= 0 || count > kSphereMax - kSoraBodyCount) return;
    if (table != g_bodySource) {
        std::memcpy(g_bodySpheres, reinterpret_cast<const void*>(table), 0x40);
        // Room in the game's shape lists for each listed kind: the body's own rows of it (as exe+0x3C9B30 counts).
        int room[sizeof(kListedKinds)] = {}, used[sizeof(kListedKinds)] = {}, left = 0;
        for (int i = 0; i < count; ++i) {
            const int k = ListedKindIndex(Read<std::uint8_t>(table + 0x40 + 0x14 * i + 4));
            if (k >= 0) ++room[k];
        }
        int n = 0;
        const auto add = [&](const std::uint8_t* e) -> std::uint8_t* {
            const int k = ListedKindIndex(e[4]);
            if (k >= 0 && used[k] >= room[k]) {
                ++left;
                return nullptr;
            }
            if (k >= 0) ++used[k];
            std::uint8_t* row = g_bodySpheres + 0x40 + 0x14 * n++;
            std::memcpy(row, e, 0x14);
            return row;
        };
        for (int i = 0; i < count; ++i) {
            const auto e = reinterpret_cast<const std::uint8_t*>(table + 0x40 + 0x14 * i);
            if (e[0] == 0) add(e);
        }
        for (const auto& s : kSoraBody) {
            if (std::uint8_t* e = add(s))
                if (e[6] == kSoraSpine && e[7] == 0) e[6] = kRikuSpine;
        }
        for (int i = 0; i < count && n < kSphereMax; ++i) {
            const auto e = reinterpret_cast<const std::uint8_t*>(table + 0x40 + 0x14 * i);
            if (e[0] != kRikuCounter || e[4] != 6) continue;
            if (std::uint8_t* row = add(e)) row[0] = kCounterGroup;
        }
        std::memcpy(g_bodySpheres, &n, 4);
        if (!g_bodySource)
            LogLine("body motions: Sora's body hit spheres on the body's table: %d of his own entries -> %d (%d of Sora's "
                "left out: the game's shape lists hold %d of kind 1 and %d of kind 2)", count, n, left, room[0], room[1]);
        g_bodySource = table;
    }
    *reinterpret_cast<volatile std::uintptr_t*>(actor + kSpheres) = ours;
}

}  // namespace

bool IsCompositeAddress(std::uintptr_t p) { return Ours(p); }
void CompositeRegion(std::uintptr_t& lo, std::uintptr_t& hi) {
    lo = reinterpret_cast<std::uintptr_t>(g_region);
    hi = g_region ? lo + kRegion : 0;
}

motion_life::Life BodyMotionBarLife(std::uintptr_t bar, int motionId, std::uintptr_t* vtableOut) {
    motion_life::Life result = motion_life::Life::Unknown;
    std::uintptr_t vtable = 0;
    __try {
        const unsigned n = bar ? Count(bar) : 0;
        if (n > 0 && n <= 4096) {
            const unsigned cap = n < 64 ? n : 64;
            for (unsigned k = 0; k <= cap && result == motion_life::Life::Unknown; ++k) {
                const unsigned idx = k == 0 ? static_cast<unsigned>(motionId) : k - 1;
                if (idx >= n || (k > 0 && idx == static_cast<unsigned>(motionId))) continue;
                std::uintptr_t v = 0;
                const motion_life::Life l = AnbLife(EntryData(bar, idx), v);
                if (l != motion_life::Life::Unknown) {
                    result = l;
                    vtable = v;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        result = motion_life::Life::Unknown;
    }
    if (vtableOut) *vtableOut = vtable;
    return result;
}

void BodyMotionInit() {
    g_region = static_cast<unsigned char*>(VirtualAlloc(nullptr, kRegion, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!g_region) {
        LogLine("body motions: no memory for the composite set; off");
        return;
    }
    // Always on (not a co-op hook): looks work in single player too (co-op off after a plain NEW GAME / LOAD). With no
    // look worn the hooks hand every call on unchanged.
    InstallHookAlways(kSetAnb, kSetAnbBytes, sizeof(kSetAnbBytes), reinterpret_cast<void*>(HookSetAnb),
                 reinterpret_cast<void**>(&g_realSetAnb), "motion setter (body characters' own motions only)");
}

// One actor's composite: built on its own set (again when that moves), then put on its controller's second set.
void Attach(Comp& c, std::uintptr_t a) {
    const std::uintptr_t ctrl = a + kMotCtrl, own = Read<std::uintptr_t>(ctrl);
    if (!own) return;
    const bool moved = own != c.builtFor;
    const std::uintptr_t sora = moved || c.dual ? LoadedFile("obj/P_EX100.mset") : 0;
    if (moved || (c.dual && sora != c.builtSora)) {
        if (!sora && g_waitLogs++ < 5) LogLine("body motions: Sora's motion set isn't loaded: no composite yet");
        if (!sora || !Build(c, own, sora)) {
            // His set moved and the composite can't follow: it points into the old one. Off him till it can.
            if (Read<std::uintptr_t>(ctrl + 8) == reinterpret_cast<std::uintptr_t>(c.bar))
                *reinterpret_cast<std::uintptr_t*>(ctrl + 8) = 0;
            return;
        }
    }
    const std::uintptr_t second = Read<std::uintptr_t>(ctrl + 8);
    if (second == reinterpret_cast<std::uintptr_t>(c.bar)) return;
    if (second) {
        if (g_foreignLogs++ < 5)
            LogLine("body motions: %p has a second set of the game's own (%p): left alone", reinterpret_cast<void*>(a),
                reinterpret_cast<void*>(second));
        return;
    }
    *reinterpret_cast<std::uintptr_t*>(ctrl + 8) = reinterpret_cast<std::uintptr_t>(c.bar);
    if (c.attached++ < 20)
        LogLine("body motions: %s's composite set goes on %p (object %#x)", c.who, reinterpret_cast<void*>(a),
            Read<std::uint32_t>(a + kObjectId));
}

void BodyMotionFrame() {
    if (!g_realSetAnb) return;
    __try {
        std::uintptr_t a = Read<std::uintptr_t>(GameBase() + kListHead);
        for (int n = 0; a && n < 512; ++n, a = Decode(Read<std::uint32_t>(a + kNextActor))) {
            if (IsBody(a)) {
                WidenBody(a);
                Attach(g_riku, a);
            } else if (CharacterDualActor(a)) {
                Attach(g_dual, a);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

}  // namespace kh2coop
