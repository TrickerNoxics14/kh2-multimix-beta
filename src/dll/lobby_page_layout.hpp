#pragma once
// What the ONLINE pages look like (the party's lobby and the pages before it): which pieces of the game's main menu go
// where, and their texts. In the 2D space: 512 x 416, x from -85 to 597 on a 16:9 screen. No game calls:
// tools/lobby_page_preview.cpp draws them from the menu's file, lobby_page.cpp puts them on the title screen.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "menu_drawing.hpp"

namespace kh2coop::lobby_page {

constexpr int kPlayers = 6;

struct Player {
    std::string name, state;           // no state: the name alone
    std::uint32_t color = 0x80FFFFFF;  // A B G R, 0xFF a channel = full (their text color, name_tags.cpp)
    bool ready = false, host = false;
    bool open = false;                 // a free place: nobody on the pillar, a light over it
};
struct Button {
    std::string text;
    bool dim = false;  // shown, does nothing now
};
// Whose eyes look out of a card: a field of the save menu's second picture (its LOAD page has them on the files).
struct Eyes {
    int column = -1, row = 0;  // no column: none
};
constexpr Eyes kNoEyes = {}, kRoxasEyes = {0, 0}, kSoraEyes = {0, 1}, kRikuEyes = {1, 3};
struct Card {  // a choice with a second line, like a file of the LOAD page
    std::string title, under;
    Eyes eyes;
    bool dim = false, crown = false;  // crown: before the second line
};
struct Row {  // a line of a long list
    std::string name, count;  // the count at its right end
    bool dim = false;
};
struct Setting {  // a line of the table: its choices side by side as on the game's Config, or one text
    std::string label;
    std::vector<std::string> options;
    int chosen = 0;
    std::string value;                 // no options: this text, on no field
    std::uint32_t color = 0;           // the label's; 0: the menu's
    bool dim = false, crown = false;   // dim: shown, can't be changed now; crown: before the value
};
struct Hint {
    std::string button, text;  // "[Back]" (button_signs.hpp) and what it does
};
struct Page {
    std::string tab = "Party";
    std::vector<Player> players;  // by player number, only who is here
    std::vector<int> numbers;     // their player numbers, 0 = Player 1
    std::vector<Button> buttons;
    std::vector<Card> cards;      // instead of the buttons
    std::vector<Row> list;        // instead of the buttons: as many as there are, kRowsShown at a time
    std::vector<Setting> settings;  // the table beside the buttons, instead of the players
    int cursor = 0;
    int row = -1;                 // the hand is on this line of the table; -1: on the buttons
    bool inGame = false;          // in the pause menu, whose own frame, place name, munny and time stand around it
    std::string line, code;       // the line in the head; the party's code, empty: none
    std::string codeName = "Party Code";  // what stands over it
    std::vector<std::string> notice, help;  // up to four lines together: something to know first, then the choice's help
    std::vector<Hint> hints;      // under two lines
};

struct Text {
    std::string text;
    float x = 0, top = 0;         // top: of the capitals
    int size = 18;
    std::uint32_t color = 0x80FFFFFF;
    int align = 0;                // 0 from x on, 1 ends at x, 2 centred on x
    float room = 0;               // no wider than this; 0: as it is
};
struct FigureAt {
    int player = 0;               // its place in Page::players
    float x = 0, foot = 0, high = 0;  // its middle, its pillar's top, how high Sora would stand there
    float shown = 1;
};
struct Look {
    menu2d::Drawing pieces;       // of the main menu's picture
    menu2d::Drawing eyes;         // of the save menu's second one, over them: on the cards
    menu2d::Drawing pillars;        // of our own picture, over them
    std::vector<FigureAt> figures;  // the players' characters, over the pillars
    menu2d::Drawing plates;       // of the main menu's again, over the characters
    menu2d::Drawing extras;       // of the save menu's, over it all: the heading's letters, the host's crown
    std::vector<Text> texts;
    bool whole = true;            // every piece was in the menu's file
};

// How far a page is on its way, as the game's own menu does it (menu/<language>/camp.2ld): the frame
// slides in from its corners and the stripes from the left in kFrameFrames; what the page holds comes with a fade from
// kSlide units further out, the left side from the left and the right side from the right, in kComeFrames. It leaves in
// kLeaveFrames, fading where it stands, and the hand goes first. From one page to the next the frame stays.
constexpr float kFrameFrames = 15, kComeFrames = 16, kLeaveFrames = 7, kSlide = 50, kTabLeaves = 20;
struct Way {
    float frame = 1, content = 1;  // 0 away, 1 there: linear in time
    bool leaving = false;          // the content
    float off = 0;                 // how much of kSlide was left when it began to leave
};
inline float Eased(float t) { return (1 - std::cos(3.14159265f * std::clamp(t, 0.0f, 1.0f))) / 2; }

constexpr std::uint32_t kWhite = 0x80F0F0F0, kGrey = 0x80D4CECE, kDim = 0x80807878, kCyan = 0x80FABE20, kGreen = 0x8048E03C,
                        kOrange = 0x801F83FF, kCodeBlue = 0x80FF8458, kCardBlue = 0x80FFBE78;

// The menu's pieces: animation groups of the second layout of menu/<language>/camp.2ld.
constexpr unsigned kPanel = 233, kStripes = 13, kFrame = 40, kLightBar = 30, kTab = 76, kHeadLine = 111, kSpark = 28, kGlove = 73, kLabel = 283;
constexpr menu2d::Cut kDot = {2, 2, 2, 2}, kLightCut = {153, 190, 180, 217};

// Our own pictures (tools/make_lobby_figures.py): the round pillar, seen from slightly above, so that the middle of its top is
// on row kPillarTop and below row kPillarCap it only goes on; and the characters, each on a field of
// kFigureField x kFigureField with the floor's line on row kFigureFoot, drawn so large that Sora is kFigureHigh rows high.
constexpr int kPillarField = 128, kPillarEdge = 6, kPillarTop = 20, kPillarCap = 72, kPillarRows = 256;
constexpr float kPillarWide = 0.285f;  // of Sora's height: room for two shoes side by side
constexpr float kFigureField = 256, kFigureFoot = 224, kFigureHigh = 212;
constexpr float kNarrow = 12.0f / 13.0f;  // a unit is wider than high: a picture keeps its shape this much narrower

// A text's colour for a piece, so much of it. (The menu's pieces are half grey, so 0xFF a channel is full light.)
constexpr std::uint32_t Tint(std::uint32_t color, unsigned percent) {
    std::uint32_t out = 0x80000000u;
    for (int s = 0; s < 24; s += 8) out |= ((color >> s & 0xFF) * percent / 100) << s;
    return out;
}

// The heading's slanted letters, out of the save menu's words (SAVE, LOAD, MUNNY, TIME): each in strips that follow its
// slant, because its neighbours in the picture lean into its box. u0, u1, v0, v1 in texels.
struct Strip {
    std::uint8_t u0, u1, v0, v1;
};
struct Letter {
    int foot, bottom, high, wide;  // its lower left corner, its height and its foot's width
    Strip strips[7];
};
constexpr Letter kO = {20, 85, 13, 17, {{24, 39, 72, 74}, {23, 39, 74, 76}, {22, 39, 76, 78}, {22, 38, 78, 80}, {21, 38, 80, 82}, {20, 37, 82, 84}, {20, 36, 84, 85}}};
constexpr Letter kN = {139, 228, 10, 11, {{142, 151, 218, 220}, {141, 151, 220, 222}, {140, 150, 222, 224}, {139, 149, 224, 226}, {139, 149, 226, 228}}};
constexpr Letter kL = {2, 85, 13, 17, {{7, 14, 72, 74}, {6, 13, 74, 76}, {5, 12, 76, 78}, {4, 12, 78, 80}, {4, 11, 80, 82}, {3, 19, 82, 84}, {2, 19, 84, 85}}};
constexpr Letter kI = {126, 240, 10, 5, {{129, 134, 230, 232}, {128, 133, 232, 234}, {127, 132, 234, 236}, {126, 131, 236, 238}, {126, 130, 238, 240}}};
constexpr Letter kE = {54, 68, 13, 17, {{58, 74, 55, 57}, {57, 74, 57, 59}, {56, 70, 59, 61}, {56, 70, 61, 63}, {55, 62, 63, 65}, {54, 71, 65, 67}, {54, 70, 67, 68}}};
constexpr menu2d::Cut kCrown = {42, 90, 74, 115};

// Colours of a card, from its top to its foot (full light, on the menu's half grey dot).
struct Blue {
    float r, g, b;
};
constexpr std::uint32_t Mix(const Blue& a, const Blue& b, float at, unsigned alpha) {
    const auto one = [at](float x, float y) { return static_cast<std::uint32_t>(x + (y - x) * at + 0.5f); };
    return alpha << 24 | one(a.b, b.b) << 16 | one(a.g, b.g) << 8 | one(a.r, b.r);
}

// The cards of a page, one over another: the LOAD page's files in the main menu's blue. Five fit; a longer list moves
// under the cursor, and the menus' own arrows say that there is more.
constexpr int kCardsShown = 5;
constexpr float kCardLeft = -44.1f, kCardWide = 221.2f, kCardTop = 76.3f, kCardStep = 48.9f, kCardHigh = 45.5f;
inline int FirstCard(int cards, int cursor) { return std::clamp(cursor - kCardsShown / 2, 0, std::max(0, cards - kCardsShown)); }


// A long list: the same fields, one line high.
constexpr int kRowsShown = 9;
constexpr float kRowStep = 27.2f, kRowHigh = 24.4f;
inline int FirstRow(int rows, int cursor) { return std::clamp(cursor - kRowsShown / 2, 0, std::max(0, rows - kRowsShown)); }

inline void CardField(menu2d::Drawing& d, float x, float y, bool on, bool dim, float high = kCardHigh) {
    using namespace menu2d;
    constexpr Cut round = {39, 203, 52, 216};  // a quarter of a disc, its left top one
    constexpr float rx = 7.8f, ry = 8.5f;
    const Blue top = on ? Blue{8, 14, 74} : Blue{2, 3, 22}, foot = on ? Blue{20, 44, 196} : Blue{8, 12, 84};
    const unsigned alpha = dim ? 0x46 : 0x7B;
    const auto at = [&](float down) {
        const float t = down / high;
        return Mix(top, foot, t * (0.55f + 0.45f * t), alpha);  // slowly at first
    };
    const float right = x + kCardWide, low = y + high;
    const std::uint32_t c0 = at(0), c1 = at(ry), c2 = at(high / 2), c3 = at(high - ry), c4 = at(high);
    d.Quad(round, {x, y, x + rx, y + ry}, Down(c0, c1));
    d.Quad(kDot, {x + rx, y, right - rx, y + ry}, Down(c0, c1));
    d.Quad(round, {right, y, right - rx, y + ry}, Down(c0, c1));
    d.Quad(kDot, {x, y + ry, right, y + high / 2}, Down(c1, c2));
    d.Quad(kDot, {x, y + high / 2, right, low - ry}, Down(c2, c3));
    d.Quad(round, {x, low, x + rx, low - ry}, Down(c4, c3));
    d.Quad(kDot, {x + rx, low - ry, right - rx, low}, Down(c3, c4));
    d.Quad(round, {right, low, right - rx, low - ry}, Down(c4, c3));
}
// The glass edge around it, with its shade: the menus' own round one, its corners as they are and the rest drawn out.
inline void CardEdge(menu2d::Drawing& d, float x, float y, bool dim, float high = kCardHigh) {
    constexpr float tx = 1.067f, ty = 1.156f;  // a texel
    constexpr int u[4] = {4, 16, 27, 40}, v[4] = {218, 230, 241, 254};
    const float left = x - tx, right = x + kCardWide + 6 * tx, top = y - ty, low = y + high + 6 * ty;
    const float across[4] = {left, left + 12 * tx, right - 13 * tx, right}, down[4] = {top, top + 12 * ty, low - 13 * ty, low};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            if (r != 1 || c != 1)
                d.Quad({u[c], v[r], u[c + 1], v[r + 1]}, {across[c], down[r], across[c + 1], down[r + 1]}, menu2d::All(dim ? 0x3A808080u : 0x80808080u));
}
// The eyes, out of the dark on the left; the card's round right corners cut them.
inline void CardEyes(menu2d::Drawing& d, float x, float y, const Eyes& eyes, bool on) {
    using namespace menu2d;
    if (eyes.column < 0) return;
    constexpr float tx = 0.6985f, ty = 0.757f;
    constexpr int dark = 30, lit = 140, corner = 232, end = 238, rows = 58;  // of a field of 256 x 64
    const int u = eyes.column * 256, v = eyes.row * 64;
    const std::uint32_t c = on ? 0x5F7D5A55u : 0x4B5F3B37u;
    const auto part = [&](int from, int to, int in, const Corners& k) {
        const float right = x + kCardWide - tx * static_cast<float>(end - to), y0 = y + 0.8f;
        d.Quad({u + from, v + in, u + to, v + rows - in}, {right - tx * static_cast<float>(to - from), y0 + ty * static_cast<float>(in), right, y0 + ty * static_cast<float>(rows - in)}, k);
    };
    part(dark, lit, 0, Across(Alpha(c, 0), c));
    part(lit, corner, 0, All(c));
    for (int i = corner; i < end; ++i) part(i, i + 1, i - corner + 1, All(c));
}

// More cards above or below. The menu has both arrows on one glass plate, cut apart by a slanting gap: the glass stays out.
inline void CardArrow(menu2d::Drawing& d, float x, float y, bool up) {
    constexpr float tx = 0.93f, ty = 1.05f;  // a texel
    constexpr int left = 72, right = 85, slant = 76, steps = 6;
    const auto part = [&](int from, int to, int down) {
        const int top = up ? 131 : 154 + down, low = up ? 144 + down : 173, first = up ? 131 : 154;
        const float at = x + tx * static_cast<float>(from - left);
        d.Quad({from, top, to, low}, {at, y + ty * static_cast<float>(top - first), at + tx * static_cast<float>(to - from), y + ty * static_cast<float>(low - first)}, menu2d::All(0x80808080u));
    };
    part(left, slant, 0);
    for (int i = 0; i < steps; ++i) part(slant + i, slant + i + 1, i);
    part(slant + steps, right, steps);
}

// The table of settings: the game's Config, with as many choices in a line as there are. The looks of a field (exe+0x5BC320): lit, dark and the red frame of the one under the hand; its body is kFieldWide units wide there.
constexpr unsigned kFieldLit = 258, kFieldDark = 257, kFieldFrame = 256, kNamePlate = 279;
constexpr float kFieldLeft = 12, kFieldWide = 104, kFrameLeft = -10, kFrameWide = 108, kPanelFrom = 12, kPanelOwn = 488;
constexpr int kLinesShown = 8;
constexpr float kPanelLeft = 138, kPanelWide = 452, kLabelLeft = 146, kLabelRight = 283, kChoicesLeft = 283, kChoicesRight = 583, kLineTop = 86, kLineStep = 25.6f;
constexpr float kNameEnds = 12, kLineText = 3.5f;  // the plate's tip, from its place; from a line's place to the top of its capitals
inline int FirstLine(int lines, int row) { return std::clamp(row - kLinesShown + 1, 0, std::max(0, lines - kLinesShown)); }

// "ONLINE" in the menus' heading letters, centred on x.
inline void Heading(menu2d::Drawing& d, float x, float top, float high) {
    constexpr const Letter* word[6] = {&kO, &kN, &kL, &kI, &kN, &kE};
    const auto across = [&](const Letter& l) { return high / static_cast<float>(l.high) * 12.0f / 13.0f; };  // a unit is wider than high
    float wide = 0;
    for (const Letter* l : word) wide += static_cast<float>(l->wide) * across(*l);
    for (const bool shade : {true, false}) {
        float at = x - wide / 2 - high * 0.17f + (shade ? 1.4f : 0.0f);
        for (const Letter* l : word) {
            const float sy = high / static_cast<float>(l->high), sx = across(*l), foot = top + high + (shade ? 1.6f : 0.0f);
            for (const Strip& s : l->strips) {
                if (s.v1 == 0) break;
                d.Quad({s.u0, s.v0, s.u1, s.v1},
                    {at + static_cast<float>(s.u0 - l->foot) * sx, foot - static_cast<float>(l->bottom - s.v0) * sy,
                        at + static_cast<float>(s.u1 - l->foot) * sx, foot - static_cast<float>(l->bottom - s.v1) * sy},
                    menu2d::All(shade ? 0x80000000u : kWhite));
            }
            at += static_cast<float>(l->wide) * sx;
        }
    }
}

// About how wide a text is in the menu's font.
inline float Wide(const std::string& text, int size) {
    float w = 0;
    for (const char c : text) w += c == 'i' || c == 'l' || c == '!' || c == '.' ? 0.16f : c == 'm' || c == 'w' || c == 'W' ? 0.62f : c == 'I' || c == ' ' ? 0.32f : c >= 'a' && c <= 'z' ? 0.40f : 0.47f;
    return w * static_cast<float>(size) * kNarrow;
}

// The players' places, as on the game's box art: everyone on a pillar of their own, the host sitting on a wider one in the
// middle and in front, the others standing beside them left and right by turns, each pair higher and further away. Always as
// if there were three, so that nobody moves until a fourth comes. All in units.
struct Stand {
    float x = 0, top = 0, high = 0;  // the middle of the pillar's top, how high Sora would stand on it
};
struct Stage {
    Stand at[kPlayers];
    float wide = 0;  // of one place
};
inline Stage StageFor(std::size_t players, bool cards) {
    // what the choices leave free
    const float left = cards ? 176.8f : 142.2f, right = !cards ? 588.8f : players > 3 ? 592.0f : 569.8f;
    struct Heights {
        float top, high;
    };
    constexpr Heights heights[4][kPlayers] = {
        {{184.0f, 198}, {230.5f, 153}, {219.0f, 143}},
        {{184.0f, 186}, {236.0f, 150}, {236.0f, 150}, {216.0f, 139}},
        {{187.0f, 176}, {238.0f, 144}, {238.0f, 144}, {218.0f, 134}, {218.0f, 134}},
        {{190.0f, 168}, {240.0f, 138}, {240.0f, 138}, {222.0f, 130}, {222.0f, 130}, {206.0f, 122}},
    };
    const int n = players < 3 ? 3 : players > kPlayers ? kPlayers : static_cast<int>(players), host = n / 2;
    const float step = std::min(136.0f, (right - left) / static_cast<float>(n));
    Stage s;
    for (int i = 0; i < n; ++i) {
        const int slot = i % 2 ? host - (i + 1) / 2 : host + i / 2;
        const Heights& h = heights[n - 3][i];
        s.at[i] = {(left + right) / 2 + (static_cast<float>(slot) - static_cast<float>(n - 1) / 2) * step, h.top, h.high};
    }
    s.wide = std::min(step - 2.1f, 117.3f);
    return s;
}

// The pillar of a place, down to the frame. A free one is only faintly there, under a light in that player's colour.
inline void Pillar(Look& look, const Stand& at, bool open, std::uint32_t color) {
    using namespace menu2d;
    const float half = at.high * kPillarWide * kNarrow / 2, edge = half * kPillarField / (kPillarField - 2 * kPillarEdge);
    const float row = 2 * edge / kPillarField / kNarrow, top = at.top - kPillarTop * row, cap = top + kPillarCap * row;
    if (open) look.pieces.Quad(kLightCut, {at.x - 76, at.top - 112, at.x + 76, at.top + 112}, All(Tint(color, 42)), true);
    const std::uint32_t light = open ? Tint(color, 25) + 0x00383838u : 0x80808080u;
    look.pillars.Quad({0, 0, kPillarField, kPillarCap}, {at.x - edge, top, at.x + edge, cap}, All(light));
    look.pillars.Quad({0, kPillarCap, kPillarField, kPillarRows}, {at.x - edge, cap, at.x + edge, 323.6f}, All(light));
}

// The main menu with the party in it: the choices on the left, everyone's character on the right, each on a pillar with their
// name and state in front of it, underlined in their colour.
inline Look Lobby(const menu2d::Pieces& menu, const Page& page, const Way& way = {}) {
    using namespace menu2d;
    Look look;
    Drawing& d = look.pieces;
    const float frame = Eased(way.frame), there = way.leaving ? std::clamp(way.content, 0.0f, 1.0f) : Eased(way.content);
    const float slide = kSlide * (way.leaving ? way.off : 1 - there), hand = way.leaving ? 0 : std::clamp((way.content - 0.75f) * 4, 0.0f, 1.0f);
    const float tab = way.leaving && way.content < 1 ? kTabLeaves * Eased(1 - way.content) + slide : slide;
    struct Mark {
        std::size_t pieces, eyes, pillars, plates, extras, texts;
    };
    const auto mark = [&] { return Mark{look.pieces.Quads(), look.eyes.Quads(), look.pillars.Quads(), look.plates.Quads(), look.extras.Quads(), look.texts.size()}; };
    const auto change = [&](const Mark& m, float dx, float dy, float shown) {  // all that was drawn since
        if (dx == 0 && dy == 0 && shown >= 1) return;
        look.pieces.Change(m.pieces, dx, dy, shown);
        look.eyes.Change(m.eyes, dx, dy, shown);
        look.pillars.Change(m.pillars, dx, dy, shown);
        look.plates.Change(m.plates, dx, dy, shown);
        look.extras.Change(m.extras, dx, dy, shown);
        for (std::size_t i = m.texts; i < look.texts.size(); ++i) {
            look.texts[i].x += dx;
            look.texts[i].top += dy;
            look.texts[i].color = Shown(look.texts[i].color, shown);
        }
    };
    const auto takeFor = [&](Drawing& to, unsigned group, int anim, const Pieces::Put& put) {
        if (!(anim < 0 ? menu.TakeAll(to, group, put) : menu.Take(to, group, static_cast<unsigned>(anim), put))) look.whole = false;
    };
    const auto take = [&](unsigned group, int anim, const Pieces::Put& put) { takeFor(d, group, anim, put); };
    Mark m = mark();
    if (!page.inGame) {
        // the field behind it all: wider than any window
        d.Quad(kDot, {-600, -40, 1112, 456}, Down(0x80160604, 0x8030100A));
        change(m, 0, 0, std::clamp(way.frame, 0.0f, 1.0f));
        m = mark();
        take(kStripes, 0, {});
        change(m, -1024 * (1 - std::clamp(way.frame, 0.0f, 1.0f)), 0, 1);
        m = mark();
        d.Quad(kLightCut, {150, 20, 581, 380}, All(0x80401808), true);
        take(kLightBar, 0, {});  // it swells and shrinks in the game: here its narrowest
        take(kLightBar, 3, {});
        change(m, 0, 0, frame);
        struct From {
            float x, y;
            bool fades;
        };
        constexpr From kFrom[6] = {{80, -80, false}, {-80, -80, false}, {100, 100, false}, {-100, 100, false}, {-156, 0, true}, {-156, 100, true}};
        for (int i = 0; i < 6; ++i) {  // head and foot, the pill, Mickey's mark; its word is MENU
            m = mark();
            take(kFrame, i, {});
            if (i == 4) Heading(look.extras, 56, 12.6f, 15.4f);
            change(m, kFrom[i].x * (1 - frame), kFrom[i].y * (1 - frame), kFrom[i].fades ? frame : 1);
        }
        m = mark();
        take(kHeadLine, -1, {});
        change(m, 336 * (1 - frame), -80 * (1 - frame), frame);
        m = mark();
        look.texts.push_back({page.line, 502, 43.5f, 17, kOrange, 1, 230});
        change(m, 0, 0, there);
    }
    m = mark();
    take(kTab, -1, {});
    look.texts.push_back({page.tab, 35, 45.6f, 17, kWhite, 0, 92});
    take(kSpark, 0, {138, 37});
    change(m, tab, 0, there);

    const float apart = std::min(50.0f, 222.0f / static_cast<float>(std::max<std::size_t>(1, page.buttons.size())));  // down to the box
    for (std::size_t i = 0; i < page.buttons.size(); ++i) {
        const bool on = static_cast<int>(i) == page.cursor && hand > 0;
        const float y = 96 + apart * static_cast<float>(i);
        m = mark();
        take(kTab, 0, {-64, y - 37, on ? 0u : 0x80000000u, 47});
        take(kTab, 1, {-64, y - 37, on ? 0u : 0x80606060u, 47});
        look.texts.push_back({page.buttons[i].text, -28, y + 9, 18, page.buttons[i].dim ? kDim : on ? kWhite : kGrey, 0, 135});
        change(m, -slide, 0, there);
        if (!on || page.row >= 0) continue;  // the hand is in the table
        m = mark();
        take(kGlove, -1, {-32, y + 6, 0, 0, 50, 0.8f, true});  // it points, back and forth, as in the game's menus
        take(kSpark, 0, {116, y + 1});
        change(m, -slide, 0, hand);
    }

    if (!page.settings.empty()) {
        m = mark();
        for (int i = 0; i < 3; ++i) take(kPanel, i, {kPanelLeft - kPanelFrom, 0, 0, kPanelWide - kPanelOwn, 0});
        const int n = static_cast<int>(page.settings.size()), first = FirstLine(n, page.row), last = std::min(n, first + kLinesShown);
        struct Hand {
            float x = 0, y = 0, wide = 0;
            bool on = false;
        } at;
        for (int i = first; i < last; ++i) {
            const Setting& s = page.settings[static_cast<std::size_t>(i)];
            const float y = kLineTop + kLineStep * static_cast<float>(i - first), room = kChoicesRight - kChoicesLeft;
            const bool on = i == page.row;
            take(kNamePlate, 0, {kLabelRight - kNameEnds, y, s.color ? Tint(s.color & 0x00FFFFFFu, 60) : 0u});
            look.texts.push_back({s.label, (kLabelLeft + kLabelRight - kNameEnds) / 2, y + kLineText, 17, kWhite, 2, kLabelRight - kLabelLeft - 26});
            if (s.options.empty()) {
                const float crown = s.crown ? 17.0f : 0;
                if (s.crown) look.extras.Quad(kCrown, {kChoicesLeft + 12, y + 2.5f, kChoicesLeft + 25.5f, y + 14}, All(0x80808080u));
                look.texts.push_back({s.value, kChoicesLeft + 12 + crown, y + kLineText, 18, s.dim ? kDim : kWhite, 0, room - 12 - crown});
                if (on) at = {kChoicesLeft + 2, y, room - 4, true};
                continue;
            }
            const float step = room / static_cast<float>(s.options.size()), wide = step - 4;
            for (std::size_t k = 0; k < s.options.size(); ++k) {
                const float x = kChoicesLeft + 2 + step * static_cast<float>(k);
                const bool chosen = static_cast<int>(k) == s.chosen;
                take(chosen ? kFieldLit : kFieldDark, -1, {x - kFieldLeft, y, 0, wide - kFieldWide});
                look.texts.push_back({s.options[k], x + wide / 2, y + kLineText, 18, chosen ? (s.dim ? kGrey : kWhite) : kDim, 2, wide - 8});
                if (chosen && on) at = {x, y, wide, true};
            }
        }
        const float low = kLineTop + kLineStep * (kLinesShown - 1);
        if (first > 0) CardArrow(look.plates, kPanelLeft + kPanelWide - 10, kLineTop - 8, true);
        if (last < n) CardArrow(look.plates, kPanelLeft + kPanelWide - 10, low - 8, false);
        change(m, slide, 0, there);
        if (at.on && hand > 0) {
            m = mark();
            takeFor(look.plates, kFieldFrame, -1, {at.x - 2 - kFrameLeft, at.y, 0, at.wide + 4 - kFrameWide});
            takeFor(look.plates, kSpark, 0, {at.x + at.wide - 9, at.y + 7});
            takeFor(look.plates, kGlove, -1, {at.x + 12, at.y + 3, 0, 0, 50, 0.8f, true});
            change(m, slide, 0, hand);
        }
    }

    const bool cards = !page.cards.empty();
    if (cards) {
        const int n = static_cast<int>(page.cards.size()), first = FirstCard(n, page.cursor), last = std::min(n, first + kCardsShown);
        for (int i = first; i < last; ++i) {
            const Card& card = page.cards[static_cast<std::size_t>(i)];
            const bool on = i == page.cursor && hand > 0;
            m = mark();
            const float y = kCardTop + kCardStep * static_cast<float>(i - first), text = kCardLeft + 18.5f;
            CardField(d, kCardLeft, y, on, card.dim);
            CardEyes(look.eyes, kCardLeft, y, card.eyes, on);
            CardEdge(look.plates, kCardLeft, y, card.dim);
            look.texts.push_back({card.title, text, y + 9.2f, 20, card.dim ? kDim : on ? kWhite : kGrey, 0, kCardWide - 32});
            const float in = card.crown ? 17.8f : 0;
            if (card.crown) look.extras.Quad(kCrown, {text, y + 27.6f, text + 13.5f, y + 39.2f}, All(0x80808080u));
            look.texts.push_back({card.under, text + in, y + 28.5f, 15, card.dim ? kDim : kCardBlue, 0, kCardWide - 32 - in});
            change(m, -slide, 0, there);
            if (!on) continue;
            m = mark();
            takeFor(look.plates, kGlove, -1, {-32, y + 14.5f, 0, 0, 50, 0.8f, true});
            takeFor(look.plates, kSpark, 0, {kCardLeft + kCardWide - 14, y + 1});
            change(m, -slide, 0, hand);
        }
        m = mark();
        const float low = kCardTop + kCardStep * (kCardsShown - 1) + kCardHigh;
        if (first > 0) CardArrow(look.plates, -67, kCardTop + 2, true);
        if (last < n) CardArrow(look.plates, -67, low - 22, false);
        change(m, -slide, 0, there);
    }

    if (!page.list.empty()) {
        const int n = static_cast<int>(page.list.size()), first = FirstRow(n, page.cursor), last = std::min(n, first + kRowsShown);
        for (int i = first; i < last; ++i) {
            const Row& row = page.list[static_cast<std::size_t>(i)];
            const bool on = i == page.cursor && hand > 0;
            m = mark();
            const float y = kCardTop + kRowStep * static_cast<float>(i - first), end = kCardLeft + kCardWide - 13;
            CardField(d, kCardLeft, y, on, row.dim, kRowHigh);
            CardEdge(look.plates, kCardLeft, y, row.dim, kRowHigh);
            look.texts.push_back({row.name, kCardLeft + 18.5f, y + 7, 18, row.dim ? kDim : on ? kWhite : kGrey, 0, kCardWide - (row.count.empty() ? 32 : 78)});
            if (!row.count.empty()) look.texts.push_back({row.count, end, y + 7.6f, 16, row.dim ? kDim : kCardBlue, 1, 40});
            change(m, -slide, 0, there);
            if (!on) continue;
            m = mark();
            takeFor(look.plates, kGlove, -1, {-32, y + 4, 0, 0, 50, 0.8f, true});
            takeFor(look.plates, kSpark, 0, {kCardLeft + kCardWide - 14, y + 1});
            change(m, -slide, 0, hand);
        }
        m = mark();
        const float low = kCardTop + kRowStep * (kRowsShown - 1) + kRowHigh;
        if (first > 0) CardArrow(look.plates, -67, kCardTop + 2, true);
        if (last < n) CardArrow(look.plates, -67, low - 22, false);
        change(m, -slide, 0, there);
    }

    const std::size_t here = std::min<std::size_t>(page.players.size(), kPlayers);
    const Stage stage = StageFor(here, cards || !page.list.empty());
    const bool large = here <= 3, tight = here > 4;  // tight: the number goes down to the state, so the name has the line alone
    const float k = large ? 1.0f : 0.8f;             // the number's label
    const int nameSize = large ? 18 : 15, stateSize = large ? 17 : 15;
    const float half = stage.wide / 2, top = large ? 281.9f : 283.0f, line = top + (large ? 16.2f : 13.9f), under = top + (large ? 22.0f : 20.0f);
    m = mark();
    for (std::size_t i = 0; i < here; ++i) {
        const Player& p = page.players[i];
        const std::uint32_t c = p.color & 0x00FFFFFFu;
        const Stand& at = stage.at[i];
        const float x = at.x;
        Pillar(look, at, p.open, c);
        if (!p.open) look.figures.push_back({static_cast<int>(i), x + slide, at.top, at.high, there});

        // the plate: over the pillars
        constexpr std::uint32_t black = 0x71000000u;
        const bool alone = p.state.empty() && !tight;  // the name's line is all there is
        const float up = top - 2.3f, down = up + (alone ? 19.3f : large ? 39.3f : 37.0f), in = half * 0.68f;
        look.plates.Quad(kDot, {x - half, up, x - in, down}, Across(0, black));
        look.plates.Quad(kDot, {x - in, up, x + in, down}, All(black));
        look.plates.Quad(kDot, {x + in, up, x + half, down}, Across(black, 0));
        look.plates.Quad(kDot, {x - half, line, x - in, line + 1.4f}, Across(Tint(c, 100) & 0x00FFFFFFu, Tint(c, 100)));
        look.plates.Quad(kDot, {x - in, line, x + in, line + 1.4f}, All(Tint(c, 100)));
        look.plates.Quad(kDot, {x + in, line, x + half, line + 1.4f}, Across(Tint(c, 100), Tint(c, 100) & 0x00FFFFFFu));

        const std::string number = std::to_string(i < page.numbers.size() ? page.numbers[i] + 1 : static_cast<int>(i) + 1) + "P";
        const auto label = [&](float from, float height) {
            look.texts.push_back({number, from + 11.5f * k, height - 0.2f, large ? 14 : 11, kWhite, 2});
            if (!menu.Take(look.plates, kLabel, 0, {from + 55 * k, height + 1.2f * k, Tint(c, 60), -46, 50, 0.59f * k})) look.whole = false;
        };
        const float beside = 34 * k;  // the label and the room after it
        float from = x;               // where the state's line starts, with what stands before it
        const float crown = large ? 14.2f : 12.1f, room = stage.wide - 4 - (tight ? beside : 0);
        std::string state = p.state;
        if (p.host && state == "Host" && Wide(state, stateSize) + crown + 3.5f > room) state.clear();  // the crown says it too
        const float stateWide = Wide(state, stateSize) + (p.host ? crown + 3.5f : 0);
        if (tight) {
            look.texts.push_back({p.name, x, top, nameSize, kWhite, 2, stage.wide - 4});
            from = x - (std::min(stateWide, room) + beside) / 2;
            label(from, under);
            from += beside;
        } else {
            const float space = stage.wide - beside - 5, start = x - (std::min(Wide(p.name, nameSize), space) + beside) / 2;
            label(start, top);
            look.texts.push_back({p.name, start + beside, top, nameSize, kWhite, 0, space});
            from = x - std::min(stateWide, room) / 2;
        }
        if (alone) continue;
        if (p.host) {
            look.extras.Quad(kCrown, {from, under - 1.5f, from + crown, under - 1.5f + crown * 0.87f}, All(0x80808080u));
            from += crown + 3.5f;
        }
        look.texts.push_back({state, from, under, stateSize, p.ready ? kGreen : kWhite, 0, x + half - 2 - from});
    }
    change(m, slide, 0, there);

    m = mark();
    if (!page.code.empty()) {
        look.texts.push_back({page.codeName, 18, 337, 16, kCodeBlue, 2});
        look.texts.push_back({page.code, 18, 357, 25, kCyan, 2});
    }
    float y = 338;
    for (const auto* lines : {&page.notice, &page.help})
        for (const std::string& words : *lines) {
            if (y > 396) break;
            look.texts.push_back({words, 142, y, 18, lines == &page.help ? kCyan : kOrange});
            y += 19;
        }
    float x = 142;
    for (const Hint& h : page.hints) {
        look.texts.push_back({h.button, x, 380.5f, 22, kWhite});
        x += 23;
        look.texts.push_back({h.text, x, 382.5f, 17, kCyan});
        x += Wide(h.text, 17) + 20;
    }
    change(m, 0, 0, there);
    return look;
}

}  // namespace kh2coop::lobby_page
