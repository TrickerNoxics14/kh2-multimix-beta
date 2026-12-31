// Name tags (optional): each other player's name above their Sora, in that player's color (P1 red, P2 blue, P3 yellow,
// P4 purple, P5 orange: the lock-on colors, lockon_sync.cpp).
//
// NAME_TAGS in kh2coop_player.ini: 0 = off, 1 = on, empty = on. It is read again
// every two seconds, so a change in the file (or a menu that writes it) shows without a restart. Every game sends its own
// name ("KH2n", every three seconds) whether or not it shows tags itself: NAME from kh2coop_player.ini when set, else the
// Steam name, else "Player N" (a network game). Letters the game's font lacks are left out.
//
// The text is drawn by the game's own routine (exe+0x3AFD90, the one the command menu's labels use), so it has the game's
// font and only shows when the game draws its HUD text: not in cutscenes or loads, and never while a menu is open (the
// pause menu's pages draw text too, and tags would show through them). A tag is queued from the co-op frame; the hook on
// that routine draws the queued tags the first time the game draws text in a frame (a draw from the co-op frame itself is
// dropped: it is not inside the game's 2D pass).
// World -> screen is the game's own 2D projection (exe+0x166A20, the one its target markers use).

#include "name_tags.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "avatar_link.hpp"
#include "button_signs.hpp"
#include "common.hpp"
#include "live_menu.hpp"
#include "name_tag_bars.hpp"
#include "name_text.hpp"
#include "notice.hpp"
#include "party_link.hpp"
#include "party_players.hpp"
#include "puppet.hpp"
#include "shown_place.hpp"
#include "steam_link.hpp"
#include "offsets.hpp"

namespace kh2coop {

namespace {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using addr_t = std::uintptr_t;

constexpr u32 kTag = 0x6E32484B;  // "KH2n"
constexpr u16 kWireVersion = 1;
constexpr int kNameBytes = 24;     // UTF-8 as sent (the Steam name, cut)

#pragma pack(push, 1)
struct NamePacket {
    u32 tag;
    u16 version;
    u32 build;
    char name[kNameBytes];
};
#pragma pack(pop)
static_assert(sizeof(NamePacket) == 34, "KH2n packet must stay 34 bytes");

constexpr addr_t kTextDrawRva = 0x3AFD90;   // void (text layout*, int x, int y, u32 color): queues the text's draw
constexpr addr_t kTextLayoutRva = 0x3AED80; // text layout* (layout*, int font, const u8* text, int size, int align)
constexpr addr_t kProjectRva = 0x166A20;    // float* (const float pos[4], view): screen x, y, depth
constexpr addr_t kDrawListRva = 0x166640;   // void (task*): draws one 2D list, each frame, empty or not (0x1666F0 only sorts it)
constexpr addr_t kDrawFadeRva = 0x156F10;   // void (fade*): one step of a fade and its picture, after the field's 2D list
constexpr addr_t kDrawScaleRva = 0x126500;  // float* (float old[4], const float now[4]): the 2D drawing's scale and offset
constexpr addr_t kHudSystem = static_cast<addr_t>(::kh2coop::offsets::kHudSystem);       // u64: the 2D scene; its view is at +0x30
constexpr addr_t kOffPosition = 0x670;      // actor: float x, y, z, w
constexpr addr_t kOffMatrix = 0x40;         // actor: world matrix, four rows of four floats
constexpr addr_t kListHead = static_cast<addr_t>(::kh2coop::offsets::kListHead);     // u64: our Sora's actor
constexpr addr_t kAddrMenuId = 0x7435D0;    // u8: the open menu, 0xFF = none (tags hide under every menu)
const u8 kTextDrawBytes[15] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x70, 0x18, 0x48, 0x89, 0x78, 0x20};
const u8 kTextLayoutBytes[10] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10};
const u8 kProjectBytes[10] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x40};
const u8 kDrawListBytes[16] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x08, 0x48, 0x89, 0x70, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x40};
const u8 kDrawFadeBytes[15] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0x8B, 0x89, 0x08, 0x01, 0x00, 0x00};
const u8 kDrawScaleBytes[10] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20};

