// The party lobby's characters in 3D (lobby_models.hpp).
//
// The pause menu's characters stand in a Tz::MenuObj, a part of the 2D scene with up to four models: each is drawn on a
// picture of its own (512 x 416, its own depth) and that picture is put on the screen at the card's offset. party_menu.cpp
// has a second one for players 5 to 7. Here every player has one, listed between the pillars and the name plates, so what is
// made later still stands in front. All in memory of ours and never freed.
//   constructor exe+0x2FE790 (memory, cards); listed with exe+0x2FFBA0 (it, layer), then updated and drawn by the game;
//   +0x28 of its table: a card gets an object's model (exe+0x3E63D0 from the file list, so the files must be in) and a
//   motion of its set (0 stands; the pause menu walks on the spot, 139, exe+0x3065FB); exe+0x2FEF00 frees the models and lets the part go.
// Files: exe+0x3E0460 (object with bit 29, group 5100, 0x1E) asks for them as the pause menu does, exe+0x39D460(0) starts the
// reads. Both only while no read runs (exe+0x39DCC0). The group is dropped when the page closes: its files stay in memory, but
// the next read may take their room. So a file that is there counts only while a group holds it (CharacterModelHeld).
// A model's own data comes from the open menu's heap *(exe+0x9006D0), which the title has not: one of ours (exe+0x19C3A0
// makes it in any buffer) stands there while a model is made or taken away.
// The pose is ours (lobby_poses.hpp), given to the game as a motion of the "raw" kind: every bone's
// matrix in the character's own space, a few frames a second; the game goes smoothly from one to the next and starts over.
// Drawing: a model is written as a packet at *(exe+0xAC79A0), null at the title (the field, the gummi route and the scenes
// each make the buffer as they start: exe+0x1A0380 resets the renderer, exe+0x19E4F0 (heap, 0x100, 0x100000) makes it,
// exe+0x19FFD0 (heap) gives it back). Its two halves take turns: exe+0x1A0460 (0) once a frame.

#include "lobby_models.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "character_catalog.hpp"
#include "character_skin.hpp"
#include "common.hpp"
#include "lobby_poses.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kConstruct = 0x2FE790, kCard = 0x2FEB20, kClear = 0x2FEF00, kList = 0x2FFBA0, kListed = 0x166E20;
constexpr std::uintptr_t kAskMenuModel = 0x3E0460, kStartReads = 0x39D460, kReading = 0x39DCC0, kDropFiles = 0x39CCA0;
constexpr std::uintptr_t kMenuHeap = 0x9006D0, kMakeHeap = 0x19C3A0;
constexpr std::size_t kHeapBytes = 0x800000;  // a character takes about 0.4 MB (the pause menu has 0x68000 for three)
constexpr std::uintptr_t kPacket = 0xAC79A0, kResetRenderer = 0x1A0380, kMakePackets = 0x19E4F0, kEndPackets = 0x19FFD0, kNextPackets = 0x1A0460;
constexpr std::size_t kPacketHeapBytes = 0x300000;  // 0x100000 of packets and 0x100 things to draw, as the field has: 1.5 MB
constexpr std::uintptr_t kFar = 0x5B22E8;     // the card's distance in the pause menu
constexpr std::uintptr_t kSceneKind = 0x9006B4;  // 4: the title
constexpr std::uint8_t kConstructBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57};
constexpr std::uint8_t kCardBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x48};
constexpr std::uint8_t kClearBytes[] = {0x40, 0x56, 0x48, 0x83, 0xEC, 0x40, 0x80, 0xB9, 0xF0, 0x18, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xF1};
constexpr std::uint8_t kAskBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x8B};

constexpr std::uintptr_t kModelOf = 0x3E62E0, kMotionOf = 0x1C5F20;  // of a file list; a motion's object, made in the data's first 0x90 bytes
constexpr std::uint8_t kModelOfBytes[] = {0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x49, 0x10, 0x45, 0x33, 0xC0, 0x41, 0x8D, 0x50, 0x04, 0xE8};
constexpr std::uint8_t kMotionOfBytes[] = {0x48, 0x8D, 0x91, 0x90, 0x00, 0x00, 0x00, 0x44, 0x8B, 0x02, 0x45, 0x85, 0xC0, 0x74, 0x0D, 0x41};

