// Room script random picks, the same in every game of the party.
//
// The game runs a room's map, battle and event scripts once per room load (RunRoomScripts, exe+0x3A2170, called only
// from the room load at exe+0x39C949 with the three program ids). Two script commands pick at random with the game's
// own generator (u32 at exe+0x783CA0, x = x * 0x10DCD; interpreter exe+0x3A24C0): RandomSpawn (op 2) registers one
// spawn file of a list, CasualSpawn (op 3) registers one with a chance in percent. If every game rolled its own, two
// games in one room could hold different enemy groups, and a friend would have no spawn record and no files for the
// host's enemies and never show them (spawn_sync.cpp makes a friend's enemies from its own records). 39 programs use
// these commands (Beast's Castle, Port Royal, Hollow Bastion, the Land of Dragons, the Pride Lands). A third one
// (op 0x1F, exe+0x3E3F60) gives one of five rooms (bb08, mu02, he07, al01, nm06; 10 programs) its special group
// (b_70 / b_71): it rolls too, and reads and writes a five-byte table of those rooms (exe+0x2A25378: 1 visited,
// 2 chosen) that every game keeps for itself.
//
// So the generator is set to a seed while the scripts run and put back afterwards, in every game:
//  - The host announces a "next" seed at all times. A room load takes it (it becomes the seed of the host's current
//    room, and a fresh "next" is drawn from the game's own generator and the clock), except a reload of the room the
//    host is in already (same world, room and programs), which takes that room's seed again: the same picks.
//  - A friend takes the host's current-room seed when it loads that room (the host went in first, or it reloads),
//    else the host's "next" (we load first: the host's load will take it). With no word from the host for
//    kHostGoneMs, the friend rolls its own.
//  - The five-room table goes with the seeds: the host's table as it was before its current room's scripts, and as it
//    is now; a friend sets its table to the one that goes with the seed it takes before its scripts run.
// Wire "KH2o" {u32 tag, u32 build, u32 serial, u32 next, u32 roomSeed, u8 world, u8 room, u8 hasRoom, u8 pad,
// u16 programs[3], u16 pad, u8 fiveBefore[5], u8 fiveNow[5]}: the host's serial grows with every change; it sends every
// kSendEveryMs and kBurst times after a change. Packets come in on the game's frame (NetLinkFrame), where the room load
// runs too: no locking.

#include "room_rolls.hpp"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "offsets.hpp"

