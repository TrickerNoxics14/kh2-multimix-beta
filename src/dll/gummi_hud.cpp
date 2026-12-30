// Gummi missions together: the other players' ship HP next to ours, as smaller gauges.
//
// In a Gummi Ship mission the game's HP HUD draws our ship's round gauge at the bottom right (the GUMMISHIP plate under
// it). For each other player flying the same mission (gummi_fly.cpp: their "KH2f" says their ship's HP, max HP and HUD
// icon) we draw a half-size gauge left of it, nearest first by player id: the same dark center (red while a hit flashes
// their own HUD's), black ring, red trail of the HP lost lately, green fill and lock-on marks as the game's gauge (the
// ring takes its low-HP look at 30% and under, as ours does; their "KH2f" says what their own HUD's center and marks
// show), with their ship icon inside. They follow the HUD: placed from its gauge every frame (it slides in at the start), with its alpha
// (it fades while our ship is in the screen's lower right), faded out with it, deleted when it deletes its own sprites.
// While their ship is destroyed their gauge is empty; once their mission is over, or nothing is heard from them, it is
// gone.
//
// How:
// - exe+0x72C388: the HP HUD (stepped by exe+0x235A10). +0x188 its state (1: it makes its sprites in its next step,
//   exe+0x236360; 2: it runs, exe+0x235CD0; 3: it fades them out, once: +0x198), +0x18C its alpha (down to 0.3). Its
//   sprites: +0x08 seq 0x22 (the halo), +0x10 0x28 (the ring body), +0x18 0x2B (the GUMMISHIP plate), +0x20 0x14 (the
//   black ring; 0x18 while HP <= 30% of the max), +0x28 / +0x38 (callback sprites: exe+0x2358A0 draws the fill's z mask
//   from the gauge at +0x170 / +0x158), +0x30 0x16 (the red trail), +0x40 0x17 (the green fill; both drawn at z 2000
//   with the z test), +0x48.. the lock-on marks, +0x148 (layout 2, seq 1-8: the ship icon). exe+0x2358C0 deletes them
//   all (the HUD's end).
// - A gauge (0x18 bytes): +8 x, +0xC y (HUD units: the big one's center is about (532, 351)), +0x10 the empty part's
//   angle ((1 - HP / max HP) * 360), +0x14 the mask's size (100). The trail's empty part eases 0.1 of the way to the
//   fill's each frame, after it is drawn.
// - A sprite (gb::SPRITE, 0x1D8 bytes from the Gummi pool exe+0x1E1FA0, kept in one list that the game steps and draws
//   in order, exe+0x1F3080 / exe+0x1F3140): exe+0x1F3460(layouts *(exe+0xAEB558), layout, seq) makes one at the list's
//   end; a callback sprite is exe+0x1F2AF0 on a pool block, then exe+0x1F4010(sprite, draw, data). +0x1B0 its sequence,
//   +0x1B4 / +0x1B8 its place, +0x1BC its z, +0x1C0 its alpha, +0x1D0 flags (4: a callback sprite, 8: not drawn, 0x10:
//   z test, 0x20: fading out); +0x10 its sequence player, whose scale (exe+0x193310; it counts squared) shrinks it
//   about its place, and whose turn (exe+0x1F3F50, radians) turns it about its place. A sprite is drawn at its place
//   plus where its sequence puts it (exe+0x1F39C0 reads that, scale and turn applied). vtable slot 0 with 1 deletes it.
// - The center (+0x10, made from seq 0x27, its slide in, then 0x28; 0x25 / 0x24 / 0x23 while the ship's flags +0x140C
//   bit 1 say a hit, by its stats +0x50 = 2 / 3 / 4; back to 0x28 once that has played, sprite +0x1D0 bit 0) and the
//   halo are placed by their layout: their sequences put them about (447, 351) from their place, which the HUD sets to
//   (0x55, 0) from there (exe+0x1F33D0): the gauge's center is where the center's sequence puts it, plus 0x55. Scaled,
//   that would put a small one far up and left, so a small gauge's center gets the place that brings it to its gauge.
//   The small gauges have no halo (nor GUMMISHIP plate).
// - The lock-on marks (+0x48, one for each of the lock-on's entries in use, up to 32; exe+0x1F8140(record +0xB90, 4)):
//   each one seq 0x1B (free) or 0x1A (locked) while the record's state (+0x708) is 0 or 1, 0x19 for all in state 3,
//   as they were in state 2; mark i placed at the gauge's center and turned (i + 1) * pi / 16 (exe+0x5B6218).
// The HUD's step is hooked (ours follow its own, after it) and so is its delete (ours go first, while the pool and the
// layouts are still there).