using TextDrawFn = void(__fastcall*)(void*, int, int, u32);
using TextLayoutFn = void*(__fastcall*)(void*, int, const u8*, int, int);
constexpr addr_t kLayoutWidth = 0x70;  // a text layout: its width in 2D units
using ProjectFn = float*(__fastcall*)(const float*, addr_t);
using DrawListFn = void(__fastcall*)(void*);
using DrawScaleFn = float*(__fastcall*)(float*, const float*);

constexpr int kFontSize = 0x18;   // the marker texts' own size is 0x1E
constexpr int kTagSize = 0x08;    // small and a little see-through: there when you look for it, not in the way of a
constexpr u32 kTagAlpha = 0x60;   // fight (0x80 = opaque)
constexpr addr_t kCameraPlace = 0x718C60 + 0x18;  // float x, y, z: where the camera is (VERIFIED_OFFSETS, "camera object")
constexpr u32 kTagShadow = 0x70;  // how dark, under a tag that is all there
constexpr u32 kNameLight = 0x48;  // on a bar the name is a lighter shade of the player's colour
constexpr int kNameUp = 5;        // from the bar's middle to the text's top
constexpr float kBarLeast = 40.0f;  // a short name's bar is as wide as this
constexpr int kAlignCenter = 2;   // centered on x
constexpr float kAboveHead = 190.0f;  // world units over the actor's feet (y is down)
constexpr int kSendEveryFrames = 180;
constexpr int kReadEveryFrames = 120;
constexpr u32 kNameTimeoutMs = 15000;  // a name not heard this long is dropped (that player left)

// The game's colors are A B G R, alpha 0x80 = opaque. The lock-on colors, made a little lighter for text.
const u32 kColors[kPartyPlayerCount] = {0x804848FFu, 0x80FF8C28u, 0x8028E0FFu, 0x80FF30C8u, 0x802090FFu, 0x80C86EFFu};

struct Name {
    u8 text[kNameBytes + 1];  // the game's encoding, 0-ended
    u32 heardMs;
};

struct Tag {
    alignas(16) u8 layout[0x100];  // the game's text layout (0x90 bytes used)
    int x, y;      // with a bar: the name's left end, else its middle
    u32 color;
    int middle;    // over the head: where the bar's middle goes
    float part;    // how much of it shows (NameTagPart)
};

bool g_ready = false;   // the game code looks as expected
bool g_shown = false;   // NAME_TAGS = 1
unsigned g_frame = 0;
Name g_names[kPartyPlayerCount] = {};
u8 g_fallback[kPartyPlayerCount][16] = {};  // "Player N"
char g_incoming[kPartyPlayerCount][kNameBytes] = {};  // a packet's name, taken in the frame
volatile LONG g_incomingNew[kPartyPlayerCount] = {};
Tag g_tags[kPartyPlayerCount] = {};
volatile LONG g_tagCount = 0;     // tags queued for the next text draw
bool g_onBars = false;            // they are drawn with their bars (name_tag_bars.cpp), not with the game's text
u8 g_tagState[kPartyPlayerCount] = {};  // what the log last said about each tag (LogTag)

// Screen text lines (ScreenTextSet): the encoded text outlives the frame (the layout keeps a pointer to it); the layout
// is built again every co-op frame, as the tags' are.
struct ScreenLine {
    alignas(16) u8 layout[0x100];
    u8 text[72];
    int x, y, size, align;
    u32 color;
    int menuTextY;     // over 0: drawn over the menu, right after its own text at (x, menuTextY); or kScreenTextAlways, kScreenTextByCaller
    bool used;
    bool shown;        // laid out for this frame's draw
    LONG drawnFrame;   // (over the menu, or always)
};
ScreenLine g_lines[kScreenTextSlots] = {};
constexpr int kMenuTextNear = 8;  // how far the menu's text may be from where a line expects it
volatile LONG g_linesQueued = 0;  // lines with a fresh layout for the next text draw
volatile LONG g_queuedFrame = -1;
volatile LONG g_drawnFrame = -1;
TextDrawFn g_realTextDraw = nullptr;
DrawListFn g_realDrawList = nullptr;
DrawListFn g_realDrawFade = nullptr;
bool g_scaleOk = false;  // the 2D scale's function is the one we know

