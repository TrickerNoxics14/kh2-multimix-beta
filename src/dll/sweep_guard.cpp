// The actor-removal sweep guard. See sweep_guard_rules.hpp for the game's loop and the rules.
// A watcher thread notes the game thread's frames. When no frame finished for 1.5 s it samples the game thread's RIP;
// when the samples sit in the sweep or the update around it, it suspends the thread, reads the sweep's list (head
// exe+0x2A17230, links +0xA94), then the list of all actors, and orphans (+0x6A0 = 0) every node the loop can never pass,
// so the game's own loop ends by itself.
// Nothing is allocated and nothing is logged while the game thread is suspended (it may hold the heap or the log lock).
// It touches only that link: no HP, MP, Drive, gear or host-owned world state.
#include "sweep_guard.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>

#include "common.hpp"
#include "sweep_guard_rules.hpp"
#include "offsets.hpp"

namespace kh2coop::sweep_guard {
namespace {

using namespace kh2coop;

std::atomic<unsigned long long> g_frameTick{0};
std::atomic<unsigned long> g_gameTid{0};

// Everything the walk reads, kept for the log lines written after the thread is resumed.
struct Walk {
    Node nodes[kMaxNodes];
    std::uint64_t vtable[kMaxNodes];
    std::uint32_t kill[kMaxNodes];  // +0x9C0
    bool orphan[kMaxNodes];
    std::size_t count;
    std::size_t orphans;
    std::uint64_t head;
    int status;  // 0 ok, 1 list too long (cycle?), 2 fault while reading
};
Walk g_walk;

std::uint64_t Decode(std::uint32_t h, std::uintptr_t exe) {
    if (h == 0) return 0;
    const auto* bases = reinterpret_cast<const std::uint64_t*>(exe + kHandleBases);
    const std::uint64_t base = bases[(h & 0x7FFFFFFFu) >> 25];
    if (base == 0 || base == ~std::uint64_t(0)) return 0;
    return base | (h & 0x1FFFFFFu);
}

// The walk and the orphaning. Plain C: no destructors, so __try is allowed. Runs with the game thread suspended.
void WalkList(std::uintptr_t exe, std::uint64_t headAt, std::uint64_t next, std::uint32_t passed) {
    Walk& w = g_walk;
    w.count = 0;
    w.orphans = 0;
    w.status = 0;
    w.head = 0;
    __try {
        std::uint64_t cur = *reinterpret_cast<const std::uint64_t*>(exe + headAt);
        w.head = cur;
        while (cur) {
            if (w.count >= kMaxNodes) {
                w.status = 1;
                return;
            }
            const std::size_t i = w.count++;
            Node& n = w.nodes[i];
            n.self = cur;
            const std::uint32_t attach = *reinterpret_cast<const std::uint32_t*>(cur + kOffAttach);
            n.parent = Decode(attach, exe);
            n.parentFlags = n.parent ? *reinterpret_cast<const std::uint32_t*>(n.parent + kOffFlags) : 0;
            w.vtable[i] = *reinterpret_cast<const std::uint64_t*>(cur);
            w.kill[i] = static_cast<std::uint32_t>(*reinterpret_cast<const std::uint64_t*>(cur + 0x9C0));
            cur = Decode(*reinterpret_cast<const std::uint32_t*>(cur + next), exe);
        }
        w.orphans = PlanOrphans(w.nodes, w.count, w.orphan, passed);
        if (w.orphans)
            for (std::size_t i = 0; i < w.count; ++i)
                if (w.orphan[i]) *reinterpret_cast<std::uint32_t*>(w.nodes[i].self + kOffAttach) = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        w.status = 2;
    }
}

unsigned long long Rva(unsigned long long address, std::uintptr_t exe) {
    return address >= exe && address - exe < 0x4000000 ? address - exe : 0;
}

void LogWalk(const char* what, std::uintptr_t exe, unsigned stalledMs, int samples, const CONTEXT& ctx) {
    const Walk& w = g_walk;
    LogLine("sweep guard: %s: no frame for %u ms, %d of %d samples in the removal sweep (rip exe+0x%llX); list head 0x%llX, %zu nodes, "
            "%zu stuck, status %d; rbx 0x%llX rbp 0x%llX rsi 0x%llX rdi 0x%llX",
            what, stalledMs, samples, kSamplesTaken, Rva(ctx.Rip, exe), static_cast<unsigned long long>(w.head), w.count, w.orphans,
            w.status, static_cast<unsigned long long>(ctx.Rbx), static_cast<unsigned long long>(ctx.Rbp),
            static_cast<unsigned long long>(ctx.Rsi), static_cast<unsigned long long>(ctx.Rdi));
    std::size_t shown = 0;
    for (std::size_t i = 0; i < w.count && shown < 12; ++i) {
        if (!w.orphan[i] && w.orphans) continue;  // with stuck nodes: those only
        ++shown;
        const std::uint64_t pv = w.nodes[i].parent ? *reinterpret_cast<const std::uint64_t*>(w.nodes[i].parent) : 0;
        LogLine("sweep guard:   node 0x%llX (vtable exe+0x%llX, kill record 0x%X) attached to 0x%llX (vtable exe+0x%llX, flags 0x%X)%s",
                static_cast<unsigned long long>(w.nodes[i].self), Rva(w.vtable[i], exe), w.kill[i],
                static_cast<unsigned long long>(w.nodes[i].parent), Rva(pv, exe), w.nodes[i].parentFlags,
                w.orphan[i] ? " STUCK" : "");
    }
}

DWORD WINAPI Watcher(void*) {
    const std::uintptr_t exe = GameBase();
    unsigned long long lastActedFrame = 0;
    unsigned long long lastActedAt = 0;
    int actions = 0, quiet = 0;
    for (;;) {
        Sleep(250);
        const unsigned long long frame = g_frameTick.load();
        const unsigned long tid = g_gameTid.load();
        if (!frame || !tid) continue;
        const unsigned long long now = GetTickCount64();
        const unsigned stalled = static_cast<unsigned>(now - frame);
        if (stalled < kStallMs) continue;
        if (frame == lastActedFrame && now - lastActedAt < 2000) continue;  // let the game run a little between two tries
        HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
        if (!th) continue;
        int inSweep = 0;
        CONTEXT ctx{};
        CONTEXT keep{};
        for (int s = 0; s < kSamplesTaken; ++s) {
            if (SuspendThread(th) == static_cast<DWORD>(-1)) break;
            ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
            const bool got = GetThreadContext(th, &ctx) != 0;
            if (got && InSweepFamily(Rva(ctx.Rip, exe))) {
                ++inSweep;
                keep = ctx;
            }
            if (got && s == 0 && !keep.Rip) keep = ctx;
            ResumeThread(th);
            Sleep(40);
        }
        bool acted = false, log = false;
        const char* what = "";
        if (inSweep >= kSamplesNeeded && SuspendThread(th) != static_cast<DWORD>(-1)) {
            WalkList(exe, kListHeadRaw, kOffNext, kFlagDead);
            if (!g_walk.orphans) WalkList(exe, offsets::kListHead, kOffNextActor, kFlagUpdated);
            ResumeThread(th);
            log = true;
            if (ShouldBreak(stalled, inSweep, g_walk.orphans)) {
                acted = true;
                what = "orphaned the stuck nodes (+0x6A0 = 0), the frame can end";
            } else {
                what = "stalled in the sweep but no stuck node found";
            }
        }
        CloseHandle(th);
        lastActedFrame = frame;
        lastActedAt = GetTickCount64();
        if (log && (acted || quiet < 4) && actions < 20) {
            if (acted) ++actions; else ++quiet;
            LogWalk(what, exe, stalled, inSweep, keep);
        }
    }
}

}  // namespace

void SweepGuardInit() {
    if (!GameBase()) {
        LogLine("sweep guard: off (no game base)");
        return;
    }
    if (HANDLE t = CreateThread(nullptr, 0, Watcher, nullptr, 0, nullptr)) CloseHandle(t);
    LogLine("sweep guard: on: a game thread stuck in the actor-removal sweep exe+0x3BEEC0 for %u ms gets its stuck nodes orphaned",
            static_cast<unsigned>(kStallMs));
}

void SweepGuardFrame() {
    g_gameTid.store(GetCurrentThreadId());
    g_frameTick.store(GetTickCount64());
}

}  // namespace kh2coop::sweep_guard