constexpr int kFns = 6, kUpdateFn = 1, kDrawFn = 2, kDestroyFn = 3, kLetGoFn = 4, kCardFn = 5;
constexpr std::uint32_t kStays = 0x80, kMenuModel = 0x20000000u, kStance = 0;
constexpr int kGroup = 5100;
// of a stage, for its first card
constexpr std::size_t kFlags = 0x10, kSizes = 0x860, kFarAt = 0x858, kLight = 0x9F4, kShown = 0x9F8, kOrder = 0xF40, kMoveX = 0xF50, kMoveY = 0xF58;
constexpr std::size_t kFiles = 0x8C8, kMotion = 0x8D0, kOtherMotions = 0x8D8, kPlaying = 0x9E4, kTime = 0x9E8;
constexpr float kUnitsHigh = 189.5f, kModelFoot = 314.5f;  // of the card at size 1 in the middle: Sora's height, the floor
constexpr int kFull = 0x80, kFadeFrames = 24;               // a character comes or goes (the menu's own pages take 15)
constexpr DWORD kPatience = 4000;                          // ms until the picture is shown instead

struct RawMotion {  // the game's format
    std::uint8_t object[0x90];
    std::int32_t kind, subKind, extraAt, extraBytes, bones, zero[3], ticks, frames;  // ticks: 60 a second
    std::uint32_t matricesAt, positionsAt;
    float box[8], first, last, rate, backTo;
    float matrix[1][4][4];  // frames x bones
};
static_assert(offsetof(RawMotion, matrix) == 0x90 + 0x60);
constexpr int kPoseRate = kLobbyFrameRate, kMostFrames = static_cast<int>(kLobbyPoseSeconds) * kPoseRate + 1;

struct Stage {
    alignas(16) std::uint8_t memory[0x1900];
    bool constructed;
};
struct Actor {
    enum State { kNone, kWaiting, kStanding, kFailed } state = kNone;
    unsigned look = 0, object = 0;
    std::size_t who = 0;
    unsigned next = 0, nextObject = 0;  // another character was picked: it is read while the one that stands there fades
    bool leaving = false;
    DWORD since = 0;
    int fade = 0;  // of kFadeFrames
};
Stage g_stages[2][kPartyPlayerCount];
Actor g_actors[kPartyPlayerCount];
RawMotion* g_motions[kPartyPlayerCount] {};  // each its own; never given back
int g_set = 0, g_ready = -1;
bool g_open = false, g_asked = false;
void *g_heap = nullptr, *g_menuHeap = nullptr;  // ours; the menu's, while ours stands in its place
void* g_packetHeap = nullptr;
bool g_packets = false;  // the packet buffer is ours
void* g_fns[kFns] {};
using StageFn = void(__fastcall*)(void*);
StageFn g_update = nullptr, g_draw = nullptr;

template <typename F>
F Fn(std::uintptr_t rva) { return reinterpret_cast<F>(GameBase() + rva); }
template <typename T>
T& Of(void* stage, std::size_t at) { return *reinterpret_cast<T*>(static_cast<std::uint8_t*>(stage) + at); }
bool OnTitle() { return *reinterpret_cast<const volatile int*>(GameBase() + kSceneKind) == 4; }

std::uintptr_t g_faultAt = 0, g_faultOn = 0;
int Where(const EXCEPTION_POINTERS* e) {
    g_faultAt = reinterpret_cast<std::uintptr_t>(e->ExceptionRecord->ExceptionAddress) - GameBase();
    g_faultOn = e->ExceptionRecord->NumberParameters > 1 ? e->ExceptionRecord->ExceptionInformation[1] : 0;
    return EXCEPTION_EXECUTE_HANDLER;
}
void Fault(const char* what) {
    LogLine("lobby models: %s faulted (exe+%#llx, on %#llx): the pictures instead", what, static_cast<unsigned long long>(g_faultAt), static_cast<unsigned long long>(g_faultOn));
    g_ready = 0;
}
void __fastcall Update(void* stage) {
    if (!g_open || g_ready != 1 || !OnTitle()) return;
    __try {
        g_update(stage);
    } __except (Where(GetExceptionInformation())) {
        Fault("the game's update");
    }
}
void __fastcall Draw(void* stage) {
    if (!g_open || g_ready != 1 || !OnTitle() || !Of<std::uint8_t>(stage, kShown)) return;
    __try {
        g_draw(stage);
    } __except (Where(GetExceptionInformation())) {
        Fault("the game's draw");
    }
}
void __fastcall Nothing(void*) {}  // a change of the character keeps the stage in its place; its memory is ours

