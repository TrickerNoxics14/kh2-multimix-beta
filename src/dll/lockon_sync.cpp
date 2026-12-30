// Lock-on colors.
//
// Every player's target marker (the ring the game draws on the enemy it aims at, and the lock-on one) has that
// player's color, and every game also draws the other players' markers on the enemies they target.
//
// The game keeps our Sora's target in a record (Sora actor + 0xDC8): state (0 none, 1 auto target, 2 lock-on), the
// target (handle, point), and the marker it shows, a dk::LockOn from a pool of 34 (exe+0xABE8A0). The marker's
// sprite multiplies its animation colors by four floats when bit 4 of its animation flags is set (the game's own
// tint, exe+0x1931B0); the ring's texture is yellow, so a tint can take a color only out of what the texture has.
//
// Each game sends its target ("KH2l", 20 times a second) as the host's enemy number and room instance (the keys
// world sync already uses for reaction commands). Every other game finds its own copy of that enemy, takes a marker
// of the same style from the game's pool, places it on that enemy every frame with the game's own calls and tints it
// with the sender's color. A marker the game showed us is tinted with our own color.

#include "lockon_sync.hpp"

#include <windows.h>

#include <cstdint>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "party_link.hpp"
#include "puppet.hpp"
#include "world_sync.hpp"
#include "offsets.hpp"

namespace kh2coop {

namespace {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using addr_t = std::uintptr_t;

// ---- Wire format ---------------------------------------------------------------------------------------------

constexpr u32 kMagic = 0x6C32484B;  // "KH2l"
constexpr u16 kVersion = 1;

#pragma pack(push, 1)
struct Packet {
    u32 magic;
    u16 version;
    u32 build;
    u32 seq;
    u8 state;      // 0 no target, 1 auto target, 2 lock-on
    u8 point;      // the target point the game aims at on that enemy
    u16 style;     // the marker's animation (dk::LockOn +0x210)
    u16 netId;     // the host's number for the enemy (world sync)
    u16 instance;  // the host's room instance
    u16 room;
    u16 epoch;     // new each time the sender starts or changes role: its seq starts again
};
#pragma pack(pop)
static_assert(sizeof(Packet) == 26, "KH2l packet must stay 26 bytes");

// ---- Game addresses (relative to the exe base) ---------------------------------------------------------------

constexpr addr_t kListHead = static_cast<addr_t>(::kh2coop::offsets::kListHead);  // u64: our Sora's actor
constexpr addr_t kNow = static_cast<addr_t>(::kh2coop::offsets::kNow);      // u16 room id
constexpr addr_t kPool = 0xABE8A0;     // u64: the dk::LockOn pool
constexpr addr_t kPoolFree = 0x11A18;  // i32 in the pool: free markers
constexpr addr_t kPoolStack = 0x11990; // i32[34] in the pool: indices of the free markers
constexpr addr_t kMarkerSize = 0x848;
constexpr int kPoolMarkers = 34;
constexpr int kPoolKeep = 8;  // markers left in the pool for the game's own

constexpr addr_t kTargetRecord = 0xDC8;  // actor -> target record
constexpr addr_t kRecState = 0x00;       // i32
constexpr addr_t kRecHandle = 0x04;      // i32 target handle, then i32 point
constexpr addr_t kRecMarker = 0x18;      // dk::LockOn*
constexpr addr_t kRecOwner = 0x38;       // the record's actor

constexpr addr_t kMarkerStyle = 0x210;  // i32: the marker's animation
constexpr addr_t kMarkerSequence = 0x1D4;  // i32: the animation it plays now (the end one, style - 1, once freed)
constexpr addr_t kMarkerAnim = 0x20;    // the main sprite's animation
constexpr addr_t kMarkerChild = 0x218;  // dk::Sprite3D drawn with it
constexpr addr_t kAnimFlags = 0xE8;     // u32; bit 4: multiply the colors by the tint
constexpr addr_t kAnimTint = 0x15C;     // float r, g, b, a
constexpr u32 kTintBit = 4;

constexpr addr_t kActorFlags6C8 = 0x6C8;  // bit 1 with HP left: the game shows the marker's gauge part
constexpr addr_t kActorHpA = 0xD1C;
constexpr addr_t kActorHpB = 0xD20;

constexpr addr_t kAllocRva = 0x17C570;     // dk::LockOn* (int style)
constexpr addr_t kFreeRva = 0x17BFE0;      // void (dk::LockOn*): plays its end, then the game returns it
constexpr addr_t kPlaceRva = 0x17C520;     // void (dk::LockOn*, const float pos[4]) (vtable slot 6)
constexpr addr_t kGaugeRva = 0x17BF20;     // void (dk::LockOn*, bool)
constexpr addr_t kListedRva = 0x166E20;    // bool (dk::Obj2D*): in the game's 2D object list
constexpr addr_t kInfoOfRva = 0x3BEE60;    // void (target info*, actor, int point)
constexpr addr_t kInfoPosRva = 0x3BDDE0;   // float* (target info*, float out[4])
constexpr addr_t kHandleRva = 0x4AD270;    // actor (int handle)
constexpr addr_t kLiveRva = 0x3BA720;      // uint8 (actor)
constexpr addr_t kRecordMarkerRva = 0x3DD770;  // void (target record*): the game makes / places the record's marker
constexpr addr_t kSequenceRva = 0x16B270;      // void (dk::Sprite*, int): plays that animation from its start

const u8 kAllocBytes[9] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x4C, 0x8B, 0x05};
const u8 kFreeBytes[9] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9};
const u8 kPlaceBytes[10] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20};
const u8 kGaugeBytes[11] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57};
const u8 kListedBytes[10] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20};
const u8 kInfoOfBytes[11] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57};
const u8 kInfoPosBytes[6] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x50};
const u8 kHandleBytes[7] = {0x85, 0xC9, 0x75, 0x03, 0x33, 0xC0, 0xC3};
const u8 kRecordMarkerBytes[10] = {0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x30};
const u8 kSequenceBytes[12] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0x89, 0x91, 0xD4};

