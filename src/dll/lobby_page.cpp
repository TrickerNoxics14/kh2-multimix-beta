// The ONLINE pages: the party's lobby and the pages before it (lobby_page.hpp).
//
// All of it is 2D sprites of the game's in memory of ours, as the name bar is (watch_bar.cpp says how those work): two with
// the main menu's pieces (behind the characters and over them), two with the save menu's (letters and the crown; the eyes on
// the cards), one with the pillars they stand on and one for each player's character. The menus' pictures come out of the player's own menu files
// (menu/<language>/camp.2ld and save.2ld), the pillars and the characters out of ours (tools/make_lobby_figures.py).
// The title's own screen and every dialog's dark veil share one layer, where whatever was made later stands in front:
// ours are made after the title's and before the dialog's, so a page (Party Options, Invite a Friend) darkens the lobby as
// it darkens the title. The texts are drawn in the draw of the sprite with the save menu's pieces, over every picture.
// In the pause menu they stand between its frame and the pieces of Config, which are hidden.

#include "lobby_page.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "character_catalog.hpp"
#include "common.hpp"
#include "face_file.hpp"
#include "face_fit.hpp"
#include "lobby_models.hpp"
#include "name_tags.hpp"
#include "party_hud.hpp"
#include "text_fit.hpp"

namespace kh2coop {
namespace {

using namespace lobby_page;

// The game's sprite (watch_bar.cpp).
constexpr std::uintptr_t kSpriteTable = 0x5B1A70, kSeqInit = 0x191D50, kSpriteSetUp = 0x16A900, kSeqSet = 0x192EB0, kSeqLook = 0x193280,
                         kSpritePos = 0x16B2A0;
constexpr int kSpriteFns = 5, kUpdateFn = 1, kDrawFn = 2;
constexpr std::uintptr_t kSeqLayout = 0xD8;  // of the animation: its first pointer into the layout
constexpr std::uintptr_t kSeq = 0x20, kFlags = 0x10, kEdge = 0x1DC, kSize = 0x1D0;
constexpr std::uint32_t kLetGo = 1, kStays = 0x80;
constexpr std::uint8_t kSetUpBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x48};
constexpr std::uint8_t kSeqInitBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0xE8, 0x22, 0x36, 0x00, 0x00, 0x48, 0x8D};
constexpr std::uint8_t kSeqSetBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xDA, 0x48, 0x8B, 0xF9};
constexpr std::uint8_t kSeqLookBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0xE8, 0xC2, 0xED, 0xFF, 0xFF, 0xC7, 0x83};
constexpr std::uint8_t kPictureBytes[] = {0x4C, 0x8B, 0xDC, 0x57, 0x48, 0x83, 0xEC, 0x60, 0x48, 0x8B, 0xF9, 0x48, 0x63, 0x49, 0x10, 0x83};
constexpr std::uintptr_t kFileSize = 0x3F95F0, kReadFile = 0x3F9850;  // face_file.cpp
constexpr std::uintptr_t kLetFilesGo = 0x12EF30;  // (from, to, false): files read into [from, to) leave the list of HD pictures
constexpr std::uint8_t kLetFilesGoBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x41, 0x0F, 0xB6, 0xD8, 0x48};
constexpr std::uintptr_t kRegion = 0x8EC5D0;                          // *: the language's folder ("us")
constexpr std::uintptr_t kSceneKind = 0x9006B4;                       // 4: the title
constexpr int kGroup = 0x57;                                          // no part of the title's is in it