#include "gummi_hud.hpp"

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "common.hpp"
#include "gummi_fly.hpp"
#include "party_link.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kHud = 0x72C388;
constexpr std::size_t kHudState = 0x188, kHudAlpha = 0x18C, kHudRing = 0x20, kHudIcon = 0x148, kHudFill = 0x158;
constexpr std::size_t kHudBody = 0x10, kHudMarks = 0x48;
constexpr std::size_t kSpritePlace = 0x1B4;  // +0x1B4 x, +0x1B8 y (ints)
constexpr std::int32_t kRunning = 2, kFading = 3;
constexpr std::uintptr_t kLayouts = 0xAEB558;  // the sprites' layouts (exe+0x1F3270 returns it)
constexpr int kLayoutHud = 3, kLayoutIcon = 2;
constexpr int kSeqRing = 0x14, kSeqRingLow = 0x18, kSeqTrail = 0x16, kSeqFill = 0x17, kIconFirst = 1, kIconLast = 8;
constexpr int kSeqBody = 0x28, kSeqBodyHitFirst = 0x23, kSeqBodyHitLast = 0x25;
constexpr int kSeqMarkFire = 0x19, kSeqMarkLocked = 0x1A, kSeqMarkFree = 0x1B;
constexpr unsigned kMaxMarks = 32;
constexpr float kMarkTurn = 0.19634954f;  // each lock-on mark is turned pi / 16 more than the one before
constexpr std::uint32_t kSeqDone = 1;     // sprite +0x1D0 bit 0: its sequence has played to its end (exe+0x1F3B30)
constexpr int kBodyShift = 0x55;          // the HUD's gauge center from where its center's sequence puts it
constexpr std::size_t kSpriteSize = 0x1D8, kSpriteSeq = 0x1B0, kSpriteFlags = 0x1D0, kSpritePlayer = 0x10;
constexpr std::uint32_t kNoDraw = 8;
constexpr int kFillZ = 2000;
// Half the size: the sequence's scale counts twice in its drawing (0.5 would draw a quarter-size ring), so its square
// root; the mask's size and the places are in plain HUD units.
constexpr float kScale = 0.5f, kSequenceScale = 0.7071f;
// The small gauges' centers from the big one's (HUD units), close to the player's own.
constexpr int kFirstLeft = 60, kStep = 43, kDown = 24;
// With five players there are four small gauges (rank 0..3); at the usual step the last one would sit 189 units left
// of the big one, so they close up a little; with six (five small gauges) a little more, the last at 188. Up to three
// small gauges (2-4 players) keep the usual step.
constexpr int kStepFour = 37, kStepFive = 32;
constexpr unsigned kRoomyOthers = 3;
constexpr float kLow = 0.3f, kEase = 0.1f, kFullTurn = 360.0f, kFadeFrames = 20.0f;
constexpr unsigned kMaxPlayers = kPartyPlayerCount;
// A gauge the game won't make (its pool full?) is tried this often per HUD. The count is for the whole HUD, not per
// player, so every other player (kMaxPlayers - 1, at least 3) can fail once before the rest stop being tried.
constexpr unsigned kMakeTries = kMaxPlayers > 4 ? kMaxPlayers - 1 : 3;

// Hooked.
constexpr std::uintptr_t kHudStep = 0x235A10;  // (hud): the HP HUD's step, by its state
constexpr std::uint8_t kHudStepBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B,
                                          0xD9, 0x8B, 0x89, 0x88, 0x01, 0x00, 0x00};
constexpr std::uintptr_t kHudDelete = 0x2358C0;  // (hud): deletes its sprites
constexpr std::uint8_t kHudDeleteBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89,
                                            0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9};