using AllocFn = addr_t(__fastcall*)(int);
using MarkerFn = void(__fastcall*)(addr_t);
using PlaceFn = void(__fastcall*)(addr_t, const float*);
using GaugeFn = void(__fastcall*)(addr_t, bool);
using ListedFn = bool(__fastcall*)(addr_t);
using InfoOfFn = void(__fastcall*)(void*, addr_t, int);
using InfoPosFn = float*(__fastcall*)(void*, float*);
using HandleFn = addr_t(__fastcall*)(int);
using LiveFn = u8(__fastcall*)(addr_t);
using RecordFn = void(__fastcall*)(addr_t);
using SequenceFn = void(__fastcall*)(addr_t, int);

template <typename T>
T Fn(addr_t rva) {
    return reinterpret_cast<T>(GameBase() + rva);
}

// The players' colors (P1..P6), as multipliers of the marker's own colors (each at most 255/160: the brightest
// animation color is 160 of 255). No green: the reaction command prompt is green, so six players are red, blue,
// yellow, purple, orange and pink (name_tags.cpp has the same).
// The usual auto-target ring (style 5) is drawn from a yellow part of the texture that has no blue, so no multiplier
// makes it blue or purple; its twin, style 1 (the game's ring for a target's other points), and the lock-on styles
// (0x17 / 0x1B) are drawn from paler parts that take every color. A colored player's style 5 is shown as style 1.
struct Tint {
    float r, g, b;
};
constexpr Tint kColors[kPartyPlayerCount] = {
    {1.55f, 0.22f, 0.18f},  // P1 red
    {0.12f, 0.55f, 1.59f},  // P2 blue
    {1.00f, 1.00f, 1.00f},  // P3 the game's own yellow (style 5 stays)
    {0.75f, 0.05f, 1.59f},  // P4 purple
    {1.55f, 0.60f, 0.05f},  // P5 orange: red and green channels only, so the pale ring parts take it without any blue
    {1.59f, 0.35f, 1.10f},  // P6 pink: red with half as much blue (P4's purple is mostly blue)
};
static_assert(kPartyPlayerCount == 6, "lock-on colors: add or remove a color above when the party size changes");
constexpr int kDebugTint = kPartyPlayerCount;  // testing only: the "locktint" colors
Tint g_debugTint{1.0f, 1.0f, 1.0f};