// The title's screen and a dialog's veil stand on 0x7532, a dialog's list and frame up to 0x755F. Ours: the title's layer.
constexpr int kLayer = 0x7532, kDialogLast = 0x755F;
// The pause menu: its frame is on 0x7532, Config on 0x753A and up. Our furthest sprite is drawn before all of that and hides it.
constexpr int kMenuFirst = 0x7533, kMenuOver = 0x753C;
constexpr std::uintptr_t kMenuKind = 0x7435D0, kMenuPage = 0xBEE64C;
constexpr std::uint8_t kPauseMenu = 0x0A;
constexpr std::uint32_t kConfigPage = 0x24;
// The parts that stay on every page of the pause menu lie in one block: frame, place name, munny, time; its help line goes.
constexpr std::uintptr_t kMenuParts = 0xBEED20, kMenuPartsBytes = 0xF20, kMenuHelp = 0x290, kMenuHelpBytes = 0x390;
enum Part { kPieces, kEyeParts, kPillarParts, kFigure0, kPlates = kFigure0 + kPlayers, kExtras, kParts };
// On one layer the one made later stands in front: the host's character before its neighbours, the plates over them all.
constexpr int kMadeInOrder[kParts] = {kPieces, kEyeParts, kPillarParts, kFigure0 + 1, kFigure0 + 2, kFigure0 + 3, kFigure0 + 4, kFigure0 + 5, kFigure0, kPlates, kExtras};
// Places for the pictures that no other picture of the moment has (0x3F80-0x3FC0: the name bar, the save menu's face).
constexpr int Block(int part) {
    return part == kPieces || part == kPlates ? 0x3FD0 : part == kEyeParts ? 0x3FD4 : part == kExtras ? 0x3FD8 : part == kPillarParts ? 0x3FDC : 0x3FE0 + 4 * (part - kFigure0);
}

using SeqInitFn = void(__fastcall*)(std::uintptr_t);
using SetUpFn = void(__fastcall*)(std::uintptr_t, int, const void*, void*, int, int, int);
using SeqSetFn = void(__fastcall*)(std::uintptr_t, const void*, void*);
using SeqLookFn = void(__fastcall*)(std::uintptr_t, int);
using PosFn = void(__fastcall*)(std::uintptr_t, int, int);
using SpriteFn = void(__fastcall*)(std::uintptr_t);

struct MenuPicture {
    std::uint8_t* room = nullptr;  // ours for the session, read into again each time the page opens
    std::size_t roomBytes = 0;
    const std::uint8_t* file = nullptr;  // what is read there now
    std::size_t bytes = 0;
    menu2d::MenuFile at;
};
struct Set {
    alignas(16) std::uint8_t sprite[kParts][0x200];
};
struct Drawn {  // what a sprite shows; by turns, because the one drawn from stays as it is
    alignas(16) std::uint8_t texture[2][0x100];
    std::vector<std::uint8_t> layout[2];
    int turn = 0;
    bool on = false;
};

// What every sprite of a set is set up on. The game updates all of them each frame, the empty places' too, so it stays as
// it is until the set is made anew (which waits until the title's list no longer holds it).
struct Start {
    alignas(16) std::uint8_t texture[0x100];
    std::vector<std::uint8_t> layout;
};

int g_ready = -1;  // -1: not looked at yet
MenuPicture g_menu, g_save;
menu2d::Pieces g_pieces;
Set g_sets[2] {};
Start g_start[2] {};
int g_set = 0;
bool g_open = false, g_hideDialog = false, g_logged = false;
Drawn g_drawn[kParts];
void* g_fns[kSpriteFns] {};
SpriteFn g_realDraw = nullptr, g_realUpdate = nullptr;
std::vector<std::unique_ptr<ScreenTextLine>> g_texts;
LobbyModelPlace g_places[kPlayers];

struct OnShow {
    Page page;
    unsigned looks[kPartyPlayerCount] {};
    std::string text;  // all of it as one text
};
OnShow g_now, g_next;       // g_next: comes once g_now has left (g_waits)
bool g_waits = false, g_goes = false, g_frameLeaves = false;  // g_goes: a choice was made, whatever is drawn until LobbyPageStays is the page that leaves
bool g_failed = false, g_dirty = false, g_stepped = false;
Way g_way;
LARGE_INTEGER g_wayAt {};
bool g_inGame = false;                  // this page is the pause menu's
std::uintptr_t g_menuList = 0;          // its 2D scene
std::vector<std::uintptr_t> g_hidden;   // and what of it we hid
struct TextOnShow {
    std::string text;
    int size = 0, align = 0;
    float room = 0, top = 0;
};
std::vector<TextOnShow> g_textsOf;  // what g_texts were made of