// Called, not hooked: checked to be the ones we know.
constexpr std::uintptr_t kMake = 0x1F3460;  // (layouts, layout, seq): a sprite of a layout's sequence
constexpr std::uint8_t kMakeBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24};
constexpr std::uintptr_t kGummiAlloc = 0x1E1FA0;  // (size): the Gummi pool
constexpr std::uint8_t kAllocBytes[] = {0x48, 0x8B, 0xD1, 0x45, 0x33, 0xC0, 0x48, 0x8B, 0x0D};
constexpr std::uintptr_t kBare = 0x1F2AF0;  // (block): a sprite with no layout (for a callback)
constexpr std::uint8_t kBareBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20};
constexpr std::uintptr_t kSetDraw = 0x1F4010;  // (sprite, draw, data): it calls draw(data) instead of drawing
constexpr std::uint8_t kSetDrawBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57};
constexpr std::uintptr_t kSetSeq = 0x1F3DD0;  // (sprite, seq)
constexpr std::uint8_t kSetSeqBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0x39, 0x91, 0xB0};
constexpr std::uintptr_t kSetPlace = 0x1F3F30;  // (sprite, x, y, z)
constexpr std::uint8_t kSetPlaceBytes[] = {0x89, 0x91, 0xB4, 0x01, 0x00, 0x00, 0x44, 0x89, 0x81, 0xB8, 0x01, 0x00, 0x00};
constexpr std::uintptr_t kSetAlpha = 0x1F3D60;  // (sprite, alpha)
constexpr std::uint8_t kSetAlphaBytes[] = {0x48, 0x83, 0xEC, 0x38, 0xF3, 0x0F, 0x11, 0x89, 0xC0, 0x01, 0x00, 0x00};
constexpr std::uintptr_t kZTest = 0x1F40A0;  // (sprite): drawn with the z test
constexpr std::uint8_t kZTestBytes[] = {0x83, 0x89, 0xD0, 0x01, 0x00, 0x00, 0x10, 0xC3};
constexpr std::uintptr_t kSetScale = 0x193310;  // (sequence player, x, y, z)
constexpr std::uint8_t kSetScaleBytes[] = {0xF3, 0x0F, 0x10, 0x05, 0x68, 0x07, 0x49, 0x00, 0x0F, 0x2E, 0xC8};
constexpr std::uintptr_t kFadeOut = 0x1F38F0;  // (sprite, frames): fades it out once
constexpr std::uint8_t kFadeOutBytes[] = {0x8B, 0x91, 0xD0, 0x01, 0x00, 0x00, 0x8B, 0xC2, 0xC1, 0xE8, 0x05};
constexpr std::uintptr_t kMaskDraw = 0x2358A0;  // (gauge): the fill's z mask (jmp exe+0x241D70)
constexpr std::uint8_t kMaskDrawBytes[] = {0xE9, 0xCB, 0xC4, 0x00, 0x00};
constexpr std::uintptr_t kWhere = 0x1F39C0;  // (sprite, &x, &y): where its sequence puts it now (scale, turn applied)
constexpr std::uint8_t kWhereBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48,
                                        0x83, 0xEC, 0x20, 0x48, 0x8D, 0x59, 0x10};
constexpr std::uintptr_t kTurn = 0x1F3F50;  // (sprite, radians): turns it about its place
constexpr std::uint8_t kTurnBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8D, 0x59, 0x10, 0x48, 0x8B, 0xCB};

using PFN_Hud = void(__fastcall*)(void* hud);
using PFN_Make = std::uintptr_t(__fastcall*)(std::uintptr_t layouts, int layout, int seq);
using PFN_Alloc = std::uintptr_t(__fastcall*)(std::size_t size);
using PFN_Sprite = void(__fastcall*)(std::uintptr_t sprite);
using PFN_SetDraw = void(__fastcall*)(std::uintptr_t sprite, std::uintptr_t draw, void* data);
using PFN_SetSeq = void(__fastcall*)(std::uintptr_t sprite, int seq);
using PFN_SetPlace = void(__fastcall*)(std::uintptr_t sprite, int x, int y, int z);
using PFN_SetFloat = void(__fastcall*)(std::uintptr_t sprite, float value);
using PFN_SetScale = void(__fastcall*)(std::uintptr_t player, float x, float y, float z);
using PFN_Delete = std::uintptr_t(__fastcall*)(std::uintptr_t sprite, std::uint64_t flags);
using PFN_Where = void(__fastcall*)(std::uintptr_t sprite, std::int32_t* x, std::int32_t* y);