bool Ready() {
    if (g_ready < 0) {
        g_ready = 0;
        if (SettingInt("KH2COOP_LOBBY_MODELS", 1) != 1) {
            LogLine("lobby models: off (KH2COOP_LOBBY_MODELS)");
        } else if (!ExeCodeIs(kConstruct, kConstructBytes, sizeof(kConstructBytes)) || !ExeCodeIs(kCard, kCardBytes, sizeof(kCardBytes)) ||
                   !ExeCodeIs(kClear, kClearBytes, sizeof(kClearBytes)) || !ExeCodeIs(kAskMenuModel, kAskBytes, sizeof(kAskBytes)) ||
                   !ExeCodeIs(kModelOf, kModelOfBytes, sizeof(kModelOfBytes)) || !ExeCodeIs(kMotionOf, kMotionOfBytes, sizeof(kMotionOfBytes))) {
            LogLine("lobby models: the game's code is not the one we know: the pictures instead");
        } else {
            g_ready = 1;
        }
    }
    return g_ready == 1;
}
bool Reading() { return Fn<bool(__fastcall*)()>(kReading)(); }
void*& MenuHeap() { return *reinterpret_cast<void**>(GameBase() + kMenuHeap); }
void OurHeapOn() {
    g_menuHeap = MenuHeap();
    MenuHeap() = g_heap;
}
void OurHeapOff() { MenuHeap() = g_menuHeap; }
bool MakeHeap(void*& heap, std::size_t bytes) {  // never given back
    if (heap) return true;
    void* room = VirtualAlloc(nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!room) return false;
    __try {
        heap = Fn<void*(__fastcall*)(void*, std::size_t)>(kMakeHeap)(room, bytes);
    } __except (Where(GetExceptionInformation())) {
        Fault("making a heap");
    }
    return heap != nullptr;
}
bool PacketsThere() { return *reinterpret_cast<void* const*>(GameBase() + kPacket) != nullptr; }
bool PacketsOn() {
    if (PacketsThere()) return true;
    if (!MakeHeap(g_packetHeap, kPacketHeapBytes)) return false;
    __try {
        Fn<void(__fastcall*)()>(kResetRenderer)();
        Fn<void(__fastcall*)(void*, unsigned, unsigned)>(kMakePackets)(g_packetHeap, 0x100, 0x100000);
        g_packets = PacketsThere();
    } __except (Where(GetExceptionInformation())) {
        Fault("making the packet buffer");
    }
    return g_packets;
}
void PacketsOff() {
    if (!g_packets) return;
    g_packets = false;
    __try {
        Fn<StageFn>(kEndPackets)(g_packetHeap);
    } __except (Where(GetExceptionInformation())) {
        Fault("giving the packet buffer back");
    }
}
void* StageOf(int player) { return g_stages[g_set][player].memory; }

void Empty(void* stage) {
    if (!Of<std::uint8_t>(stage, kShown)) return;
    OurHeapOn();
    __try {
        Fn<StageFn>(kClear)(stage);
    } __except (Where(GetExceptionInformation())) {
        Fault("taking a model away");
    }
    OurHeapOff();
}

// Every file still wanted, in one go: the game reads them while the page is up.
void AskForAll() {
    __try {
        for (const Actor& a : g_actors)
            if (a.state == Actor::kWaiting || a.leaving) Fn<void(__fastcall*)(std::uint64_t, int, int)>(kAskMenuModel)((a.leaving ? a.nextObject : a.object) | kMenuModel, kGroup, 0x1E);
        Fn<void(__fastcall*)(void*)>(kStartReads)(nullptr);
        g_asked = true;
    } __except (Where(GetExceptionInformation())) {
        Fault("asking for the files");
    }
}

