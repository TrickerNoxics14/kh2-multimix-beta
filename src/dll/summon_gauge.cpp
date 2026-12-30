// A friend's summon on our own gauge. The game draws the gauge under our ring from four values of our stat block: what it
// shows (+0x1AF: 1 Drive points, 2 a form's time, 3 a summon's time), the bars (+0x1B3), the time left and all of it (+0x1B4,
// +0x1B8, floats). While a friend's summon is out, the gauge's update reads the summoner's values there, and ours are back
// before anything else looks at them.
//
// The round window with the summon's face opens by a task the update starts (exe+0x17F210): it waits for an actor in the first
// friend's place, where the game puts its own summon. A friend's summon is never in that place, so the task ends at once and
// the window is opened here. Its face comes out of the summon's own file (face_file.cpp), not off our stand-in: a stand-in
// has no picture file, and there is none while the summoner is in another room.

#include "summon_gauge.hpp"

#include <windows.h>

#include <cstdint>
#include <cstdio>

#include "common.hpp"
#include "face_file.hpp"
#include "summon_gauge_rules.hpp"
#include "summon_sync.hpp"

namespace kh2coop {
namespace {

using Addr = std::uintptr_t;
using Byte = std::uint8_t;

// The gauge (dk::GAUGE_PLAYER).
constexpr Addr kGaugeActor = 0x40;
constexpr Addr kGaugeShows = 0x45D0;       // int: the mode of its last update
constexpr Addr kGaugeWindowOpen = 0x45DA;  // u8: the window with the face is open
// The stat block.
constexpr Addr kStats = 0x5C0;  // of the actor
constexpr Addr kMode = 0x1AF, kBars = 0x1B3, kNow = 0x1B4, kFull = 0x1B8;

constexpr Addr kWindowTask = 0x17F210;  // (task): opens the window once the first friend's place holds an actor
constexpr Byte kSigWindowTask[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0x33, 0xC9};
constexpr Addr kEndTask = 0x1500B0;     // (task)
constexpr Byte kSigEndTask[] = {0x48, 0xC7, 0x01, 0x00, 0x00, 0x00, 0x00, 0xC3};
constexpr Addr kShowWindow = 0x180E00;  // (gauge, sequence, the one after it)
constexpr Byte kSigShowWindow[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57};
constexpr int kOpening = 0x9A, kOpen = 0x9B, kClosing = 0x9C;

using TaskFn = void(__fastcall*)(Addr task);
using ShowFn = void(__fastcall*)(Addr gauge, int sequence, int next);

bool g_on = false;
bool g_friends = false;  // the gauge shows a friend's summon (still true while it closes)
int g_player = -1;       // whose
int g_after = 0;         // updates since it ended, counted down: a window task still waiting then is dropped
const FaceFile* g_face = nullptr;  // in the window
unsigned g_logs = 0;
TaskFn g_windowTask = nullptr;

template <class T>
T& At(Addr where) {
    return *reinterpret_cast<T*>(where);
}

// The face of player g_player's summon; null until its game has made it, or when it has none.
const FaceFile* FriendsFace() {
    char model[32], path[48];
    const std::uint32_t object = SummonSyncFriendsObject(static_cast<unsigned>(g_player));
    if (object == 0 || !SummonSyncModelOf(object, model, sizeof(model))) return nullptr;
    std::snprintf(path, sizeof(path), "obj/%s.a.us", model);
    return FaceFromFile(path);
}

void __fastcall OnWindowTask(Addr task) {
    const bool drop = g_friends || g_after > 0;
    reinterpret_cast<TaskFn>(drop ? GameBase() + kEndTask : reinterpret_cast<Addr>(g_windowTask))(task);
}

// Opens the window once the summon has a face. `another`: the time is another player's now.
void WindowStep(Addr gauge, bool another) {
    const auto show = reinterpret_cast<ShowFn>(GameBase() + kShowWindow);
    Byte& open = At<Byte>(gauge + kGaugeWindowOpen);
    if (open != 0 && another) {
        open = 0;
        show(gauge, kClosing, -1);
    } else if (open == 0 && (g_face = FriendsFace()) != nullptr) {
        open = 1;
        show(gauge, kOpening, kOpen);
    }
}

// Runs the update with the summoner's values in our stat block.
void UpdateWith(const summon_gauge::Bar& bar, Addr stats, void* gauge, void (*real)(void*)) {
    const Byte mode = At<Byte>(stats + kMode), bars = At<Byte>(stats + kBars);
    const float now = At<float>(stats + kNow), full = At<float>(stats + kFull);
    At<Byte>(stats + kMode) = summon_gauge::kSummonTime;
    At<Byte>(stats + kBars) = bar.bars;
    At<float>(stats + kNow) = summon_gauge::NowOf(bar);
    At<float>(stats + kFull) = summon_gauge::FullOf(bar);
    __try {
        real(gauge);
    } __finally {
        At<Byte>(stats + kMode) = mode;
        At<Byte>(stats + kBars) = bars;
        At<float>(stats + kNow) = now;
        At<float>(stats + kFull) = full;
    }
}

}  // namespace

void SummonGaugeUpdate(void* gauge, void (*real)(void* gauge)) {
    const Addr actor = At<Addr>(reinterpret_cast<Addr>(gauge) + kGaugeActor);
    const Addr stats = g_on && actor != 0 ? At<Addr>(actor + kStats) : 0;
    summon_gauge::Bar bar;
    const int player = stats != 0 ? SummonSyncFriendsTime(bar) : -1;
    if (player < 0 || !summon_gauge::Borrows(At<Byte>(stats + kMode), bar)) {
        const bool ownSummon = stats != 0 && At<Byte>(stats + kMode) == summon_gauge::kSummonTime;
        if (g_friends && ownSummon) {  // both summoned at once and ours stays: the update sees it start, and opens its window
            At<int>(reinterpret_cast<Addr>(gauge) + kGaugeShows) = summon_gauge::kDrivePoints;
            At<Byte>(reinterpret_cast<Addr>(gauge) + kGaugeWindowOpen) = 0;
        }
        real(gauge);  // the first one after a friend's summon closes its window
        if (g_friends && g_logs < 40)
            LogLine("summon gauge: player %d's summon is off our gauge: %s", g_player + 1, ownSummon ? "our own is out" : "our Drive bar is back");
        g_after = ownSummon ? 0 : g_friends ? 10 : g_after - (g_after > 0);
        g_friends = false;
        g_face = nullptr;
        return;
    }
    if (!g_friends && g_logs++ < 40)
        LogLine("summon gauge: player %d's summon time is on our gauge (%d bars, %d%% left)", player + 1, bar.bars, bar.left * 100 / 65535);
    const bool another = g_friends && player != g_player;
    g_friends = true;
    g_player = player;
    UpdateWith(bar, stats, gauge, real);
    WindowStep(reinterpret_cast<Addr>(gauge), another);
}

bool SummonGaugeFace(void** image, void** layout) {
    if (!g_friends || g_face == nullptr) return false;
    *image = reinterpret_cast<void*>(g_face->picture);
    *layout = reinterpret_cast<void*>(g_face->layout);
    return true;
}

void SummonGaugeInit() {
    if (SettingInt("KH2COOP_SUMMON_GAUGE", 1) != 1) return;
    if (!ExeCodeIs(kEndTask, kSigEndTask, sizeof(kSigEndTask)) || !ExeCodeIs(kShowWindow, kSigShowWindow, sizeof(kSigShowWindow))) {
        LogLine("summon gauge: off: the gauge's functions don't match this build");
        return;
    }
    g_on = InstallHook(kWindowTask, kSigWindowTask, sizeof(kSigWindowTask), reinterpret_cast<void*>(&OnWindowTask),
        reinterpret_cast<void**>(&g_windowTask), "a friend's summon on our own gauge");
}

}  // namespace kh2coop