// The game's gauge, as its mask draw reads it.
struct GameGauge {
    std::uintptr_t table;  // +0 (copied from the HUD's gauge)
    std::int32_t x, y;     // +8, +0xC: its center
    float empty;           // +0x10: the empty part's angle (degrees)
    std::int32_t size;     // +0x14: the mask's size
};
static_assert(sizeof(GameGauge) == 0x18 && offsetof(GameGauge, empty) == 0x10, "the game's gauge");

// One other player's small gauge: its sprites in the game's own order (each drawn after the one before), its two gauges.
struct Small {
    std::uintptr_t body, ring, trailMask, trail, fillMask, fill;
    std::uintptr_t marks[kMaxMarks];
    unsigned markCount;  // marks made (more are made at the list's end when their HUD shows more)
    std::uintptr_t icon;
    GameGauge trailGauge, fillGauge;
    float trailEmpty;  // the trail's empty part (0-1), easing to the fill's
    bool made, shown, fresh;
    unsigned shows;  // times shown (for the log)
};

bool g_on = false, g_broken = false, g_faded = false;
unsigned g_tries = 0, g_madeCount = 0, g_deletes = 0;
Small g_small[kMaxPlayers];
PFN_Hud g_realHudStep = nullptr, g_realHudDelete = nullptr;
PFN_Make g_make = nullptr;
PFN_Alloc g_alloc = nullptr;
PFN_Sprite g_bare = nullptr, g_zTest = nullptr;
PFN_SetDraw g_setDraw = nullptr;
PFN_SetSeq g_setSeq = nullptr;
PFN_SetPlace g_setPlace = nullptr;
PFN_SetFloat g_setAlpha = nullptr, g_fadeOut = nullptr;
PFN_SetScale g_setScale = nullptr;
PFN_Where g_where = nullptr;
PFN_SetFloat g_turn = nullptr;
bool g_bodyLogged = false;

template <typename T>
T Read(std::uintptr_t address) {
    return *reinterpret_cast<const volatile T*>(address);
}

void NoDraw(std::uintptr_t sprite, bool hide) {
    if (!sprite) return;
    volatile std::uint32_t* flags = reinterpret_cast<volatile std::uint32_t*>(sprite + kSpriteFlags);
    *flags = hide ? (*flags | kNoDraw) : (*flags & ~kNoDraw);
}

void DeleteSprite(std::uintptr_t& sprite) {
    if (!sprite) return;
    const auto slot0 = reinterpret_cast<PFN_Delete>(Read<std::uintptr_t>(Read<std::uintptr_t>(sprite)));
    slot0(sprite, 1);
    sprite = 0;
}

void Delete(Small& s) {
    while (s.markCount) DeleteSprite(s.marks[--s.markCount]);
    DeleteSprite(s.icon);
    DeleteSprite(s.fill);
    DeleteSprite(s.fillMask);
    DeleteSprite(s.trail);
    DeleteSprite(s.trailMask);
    DeleteSprite(s.ring);
    DeleteSprite(s.body);
    s.made = s.shown = false;
}

bool AnySprite(const Small& s) {
    return s.made || s.body || s.ring || s.trailMask || s.trail || s.fillMask || s.fill || s.icon || s.markCount;
}

void DeleteAll() {
    unsigned n = 0;
    for (Small& s : g_small) {
        if (!AnySprite(s)) continue;
        Delete(s);
        ++n;
    }
    if (n && ++g_deletes <= 3) LogLine("gummi hud: the other players' %u HP gauge%s deleted", n, n == 1 ? "" : "s");
}

std::uintptr_t MakeMask(GameGauge* gauge) {
    const std::uintptr_t block = g_alloc(kSpriteSize);
    if (!block) return 0;
    g_bare(block);
    g_setDraw(block, GameBase() + kMaskDraw, gauge);
    return block;
}