// Game text: A-Z 0x2E.., a-z 0x9A.., 0-9 0x90.., space 1, '!' 0x48, '?' 0x49 (the font drawn for codes 0x2B-0x6A).
// Other characters are left out (a run of them is one space).
int Encode(const char* in, u8* out, int room) {
    int n = 0;
    bool gap = false;
    for (const char* c = in; *c && n < room; ++c) {
        const char ch = *c;
        u8 b = 0;
        if (ch >= 'A' && ch <= 'Z') b = static_cast<u8>(0x2E + (ch - 'A'));
        else if (ch >= 'a' && ch <= 'z') b = static_cast<u8>(0x9A + (ch - 'a'));
        else if (ch >= '0' && ch <= '9') b = static_cast<u8>(0x90 + (ch - '0'));
        else if (ch == '!') b = 0x48;
        else if (ch == '?') b = 0x49;
        if (b) {
            if (gap && n > 0 && n < room - 1) out[n++] = 1;
            gap = false;
            out[n++] = b;
        } else {
            gap = true;
        }
    }
    out[n] = 0;
    return n;
}

// Our own name when it has letters the font can show (the second game's name, NAME, the Steam name); false with
// out[0] = 0 when it has none (a Japanese, Arabic or emoji-only Steam name): the menus then keep the character's name,
// while the tags call us "Player N" (OwnName).
bool OwnRealName(char* out, int size) {
    out[0] = 0;
    // The second game on a PC: the name its party knows it by (the first game's + " 2", second_game.cpp), as the lobby shows
    // it. Its settings are a copy of the first game's, NAME too, and it has no Steam name of its own.
    if (NetLinkIsGuest() && SettingText("KH2COOP_GUEST_NAME", out, static_cast<unsigned>(size)) && out[0]) {
        // Only when the first game's part has letters the font can show: else the tag would be a bare " 2".
        char first[64];
        std::snprintf(first, sizeof(first), "%s", out);
        const std::size_t n = std::strlen(first);
        if (n > 2 && std::strcmp(first + n - 2, " 2") == 0) first[n - 2] = 0;
        char probe[kNameBytes + 1];
        if (Encode(first, reinterpret_cast<u8*>(probe), kNameBytes) != 0) return true;
        out[0] = 0;
    }
    // NAME in kh2coop_player.ini first (any player, Steam or not), then the Steam name
    if (!SettingText("KH2COOP_NAME", out, static_cast<unsigned>(size)) || !out[0]) {
        out[0] = 0;
        SteamPartySelfName(out, size);
    }
    char probe[kNameBytes + 1];
    if (!out[0] || Encode(out, reinterpret_cast<u8*>(probe), kNameBytes) == 0) {  // nothing the font can show
        out[0] = 0;
        return false;
    }
    return true;
}

void OwnName(char* out, int size) {
    if (!OwnRealName(out, size)) std::snprintf(out, size, "Player %u", NetLinkPlayerId() + 1);
}

template <typename T>
T Read(addr_t a) {
    return *reinterpret_cast<const T*>(a);
}

template <typename T>
T Fn(addr_t rva) {
    return reinterpret_cast<T>(GameBase() + rva);
}

bool CodeIs(addr_t rva, const u8* bytes, std::size_t n) {
    return kh2coop::ExeCodeIs(rva, bytes, n);
}

