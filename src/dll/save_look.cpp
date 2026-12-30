// The save point menu's own rows. Character: changing your character and skin, with the look's face beside it. Online: to
// the ONLINE page (with a party: its lobby), through the game's own Title Screen with its question.
//
// The save point's menu (menu 1; the save command 0x37 opens it through exe+0x2E4950) is a state machine: state
// exe+0xBEE64C, the next one exe+0x7435D8, and a sub-state exe+0xBEE650 for its rows (0 opening, 1 open, 2 closing).
// State 0 is its first list (exe+0xBEF650, four rows at most): Save, World Map (only at a save point with the way out,
// object 0x239) and Title Screen. exe+0x2EB490 builds those rows, all with the row animations at exe+0x5BA580 and each
// with its message id; exe+0x2E9E80 runs the list each frame: exe+0x2F9440 reads the pad (the row's index on a pick,
// -2 / -4 for Back), exe+0x2F7DB0 closes the rows, exe+0x2EB620 writes the help line under them.
// Here two rows, Character and Online, follow the game's; the list is made for five (exe+0x321FBA).
// Picking Character closes the rows and opens ours in the same list, the game's way: Sora and each body character (Riku); Sora then opens his looks (the installed ones of Sora, Roxas,
// Sora KH3, Sora KH1). Back goes up a level. While the cursor is on our row, and while ours are up, our frame runs in
// place of exe+0x2E9E80, which would take our rows for its own (its pick of row 2 at a save point without the World
// Map is Title Screen's code), and the location line reads Character (Sora's Look for his looks); the game's state stays
// 0. The pick is our look from the next room on (character_skin.cpp), saved as CHARACTER. The menu then closes,
// our room reloads so the game builds the new body, and we are put back where we stood. The other games get the look
// at once (avatar_link.cpp's features packet) and put it on their copy of us at their next room.
//
// Beside our rows, the highlighted look's face: the game's HUD face out of the character's own file (face_file.cpp):
// Sora's P_EX100, Roxas's own P_EX110 (the prologue's), Limit Form's P_EX100_KH1F for Sora KH1 (Sora in his KH1
// clothes), Riku's P_EH000. The face is a menu item from the menu's
// own pool (exe+0x2F75D0, as the Journal's pictures are), its texture at a VRAM block of its own, animation 3 (the
// face's still, looping picture). It goes with the rows: a level change or the menu's close lets it go
// (vtable +0x20; the 2D list hands it back to the pool).

#include "save_look.hpp"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "character_catalog.hpp"
#include "character_skin.hpp"
#include "common.hpp"
#include "face_file.hpp"
#include "follow.hpp"
#include "puppet.hpp"
#include "native_config.hpp"
#include "spawn_step.hpp"
#include "title_menu.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

// The menu.
constexpr std::uintptr_t kState = 0xBEE64C;     // u32
constexpr std::uintptr_t kSub = 0xBEE650;       // u32: the rows' sub-state (0 opening, 1 open, 2 closing)
constexpr std::uintptr_t kSaveList = 0xBEF650;      // ptr: the menu's list
constexpr std::uintptr_t kLayout = 0xBEF680;    // ptr: its layout
constexpr std::uintptr_t kTitle = 0xBEF688;     // ptr: its title: +0x30 text, +0x38 -1 = set it again (exe+0x2FA040)
constexpr std::uintptr_t kLoadMode = 0xBEE0C1;  // u8: the menu is the title screen's Load, not a save point's
constexpr std::uintptr_t kRowLook = 0x5BA580, kRowLookOn = 0x5BA588;  // s16[4] row animations; the cursor row's
// The list: s16 cursor, s16 row count (+4), s16 first row shown (+0x12), rows (+0x28), each row's animations (+0x30).
constexpr std::uintptr_t kListCount = 0x4, kListFirst = 0x12, kListLooks = 0x30;
constexpr std::uintptr_t kRowAfter = 0x1D8;     // a row: the animation after the current one
constexpr std::uint32_t kListKeys = 0x73;       // up, down, pick, Back (the game's)
constexpr int kMaxRows = 4;                     // the list's size (exe+0x2F7720(list, 4, 1)), and the most rows we show in it
constexpr std::uintptr_t kListSize = 0x321FBA;  // mov edx, 4 before it
constexpr std::uint8_t kListSizeBytes[] = {0xBA, 0x04, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xC8};

constexpr std::uintptr_t kBuildTop = 0x2EB490;  // (): the first list's rows
constexpr std::uint8_t kBuildTopBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C,
                                           0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18};
constexpr std::uintptr_t kTopFrame = 0x2E9E80;  // (): state 0's frame
constexpr std::uint8_t kTopFrameBytes[] = {0x48, 0x83, 0xEC, 0x48, 0x83, 0x3D, 0x85, 0x42, 0x90, 0x00, 0x00};
constexpr std::uintptr_t kTopWait = 0xBEE110;   // u32: kTopFrame waits on something else first
constexpr std::uintptr_t kListInput = 0x2F9440;  // (list) -> the pick, -1, or -2 / -4 for Back (native_config.cpp hooks it)
constexpr std::uintptr_t kHelp = 0x2EB620;       // (): the help line for the state and row
constexpr std::uint8_t kHelpBytes[] = {0x48, 0x83, 0xEC, 0x28, 0xE8, 0x07, 0xA9, 0x00, 0x00};