// The player's pose on their stand instead of the game's stance. The bones are counted in the model itself: one with more than
// the pose has (another body under this name) keeps the stance. Inside Build's __try.
void Pose(int player, unsigned look) {
    void* stage = StageOf(player);
    const LobbyStand stand = LobbyStandOf(kCharacters[look].id, player);
    const std::uint8_t* model = Fn<const std::uint8_t*(__fastcall*)(void*)>(kModelOf)(Of<void*>(stage, kFiles));
    if (!stand.pose || !model) return;
    const int bones = *reinterpret_cast<const std::uint16_t*>(*reinterpret_cast<const std::uint8_t* const*>(model + 8) + 0x10);
    if (bones > stand.pose->count) {
        LogLine("lobby models: P%d's model has %d bones, its pose %d: the game's own stance", player + 1, bones, stand.pose->count);
        return;
    }
    constexpr std::size_t kMost = sizeof(RawMotion) + sizeof(float[4][4]) * kLobbyPoseBones * kMostFrames;
    RawMotion*& m = g_motions[player];
    if (!m) m = static_cast<RawMotion*>(VirtualAlloc(nullptr, kMost, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!m) return;
    std::memset(m, 0, sizeof(*m));
    static float frame[kLobbyPoseBones][4][4];
    const int frames = (std::min)(kMostFrames, static_cast<int>(std::lround(LobbySecondsOf(stand) * kPoseRate)) + 1);  // the last is the first
    for (int f = 0; f < frames; ++f) {
        LobbyPoseAt(stand, static_cast<float>(f) / kPoseRate + 1.3f * player, frame);  // not all in step
        std::memcpy(m->matrix[f * bones], frame, sizeof(float[4][4]) * bones);
    }
    m->kind = 1;
    m->extraAt = static_cast<std::int32_t>(0x60 + sizeof(float[4][4]) * bones * frames);
    m->bones = bones;
    m->frames = frames;
    m->ticks = (frames - 1) * 60 / kPoseRate;
    m->matricesAt = 0x60;
    const float box[8] = {-120, -120, -120, 1, 120, 220, 120, 1};
    std::memcpy(m->box, box, sizeof(box));
    m->last = static_cast<float>(frames - 1);
    m->rate = static_cast<float>(kPoseRate);
    void* motion = Fn<void*(__fastcall*)(void*)>(kMotionOf)(m);
    if (!motion) return;
    Of<void*>(stage, kMotion) = motion;
    Of<void*>(stage, kOtherMotions) = Of<void*>(stage, kOtherMotions + 8) = nullptr;
    Of<int>(stage, kPlaying) = 0;
    Of<float>(stage, kTime) = 0;
}

bool Build(int player, const Actor& a) {
    if (!MakeHeap(g_heap, kHeapBytes) || !PacketsOn()) return false;
    void* stage = StageOf(player);
    bool made = false;
    CharacterSkinRemoteCard(true);  // this object's model, not our own look's (character_skin.cpp)
    OurHeapOn();
    __try {
        using CardFn = void(__fastcall*)(void*, int, unsigned, int, int, int, int);
        reinterpret_cast<CardFn>(g_fns[kCardFn])(stage, 0, a.object | kMenuModel, kStance, 2, 0, 0x60);
        Of<float>(stage, kFarAt) = *reinterpret_cast<const float*>(GameBase() + kFar);
        Of<std::uint32_t>(stage, kLight) = 0x00808080u;
        made = Of<std::uint8_t>(stage, kShown) != 0;
        if (made) Pose(player, a.look);
    } __except (Where(GetExceptionInformation())) {
        Fault("building a model");
    }
    OurHeapOff();
    CharacterSkinRemoteCard(false);
    return made;
}

void Place(int player, const LobbyModelPlace& at) {
    void* stage = StageOf(player);
    const LobbyStand stand = LobbyStandOf(kCharacters[g_actors[player].look].id, player);
    const float size = at.high / kUnitsHigh * stand.size;
    float* s = &Of<float>(stage, kSizes);
    s[0] = s[1] = s[2] = size;
    Of<std::int16_t>(stage, kMoveX) = static_cast<std::int16_t>(std::lround(at.x - 256.0f));
    Of<std::int16_t>(stage, kMoveY) = static_cast<std::int16_t>(std::lround(at.foot - kModelFoot));
    Of<std::uint8_t>(stage, kLight + 3) = static_cast<std::uint8_t>(std::lround(static_cast<float>(kFull * g_actors[player].fade / kFadeFrames) * at.shown));
}

}  // namespace

bool LobbyModelsMake(int set, int player, int layer) {
    if (!Ready()) return false;
    Stage& stage = g_stages[set][player];
    __try {
        if (!stage.constructed) {
            Fn<void*(__fastcall*)(void*, int)>(kConstruct)(stage.memory, 4);
            if (!g_update) {
                void* const* real = Of<void* const*>(stage.memory, 0);
                for (int i = 0; i < kFns; ++i) g_fns[i] = real[i];
                g_update = reinterpret_cast<StageFn>(real[kUpdateFn]);
                g_draw = reinterpret_cast<StageFn>(real[kDrawFn]);
                g_fns[kUpdateFn] = reinterpret_cast<void*>(&Update);
                g_fns[kDrawFn] = reinterpret_cast<void*>(&Draw);
                g_fns[kDestroyFn] = g_fns[kLetGoFn] = reinterpret_cast<void*>(&Nothing);
            }
            Of<void**>(stage.memory, 0) = g_fns;
            stage.constructed = true;
        }
        Fn<void(__fastcall*)(void*, int)>(kList)(stage.memory, layer);
        Of<std::uint32_t>(stage.memory, kFlags) = kStays;
    } __except (Where(GetExceptionInformation())) {
        Fault("making a stage");
        return false;
    }
    if (!g_open) {
        for (Actor& a : g_actors) a = {};
        g_set = set;
        g_open = true;
        g_asked = false;
    }
    return true;
}