void Shrink(std::uintptr_t sprite) { g_setScale(sprite + kSpritePlayer, kSequenceScale, kSequenceScale, kSequenceScale); }

// Makes lock-on marks up to `n` at the end of the game's list; false when the game gives no sprite.
bool MakeMarks(Small& s, std::uintptr_t layouts, unsigned n) {
    if (n > kMaxMarks) n = kMaxMarks;
    while (s.markCount < n) {
        const std::uintptr_t m = g_make(layouts, kLayoutHud, kSeqMarkFree);
        if (!m) return false;
        Shrink(m);
        NoDraw(m, true);
        s.marks[s.markCount++] = m;
    }
    return true;
}

// Makes a small gauge's sprites at the end of the game's list (drawn after the HUD's own), in the HUD's own order.
bool Make(Small& s, const GameGauge& big, unsigned marks) {
    const std::uintptr_t layouts = Read<std::uintptr_t>(GameBase() + kLayouts);
    if (!layouts) return false;
    s.trailGauge = s.fillGauge = GameGauge{big.table, big.x, big.y, 0.0f, 0};
    s.body = g_make(layouts, kLayoutHud, kSeqBody);
    s.ring = s.body ? g_make(layouts, kLayoutHud, kSeqRing) : 0;
    s.trailMask = s.ring ? MakeMask(&s.trailGauge) : 0;
    s.trail = s.trailMask ? g_make(layouts, kLayoutHud, kSeqTrail) : 0;
    s.fillMask = s.trail ? MakeMask(&s.fillGauge) : 0;
    s.fill = s.fillMask ? g_make(layouts, kLayoutHud, kSeqFill) : 0;
    const bool marksMade = s.fill && MakeMarks(s, layouts, marks);
    s.icon = marksMade ? g_make(layouts, kLayoutIcon, kIconFirst) : 0;
    if (!s.icon) {
        Delete(s);
        return false;
    }
    g_zTest(s.trail);
    g_zTest(s.fill);
    const std::uintptr_t scaled[] = {s.body, s.ring, s.trail, s.fill, s.icon};
    for (std::uintptr_t p : scaled) Shrink(p);
    s.made = true;
    s.shown = false;
    return true;
}

void Hide(Small& s) {
    NoDraw(s.body, true);
    NoDraw(s.ring, true);
    NoDraw(s.trail, true);
    NoDraw(s.fill, true);
    for (unsigned i = 0; i < s.markCount; ++i) NoDraw(s.marks[i], true);
    NoDraw(s.icon, true);
    s.trailGauge.size = s.fillGauge.size = 0;  // the masks draw nothing
    s.shown = false;
}

// The center, as their HUD shows it: 0x28, or a red flash while theirs flashes (each played to its end, as the HUD
// does), at the place that brings where its sequence puts it (scaled) to the small gauge's center. `bigBody`: the HUD's
// own center, whose place says how far the gauge's center is from where its sequence puts it.
void PlaceBody(Small& s, std::uintptr_t bigBody, int x, int y, int theirs) {
    if (Read<std::uint32_t>(s.body + kSpriteFlags) & kSeqDone) g_setSeq(s.body, kSeqBody);
    if (theirs >= kSeqBodyHitFirst && theirs <= kSeqBodyHitLast) g_setSeq(s.body, theirs);
    // The HUD: gauge center = (its center's place + where its sequence puts it) + (0x55, 0) - its place.
    int offX = 0, offY = 0;
    if (bigBody) {
        offX = kBodyShift - Read<std::int32_t>(bigBody + kSpritePlace);
        offY = -Read<std::int32_t>(bigBody + kSpritePlace + 4);
    }
    std::int32_t wx = 0, wy = 0;
    g_where(s.body, &wx, &wy);
    const int px = x - wx - static_cast<int>(static_cast<float>(offX) * kScale);
    const int py = y - wy - static_cast<int>(static_cast<float>(offY) * kScale);
    g_setPlace(s.body, px, py, 0);
    if (!g_bodyLogged) {
        g_bodyLogged = true;
        LogLine("gummi hud: a small gauge's center: its sequence puts it at (%d, %d) scaled, placed at (%d, %d) for (%d, %d) "
            "(the HUD's own center: place offset (%d, %d))",
            wx, wy, px, py, x, y, offX, offY);
    }
}