constexpr std::uintptr_t kAddRow = 0x2F8E20;     // (list, i, x, y, layout, message, animations, the cursor row's)
constexpr std::uintptr_t kPlaceRow = 0x2F8DB0;   // (list, i, 0, -1): under the row before
constexpr std::uintptr_t kRowAt = 0x2F7F30;      // (list, i) -> row
constexpr std::uintptr_t kUnhide = 0x166BA0, kUnfreeze = 0x1672C0;  // (sprite)
constexpr std::uintptr_t kSetCursor = 0x2F8C90;  // (list, i, 1, 0, 2)
constexpr std::uintptr_t kSetKeys = 0x2F8D80;    // (list, keys)
constexpr std::uintptr_t kRowsBusy = 0x2F92B0;   // (list) -> a row still animates
constexpr std::uintptr_t kMoved = 0x2F9250;      // (list) -> the cursor moved this frame
constexpr std::uintptr_t kSettled = 0x2F93A0;    // (list, 0) -> the rows are open
constexpr std::uintptr_t kRefresh = 0x2F81A0;    // (list): every row's look for the cursor
constexpr std::uintptr_t kCloseRows = 0x2F7DB0;  // (list)
constexpr std::uintptr_t kSound = 0x2F6270;      // (pick, moved, 1, check, 1): the menu's sound for that input
constexpr std::uintptr_t kHelpText = 0x2FA1D0;   // (message, 1)
constexpr std::uintptr_t kHideHelp = 0x2FA510;   // ()
constexpr std::uintptr_t kMenuDone = 0x2F6500;   // (): the menu closes (what Back on the first list does)
// What a pick of Title Screen does (exe+0x2EA017): the question, then the menu's state for it.
constexpr std::uintptr_t kAskAnswer = 0x323140, kAskText = 0x322690, kAskShow = 0x322F80, kGoState = 0x2F6520, kScreen = 0x2EB740;
constexpr std::uint8_t kTitlePickBytes[] = {0xB9, 0xFF, 0xFF, 0xFF, 0xFF};
constexpr std::uintptr_t kTitlePick = 0x2EA017;
constexpr std::uintptr_t kPadPending = 0x2F65C0, kPadClear = 0x2F6380;

// The face beside our rows.
constexpr std::uintptr_t kNewItem = 0x2F75D0;      // (layout, texture state, animation, message, 0) -> menu item
constexpr std::uintptr_t kItemPool = 0xBEE730;     // ptr: the menu's item pool, +0x6840 its free count
constexpr std::uintptr_t kItemPos = 0x16B2A0;      // (sprite, x, y)
constexpr std::uintptr_t kSpriteFlags = 0x10;      // u32: 1 let go, 8 frozen, 0x10 hidden, 0x80 stays when its animation ends
constexpr std::uintptr_t kSpriteScale = 0x1D0;     // f32: its size, around its point
constexpr std::uintptr_t kSpriteRelease = 0x20;    // vtable: let it go
constexpr int kFaceBlock = 0x3FC0;
constexpr int kFaceAnim = 3;
constexpr int kFaceX = 222, kFaceY = 118;           // screen units: right of the rows (the layout's quad is around it)
constexpr float kFaceHeight = 72.0f;                // Sora's HUD face is 95 high, the party members' 47: all one size

// The field (as in follow.cpp and spawn_step.cpp).
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;        // u8 world, u8 room
constexpr std::uintptr_t kInField = ::kh2coop::offsets::kInField;    // u8: 0 while a room loads
constexpr std::uintptr_t kOpenMenu = 0x7435D0;   // u8: 0xFF = no menu
constexpr std::uintptr_t kListHead = ::kh2coop::offsets::kListHead;  // u64: our Sora in the field
constexpr std::uintptr_t kActorPos = 0x670, kActorAngle = 0x68C;

using VoidFn = void(__fastcall*)();
using ListFn = void(__fastcall*)(std::uintptr_t);
using ListTestFn = std::uint64_t(__fastcall*)(std::uintptr_t);
using SettledFn = std::uint32_t(__fastcall*)(std::uintptr_t, int);
using AddRowFn = void(__fastcall*)(std::uintptr_t, int, int, int, std::uintptr_t, int, const void*, const void*);
using PlaceRowFn = void(__fastcall*)(std::uintptr_t, int, int, int);
using RowAtFn = std::uintptr_t(__fastcall*)(std::uintptr_t, int);
using SpriteFn = void(__fastcall*)(std::uintptr_t);
using SetCursorFn = void(__fastcall*)(std::uintptr_t, unsigned, char, int, int);
using SetKeysFn = std::uint32_t(__fastcall*)(std::uintptr_t, std::uint32_t);
using SoundFn = std::uint64_t(__fastcall*)(int, char, std::uint8_t, void*, std::uint8_t);
using HelpTextFn = void(__fastcall*)(int, char);
using PadPendingFn = std::uint8_t(__fastcall*)();
using ListInputFn = int(__fastcall*)(std::uintptr_t);
using NewItemFn = std::uintptr_t(__fastcall*)(std::uintptr_t, void*, int, int, int);
using ItemPosFn = void(__fastcall*)(std::uintptr_t, int, int);