// The screen text's characters: the tags' set and the menu font's signs (native_config.cpp, tools/build_keyblade_data.py);
// a space stays a space (columns are placed by x, not by spaces).
int EncodeScreen(const char* in, u8* out, int room) {
    int n = 0;
    for (const char* c = in; *c && n < room - 1; ++c) {
        const char ch = *c;
        unsigned sign = 0;
        if (const u8 button = ButtonSignAt(c, sign); button && n + 2 < room) {
            out[n++] = kButtonSignByte;
            out[n++] = button;
            c += sign - 1;
            continue;
        }
        u8 b = 0;
        if (ch >= 'A' && ch <= 'Z') b = static_cast<u8>(0x2E + (ch - 'A'));
        else if (ch >= 'a' && ch <= 'z') b = static_cast<u8>(0x9A + (ch - 'a'));
        else if (ch >= '0' && ch <= '9') b = static_cast<u8>(0x90 + (ch - '0'));
        else if (ch == ' ') b = 1;
        else if (ch == '!') b = 0x48;
        else if (ch == '?') b = 0x49;
        else if (ch == '.') b = 0x4F;
        else if (ch == '-') b = 0x54;
        else if (ch == '/') b = 0x4B;
        else if (ch == ',') b = 0x50;
        else if (ch == ':') b = 0x52;
        else if (ch == '(') b = 0x5A;
        else if (ch == ')') b = 0x5B;
        else if (ch == '\'') b = 0xEC;
        if (b) out[n++] = b;
    }
    out[n] = 0;
    return n;
}

void __fastcall HookTextDraw(void* layout, int x, int y, u32 color) {
    const LONG queued = g_queuedFrame;
    if (queued >= 0 && queued != g_drawnFrame) {
        g_drawnFrame = queued;
        const LONG count = g_tagCount;
        for (LONG i = 0; i < count && !g_onBars; ++i) g_realTextDraw(g_tags[i].layout, g_tags[i].x, g_tags[i].y, g_tags[i].color);
        if (g_linesQueued)
            for (const ScreenLine& line : g_lines)
                if (line.shown && !line.menuTextY) g_realTextDraw(const_cast<u8*>(line.layout), line.x, line.y, line.color);
    }
    g_realTextDraw(layout, x, y, color);
    if (!g_linesQueued || queued < 0) return;
    // The menu draws in order, its panels over earlier text: a line of the menu's goes with the text it belongs to.
    for (ScreenLine& line : g_lines) {
        if (!line.shown || line.menuTextY <= 0 || line.drawnFrame == queued) continue;
        if (std::abs(x - line.x) > kMenuTextNear || std::abs(y - line.menuTextY) > kMenuTextNear) continue;
        line.drawnFrame = queued;
        g_realTextDraw(line.layout, x, line.y, line.color);
    }
}

// The lines of one kind (kScreenTextAlways, kScreenTextOverFade), once a frame.
void DrawLinesOf(int kind) {
    const LONG queued = g_queuedFrame;
    if (!g_linesQueued || !g_scaleOk || queued < 0) return;
    const float ours[4] = {1.0f};  // the list's own, put back when it was done
    float before[4], after[4];
    bool set = false;
    for (ScreenLine& line : g_lines) {
        if (!line.shown || line.menuTextY != kind || line.drawnFrame == queued) continue;
        line.drawnFrame = queued;
        if (!set) Fn<DrawScaleFn>(kDrawScaleRva)(before, ours);
        set = true;
        g_realTextDraw(line.layout, line.x, line.y, line.color);
    }
    if (set) Fn<DrawScaleFn>(kDrawScaleRva)(after, before);
}

void __fastcall HookDrawList(void* task) {
    const bool coop = CoopOn();  // off: the plain game and the title, where only a message may be up
    if (!coop || !LiveMenuHidesList(reinterpret_cast<addr_t>(task))) g_realDrawList(task);
    if (coop) DrawLinesOf(kScreenTextAlways);
    NoticeAfterList();
}

void __fastcall HookDrawFade(void* fade) {
    g_realDrawFade(fade);
    if (reinterpret_cast<addr_t>(fade) == GameBase() + offsets::kFade) DrawLinesOf(kScreenTextOverFade);
}