namespace kh2coop {

namespace {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;

constexpr std::uintptr_t kRunRoomScripts = 0x3A2170;  // void (const u16 programs[3]): map, battle, event
constexpr std::uint8_t kRunRoomScriptsBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57,
                                                 0x48, 0x83, 0xEC, 0x20, 0xF3, 0x0F};
constexpr std::uintptr_t kGenerator = 0x783CA0;   // u32, x = x * 0x10DCD per roll
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;       // u8 world, u8 room (the room being loaded)
constexpr std::uintptr_t kGroups = ::kh2coop::offsets::kGroups;  // 16-byte entries: char name[4], u32 flags, group pointer
constexpr std::uintptr_t kGroupCount = ::kh2coop::offsets::kGroupCount;  // u32
constexpr std::uintptr_t kFiveRooms = 0x2A25378;   // u8[5]: op 0x1F's rooms, 1 visited, 2 chosen for the special group
constexpr std::uintptr_t kRoomFile = 0x2A0F828;    // u64: the room's .ard in memory (a BAR; RunRoomScripts reads it here)
constexpr std::uintptr_t kFindInBar = 0x3A6480;    // entry* (bar, int type, u32 name, int nth); entry +8 = its data's handle
constexpr int kProgramList = 0xD;                  // the entries "map", "btl" and "evt": {u16 number, u16 size, ...}, last 0xFFFF
constexpr int kFive = 5;
constexpr u32 kRollStep = 0x10DCD;

constexpr u32 kTag = 0x6F32484B;  // "KH2o"
constexpr ULONGLONG kSendEveryMs = 150;
constexpr int kBurst = 3;
constexpr u32 kHostGoneMs = 5000;

#pragma pack(push, 1)
struct RollsPacket {
    u32 tag;
    u32 build;
    u32 serial;
    u32 next;
    u32 roomSeed;
    u8 world;
    u8 room;
    u8 hasRoom;
    u8 pad;
    u16 programs[3];
    u16 pad2;
    u8 fiveBefore[kFive];
    u8 fiveNow[kFive];
};
#pragma pack(pop)
static_assert(sizeof(RollsPacket) == 42, "KH2o packet must be 42 bytes");

struct Room {
    u8 world = 0xFF;
    u8 room = 0xFF;
    u16 programs[3] = {0, 0, 0};
};

bool Same(const Room& a, const Room& b) {
    return a.world == b.world && a.room == b.room && a.programs[0] == b.programs[0] &&
           a.programs[1] == b.programs[1] && a.programs[2] == b.programs[2];
}

using RunScriptsFn = void(__fastcall*)(const u16* programs);
RunScriptsFn g_original = nullptr;
bool g_on = false;

// the host's
u32 g_next = 1;
bool g_hasRoom = false;
Room g_room;
u32 g_roomSeed = 0;
u8 g_fiveBefore[kFive] = {};  // our five-room table before our current room's scripts
u32 g_serial = 1;
ULONGLONG g_lastSend = 0;
int g_burst = 0;

// a friend's: the host's last word
bool g_heard = false;
u32 g_heardMs = 0;
u32 g_lastSerial = 0;
u32 g_hostNext = 0;
bool g_hostHasRoom = false;
Room g_hostRoom;
u32 g_hostRoomSeed = 0;
u8 g_hostFiveBefore[kFive] = {};
u8 g_hostFiveNow[kFive] = {};

volatile u32* Generator() { return reinterpret_cast<volatile u32*>(GameBase() + kGenerator); }
volatile u8* FiveRooms() { return reinterpret_cast<volatile u8*>(GameBase() + kFiveRooms); }

void ReadFive(u8* out) {
    for (int i = 0; i < kFive; ++i) out[i] = FiveRooms()[i];
}
void WriteFive(const u8* in) {
    for (int i = 0; i < kFive; ++i) FiveRooms()[i] = in[i];
}

bool Hosting() { return NetLinkLobbyUp() && NetLinkHasRole() && NetLinkIsHost(); }
bool Friend() { return NetLinkLobbyUp() && NetLinkHasRole() && !NetLinkIsHost(); }
bool HostHere() { return g_heard && NetLinkNowMs() - g_heardMs <= kHostGoneMs; }

// A seed nobody can guess from the last one: the game's generator now (gameplay keeps rolling it) and the clock. Odd,
// so the multiplying generator never runs down to 0.
u32 FreshSeed() {
    const u32 clock = static_cast<u32>(GetTickCount64());
    return (*Generator() ^ (clock * 0x9E3779B1u) ^ (g_serial << 16)) | 1u;
}

// The seed the scripts of room `r` run with, and why; nullptr: the game rolls its own (not in a party, or a friend
// that hasn't heard the host). `five` gets the five-room table to run them with, or nullptr for our own.
const char* PickSeed(const Room& r, u32& seed, const u8*& five) {
    five = nullptr;
    if (Hosting()) {
        if (!CoopOn()) return nullptr;
        ReadFive(g_fiveBefore);  // a reload too: the friend's reload starts from the same table
        ++g_serial;
        g_burst = kBurst;
        if (g_hasRoom && Same(g_room, r)) {
            seed = g_roomSeed;
            return "our seed for this room again (a reload)";
        }
        seed = g_next;
        g_hasRoom = true;
        g_room = r;
        g_roomSeed = seed;
        g_next = FreshSeed();
        return "our announced next seed";
    }
    if (!Friend()) return nullptr;
    if (!HostHere()) return "-";
    if (g_hostHasRoom && Same(g_hostRoom, r)) {
        seed = g_hostRoomSeed;
        five = g_hostFiveBefore;
        return "the host's seed for its room";
    }
    seed = g_hostNext;
    five = g_hostFiveNow;
    return "the host's next seed (we load first)";
}

// How many rolls took `seed` to `after` (up to 16), or -1.
int RollsBetween(u32 seed, u32 after) {
    u32 x = seed;
    for (int k = 0; k <= 16; ++k) {
        if (x == after) return k;
        x *= kRollStep;
    }
    return -1;
}

// The spawn files the room's scripts registered, in table order without repeats: "b_11 b_03 b_85 ...".
void SpawnFileNames(char* out, std::size_t size) {
    out[0] = '\0';
    const std::uintptr_t base = GameBase();
    u32 count = *reinterpret_cast<const volatile u32*>(base + kGroupCount);
    if (count > 64) count = 64;
    u32 seen[64];
    u32 seenCount = 0;
    std::size_t used = 0;
    for (u32 i = 0; i < count; ++i) {
        const u32 name = *reinterpret_cast<const volatile u32*>(base + kGroups + 16 * i);
        bool dup = false;
        for (u32 k = 0; k < seenCount; ++k) dup = dup || seen[k] == name;
        if (dup || !name) continue;
        seen[seenCount++] = name;
        char text[5];
        std::memcpy(text, &name, 4);
        text[4] = '\0';
        for (char& c : text)
            if (c && (c < 0x20 || c > 0x7E)) c = '?';
        const int n = std::snprintf(out + used, size - used, "%s%s", used ? " " : "", text);
        if (n < 0 || used + static_cast<std::size_t>(n) >= size) break;
        used += static_cast<std::size_t>(n);
    }
}

// Does the room's own file hold any of these programs?
bool RoomFileHasAny(const u16 (&programs)[3]) {
    __try {
        const std::uintptr_t base = GameBase();
        const std::uintptr_t file = *reinterpret_cast<const std::uintptr_t*>(base + kRoomFile);
        for (int k = 0; file && k < 3; ++k) {
            u32 name = 0;
            std::memcpy(&name, k == 0 ? "map" : k == 1 ? "btl" : "evt", 4);
            const auto entry = reinterpret_cast<std::uintptr_t(__fastcall*)(std::uintptr_t, int, u32, int)>(base + kFindInBar)(
                file, kProgramList, name, 0);
            const u32 handle = entry ? *reinterpret_cast<const u32*>(entry + 8) : 0;
            const u8* at = handle ? reinterpret_cast<const u8*(__fastcall*)(u32)>(base + ::kh2coop::offsets::kDecodeHandle)(handle) : nullptr;
            for (int n = 0; at && n < 256; ++n) {
                u16 head[2];
                std::memcpy(head, at, sizeof(head));
                if (head[0] == 0xFFFF || head[1] < 4) break;
                if (head[0] == programs[k]) return true;
                at += head[1];
            }
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;  // not readable: the game's own way
    }
}

void __fastcall RunScriptsDetour(const u16* programs) {
    Room r;
    const std::uintptr_t base = GameBase();
    r.world = *reinterpret_cast<const volatile u8*>(base + kNow);
    r.room = *reinterpret_cast<const volatile u8*>(base + kNow + 1);
    for (int i = 0; i < 3; ++i) r.programs[i] = programs ? programs[i] : 0xFFFF;
    u32 seed = 0;
    const u8* five = nullptr;
    const char* whose = PickSeed(r, seed, five);
    // The host's version can have programs our room file lacks (the full version's Sephiroth rematch, a beta friend). With
    // none of the three nothing would place our Sora, and a game without one follows nobody any more: map program 0 does.
    static const u16 kPlainRoom[3] = {0, 0xFFFF, 0xFFFF};
    if (programs && Friend() && !RoomFileHasAny(r.programs)) {
        LogLine("room rolls: this game's room file has none of the host's programs %u/%u/%u: the plain room instead",
            r.programs[0], r.programs[1], r.programs[2]);
        programs = kPlainRoom;
    }
    if (!whose || whose[0] == '-') {
        g_original(programs);
        if (whose) {
            char names[200];
            SpawnFileNames(names, sizeof(names));
            LogLine("room rolls: world 0x%02X room 0x%02X programs %u/%u/%u: no word from the host: our own roll; "
                "spawn files %s", r.world, r.room, r.programs[0], r.programs[1], r.programs[2], names);
        }
        return;
    }
    volatile u32* gen = Generator();
    const u32 before = *gen;
    *gen = seed;
    if (five) WriteFive(five);  // the host's table for this seed (op 0x1F reads and writes it)
    g_original(programs);
    const u32 after = *gen;
    *gen = before;  // the rest of the game rolls on from where it was
    char names[200];
    SpawnFileNames(names, sizeof(names));
    LogLine("room rolls: world 0x%02X room 0x%02X programs %u/%u/%u: %s %08X, %d roll(s); spawn files %s", r.world,
        r.room, r.programs[0], r.programs[1], r.programs[2], whose, seed, RollsBetween(seed, after), names);
}

void Send() {
    RollsPacket p{};
    p.tag = kTag;
    p.build = NetLinkBuild();
    p.serial = g_serial;
    p.next = g_next;
    p.roomSeed = g_roomSeed;
    p.world = g_room.world;
    p.room = g_room.room;
    p.hasRoom = g_hasRoom ? 1 : 0;
    for (int i = 0; i < 3; ++i) p.programs[i] = g_room.programs[i];
    for (int i = 0; i < kFive; ++i) p.fiveBefore[i] = g_fiveBefore[i];
    ReadFive(p.fiveNow);
    NetLinkSendRaw(&p, static_cast<int>(sizeof(p)));
    g_lastSend = GetTickCount64();
}

}  // namespace

void RoomRollsInit() {
    g_next = FreshSeed();
    g_on = InstallHook(kRunRoomScripts, kRunRoomScriptsBytes, sizeof(kRunRoomScriptsBytes),
                       reinterpret_cast<void*>(&RunScriptsDetour), reinterpret_cast<void**>(&g_original),
                       "room scripts (their random spawn picks: the host's seed in every game)");
    LogLine("room rolls: %s", g_on ? "on: a room script's random spawn picks are the host's in every game"
                                   : "OFF (hook failed): every game rolls its own room script picks");
}

void RoomRollsFrame() {
    if (!g_on) return;
    if (Hosting()) {
        if (g_burst > 0) {
            --g_burst;
            Send();
        } else if (GetTickCount64() - g_lastSend >= kSendEveryMs) {
            Send();
        }
        return;
    }
    if (g_heard && !HostHere()) {
        g_heard = false;
        g_lastSerial = 0;
        LogLine("room rolls: no word from the host for %u ms: our own rolls until it is back", kHostGoneMs);
    }
}

void RoomRollsOnPacket(const char* buf, int n) {
    if (!g_on || n != static_cast<int>(sizeof(RollsPacket)) || !Friend()) return;
    RollsPacket p;
    std::memcpy(&p, buf, sizeof(p));
    if (p.build != NetLinkBuild() || NetLinkReceivePlayerId() != 0) return;  // the host's only
    if (!HostHere()) g_lastSerial = 0;  // first word, or the host was away (a restarted host counts from 1)
    if (p.serial < g_lastSerial) return;  // an older packet that came late
    const bool first = !g_heard;
    g_lastSerial = p.serial;
    g_heard = true;
    const u32 now = NetLinkNowMs();
    g_heardMs = now ? now : 1;
    g_hostNext = p.next;
    g_hostHasRoom = p.hasRoom != 0;
    g_hostRoomSeed = p.roomSeed;
    g_hostRoom.world = p.world;
    g_hostRoom.room = p.room;
    for (int i = 0; i < 3; ++i) g_hostRoom.programs[i] = p.programs[i];
    for (int i = 0; i < kFive; ++i) {
        g_hostFiveBefore[i] = p.fiveBefore[i];
        g_hostFiveNow[i] = p.fiveNow[i];
    }
    if (first) LogLine("room rolls: the host's seeds came in: our room script picks are the host's");
}

}  // namespace kh2coop
