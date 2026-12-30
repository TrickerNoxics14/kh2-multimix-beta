// See dodge_share.hpp. A script's memory: thread +0x20 (all threads of one actor's script share it), its size in the script's
// file (+0x10, twice that on PC: exe+0x3E1385). A boss's own thread is at actor +0x5B0, the thread that holds a player at the
// player's +0xD48.
#include "dodge_share.hpp"

#include <windows.h>

#include "common.hpp"
#include "own_words.hpp"

namespace kh2coop {
namespace {

using Addr = std::uintptr_t;

constexpr Addr kActorThread = 0x5B0, kActorHold = 0xD48;
constexpr Addr kThreadFile = 0, kThreadMemory = 0x20, kFileMemorySize = 0x10;

own_words::Share g_share;
std::uint32_t* g_memory = nullptr;    // whose words g_share keeps: one boss's script at a time
Addr g_users[own_words::kUsers] = {};  // the player's body at each place of g_share
int g_pressing = -1;                  // the place whose press the script takes now
Addr g_stepping = 0;

template <class T>
T Get(Addr at) { return *reinterpret_cast<const T*>(at); }

std::uint32_t* MemoryOf(Addr thread) { return thread ? Get<std::uint32_t*>(thread + kThreadMemory) : nullptr; }

int PlaceOf(Addr user) {
    for (int i = 0; i < own_words::kUsers; ++i)
        if (g_share.In(i) && g_users[i] == user) return i;
    return -1;
}

// A player who is no longer in the script's hands: let go, or in a new body.
void DropWhoLeft() {
    for (int i = 0; i < own_words::kUsers; ++i) {
        if (!g_share.In(i)) continue;
        bool in = false;
        __try {
            in = MemoryOf(Get<Addr>(g_users[i] + kActorHold)) == g_memory;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        if (!in) g_share.Leave(i);
    }
}

}  // namespace

void DodgeShareBegins(Addr boss, Addr user) {
    g_pressing = -1;
    const Addr thread = Get<Addr>(boss + kActorThread);
    std::uint32_t* const memory = MemoryOf(thread);
    if (!memory) return;
    DropWhoLeft();
    if (!g_share.Any()) {  // each round of dodges learns its words anew
        g_share.Clear();
        g_memory = memory;
    } else if (memory != g_memory) {
        return;
    }
    int place = PlaceOf(user);
    for (int i = 0; i < own_words::kUsers && place < 0; ++i)
        if (!g_share.In(i)) place = i;
    if (place < 0) return;
    g_users[place] = user;
    g_pressing = place;
    g_share.PressBegins(memory, Get<std::uint32_t>(Get<Addr>(thread + kThreadFile) + kFileMemorySize) * 2 / sizeof(std::uint32_t), place);
}

void DodgeShareEnds() {
    if (g_pressing < 0) return;
    g_share.PressEnds(g_memory, g_pressing);
    int others = 0;
    for (int i = 0; i < own_words::kUsers; ++i) others += i != g_pressing && g_share.In(i);
    if (others) LogLine("dodge: %d other player(s) are still in theirs, each goes on their own way", others);
    g_pressing = -1;
}

void HeldStepBegins(Addr actor) {
    g_stepping = actor;
    if (!g_share.Any()) return;
    DropWhoLeft();
    const int place = PlaceOf(actor);
    if (place >= 0) g_share.StepBegins(g_memory, place);
}

void HeldStepEnds(Addr actor) {
    g_stepping = 0;
    if (!g_share.Any()) return;
    const int place = PlaceOf(actor);
    if (place >= 0) g_share.StepEnds(g_memory, place, Get<Addr>(actor + kActorHold) != 0);
}

Addr HeldStepActor() { return g_stepping; }

}  // namespace kh2coop