// The other player's copy in this game: the party's actor for that player, or (two players, and the party's
// canonical peer) the puppet's copy.
addr_t CopyOf(unsigned id) {
    if (!PartyPlayersEnabled()) return ProxyCloneActor();
    if (static_cast<int>(id) == PartyPlayersCanonicalPeer()) return ProxyCloneActor();
    return PartyPlayerForPeer(id);
}

void Send() {
    NamePacket p{};
    p.tag = kTag;
    p.version = kWireVersion;
    p.build = NetLinkBuild();
    OwnName(p.name, kNameBytes);
    p.name[kNameBytes - 1] = 0;
    NetLinkSendRaw(&p, static_cast<int>(sizeof(p)));
}

// One line when a player's tag is first drawn, and when their copy is hidden or shown again (a camera that only turns
// away says nothing).
void LogTag(unsigned id, bool drawn, bool hidden) {
    enum : u8 { kNone, kDrawn, kHidden, kOverHidden };
    u8 state = kNone;
    if (hidden) state = drawn ? kOverHidden : kHidden;
    else if (drawn) state = kDrawn;
    else if (g_tagState[id] < kHidden) return;
    if (state == g_tagState[id]) return;
    g_tagState[id] = state;
    static int logged = 0;
    if (logged++ >= 100) return;
    static const char* const kSays[] = {"copy shown again", "tag drawn", "copy hidden: no tag", "tag drawn over its hidden copy"};
    LogLine("name tags: P%u's %s", id + 1, kSays[state]);
}

// The letters stay a little stronger than their bar, so a faint tag can still be read.
u32 Through(u32 alpha, float part) { return static_cast<u32>(static_cast<float>(alpha) * (0.15f + 0.85f * part)); }

// The names on their bars, with a shadow: called when the bars have been drawn.
void DrawOnBars() {
    for (LONG i = 0; i < g_tagCount; ++i) {
        Tag& tag = g_tags[i];
        g_realTextDraw(tag.layout, tag.x + 1, tag.y + 1, Through(kTagShadow, tag.part) << 24);
        g_realTextDraw(tag.layout, tag.x, tag.y, tag.color);
    }
}

int TagWidth(const Tag& tag) { return Read<std::int32_t>(reinterpret_cast<addr_t>(tag.layout) + kLayoutWidth); }

// A bar under each queued name; without bars the names stay as they are, in the middle over the head.
void PutOnBars() {
    NameTagBar bars[kPartyPlayerCount];
    int left[kPartyPlayerCount] = {};
    for (LONG i = 0; i < g_tagCount; ++i) {
        const Tag& tag = g_tags[i];
        const float text = static_cast<float>(TagWidth(tag));
        const float wide = std::max(kBarLeast, kTagBarRound + text + kTagBarFade);
        bars[i] = {tag.x - static_cast<int>(wide / 2), tag.middle, wide, tag.color, tag.part};
        left[i] = bars[i].left + static_cast<int>(kTagBarRound);
    }
    g_onBars = NameTagBarsShow(bars, g_tagCount, &DrawOnBars);
    if (!g_onBars) return;
    for (LONG i = 0; i < g_tagCount; ++i) {
        Tag& tag = g_tags[i];
        // the game draws a centred line half its width to the left of x
        tag.x = left[i] + TagWidth(tag) / 2;
        tag.y = tag.middle - kNameUp;
        u32 light = Through(0x80, tag.part) << 24;
        for (int s = 0; s < 24; s += 8) light |= std::min(0xFFu, (tag.color >> s & 0xFF) + kNameLight) << s;
        tag.color = light;
    }
}

