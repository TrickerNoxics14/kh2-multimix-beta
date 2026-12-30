// See dead_parent_rules.hpp for the game's loop and the rule. After the game's update of one actor (the per-entity
// update hook): when the actor ended its update dead (+0x120 & 0x10080000) without 0x4000 (+0x9B8), every actor
// attached to it (+0x6A0) is released with the game's own detach exe+0x3DA250 (the call the boss script's
// trap_obj_detach makes), so the removal sweep can finish them. Children are found through the parent's child list
// (+0x8B8, nodes at child+0x7B0, next handle at node+0x104, as exe+0x3DA250 walks it) and through the active actor list
// (a child's +0x6A0 resolves to the parent); each one is accepted only when its own +0x6A0 resolves to the parent. The
// attach-after-death case (an actor attaching itself to a parent that already ended its update dead) is handled the
// same way from the child's side. Touches no HP, MP, Drive, gear, munny or host state.
// Only children that are still ALIVE are released (ChildCanStrandSweep): a companion's own weapon is already dead when
// this hook runs (exe+0x3D6770 killed it), cannot spin the sweep, and is detached the game's way by its own update.
#include "dead_parent.hpp"

#include <windows.h>

#include <cstdio>
#include <cstring>

#include "common.hpp"
#include "dead_parent_rules.hpp"

