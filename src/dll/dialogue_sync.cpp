// Host-controlled pages of native cutscene messages, in every scene.
// KH2COOP_SCENE_TEXT=0: everybody turns their own again.
// A host page stays known for 2 minutes (a friend that comes later still catches up; it is resent for 10 s), and a
// friend's message the host doesn't show is given back to the friend's own presses (DialogueOwnPresses; the host
// announces each message as it appears, not only its page turns).
// In the game: EventMessage 2D0100 stores 32 records at B656A0 (ptr, u16 message id, u16 actor id). MessageUpdate
// 3BCE30 handles ready text at task+A0=2, task+260=1. NextPage 3B0950 advances printer+18, or returns zero at the end.
// No native pointers are sent; page positions are byte offsets relative to printer+10, the start of this message's
// encoded text.
// FIELD TALK MIRROR: the host's own field Talk / Examine windows (vtable exe+0x5C52E8 talk, 0x5C5350 check; message
// id +0xB0, state +0xA0, mode +0x260 (1 plain page, 2 choice), page = *(u64*)(task+0x28) - *(u64*)(task+0x20)) are
// announced with the same Packet, key.slot = 0xFE, scene "field", key.actor = 1 for Examine, key.frame = a per-window
// counter. A friend in the same room, in the field, with no window of its own, builds the same window read-only (no
// talk script, no choice signal), turns its pages with the host and closes it with the host. The game functions:
// 0x3BB700 (talk ctor: ecx window, edx message, vtable 0x5C52E8, +0x90 = 3), 0x3BB4C0 (check ctor, vtable 0x5C5350,
// +0x90 = 2), 0x3BB5C0 (wrapper ctor: +0x20 = window, schedules it), 0x152430 (allocator, rcx = size), 0x3AD9A0
// (message lookup by id, 0 = not loaded). The game's own talk callback 0x400EC0 builds it exactly so (alloc 0xDF8,
// ctor, alloc 0x28, wrapper) and then runs the script, which we skip. State 4 as the close request and state 7 as the
// end come from the update jump table at 0x3BCE30 (not verified in a running game: if closing misbehaves, check this
// first).
#include "dialogue_sync.hpp"
#include <windows.h>
#include <cstdint>
#include <cstring>
#include "avatar_link.hpp"
#include "common.hpp"
#include "follow.hpp"
#include "puppet.hpp"
#include "sender_rules.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {
constexpr std::uintptr_t kRecords = 0xB656A0, kSceneState = 0xB65210, kSceneName = 0xB65578;
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow, kPadPressed = 0xBF31A8;
constexpr std::uint32_t kMagic = 0x6432484B;  // KH2d
constexpr std::uint64_t kConfirmMask = 0x40C;
constexpr std::uint32_t kMaxPage = 65535;
constexpr std::uintptr_t kTalkVt = 0x5C52E8, kCheckVt = 0x5C5350;  // the field Talk / Examine window classes
constexpr std::uintptr_t kWinState = 0xA0, kWinMode = 0x260, kWinMsg = 0xB0;
constexpr std::uintptr_t kAllocFn = ::kh2coop::offsets::kAlloc, kTalkCtor = 0x3BB700, kCheckCtor = 0x3BB4C0, kWrapperCtor = 0x3BB5C0,
                         kMsgLookup = 0x3AD9A0;
constexpr std::uintptr_t kFieldReady = ::kh2coop::offsets::kInField, kOpenMenu = 0x7435D0, kFrozenGroups = 0x2A171E8, kEventOn = ::kh2coop::offsets::kEventObject;
constexpr std::uint8_t kFieldSlot = 0xFE;
constexpr ULONGLONG kMirrorWatchdogMs = 90000, kMirrorFreshMs = 3000;
#pragma pack(push, 1)
struct Key {
    char scene[32];
    std::uint8_t world, room, slot;
    std::uint16_t message, actor, frame;
};
struct Packet {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint32_t build;
    Key key;
    std::uint32_t page;
    std::uint8_t closed;
};
#pragma pack(pop)
struct Meta { std::uintptr_t task; std::uint16_t frame; } g_meta[32]{};
struct Entry { Packet packet; ULONGLONG until, sendUntil, changed; } g_cache[64]{};
struct Wait { std::uintptr_t task; std::uint16_t message; ULONGLONG since; bool freed; } g_wait[4]{};  // friend: messages waiting on the host
char g_scene[32]{};
bool g_on = false, g_host = false, g_scenes = true;
bool g_fieldTalk = false;  // all the game functions checked
// host: the field window being announced; friend: the mirror window we built
struct HostWin { std::uintptr_t task; Packet pkt; bool open, ended; } g_hostWin{};
std::uint16_t g_hostFrame = 0;
std::uintptr_t g_mirror = 0;
Key g_mirrorKey{}, g_mirrorDone{};
bool g_mirrorHasDone = false;
ULONGLONG g_mirrorOpened = 0;
std::uint32_t g_mirrorPageLogged = 0xFFFFFFFF;
constexpr ULONGLONG kKeepMs = 120000, kSendMs = 10000, kRestartMs = 2000;
unsigned g_tick = 0;
using EventFn = void(__fastcall*)(const void*, void*);
using UpdateFn = void(__fastcall*)(void*);
using NextFn = std::uint8_t(__fastcall*)(void*);
EventFn g_event = nullptr;
UpdateFn g_update = nullptr;
NextFn g_next = nullptr;