// Our messages (sys.bar's ids end at 0x562D; link_menu.cpp uses 0x7F40, native_config.cpp 0x7D00 up).
constexpr int kMsgBase = 0x7E00;
enum Msg { kMsgRow, kMsgRowHelp, kMsgOnline, kMsgOnlineHelp, kMsgTitle, kMsgChoice, kMsgChoiceHelp = kMsgChoice + kMaxRows,
           kMsgCount = kMsgChoiceHelp + kMaxRows };
std::uint8_t g_text[kMsgCount][120] {};

// kLooks: Sora's looks; kStyles: a body character and the skins of him on Sora's moves (Riku: his own moves, or his
// look with Sora's, KH2COOP_SKIN_OF).
enum class Level { kTop, kCharacters, kLooks, kStyles, kTurning };
bool OurList(Level l) { return l == Level::kCharacters || l == Level::kLooks || l == Level::kStyles; }

bool g_on = false;
VoidFn g_realBuildTop = nullptr, g_realTopFrame = nullptr, g_realHelp = nullptr;
Level g_level = Level::kTop, g_next = Level::kTop;
int g_row = -1;                  // Character in the game's first list (-1: not in it)
int g_online = -1;               // Online
int g_listRows = kMaxRows;       // how many rows the list is made for
bool g_building = false;         // we build the first list ourselves (back from ours)
unsigned g_choice[kMaxRows] {};  // the look on each of our rows
int g_choices = 0;
unsigned g_owner = 0;            // the body character whose styles kStyles lists
std::uintptr_t g_titleText = 0;  // the title's own text while ours is up

// The face shown (its file is face_file.cpp's).
alignas(16) std::uint8_t g_faceTex[2][0x100] {};  // texture states, by turns (the item let go may draw once more)
int g_faceTexNext = 0;
std::uintptr_t g_icon = 0;  // the menu item showing it
const FaceFile* g_iconFace = nullptr;

// After a pick: the room reload and the way back to where we stood.
enum class Back { kNone, kAsk, kLoading };
struct {
    Back phase = Back::kNone;
    std::uint8_t world = 0, room = 0;
    float pos[3] {}, angle = 0;
    int frames = 0, settle = 0;
    bool sawLoad = false, said = false;
} g_back;

template <typename T>
T Read(std::uintptr_t a) {
    return *reinterpret_cast<const volatile T*>(a);
}
template <typename T>
void Write(std::uintptr_t a, T v) {
    *reinterpret_cast<volatile T*>(a) = v;
}
std::uintptr_t Exe(std::uintptr_t rva) { return GameBase() + rva; }
template <typename F>
F Fn(std::uintptr_t rva) {
    return reinterpret_cast<F>(GameBase() + rva);
}

// ASCII -> the game's text (sys.bar, us).
void Encode(const char* s, std::uint8_t* out, std::size_t size) {
    std::size_t n = 0;
    for (; *s && n + 1 < size; ++s) {
        const char c = *s;
        std::uint8_t b = 0x01;  // space
        if (c >= 'A' && c <= 'Z') b = static_cast<std::uint8_t>(0x2E + (c - 'A'));
        else if (c >= 'a' && c <= 'z') b = static_cast<std::uint8_t>(0x9A + (c - 'a'));
        else if (c >= '0' && c <= '9') b = static_cast<std::uint8_t>(0x90 + (c - '0'));
        else if (c == '.') b = 0x4F;
        else if (c == '-') b = 0x54;
        else if (c == '!') b = 0x48;
        else if (c == '?') b = 0x49;
        else if (c == '\'') b = 0xEC;
        else if (c == '\n') b = 0x02;  // a new line
        out[n++] = b;
    }
    out[n] = 0;
}
void Text(int msg, const char* s) { Encode(s, g_text[msg], sizeof(g_text[msg])); }

std::uintptr_t ListPtr() { return Read<std::uintptr_t>(Exe(kSaveList)); }
int Cursor(std::uintptr_t list) { return Read<std::int16_t>(list) + Read<std::int16_t>(list + kListFirst); }

void AddRow(std::uintptr_t list, int i, int msg) {
    Fn<AddRowFn>(kAddRow)(list, i, 0, 0, Read<std::uintptr_t>(Exe(kLayout)), kMsgBase + msg,
                          reinterpret_cast<const void*>(Exe(kRowLook)), reinterpret_cast<const void*>(Exe(kRowLookOn)));
    Fn<PlaceRowFn>(kPlaceRow)(list, i, 0, -1);
    const std::uintptr_t row = Fn<RowAtFn>(kRowAt)(list, i);
    Fn<SpriteFn>(kUnhide)(row);
    Fn<SpriteFn>(kUnfreeze)(row);
}