namespace kh2coop::dead_parent {
namespace {

unsigned g_events = 0;     // times the guard found stranded children (or a stranding attach)
unsigned g_released = 0;   // actors let go
unsigned g_leftToGame = 0; // leaves where every child was already dead and was left to the game (own log counter)
unsigned g_leftKids = 0;   // dead children left alone

using DetachFn = void(__fastcall*)(std::uintptr_t child);

std::uint64_t Decode(std::uint32_t h, std::uintptr_t exe) {
    if (h == 0) return 0;
    const auto* bases = reinterpret_cast<const std::uint64_t*>(exe + 0x2B0D720);  // u64[64], handle >> 25
    const std::uint64_t base = bases[(h & 0x7FFFFFFFu) >> 25];
    if (base == 0 || base == ~std::uint64_t(0)) return 0;
    return base | (h & 0x1FFFFFFu);
}

struct Found {
    std::uint64_t kids[kMaxChildren];
    std::size_t n;
    std::size_t fromChildList;
    bool scanCut;   // the actor list scan hit kMaxScan
    bool fault;
};

// Plain C (no destructors): __try is allowed. Fills `f` with the actors attached to `parent`.
void CollectChildren(std::uintptr_t exe, std::uint64_t parent, Found& f) {
    f.n = 0;
    f.fromChildList = 0;
    f.scanCut = false;
    f.fault = false;
    __try {
        // 1. the parent's own child list
        std::uint64_t node = *reinterpret_cast<const std::uint64_t*>(parent + kOffChildHead);
        for (std::size_t hop = 0; node && hop < kMaxChildren; ++hop) {
            const std::uint64_t child = node - kOffChildNode;
            if (Decode(*reinterpret_cast<const std::uint32_t*>(child + kOffAttach), exe) == parent) {
                bool known = false;
                for (std::size_t k = 0; k < f.n; ++k) known = known || f.kids[k] == child;
                if (!known && f.n < kMaxChildren) f.kids[f.n++] = child;
            }
            const std::uint64_t next = Decode(*reinterpret_cast<const std::uint32_t*>(node + kOffChildNext), exe);
            if (next == node) break;
            node = next;
        }
        f.fromChildList = f.n;
        // 2. the active actor list: the proven field (+0x6A0) of every actor
        std::uint64_t cur = *reinterpret_cast<const std::uint64_t*>(exe + kActorListHead);
        std::size_t hop = 0;
        for (; cur && hop < kMaxScan; ++hop) {
            if (cur != parent && Decode(*reinterpret_cast<const std::uint32_t*>(cur + kOffAttach), exe) == parent) {
                bool known = false;
                for (std::size_t k = 0; k < f.n; ++k) known = known || f.kids[k] == cur;
                if (!known && f.n < kMaxChildren) f.kids[f.n++] = cur;
            }
            cur = Decode(*reinterpret_cast<const std::uint32_t*>(cur + kOffNextActor), exe);
        }
        f.scanCut = hop >= kMaxScan;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        f.fault = true;
    }
}

// Calls the game's detach on `child`; true when its +0x6A0 is 0 afterwards.
bool Detach(std::uintptr_t exe, std::uint64_t child) {
    __try {
        reinterpret_cast<DetachFn>(exe + kFnDetach)(static_cast<std::uintptr_t>(child));
        return *reinterpret_cast<const std::uint32_t*>(child + kOffAttach) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// A short readable model name of an actor ("?" when unreadable): the object-table row at +0x918, the name 8 bytes into it.
void NameOf(std::uint64_t actor, char* out, std::size_t size) {
    std::snprintf(out, size, "?");
    __try {
        const std::uintptr_t row = *reinterpret_cast<const std::uintptr_t*>(actor + 0x918);
        if (IsObjectEntry(row)) {
            const char* s = reinterpret_cast<const char*>(row + 8);
            std::size_t i = 0;
            for (; i + 1 < size && s[i] >= 0x20 && s[i] < 0x7F; ++i) out[i] = s[i];
            out[i] = 0;
            if (i == 0) std::snprintf(out, size, "?");
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        std::snprintf(out, size, "?");
    }
}

struct Read {
    std::uint32_t f120, f9b8, attach, f9c0, cls;
    bool ok;
};
Read ReadActor(std::uint64_t actor) {
    Read r{0, 0, 0, 0, 0, false};
    __try {
        r.f120 = *reinterpret_cast<const std::uint32_t*>(actor + kOffFlags120);
        r.f9b8 = *reinterpret_cast<const std::uint32_t*>(actor + kOffFlags9B8);
        r.attach = *reinterpret_cast<const std::uint32_t*>(actor + kOffAttach);
        r.f9c0 = *reinterpret_cast<const std::uint32_t*>(actor + 0x9C0);   // log only: never part of the decision
        r.cls = *reinterpret_cast<const std::uint32_t*>(actor);             // +0 = the class handle, not a vtable
        r.ok = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return r;
}

void LogChild(const char* cn, std::uint64_t kid) {
    const Read c = ReadActor(kid);
    if (c.ok) {
        LogLine("dead parent:   child %s 0x%llX (class handle 0x%X, +0x120 0x%X, flags 0x%X, +0x9C0 0x%X)", cn,
                static_cast<unsigned long long>(kid), c.cls, c.f120, c.f9b8, c.f9c0);
    } else {
        LogLine("dead parent:   child %s 0x%llX (unreadable)", cn, static_cast<unsigned long long>(kid));
    }
}

void LogEvent(const char* what, std::uint64_t parent, std::uint32_t f120, std::uint32_t f9b8, const Found& f, std::size_t released,
              std::size_t failed, std::uintptr_t /*exe*/) {
    if (!ShouldLog(g_events)) return;
    char pn[24];
    NameOf(parent, pn, sizeof pn);
    LogLine("dead parent: %s: %s 0x%llX ended its update dead (+0x120 0x%X, flags 0x%X, no 0x4000) with %zu attached (child list %zu): "
            "let go %zu, failed %zu%s%s (event %u, released so far %u)",
            what, pn, static_cast<unsigned long long>(parent), f120, f9b8, f.n, f.fromChildList,
            released, failed, f.scanCut ? ", actor scan cut" : "",
            f.fault ? ", read fault" : "", g_events, g_released);
    for (std::size_t i = 0; i < f.n && i < 4; ++i) {
        char cn[24];
        NameOf(f.kids[i], cn, sizeof cn);
        LogChild(cn, f.kids[i]);
    }
}

}  // namespace

void DeadParentInit() {
    LogLine("dead parent guard: on: an actor that dies inside its own update lets go of the actors attached to it, so the removal "
            "sweep exe+0x3BEEC0 cannot spin; children that are already dead are left to the game's own removal");
}

void DeadParentAfterUpdate(std::uintptr_t actor) {
    if (actor == 0) return;
    const std::uintptr_t exe = GameBase();
    if (!exe) return;
    const Read r = ReadActor(actor);
    if (!r.ok) return;
    if (StrandsChildren(r.f120, r.f9b8)) {
        Found f;
        CollectChildren(exe, actor, f);
        if (f.n == 0 && !f.fault) return;
        // keep only the children that can still spin the sweep (alive, no 0x4000); an unreadable child is released (the old behaviour)
        Found rel = f;
        rel.n = 0;
        std::size_t left = 0;
        char leftNames[64] = "";
        for (std::size_t i = 0; i < f.n; ++i) {
            const Read c = ReadActor(f.kids[i]);
            if (!c.ok) { rel.kids[rel.n++] = f.kids[i]; continue; }
            if (ChildCanStrandSweep(c.f120, c.f9b8)) { rel.kids[rel.n++] = f.kids[i]; continue; }
            if (left < 2) {
                char cn[24];
                NameOf(f.kids[i], cn, sizeof cn);
                const std::size_t used = std::strlen(leftNames);
                std::snprintf(leftNames + used, sizeof leftNames - used, "%s%s", used ? ", " : "", cn);
            }
            ++left;
        }
        if (Classify(rel.n, left) == Verdict::kLeftToGame && !f.fault) {
            ++g_leftToGame;
            g_leftKids += static_cast<unsigned>(left);
            if (ShouldLog(g_leftToGame)) {
                char pn[24];
                NameOf(actor, pn, sizeof pn);
                LogLine("dead parent: %s 0x%llX ended its update dead (+0x120 0x%X, flags 0x%X) with %zu child(ren) already dead (%s): left to "
                        "the game's own removal, which detaches them itself (leave %u, dead children so far %u)",
                        pn, static_cast<unsigned long long>(actor), r.f120, r.f9b8, left, leftNames, g_leftToGame, g_leftKids);
                for (std::size_t i = 0; i < f.n && i < 2; ++i) {
                    char cn[24];
                    NameOf(f.kids[i], cn, sizeof cn);
                    LogChild(cn, f.kids[i]);
                }
            }
            return;
        }
        f = rel;
        ++g_events;
        std::size_t released = 0, failed = 0;
        for (std::size_t i = 0; i < f.n; ++i) {
            if (Detach(exe, f.kids[i])) ++released; else ++failed;
        }
        g_released += static_cast<unsigned>(released);
        LogEvent("a child was still attached", actor, r.f120, r.f9b8, f, released, failed, exe);
        return;
    }
    if (r.attach != 0) {  // attach-after-death: this actor holds on to a parent that already ended its update dead
        const std::uint64_t parent = Decode(r.attach, exe);
        if (parent == 0) return;
        const Read pr = ReadActor(parent);
        if (!pr.ok) return;
        if (!ShouldLetGoOfParent(pr.f120, pr.f9b8, r.f120, r.f9b8)) return;
        ++g_events;
        Found f{};
        f.kids[0] = actor;
        f.n = 1;
        std::size_t released = 0, failed = 0;
        if (Detach(exe, actor)) ++released; else ++failed;
        g_released += static_cast<unsigned>(released);
        LogEvent("attached to a dead parent", parent, pr.f120, pr.f9b8, f, released, failed, exe);
    }
}

}  // namespace kh2coop::dead_parent