constexpr u32 kPeerTimeoutMs = 750;

// The game's own target marker styles (FUN_1403dd770): 1 / 5 auto target, 0x17 / 0x1B lock-on. Any other value
// (a packet from another build, a typo in a debug command) is refused: style 0, for one, makes a marker that never
// joins the game's 2D list and so never goes back to the pool.
bool ValidStyle(int style) { return style == 1 || style == 5 || style == 0x17 || style == 0x1B; }
constexpr int kFadeFrames = 45;  // a freed marker plays its end this long at most; it keeps its color meanwhile

// ---- State ---------------------------------------------------------------------------------------------------

bool g_on = false;
bool g_host = false;
unsigned g_frame = 0;
u32 g_seq = 0;
Packet g_sent{};
unsigned g_sentFrame = 0;
u16 g_room = 0;

struct Peer {
    Packet p{};
    u32 ms = 0;
    addr_t marker = 0;  // the marker we show for that player
    int style = -1;
};
Peer g_peers[kPartyPlayerCount];

struct Fading {
    addr_t marker = 0;
    int tint = -1;
    int frames = 0;
    int ending = -1;  // the end animation it plays (+0x1D4); another value: the pool gave it to someone else
};
Fading g_fading[16];  // every other player's marker, ours and the test gallery's fading at once

addr_t g_ownMarker = 0;  // the marker the game shows for our target, last frame

addr_t g_gallery[4] = {};
int g_galleryTint = -1;
u32 g_galleryStyles = 0xFFFFFFFFu;               // 0xFF bytes: no marker
volatile long g_galleryAsk = 0;                  // a debug command is waiting for the game thread
volatile long g_galleryAskStyles = -1, g_galleryAskTint = -1;

u16 g_epoch = 0;

u32 g_shown = 0, g_noActor = 0, g_poolLow = 0, g_lost = 0, g_badStyle = 0;

// ---- Reads ---------------------------------------------------------------------------------------------------

template <typename T>
T Read(addr_t a) {
    return *reinterpret_cast<const T*>(a);
}

u16 Room() { return Read<u16>(GameBase() + kNow); }

addr_t Pool() { return Read<addr_t>(GameBase() + kPool); }

addr_t OurRecord() {
    const addr_t sora = Read<addr_t>(GameBase() + kListHead);
    if (!sora) return 0;
    // For a few frames at a story cutscene's start the player pointer is another object (exe+0x2507090 in the Steam
    // exe), whose +0xDC8 is no target record: our target is read from our field Sora only.
    if (!ProxyIsFieldPlayer(sora)) {
        static int notes = 0;
        if (notes++ < 5)
            LogLine("lock-on sync: the game's player is not our field Sora (exe+0x%llX): no target read",
                static_cast<unsigned long long>(sora - GameBase()));
        return 0;
    }
    const addr_t rec = Read<addr_t>(sora + kTargetRecord);
    if (!rec || Read<addr_t>(rec + kRecOwner) != sora) return 0;
    return rec;
}

// A marker we hold is still ours: in the pool, not returned to it, in the game's 2D list, and not the one the game
// shows for our own target.
bool StillOurs(addr_t marker) {
    const addr_t pool = Pool();
    if (!pool || marker < pool || marker >= pool + kMarkerSize * kPoolMarkers) return false;
    if ((marker - pool) % kMarkerSize != 0) return false;
    const int index = static_cast<int>((marker - pool) / kMarkerSize);
    const int free = Read<int>(pool + kPoolFree);
    for (int i = 0; i < free && i < kPoolMarkers; ++i)
        if (Read<int>(pool + kPoolStack + 4 * i) == index) return false;
    if (!Fn<ListedFn>(kListedRva)(marker)) return false;
    const addr_t rec = OurRecord();
    if (rec && Read<addr_t>(rec + kRecMarker) == marker) return false;
    return true;
}