bool LobbyModelsListed(int set) {
    if (g_ready != 1) return false;
    __try {
        for (Stage& s : g_stages[set])
            if (s.constructed && Fn<bool(__fastcall*)(void*)>(kListed)(s.memory)) return true;
    } __except (Where(GetExceptionInformation())) {
        Fault("looking for a stage");
    }
    return false;
}

void LobbyModelsStep(const LobbyModelPlace (&places)[kPartyPlayerCount]) {
    if (!g_open || !Ready()) return;
    if (g_packets) Fn<void(__fastcall*)(bool)>(kNextPackets)(false);
    const DWORD now = GetTickCount();
    bool ask = false;
    for (int i = 0; i < static_cast<int>(kPartyPlayerCount); ++i) {
        Actor& a = g_actors[i];
        const LobbyModelPlace& at = places[i];
        const bool same = at.who == a.who;
        if (at.on && same && a.state == Actor::kStanding && (a.leaving ? a.next : a.look) != at.look) {  // their player picked another one
            a.leaving = at.look != a.look;  // the same again: it comes back
            a.next = at.look;
            a.nextObject = CharacterLookObject(at.look);
            g_asked = g_asked && !a.leaving;
            if (a.leaving) LogLine("lobby models: P%d changes to %#x", i + 1, a.nextObject);
        }
        if (a.state != Actor::kNone && (!at.on || (a.leaving ? a.fade <= 0 || !same : a.look != at.look))) {
            Empty(StageOf(i));
            a = {};
        }
        if (at.on && a.state == Actor::kNone) {
            a.look = at.look;
            a.object = CharacterLookObject(at.look);
            a.state = Actor::kWaiting;
            a.since = now;
            if (!CharacterModelHeld(a.object)) g_asked = false;
        }
        a.who = at.who;
        if (a.state == Actor::kWaiting || a.leaving) ask = true;
    }
    if (ask && !Reading()) {
        if (!g_asked) {
            AskForAll();
        } else {
            for (int i = 0; i < static_cast<int>(kPartyPlayerCount); ++i) {
                Actor& a = g_actors[i];
                if (a.state != Actor::kWaiting || !CharacterModelHeld(a.object)) continue;
                a.state = Build(i, a) ? Actor::kStanding : Actor::kFailed;
                a.fade = 0;
                LogLine("lobby models: P%d's character %#x %s after %lu ms", i + 1, a.object, a.state == Actor::kStanding ? "stands" : "has no model to show", now - a.since);
            }
        }
    }
    for (int i = 0; i < static_cast<int>(kPartyPlayerCount); ++i) {
        Actor& a = g_actors[i];
        if (a.state == Actor::kWaiting && now - a.since > kPatience) {
            a.state = Actor::kFailed;
            LogLine("lobby models: P%d's character %#x: its files are not in after %lu ms: its picture", i + 1, a.object, now - a.since);
        }
        if (a.state != Actor::kStanding) continue;
        if (a.leaving) a.fade = (std::max)(0, a.fade - 1);
        else if (a.fade < kFadeFrames) ++a.fade;
        Place(i, places[i]);
    }
}

void LobbyModelsMove(const LobbyModelPlace (&places)[kPartyPlayerCount], bool own) {
    if (!g_open || !Ready()) return;
    if (own && g_packets) Fn<void(__fastcall*)(bool)>(kNextPackets)(false);
    for (int i = 0; i < static_cast<int>(kPartyPlayerCount); ++i)
        if (g_actors[i].state == Actor::kStanding && places[i].on) Place(i, places[i]);
}

bool LobbyModelsNeedPicture(int player) { return !g_open || g_ready != 1 || g_actors[player].state == Actor::kFailed; }

void LobbyModelsClose() {
    if (!g_open) return;
    g_open = false;
    for (Stage& s : g_stages[g_set]) {
        if (!s.constructed) continue;
        Empty(s.memory);
        Of<std::uint32_t>(s.memory, kFlags) |= 1;  // out of the list at its next pass
    }
    PacketsOff();
    __try {
        Fn<void(__fastcall*)(int)>(kDropFiles)(kGroup);
    } __except (Where(GetExceptionInformation())) {
        Fault("closing");
    }
}

}  // namespace kh2coop