void QueueTags() {
    const addr_t scene = Read<addr_t>(GameBase() + kHudSystem);
    const addr_t sora = Read<addr_t>(GameBase() + kListHead);
    if (!scene || !sora) {
        g_tagCount = 0;
        return;
    }
    const unsigned me = NetLinkPlayerId();
    const u32 now = NetLinkNowMs();
    const u8 world = Read<u8>(GameBase() + ::kh2coop::offsets::kNow);
    const u8 room = Read<u8>(GameBase() + ::kh2coop::offsets::kNow + 1);
    LONG count = 0;
    for (unsigned id = 0; id < kPartyPlayerCount; ++id) {
        if (id == me) continue;
        PeerPose pose{};
        if (!NetLinkPlayerNow(id, pose)) continue;
        const addr_t actor = CopyOf(id);
        if (!actor) continue;
        const bool hidden = ProxyCopyHidden(actor);
        if (!NameTagShown(pose.hasActor, pose.world, pose.room, world, room, hidden)) {
            LogTag(id, false, hidden);
            continue;
        }
        const Name& name = g_names[id];
        const bool heard = name.heardMs && now - name.heardMs <= kNameTimeoutMs && name.text[0];
        const u8* text = heard ? name.text : g_fallback[id];  // both outlive the frame: the layout keeps the pointer
        alignas(16) float pos[4];
        const float* place = ShownPlace(reinterpret_cast<const float*>(actor + kOffPosition),
                                        reinterpret_cast<const float*>(actor + kOffMatrix));
        for (int k = 0; k < 3; ++k) pos[k] = place[k];
        pos[1] -= kAboveHead;
        pos[3] = 1.0f;
        const float* screen = Fn<ProjectFn>(kProjectRva)(pos, scene + 0x30);
        if (!screen || !(screen[2] > 0.0f)) continue;  // behind the camera
        Tag& tag = g_tags[count];
        Fn<TextLayoutFn>(kTextLayoutRva)(tag.layout, 0, text, kTagSize, kAlignCenter);
        tag.x = static_cast<int>(screen[0]);
        tag.y = static_cast<int>(screen[1]) + kFontSize - kTagSize;  // y is the text's top: just over the head
        tag.middle = tag.y + kNameUp;
        const auto* camera = reinterpret_cast<const float*>(GameBase() + kCameraPlace);
        tag.part = NameTagPart(std::hypot(pos[0] - camera[0], pos[1] - camera[1], pos[2] - camera[2]));
        tag.color = (kColors[id] & 0x00FFFFFFu) | Through(kTagAlpha, tag.part) << 24;
        ++count;
        LogTag(id, true, hidden);
    }
    g_tagCount = count;
}

}  // namespace

void NameTagsInit() {
    static bool hooked = false;  // once per process
    g_ready = CodeIs(kTextLayoutRva, kTextLayoutBytes, sizeof kTextLayoutBytes) &&
              CodeIs(kProjectRva, kProjectBytes, sizeof kProjectBytes);
    if (g_ready && !hooked)
        hooked = InstallHook(kTextDrawRva, kTextDrawBytes, sizeof kTextDrawBytes, reinterpret_cast<void*>(&HookTextDraw),
                             reinterpret_cast<void**>(&g_realTextDraw), "text draw (name tags)");
    g_ready = g_ready && hooked;
    g_scaleOk = g_ready && CodeIs(kDrawScaleRva, kDrawScaleBytes, sizeof kDrawScaleBytes);
    if (!g_realDrawList)  // the live menu's too, so also without the text
        InstallHookAlways(kDrawListRva, kDrawListBytes, sizeof kDrawListBytes, reinterpret_cast<void*>(&HookDrawList),
                          reinterpret_cast<void**>(&g_realDrawList), "2D list (screen text, no fight display behind a live menu)");
    if (!g_realDrawFade)
        InstallHook(kDrawFadeRva, kDrawFadeBytes, sizeof kDrawFadeBytes, reinterpret_cast<void*>(&HookDrawFade),
                    reinterpret_cast<void**>(&g_realDrawFade), "fade (screen text over the white)");
    g_shown = SettingInt("KH2COOP_NAME_TAGS", kNameTagsDefault) == 1;
    std::memset(g_names, 0, sizeof(g_names));
    std::memset(g_tagState, 0, sizeof(g_tagState));
    for (unsigned id = 0; id < kPartyPlayerCount; ++id) {
        char plain[16];
        std::snprintf(plain, sizeof(plain), "Player %u", id + 1);
        Encode(plain, g_fallback[id], 15);
        g_incomingNew[id] = 0;
    }
    g_tagCount = 0;
    LogLine("name tags: %s", !g_ready ? "off: the game's text code is not as expected"
                             : g_shown ? "on: the other players' names over their Soras (NAME_TAGS=1)"
                                       : "off (NAME_TAGS=0); our name is still sent");
}