void TintAnim(addr_t anim, int player) {
    float* tint = reinterpret_cast<float*>(anim + kAnimTint);
    u32* flags = reinterpret_cast<u32*>(anim + kAnimFlags);
    if (player < 0 || player > kDebugTint) {
        if (*flags & kTintBit) {
            tint[0] = tint[1] = tint[2] = tint[3] = 1.0f;
            *flags &= ~kTintBit;
        }
        return;
    }
    const Tint& c = player == kDebugTint ? g_debugTint : kColors[player];
    tint[0] = c.r;
    tint[1] = c.g;
    tint[2] = c.b;
    tint[3] = 1.0f;
    if (c.r == 1.0f && c.g == 1.0f && c.b == 1.0f) *flags &= ~kTintBit;
    else *flags |= kTintBit;
}

void TintMarker(addr_t marker, int player) {
    TintAnim(marker + kMarkerAnim, player);
    if (Fn<ListedFn>(kListedRva)(marker + kMarkerChild)) TintAnim(marker + kMarkerChild + kMarkerAnim, player);
}

// The game's own colors for this player (P3, the white entry).
bool Native(int player) {
    if (player < 0 || player >= kPartyPlayerCount) return true;
    const Tint& c = kColors[player];
    return c.r == 1.0f && c.g == 1.0f && c.b == 1.0f;
}

// The style we show for a target marker of this style and player (see kColors).
int ShownStyle(int style, int player) { return style == 5 && !Native(player) ? 1 : style; }

// Our marker, as the game made it: the style it should have for our color, and our color.
void ColorOwn(addr_t marker, int player) {
    const int style = Read<int>(marker + kMarkerStyle);
    const int want = ShownStyle(style, player);
    if (want != style) {
        Fn<SequenceFn>(kSequenceRva)(marker, want);  // plays that style's animation from its start
        *reinterpret_cast<int*>(marker + kMarkerStyle) = want;  // the game's re-make of the marker reads it
    }
    TintMarker(marker, player);
}

// No fading entry may outlive its marker's owner: called for every marker we take or the game shows for us.
void Unfade(addr_t marker) {
    for (Fading& f : g_fading)
        if (f.marker == marker) f = Fading{};
}

void Fade(addr_t marker, int player) {
    Unfade(marker);
    for (Fading& f : g_fading)
        if (!f.marker) {
            f = Fading{marker, player, kFadeFrames, Read<int>(marker + kMarkerSequence)};
            return;
        }
}

void Release(addr_t& marker, int player) {
    if (marker && StillOurs(marker)) {
        Fn<MarkerFn>(kFreeRva)(marker);
        Fade(marker, player);
    }
    marker = 0;
}

addr_t Take(int style) {
    const addr_t pool = Pool();
    if (!pool || Read<int>(pool + kPoolFree) <= kPoolKeep) {
        ++g_poolLow;
        return 0;
    }
    if (!ValidStyle(style)) {
        ++g_badStyle;
        return 0;
    }
    const addr_t marker = Fn<AllocFn>(kAllocRva)(style);
    if (marker) Unfade(marker);
    return marker;
}

// Places a marker on `actor` at its target `point` as the game does for its own (FUN_1403dd770).
void Place(addr_t marker, addr_t actor, int point, const float* offset = nullptr) {
    alignas(16) u8 info[32] = {};
    Fn<InfoOfFn>(kInfoOfRva)(info, actor, point);
    alignas(16) float pos[4] = {};
    Fn<InfoPosFn>(kInfoPosRva)(info, pos);
    if (offset) {
        pos[0] += offset[0];
        pos[1] += offset[1];
        pos[2] += offset[2];
    }
    Fn<PlaceFn>(kPlaceRva)(marker, pos);
    const bool gauge = ((Read<u32>(actor + kActorFlags6C8) >> 1) & 1) != 0 &&
                       (Read<int>(actor + kActorHpA) > 0 || Read<int>(actor + kActorHpB) > 0);
    Fn<GaugeFn>(kGaugeRva)(marker, gauge);
}