std::uintptr_t At(std::uint8_t* sprite) { return reinterpret_cast<std::uintptr_t>(sprite); }
template <typename T>
T Get(std::uintptr_t a) { return *reinterpret_cast<const volatile T*>(a); }
template <typename T>
void Put(std::uintptr_t a, T v) { *reinterpret_cast<volatile T*>(a) = v; }
template <typename F>
F Fn(std::uintptr_t rva) { return reinterpret_cast<F>(GameBase() + rva); }

// The screen the page belongs to is up.
bool OnScreen() {
    if (!g_inGame) return Get<int>(GameBase() + kSceneKind) == 4;
    return Get<std::uint8_t>(GameBase() + kMenuKind) == kPauseMenu && Get<std::uint32_t>(GameBase() + kMenuPage) == kConfigPage;
}

int PartOf(std::uintptr_t sprite) {
    for (int i = 0; i < kParts; ++i)
        if (At(g_sets[g_set].sprite[i]) == sprite) return i;
    return -1;
}

void HideDialog() {
    if (!g_open || !OnScreen()) return;
    if (!g_inGame) {
        if (g_hideDialog) HudListHideAfter(At(g_sets[g_set].sprite[kExtras]), kLayer, kDialogLast);
        return;
    }
    const std::uintptr_t block = Get<std::uintptr_t>(GameBase() + kMenuParts), ours = At(g_sets[g_set].sprite[0]);
    const HudBlock keep[] = {{block, block + kMenuHelp}, {block + kMenuHelp + kMenuHelpBytes, block + kMenuPartsBytes}, {ours, ours + sizeof(Set)}};
    HudListHideAllBut(g_menuList, kMenuFirst, kDialogLast, keep, 3, g_hidden);
}

void StepWay();
// Our furthest sprite is updated and drawn before the dialog's: it hides them for this frame, both ways. Before the others
// of ours too, so the page's way in and out goes on here, dialog or not.
void __fastcall Update(std::uintptr_t sprite) {
    if (PartOf(sprite) == kPieces) {
        HideDialog();
        StepWay();
    }
    g_realUpdate(sprite);
}
void __fastcall Draw(std::uintptr_t sprite) {
    const int part = PartOf(sprite);
    if (part < 0 || !g_open || !OnScreen()) return;
    if (part == kPieces) HideDialog();
    if (g_drawn[part].on) g_realDraw(sprite);
    if (part == kExtras)
        for (const auto& t : g_texts) ScreenTextDraw(*t);
}

// Our copy of a menu file leaves the game's list of files with HD pictures, as the game lets go of its own menus
// (exe+0x2C8240). It must before the field: the pause menu looks "camp_2ld" up in that list by its name (exe+0x303D77)
// and takes the pictures of the oldest one (with ours still there, its frames and hand are grey blocks).
void LetFileGo(MenuPicture& m) {
    if (!m.file) return;
    __try {
        Fn<void(__fastcall*)(const void*, const void*, bool)>(kLetFilesGo)(m.file, m.file + m.bytes, false);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("lobby page: letting go of a menu file faulted");
    }
    m.file = nullptr;
}