void ShowTitle() {
    const auto title = Read<std::uintptr_t>(Exe(kTitle));
    if (!title) return;
    if (!g_titleText) g_titleText = Read<std::uintptr_t>(title + 0x30);
    Write<std::uintptr_t>(title + 0x30, reinterpret_cast<std::uintptr_t>(g_text[kMsgTitle]));
    Write<std::int32_t>(title + 0x38, -1);
}
void RestoreTitle() {
    const auto title = Read<std::uintptr_t>(Exe(kTitle));
    if (title && g_titleText) {
        Write<std::uintptr_t>(title + 0x30, g_titleText);
        Write<std::int32_t>(title + 0x38, -1);
    }
    g_titleText = 0;
}

// What makes a face as high as kFaceHeight: by the layout's tallest part (SEQD +0x10 count, +0x14 offset; 0x14 each:
// left, top, right, bottom, sprite).
float FaceScale(const FaceFile& f) {
    int tall = 0;
    const auto parts = Read<std::uint32_t>(f.layout + 0x10), partsAt = Read<std::uint32_t>(f.layout + 0x14);
    for (std::uint32_t i = 0; i < parts && i < 16 && static_cast<std::uint64_t>(partsAt) + (i + 1) * 0x14 <= f.layoutBytes; ++i) {
        const std::uintptr_t q = f.layout + partsAt + i * 0x14;
        const int h = Read<std::int32_t>(q + 12) - Read<std::int32_t>(q + 4);
        if (h > tall && h < 1024) tall = h;
    }
    return tall > 8 ? kFaceHeight / static_cast<float>(tall) : 1.0f;
}

// The face of a look: the character's own, else Sora's.
const FaceFile* FaceOf(unsigned look) {
    // A skin of another character (Riku's, Roxas's looks) and a section show that character's face.
    const char* path = "obj/P_EX100.a.us";
    if (LookIs(look, "roxas")) path = "obj/P_EX110.a.us";
    else if (LookIs(look, "riku")) path = "obj/P_EH000.a.us";
    else if (std::strcmp(kCharacters[look].id, "sora_kh1") == 0) path = "obj/P_EX100_KH1F.a.us";
    const FaceFile* f = FaceFromFile(path);
    return f ? f : FaceFromFile("obj/P_EX100.a.us");
}