template<typename T> T Read(std::uintptr_t p) { return *reinterpret_cast<const volatile T*>(p); }
bool Connected() { return NetLinkPartyAgeMs() < 1500; }  // the party's host: any friend
template<typename T> T Fn(std::uintptr_t rva) { return reinterpret_cast<T>(GameBase() + rva); }
// 0 = not a field window, 1 = Talk, 2 = Examine (the first qword is the vtable)
int FieldKind(std::uintptr_t task) {
    __try {
        const std::uintptr_t vt = Read<std::uintptr_t>(task);
        if (vt == GameBase() + kTalkVt) return 1;
        if (vt == GameBase() + kCheckVt) return 2;
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
    return 0;
}
bool FieldPage(std::uintptr_t task, std::uint32_t& page) {
    __try {
        const auto start = Read<std::uintptr_t>(task + 0x20), current = Read<std::uintptr_t>(task + 0x28);
        if (!start || current < start || current - start > kMaxPage) return false;
        page = static_cast<std::uint32_t>(current - start);
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// the friend's own field state: nothing else is going on (the same test as talk_vote's Calm)
bool FieldCalm(bool windowOpen) {
    __try {
        const auto b = GameBase();
        // while our mirror window is up the game may freeze groups / not be "ready" for it: only the hard stops count
        return (windowOpen || (Read<std::uint8_t>(b + kFieldReady) != 0 && Read<std::uint32_t>(b + kFrozenGroups) == 0)) &&
               Read<std::uint8_t>(b + kOpenMenu) == 0xFF && Read<int>(b + kSceneState) != 3 &&
               Read<std::uint32_t>(b + kEventOn) == 0;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool Active() { return g_scenes && !RoomFollowAtWeaponChoice(); }  // the Dream weapon is each player's own pick
bool SameKey(const Key& a, const Key& b) { return std::memcmp(&a, &b, sizeof(Key)) == 0; }

// The host showed a message of this scene lately (its game plays it too).
bool HostShowsScene(const char* scene) {
    const ULONGLONG now = GetTickCount64();
    for (const auto& e : g_cache)
        if (e.until > now && std::strncmp(e.packet.key.scene, scene, sizeof(e.packet.key.scene)) == 0) return true;
    return false;
}

// The host's game is in another room than ours (from its last pose).
bool HostElsewhere() {
    PeerPose host{};
    if (!NetLinkPeerNow(host)) return false;
    return host.world != Read<std::uint8_t>(GameBase() + kNow) || host.room != Read<std::uint8_t>(GameBase() + kNow + 1);
}

Entry* Find(const Key& key) {
    ULONGLONG now = GetTickCount64();
    for (auto& e : g_cache)
        if (e.until > now && SameKey(e.packet.key, key)) return &e;
    return nullptr;
}
void Store(const Packet& p) {
    Entry* target = Find(p.key);
    const ULONGLONG now = GetTickCount64();
    if (!target) {
        target = &g_cache[0];
        for (auto& e : g_cache) if (e.until < target->until) target = &e;
        target->packet = p;
        target->changed = now;
    } else if (p.page < target->packet.page || (target->packet.closed && !p.closed)) {
        // the same message starts over (the scene plays again): a new instance, not a merge with the old one
        target->packet = p;
        target->changed = now;
        LogLine("dialogue sync: message %u frame %u starts over (page %u): the old entry is replaced", p.key.message,
            p.key.frame, p.page);
    } else {
        if (p.page > target->packet.page || (p.closed && !target->packet.closed)) target->changed = now;
        if (p.page > target->packet.page) target->packet.page = p.page;
        target->packet.closed |= p.closed;
    }
    target->until = now + kKeepMs;
    target->sendUntil = now + kSendMs;
}

// A new scene is a new set of messages: forget the old ones (the host all of them; the friend keeps what already
// arrived for the scene it is entering) and let the waiting messages be gated again.
void SceneCheck() {
    char name[32]{};
    __try {
        strncpy_s(name, reinterpret_cast<const char*>(GameBase() + kSceneName), _TRUNCATE);
    } __except(EXCEPTION_EXECUTE_HANDLER) { return; }
    if (std::strcmp(name, g_scene) == 0) return;
    std::memcpy(g_scene, name, sizeof(g_scene));
    unsigned dropped = 0;
    for (auto& e : g_cache)
        if (e.until && (g_host || std::strcmp(e.packet.key.scene, name) != 0)) { e = {}; ++dropped; }
    std::memset(g_wait, 0, sizeof(g_wait));
    if (dropped) LogLine("dialogue sync: scene '%.20s' starts: %u old message entries dropped", name, dropped);
}

bool Identify(std::uintptr_t task, Key& key, std::uint32_t& page) {
    __try {
        auto base = GameBase();
        if (Read<int>(base + kSceneState) != 3 || Read<std::uintptr_t>(task) != base + 0x5C5280 ||
            Read<int>(task + 0x260) != 1 || Read<std::uintptr_t>(task + 0x5C0) != 0) return false;
        for (unsigned i = 0; i < 32; ++i) {
            auto record = base + kRecords + i * 16;
            if (Read<std::uintptr_t>(record) != task || g_meta[i].task != task) continue;
            auto start = Read<std::uintptr_t>(task + 0x20);
            auto current = Read<std::uintptr_t>(task + 0x28);
            if (!start || current < start || current - start > kMaxPage) return false;
            key = {};
            strncpy_s(key.scene, reinterpret_cast<const char*>(base + kSceneName), _TRUNCATE);
            key.world = Read<std::uint8_t>(base + kNow);
            key.room = Read<std::uint8_t>(base + kNow + 1);
            key.slot = static_cast<std::uint8_t>(i);
            key.message = Read<std::uint16_t>(record + 8);
            key.actor = Read<std::uint16_t>(record + 10);
            key.frame = g_meta[i].frame;
            page = static_cast<std::uint32_t>(current - start);
            return true;
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
    return false;
}

// ---- field talk: the host side ---------------------------------------------------------------------------------------
void HostFieldSend(const Packet& p) {
    Store(p);
    for (int i = 0; i < 3; ++i) NetLinkSendRaw(&p, sizeof(p));
}
void HostFieldClose(const char* why) {
    if (!g_hostWin.open) return;
    g_hostWin.pkt.closed = 1;
    g_hostWin.open = false;
    g_hostWin.ended = true;
    HostFieldSend(g_hostWin.pkt);
    LogLine("dialogue sync: field talk host closes message %u window %u (%s)", g_hostWin.pkt.key.message,
        g_hostWin.pkt.key.frame, why);
}
// the host's update of one of its own field windows (before the game's own update runs)
void HostFieldUpdate(std::uintptr_t task, int kind) {
    if (!Connected() || RoomFollowAtWeaponChoice()) return;
    __try {
        const int state = Read<int>(task + kWinState), mode = Read<int>(task + kWinMode);
        const std::uint32_t msg = Read<std::uint32_t>(task + kWinMsg);
        if (state >= 3) {  // this window is done (closing); a repeat of the same address may open again
            if (g_hostWin.task == task) { HostFieldClose("window ended"); g_hostWin.ended = false; }
            return;
        }
        if (state != 2 || (mode != 1 && mode != 2) || msg > 0xFFFF) return;
        const bool same = g_hostWin.task == task && g_hostWin.pkt.key.message == msg &&
                          g_hostWin.pkt.key.actor == (kind == 2 ? 1 : 0);
        if (same && (g_hostWin.open || g_hostWin.ended)) return;  // already announced (or just ended: wait for state 3)
        std::uint32_t page = 0;
        if (!FieldPage(task, page)) return;
        if (g_hostWin.open) HostFieldClose("replaced by a new window");
        Packet p{kMagic, 1, NetLinkBuild(), {}, page, 0};
        strncpy_s(p.key.scene, "field", _TRUNCATE);
        p.key.world = Read<std::uint8_t>(GameBase() + kNow);
        p.key.room = Read<std::uint8_t>(GameBase() + kNow + 1);
        p.key.slot = kFieldSlot;
        p.key.message = static_cast<std::uint16_t>(msg);
        p.key.actor = kind == 2 ? 1 : 0;
        p.key.frame = ++g_hostFrame;
        g_hostWin.task = task;
        g_hostWin.pkt = p;
        g_hostWin.open = true;
        g_hostWin.ended = false;
        HostFieldSend(p);
        LogLine("dialogue sync: field talk host opens %s message %u window %u (page %u, mode %d, room %02X/%02X)",
            kind == 2 ? "examine" : "talk", p.key.message, p.key.frame, page, mode, p.key.world, p.key.room);
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
}

// ---- field talk: the friend side ---------------------------------------------------------------------------------
bool MirrorAlive(int* state) {
    if (!g_mirror) return false;
    if (!FieldKind(g_mirror)) return false;
    __try {
        const int s = Read<int>(g_mirror + kWinState);
        if (state) *state = s;
        return s < 7;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void MirrorClose(const char* why) {
    int state = 0;
    if (MirrorAlive(&state) && state < 4) {
        __try { *reinterpret_cast<volatile int*>(g_mirror + kWinState) = 4; } __except(EXCEPTION_EXECUTE_HANDLER) {}
    }
    LogLine("dialogue sync: field talk mirror closes message %u window %u (%s)", g_mirrorKey.message, g_mirrorKey.frame,
        why);
    g_mirrorDone = g_mirrorKey;
    g_mirrorHasDone = true;
    g_mirror = 0;
}
// the newest host window in our room that is still open and is not the one we already show / just closed
Entry* MirrorCandidate() {
    const ULONGLONG now = GetTickCount64();
    const std::uint8_t world = Read<std::uint8_t>(GameBase() + kNow), room = Read<std::uint8_t>(GameBase() + kNow + 1);
    Entry* best = nullptr;
    for (auto& e : g_cache) {
        if (e.until <= now || e.packet.key.slot != kFieldSlot || e.packet.closed) continue;
        if (e.packet.key.world != world || e.packet.key.room != room) continue;
        if (now + kKeepMs - e.until > kMirrorFreshMs) continue;  // the host stopped repeating it
        if (g_mirror && SameKey(e.packet.key, g_mirrorKey)) continue;
        if (g_mirrorHasDone && SameKey(e.packet.key, g_mirrorDone)) continue;
        if (!best || e.changed > best->changed) best = &e;
    }
    return best;
}
void MirrorOpen(const Entry& e) {
    const std::uint16_t msg = e.packet.key.message;
    const bool examine = e.packet.key.actor == 1;
    __try {
        if (!Fn<std::uintptr_t(__fastcall*)(int)>(kMsgLookup)(msg)) {
            LogLine("dialogue sync: field talk message %u is not loaded here: not mirrored", msg);
            g_mirrorDone = e.packet.key;
            g_mirrorHasDone = true;
            return;
        }
        auto alloc = Fn<void*(__fastcall*)(std::size_t)>(kAllocFn);
        void* window = alloc(0xDF8);
        if (!window) return;
        if (examine) Fn<void*(__fastcall*)(void*, int)>(kCheckCtor)(window, msg);
        else Fn<void*(__fastcall*)(void*, int)>(kTalkCtor)(window, msg);
        void* wrapper = alloc(0x28);
        if (!wrapper) { LogLine("dialogue sync: field talk wrapper allocation failed"); return; }
        Fn<void*(__fastcall*)(void*, void*)>(kWrapperCtor)(wrapper, window);
        g_mirror = reinterpret_cast<std::uintptr_t>(window);
        g_mirrorKey = e.packet.key;
        g_mirrorOpened = GetTickCount64();
        g_mirrorPageLogged = 0xFFFFFFFF;
        g_mirrorHasDone = false;
        LogLine("dialogue sync: field talk mirror opens %s message %u window %u (host page %u)",
            examine ? "examine" : "talk", msg, e.packet.key.frame, e.packet.page);
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        g_mirror = 0;
        g_mirrorDone = e.packet.key;
        g_mirrorHasDone = true;
        LogLine("dialogue sync: field talk mirror creation faulted (message %u): dropped", msg);
    }
}
// each game frame on a friend
void MirrorFrame() {
    if (!g_fieldTalk) return;
    int state = 0;
    if (g_mirror && !MirrorAlive(&state)) {  // the game freed it (state 7) or it closed itself
        LogLine("dialogue sync: field talk mirror window %u is gone", g_mirrorKey.frame);
        g_mirrorDone = g_mirrorKey;
        g_mirrorHasDone = true;
        g_mirror = 0;
    }
    const bool connected = Connected();
    if (g_mirror) {
        const char* why = nullptr;
        const Entry* cur = Find(g_mirrorKey);
        const std::uint8_t world = Read<std::uint8_t>(GameBase() + kNow), room = Read<std::uint8_t>(GameBase() + kNow + 1);
        if (!connected) why = "disconnect";
        else if (g_mirrorKey.world != world || g_mirrorKey.room != room) why = "room changed";
        else if (!FieldCalm(true)) why = "cutscene or menu";
        else if (GetTickCount64() - g_mirrorOpened > kMirrorWatchdogMs) why = "watchdog 90 s";
        else if (cur && cur->packet.closed) why = "host closed";
        else if (MirrorCandidate()) why = "new host window";
        if (why) MirrorClose(why);
    }
    if (!g_mirror && connected && FieldCalm(false)) {
        const Entry* e = MirrorCandidate();
        if (e) MirrorOpen(*e);
    }
}
// the update of our mirror window: the pad cannot turn its pages or confirm; the host's page does
void MirrorUpdate(void* object) {
    auto pressed = reinterpret_cast<volatile std::uint64_t*>(GameBase() + kPadPressed);
    const std::uint64_t saved = *pressed;
    *pressed = saved & ~kConfirmMask;
    __try {
        const auto task = reinterpret_cast<std::uintptr_t>(object);
        const Entry* e = Find(g_mirrorKey);
        std::uint32_t page = 0;
        // only a plain page (mode 1) is turned; a choice window (mode 2) is never confirmed here, so the game's choice
        // signal (0x3AABE0) never runs on a friend
        if (e && !e->packet.closed && Read<int>(task + kWinState) == 2 && Read<int>(task + kWinMode) == 1 &&
            FieldPage(task, page) && page < e->packet.page) {
            *pressed |= 4;
            if (page != g_mirrorPageLogged) {
                g_mirrorPageLogged = page;
                LogLine("dialogue sync: field talk mirror window %u page %u follows host page %u", g_mirrorKey.frame,
                    page, e->packet.page);
            }
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
    g_update(object);
    *pressed = saved;
}

void __fastcall HookEvent(const void* command, void* scheduler) {
    SceneCheck();
    int slot = -1;
    std::uint16_t frame = 0;
    __try {
        auto c = reinterpret_cast<std::uintptr_t>(command);
        if (Read<std::uint16_t>(c + 10) == 0 && Read<int>(GameBase() + kSceneState) == 3) {
            frame = Read<std::uint16_t>(c + 4);
            for (int i = 0; i < 32; ++i)
                if (!Read<std::uintptr_t>(GameBase() + kRecords + i * 16)) { slot = i; break; }
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) { slot = -1; }
    g_event(command, scheduler);
    if (slot >= 0) g_meta[slot] = {Read<std::uintptr_t>(GameBase() + kRecords + slot * 16), frame};
}

std::uint8_t __fastcall HookNext(void* printer) {
    Key key{};
    std::uint32_t page = 0;
    auto task = reinterpret_cast<std::uintptr_t>(printer) - 0x10;
    if (g_fieldTalk && g_host && g_hostWin.open && g_hostWin.task == task && Connected()) {
        // the host's field window turns a page (or ends): the friend's mirror follows
        const std::uint8_t result = g_next(printer);
        std::uint32_t after = 0;
        if (result && FieldPage(task, after)) {
            g_hostWin.pkt.page = after;
            HostFieldSend(g_hostWin.pkt);
            LogLine("dialogue sync: field talk host window %u page -> %u", g_hostWin.pkt.key.frame, after);
        } else if (!result) {
            HostFieldClose("last page");
        }
        return result;
    }
    bool tracked = g_host && Active() && Connected() && Identify(task, key, page);
    std::uint8_t result = g_next(printer);
    if (tracked) {
        std::uint32_t after = page;
        Key ignored{};
        if (Identify(task, ignored, after)) {
            Packet p{kMagic, 1, NetLinkBuild(), key, after, static_cast<std::uint8_t>(!result)};
            Store(p);
            for (int i = 0; i < 3; ++i) NetLinkSendRaw(&p, sizeof(p));
            LogLine("dialogue sync: host message %u frame %u page %u -> %u%s", key.message, key.frame,
                page, after, result ? "" : " (closed)");
        }
    }
    return result;
}

void __fastcall HookUpdate(void* object) {
    Key key{};
    std::uint32_t page = 0;
    auto task = reinterpret_cast<std::uintptr_t>(object);
    SceneCheck();
    if (g_fieldTalk) {
        if (g_host) {
            const int kind = FieldKind(task);
            if (kind) { HostFieldUpdate(task, kind); g_update(object); return; }
        } else if (g_mirror && task == g_mirror) {
            MirrorUpdate(object);
            return;
        }
    }
    if (g_host) {  // a message the host shows: announced at once (its first page), so the friend knows it is coming
        if (Active() && Connected() && Identify(task, key, page) && Read<int>(task + 0xA0) == 2) {
            // a replayed message finds its old entry: at page 0 with an entry that moved on (and has been quiet for
            // a moment, so a one-page message that just closed isn't taken for a new one) it starts over
            Entry* old = Find(key);
            if (old && !(page == 0 && (old->packet.page > 0 || old->packet.closed) &&
                         GetTickCount64() - old->changed > kRestartMs)) { g_update(object); return; }
            Packet p{kMagic, 1, NetLinkBuild(), key, page, 0};
            if (old) old->packet = p;  // overwrite, not merge
            if (old) old->changed = GetTickCount64();
            Store(p);
            for (int i = 0; i < 3; ++i) NetLinkSendRaw(&p, sizeof(p));
        }
        g_update(object);
        return;
    }
    if (!Active() || !Connected() || !Identify(task, key, page)) { g_update(object); return; }
    Entry* target = Find(key);
    {  // nothing (new) from the host for this message: after a while, our own presses work
        const ULONGLONG now = GetTickCount64();
        Wait* wait = nullptr;
        Wait* oldest = &g_wait[0];
        for (auto& w : g_wait) {
            if (w.task == task && w.message == key.message) wait = &w;
            if (w.since < oldest->since) oldest = &w;
        }
        if (!wait) { wait = oldest; *wait = {task, key.message, now, false}; }
        if (target && target->changed > wait->since) { wait->since = target->changed; wait->freed = false; }
        if (!wait->freed &&
            DialogueOwnPresses(target != nullptr, HostElsewhere(), HostShowsScene(key.scene), now - wait->since)) {
            wait->freed = true;
            LogLine("dialogue sync: friend message %u in '%.20s': the host doesn't show it: our own presses work",
                key.message, key.scene);
        }
        if (wait->freed) { g_update(object); return; }
    }
    auto pressed = reinterpret_cast<volatile std::uint64_t*>(GameBase() + kPadPressed);
    std::uint64_t saved = *pressed;
    *pressed = saved & ~kConfirmMask;  // only the host advances this scene's dialogue
    if (target && Read<int>(task + 0xA0) == 2 &&
        (target->packet.closed || page < target->packet.page)) {
        *pressed |= 4;
        LogLine("dialogue sync: friend message %u frame %u page %u follows host page %u%s", key.message,
            key.frame, page, target->packet.page, target->packet.closed ? " (closed)" : "");
    }
    g_update(object);
    *pressed = saved;
}
}

void DialogueSyncSetRole(bool host) {
    if (!g_on) return;
    g_host = host;
    std::memset(g_cache, 0, sizeof(g_cache));  // a new role starts without the old party's pages
    std::memset(g_wait, 0, sizeof(g_wait));
    g_tick = 0;
    g_hostWin = {};
    g_mirror = 0;  // a mirror window left over just ends on its own (the title screen)
    g_mirrorHasDone = false;
}

bool DialogueSyncMirrorOpen() { return g_mirror != 0; }

void DialogueSyncInit(bool host) {
    g_scenes = SettingInt("KH2COOP_SCENE_TEXT", 1) == 1;
    constexpr std::uint8_t eventBytes[]{0x40,0x57,0x41,0x57,0x48,0x83,0xEC,0x28};
    constexpr std::uint8_t updateBytes[]{0x40,0x53,0x48,0x83,0xEC,0x20,0x48,0x8B,0xD9};
    constexpr std::uint8_t nextBytes[]{0x40,0x53,0x48,0x83,0xEC,0x20,0x48,0x8B,0xD9,0x48,0x8B,0x49,0x18};
    g_on = InstallHook(0x2D0100, eventBytes, sizeof(eventBytes), reinterpret_cast<void*>(HookEvent),
                        reinterpret_cast<void**>(&g_event), "event message (dialogue sync)") &&
           InstallHook(0x3B0950, nextBytes, sizeof(nextBytes), reinterpret_cast<void*>(HookNext),
                        reinterpret_cast<void**>(&g_next), "message next page (dialogue sync)") &&
           InstallHook(0x3BCE30, updateBytes, sizeof(updateBytes), reinterpret_cast<void*>(HookUpdate),
                        reinterpret_cast<void**>(&g_update), "message update (dialogue sync)");
    if (g_on) {
        // the game functions the friend's mirror window needs (first bytes of the supported exe)
        auto code = [](std::uintptr_t rva, const std::uint8_t* b, std::size_t n) {
            return ExeCodeIs(rva, b, n);  // kMsgLookup may already be hooked (link_menu): compare the game's original bytes
        };
        constexpr std::uint8_t allocB[]{0x48,0x8B,0xD1,0x45,0x33,0xC0,0x48,0x8B,0x0D};
        constexpr std::uint8_t talkB[]{0x40,0x53,0x48,0x83,0xEC,0x40,0xC7,0x44,0x24,0x38,0x00,0x00};
        constexpr std::uint8_t checkB[]{0x40,0x53,0x48,0x83,0xEC,0x40,0xC7,0x44,0x24,0x38,0x03,0x00};
        constexpr std::uint8_t wrapB[]{0x40,0x53,0x48,0x83,0xEC,0x20,0xC7,0x41,0x10,0x00,0x00,0x00};
        constexpr std::uint8_t lookB[]{0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x6C,0x24,0x10,0x48,0x89};
        __try {
            g_fieldTalk = code(kAllocFn, allocB, sizeof allocB) && code(kTalkCtor, talkB, sizeof talkB) &&
                          code(kCheckCtor, checkB, sizeof checkB) && code(kWrapperCtor, wrapB, sizeof wrapB) &&
                          code(kMsgLookup, lookB, sizeof lookB);
        } __except(EXCEPTION_EXECUTE_HANDLER) { g_fieldTalk = false; }
        LogLine("dialogue sync: field talk mirror %s", g_fieldTalk ? "on (the host's Talk / Examine windows open on friends in the room)"
                                                                   : "OFF (game code differs)");
    }
    LogLine("dialogue sync: %s", !g_on ? "OFF (hook mismatch)"
                             : g_scenes ? "on: the text pages of every cutscene follow the host" : "cutscene text pages: everybody turns their own");
    DialogueSyncSetRole(host);
}
void DialogueSyncOnPacket(const char* data, int size) {
    if (!g_on || g_host || size != sizeof(Packet)) return;
    if (!sender_rules::FromHost(NetLinkReceivePlayerId())) return;  // only the host's pages
    Packet p{};
    std::memcpy(&p, data, sizeof(p));
    const bool field = p.key.slot == kFieldSlot;  // a field talk window: no cutscene needed, no Active() test
    if (field ? !g_fieldTalk : !Active()) return;
    if (p.magic != kMagic || p.version != 1 || p.build != NetLinkBuild() || (p.key.slot >= 32 && !field) ||
        p.page > kMaxPage || p.closed > 1 || p.key.scene[31] != 0) return;
    Store(p);
}
void DialogueSyncFrame() {
    if (g_on && !g_host) { MirrorFrame(); return; }
    if (!g_on || !g_host || !Connected() || ++g_tick % 10 != 0) return;
    auto now = GetTickCount64();
    if (g_hostWin.open) {  // keep the open window announced past the 10 s resend, and notice one that vanished
        if (!FieldKind(g_hostWin.task)) HostFieldClose("window gone");
        else HostFieldSend(g_hostWin.pkt);
    }
    for (const auto& e : g_cache)
        if (e.sendUntil > now) NetLinkSendRaw(&e.packet, sizeof(e.packet));
}
}
