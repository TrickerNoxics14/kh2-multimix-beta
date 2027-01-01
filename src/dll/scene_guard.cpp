// The game keeps its current scene type at exe+0x9006B4: 1 for every field room and for the World Map, 4 at the title
// screen. Any other value is a scene the hooks are not written for (no player, no party, no field actors): the Gummi Ship
// mission, where the game can die hard with them on. So while such a scene runs, co-op is switched off (every co-op hook
// stands down, as at the title screen) and comes back with the field.
//
// The World Map (world 0x0F) with the friend as a passenger: the host flies and picks, the friend's game does the same.
// MapFollowFrame puts the friend's ship (its player actor) where the host's is and turns it the way the host's faces. The
// pad relay ("KH2:") sends the host's buttons and left stick as numbered changes, each packet repeating the last 8, so a
// lost packet is repaired by the next one; the friend's game plays them back in order, each button state for at least 2
// game frames (a press and its release in one packet still make a press), in place of the friend's own buttons and left
// stick. The same presses walk both games through the Land and Proceed prompts into the Gummi Menu. There the relay stands
// down: each player picks a mission and a ship, and the hangar's ready check launches both games together
// (gummi_lobby.cpp). A keyboard reaches the relay too: the game's own key bindings (exe+0x102CA0, the collector's last
// step) OR the keys into the raw record before our hook reads it. The relay starts only when both games are idle on the
// map (no prompt, pause or Gummi screen) at the same time, and stops when the host leaves the map, a change is lost or the
// games stay on different screens; then the friend's buttons are its own until both are idle again, and a screen only the
// friend's game has is cancelled (B). The mission's end screen and the Gummi Menu after a mission are scene 2, not the
// map: there each player picks for themselves (the relay comes back once both are idle on the map again).
// While the host is on the map and the relay is off, the friend's ship can't be flown or landed by the friend.

#include "scene_guard.hpp"

#include "common.hpp"
#include "avatar_link.hpp"
#include "gummi_lobby.hpp"
#include "map_ships.hpp"
#include "puppet.hpp"
#include "sender_rules.hpp"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "offsets.hpp"