void NameTagsFrame() {
    ++g_frame;
    if (g_frame % kSendEveryFrames == 1) Send();
    for (unsigned id = 0; id < kPartyPlayerCount; ++id) {
        if (!InterlockedExchange(&g_incomingNew[id], 0)) continue;
        char plain[kNameBytes];
        std::memcpy(plain, g_incoming[id], sizeof(plain));
        plain[kNameBytes - 1] = 0;
        Name& name = g_names[id];
        u8 text[kNameBytes + 1];
        Encode(plain, text, 16);
        if (!text[0]) continue;
        const bool changed = std::memcmp(text, name.text, sizeof(text)) != 0;
        std::memcpy(name.text, text, sizeof(text));
        name.heardMs = NetLinkNowMs() | 1u;
        static int logged = 0;
        if (changed && logged++ < 16) LogLine("name tags: P%u is %s", id + 1, NameForLog(plain));
    }
    if (!g_ready) return;
    if (g_frame % kReadEveryFrames == 0) {
        int saved = SavedPlayerSettingInt("NAME_TAGS", -1);
        const bool shown = (saved < 0 ? SettingInt("KH2COOP_NAME_TAGS", kNameTagsDefault) : saved) == 1;
        if (shown != g_shown) LogLine("name tags: %s", shown ? "on" : "off");
        g_shown = shown;
    }
    // Nothing of the field's over a menu (tags showed through the pause pages), and nothing of a menu's over the field.
    const bool inMenu = Read<u8>(GameBase() + kAddrMenuId) != 0xFF;
    if (g_shown && !inMenu) QueueTags();
    else g_tagCount = 0;
    PutOnBars();
    LONG lines = 0;
    for (ScreenLine& line : g_lines) {
        line.shown = line.used && (line.menuTextY == kScreenTextAlways || line.menuTextY == kScreenTextOverFade ||
                                   (line.menuTextY == kScreenTextByCaller ? !inMenu : (line.menuTextY != 0) == inMenu));
        if (!line.shown) continue;
        Fn<TextLayoutFn>(kTextLayoutRva)(line.layout, 0, line.text, line.size, line.align);
        ++lines;
    }
    g_linesQueued = lines;
    if (g_tagCount || lines) g_queuedFrame = static_cast<LONG>(g_frame & 0x3FFFFFFF);
}

bool NameTagsOwnRealName(char* out, int size) {
    if (!out || size <= 0) return false;
    return OwnRealName(out, size);
}

void NameTagsPlayerName(unsigned playerId, char* out, int size) {
    if (!out || size <= 0) return;
    out[0] = 0;
    if (playerId == NetLinkPlayerId()) {
        OwnName(out, size);
        return;
    }
    if (playerId >= kPartyPlayerCount) return;
    const Name& name = g_names[playerId];
    const bool heard = name.heardMs && NetLinkNowMs() - name.heardMs <= kNameTimeoutMs && name.text[0];
    if (heard) {
        // back from the game's codes to ASCII (Encode's set: letters, digits, space)
        int n = 0;
        for (const u8* c = name.text; *c && n < size - 1; ++c) {
            const u8 b = *c;
            char ch = 0;
            if (b >= 0x2E && b < 0x2E + 26) ch = static_cast<char>('A' + (b - 0x2E));
            else if (b >= 0x9A && b < 0x9A + 26) ch = static_cast<char>('a' + (b - 0x9A));
            else if (b >= 0x90 && b < 0x9A) ch = static_cast<char>('0' + (b - 0x90));
            else if (b == 1) ch = ' ';
            else if (b == 0x48) ch = '!';
            else if (b == 0x49) ch = '?';
            if (ch) out[n++] = ch;
        }
        out[n] = 0;
        if (n) return;
    }
    std::snprintf(out, size, "Player %u", playerId + 1);
}