// ---- Our target ----------------------------------------------------------------------------------------------

Packet OurTarget(addr_t& marker) {
    Packet p{};
    marker = 0;
    const addr_t rec = OurRecord();
    if (!rec) return p;
    const int state = Read<int>(rec + kRecState);
    marker = Read<addr_t>(rec + kRecMarker);
    if (state != 1 && state != 2) return p;
    if (!marker) return p;
    const addr_t actor = Fn<HandleFn>(kHandleRva)(Read<int>(rec + kRecHandle));
    if (!actor) return p;
    u16 instance = 0;
    const u16 netId = g_host ? HostWorldNetIdOf(actor, &instance) : HostWorldBoundTo(actor, &instance);
    if (!netId) return p;
    p.state = static_cast<u8>(state);
    p.point = static_cast<u8>(Read<int>(rec + kRecHandle + 4));
    const int style = Read<int>(marker + kMarkerStyle);
    if (!ValidStyle(style)) return p;
    p.style = static_cast<u16>(style);
    p.netId = netId;
    p.instance = instance;
    return p;
}

void Send(const Packet& target) {
    const bool changed = target.state != g_sent.state || target.netId != g_sent.netId ||
                         target.instance != g_sent.instance || target.style != g_sent.style ||
                         target.point != g_sent.point;
    // 20 a second while it changes, else 4 a second
    if (!(changed ? g_frame - g_sentFrame >= 3 : g_frame - g_sentFrame >= 15)) return;
    Packet p = target;
    p.magic = kMagic;
    p.version = kVersion;
    p.build = NetLinkBuild();
    p.seq = ++g_seq;
    p.room = g_room;
    p.epoch = g_epoch;
    NetLinkSendRaw(&p, static_cast<int>(sizeof(p)));
    g_sent = p;
    g_sentFrame = g_frame;
}

// ---- The other players' markers ------------------------------------------------------------------------------

addr_t LocalEnemy(const Packet& p) {
    const addr_t actor = g_host ? HostWorldHostActor(p.netId, p.instance) : HostWorldBoundActor(p.netId, p.instance);
    if (!actor || !Fn<LiveFn>(kLiveRva)(actor)) return 0;
    return actor;
}

void ShowPeer(unsigned id, Peer& peer, u32 now) {
    const bool fresh = peer.ms != 0 && now - peer.ms <= kPeerTimeoutMs;
    addr_t actor = 0;
    if (fresh && peer.p.state != 0 && peer.p.room == g_room) {
        actor = LocalEnemy(peer.p);
        if (!actor) ++g_noActor;
    }
    if (peer.marker && !StillOurs(peer.marker)) {  // the game took it back (a room load)
        peer.marker = 0;
        ++g_lost;
    }
    if (!actor) {
        Release(peer.marker, static_cast<int>(id));
        return;
    }
    const int style = ShownStyle(peer.p.style, static_cast<int>(id));
    if (peer.marker && peer.style != style) Release(peer.marker, static_cast<int>(id));
    if (!peer.marker) {
        peer.marker = Take(style);
        peer.style = style;
        if (!peer.marker) return;
        ++g_shown;
    }
    Place(peer.marker, actor, peer.p.point);
    TintMarker(peer.marker, static_cast<int>(id));
}

void TintFading() {
    for (Fading& f : g_fading) {
        if (!f.marker) continue;
        if (--f.frames <= 0 || !StillOurs(f.marker) || Read<int>(f.marker + kMarkerSequence) != f.ending) {
            f = Fading{};
            continue;
        }
        TintMarker(f.marker, f.tint);
    }
}

