// A friend's story Talk goes to a party vote. The host owns the story: in the prologue many story moments start with a
// Talk (Hayner and the Struggle, the job board, Seifer), and a Talk run only in a friend's game could move that
// friend's story ahead of the others.
//
// - The host talks at once, as before.
// - A friend's Talk (or another labelled action) on a STORY person is held: it never runs in the friend's game. The
//   friend's game asks the host, and every player gets a short vote: the information bar at the top says who asks, and
//   the triangle prompt reads Agree. More than half of the players must agree (the one who asks counts as yes, no
//   answer counts as no), within kVoteMs. The host can skip the vote: the host's Agree passes it at once.
// - When it passes, the host's game plays that talk with the host's own player, as if the host had pressed it, and the
//   mod's mirroring (dialogue_sync, scene_sync, mission_sync, follow) takes everyone along.
// - A plain chat (a message only), a shop, a save point, a chest and the pick-ups stay local.
//
// Story or not: a Talk / Examine press runs the person's "libretto" script (its
// id at the actor's +0x620; the world's table at *(exe+0x2AE5810): {u32 version, u32 count, count x {u16 id, u16 aux,
// u32 offset}} sorted by id, then {u16 op, u16 n, u32 args[n]} up to op 0). Op 1 shows a message, ops 2 and 4-8 wait
// and fade; only op 3 (signal) can change the story (exe+0x3AABE0 -> the room's AreaSettings: an event, a jump, a
// progress flag, a mission). A signal in kMenuSignals opens a game screen (a shop, synthesis): local. A labelled action
// (Enter Tournament, Ask About Missions, Train, Listen To The Story, Depart...) is story too, and so are Pick It Up /
// Take It: the game uses them for story objects only (the Struggle bats: the bat choice starts the match;
// dropped items are picked up by walking over them), while the people's talks there are plain chats.
// The press is caught where the player's command step reads its menu (exe+0x3A89A0): before anything has run.

#include "talk_vote.hpp"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "dialogue_sync.hpp"
#include "follow.hpp"
#include "link_watch.hpp"
#include "party_link.hpp"
#include "puppet.hpp"
#include "reliable_link.hpp"
#include "offsets.hpp"

namespace kh2coop {

namespace {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using addr_t = std::uintptr_t;

constexpr u32 kTag = 0x7632484B;  // "KH2v"
constexpr u16 kWireVersion = 1;
enum : u8 { kAsk = 1, kOpen = 2, kAnswer = 3, kResult = 4 };

#pragma pack(push, 1)
struct VotePacket {
    u32 tag;
    u16 version;
    u32 build;
    u8 type;
    u8 asker;      // the player who asked (Open / Result)
    u16 vote;      // the host's vote number
    u8 world, room;
    u16 command;   // the command the friend pressed
    u32 object;    // the person's object id
    u16 serial;    // its spawn record's serial (0: none)
    float pos[3];  // where it stands
    u32 part;      // the target info's part
    u8 passed;     // Result
    u8 pad[3];
};
#pragma pack(pop)
static_assert(sizeof(VotePacket) == 44, "KH2v packet");
static_assert(sizeof(VotePacket) <= kReliableMaxInner, "KH2v packet rides the reliable channel");

// ---- the game ----------------------------------------------------------------------------------------------------
constexpr addr_t kPlayerTickBase = static_cast<addr_t>(::kh2coop::offsets::kPlayerTickBase);   // void (player): reads its command menu's request and uses it
const u8 kPlayerStepBytes[12] = {0x40, 0x57, 0x48, 0x83, 0xEC, 0x50, 0x8B, 0x81, 0xB8, 0x09, 0x00, 0x00};
constexpr addr_t kSetRequest = 0x3D7F30;   // (request, command, target info, entry): a command menu selection
const u8 kSetRequestBytes[10] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20};
constexpr addr_t kClearRequest = 0x3D7F00; // (request)
const u8 kClearRequestBytes[10] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x33, 0xC0, 0x48, 0x8B};
constexpr addr_t kCommandRow = 0x3B68B0;   // (command) -> its 0x30-byte row: +2 the kind, +8 its name's message
constexpr addr_t kUsable = 0x3BA070;       // (player, row): the player can use a command now
constexpr addr_t kFindBySerial = static_cast<addr_t>(::kh2coop::offsets::kFindBySerial);     // (serial) -> the actor of that spawn record
constexpr addr_t kInfoInit = 0x3BDA50;     // (info)
constexpr addr_t kInfoOf = 0x3BEE60;       // (info, actor, part)
constexpr addr_t kDecode = 0x4AD270;       // (handle) -> pointer
constexpr addr_t kOffer = 0x3B2850;        // (menu, slot, command, info, 1, priority): a reaction prompt this frame
constexpr addr_t kInfoShow = 0x17B710;     // (text): the information bar at the top
constexpr addr_t kInfoHide = 0x17AF80;     // (text)
const u8 kInfoShowBytes[9] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9};
const u8 kOfferBytes[10] = {0x48, 0x89, 0x6C, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x30};
constexpr addr_t kInfoWindow = 0xABE828;   // u64: the information bar (0 before the field)
constexpr addr_t kLibretto = 0x2AE5810;    // u64: the world's talk scripts
constexpr addr_t kListHead = static_cast<addr_t>(::kh2coop::offsets::kListHead);   // u64: our player (the actor list's head)
constexpr addr_t kNow = static_cast<addr_t>(::kh2coop::offsets::kNow);    // u8 world, u8 room
constexpr addr_t kOpenMenu = 0x7435D0, kFrozenGroups = 0x2A171E8, kSceneState = 0xB65210, kEventOn = static_cast<addr_t>(::kh2coop::offsets::kEventObject),
                 kFieldReady = static_cast<addr_t>(::kh2coop::offsets::kInField);