// The lock-on marks, as their HUD shows them: mark i at the gauge's center, turned (i + 1) * pi / 16.
void PlaceMarks(Small& s, int x, int y, const GummiHudLook& look) {
    for (unsigned i = 0; i < s.markCount; ++i) {
        const std::uintptr_t m = s.marks[i];
        if (i >= look.marks) {
            NoDraw(m, true);
            continue;
        }
        const unsigned bits = static_cast<unsigned>(look.markBits >> (2 * i)) & 3u;
        g_setSeq(m, bits == 1 ? kSeqMarkLocked : bits == 2 ? kSeqMarkFire : kSeqMarkFree);
        g_setPlace(m, x, y, 0);
        g_turn(m, static_cast<float>(i + 1) * kMarkTurn);
        NoDraw(m, false);
    }
}

// Places and fills a small gauge: its center `rank` places left of the big one's.
void Place(Small& s, const GameGauge& big, std::uintptr_t bigBody, unsigned rank, int step,
           const GummiOtherShip& ship, float alpha) {
    const int hp = ship.hp, hpMax = ship.hpMax, icon = ship.icon;
    const int x = big.x - kFirstLeft - static_cast<int>(rank) * step;
    const int y = big.y + kDown;
    float left = static_cast<float>(hp) / static_cast<float>(hpMax);
    if (!(left > 0.0f)) left = 0.0f;
    if (left > 1.0f) left = 1.0f;
    const float empty = 1.0f - left;
    if (s.fresh) {  // shown again: no trail from before
        s.trailEmpty = empty;
        s.fresh = false;
    }
    const int size = static_cast<int>(static_cast<float>(big.size) * kScale);
    PlaceBody(s, bigBody, x, y, ship.look.body);
    g_setSeq(s.ring, left <= kLow ? kSeqRingLow : kSeqRing);
    g_setPlace(s.ring, x, y, 0);
    s.trailGauge.x = s.fillGauge.x = x;
    s.trailGauge.y = s.fillGauge.y = y;
    s.trailGauge.size = s.fillGauge.size = size;
    s.trailGauge.empty = s.trailEmpty * kFullTurn;
    s.fillGauge.empty = empty * kFullTurn;
    g_setPlace(s.trail, x, y, kFillZ);
    g_setPlace(s.fill, x, y, kFillZ);
    s.trailEmpty += (empty - s.trailEmpty) * kEase;
    PlaceMarks(s, x, y, ship.look);
    const bool hasIcon = icon >= kIconFirst && icon <= kIconLast;
    if (hasIcon) {
        g_setSeq(s.icon, icon);
        g_setPlace(s.icon, x, y, 0);
    }
    const std::uintptr_t all[] = {s.body, s.ring, s.trailMask, s.trail, s.fillMask, s.fill, s.icon};
    for (std::uintptr_t p : all) g_setAlpha(p, alpha);
    for (unsigned i = 0; i < s.markCount; ++i) g_setAlpha(s.marks[i], alpha);
    NoDraw(s.body, false);
    NoDraw(s.ring, false);
    NoDraw(s.trail, false);
    NoDraw(s.fill, false);
    NoDraw(s.icon, !hasIcon);
    s.shown = true;
}

