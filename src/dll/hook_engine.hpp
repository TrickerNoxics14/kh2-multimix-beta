#pragma once
// Our own x64 inline hook engine.
//
//   target:  E9 rel32 ---> relay (within +-2 GB): FF 25 00000000 <8-byte detour address> ---> detour
//   trampoline: the target's first whole instructions (>= 5 bytes), relocated, then an absolute jump back.
//
// Hooks are created disabled (Create only builds the relay and trampoline; *original is the trampoline).
// Enable/Disable/Remove/ApplyQueued freeze every other thread of the process, move the instruction pointer of a
// thread that stands inside the patched bytes, write the patch and let the threads run again.
// Every call may come from any thread (one global lock). Nothing in the call path of a detour allocates or locks.
//
// Known limits (also in hook_engine.cpp): the calling thread is never frozen, so a return address of the calling
// thread that points into the first 5 bytes of a target is not repaired (a copied indirect call that ends inside
// those 5 bytes is refused as Unsupported, so the callee can never return into them); a jump from elsewhere in
// the function into bytes 1..4 of a target cannot be detected; removed hooks keep their relay/trampoline memory
// (a thread may still return into it). Hooks whose 5-byte patches overlap, or a hook whose trampoline would
// copy bytes of another hook's patch, are refused (Unsupported).
// The freeze repeats the thread enumeration until a pass finds no new thread; a thread created in the instants
// between the last pass and the write is not frozen. Threads that cannot be opened/suspended are skipped.
// A freeze that cannot enumerate the threads of the process writes nothing and returns MemoryProtect.
//
// Re-entrancy: the engine itself calls VirtualQuery/VirtualAlloc/VirtualProtect/OpenThread/SuspendThread/
// GetThreadContext/SetThreadContext/ResumeThread/FlushInstructionCache/NtQuerySystemInformation while it holds its
// lock (and, for the last five, while the other threads are frozen). Do not hook those functions with a detour
// that allocates, takes locks or calls back into this engine. A call into the engine from the thread that
// already holds the lock returns Unsupported instead of deadlocking.
#include <cstddef>
#include <cstdint>

namespace kh2coop::hook {

enum class Status {
    Ok,
    AlreadyInitialized,
    NotInitialized,
    AlreadyCreated,
    NotCreated,
    AlreadyEnabled,
    AlreadyDisabled,
    NotExecutable,
    Unsupported,
    MemoryAlloc,
    MemoryProtect,
    ModuleNotFound,
    FunctionNotFound,
};

const char* StatusName(Status status);

Status Init();
// Builds the trampoline and relay for `target`. The hook starts disabled. *original receives the trampoline entry
// (call it to run the original function); `original` may be null.
Status Create(void* target, void* detour, void** original);
// GetModuleHandleW + GetProcAddress (the module must already be loaded), then Create. *targetOut gets the address.
Status CreateApi(const wchar_t* module, const char* proc, void* detour, void** original, void** targetOut);
Status Enable(void* target);
Status Disable(void* target);
// Restores the original bytes (when enabled) and forgets the hook.
Status Remove(void* target);
// Queue* only record the wanted state (they return Ok even when the hook is already in that state);
// ApplyQueued applies all recorded changes in one freeze. The first error (if any) is returned; the other
// changes are still applied.
Status QueueEnable(void* target);
Status QueueDisable(void* target);
Status ApplyQueued();

// Proves that hooking works on this system (Windows, or Wine/Proton on Linux): calls Init, writes a tiny function
// (mov eax, 1; ret) into fresh memory, then creates, enables, calls, calls the trampoline, disables, calls and
// removes a hook on it. That runs the near allocation, the thread freeze and the patch write once each way.
// `step` names the first step that went wrong ("" when Ok); `frozen` is the number of other threads the enable
// step froze.
struct SelfCheckResult {
    const char* step = "";
    unsigned frozen = 0;
};
Status SelfCheck(SelfCheckResult& out);

// The game's bytes at [addr, addr + len) as they were before any hook of ours patched them: the live bytes with the
// saved original bytes of every hook patch (enabled or not) that overlaps the window laid over them. Use it for every
// byte-signature check of game code that can run after a hook was created. `*overlaid` (may be null) = how many bytes
// came from a saved copy. Ok = done. Unsupported = the calling thread already holds the engine lock (re-entry): `out`
// holds the RAW live bytes, which may include our jump (treat as unknown, never as a match). MemoryProtect = the window
// is unreadable.
Status OriginalBytes(const void* addr, std::size_t len, std::uint8_t* out, std::size_t* overlaid);

// Internals, public for the tests.
namespace detail {

enum class Branch : std::uint8_t { None, Jmp8, Jmp32, Jcc8, Jcc32, Call32, Loop, Xbegin };
const char* BranchName(Branch branch);  // tools/hook_engine_test prints it

enum class End : std::uint8_t { None, Terminator /* ret, jmp, indirect jmp */, Trap /* int3, ud2, hlt */ };

struct Insn {
    std::uint8_t length = 0;
    bool ripRel = false;           // has a RIP-relative disp32
    std::uint8_t ripOffset = 0;    // offset of that disp32 in the instruction
    Branch branch = Branch::None;  // relative branch kinds
    std::uint8_t cc = 0;           // condition code of Jcc
    std::uint8_t relOffset = 0;    // offset of the branch displacement
    End end = End::None;
    bool opsize66 = false;
    bool addr67 = false;
    bool indirectCall = false;  // FF /2 or FF /3
    std::int64_t rel = 0;
    std::uint64_t target = 0;  // branch destination, given `address`
};

// Length decoder. `avail` = readable bytes at `code`. False = invalid or not enough bytes.
bool Decode(const std::uint8_t* code, std::size_t avail, std::uint64_t address, Insn& out);

struct TrampolineInfo {
    std::uint8_t copiedLen = 0;  // bytes of the original function covered by the copied instructions
    std::uint8_t outLen = 0;     // bytes of the trampoline's copied part (the tail jump starts here)
    std::uint8_t count = 0;      // instruction starts recorded, plus one entry for the end
    std::uint8_t origOff[8] = {};
    std::uint8_t trampOff[8] = {};
};

constexpr std::size_t kTrampolineMax = 112;

// Builds the trampoline for the code at `srcAddr` (bytes in `src`) as if it ran at `dstAddr` (written to `dst`).
Status BuildTrampoline(const std::uint8_t* src, std::size_t srcAvail, std::uint64_t srcAddr, std::uint8_t* dst,
                       std::uint64_t dstAddr, std::size_t dstCap, TrampolineInfo& info);

}  // namespace detail
}  // namespace kh2coop::hook