// actor
constexpr addr_t kMenuOf = 0xDD0, kRecord = 0x9F0, kObjectRow = 0x918, kPosition = 0x670, kTalkId = 0x620,
                 kNextHandle = 0xA90;
// command kinds and ids
constexpr u16 kKindExamine = 0x1E, kKindTalk = 0x1F;
constexpr u16 kAgreeCommand = 10;          // the in-window "Talk": our Agree prompt (its label made ours meanwhile)
constexpr u16 kTextVote = 0x7F60, kTextAgree = 0x7F61;
// A signal that opens one of the game's screens (shops, synthesis: exe+0x2E4570); 0x65 and 0x76 (a train, travel)
// are story.
constexpr u32 kMenuSignals[] = {0x46, 0x59, 0x16, 0x4F, 0x57, 0x58, 0x62, 0x64, 0x81};

constexpr u32 kVoteMs = 15000;
constexpr u32 kAskCooldownMs = 1500;
constexpr u32 kAfterVoteMs = 4000;  // no new ask this long after a vote closed (its talk may still be starting)

using StepFn = void(__fastcall*)(addr_t);
StepFn g_realStep = nullptr;

template <typename T>
T Read(addr_t a) {
    return *reinterpret_cast<const volatile T*>(a);
}
template <typename T>
T Fn(addr_t rva) {
    return reinterpret_cast<T>(GameBase() + rva);
}
addr_t Decode(u32 handle) { return handle ? Fn<addr_t(__fastcall*)(u32)>(kDecode)(handle) : 0; }
addr_t Own() { return Read<addr_t>(GameBase() + kListHead); }
bool CodeIs(addr_t rva, const u8* bytes, std::size_t n) {
    return kh2coop::ExeCodeIs(rva, bytes, n);
}

bool Calm() {
    const addr_t b = GameBase();
    return !DialogueSyncMirrorOpen() && Read<u8>(b + kFieldReady) != 0 && Read<u8>(b + kOpenMenu) == 0xFF &&
           Read<u32>(b + kFrozenGroups) == 0 &&
           Read<u32>(b + kSceneState) != 3 && Read<u32>(b + kEventOn) == 0;
}