// After the HUD's own step: ours follow it.
void AfterStep(std::uintptr_t hud) {
    const std::int32_t state = Read<std::int32_t>(hud + kHudState);
    if (state == kFading) {
        if (g_faded) return;
        g_faded = true;  // as the HUD fades its own (once): ours with them
        for (Small& s : g_small) {
            if (!s.made) continue;
            const std::uintptr_t shown[] = {s.body, s.ring, s.trail, s.fill, s.icon};
            for (std::uintptr_t p : shown) g_fadeOut(p, kFadeFrames);
            for (unsigned i = 0; i < s.markCount; ++i) g_fadeOut(s.marks[i], kFadeFrames);
        }
        return;
    }
    if (state != kRunning) return;
    if (g_faded) {  // the HUD shows again (it makes its sprites anew): ours start over too
        g_faded = false;
        DeleteAll();
        g_tries = 0;
    }
    if (!Read<std::uintptr_t>(hud + kHudRing)) return;  // its own sprites aren't there
    const GameGauge big = *reinterpret_cast<const GameGauge*>(hud + kHudFill);
    const std::uintptr_t bigBody = Read<std::uintptr_t>(hud + kHudBody);
    const float alpha = Read<float>(hud + kHudAlpha);
    const std::uintptr_t layouts = Read<std::uintptr_t>(GameBase() + kLayouts);
    unsigned shownOthers = 0;  // how many gauges will stand left of the big one, to pick the spacing
    for (unsigned id = 0; id < kMaxPlayers; ++id) {
        GummiOtherShip probe;
        if (GummiFlyOther(id, &probe) && probe.hpMax > 0) ++shownOthers;
    }
    const int step = shownOthers > kRoomyOthers + 1 ? kStepFive : shownOthers > kRoomyOthers ? kStepFour : kStep;
    unsigned rank = 0;
    for (unsigned id = 0; id < kMaxPlayers; ++id) {
        Small& s = g_small[id];
        GummiOtherShip ship;
        if (!GummiFlyOther(id, &ship) || ship.hpMax <= 0) {
            if (s.shown) Hide(s);
            continue;
        }
        if (!s.made) {
            if (g_tries >= kMakeTries) continue;
            if (!Make(s, big, ship.look.marks)) {
                if (++g_tries == 1) LogLine("gummi hud: player %u's HP gauge could not be made (the game gave no sprite)", id);
                continue;
            }
            ++g_madeCount;
        } else if (ship.look.marks > s.markCount && layouts) {
            MakeMarks(s, layouts, ship.look.marks);  // their HUD shows more marks now (a ship is made after its HUD)
        }
        if (!s.shown) {
            s.fresh = true;
            if (++s.shows <= 3)
                LogLine("gummi hud: player %u's ship HP shown next to ours (%d / %d, %u lock-on marks)", id, ship.hp,
                    ship.hpMax, static_cast<unsigned>(ship.look.marks));
        }
        Place(s, big, bigBody, rank++, step, ship, alpha);
    }
}

void __fastcall HookHudStep(void* hud) {
    g_realHudStep(hud);
    if (!g_on || g_broken) return;
    __try {
        AfterStep(reinterpret_cast<std::uintptr_t>(hud));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_broken = true;  // nothing more is drawn; what was made still goes with the HUD's delete
        LogLine("gummi hud: exception while drawing the other players' HP: the small gauges stop");
    }
}

void __fastcall HookHudDelete(void* hud) {
    if (g_on) {
        __try {
            DeleteAll();
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            for (Small& s : g_small) s = Small{};
            g_broken = true;
            LogLine("gummi hud: exception while deleting the other players' HP gauges");
        }
        g_faded = false;
        g_tries = 0;
    }
    g_realHudDelete(hud);
}

struct Known {
    std::uintptr_t rva;
    const std::uint8_t* bytes;
    std::size_t size;
};

}  // namespace