void ReleaseAll() {
    for (unsigned id = 0; id < kPartyPlayerCount; ++id) Release(g_peers[id].marker, static_cast<int>(id));
    for (addr_t& m : g_gallery) Release(m, g_galleryTint);
    g_galleryStyles = 0xFFFFFFFFu;
}

void Gallery() {
    if (InterlockedExchange(&g_galleryAsk, 0)) {
        for (addr_t& m : g_gallery) Release(m, g_galleryTint);
        g_galleryStyles = static_cast<u32>(g_galleryAskStyles);
        g_galleryTint = static_cast<int>(g_galleryAskTint);
    }
    if (g_galleryStyles == 0xFFFFFFFFu) return;
    const addr_t sora = Read<addr_t>(GameBase() + kListHead);
    if (!sora) return;
    static const float kOffsets[4][3] = {{-90, -60, 0}, {90, -60, 0}, {-90, -60, 140}, {90, -60, 140}};
    for (int i = 0; i < 4; ++i) {
        const int style = static_cast<int>((g_galleryStyles >> (8 * i)) & 0xFF);
        if (style == 0xFF || !ValidStyle(style)) continue;
        if (g_gallery[i] && !StillOurs(g_gallery[i])) g_gallery[i] = 0;
        if (!g_gallery[i]) {
            g_gallery[i] = Take(style);
            if (!g_gallery[i]) continue;
            LogLine("lock-on sync: debug: marker style %d (0x%X) beside our Sora", style, style);
        }
        Place(g_gallery[i], sora, 0, kOffsets[i]);
        TintMarker(g_gallery[i], g_galleryTint);
    }
}

// Which part of FrameBody runs, for the exception line.
const char* g_stage = "start";

void FrameBody() {
    ++g_frame;
    g_stage = "room";
    const u16 room = Room();
    if (room != g_room) {
        g_stage = "releasing the markers (room change)";
        ReleaseAll();
        g_room = room;
    }
    addr_t own = 0;
    g_stage = "our target";
    const Packet target = OurTarget(own);
    Send(target);
    const int me = static_cast<int>(NetLinkPlayerId());
    if (own) {
        g_stage = "our marker's color";
        Unfade(own);
        ColorOwn(own, me);
    }
    g_stage = "our old marker";
    if (g_ownMarker && g_ownMarker != own && StillOurs(g_ownMarker)) Fade(g_ownMarker, me);  // the game freed it
    g_ownMarker = own;
    const u32 now = NetLinkNowMs();
    g_stage = "other players' markers";
    for (unsigned id = 0; id < kPartyPlayerCount; ++id) {
        if (static_cast<int>(id) == me) continue;
        ShowPeer(id, g_peers[id], now);
    }
    g_stage = "fading markers";
    TintFading();
    g_stage = "gallery";
    Gallery();
    g_stage = "done";
    if (g_frame % 1800 == 0 && (g_shown || g_noActor || g_poolLow || g_lost || g_badStyle))
        LogLine("lock-on sync: other players' markers shown %u, targets not found here (frames) %u, pool low %u, taken back %u, "
            "styles refused %u", g_shown, g_noActor, g_poolLow, g_lost, g_badStyle);
}