// ---- story or not ------------------------------------------------------------------------------------------------
bool MenuSignal(u32 sig) {
    for (u32 s : kMenuSignals)
        if (s == sig) return true;
    return false;
}
// The talk script `id` signals the story (an op 3 outside kMenuSignals).
bool ScriptSignalsStory(u32 id) {
    __try {
        const addr_t lib = Read<addr_t>(GameBase() + kLibretto);
        if (!lib || !id) return false;
        const u32 count = Read<u32>(lib + 4);
        int lo = 0, hi = static_cast<int>(count) - 1;
        addr_t stream = 0;
        while (lo <= hi && count < 100000) {
            const int mid = (lo + hi) / 2;
            const u16 key = Read<u16>(lib + 8 + 8 * mid);
            if (key == static_cast<u16>(id)) {
                stream = lib + Read<u32>(lib + 8 + 8 * mid + 4);
                break;
            }
            if (key < static_cast<u16>(id)) lo = mid + 1;
            else hi = mid - 1;
        }
        if (!stream) return false;
        for (int step = 0; step < 512; ++step) {
            const u16 op = Read<u16>(stream), n = Read<u16>(stream + 2);
            if (op == 0) return false;
            if (op == 3 && n >= 1 && !MenuSignal(Read<u32>(stream + 4))) return true;
            stream += 4 + 4 * static_cast<addr_t>(n);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}
bool PlainCommand(u16 command) {
    switch (command) {
        case 0x1F: case 0x279: case 0x282:            // Talk
        case 0x1E: case 0x25C: case 0x102: case 0x103:  // Examine
            return true;
        default:
            return false;
    }
}
// The Dream weapons' Take It (0x22E) in the Station of Awakening (02/20) is each player's own weapon choice (Sora's
// growth): it plays in that player's game, never through a vote in the host's (follow.cpp lets a friend stay for it).
constexpr u16 kTakeIt = 0x22E;
bool OwnChoice(u16 command) {
    const u8 world = Read<u8>(GameBase() + kNow), room = Read<u8>(GameBase() + kNow + 1);
    return command == kTakeIt && world == 2 && room == 0x20;
}
bool IsStory(u16 command, u16 kind, addr_t target) {
    if (kind != kKindTalk && kind != kKindExamine) return false;  // Open, Save, a script reaction (reaction_sync)
    if (OwnChoice(command)) return false;
    if (!PlainCommand(command)) return true;  // Enter Tournament, Ask About Missions, Train, Depart...
    return target && ScriptSignalsStory(Read<u32>(target + kTalkId));
}

// ---- state -------------------------------------------------------------------------------------------------------
bool g_on = false, g_host = false;
u32 g_lastAskMs = 0;
// the vote that is open (every game)
bool g_open = false, g_answered = false;
u16 g_vote = 0;
u32 g_openMs = 0;
u8 g_text[96]{}, g_agree[16]{};
u16 g_savedLabel = 0;
bool g_labelPatched = false;
bool g_barShown = false;
u32 g_resultMs = 0;  // the result line shows this long, then the bar is put away
// the host's tally and the talk it plays
VotePacket g_request{};
u32 g_yes = 0;
bool g_replay = false;
u32 g_agreedMs = 0, g_agreedLoads = 0;  // when it passed; RoomFollowRoomChanges() then
u16 g_nextVote = 1;

void Encode(const char* in, u8* out, unsigned size) {
    unsigned n = 0;
    for (const char* c = in; *c && n + 1 < size; ++c) {
        const char ch = *c;
        out[n++] = ch >= 'A' && ch <= 'Z' ? static_cast<u8>(0x2E + (ch - 'A'))
                 : ch >= 'a' && ch <= 'z' ? static_cast<u8>(0x9A + (ch - 'a'))
                 : ch >= '0' && ch <= '9' ? static_cast<u8>(0x90 + (ch - '0'))
                 : ch == '.' ? 0x4F : ch == '-' ? 0x54 : ch == '?' ? 0x49 : ch == '!' ? 0x48 : 1;
    }
    out[n] = 0;
}

void Send(VotePacket p) {
    p.tag = kTag;
    p.version = kWireVersion;
    p.build = NetLinkBuild();
    // must-arrive: the host's open / result reach every friend, a friend's ask / answer reach the host (member 0)
    if (p.type == kOpen || p.type == kResult)
        ReliableBroadcast("talk", &p, static_cast<int>(sizeof(p)));
    else
        ReliableSendNoted("talk", 0, &p, static_cast<int>(sizeof(p)));
}

unsigned Connected() {  // the players in the party now, with us (a busy game still counts)
    unsigned n = 1;
    const unsigned me = NetLinkPlayerId();
    for (unsigned id = 0; id < kPartyPlayerCount; ++id) {
        if (id != me && NetLinkPlayerPlays(id)) ++n;
    }
    return n;
}
unsigned Count(u32 mask) {
    unsigned n = 0;
    for (; mask; mask &= mask - 1) ++n;
    return n;
}

// ---- the prompt (every game) --------------------------------------------------------------------------------------
void PatchLabel(bool ours) {
    __try {
        const addr_t row = Fn<addr_t(__fastcall*)(int)>(kCommandRow)(kAgreeCommand);
        if (!row) return;
        auto* label = reinterpret_cast<volatile u16*>(row + 8);
        if (ours && !g_labelPatched) {
            g_savedLabel = *label;
            *label = static_cast<u16>(0x8000 | kTextAgree);
            g_labelPatched = true;
        } else if (!ours && g_labelPatched) {
            *label = g_savedLabel;
            g_labelPatched = false;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
void ShowBar(const char* text) {
    __try {
        if (!Read<addr_t>(GameBase() + kInfoWindow)) return;
        Encode(text, g_text, sizeof(g_text));
        Fn<void(__fastcall*)(const u8*)>(kInfoShow)(g_text);
        g_barShown = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
void HideBar() {
    __try {
        if (g_barShown && Read<addr_t>(GameBase() + kInfoWindow)) Fn<void(__fastcall*)(const u8*)>(kInfoHide)(g_text);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    g_barShown = false;
}
// A line on the bar that goes away by itself.
void Notice(const char* text) {
    HideBar();
    ShowBar(text);
    g_resultMs = NetLinkNowMs() | 1u;
}
void OfferAgree() {
    __try {
        const addr_t own = Own();
        if (!own) return;
        const addr_t menu = Read<addr_t>(own + kMenuOf);
        if (!menu) return;
        alignas(16) u32 info[8]{};
        Fn<void(__fastcall*)(void*)>(kInfoInit)(info);
        Fn<void(__fastcall*)(void*, addr_t, int)>(kInfoOf)(info, own, 0);
        Fn<std::int64_t(__fastcall*)(addr_t, int, int, const void*, u8, int)>(kOffer)(menu, 1, kAgreeCommand, info, 1, 100);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
void OpenVote(u16 vote, u8 asker) {
    if (g_resultMs) HideBar();
    g_resultMs = 0;
    g_open = true;
    g_vote = vote;
    g_openMs = NetLinkNowMs();
    g_answered = asker == NetLinkPlayerId();  // the one who asked has said yes
    char text[64];
    std::snprintf(text, sizeof(text), "Player %u asks to talk. Agree?", static_cast<unsigned>(asker) + 1);
    ShowBar(text);
    PatchLabel(true);
    LogLine("talk vote: vote %u open: player %u asks to talk", vote, asker + 1u);
}
void CloseVote(bool passed) {
    if (!g_open) return;
    g_open = false;
    g_lastAskMs = NetLinkNowMs() + kAfterVoteMs;  // a friend asks again only after a pause
    PatchLabel(false);
    Notice(passed ? "The party agreed." : "Not enough players agreed.");
    LogLine("talk vote: vote %u %s", g_vote, passed ? "passed" : "did not pass");
}

// ---- the host ----------------------------------------------------------------------------------------------------
void HostResult(bool passed) {
    VotePacket r = g_request;
    r.type = kResult;
    r.vote = g_vote;
    r.passed = passed ? 1 : 0;
    Send(r);
    CloseVote(passed);
    if (passed) {
        g_replay = true;  // waits until we are calm (AgreedTalkStale)
        g_agreedMs = NetLinkNowMs();
        g_agreedLoads = RoomFollowRoomChanges();
    }
}
void HostTally() {
    if (!g_open) return;
    if (g_yes & 1u) {  // the host agreed: the host skips the vote
        HostResult(true);
        return;
    }
    if (Count(g_yes) * 2 > Connected()) HostResult(true);
}
void HostOnAsk(const VotePacket& p, unsigned sender) {
    if (g_open || g_replay || !Calm()) {  // a vote is open, its talk is still to start, or we are in a talk/scene
        static int dropped = 0;
        if (dropped++ < 10) LogLine("talk vote: player %u asked while the host is busy: dropped", sender + 1);
        return;
    }
    if (!TalkAskHere(p.world, p.room, Read<u8>(GameBase() + kNow), Read<u8>(GameBase() + kNow + 1))) {
        static int elsewhere = 0;
        if (elsewhere++ < 10) LogLine("talk vote: player %u asked from another room: dropped", sender + 1);
        return;
    }
    g_request = p;
    g_request.asker = static_cast<u8>(sender);
    g_yes = 1u << sender;
    const u16 vote = g_nextVote++;
    VotePacket o = g_request;
    o.type = kOpen;
    o.vote = vote;
    Send(o);
    OpenVote(vote, static_cast<u8>(sender));
    HostTally();
}
// The person the friend talked to, in our game: by its spawn serial (the same room file everywhere), else by object id
// and position.
addr_t FindPerson(const VotePacket& p) {
    __try {
        if (p.serial) {
            const addr_t a = Fn<addr_t(__fastcall*)(int)>(kFindBySerial)(p.serial);
            if (a && Read<addr_t>(a + kObjectRow) && Read<u32>(Read<addr_t>(a + kObjectRow)) == p.object) return a;
        }
        addr_t best = 0;
        float bestD = 400.0f * 400.0f;
        addr_t a = Own();
        for (int n = 0; a && n < 512; ++n) {
            const addr_t row = Read<addr_t>(a + kObjectRow);
            if (row && Read<u32>(row) == p.object) {
                const float dx = Read<float>(a + kPosition) - p.pos[0], dz = Read<float>(a + kPosition + 8) - p.pos[2];
                if (dx * dx + dz * dz < bestD) {
                    bestD = dx * dx + dz * dz;
                    best = a;
                }
            }
            a = Decode(Read<u32>(a + kNextHandle));
        }
        return best;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}
// In our player's command step, before the game reads the menu: the talk the party agreed to, as our own press.
void HostReplay(addr_t player) {
    __try {
        const addr_t b = GameBase();
        const bool sameRoom = TalkAskHere(g_request.world, g_request.room, Read<u8>(b + kNow), Read<u8>(b + kNow + 1));
        if (AgreedTalkStale(sameRoom, RoomFollowRoomChanges() != g_agreedLoads, NetLinkNowMs() - g_agreedMs)) {
            g_replay = false;
            LogLine("talk vote: the agreed talk is dropped: %s", sameRoom ? "too long ago, or a room was loaded since"
                                                                         : "the host is in another room now");
            return;
        }
        if (!Calm()) return;
        const addr_t menu = Read<addr_t>(player + kMenuOf);
        if (!menu || Read<u16>(menu + 8) != 0) return;  // the host is choosing something itself
        const addr_t row = Fn<addr_t(__fastcall*)(int)>(kCommandRow)(g_request.command);
        if (!row || Read<u16>(row) != g_request.command) {
            g_replay = false;
            return;
        }
        if (!Fn<u8(__fastcall*)(addr_t, addr_t)>(kUsable)(player, row)) return;  // hurt, airborne: next frame
        const addr_t person = FindPerson(g_request);
        if (!person) {
            g_replay = false;
            LogLine("talk vote: the person (object %#x serial %u) is not in the host's room: dropped", g_request.object,
                g_request.serial);
            return;
        }
        alignas(16) u32 info[8]{};
        Fn<void(__fastcall*)(void*)>(kInfoInit)(info);
        Fn<void(__fastcall*)(void*, addr_t, int)>(kInfoOf)(info, person, static_cast<int>(g_request.part));
        Fn<void(__fastcall*)(addr_t, int, const void*, addr_t)>(kSetRequest)(menu + 8, g_request.command, info, 0);
        g_replay = false;
        LogLine("talk vote: the host plays the agreed talk (command %#x, object %#x)", g_request.command, g_request.object);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_replay = false;
        LogLine("talk vote: the agreed talk faulted; dropped");
    }
}

// ---- the friend --------------------------------------------------------------------------------------------------
// Our press, before the game uses it: a story talk is held and asked for.
void FriendHold(addr_t player) {
    __try {
        const addr_t menu = Read<addr_t>(player + kMenuOf);
        if (!menu) return;
        const u16 command = Read<u16>(menu + 8);
        if (!command || !(Read<u8>(menu + 0xC) & 0x10)) return;  // no reaction press
        const addr_t row = Fn<addr_t(__fastcall*)(int)>(kCommandRow)(command);
        if (!row) return;
        const u16 kind = Read<u16>(row + 2);
        // the host's field talk window is up here (dialogue sync): no Talk / Examine of our own meanwhile (the press is
        // dropped); any other reaction command (Pick Up, a fight's) goes on as usual
        if (DialogueSyncMirrorOpen() && (kind == kKindTalk || kind == kKindExamine)) {
            Fn<void(__fastcall*)(addr_t)>(kClearRequest)(menu + 8);
            return;
        }
        const addr_t target = Decode(Read<u32>(menu + 0x10));
        // The prompt's own label (menu +0xB42, exe+0x2A11162 for our player's menu): "Pick It Up" (0x22B) on a Struggle
        // bat is pressed as a plain Talk (0x1F) whose script only shows the bat choice; the label tells it apart.
        const u16 shown = Read<u16>(menu + 0xB42);
        const u16 judged = (shown && shown != command && !PlainCommand(shown)) ? shown : command;
        const bool story = IsStory(judged, kind, target);
        static int logged = 0;
        if (logged++ < 30)
            LogLine("talk vote: our press %#x (prompt %#x, kind %#x, talk %u): %s", command, shown, kind,
                target ? Read<u32>(target + kTalkId) : 0u, story ? "a story talk" : "stays ours");
        if (!story) return;
        const u32 now = NetLinkNowMs();
        const bool cooling = static_cast<std::int32_t>(now - g_lastAskMs) < static_cast<std::int32_t>(kAskCooldownMs);
        PeerPose host{};
        const bool hostHere = !NetLinkPlayerRecent(0, host, 2000) ||
                              TalkAskHere(Read<u8>(GameBase() + kNow), Read<u8>(GameBase() + kNow + 1), host.world, host.room);
        const FriendPress press = FriendTalkPress(LinkGuardHostHere(), g_open, cooling, g_barShown, hostHere);
        if (press == FriendPress::Game) return;
        Fn<void(__fastcall*)(addr_t)>(kClearRequest)(menu + 8);  // never runs here
        if (press == FriendPress::Wait) Notice("Wait a moment and try again.");
        if (press == FriendPress::Elsewhere) Notice("The host is in another room.");
        if (press != FriendPress::Ask) return;
        g_lastAskMs = now;
        VotePacket p{};
        p.type = kAsk;
        p.world = Read<u8>(GameBase() + kNow);
        p.room = Read<u8>(GameBase() + kNow + 1);
        p.command = command;
        if (target) {
            const addr_t objRow = Read<addr_t>(target + kObjectRow);
            p.object = objRow ? Read<u32>(objRow) : 0;
            const addr_t rec = Read<addr_t>(target + kRecord);
            p.serial = rec ? Read<u16>(rec + 0x1E) : 0;
            for (int k = 0; k < 3; ++k) p.pos[k] = Read<float>(target + kPosition + 4 * k);
        }
        p.part = Read<u32>(menu + 0x14);
        Send(p);
        Notice("Asking the party...");  // the vote's own line replaces it
        LogLine("talk vote: our story talk (command %#x, object %#x) goes to a party vote", command, p.object);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void __fastcall HookStep(addr_t player) {
    if (g_on && player && player == Own() && CoopOn()) {
        if (g_host) {
            if (g_replay) HostReplay(player);
        } else {
            FriendHold(player);
        }
    }
    g_realStep(player);
}

}  // namespace

void TalkVoteSetRole(bool host) {
    if (g_open) CloseVote(false);
    g_host = host;
    g_replay = false;
}

void TalkVoteInit(bool host) {
    static bool hooked = false;
    g_on = CodeIs(kSetRequest, kSetRequestBytes, sizeof kSetRequestBytes) &&
           CodeIs(kClearRequest, kClearRequestBytes, sizeof kClearRequestBytes) &&
           CodeIs(kInfoShow, kInfoShowBytes, sizeof kInfoShowBytes) && CodeIs(kOffer, kOfferBytes, sizeof kOfferBytes);
    if (g_on && !hooked)
        hooked = InstallHook(kPlayerTickBase, kPlayerStepBytes, sizeof kPlayerStepBytes, reinterpret_cast<void*>(&HookStep),
                             reinterpret_cast<void**>(&g_realStep), "player command step (story talk vote)");
    g_on = g_on && hooked;
    Encode("Agree", g_agree, sizeof(g_agree));
    LogLine("talk vote: %s", g_on ? "on: a friend's story talk goes to a party vote (the host can decide alone)"
                                  : "off (the game code differs or the hook failed)");
    TalkVoteSetRole(host);
}

void TalkVoteFrame() {
    if (!g_on) return;
    if (g_resultMs && !g_open && NetLinkNowMs() - g_resultMs > 3000) {
        HideBar();
        g_resultMs = 0;
    }
    if (!g_open) return;
    if (!g_host && !LinkGuardHostHere()) {  // nobody would count our Agree: put the vote away
        CloseVote(false);
        HideBar();
        return;
    }
    if (NetLinkNowMs() - g_openMs > kVoteMs + (g_host ? 0u : 2000u)) {
        if (g_host) HostResult(false);
        else CloseVote(false);
        return;
    }
    if (!g_answered && Calm()) OfferAgree();
}

void TalkVoteOnPacket(const char* buf, int n) {
    if (!g_on || n != static_cast<int>(sizeof(VotePacket))) return;
    VotePacket p;
    std::memcpy(&p, buf, sizeof(p));
    if (p.version != kWireVersion || p.build != NetLinkBuild()) return;
    const unsigned sender = NetLinkReceivePlayerId();
    if (sender >= kPartyPlayerCount || sender == NetLinkPlayerId()) return;
    if (g_host) {
        if (p.type == kAsk) HostOnAsk(p, sender);
        else if (p.type == kAnswer && g_open && p.vote == g_vote) {
            g_yes |= 1u << sender;
            HostTally();
        }
        return;
    }
    if (sender != 0) return;  // only the host runs the vote
    if (p.type == kOpen) OpenVote(p.vote, p.asker);
    else if (p.type == kResult && g_open && p.vote == g_vote) CloseVote(p.passed != 0);
}

bool TalkVoteOnReaction(std::uintptr_t target, std::uintptr_t user, std::uint32_t command) {
    if (!g_on || !g_open || g_answered || command != kAgreeCommand) return false;
    const addr_t own = Own();
    if (!own || user != own || target != own) return false;
    g_answered = true;
    LogLine("talk vote: we agree (vote %u)", g_vote);
    if (g_host) {
        g_yes |= 1u;
        HostTally();
    } else {
        VotePacket p{};
        p.type = kAnswer;
        p.vote = g_vote;
        Send(p);
    }
    return true;
}

const std::uint8_t* TalkVoteMessage(int id) {
    const int base = id & 0x7FFF;
    if (base == kTextAgree) return g_agree;
    if (base == kTextVote && g_text[0]) return g_text;
    return nullptr;
}

}  // namespace kh2coop