void GummiHudInit() {
    const std::uintptr_t base = GameBase();
    const Known calls[] = {
        {kMake, kMakeBytes, sizeof(kMakeBytes)},           {kGummiAlloc, kAllocBytes, sizeof(kAllocBytes)},
        {kBare, kBareBytes, sizeof(kBareBytes)},           {kSetDraw, kSetDrawBytes, sizeof(kSetDrawBytes)},
        {kSetSeq, kSetSeqBytes, sizeof(kSetSeqBytes)},     {kSetPlace, kSetPlaceBytes, sizeof(kSetPlaceBytes)},
        {kSetAlpha, kSetAlphaBytes, sizeof(kSetAlphaBytes)}, {kZTest, kZTestBytes, sizeof(kZTestBytes)},
        {kSetScale, kSetScaleBytes, sizeof(kSetScaleBytes)}, {kFadeOut, kFadeOutBytes, sizeof(kFadeOutBytes)},
        {kMaskDraw, kMaskDrawBytes, sizeof(kMaskDrawBytes)}, {kWhere, kWhereBytes, sizeof(kWhereBytes)},
        {kTurn, kTurnBytes, sizeof(kTurnBytes)},
    };
    bool same = base != 0;
    for (const Known& k : calls)
        if (same && !kh2coop::ExeCodeIs(k.rva, k.bytes, k.size)) {
            same = false;
            LogLine("gummi hud: the game's code at exe+0x%llX differs", static_cast<unsigned long long>(k.rva));
        }
    if (same) {
        g_make = reinterpret_cast<PFN_Make>(base + kMake);
        g_alloc = reinterpret_cast<PFN_Alloc>(base + kGummiAlloc);
        g_bare = reinterpret_cast<PFN_Sprite>(base + kBare);
        g_zTest = reinterpret_cast<PFN_Sprite>(base + kZTest);
        g_setDraw = reinterpret_cast<PFN_SetDraw>(base + kSetDraw);
        g_setSeq = reinterpret_cast<PFN_SetSeq>(base + kSetSeq);
        g_setPlace = reinterpret_cast<PFN_SetPlace>(base + kSetPlace);
        g_setAlpha = reinterpret_cast<PFN_SetFloat>(base + kSetAlpha);
        g_fadeOut = reinterpret_cast<PFN_SetFloat>(base + kFadeOut);
        g_setScale = reinterpret_cast<PFN_SetScale>(base + kSetScale);
        g_where = reinterpret_cast<PFN_Where>(base + kWhere);
        g_turn = reinterpret_cast<PFN_SetFloat>(base + kTurn);
    }
    // The delete first: if the step can't be hooked, nothing is ever made and the delete just passes through.
    const bool hooked =
        same &&
        InstallHookAlways(kHudDelete, kHudDeleteBytes, sizeof(kHudDeleteBytes), reinterpret_cast<void*>(HookHudDelete),
                           reinterpret_cast<void**>(&g_realHudDelete), "Gummi HP HUD delete") &&
        InstallHookAlways(kHudStep, kHudStepBytes, sizeof(kHudStepBytes), reinterpret_cast<void*>(HookHudStep),
                           reinterpret_cast<void**>(&g_realHudStep), "Gummi HP HUD step");
    g_on = hooked;
    LogLine("gummi hud: %s", g_on ? "on: in a Gummi mission the other players' ship HP shows in small gauges next to ours"
                              : "OFF: the HP HUD's code differs (other game build?)");
}

GummiHudLook GummiHudOwnLook() {
    GummiHudLook look;
    __try {
        const std::uintptr_t base = GameBase();
        if (!base) return look;
        const std::uintptr_t hud = base + kHud;
        const std::int32_t state = Read<std::int32_t>(hud + kHudState);
        if (state != kRunning && state != kFading) return look;  // its sprites aren't made yet
        const std::uintptr_t body = Read<std::uintptr_t>(hud + kHudBody);
        if (body) {
            const std::int32_t seq = Read<std::int32_t>(body + kSpriteSeq);
            if (seq >= kSeqBodyHitFirst && seq <= kSeqBody) look.body = static_cast<std::uint8_t>(seq);
        }
        for (unsigned i = 0; i < kMaxMarks; ++i) {
            const std::uintptr_t m = Read<std::uintptr_t>(hud + kHudMarks + 8 * i);
            if (!m) break;
            const std::int32_t seq = Read<std::int32_t>(m + kSpriteSeq);
            const std::uint64_t bits = seq == kSeqMarkLocked ? 1u : seq == kSeqMarkFire ? 2u : 0u;
            look.markBits |= bits << (2 * i);
            look.marks = static_cast<std::uint8_t>(i + 1);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return GummiHudLook{};
    }
    return look;
}

int GummiHudIcon() {
    __try {
        const std::uintptr_t base = GameBase();
        if (!base) return 0;
        const std::uintptr_t icon = Read<std::uintptr_t>(base + kHud + kHudIcon);
        if (!icon) return 0;
        const std::int32_t seq = Read<std::int32_t>(icon + kSpriteSeq);
        return seq >= kIconFirst && seq <= kIconLast ? seq : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

}  // namespace kh2coop