namespace kh2coop {
namespace {
constexpr std::uintptr_t kScene = 0x9006B4;
bool g_offByUs = false;
constexpr std::uint32_t kGummiMagic = 0x4A32484B;  // "KH2J"
// What a special scene type is, for the logs: 2 a Gummi mission (and its end menu), 5 a movie (the opening tt_event_100).
const char* SpecialName(unsigned type) {
    switch (type) {
        case 2: return "a Gummi mission (scene type 2)";
        case 5: return "a movie (scene type 5)";
        default: return type == 3 ? "a special scene (type 3)" : "a special scene";
    }
}
ULONGLONG g_peerSeenAt = 0, g_sentAt = 0;
unsigned g_sent = 0;
std::uint32_t g_last = 1;
std::uint64_t g_frame = 0;  // game frames (SceneGuardFrame); the input hook can run more than once a frame

constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;            // u8 world, u8 room
constexpr std::uintptr_t kListHead = ::kh2coop::offsets::kListHead;   // on the World Map: the ship
constexpr std::uintptr_t kActorPos = 0x670;          // f32 x, y, z
constexpr std::uintptr_t kActorHeadingTo = 0x7A8;    // f32: the heading the ship turns to (+0x68C, the heading now, follows)
constexpr std::uintptr_t kActorObjectId = 0x914;     // u32: the actor's object id (0x54 Sora, 0x5B Mickey, 0x3A1 the ship)
constexpr std::uint32_t kWorldMapShip = 0x3A1;       // WM_CURSOR: our ship on the World Map (map_ships.cpp)
constexpr std::uintptr_t kOpenMenu = 0x7435D0;       // u8: 0xFF none, 0x08 the pause
constexpr std::uintptr_t kPauseBlock = ::kh2coop::offsets::kPauseBlock;     // u32 pause blockers (link_menu.cpp): 1 on the map while a prompt (Land, Proceed) or the pause is up
constexpr std::uint8_t kWorldMap = 0x0F;
constexpr unsigned kPutBackFrames = 60;
// The input record the collector fills: raw pad records of 0x44 bytes from +0x18; record 0 is the player's pad:
// u16 buttons (PS2 layout), u8 right X, right Y, left X, left Y.
constexpr std::uintptr_t kRawPad = 0x18;
constexpr std::uint16_t kCircle = 0x2000;  // B on PC: back / cancel

constexpr std::uint32_t kPadMagic = 0x3A32484B;  // "KH2:"
constexpr int kRelayEvents = 8, kQueue = 64;
#pragma pack(push, 1)
struct PadEvent {
    std::uint16_t seq, buttons;
    std::uint8_t lx, ly;
};
struct PadPacket {
    std::uint32_t magic;
    std::uint8_t count, idle;  // events in ev (oldest first); the host is idle on the map now
    PadEvent ev[kRelayEvents];
};
#pragma pack(pop)

template <typename T>
T Get(std::uintptr_t rva) {
    return *reinterpret_cast<const volatile T*>(GameBase() + rva);
}

bool OnMapField() { return Get<std::uint8_t>(kNow) == kWorldMap && Get<std::uint32_t>(kScene) == 1; }

// Idle on the World Map: the ship is there and no prompt, pause or Gummi screen is up (those screens have no ship).
bool MapIdle() {
    return OnMapField() && Get<std::uint8_t>(kOpenMenu) == 0xFF && Get<std::uint32_t>(kPauseBlock) == 0 &&
           Get<std::uintptr_t>(kListHead) >= 0x10000;
}

// The host's side of the relay: its changes so far (the last kRelayEvents) and when it last sent.
struct HostRelay {
    PadEvent ring[kRelayEvents] = {};
    int count = 0;
    PadEvent now {0, 0, 0x80, 0x80};
    ULONGLONG sentAt = 0;
    bool idleSent = false;
} g_host;

// The friend's side: the host's changes waiting to be played, the state being played, and the arm state.
struct FriendRelay {
    PadEvent queue[kQueue] = {};
    int head = 0, size = 0;
    std::uint16_t lastSeq = 0;  // newest change queued
    bool armed = false;
    PadEvent cur {0, 0, 0x80, 0x80};
    std::uint64_t curFrame = 0;  // the game frame the buttons in `cur` started
    bool hostIdle = false;
    PadEvent hostNow {0, 0, 0x80, 0x80};  // the host's newest change
    ULONGLONG packetAt = 0;
    ULONGLONG apartSince = 0;  // the two games on different screens since (0: they agree)
    ULONGLONG cancelAt = 0;
    std::uint64_t cancelUntil = 0;
    int cancels = 0;
    unsigned arms = 0, played = 0;
} g_fr;

std::uint8_t Centre(std::uint8_t v) { return v >= 0x80 - 6 && v <= 0x80 + 6 ? 0x80 : v; }

void SendHostRelay(std::uint8_t* pad) {
    const std::uint16_t buttons = *reinterpret_cast<const std::uint16_t*>(pad);
    const std::uint8_t lx = Centre(pad[4]), ly = Centre(pad[5]);
    const bool idle = MapIdle();
    const ULONGLONG now = GetTickCount64();
    const bool changed = buttons != g_host.now.buttons || std::abs(lx - g_host.now.lx) > 3 || std::abs(ly - g_host.now.ly) > 3;
    if (changed) {
        g_host.now = PadEvent {static_cast<std::uint16_t>(g_host.now.seq + 1), buttons, lx, ly};
        if (g_host.count == kRelayEvents) {
            std::memmove(g_host.ring, g_host.ring + 1, sizeof(PadEvent) * (kRelayEvents - 1));
        } else {
            ++g_host.count;
        }
        g_host.ring[g_host.count - 1] = g_host.now;
    }
    if (!changed && idle == g_host.idleSent && now - g_host.sentAt < 100) return;
    PadPacket p {};
    p.magic = kPadMagic;
    p.count = static_cast<std::uint8_t>(g_host.count);
    p.idle = idle ? 1 : 0;
    std::memcpy(p.ev, g_host.ring, sizeof(PadEvent) * g_host.count);
    NetLinkSendRaw(&p, sizeof(p));
    g_host.sentAt = now;
    g_host.idleSent = idle;
}

void Disarm(const char* why) {
    if (!g_fr.armed) return;
    g_fr.armed = false;
    g_fr.size = 0;
    LogLine("map relay: off (%s) after %u of the host's button changes; our own buttons until both games are idle on the map",
        why, g_fr.played);
}

void Arm() {
    g_fr.armed = true;
    g_fr.size = 0;
    g_fr.head = 0;
    g_fr.lastSeq = g_fr.hostNow.seq;
    g_fr.cur = g_fr.hostNow;
    g_fr.curFrame = g_frame;
    g_fr.cancels = 0;
    g_fr.played = 0;
    if (++g_fr.arms <= 50)
        LogLine("map relay: on (both games idle on the World Map): the host's buttons and stick play in our game (#%u)", g_fr.arms);
}

void QueueEvents(const PadPacket& p) {
    if (!p.count) return;
    if (static_cast<std::int16_t>(p.ev[0].seq - g_fr.lastSeq) > 1) {
        Disarm("a button change was lost");
        return;
    }
    for (int i = 0; i < p.count; ++i) {
        const PadEvent& e = p.ev[i];
        if (static_cast<std::int16_t>(e.seq - g_fr.lastSeq) <= 0) continue;
        if (g_fr.size == kQueue) {
            Disarm("our game fell behind the host's buttons");
            return;
        }
        g_fr.queue[(g_fr.head + g_fr.size++) % kQueue] = e;
        g_fr.lastSeq = e.seq;
    }
}

// The next queued changes into `cur`: stick-only changes at once, a button change only after the current buttons were
// seen for 2 game frames, and one button change per frame.
void Play() {
    while (g_fr.size) {
        const PadEvent e = g_fr.queue[g_fr.head];
        if (e.buttons != g_fr.cur.buttons) {
            if (g_frame - g_fr.curFrame < 2) break;
            g_fr.curFrame = g_frame;
        }
        g_fr.cur = e;
        g_fr.head = (g_fr.head + 1) % kQueue;
        --g_fr.size;
        ++g_fr.played;
    }
}

void FriendInput(std::uint8_t* pad) {
    auto* buttons = reinterpret_cast<std::uint16_t*>(pad);
    const ULONGLONG now = GetTickCount64();
    if (!g_fr.packetAt || now - g_fr.packetAt >= 600) {  // the host is not on the map (or its game stalled)
        Disarm("the host's buttons stopped: it left the World Map");
        g_fr.apartSince = 0;
        return;
    }
    const bool idle = MapIdle();
    if (idle == g_fr.hostIdle) {
        g_fr.apartSince = 0;
        g_fr.cancels = 0;
    } else if (!g_fr.apartSince) {
        g_fr.apartSince = now;
    }
    const bool apart = g_fr.apartSince && now - g_fr.apartSince > 2500;
    if (g_fr.armed && apart) Disarm(idle ? "the host stayed on a screen our game is not on" : "our game stayed on a screen the host's is not on");
    if (!g_fr.armed && idle && g_fr.hostIdle) Arm();
    if (g_fr.armed) {
        Play();
        *buttons = g_fr.cur.buttons;
        pad[4] = g_fr.cur.lx;
        pad[5] = g_fr.cur.ly;
        return;
    }
    if (idle) {  // the host is on a screen: our ship waits where the host's is, the friend can't fly or land it
        *buttons = 0;
        pad[4] = pad[5] = 0x80;
        return;
    }
    // A screen only our game has (the host idle on the map): B, once a second, up to 6 times. The friend's own buttons
    // work here too.
    if (g_frame < g_fr.cancelUntil) {
        *buttons |= kCircle;
    } else if (g_fr.hostIdle && apart && g_fr.cancels < 6 && now - g_fr.cancelAt >= 1000) {
        g_fr.cancelAt = now;
        g_fr.cancelUntil = g_frame + 3;
        *buttons |= kCircle;
        LogLine("map relay: our game is on a screen the host's is not (the host is idle on the map): pressing B (%d of 6)",
            ++g_fr.cancels);
    }
}
}  // namespace

void SceneGuardOnPacket(const char* buf, int n) {
    std::uint32_t magic = 0;
    if (n < 10) return;
    std::memcpy(&magic, buf, 4);
    if (magic == kPadMagic) {
        // Only the host's buttons are played, and only on a friend.
        if (n != static_cast<int>(sizeof(PadPacket)) || NetLinkIsHost() || !sender_rules::FromHost(NetLinkReceivePlayerId()))
            return;
        PadPacket p;
        std::memcpy(&p, buf, sizeof(p));
        if (p.count > kRelayEvents) return;
        g_fr.packetAt = GetTickCount64();
        g_fr.hostIdle = p.idle != 0;
        if (p.count) g_fr.hostNow = p.ev[p.count - 1];
        if (g_fr.armed) QueueEvents(p);
        return;
    }
    if (magic != kGummiMagic) return;
    // The silence the link watch judges is the host's (a friend) or any friend's (the host): friend B's heartbeat, passed
    // on to friend A, must not hide that A's host is lost.
    if (!sender_rules::HeartbeatCounts(NetLinkIsHost(), NetLinkReceivePlayerId(), NetLinkPlayerId(), NetLinkPlayerCount()))
        return;
    if (!g_peerSeenAt)
        LogLine("scene guard: the other game is in %s (waiting for it, the link stays up)",
            SpecialName(static_cast<unsigned char>(buf[4])));
    g_peerSeenAt = GetTickCount64();
}

bool SceneGuardPeerInMission() { return g_peerSeenAt && GetTickCount64() - g_peerSeenAt < 2000; }

bool SceneGuardCoopPaused() { return g_offByUs; }

bool SceneGuardRelayArmed() { return g_fr.armed; }

// The World Map: the host's ship is its player actor (world 0x0F), and its position and heading already reach the
// friend in the avatar packets. The friend's own ship is put where the host's is, turning the way it faces, every frame.
// The host has no ship in the Gummi Menu or a mission and its place reads 0, 0, 0 there: a friend who comes back to the
// map then waits where the host left it, at the gate, where Proceed takes it back in.
void MapFollowFrame() {
    static PeerPose left{};       // the host's ship when it was last on the map
    static bool haveLeft = false;
    static unsigned back = 0;  // frames our ship was put there (the game places it too when the map opens); then it is ours
    if (!CoopOn() || NetLinkIsHost()) return;
    if (*reinterpret_cast<const volatile std::uint8_t*>(GameBase() + kNow) != kWorldMap) {
        haveLeft = false;
        return;
    }
    PeerPose peer{};
    const bool heard = NetLinkPeerNow(peer);
    if (heard && peer.world != kWorldMap) return;
    if (heard && (peer.pos[0] != 0 || peer.pos[1] != 0 || peer.pos[2] != 0)) {
        left = peer;
        haveLeft = true;
        back = kPutBackFrames;
    } else if (!haveLeft) {
        return;
    } else {
        const std::uintptr_t ship = *reinterpret_cast<const volatile std::uintptr_t*>(GameBase() + kListHead);
        if (ship < 0x10000) back = 0;  // our own Gummi Menu or mission: put there again after it
        else if (back >= kPutBackFrames) return;
        peer = left;
    }
    __try {
        const std::uintptr_t actor = *reinterpret_cast<const volatile std::uintptr_t*>(GameBase() + kListHead);
        if (actor < 0x10000) return;
        // Only our ship: the list head is another object for a few frames at a scene change. The ship is object 0x3A1
        // WM_CURSOR (type 17, so not ProxyIsFieldPlayer's player class).
        if (*reinterpret_cast<const volatile std::uint32_t*>(actor + kActorObjectId) != kWorldMapShip) return;
        float* pos = reinterpret_cast<float*>(actor + kActorPos);
        pos[0] = peer.pos[0];
        pos[1] = peer.pos[1];
        pos[2] = peer.pos[2];
        *reinterpret_cast<float*>(actor + kActorHeadingTo) = peer.angle;
        if (back < kPutBackFrames) ++back;
        static bool logged = false;
        if (!logged) {
            logged = true;
            LogLine("scene guard: on the World Map our ship follows the host's (place and heading)");
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// The pad relay (see the top of this file): the host sends from its input, the friend plays the host's changes into
// its own. Only on the World Map field scene (its prompts included; in the Gummi Menu the ready check takes the input,
// gummi_lobby.cpp).
void SceneGuardInput(void* input) {
    if (!input || !GameBase()) return;
    if (!CoopOn()) {  // the Gummi Menu after a mission runs with co-op off: its ready check still holds Start
        __try {
            GummiLobbyInput(static_cast<std::uint8_t*>(input) + kRawPad);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        return;
    }
    __try {
        if (!OnMapField()) {
            Disarm("we left the World Map");
            return;
        }
        auto* pad = static_cast<std::uint8_t*>(input) + kRawPad;
        if (GummiLobbyInput(pad)) {  // the Gummi Menu: each player picks there, the hangar's ready check starts together
            Disarm("the Gummi Menu: each player picks there");
            return;
        }
        if (NetLinkIsHost()) {
            SendHostRelay(pad);
        } else {
            FriendInput(pad);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void SceneGuardFrame() {
    ++g_frame;
    MapFollowFrame();
    MapShipsFrame();
    if (!GameBase()) return;
    std::uint32_t scene = g_last;
    __try {
        scene = *reinterpret_cast<const volatile std::uint32_t*>(GameBase() + kScene);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    if (scene != g_last) {
        LogLine("scene guard: scene type %u -> %u (world %02X room %02X)", g_last, scene,
            *reinterpret_cast<const volatile std::uint8_t*>(GameBase() + 0x717008),
            *reinterpret_cast<const volatile std::uint8_t*>(GameBase() + 0x717009));
        g_last = scene;
    }
    const bool special = scene != 1 && scene != 4;
    if (special && GetTickCount64() - g_sentAt >= 250) {  // a heartbeat: this game is alive and in a mission
        g_sentAt = GetTickCount64();
        unsigned char packet[12] = {};
        std::memcpy(packet, &kGummiMagic, 4);
        packet[4] = static_cast<unsigned char>(scene);
        NetLinkSendRaw(packet, sizeof(packet));
        if (++g_sent == 1) LogLine("scene guard: sending the mission heartbeat to the other game");
    }
    if (!special && g_peerSeenAt && !SceneGuardPeerInMission()) {
        LogLine("scene guard: the other game's mission is over");
        g_peerSeenAt = 0;
    }
    if (special && !g_offByUs && CoopOn()) {
        g_offByUs = true;
        static char why[64];  // AskCoop keeps the pointer
        std::snprintf(why, sizeof(why), "%s is running", SpecialName(scene));
        AskCoop(false, why);
    } else if (!special && g_offByUs) {
        g_offByUs = false;
        AskCoop(true, "the field scene is back");
    }
}

}  // namespace kh2coop