std::uint32_t NameTagsPlayerColor(unsigned playerId) {
    return playerId < kPartyPlayerCount ? kColors[playerId] : 0x80E0E0E0u;
}

void ScreenTextSet(int slot, const char* plain, int x, int y, std::uint32_t color, int size, int align, int menuTextY) {
    if (slot < 0 || slot >= kScreenTextSlots || !plain || !g_ready) return;
    ScreenLine& line = g_lines[slot];
    if (EncodeScreen(plain, line.text, static_cast<int>(sizeof(line.text))) == 0) {
        line.used = false;
        return;
    }
    line.x = x;
    line.y = y;
    line.size = size > 0 ? size : kFontSize;
    line.align = align;
    line.color = color;
    line.menuTextY = menuTextY;
    line.used = true;
}

void ScreenTextClear(int first, int count) {
    for (int i = first; i < first + count && i < kScreenTextSlots; ++i)
        if (i >= 0) g_lines[i].used = g_lines[i].shown = false;
}

float ScreenTextMake(ScreenTextLine& line, const char* plain, int size, int align) {
    line.layout[0] = 0;
    line.text[0] = 0;
    if (!g_ready || !plain || EncodeScreen(plain, line.text, static_cast<int>(sizeof(line.text))) == 0) return 0;
    Fn<TextLayoutFn>(kTextLayoutRva)(line.layout, 0, line.text, size, align);
    return static_cast<float>(Read<std::int32_t>(reinterpret_cast<addr_t>(line.layout) + kLayoutWidth));
}

void ScreenTextDraw(ScreenTextLine& line) {
    if (line.text[0] && g_realTextDraw) g_realTextDraw(line.layout, line.x, line.y, line.color);
}

bool ScreenTextDrawOver(ScreenTextLine* lines, int count, std::uint32_t edge) {
    if (!g_realTextDraw || !g_scaleOk) return false;
    const float ours[4] = {1.0f};  // the list's own, put back when it was done
    float before[4], after[4];
    Fn<DrawScaleFn>(kDrawScaleRva)(before, ours);
    static constexpr int kAround[][2] = {{-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
    for (int i = 0; i < count; ++i) {
        ScreenTextLine& line = lines[i];
        for (const auto& [dx, dy] : kAround) g_realTextDraw(line.layout, line.x + dx, line.y + dy, edge);
        g_realTextDraw(line.layout, line.x, line.y, line.color);
    }
    Fn<DrawScaleFn>(kDrawScaleRva)(after, before);
    return true;
}

void ScreenTextDrawNow(int slot) {
    if (slot < 0 || slot >= kScreenTextSlots || !g_realTextDraw) return;
    ScreenLine& line = g_lines[slot];
    if (line.shown && line.menuTextY == kScreenTextByCaller) g_realTextDraw(line.layout, line.x, line.y, line.color);
}

void NameTagsOnPacket(const char* buf, int n) {
    if (n != static_cast<int>(sizeof(NamePacket))) return;
    NamePacket p;
    std::memcpy(&p, buf, sizeof(p));
    if (p.version != kWireVersion || p.build != NetLinkBuild()) return;
    const unsigned sender = NetLinkReceivePlayerId();
    if (sender >= kPartyPlayerCount || sender == NetLinkPlayerId()) return;
    char name[kNameBytes + 1] = {};  // the packet's name fills its place without an ending zero
    std::memcpy(name, p.name, kNameBytes);
    RememberName(static_cast<int>(sender), name);
    std::memcpy(g_incoming[sender], p.name, kNameBytes);
    InterlockedExchange(&g_incomingNew[sender], 1);
}

}  // namespace kh2coop