// A marker the game makes starts in its own colors (its animation's init, FUN_140192eb0, resets the tint): our record's
// marker takes our color right where the game makes or places it, so not one frame shows the yellow ring.
RecordFn g_realRecordMarker = nullptr;
void __fastcall HookRecordMarker(addr_t rec) {
    g_realRecordMarker(rec);
    if (!g_on) return;
    __try {
        if (rec == OurRecord()) {
            const addr_t marker = Read<addr_t>(rec + kRecMarker);
            if (marker) ColorOwn(marker, static_cast<int>(NetLinkPlayerId()));
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool CodeMatches(addr_t rva, const u8* bytes, std::size_t n, const char* name) {
    if (kh2coop::ExeCodeIs(rva, bytes, n)) return true;
    LogLine("lock-on sync: %s at exe+0x%llX isn't the expected code: off", name, static_cast<unsigned long long>(rva));
    return false;
}

}  // namespace

void LockonSyncSetRole(bool host) {
    if (!g_on) return;
    g_host = host;
    g_seq = 0;
    g_epoch = static_cast<u16>(((GetTickCount64() * 2654435761ull) ^ GetCurrentProcessId()) >> 3) | 1u;
    g_sent = Packet{};
    for (Peer& p : g_peers) {
        p.p = Packet{};
        p.ms = 0;
    }
}

void LockonSyncInit(bool host) {
    g_on = CodeMatches(kAllocRva, kAllocBytes, sizeof kAllocBytes, "marker take") &&
           CodeMatches(kFreeRva, kFreeBytes, sizeof kFreeBytes, "marker end") &&
           CodeMatches(kPlaceRva, kPlaceBytes, sizeof kPlaceBytes, "marker place") &&
           CodeMatches(kGaugeRva, kGaugeBytes, sizeof kGaugeBytes, "marker gauge") &&
           CodeMatches(kListedRva, kListedBytes, sizeof kListedBytes, "2D object listed") &&
           CodeMatches(kInfoOfRva, kInfoOfBytes, sizeof kInfoOfBytes, "target info") &&
           CodeMatches(kInfoPosRva, kInfoPosBytes, sizeof kInfoPosBytes, "target position") &&
           CodeMatches(kHandleRva, kHandleBytes, sizeof kHandleBytes, "handle to actor") &&
           CodeMatches(kSequenceRva, kSequenceBytes, sizeof kSequenceBytes, "sprite animation");
    if (!g_on) return;
    static bool hooked = false;  // once per process
    if (!hooked)
        hooked = InstallHook(kRecordMarkerRva, kRecordMarkerBytes, sizeof kRecordMarkerBytes,
                              reinterpret_cast<void*>(&HookRecordMarker), reinterpret_cast<void**>(&g_realRecordMarker),
                              "target record marker (our marker takes our color at once)");
    LogLine("lock-on sync: on: every player's target marker is shown in every game, in that player's color "
        "(P1 red, P2 blue, P3 yellow, P4 purple, P5 orange, P6 pink)");
    LockonSyncSetRole(host);
}

// The game's 2D object list (walked by kListedRva for every marker we hold) holds freed nodes for a moment while a
// pause menu builds or tears down its sprites (for example the combat pause closing), and a walk then calls through
// freed memory (0xEFACCAFE) at exe+0x14F79A. Nothing of ours runs while a menu is open or for a short while after it
// opened or closed; the markers are left as they are (the game's own pause hides them) and looked at again once the
// menu is settled.
constexpr addr_t kOpenMenu = 0x7435D0;  // u8: 0xFF = no menu
constexpr int kMenuSettleFrames = 20;
bool MenuSettled() {
    static u8 s_last = 0xFF;
    static int s_quiet = kMenuSettleFrames;
    const u8 menu = Read<u8>(GameBase() + kOpenMenu);
    if (menu != s_last) {
        s_last = menu;
        s_quiet = 0;
    } else if (s_quiet < kMenuSettleFrames) {
        ++s_quiet;
    }
    return menu == 0xFF && s_quiet >= kMenuSettleFrames;
}

// Where a fault in FrameBody was (the "our target" stage faults when the game swaps its player actor, at a cutscene's
// start or a Game Over; the line names the code and the address it read).
addr_t g_faultCode = 0, g_faultData = 0;
unsigned long g_faultKind = 0;
int NoteFault(EXCEPTION_POINTERS* e) {
    const EXCEPTION_RECORD& fault = *e->ExceptionRecord;
    g_faultKind = fault.ExceptionCode;
    g_faultCode = reinterpret_cast<addr_t>(fault.ExceptionAddress);
    g_faultData = fault.NumberParameters >= 2 ? static_cast<addr_t>(fault.ExceptionInformation[1]) : 0;
    return EXCEPTION_EXECUTE_HANDLER;
}

void LockonSyncFrame() {
    if (!g_on) return;
    if (!MenuSettled()) return;
    static int s_exceptionLogs = 0;
    __try {
        FrameBody();
    } __except (NoteFault(GetExceptionInformation())) {
        if (s_exceptionLogs < 10) {
            ++s_exceptionLogs;
            const addr_t base = GameBase();
            const bool inExe = g_faultCode >= base && g_faultCode < base + 0x4000000;
            HMODULE ours = nullptr;
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(&NoteFault), &ours);
            const addr_t dll = reinterpret_cast<addr_t>(ours);
            const bool inDll = !inExe && dll && g_faultCode >= dll && g_faultCode < dll + 0x1000000;
            addr_t player = 0, record = 0;
            __try {
                player = Read<addr_t>(base + kListHead);
                if (player) record = Read<addr_t>(player + kTargetRecord);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
            LogLine("lock-on sync: exception in frame update (in: %s; room %02X/%02X; 0x%lX at %s0x%llX reading 0x%llX; "
                "player exe+0x%llX, its target record 0x%llX)", g_stage, Room() & 0xFF, Room() >> 8, g_faultKind,
                inExe ? "exe+" : inDll ? "kh2coop+" : "",
                static_cast<unsigned long long>(inExe ? g_faultCode - base : inDll ? g_faultCode - dll : g_faultCode),
                static_cast<unsigned long long>(g_faultData),
                static_cast<unsigned long long>(player ? player - base : 0), static_cast<unsigned long long>(record));
        }
    }
}

void LockonSyncOnPacket(const char* buf, int n) {
    if (!g_on || n != static_cast<int>(sizeof(Packet))) return;
    Packet p;
    std::memcpy(&p, buf, sizeof(p));
    if (p.version != kVersion || p.build != NetLinkBuild()) return;
    if (p.state > 2 || (p.state != 0 && !ValidStyle(p.style))) return;
    const unsigned sender = NetLinkReceivePlayerId();
    if (sender >= kPartyPlayerCount || sender == NetLinkPlayerId()) return;
    Peer& peer = g_peers[sender];
    const u32 now = NetLinkNowMs();
    // that game restarted or changed role (a new epoch), or was gone a while: its seq starts again
    if (p.epoch != peer.p.epoch || peer.ms == 0 || now - peer.ms > kPeerTimeoutMs) peer.p.seq = 0;
    if (p.seq <= peer.p.seq) return;
    peer.p = p;
    peer.ms = now;
}

bool LockonSyncTargetOf(unsigned player, std::uintptr_t& enemy, int& point) {
    if (!g_on || player >= kPartyPlayerCount) return false;
    const Peer& peer = g_peers[player];
    if (peer.ms == 0 || NetLinkNowMs() - peer.ms > kPeerTimeoutMs || peer.p.state == 0 || peer.p.room != Room()) return false;
    enemy = LocalEnemy(peer.p);
    point = peer.p.point;
    return enemy != 0;
}

void LockonSyncDebugTint(int rgb) {
    g_debugTint = Tint{(rgb & 0xFF) / 100.0f, ((rgb >> 8) & 0xFF) / 100.0f, ((rgb >> 16) & 0xFF) / 100.0f};
    LogLine("lock-on sync: debug: the debug slot's tint (%.2f, %.2f, %.2f)", g_debugTint.r, g_debugTint.g, g_debugTint.b);
}

void LockonSyncDebugGallery(int styles, int tint) {
    if (!g_on) return;
    g_galleryAskStyles = styles;
    g_galleryAskTint = tint;
    InterlockedExchange(&g_galleryAsk, 1);
    for (int i = 0; i < 4 && styles != -1; ++i) {
        const int style = (styles >> (8 * i)) & 0xFF;
        if (style != 0xFF && !ValidStyle(style)) LogLine("lock-on sync: debug: style 0x%X refused (not a target marker style)", style);
    }
    LogLine("lock-on sync: debug: marker styles 0x%08X beside our Sora, tint of player %d", static_cast<u32>(styles), tint);
}

}  // namespace kh2coop