void HideFace() {
    const std::uintptr_t item = g_icon;
    g_icon = 0;
    g_iconFace = nullptr;
    if (!item) return;
    __try {
        reinterpret_cast<SpriteFn>(Read<std::uintptr_t>(Read<std::uintptr_t>(item) + kSpriteRelease))(item);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void ShowFace(unsigned look) {
    const FaceFile* f = FaceOf(look);
    if (g_icon && f == g_iconFace) return;
    HideFace();
    if (!f) return;
    __try {
        const auto pool = Read<std::uintptr_t>(Exe(kItemPool));
        if (!pool || Read<std::int32_t>(pool + 0x6840) < 4) return;  // the menu's own rows first
        g_faceTexNext ^= 1;
        void* tex = g_faceTex[g_faceTexNext];
        PictureToTexture(tex, f->picture, kFaceBlock);
        const std::uintptr_t item = Fn<NewItemFn>(kNewItem)(f->layout, tex, kFaceAnim, -1, 0);
        if (!item) return;
        g_icon = item;  // from here on a fault lets it go
        g_iconFace = f;
        Fn<ItemPosFn>(kItemPos)(item, kFaceX, kFaceY);
        Write<float>(item + kSpriteScale, FaceScale(*f));
        Write<std::uint32_t>(item + kSpriteFlags, (Read<std::uint32_t>(item + kSpriteFlags) | 0x80) & ~0x18u);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("save look: showing %s's face faulted", kCharacters[look].id);
        HideFace();
    }
}

int InstalledLooks() {
    int n = 0;
    for (unsigned c = 0; c < kLocalCharacterCount; ++c) n += CharacterSkinInstalled(c) ? 1 : 0;
    return n;
}

// The installed skins of a body character on Sora's moves (KH2COOP_SKIN_OF).
int OwnedLooks(unsigned owner) {
    int n = 0;
    for (unsigned c = kLocalCharacterCount; c < kSkinCount; ++c) n += OwnerOf(c) == owner && CharacterSkinInstalled(c) ? 1 : 0;
    return n;
}

// Our rows for a level: their looks, texts and helps; returns the row of the look we wear (or will).
int Choices(Level level) {
    const unsigned now = CharacterSkinNextOwnLook();
    g_choices = 0;
    if (level == Level::kCharacters) {
        g_choice[g_choices++] = 0;  // Sora, in any of his looks
        // The body characters (Riku) and the sections with a look installed (Roxas).
        for (unsigned c = kSkinCount; c < kCharacterCount && g_choices < kMaxRows; ++c)
            if (kCharacters[c].section ? OwnedLooks(c) > 0 : CharacterSkinInstalled(c)) g_choice[g_choices++] = c;  // the beta has no Riku
    } else if (level == Level::kStyles) {
        if (!kCharacters[g_owner].section) g_choice[g_choices++] = g_owner;  // his own moves first (a body)
        for (unsigned c = kLocalCharacterCount; c < kSkinCount && g_choices < kMaxRows; ++c)
            if (OwnerOf(c) == g_owner && CharacterSkinInstalled(c)) g_choice[g_choices++] = c;
    } else {
        for (unsigned c = 0; c < kLocalCharacterCount && g_choices < kMaxRows; ++c)
            if (CharacterSkinInstalled(c)) g_choice[g_choices++] = c;
    }
    char title[48];
    std::snprintf(title, sizeof(title), kCharacters[g_owner].section ? "%s's Look" : "%s's Moves", kCharacters[g_owner].label);
    Text(kMsgTitle, level == Level::kLooks ? "Sora's Look" : level == Level::kStyles ? title : "Character");
    int cursor = 0;
    char help[120];
    for (int i = 0; i < g_choices; ++i) {
        const unsigned c = g_choice[i];
        // A character's row is ours when we play him in any of his styles; Sora's when we wear one of his looks.
        const bool worn = level == Level::kCharacters ? (c == 0 ? now < kLocalCharacterCount : c == now || OwnerOf(now) == c)
                                                      : c == now;
        if (worn) cursor = i;
        Text(kMsgChoice + i, kCharacters[c].label);
        // Short lines: the help box cut "Play as Riku with his own moves. No Drive Forms or summons." off.
        if (level == Level::kCharacters && c == 0)
            std::snprintf(help, sizeof(help), "Play as Sora.%s", InstalledLooks() > 1 ? " Then pick how he looks." : "");
        else if (level == Level::kCharacters && OwnedLooks(c) > 0)
            std::snprintf(help, sizeof(help), "%s %s.\nThen pick his %s.", worn ? "You play as" : "Play as",
                          kCharacters[c].label, kCharacters[c].section ? "style" : "moves");
        else if (level == Level::kCharacters)
            std::snprintf(help, sizeof(help), "%s %s with his own moves.\nNo Drive Forms or summons.",
                          worn ? "You play as" : "Play as", kCharacters[c].label);
        else if (level == Level::kStyles && kCharacters[c].dual)
            // Magic (his own casts, Master Form's), Drive, Limits and summons work (character_skin.cpp clears the
            // dual-wield form after the build; body_motion.cpp fills his missing motions). The menu font has no comma.
            std::snprintf(help, sizeof(help), "%s\nMagic Drive Limits and summons too.",
                          worn ? "You play with two Keyblades." : "Two Keyblades and his dual-wield moves.");
        else if (level == Level::kStyles && kCharacters[c].body)
            std::snprintf(help, sizeof(help), "%s\nLimit in place of Drive.",
                          worn ? "You play with his own moves." : "His own moves and Dark Aura.");
        else if (level == Level::kStyles)
            std::snprintf(help, sizeof(help), "%s\nDrive Forms and summons.",
                          worn ? "You play with Sora's moves." : "His look with Sora's moves.");
        else if (c == 0)
            std::snprintf(help, sizeof(help), "Sora as he looks in this game.%s", worn ? "\nYou look like this now." : "");
        else
            std::snprintf(help, sizeof(help), "%s %s%s\nSora's moves and abilities stay.", worn ? "You look like" : "Look like",
                          kCharacters[c].label, worn ? " now." : ".");
        Text(kMsgChoiceHelp + i, help);
    }
    return cursor;
}

// The help line and the face for the row under the cursor (once the rows are open, and on each move).
void Help(std::uintptr_t list) {
    const int i = Cursor(list);
    if (i < 0 || i >= g_choices) return;
    Fn<HelpTextFn>(kHelpText)(kMsgBase + kMsgChoiceHelp + i, 1);
    ShowFace(g_choice[i]);
}

// Closes the rows; `next` opens once they are gone (the game's way between its lists).
void Turn(Level next) {
    HideFace();
    Fn<ListFn>(kCloseRows)(ListPtr());
    Write<std::uint32_t>(Exe(kSub), 2);
    Fn<VoidFn>(kHideHelp)();
    g_next = next;
    g_level = Level::kTurning;
}

void __fastcall HookBuildTop();

void Open(Level level) {
    const std::uintptr_t list = ListPtr();
    if (level == Level::kTop) {
        RestoreTitle();
        g_level = Level::kTop;
        g_building = true;
        HookBuildTop();
        g_building = false;
        if (g_row > 0) {  // the cursor back on Character
            const std::uintptr_t first = Fn<RowAtFn>(kRowAt)(list, 0);
            const auto looks = Read<std::uintptr_t>(list + kListLooks);
            if (first && looks) Write<std::int32_t>(first + kRowAfter, Read<std::int16_t>(looks + 4));
            Fn<SetCursorFn>(kSetCursor)(list, static_cast<unsigned>(g_row), 1, 0, 2);
        }
        Write<std::uint32_t>(Exe(kSub), 0);
        return;
    }
    const int cursor = Choices(level);
    ShowTitle();
    Write<std::int16_t>(list + kListCount, 0);
    Write<std::int16_t>(list + kListFirst, 0);
    for (int i = 0; i < g_choices; ++i) AddRow(list, i, kMsgChoice + i);
    Fn<SetCursorFn>(kSetCursor)(list, static_cast<unsigned>(cursor), 1, 0, 2);
    Fn<SetKeysFn>(kSetKeys)(list, kListKeys);
    Write<std::uint32_t>(Exe(kSub), 0);
    g_level = level;
}

void AskReload() {
    g_back = {};
    const auto actor = Read<std::uintptr_t>(Exe(kListHead));
    g_back.world = Read<std::uint8_t>(Exe(kNow));
    g_back.room = Read<std::uint8_t>(Exe(kNow) + 1);
    if (actor) {
        std::memcpy(g_back.pos, reinterpret_cast<const void*>(actor + kActorPos), sizeof(g_back.pos));
        g_back.angle = Read<float>(actor + kActorAngle);
    }
    g_back.phase = Back::kAsk;
}

void Pick(int i) {
    const unsigned look = g_choice[i];
    if (g_level == Level::kCharacters && look == 0 && InstalledLooks() > 1) {
        Turn(Level::kLooks);
        return;
    }
    if (g_level == Level::kCharacters && (kCharacters[look].body || kCharacters[look].section) && OwnedLooks(look) > 0) {
        g_owner = look;
        Turn(Level::kStyles);
        return;
    }
    if (look == CharacterSkinNextOwnLook()) {
        LogLine("save look: %s is the look we wear already", kCharacters[look].id);
        Turn(Level::kTop);
        return;
    }
    if (!CharacterSkinSetOwnLook(look)) {
        LogLine("save look: %s can't be worn here", kCharacters[look].id);
        Turn(Level::kTop);
        return;
    }
    // Closes the menu the way Back on its first list does; the room reloads once it has shut.
    HideFace();
    RestoreTitle();
    Fn<VoidFn>(kHideHelp)();
    Fn<VoidFn>(kMenuDone)();
    g_level = Level::kTop;
    AskReload();
}

// Our rows' frame, in place of the game's (what exe+0x2E9E80 does for its own).
void OurFrame() {
    const std::uintptr_t list = ListPtr();
    if (!list) return;
    const int pick = Fn<ListInputFn>(kListInput)(list);
    if (g_level == Level::kTurning) {
        if (Fn<ListTestFn>(kRowsBusy)(list) & 0xFF) return;
        Open(g_next);
        return;
    }
    const std::uint32_t sub = Read<std::uint32_t>(Exe(kSub));
    const bool moved = (Fn<ListTestFn>(kMoved)(list) & 0xFF) != 0;
    if ((pick != -1 || moved) && !(Fn<SettledFn>(kSettled)(list, 0) & 0xFF)) Fn<ListFn>(kRefresh)(list);
    if (sub == 0 && (Fn<SettledFn>(kSettled)(list, 0) & 0xFF)) {
        Write<std::uint32_t>(Exe(kSub), 1);
        Help(list);
    }
    Fn<SoundFn>(kSound)(pick, moved ? 1 : 0, 1, nullptr, 1);
    if (moved) Help(list);
    if (pick == -2 || pick == -4)
        Turn(g_level == Level::kLooks || g_level == Level::kStyles ? Level::kCharacters : Level::kTop);
    else if (pick >= 0 && pick < g_choices) Pick(pick);
    if (Fn<PadPendingFn>(kPadPending)()) Fn<VoidFn>(kPadClear)();
}

void __fastcall HookBuildTop() {
    g_realBuildTop();
    if (!g_building) {  // the game's own build: a new menu, or back from its save list
        g_level = Level::kTop;
        g_titleText = 0;
        g_icon = 0;  // a face left from before went with that menu's pool
        g_iconFace = nullptr;
    }
    g_row = g_online = -1;
    if (!g_building) TitleOpensOnline(false);  // a new menu, or the question was answered with No
    __try {
        if (Read<std::uint8_t>(Exe(kLoadMode))) return;
        const std::uintptr_t list = ListPtr();
        if (!list) return;
        int n = Read<std::int16_t>(list + kListCount);
        if (n <= 0) return;
        if (CharacterSkinReady() && n < g_listRows) AddRow(list, g_row = n++, kMsgRow);
        if (NativeTitleDialogsReady() && n < g_listRows) AddRow(list, g_online = n++, kMsgOnline);
        if (g_row < 0 && g_online < 0) return;
        // What the game did after its own rows, again for the longer list.
        Fn<SetCursorFn>(kSetCursor)(list, 0, 1, 0, 2);
        Fn<SetKeysFn>(kSetKeys)(list, kListKeys);
        static int logged = 0;
        if (logged++ < 5) LogLine("save look: the save point's menu has %d rows (Character %d, Online %d)", n, g_row + 1, g_online + 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_row = g_online = -1;
        LogLine("save look: adding our rows faulted; the menu keeps its own rows");
    }
}

bool OnOurs(std::uintptr_t list) {
    const int at = Cursor(list);
    return at >= 0 && (at == g_row || at == g_online);
}

// Online: the game's Title Screen, and the ONLINE page opens there by itself.
void GoOnline() {
    LogLine("save look: Online picked: the game asks about its title screen");
    TitleOpensOnline(true);
    Fn<void(__fastcall*)(int)>(kAskAnswer)(-1);
    Fn<void(__fastcall*)(int, int)>(kAskText)(0x8A8A, 0);
    Fn<void(__fastcall*)(int)>(kAskShow)(1);
    Fn<void(__fastcall*)(int, int)>(kGoState)(0x19, 0);
    Fn<void(__fastcall*)(int, char)>(kScreen)(0xB, 1);
}

void __fastcall HookHelp() {
    if (OurList(g_level)) {
        Help(ListPtr());
        return;
    }
    if (g_level == Level::kTurning) return;
    __try {
        const std::uintptr_t list = ListPtr();
        if (list && Read<std::uint32_t>(Exe(kState)) == 0 && OnOurs(list)) {
            Fn<HelpTextFn>(kHelpText)(kMsgBase + (Cursor(list) == g_row ? kMsgRowHelp : kMsgOnlineHelp), 1);
            return;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    g_realHelp();
}

// The game's first list with the cursor on our row: what exe+0x2E9E80 does, but a pick of our row opens ours (the
// game's frame would take its index for one of its own rows: at a save point without the World Map, row 2 is Title
// Screen's code).
void OnOurRow(std::uintptr_t list) {
    const int pick = Fn<ListInputFn>(kListInput)(list);
    const std::uint32_t sub = Read<std::uint32_t>(Exe(kSub));
    if ((pick != -1 || (Fn<ListTestFn>(kMoved)(list) & 0xFF)) && !(Fn<SettledFn>(kSettled)(list, 0) & 0xFF))
        Fn<ListFn>(kRefresh)(list);
    if (sub == 0 && (Fn<SettledFn>(kSettled)(list, 0) & 0xFF)) {
        Write<std::uint32_t>(Exe(kSub), 1);
        HookHelp();
    }
    const bool moved = (Fn<ListTestFn>(kMoved)(list) & 0xFF) != 0;
    Fn<SoundFn>(kSound)(pick, moved ? 1 : 0, 1, nullptr, 1);
    if (moved) HookHelp();
    if (pick == -2 || pick == -4) {  // Back: the menu closes
        Fn<VoidFn>(kHideHelp)();
        Fn<VoidFn>(kMenuDone)();
    } else if (pick >= 0 && pick == g_row) {
        Turn(Level::kCharacters);
    } else if (pick >= 0 && pick == g_online) {
        GoOnline();
    }
    if (Fn<PadPendingFn>(kPadPending)()) Fn<VoidFn>(kPadClear)();
}

void __fastcall HookTopFrame() {
    if (g_level == Level::kTop) {
        const std::uintptr_t list = ListPtr();
        bool ours = false;
        __try {
            ours = list && Read<std::uint32_t>(Exe(kSub)) != 2 && !Read<std::uint32_t>(Exe(kTopWait)) && OnOurs(list);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        if (!ours) {
            g_realTopFrame();
            // The cursor came onto our row: its help (the game writes the help line only when the rows open).
            __try {
                if (list && g_level == Level::kTop && Read<std::uint32_t>(Exe(kSub)) == 1 &&
                    (Fn<ListTestFn>(kMoved)(list) & 0xFF) && OnOurs(list))
                    HookHelp();
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
            return;
        }
    }
    __try {
        if (g_level == Level::kTop) OnOurRow(ListPtr());
        else OurFrame();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("save look: our rows' frame faulted; the menu closes");
        HideFace();
        g_level = Level::kTop;
        Fn<VoidFn>(kMenuDone)();
    }
}

}  // namespace

// Save, World Map, Title Screen and our two: one more than the game makes the list for. Else the last one has no place.
void MakeRoom() {
    auto* const at = reinterpret_cast<std::uint8_t*>(Exe(kListSize + 1));
    DWORD old = 0, ignored = 0;
    if (!ExeCodeIs(kTitlePick, kTitlePickBytes, sizeof(kTitlePickBytes)) || !ExeCodeIs(kListSize, kListSizeBytes, sizeof(kListSizeBytes)) ||
        !VirtualProtect(at, 1, PAGE_EXECUTE_READWRITE, &old)) {
        LogLine("save look: the menu's list keeps room for four rows");
        return;
    }
    *at = kMaxRows + 1;
    VirtualProtect(at, 1, old, &ignored);
    FlushInstructionCache(GetCurrentProcess(), at, 1);
    g_listRows = kMaxRows + 1;
}

const std::uint8_t* SaveLookMessage(int id) {
    const int bare = id & 0x7FFF;
    if (!g_on || bare < kMsgBase || bare >= kMsgBase + kMsgCount) return nullptr;
    return g_text[bare - kMsgBase];
}

void SaveLookFrame() {
    // The face goes with our rows (Turn and Pick let it go). If the menu went another way (closing while ours are up,
    // its state moved on), it goes now, while the menu's item pool is still there; once the menu is gone, it's only
    // forgotten, and our levels with it.
    const bool menuUp = Read<std::uint8_t>(Exe(kOpenMenu)) == 1;
    if (g_icon) {
        const bool kept = menuUp && OurList(g_level) &&
                          Read<std::uint32_t>(Exe(kState)) == 0 && Read<std::uint32_t>(Exe(kSub)) != 2;
        if (!kept && menuUp) {
            HideFace();
        } else if (!kept) {
            g_icon = 0;
            g_iconFace = nullptr;
        }
    }
    if (!menuUp && g_level != Level::kTop) {
        g_level = Level::kTop;
        g_titleText = 0;
    }
    if (g_back.phase == Back::kNone) return;
    __try {
        if (g_back.phase == Back::kAsk) {
            if (Read<std::uint8_t>(Exe(kOpenMenu)) != 0xFF) return;  // the menu is still closing
            if (!Read<std::uint8_t>(Exe(kInField))) {  // the host went through a door in the meantime
                LogLine("save look: another room load came first: the new look comes with it");
                g_back = {};
                return;
            }
            const char* why = nullptr;
            if (RoomFollowReloadRoom(&why)) {
                g_back.phase = Back::kLoading;
                g_back.frames = 0;
                return;
            }
            if (!g_back.said) LogLine("save look: the room reloads as soon as it can (%s)", why ? why : "?");
            g_back.said = true;
            if (++g_back.frames > 1800) {
                LogLine("save look: the room didn't reload; the new look comes with the next room");
                g_back = {};
            }
            return;
        }
        if (!Read<std::uint8_t>(Exe(kInField))) {
            g_back.sawLoad = true;
            return;
        }
        if (!g_back.sawLoad) {
            if (++g_back.frames > 600) {
                LogLine("save look: no reload came; the new look comes with the next room");
                g_back = {};
            }
            return;
        }
        if (Read<std::uint8_t>(Exe(kNow)) != g_back.world || Read<std::uint8_t>(Exe(kNow) + 1) != g_back.room) {
            LogLine("save look: another room loaded; not put back at the save point");
            g_back = {};
            return;
        }
        const auto actor = Read<std::uintptr_t>(Exe(kListHead));
        if (!actor || !ProxyIsFieldPlayer(actor)) return;
        if (++g_back.settle < 3) return;
        std::memcpy(reinterpret_cast<void*>(actor + kActorPos), g_back.pos, sizeof(g_back.pos));
        Write<float>(actor + kActorAngle, g_back.angle);
        EntryStepCancel();
        LogLine("save look: back at the save point (%.0f, %.0f, %.0f)", g_back.pos[0], g_back.pos[1], g_back.pos[2]);
        g_back = {};
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("save look: the way back faulted; left where the room put us");
        g_back = {};
    }
}

void SaveLookInit() {
    Text(kMsgRow, "Character");
    Text(kMsgRowHelp, "Change who you play as and how you look.");
    Text(kMsgOnline, "Online");
    Text(kMsgOnlineHelp, "Host a party or join one.\nThe title screen opens first.");
    Text(kMsgTitle, "Character");
    // Always on (not a co-op hook): looks work in single player too (co-op off after a plain NEW GAME / LOAD). With no
    // look worn the hooks hand every call on unchanged.
    // The row goes in last: without the others it would be a row that does nothing.
    const bool ok =
        InstallHookAlways(kTopFrame, kTopFrameBytes, sizeof(kTopFrameBytes), reinterpret_cast<void*>(HookTopFrame),
                     reinterpret_cast<void**>(&g_realTopFrame), "save menu frame (our rows)") &&
        InstallHookAlways(kHelp, kHelpBytes, sizeof(kHelpBytes), reinterpret_cast<void*>(HookHelp),
                     reinterpret_cast<void**>(&g_realHelp), "save menu help line") &&
        InstallHookAlways(kBuildTop, kBuildTopBytes, sizeof(kBuildTopBytes), reinterpret_cast<void*>(HookBuildTop),
                     reinterpret_cast<void**>(&g_realBuildTop), "save menu rows (ours)");
    g_on = ok;
    if (ok) MakeRoom();
    LogLine("save look: %s", ok ? "the save point's menu has our rows" : "a hook failed; the menu stays the game's");
}

}  // namespace kh2coop