// A menu file with the game's own read (its HD picture belongs to the place it was read to), until LetFileGo.
bool ReadMenu(const char* name, unsigned layout, MenuPicture& out) {
    LetFileGo(out);
    __try {
        const char* language = Get<const char*>(GameBase() + kRegion);
        char path[64];
        std::int64_t size = 0;
        for (const char* folder : {language, "us", "fm"}) {
            if (!folder) continue;
            sprintf_s(path, "menu/%.8s/%s.2ld", folder, name);
            size = Fn<std::int64_t(__fastcall*)(const char*)>(kFileSize)(path);
            if (size > 0) break;
        }
        if (size < 0x20 || size > 0x400000) {
            LogLine("lobby page: %s.2ld: %s", name, size <= 0 ? "no such file" : "not a menu file (size)");
            return false;
        }
        const std::size_t room = ((static_cast<std::size_t>(size) + 0x7FF) & ~static_cast<std::size_t>(0x7FF)) + 0x1000;
        if (out.roomBytes < room) {  // once: the file is the same one every time
            out.room = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, room, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
            out.roomBytes = out.room ? room : 0;
        }
        std::uint8_t* const data = out.room;
        if (!data) return false;
        const std::int64_t got = Fn<std::int64_t(__fastcall*)(const char*, void*)>(kReadFile)(path, data);
        out.file = data;
        out.bytes = static_cast<std::size_t>(size);
        if (got != size || !menu2d::FindMenu(data, static_cast<std::size_t>(size), layout, out.at)) {
            LogLine("lobby page: %s: %lld of %lld bytes read, not a menu we know", path, got, size);
            LetFileGo(out);
            return false;
        }
        MakePicture(reinterpret_cast<std::uintptr_t>(data + out.at.picture));
        if (out.at.second) MakePicture(reinterpret_cast<std::uintptr_t>(data + out.at.second));
        LogLine("lobby page: %s read (%lld bytes)", path, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("lobby page: reading %s.2ld faulted", name);
        LetFileGo(out);
        return false;
    }
}

// The next look of a part: its layout and its picture. False when the game's code faulted.
bool PutPicture(int part, std::uintptr_t picture) {
    Drawn& d = g_drawn[part];
    const std::uintptr_t seq = At(g_sets[g_set].sprite[part]) + kSeq;
    __try {
        PictureToTexture(d.texture[d.turn], picture, Block(part));
        Fn<SeqSetFn>(kSeqSet)(seq, d.layout[d.turn].data(), d.texture[d.turn]);
        Fn<SeqLookFn>(kSeqLook)(seq, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool Give(int part, std::vector<std::uint8_t>&& layout, std::uintptr_t picture) {
    Drawn& d = g_drawn[part];
    d.turn ^= 1;
    d.layout[d.turn] = std::move(layout);
    return d.on = PutPicture(part, picture);
}

bool MakeSprites(Set& set, Start& start) {
    __try {
        PictureToTexture(start.texture, reinterpret_cast<std::uintptr_t>(g_menu.file + g_menu.at.picture), Block(kPieces));
        void* const* real = reinterpret_cast<void* const*>(GameBase() + kSpriteTable);
        for (int i = 0; i < kSpriteFns; ++i) g_fns[i] = real[i];
        g_realDraw = reinterpret_cast<SpriteFn>(real[kDrawFn]);
        g_realUpdate = reinterpret_cast<SpriteFn>(real[kUpdateFn]);
        g_fns[kDrawFn] = reinterpret_cast<void*>(&Draw);
        g_fns[kUpdateFn] = reinterpret_cast<void*>(&Update);
        std::memset(&set, 0, sizeof(set));
        for (const int i : kMadeInOrder) {
            const std::uintptr_t s = At(set.sprite[i]);
            Put<void*>(s, g_fns);
            Fn<SeqInitFn>(kSeqInit)(s + kSeq);
            Put<std::uint32_t>(s + kEdge, 0);
            // every sprite starts on the main menu's picture; it draws only once it has its own
            const int layer = !g_inGame ? kLayer : i == kPieces ? kMenuFirst : kMenuOver;
            Fn<SetUpFn>(kSpriteSetUp)(s, layer, start.layout.data(), start.texture, 0, kGroup, 0);
            Fn<PosFn>(kSpritePos)(s, 0, 0);
            Put<float>(s + kSize, 1.0f / face_fit::kFine);
            Put<std::uint32_t>(s + kFlags, kStays);
            if (!g_inGame && i >= kFigure0 && i < kFigure0 + kPlayers) LobbyModelsMake(static_cast<int>(&set - g_sets), i - kFigure0, kLayer);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void LetGo(Set& set) {
    __try {
        for (auto& s : set.sprite) Put<std::uint32_t>(At(s) + kFlags, Get<std::uint32_t>(At(s) + kFlags) | kLetGo);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// A player's character, standing. Another body's than ours: Sora's.
const FaceFile* FigureOf(unsigned look) {
    char path[48];
    sprintf_s(path, "obj/LOBBY_%.24s.a.us", kCharacters[look < kCharacterCount ? look : 0].id);
    const FaceFile* f = FaceFromFile(path);
    return f ? f : FaceFromFile("obj/LOBBY_sora.a.us");
}
const FaceFile* PillarPicture() { return FaceFromFile("obj/LOBBY_beam.a.us"); }

constexpr float kStandsInFront = 274;
bool GiveFigure(int part, const FaceFile* f, const FigureAt& at) {
    if (!f) return false;
    const float s = at.high / kFigureHigh, half = kFigureField / 2 * s * kNarrow;
    const float top = (at.player == 0 ? kStandsInFront : at.foot) - kFigureFoot * s;  // the pictures all stand; the host's pillar is for sitting
    constexpr int field = static_cast<int>(kFigureField);
    menu2d::Drawing d;
    d.Quad({0, 0, field, field}, {at.x - half, top, at.x + half, top + kFigureField * s}, menu2d::All(menu2d::Shown(0x80808080u, at.shown)));
    return Give(part, d.Bytes(), f->picture);
}

// The layout's sizes are the design's: capitals 0.555 of it high, placed by their top. The game's own size for the same
// letters is 1.36 times smaller, and it draws them with the capitals' middle half a size under y (measured).
constexpr float kDesignCapital = 0.555f, kDesignToGame = 1 / 1.36f, kGameMiddle = 0.5f;
constexpr int kSmallest = 9;  // of the game's sizes

void MakeTexts(const std::vector<lobby_page::Text>& texts) {
    std::vector<std::unique_ptr<ScreenTextLine>> had = std::move(g_texts);
    const std::vector<TextOnShow> of = std::move(g_textsOf);
    g_texts.clear();
    g_textsOf.clear();
    for (const auto& t : texts) {
        if (t.text.empty()) continue;
        const std::size_t k = g_texts.size();
        if (k < of.size() && of[k].text == t.text && of[k].size == t.size && of[k].align == t.align && of[k].room == t.room && of[k].top == t.top) {  // only moved
            had[k]->x = static_cast<int>(std::lround(t.x));
            had[k]->color = t.color;
            g_texts.push_back(std::move(had[k]));
            g_textsOf.push_back(of[k]);
            continue;
        }
        auto line = std::make_unique<ScreenTextLine>();
        int size = static_cast<int>(std::lround(static_cast<float>(t.size) * kDesignToGame));
        const float wide = text_fit::Fit(t.text, t.room, size, kSmallest,
            [&](const std::string& s, int z) { return ScreenTextMake(*line, s.c_str(), z, t.align); });
        if (wide <= 0) continue;
        const float middle = t.top + kDesignCapital / 2 * static_cast<float>(t.size);  // a text made smaller keeps it
        line->x = static_cast<int>(std::lround(t.x));
        line->y = static_cast<int>(std::lround(middle - kGameMiddle * static_cast<float>(size)));
        line->color = t.color;
        g_texts.push_back(std::move(line));
        g_textsOf.push_back({t.text, t.size, t.align, t.room, t.top});
    }
}

// Log check (KH2COOP_VPAD_LOG=1): every sprite of the page is updated each frame, shown or not, so the layout it was
// given must still be there.
void CheckLayouts() {
    static const bool on = SettingInt("KH2COOP_VPAD_LOG", 0) == 1;
    static int told = 0;
    if (!on || told >= 3) return;
    const auto in = [](const std::vector<std::uint8_t>& v, std::uintptr_t a) {
        const auto first = reinterpret_cast<std::uintptr_t>(v.data());
        return !v.empty() && a >= first && a < first + v.size();
    };
    for (int i = 0; i < kParts; ++i) {
        const auto at = Get<std::uintptr_t>(At(g_sets[g_set].sprite[i]) + kSeq + kSeqLayout);
        bool there = false;
        for (const auto* v : {&g_start[g_set].layout, &g_drawn[i].layout[0], &g_drawn[i].layout[1]}) there = there || in(*v, at);
        if (!there && told++ < 3) LogLine("lobby page: part %d stands on a layout that is gone", i);
    }
}

void StepModels() {
    CheckLayouts();
    if (g_inGame) return;
    g_stepped = true;
    LobbyModelsStep(g_places);
    for (int i = 0; i < kPlayers; ++i) g_drawn[kFigure0 + i].on = g_places[i].on && LobbyModelsNeedPicture(i);
}

std::string Signature(const Page& page, const unsigned (&looks)[kPartyPlayerCount]) {
    std::string s = std::to_string(page.cursor) + "|" + page.tab + "|" + page.line + "|" + page.codeName + "|" + page.code;
    for (std::size_t i = 0; i < page.players.size(); ++i) {
        const Player& p = page.players[i];
        s += "\n" + p.name + "|" + p.state + "|" + std::to_string(p.color) + (p.ready ? "r" : "") + (p.host ? "h" : "") + (p.open ? "o" : "") + "|" +
             std::to_string(i < page.numbers.size() ? page.numbers[i] : -1) + "|" + std::to_string(i < kPartyPlayerCount ? looks[i] : 0);
    }
    for (const auto& b : page.buttons) s += "\n" + b.text + (b.dim ? "-" : "");
    for (const auto& c : page.cards)
        s += "\n#" + c.title + "|" + c.under + "|" + std::to_string(c.eyes.column * 8 + c.eyes.row) + (c.dim ? "-" : "") + (c.crown ? "+" : "");
    for (const auto& r : page.list) s += "\n:" + r.name + "|" + r.count + (r.dim ? "-" : "");
    for (const auto& x : page.settings) {
        s += "\n=" + x.label + "|" + x.value + "|" + std::to_string(x.chosen) + (x.dim ? "-" : "") + (x.crown ? "+" : "") + std::to_string(x.color);
        for (const auto& o : x.options) s += "," + o;
    }
    if (!page.settings.empty()) s += "\n@" + std::to_string(page.row);
    for (const auto& h : page.hints) s += "\n" + h.button + h.text;
    for (const auto& l : page.notice) s += "\n!" + l;
    for (const auto& l : page.help) s += "\n?" + l;
    return s;
}

// The page as it stands now, on the sprites. False: the game's code faulted.
// Who a place belongs to: in the lobby a player can move up a place, and another page has other people on the same ones.
std::size_t WhoStands(const Page& page, int place) {
    if (place >= static_cast<int>(page.players.size())) return 0;
    return std::hash<std::string>()(page.players[0].name + "\n" + page.players[place].name + "\n" + std::to_string(place < static_cast<int>(page.numbers.size()) ? page.numbers[place] : -1));
}

bool Render() {
    g_dirty = false;
    Look look = Lobby(g_pieces, g_now.page, g_way);
    const auto menu = reinterpret_cast<std::uintptr_t>(g_menu.file + g_menu.at.picture), save = reinterpret_cast<std::uintptr_t>(g_save.file + g_save.at.picture);
    const bool ok = Give(kPieces, look.pieces.Bytes(), menu) && Give(kPlates, look.plates.Bytes(), menu) && Give(kExtras, look.extras.Bytes(), save);
    if (const FaceFile* pillar = g_inGame ? nullptr : PillarPicture()) Give(kPillarParts, look.pillars.Bytes(), pillar->picture);
    g_drawn[kEyeParts].on = false;
    if (g_save.at.second && !look.eyes.Empty()) Give(kEyeParts, look.eyes.Bytes(), reinterpret_cast<std::uintptr_t>(g_save.file + g_save.at.second));
    for (int i = 0; i < kPlayers; ++i) {
        g_drawn[kFigure0 + i].on = false;
        g_places[i] = {};
    }
    for (const FigureAt& f : look.figures) {
        if (f.player < 0 || f.player >= kPlayers) continue;
        GiveFigure(kFigure0 + f.player, FigureOf(g_now.looks[f.player]), f);
        g_drawn[kFigure0 + f.player].on = LobbyModelsNeedPicture(f.player);
        g_places[f.player] = {true, g_now.looks[f.player], f.x, f.foot, f.high, f.shown, WhoStands(g_now.page, f.player)};
    }
    MakeTexts(look.texts);
    return ok;
}

// What the page holds begins to leave; from where it is, if it was still coming.
void ContentLeaves() {
    if (g_way.leaving) return;
    g_way.off = 1 - Eased(g_way.content);
    g_way.leaving = true;
}
void ContentComes(OnShow&& what) {
    g_now = std::move(what);
    g_waits = g_way.leaving = false;
    g_way.content = 0;
}

// One frame of the way in or out.
void StepWay() {
    if (!g_open || g_failed || !OnScreen()) return;
    LARGE_INTEGER now, second;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&second);
    // in the game's frames; a slow one (the files were read) doesn't jump over the way
    const float frames = std::min(3.0f, static_cast<float>(now.QuadPart - g_wayAt.QuadPart) * 60.0f / static_cast<float>(second.QuadPart));
    g_wayAt = now;
    const Way before = g_way;
    if (g_way.leaving && g_way.content <= 0 && g_waits) ContentComes(std::move(g_next));
    g_way.frame = std::clamp(g_way.frame + (g_frameLeaves ? -frames : frames) / kFrameFrames, 0.0f, 1.0f);
    g_way.content = std::clamp(g_way.content + (g_way.leaving ? -frames / kLeaveFrames : frames / kComeFrames), 0.0f, 1.0f);
    if (g_way.frame != before.frame || g_way.content != before.content || g_way.leaving != before.leaving || g_dirty) g_failed = !Render();
    if (!g_inGame) LobbyModelsMove(g_places, !g_stepped);
    g_stepped = false;
}

}  // namespace

bool LobbyPageReady(bool players) {
    if (g_ready < 0) {
        g_ready = 0;
        if (SettingInt("KH2COOP_LOBBY_PAGE", 1) != 1) {
            LogLine("lobby page: off (KH2COOP_LOBBY_PAGE)");
        } else if (!ExeCodeIs(kSpriteSetUp, kSetUpBytes, sizeof(kSetUpBytes)) || !ExeCodeIs(kSeqInit, kSeqInitBytes, sizeof(kSeqInitBytes)) ||
                   !ExeCodeIs(kSeqSet, kSeqSetBytes, sizeof(kSeqSetBytes)) || !ExeCodeIs(kSeqLook, kSeqLookBytes, sizeof(kSeqLookBytes)) ||
                   !ExeCodeIs(0x190680, kPictureBytes, sizeof(kPictureBytes)) || !ExeCodeIs(kLetFilesGo, kLetFilesGoBytes, sizeof(kLetFilesGoBytes))) {
            LogLine("lobby page: the game's code is not the one we know: the plain dialog instead");
        } else if (ReadMenu("camp", 1, g_menu) && ReadMenu("save", 0, g_save)) {
            Page probe;
            probe.players.push_back({"A", "Ready"});
            probe.numbers.push_back(0);
            probe.buttons.push_back({"A"});
            probe.cards.push_back({"A", "B"});
            g_ready = g_pieces.Read(g_menu.file + g_menu.at.layout, g_menu.at.layoutBytes) && Lobby(g_pieces, probe).whole;
            if (!g_ready) LogLine("lobby page: the main menu's file has other pieces: the plain dialog instead");
            if (g_ready && players && (!FigureOf(0) || !PillarPicture())) {
                LogLine("lobby page: the characters' pictures (obj/LOBBY_*) are not in the mod's folder: the plain dialog instead");
                g_ready = 0;
            }
        }
    }
    return g_ready == 1;
}

bool LobbyPageShow(const Page& page, const unsigned (&looks)[kPartyPlayerCount]) {
    if (!LobbyPageReady(!page.inGame)) return false;
    if (g_failed) {
        LogLine("lobby page: drawing it faulted: the plain dialog instead");
        g_ready = 0;  // before the close, which would have it read again
        LobbyPageClose();
        return false;
    }
    OnShow next;
    if (!g_goes || !g_open) next.text = Signature(page, looks);
    if (g_open && (g_goes || (next.text == g_now.text && !g_way.leaving))) {
        StepModels();
        return true;
    }
    next.page = page;
    std::copy(std::begin(looks), std::end(looks), next.looks);
    const bool first = !g_open;
    if (g_open && g_way.leaving && g_way.content <= 0) {
        ContentComes(std::move(next));
    } else if (g_open && (g_way.leaving || page.tab != g_now.page.tab)) {  // once what stands there has left
        g_next = std::move(next);
        g_waits = true;
        ContentLeaves();
        StepModels();
        return true;
    } else {
        g_now = std::move(next);
    }
    if (first) {
        const int set = g_set ^ 1;
        g_inGame = page.inGame;
        g_menuList = HudListNow();
        g_hidden.clear();
        for (auto& s : g_sets[set].sprite)
            if (HudListHas(At(s))) {
                LogLine("lobby page: the screen still has the last one: not shown this time");
                return false;
            }
        if (!g_inGame && LobbyModelsListed(set)) {
            LogLine("lobby page: the title still has the last characters: not shown this time");
            return false;
        }
        g_way = {g_inGame ? 1.0f : 0.0f, 0};
        g_frameLeaves = g_waits = g_goes = false;
        g_start[set].layout = Lobby(g_pieces, g_now.page).pieces.Bytes();
        for (Drawn& x : g_drawn) x.on = false;
        g_set = set;
        if (!MakeSprites(g_sets[set], g_start[set])) {
            LogLine("lobby page: making it faulted: the plain dialog instead");
            g_ready = 0;
            return false;
        }
        g_open = true;
        QueryPerformanceCounter(&g_wayAt);
        LogLine("lobby page: shown");
    }
    if (first || (g_way.frame >= 1 && g_way.content >= 1)) g_failed = !Render();
    else g_dirty = true;  // drawn anew in this frame anyway
    StepModels();
    return g_failed ? LobbyPageShow(page, looks) : true;
}

void LobbyPageLeaves(bool all) {
    if (!g_open) return;
    ContentLeaves();
    g_goes = true;
    if (all) g_frameLeaves = true;
}
void LobbyPageStays() { g_goes = g_frameLeaves = false; }
bool LobbyPageLeaving() { return g_open && !g_failed && g_frameLeaves && g_way.frame > 0 && OnScreen(); }
bool LobbyPageLeft() { return !g_open || g_failed || !OnScreen() || (g_way.leaving && g_way.content <= 0); }

bool LobbyPageOff() { return !g_ready || SettingInt("KH2COOP_LOBBY_PAGE", 1) != 1; }

void LobbyPageShowHidden(bool now) {
    static int stood = 0;  // frames; a menu that closes says so in the next one
    stood = now && !g_open && !g_hidden.empty() ? stood + 1 : 0;
    if (stood > 3) HudListShow(g_menuList, g_hidden);
}

void LobbyPageClose(bool menuStays) {
    if (g_open) {
        g_open = g_hideDialog = g_failed = g_waits = g_goes = g_frameLeaves = false;
        g_now = g_next = {};
        LetGo(g_sets[g_set]);
        if (!g_inGame) LobbyModelsClose();
        else if (Get<std::uint8_t>(GameBase() + kMenuKind) != kPauseMenu) g_hidden.clear();  // its list is gone too
        else if (menuStays) HudListShow(g_menuList, g_hidden);
        LogLine("lobby page: closed");
    }
    for (MenuPicture* m : {&g_menu, &g_save}) LetFileGo(*m);  // read but never shown: they go too
    if (g_ready == 1) g_ready = -1;  // read again next time
}

bool LobbyPageInFront() { return g_open && g_hideDialog; }

void LobbyPageHidesDialog(bool hide) {
    g_hideDialog = hide && g_open;
    if (g_hideDialog && !g_logged && SettingInt("KH2COOP_VPAD_LOG", 0) == 1) {  // log once what stands where
        g_logged = true;
        HudListLog("the lobby");
    }
}

}  // namespace kh2coop
