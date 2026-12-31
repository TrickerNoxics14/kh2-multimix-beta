// Crash reporter for the game process. A vectored exception handler runs ahead
// of the game's own handlers, so it can write the faulting address, registers
// and a rough call chain into our log before anything else touches the fault.
// It reports every fatal-looking exception it sees (even ones a later handler
// would swallow), up to a fixed number per run.

#include <windows.h>

#include <cstdint>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <intrin.h>

#include "pe_sections.hpp"
#include "common.hpp"
#include "diag_hud.hpp"
#include "world_census.hpp"
#include "aggro.hpp"
#include "pause_context.hpp"
#include "prize_guard.hpp"
#include "form_look.hpp"
#include "sound_guard.hpp"

namespace kh2coop {
namespace {

// Code range of the game's executable image, as offsets from its base.
constexpr std::uintptr_t kExeCodeBegin = 0x1000;
constexpr std::uintptr_t kExeCodeEnd = 0x579000;
// How many crash reports one run may write, and how many have been written.
constexpr LONG kCrashReportCap = 20;
LONG g_crashReports = 0;
LONG g_uncertainFaults = 0;  // counted apart: such a fault is mostly taken after all, and 20 of them left no room for a real crash
// Flags for finding which loaded module owns an address without touching its refcount.
constexpr DWORD kModuleByAddress = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
struct DumpBridge {
    unsigned magic,version,size;
    volatile LONG request;
    unsigned thread,code;
    std::uintptr_t pointers;
    volatile LONG acknowledged;
    unsigned succeeded;
    unsigned reserved[6];
};
static_assert(sizeof(DumpBridge)==64);
DumpBridge* g_dumpBridge=nullptr;
LONG g_dumpRequested=0;
CONTEXT g_dumpContext{};
EXCEPTION_RECORD g_dumpRecord{};
EXCEPTION_POINTERS g_dumpPointers{&g_dumpRecord,&g_dumpContext};

void InitExternalDump() {
    wchar_t name[160]{};
    if(!GetEnvironmentVariableW(L"KH2COOP_CRASH_MAP",name,160))return;
    const auto file=OpenFileMappingW(FILE_MAP_ALL_ACCESS,FALSE,name);
    if(!file)return;
    auto* bridge=static_cast<DumpBridge*>(MapViewOfFile(file,FILE_MAP_ALL_ACCESS,0,0,64));
    CloseHandle(file);
    if(!bridge)return;
    if(bridge->magic!=0x4432484B || bridge->version!=1 || bridge->size!=64) {
        UnmapViewOfFile(bridge);return;
    }
    g_dumpBridge=bridge;
    LogLine("crash capture: external launcher ready; project-local private-memory dump on fatal diagnostic faults");
}

void CaptureExternalDump(EXCEPTION_POINTERS* info) {
    if(!g_dumpBridge || InterlockedCompareExchange(&g_dumpRequested,1,0)!=0)return;
    // Static backing keeps the faulting fiber's remaining stack use small.
    g_dumpContext=*info->ContextRecord;
    g_dumpRecord=*info->ExceptionRecord;
    g_dumpRecord.ExceptionRecord=nullptr;
    g_dumpBridge->thread=GetCurrentThreadId();
    g_dumpBridge->code=g_dumpRecord.ExceptionCode;
    g_dumpBridge->pointers=reinterpret_cast<std::uintptr_t>(&g_dumpPointers);
    MemoryBarrier();InterlockedExchange(&g_dumpBridge->request,1);
    const auto start=GetTickCount();
    while(g_dumpBridge->acknowledged!=1 && GetTickCount()-start<30000)Sleep(10);
}

// Stack-overflow aid: a runaway recursion leaves a few return addresses repeated
// many times, so the whole stack is tallied into this fixed table (static storage,
// because there is hardly any stack left to hold it when that crash happens).
struct RepeatCounter {
    std::uint32_t rva;
    std::uint32_t count;
};
constexpr int kRepeatSlots = 64;
RepeatCounter g_repeatTable[kRepeatSlots];
using CommandLookupFn=std::uintptr_t(__fastcall*)(int);
CommandLookupFn g_commandLookup=nullptr;
struct CommandTrace { int key; std::uintptr_t caller,table; unsigned count; bool found; };
thread_local CommandTrace g_commandTrace[8]{};
thread_local unsigned g_commandTraceNext=0;
LONG g_missingCommands=0;
void DescribeAsset(std::uintptr_t address,const char* label);
using CommandScanFn=void(__fastcall*)(std::uintptr_t,std::uintptr_t);
using BartNextFn=std::uintptr_t(__fastcall*)(std::uintptr_t,unsigned,std::uintptr_t);
CommandScanFn g_commandScan=nullptr;
BartNextFn g_bartNext=nullptr;
thread_local std::uintptr_t g_scanActor=0,g_scanRow=0;
void __fastcall TraceCommandScan(std::uintptr_t self,std::uintptr_t actor) {
    auto previousActor=g_scanActor,previousRow=g_scanRow;
    g_scanActor=actor;g_scanRow=0;
    g_commandScan(self,actor);
    g_scanActor=previousActor;g_scanRow=previousRow;
}
std::uintptr_t __fastcall TraceBartNext(std::uintptr_t actor,unsigned mask,std::uintptr_t previous) {
    auto row=g_bartNext(actor,mask,previous);
    if(actor==g_scanActor && mask==0x4020)g_scanRow=row;
    return row;
}
bool CommandKeyPresent(std::uintptr_t table,unsigned count,int key) {
    unsigned low=0,high=count;
    while(low<high) {
        unsigned mid=low+(high-low)/2;
        int id=*reinterpret_cast<const unsigned short*>(table+8+mid*0x30);
        if(id==key)return true;
        if(id<key)low=mid+1;else high=mid;
    }
    return false;
}
std::uintptr_t __fastcall TraceCommandLookup(int key) {
    CommandTrace trace{key,reinterpret_cast<std::uintptr_t>(_ReturnAddress()),0,0,false};
    bool checked=false;
    __try {
        trace.table=*reinterpret_cast<const std::uintptr_t*>(GameBase()+0x2A161E8);
        if(trace.table) {
            trace.count=*reinterpret_cast<const unsigned*>(trace.table+4);
            if(trace.count>0 && trace.count<=10000) {
                trace.found=CommandKeyPresent(trace.table,trace.count,key);checked=true;
            }
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
    g_commandTrace[g_commandTraceNext++%8]=trace;
    if(checked && !trace.found && InterlockedIncrement(&g_missingCommands)<=8) {
        LogLine("command lookup missing: key=%d (%#x) caller=exe+%llX table=%p count=%u thread=%lu",
            key,unsigned(key),static_cast<unsigned long long>(trace.caller-GameBase()),
            reinterpret_cast<void*>(trace.table),trace.count,GetCurrentThreadId());
        LogPauseContext("missing command key before native lookup");
        __try {
            if(g_scanActor) {
                auto bart=*reinterpret_cast<const std::uintptr_t*>(g_scanActor+0xAB8);
                LogLine("command scan source: actor=%p row=%p command-CF0=%#x BART=%p count=%u flags=%#x",
                    reinterpret_cast<void*>(g_scanActor),reinterpret_cast<void*>(g_scanRow),
                    *reinterpret_cast<const unsigned*>(g_scanActor+0xCF0),reinterpret_cast<void*>(bart),
                    bart?*reinterpret_cast<const unsigned*>(bart):0,bart?*reinterpret_cast<const unsigned*>(bart+4):0);
                DescribeAsset(bart,"scanned actor BART");
                DescribeAsset(g_scanRow,"scanned BART row");
                if(g_scanRow) {
                    const auto* row=reinterpret_cast<const unsigned short*>(g_scanRow);
                    LogLine("command scan row words: %04x %04x %04x %04x %04x %04x %04x %04x %04x %04x",
                        row[0],row[1],row[2],row[3],row[4],row[5],row[6],row[7],row[8],row[9]);
                }
            }
            auto actor=*reinterpret_cast<const std::uintptr_t*>(GameBase()+0x2A171C8);
            if(actor) {
                auto bart=*reinterpret_cast<const std::uintptr_t*>(actor+0xAB8);
                LogLine("command lookup actor context: current=%p command-CF0=%#x BART=%p",
                    reinterpret_cast<void*>(actor),*reinterpret_cast<const unsigned*>(actor+0xCF0),reinterpret_cast<void*>(bart));
                DescribeAsset(bart,"current actor BART");
            }
        } __except(EXCEPTION_EXECUTE_HANDLER) { LogLine("command lookup actor context unreadable"); }
    }
    // Observational only: preserve the native key, return value and failure.
    return g_commandLookup(key);
}
void LogCommandTrace() {
    const unsigned count=g_commandTraceNext<8?g_commandTraceNext:8;
    for(unsigned i=0;i<count;++i) {
        const auto& t=g_commandTrace[(g_commandTraceNext-1-i)%8];
        LogLine("  command trace -%u: key=%d (%#x) caller=exe+%llX table=%p count=%u present=%u",
            i,t.key,unsigned(t.key),static_cast<unsigned long long>(t.caller-GameBase()),
            reinterpret_cast<void*>(t.table),t.count,unsigned(t.found));
    }
}
void DescribeAsset(std::uintptr_t address,const char* label) {
    __try {
        auto decode=reinterpret_cast<std::uintptr_t(__fastcall*)(unsigned)>(GameBase()+0x4AD270);
        auto resource=*reinterpret_cast<const std::uintptr_t*>(GameBase()+0x29F33C8);
        for(unsigned n=0;resource && n<4096;++n) {
            auto start=*reinterpret_cast<const std::uintptr_t*>(resource+0x58);
            auto size=*reinterpret_cast<const std::uintptr_t*>(resource+0x50);
            if(start && address>=start && address-start<size) {
                LogLine("  %s belongs to %.48s +0x%llX (group %d, size %llu)",label,
                    reinterpret_cast<const char*>(resource+4),static_cast<unsigned long long>(address-start),
                    *reinterpret_cast<const int*>(resource+0x48),static_cast<unsigned long long>(size));
                return;
            }
            resource=decode(*reinterpret_cast<const unsigned*>(resource+0x70));
        }
        LogLine("  %s has no live asset mapping",label);
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
}

// Reads one pointer-sized word; false if the address cannot be read.
bool ReadWordGuarded(std::uintptr_t address, std::uintptr_t* out) {
    __try {
        *out = *reinterpret_cast<const std::uintptr_t*>(address);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Formats an address as "<module file>+0x<offset>", or as a bare hex address when no
// loaded module contains it. Works in caller-provided buffers only.
void DescribeAddress(std::uintptr_t address, char* buffer, std::size_t capacity) {
    HMODULE mod = nullptr;
    if (!GetModuleHandleExA(kModuleByAddress, reinterpret_cast<LPCSTR>(address), &mod)) {
        const unsigned long long raw = address;
        std::snprintf(buffer, capacity, "0x%llX", raw);
        return;
    }
    char file[MAX_PATH] = "?";
    GetModuleFileNameA(mod, file, sizeof(file));
    const char* leaf = file;
    if (const char* sep = std::strrchr(file, '\\')) leaf = sep + 1;
    const auto offset = static_cast<unsigned long long>(address - reinterpret_cast<std::uintptr_t>(mod));
    std::snprintf(buffer, capacity, "%s+0x%llX", leaf, offset);
}

// Appends formatted text at buf[used] and returns the new length.
int AppendText(char* buf, std::size_t cap, int used, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    const int added = std::vsnprintf(buf + used, cap - used, fmt, args);
    va_end(args);
    return used + added;
}

// Index of the table slot counting this RVA (added when new), or -1 when the table is full.
int FindOrAddRepeat(std::uint32_t rva, int& tracked) {
    for (int i = 0; i < tracked; ++i)
        if (g_repeatTable[i].rva == rva) return i;
    if (tracked == kRepeatSlots) return -1;
    g_repeatTable[tracked] = {rva, 0};
    return tracked++;
}

void DumpStackWordTally(std::uintptr_t rsp);
// Our own module's code, for the tally below (an address in kh2coop.dll's code is tallied with bit 31 set, as its offset
// from the image base). Code sections only: its headers, read-only data and globals are no return addresses.
bool OwnCodeRange(std::uintptr_t& imageBase, std::uintptr_t& begin, std::uintptr_t& end) {
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&DumpStackWordTally), &self) || !self)
        return false;
    imageBase = reinterpret_cast<std::uintptr_t>(self);
    return ModuleCodeRange(imageBase, begin, end);
}

// Counts every game-code and mod-code return address on the rest of the stack and logs the twelve most frequent ones.
void DumpStackWordTally(std::uintptr_t rsp) {
    const std::uintptr_t exe = GameBase();
    const auto stackTop = reinterpret_cast<std::uintptr_t>(reinterpret_cast<NT_TIB*>(NtCurrentTeb())->StackBase);
    std::uintptr_t ownBase = 0, ownBegin = 0, ownEnd = 0;
    const bool own = OwnCodeRange(ownBase, ownBegin, ownEnd) && ownEnd - ownBase < 0x80000000u;
    std::memset(g_repeatTable, 0, sizeof(g_repeatTable));
    int tracked = 0;
    std::uint64_t scanned = 0, inCode = 0, inOwn = 0;
    for (std::uintptr_t at = rsp & ~std::uintptr_t(7); at + 8 <= stackTop; at += 8) {
        std::uintptr_t word = 0;
        if (!ReadWordGuarded(at, &word)) break;
        ++scanned;
        std::uint32_t key = 0;
        if (word > exe + kExeCodeBegin && word < exe + kExeCodeEnd) {
            ++inCode;
            key = static_cast<std::uint32_t>(word - exe);
        } else if (own && word > ownBegin && word < ownEnd) {
            ++inOwn;  // a recursion in the mod's own code (an overflow in __chkstk tells nothing else)
            key = static_cast<std::uint32_t>(word - ownBase) | 0x80000000u;  // kh2coop.dll+0x... as in the .map
        } else {
            continue;
        }
        const int index = FindOrAddRepeat(key, tracked);
        if (index >= 0) ++g_repeatTable[index].count;  // with a full table the word is still counted above
    }
    LogLine("  stack scan: %llu slots, %llu exe addresses, %llu kh2coop.dll addresses, %d distinct; most repeated:",
        static_cast<unsigned long long>(scanned), static_cast<unsigned long long>(inCode),
        static_cast<unsigned long long>(inOwn), tracked);
    for (int place = 0; place < 12; ++place) {
        int topIdx = -1;
        std::uint32_t bestCount = 0;
        for (int i = 0; i < tracked; ++i) {
            if (g_repeatTable[i].count > bestCount) {
                topIdx = i;
                bestCount = g_repeatTable[i].count;
            }
        }
        if (topIdx == -1) break;
        if (g_repeatTable[topIdx].rva & 0x80000000u)
            LogLine("    kh2coop.dll+0x%X x%u", g_repeatTable[topIdx].rva & 0x7FFFFFFFu, g_repeatTable[topIdx].count);
        else
            LogLine("    exe+0x%X x%u", g_repeatTable[topIdx].rva, g_repeatTable[topIdx].count);
        g_repeatTable[topIdx].count = 0;
    }
}

// Self-catching of our own __try blocks.
// The .NET runtime inside the game installs a vectored handler that runs after ours
// for every fault. It probes the faulting thread's stack to its very end; the first
// time it reaches the last guard page it recovers, but with that page used up the
// next fault on that thread makes its probe fault inside its own handler and the game
// dies. Faults that our own __except blocks are meant to absorb count too, so a few
// of them in one session were enough to kill the game.
// To avoid that, a fault that one of our __try blocks would catch is resolved here,
// ahead of every other vectored handler, the way the C scope handler would do it: walk
// the stack with the unwind tables to the first frame that has an exception handler;
// if that frame is ours and its scope table has an __except covering the fault address,
// run its filter and resume at the __except target with that frame's registers (RAX
// holding the exception code, as a real unwind leaves it). Any other kind of handler
// on the way (the game's, the system's, a C++ frame of ours with destructors) means the
// fault goes through the normal dispatch untouched.
// KH2COOP_OWN_EXCEPT=0 disables this.
extern "C" IMAGE_DOS_HEADER __ImageBase;
// Layout of the C scope table the compiler emits for a function with __try blocks.
struct SehScopeEntry {
    ULONG begin, end, filter, target;  // image RVAs; filter == 1 means "always handle", target == 0 means __finally
};
struct SehScopeTable {
    ULONG count;
    SehScopeEntry entries[1];
};
using SehFilterFn = LONG (*)(EXCEPTION_POINTERS*, DWORD64);
bool g_selfCatchEnabled = true;
LONG g_selfCatchCount = 0;
thread_local bool g_inSelfCatch = false;

// Looks through one frame's scope table for an __except covering `at`.
// 1: *resume now holds the register state at that __except; -1: a filter asked to resume
// at the faulting instruction; 0: nothing in this table takes it.
int MatchScopeEntry(const SehScopeTable* table, DWORD64 imageBase, DWORD64 at, DWORD64 establisher,
                    EXCEPTION_POINTERS* info, const CONTEXT& frameRegs, CONTEXT* resume) {
    for (ULONG i = 0; i < table->count && i < 64; ++i) {
        const SehScopeEntry& entry = table->entries[i];
        if (at < entry.begin || at >= entry.end) continue;
        if (entry.target == 0) continue;
        LONG verdict = EXCEPTION_EXECUTE_HANDLER;
        if (entry.filter != 1) verdict = reinterpret_cast<SehFilterFn>(imageBase + entry.filter)(info, establisher);
        if (verdict == EXCEPTION_CONTINUE_EXECUTION) return -1;
        if (verdict != EXCEPTION_EXECUTE_HANDLER) continue;
        *resume = frameRegs;
        resume->Rip = imageBase + entry.target;
        resume->Rax = info->ExceptionRecord->ExceptionCode;
        return 1;
    }
    return 0;
}

// How the last search below ended when it found nothing (per thread): false = it walked to a frame outside our image or
// to the end of the stack, so no __except of ours takes the fault; true = it stopped where it can't tell (a frame of ours
// with another handler, such as a /GS function's __GSHandlerCheck_SEH around a __try, a stack it can't follow, or the
// frame limit), so one of ours may still take it in the normal dispatch.
thread_local bool t_ownSearchUncertain = false;

// Returns 1 when *resume is the state to continue from, -1 when a filter of ours wants
// execution to continue at the fault, 0 when the fault is not ours to take.
int LocateOwnHandler(EXCEPTION_POINTERS* info, CONTEXT* resume) {
    t_ownSearchUncertain = true;
    const auto thisImage = reinterpret_cast<DWORD64>(&__ImageBase);
    const auto cScopeHandler = reinterpret_cast<DWORD64>(&__C_specific_handler);
    const auto* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
    const auto stackLow = reinterpret_cast<DWORD64>(tib->StackLimit);
    const auto stackHigh = reinterpret_cast<DWORD64>(tib->StackBase);
    CONTEXT regs = *info->ContextRecord;
    for (int frameNo = 0; frameNo < 48; ++frameNo) {
        const DWORD64 pc = regs.Rip;
        if (pc < 0x10000) {
            t_ownSearchUncertain = false;  // the end of the call chain
            return 0;
        }
        if (regs.Rsp < stackLow || regs.Rsp + 8 > stackHigh) return 0;
        DWORD64 imageBase = 0;
        PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(pc, &imageBase, nullptr);
        if (!entry) {
            // No unwind data means a leaf function: its return address sits at the top of the stack.
            regs.Rip = *reinterpret_cast<const DWORD64*>(regs.Rsp);
            regs.Rsp += 8;
            continue;
        }
        const CONTEXT frameRegs = regs;  // this frame's registers, before the unwind step
        void* handlerData = nullptr;
        DWORD64 establisher = 0;
        PEXCEPTION_ROUTINE handler =
            RtlVirtualUnwind(UNW_FLAG_EHANDLER, imageBase, pc, entry, &regs, &handlerData, &establisher, nullptr);
        if (!handler) continue;
        if (imageBase != thisImage) {
            t_ownSearchUncertain = false;  // the caller is the game's (or another module's) code: none of ours takes it
            return 0;
        }
        if (reinterpret_cast<DWORD64>(handler) != cScopeHandler || !handlerData) return 0;
        // For callers, pc is a return address, so the call itself lies one byte earlier.
        const DWORD64 at = (frameNo == 0 ? pc : pc - 1) - imageBase;
        const int outcome = MatchScopeEntry(static_cast<const SehScopeTable*>(handlerData), imageBase, at,
                                            establisher, info, frameRegs, resume);
        if (outcome != 0) return outcome;
        // One of our frames with a scope table but no __except over this spot: the dispatch would go on to its caller.
    }
    return 0;
}

// Fault kinds that one of our __try blocks may legitimately absorb.
bool IsSelfCatchableCode(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION:
        case EXCEPTION_ILLEGAL_INSTRUCTION:
        case EXCEPTION_INT_DIVIDE_BY_ZERO:
        case EXCEPTION_PRIV_INSTRUCTION:
        case EXCEPTION_IN_PAGE_ERROR:
        case EXCEPTION_DATATYPE_MISALIGNMENT:
            return true;
        default:
            return false;
    }
}

// Fault kinds that get a full crash report.
bool IsReportedCode(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION:
        case EXCEPTION_ILLEGAL_INSTRUCTION:
        case EXCEPTION_STACK_OVERFLOW:
        case EXCEPTION_INT_DIVIDE_BY_ZERO:
        case EXCEPTION_PRIV_INSTRUCTION:
            return true;
        default:
            return false;
    }
}

// If one of our __except blocks would take this fault, take it now. True = the handler
// should return EXCEPTION_CONTINUE_EXECUTION.
bool ResumeAtOwnHandler(EXCEPTION_POINTERS* info, DWORD code) {
    t_ownSearchUncertain = true;  // until a search below says otherwise
    if (!g_selfCatchEnabled || g_inSelfCatch || !IsSelfCatchableCode(code)) return false;
    g_inSelfCatch = true;
    CONTEXT resume;
    const int outcome = LocateOwnHandler(info, &resume);
    g_inSelfCatch = false;
    if (outcome == 0) return false;
    const LONG total = InterlockedIncrement(&g_selfCatchCount);
    if (total <= 30 || total % 200 == 0) {
        char faultAt[MAX_PATH + 32], resumeAt[MAX_PATH + 32];
        DescribeAddress(info->ContextRecord->Rip, faultAt, sizeof(faultAt));
        if (outcome == 1) DescribeAddress(resume.Rip, resumeAt, sizeof(resumeAt));
        LogLine("fault 0x%08lX at %s, thread %lu: taken by our own __except %s (%ld so far)", code, faultAt,
            GetCurrentThreadId(), outcome == 1 ? resumeAt : "(its filter continued at the fault)", total);
    }
    if (outcome == 1) *info->ContextRecord = resume;
    return true;
}

// Windows' commit (RAM plus page file) is what the game's allocations draw on; free RAM alone can look fine while it is
// gone. The game's own start-up file copy doesn't check its 11-16 MB block (malloc at exe+0x1450B7, memcpy into it at
// exe+0x1450E3), so with the PC out of commit it writes through a null pointer in VCRUNTIME140. Not the mod's code: the
// report says so, and the start-up line gives the room the game had.
constexpr unsigned long long kLowCommitBytes = 512ull * 1024 * 1024;
// Where that copy returns (the call at exe+0x1450E3). This crash has it as the first game address on the stack and a
// write next to address 0. It names the failed allocation however the memory ran out (Windows' commit gone, or a cap on
// the one game), which the commit numbers alone can't: a cap leaves Windows' numbers as they were.
constexpr std::uintptr_t kFileCopyReturn = 0x1450E8;

void LogSystemMemory(const char* when) {
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    if (!GlobalMemoryStatusEx(&memory)) return;
    constexpr unsigned long long kMb = 1024ull * 1024;
    LogLine("%ssystem memory: %llu of %llu MB commit free (RAM plus page file), %llu MB RAM free", when,
        memory.ullAvailPageFile / kMb, memory.ullTotalPageFile / kMb, memory.ullAvailPhys / kMb);
    if (memory.ullAvailPageFile < kLowCommitBytes)
        LogLine("%sWindows is nearly out of memory: the game's own allocations fail (it crashes, not the mod). Close "
            "other programs or let Windows manage the page file size.", when);
}

// The first game code address in the crashed thread's first 64 stack words (an RVA), 0 if none: the game function a
// fault in a runtime routine (memcpy, memset) returns to.
std::uintptr_t FirstGameReturn(const CONTEXT* c) {
    const std::uintptr_t exe = GameBase();
    for (int i = 0; i < 64; ++i) {
        std::uintptr_t word = 0;
        if (!ReadWordGuarded(c->Rsp + 8 * static_cast<std::uintptr_t>(i), &word)) break;
        if (word > exe + kExeCodeBegin && word < exe + kExeCodeEnd) return word - exe;
    }
    return 0;
}

void LogStackBounds(const CONTEXT* c) {
    const auto* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
    MEMORY_BASIC_INFORMATION region{};
    VirtualQuery(reinterpret_cast<const void*>(c->Rsp), &region, sizeof(region));
    LogLine("  stack bounds: rsp=%p base=%p limit=%p allocation=%p region=%llu dump_ack=%ld dump_ok=%u",
        reinterpret_cast<void*>(c->Rsp), tib->StackBase, tib->StackLimit, region.AllocationBase,
        static_cast<unsigned long long>(region.RegionSize),
        g_dumpBridge ? g_dumpBridge->acknowledged : 0, g_dumpBridge ? g_dumpBridge->succeeded : 0);
}

void LogFaultBytes(const CONTEXT* c) {
    const auto* at = reinterpret_cast<const unsigned char*>(c->Rip);
    __try {
        LogLine("  bytes at fault: %02X %02X %02X %02X %02X %02X %02X %02X", at[0], at[1], at[2], at[3], at[4], at[5],
            at[6], at[7]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void LogRegisters(const CONTEXT* c) {
    const CONTEXT& r = *c;
    LogLine("  rax %llX rbx %llX rcx %llX rdx %llX rsi %llX rdi %llX r8 %llX r9 %llX",
        r.Rax, r.Rbx, r.Rcx, r.Rdx, r.Rsi, r.Rdi, r.R8, r.R9);
    // rbp and r10-r15 too. The effect step (exe+0x4B0FD0) keeps its particle system in rbp, so [rbp+0x98] (its data block)
    // names the file whose bytes it was reading, through the mod's own list of moved files.
    LogLine("  rbp %llX r10 %llX r11 %llX r12 %llX r13 %llX r14 %llX r15 %llX", r.Rbp, r.R10, r.R11, r.R12, r.R13, r.R14, r.R15);
    __try {
        const auto ps = static_cast<std::uintptr_t>(r.Rbp);
        if (ps > 0x10000 && ps < 0x00007FFFFFFFFFFFull) {
            const std::uintptr_t data = *reinterpret_cast<const std::uintptr_t*>(ps + 0x98);
            std::uintptr_t now = 0;
            const char* file = FormLookMovedFileFor(data, &now);
            LogLine("  [rbp+0x98] %llX (data block of a particle system if rbp is one); moved file there: %s (now %llX)",
                static_cast<unsigned long long>(data), file, static_cast<unsigned long long>(now));
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Collects return-address-looking words from the crashed thread's stack (up to 2048 words, i.e. 16 KB, and never past
// the stack base): game code as RVAs, plus our own DLL's frames, twelve entries at most. A shorter scan misses callers
// behind a large frame (1.6 KB at exe+0x1A5180).
void LogGameStackChain(const CONTEXT* c) {
    const std::uintptr_t exe = GameBase();
    const auto stackBase = reinterpret_cast<std::uintptr_t>(reinterpret_cast<NT_TIB*>(NtCurrentTeb())->StackBase);
    int wordLimit = 2048;
    if (stackBase > c->Rsp) {
        const auto wordsLeft = (stackBase - c->Rsp) / 8;
        if (wordsLeft < 2048) wordLimit = static_cast<int>(wordsLeft);
    }
    char chain[512] = {};
    int used = 0, found = 0;
    for (int i = 0; i < wordLimit && found < 12 && used < static_cast<int>(sizeof(chain)) - 64; ++i) {
        std::uintptr_t word = 0;
        if (!ReadWordGuarded(c->Rsp + 8 * static_cast<std::uintptr_t>(i), &word)) break;
        if (word > exe + kExeCodeBegin && word < exe + kExeCodeEnd) {
            used = AppendText(chain, sizeof(chain), used, " 0x%llX", static_cast<unsigned long long>(word - exe));
            ++found;
        } else if (word != 0) {
            char owner[MAX_PATH + 32];
            DescribeAddress(word, owner, sizeof(owner));
            if (std::strstr(owner, "kh2coop.dll")) {
                used = AppendText(chain, sizeof(chain), used, " [%s]", owner);
                ++found;
            }
        }
    }
    LogLine("  stack (exe RVAs):%s", chain);
}

// A fault inside the report itself (on the same thread) is left to the normal dispatch instead of starting another report.
thread_local bool t_inCrashReport = false;

LONG VehCrashReport(EXCEPTION_POINTERS* info, DWORD code);

LONG CALLBACK VehCrashFilter(EXCEPTION_POINTERS* info) {
    const DWORD code = info->ExceptionRecord->ExceptionCode;
    if (code == EXCEPTION_SINGLE_STEP && PrizeWatchOnSingleStep(info)) return EXCEPTION_CONTINUE_EXECUTION;
    if (ResumeAtOwnHandler(info, code)) return EXCEPTION_CONTINUE_EXECUTION;
    if (!IsReportedCode(code)) return EXCEPTION_CONTINUE_SEARCH;
    if (t_inCrashReport) return EXCEPTION_CONTINUE_SEARCH;
    t_inCrashReport = true;
    LogCrashBegin();  // every line of the report reaches the file as it is logged ...
    const LONG verdict = VehCrashReport(info, code);
    LogCrashEnd();    // ... and the scope ends with a flush; later lines are queued again (the game may survive this fault)
    t_inCrashReport = false;
    return verdict;
}

// The report itself (VehCrashFilter decided it is one to report).
LONG VehCrashReport(EXCEPTION_POINTERS* info, DWORD code) {
    const CONTEXT* c = info->ContextRecord;
    const bool inGameCode = c->Rip >= GameBase() + kExeCodeBegin && c->Rip < GameBase() + kExeCodeEnd;
    if (code == EXCEPTION_STACK_OVERFLOW || (code == EXCEPTION_ACCESS_VIOLATION && inGameCode))
        CaptureExternalDump(info);
    char where[MAX_PATH + 32];
    DescribeAddress(c->Rip, where, sizeof(where));
    // A fault inside our own DLL: with our own __except blocks searched above (ResumeAtOwnHandler) none takes it, so it
    // ends the game and is reported like any other; otherwise only Windows' report would name kh2coop.dll. When that search
    // stopped where it can't tell, or is off (KH2COOP_OWN_EXCEPT=0), one of ours may still take it in the normal dispatch:
    // one line, not a crash report.
    if (std::strstr(where, "kh2coop.dll")) {
        if (!g_selfCatchEnabled) return EXCEPTION_CONTINUE_SEARCH;
        if (t_ownSearchUncertain) {
            if (InterlockedIncrement(&g_uncertainFaults) <= kCrashReportCap)
                LogLine("fault 0x%08lX at %s, thread %lu: in our own code; our search for an __except couldn't finish "
                    "(the normal dispatch decides; if the game ends now, this was it)", code, where, GetCurrentThreadId());
            // A stack overflow is never one an __except of ours takes: say where the stack went. Static storage only.
            if (code == EXCEPTION_STACK_OVERFLOW) {
                LogStackBounds(c);
                DumpStackWordTally(c->Rsp);
            }
            return EXCEPTION_CONTINUE_SEARCH;
        }
    }
    if (InterlockedIncrement(&g_crashReports) > kCrashReportCap) return EXCEPTION_CONTINUE_SEARCH;
    LogLine("CRASH (first-chance) code 0x%08lX at %s, thread %lu", code, where, GetCurrentThreadId());
    // The game's own start-up crash when the Steam client isn't ready: its save path asks Steam for the user and doesn't
    // check the answer (exe+0x14D275, a null ISteamUser). Not the mod's.
    if (c->Rip == GameBase() + 0x14D275)
        LogLine("  the game could not reach the Steam client (no Steam user yet): start Steam first, then the game");
    LogSystemMemory("  ");
    if (code == EXCEPTION_ACCESS_VIOLATION && info->ExceptionRecord->NumberParameters >= 2 &&
        info->ExceptionRecord->ExceptionInformation[1] < 0x10000 && FirstGameReturn(c) == kFileCopyReturn)
        LogLine("  the game got no memory for a file it loads (its copy at exe+0x1450E3 wrote through the empty block): "
            "the PC ran out of memory, not the mod. Close other programs or let Windows manage the page file size");
    LogStackBounds(c);
    if (code == EXCEPTION_ACCESS_VIOLATION && info->ExceptionRecord->NumberParameters >= 2) {
        const ULONG_PTR* details = info->ExceptionRecord->ExceptionInformation;
        LogLine("  %s address 0x%llX", details[0] ? "writing" : "reading", static_cast<unsigned long long>(details[1]));
    }
    LogFaultBytes(c);
    LogRegisters(c);
    SoundGuardCrashNote(c->Rsp, code == EXCEPTION_ACCESS_VIOLATION && info->ExceptionRecord->NumberParameters >= 2 ? info->ExceptionRecord->ExceptionInformation[1] : 0);
    if(c->Rip==GameBase()+0x126085){
        __try {
            const auto base=*reinterpret_cast<const std::uintptr_t*>(GameBase()+0xAD77E8);
            const auto bind=*reinterpret_cast<const std::uintptr_t*>(GameBase()+0xAD78C0);
            LogLine("render fault: bound %p bind command %p base %08X palette index %08X",reinterpret_cast<void*>(base),reinterpret_cast<void*>(bind),base?*reinterpret_cast<const unsigned*>(base+0x1C):0,static_cast<unsigned>(c->R9));
            DescribeAsset(base,"render bound object");DescribeAsset(bind,"render bind command");
            const std::uintptr_t sources[]{base,bind,*reinterpret_cast<const std::uintptr_t*>(GameBase()+0xAC7980),*reinterpret_cast<const std::uintptr_t*>(GameBase()+0xAC7988)};
            for(auto ptr:sources){
                DescribeAsset(ptr,"render stream source");if(!ptr)continue;
                const auto* words=reinterpret_cast<const unsigned*>(ptr);
                LogLine("render words %p: %08X %08X %08X %08X %08X %08X %08X %08X",reinterpret_cast<void*>(ptr),words[0],words[1],words[2],words[3],words[4],words[5],words[6],words[7]);
            }
        } __except(EXCEPTION_EXECUTE_HANDLER){LogLine("render fault context unreadable");}
    }
    if(c->Rip==GameBase()+0x41BA54) {
        // The AI command at exe+0x41BA1A pops a value and a handle and writes through the handle: which handle, and which
        // actor (if any) carries it.
        __try {
            const auto sp=reinterpret_cast<const unsigned char*>(c->Rsp);
            const unsigned handle=*reinterpret_cast<const unsigned*>(sp+0x4C);
            const unsigned value=*reinterpret_cast<const unsigned*>(sp+0x78);
            const auto exe=GameBase();
            const auto baseSlot=*reinterpret_cast<const std::uintptr_t*>(exe+0x2B0D720+8*((handle>>25)&0x3F));
            LogLine("AI handle write: handle %08X (slot %u base %p low %#x) value %08X",handle,(handle>>25)&0x3F,
                reinterpret_cast<void*>(baseSlot),handle&0x1FFFFFF,value);
            auto actor=*reinterpret_cast<const std::uintptr_t*>(exe+0x2A171C8);
            for(int n=0;actor && n<64;++n) {
                for(unsigned off=0;off<0xB00;off+=4)
                    if(*reinterpret_cast<const unsigned*>(actor+off)==handle)
                        LogLine("  actor %p (object %#x) holds that handle at +%#x",reinterpret_cast<void*>(actor),
                            *reinterpret_cast<const unsigned*>(actor+0x914),off);
                const unsigned next=*reinterpret_cast<const unsigned*>(actor+0xA90);
                if(!(next&0x80000000u))break;
                const auto base=*reinterpret_cast<const std::uintptr_t*>(exe+0x2B0D720+8*((next>>25)&0x3F));
                if(!base||base==~std::uintptr_t(0))break;
                actor=base|(next&0x1FFFFFF);
            }
        } __except(EXCEPTION_EXECUTE_HANDLER) { LogLine("AI handle write: context unreadable"); }
    }
    if(auto thread=AggroCurrentAiThread()) {
        __try {
            auto script=*reinterpret_cast<const std::uintptr_t*>(thread);
            auto owner=*reinterpret_cast<const std::uintptr_t*>(thread+0x60);
            const unsigned pc=*reinterpret_cast<const unsigned*>(thread+8);
            LogLine("AI fault context: thread=%p owner=%p object=%#x script=%p pc=%#x stack=%p data=%p",
                reinterpret_cast<void*>(thread),reinterpret_cast<void*>(owner),
                owner?*reinterpret_cast<const unsigned*>(owner+0x914):0,reinterpret_cast<void*>(script),pc,
                reinterpret_cast<void*>(*reinterpret_cast<const std::uintptr_t*>(thread+0x18)),
                reinterpret_cast<void*>(*reinterpret_cast<const std::uintptr_t*>(thread+0x10)));
            DescribeAsset(script,"AI script");
            DescribeAsset(script+0x10+std::uint64_t(pc)*2,"AI instruction");
            if(script)LogLine("AI script header: %08x %08x %08x %08x",
                *reinterpret_cast<const unsigned*>(script),*reinterpret_cast<const unsigned*>(script+4),
                *reinterpret_cast<const unsigned*>(script+8),*reinterpret_cast<const unsigned*>(script+12));
        } __except(EXCEPTION_EXECUTE_HANDLER) { LogLine("AI fault context unreadable"); }
    }
    if(code==EXCEPTION_ACCESS_VIOLATION && c->Rip==GameBase()+0x2F93F2) {
        LogPauseContext("native menu row lookup failed");
        __try {
            auto exe=GameBase();
            auto list=*reinterpret_cast<const std::uintptr_t*>(exe+0xBEECD8);
            auto rows=list ? *reinterpret_cast<const std::uintptr_t*>(list+0x28) : 0;
            LogLine("menu row failure: world state %u UI state %u list %p rows %p first row %p",
                *reinterpret_cast<const unsigned*>(exe+0x716884),*reinterpret_cast<const unsigned*>(exe+0x716A54),
                reinterpret_cast<void*>(list),reinterpret_cast<void*>(rows),
                reinterpret_cast<void*>(rows ? *reinterpret_cast<const std::uintptr_t*>(rows) : 0));
        } __except(EXCEPTION_EXECUTE_HANDLER) { LogLine("menu row failure: context unreadable"); }
    }
    if(code==EXCEPTION_ACCESS_VIOLATION && ((c->Rip>=GameBase()+0x1B41A0 && c->Rip<GameBase()+0x1B4400) ||
        (c->Rip>=GameBase()+0x1B6360 && c->Rip<GameBase()+0x1B6600))) {
        // The follower AI (exe+0x1B41A0, 0x1B6360) reads the member's formation index +0xE0C, which the member constructor
        // sets only when the actor stands in cell 0 or 1 of the friend table: the two cells, and the faulting actor's cell index
        // (+0xDD0: 2 = the table was full) and formation index (0xEFACCAFE = not set up).
        __try {
            const auto exe=GameBase();
            for(int i=0;i<2;++i) {
                const auto cell=*reinterpret_cast<const std::uintptr_t*>(exe+0x2A239B0+8*i);
                LogLine("friend table cell %d: %p (exe+%#llx)%s",i,reinterpret_cast<void*>(cell),
                    static_cast<unsigned long long>(cell?cell-exe:0),cell==c->Rdi?" = the faulting actor":"");
            }
            LogLine("friend table: faulting actor rdi %p: cell index +0xDD0 = %d, formation index +0xE0C = %#x",
                reinterpret_cast<void*>(c->Rdi),*reinterpret_cast<const int*>(c->Rdi+0xDD0),
                *reinterpret_cast<const unsigned*>(c->Rdi+0xE0C));
        } __except(EXCEPTION_EXECUTE_HANDLER) { LogLine("friend table: context unreadable"); }
    }
    if(code==EXCEPTION_ACCESS_VIOLATION && c->Rip>=GameBase()+0x190000 && c->Rip<GameBase()+0x1E0000) {
        DescribeAsset(c->Rdi,"rdi");DescribeAsset(c->Rsi,"rsi");DescribeAsset(c->Rcx,"rcx");
    }
    if(code==EXCEPTION_ACCESS_VIOLATION && c->Rip==GameBase()+0x3B68E0) {
        // The original key is captured at 3B68B0 entry, before native bsearch
        // overwrites argument registers. 3B68A0 is its comparator, not getter.
        LogPauseContext("native command lookup returned null");
        LogCommandTrace();
        __try {
            auto table=*reinterpret_cast<const std::uintptr_t*>(GameBase()+0x2A161E8);
            auto count=table?*reinterpret_cast<const unsigned*>(table+4):0u;
            LogLine("  command table %p count %u",reinterpret_cast<void*>(table),count);
            if(table && count>0 && count<=10000) {
                LogLine("  command table IDs first %#x last %#x",*reinterpret_cast<const unsigned short*>(table+8),
                    *reinterpret_cast<const unsigned short*>(table+8+(count-1)*0x30));
            }
        } __except(EXCEPTION_EXECUTE_HANDLER) {
            LogLine("  command table context unavailable");
        }
    }

    LogGameStackChain(c);
    ScriptCensusLogCrashCall();
    if (code != EXCEPTION_STACK_OVERFLOW) return EXCEPTION_CONTINUE_SEARCH;
    DumpStackWordTally(c->Rsp);
    return EXCEPTION_CONTINUE_SEARCH;
}

// Handle of our registered vectored handler (needed to move it back to the front).
void* g_vehHandle = nullptr;

// Why abort() and pure-virtual calls need their own hooks: both end the process through
// a fast fail, which no exception handler ever sees. The game gets abort() from the
// shared CRT (ucrtbase), and so do its pure virtual calls (_purecall) and uncaught C++
// exceptions (terminate); the exe also calls it directly after a failed Direct3D call
// (exe+0x13EF00, exe+0x13F210). A host's game once ended this way in the Final Xemnas
// fight (c0000409 kind 7 in ucrtbase). Our DLL links a private CRT, so the hooks are set
// inside ucrtbase: the SIGABRT handler runs before the fast fail, and the purecall
// handler runs before its abort(). Both log the call chain (return addresses into any
// module) and then let the game end as it would have.
LONG g_abortReports = 0;

// Only the first three abort-type events of a run are written, whichever hook fires.
bool AbortReportAllowed() { return InterlockedIncrement(&g_abortReports) <= 3; }

// True if the bytes just before `ret` are an indirect call: opcode FF whose ModRM reg
// field is 2 (call r/m64), starting `span` bytes back.
bool IsIndirectCallTail(const unsigned char* ret, int span) {
    const unsigned char* start = ret - span;
    const bool opcodeFF = start[0] == 0xFF;
    const bool regField2 = (start[1] & 0x38) == 0x10;
    return opcodeFF && regField2;
}

// Whether `ret` follows a call instruction: E8 rel32, or FF /2 with a 2, 3, 6 or 7 byte
// operand form (register, [reg+disp8], [rip+disp32], SIB forms). False if unreadable.
bool FollowsCallInstruction(const unsigned char* ret) {
    __try {
        if (ret[-5] == 0xE8) return true;
        return IsIndirectCallTail(ret, 2) || IsIndirectCallTail(ret, 3) || IsIndirectCallTail(ret, 6) ||
               IsIndirectCallTail(ret, 7);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Scans the stack upward from this function's own frame and lists every word that is a
// plausible return address: it points into a loaded module, right after a call.
void DumpCallChain(const char* label) {
    const auto stackEnd = reinterpret_cast<std::uintptr_t>(reinterpret_cast<NT_TIB*>(NtCurrentTeb())->StackBase);
    std::uintptr_t pos = reinterpret_cast<std::uintptr_t>(&label) & ~std::uintptr_t(7);
    char chain[900] = {};
    int used = 0, listed = 0;
    const int roomLimit = static_cast<int>(sizeof(chain)) - 80;
    for (; pos + 8 <= stackEnd && listed < 24 && used < roomLimit; pos += 8) {
        std::uintptr_t word = 0;
        if (!ReadWordGuarded(pos, &word)) break;
        HMODULE module = nullptr;
        if (word < 0x10000) continue;
        if (!GetModuleHandleExA(kModuleByAddress, reinterpret_cast<LPCSTR>(word), &module)) continue;
        if (!FollowsCallInstruction(reinterpret_cast<const unsigned char*>(word))) continue;
        char text[MAX_PATH + 32];
        DescribeAddress(word, text, sizeof(text));
        // Frames in the game exe are shown as "exe+0x..." (only the last three letters of the name).
        const char* shown = text;
        if (std::strstr(text, "KINGDOM HEARTS II FINAL MIX.exe")) shown = std::strchr(text, '+') - 3;
        used = AppendText(chain, sizeof(chain), used, " %s", shown);
        ++listed;
    }
    LogLine("  %s call chain (return addresses, newest first):%s", label, chain);
}

// Common tail of both abort reports.
void FinishAbortReport(const char* label) {
    DumpCallChain(label);
    ScriptCensusLogCrashCall();
}

void __cdecl OnAbortSigHandler(int) {
    if (AbortReportAllowed()) {
        const DWORD tid = GetCurrentThreadId();
        LogLine("ABORT: the game called abort() (thread %lu); it ends now (Windows reports it as c0000409 kind 7)", tid);
        FinishAbortReport("abort");
        LogFlush(3000);  // the process ends right after this handler
    }
}

void __cdecl OnPureVirtualCall() {
    if (AbortReportAllowed()) {
        const DWORD tid = GetCurrentThreadId();
        LogLine("ABORT: a pure virtual call (an object's method called after the object was destroyed?), thread %lu", tid);
        FinishAbortReport("purecall");
        LogFlush(3000);
    }
}

// Puts the two hooks above into the shared CRT (see the note at g_abortReports).
void InstallAbortHooks() {
    HMODULE ucrt = GetModuleHandleA("ucrtbase.dll");
    if (!ucrt) {
        LogLine("abort logger: ucrtbase.dll not loaded: off");
        return;
    }
    using SigHandler = void(__cdecl*)(int);
    using SignalFn = SigHandler(__cdecl*)(int, SigHandler);
    using PurecallHandler = void(__cdecl*)();
    using SetPurecallFn = PurecallHandler(__cdecl*)(PurecallHandler);
    constexpr int kSigAbort = 22;  // SIGABRT
    const auto signalFn = reinterpret_cast<SignalFn>(GetProcAddress(ucrt, "signal"));
    const auto signalError = reinterpret_cast<SigHandler>(-1);
    bool abortHooked = false;
    if (signalFn) abortHooked = signalFn(kSigAbort, OnAbortSigHandler) != signalError;
    // Each runtime keeps its own purecall slot (the exe's is vcruntime140's), so set every one that is loaded.
    int purecallHooked = 0;
    const HMODULE runtimes[] = {GetModuleHandleA("vcruntime140.dll"), ucrt};
    for (HMODULE runtime : runtimes) {
        if (!runtime) continue;
        const auto setHandler = reinterpret_cast<SetPurecallFn>(GetProcAddress(runtime, "_set_purecall_handler"));
        if (!setHandler) continue;
        setHandler(OnPureVirtualCall);
        ++purecallHooked;
    }
    LogLine("abort logger: %s (abort() %s, pure virtual calls %s in %d of vcruntime140 / ucrtbase)",
        abortHooked || purecallHooked ? "on" : "OFF", abortHooked ? "logged" : "not",
        purecallHooked ? "logged" : "not", purecallHooked);
}

// Exit logger: a window that is asked to close leaves no trace by itself, so the messages that end a game are logged
// as the game's window gets them: WM_CLOSE (the close button, Alt+F4, taskkill without /F), WM_QUERYENDSESSION /
// WM_ENDSESSION (Windows ending the session, or an installer or update closing programs: ENDSESSION_CLOSEAPP) and
// WM_DESTROY. Two thread hooks on the window's thread see them, one for sent and one for posted messages; neither changes
// a message. A quit with none of these lines and no crash or abort line was an outside kill (TerminateProcess, Task
// Manager's End task on a hung game).
volatile HWND g_exitWatchWindow = nullptr;  // written on the frame thread, read on the window's thread
HHOOK g_exitSentHook = nullptr, g_exitPostedHook = nullptr;
LONG g_exitLines = 0;

void LogExitMessage(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, const char* how) {
    if (hwnd != g_exitWatchWindow) return;
    const char* name = message == WM_CLOSE             ? "WM_CLOSE"
                       : message == WM_QUERYENDSESSION ? "WM_QUERYENDSESSION"
                       : message == WM_ENDSESSION      ? "WM_ENDSESSION"
                       : message == WM_DESTROY         ? "WM_DESTROY"
                                                       : nullptr;
    if (!name || InterlockedIncrement(&g_exitLines) > 16) return;
    const bool sessionMessage = message == WM_QUERYENDSESSION || message == WM_ENDSESSION;
    const auto flags = static_cast<unsigned>(lParam);  // ENDSESSION_* flags (32 bits; a logoff's would sign-extend)
    const char* why = !sessionMessage                              ? ""
                      : message == WM_ENDSESSION && wParam == 0    ? ": the session end was called off"
                      : (flags & ENDSESSION_CLOSEAPP) != 0         ? ": an installer or update is closing programs (Restart Manager)"
                      : (flags & ENDSESSION_LOGOFF) != 0           ? ": the user is signing out"
                                                                   : ": Windows is shutting down or restarting";
    LogLine("exit: the game's window got %s (%s, wParam %llu, lParam %#x)%s", name, how,
        static_cast<unsigned long long>(wParam), flags, why);
}

LRESULT CALLBACK ExitSentHook(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION) {
        const auto* m = reinterpret_cast<const CWPSTRUCT*>(lParam);
        LogExitMessage(m->hwnd, m->message, m->wParam, m->lParam, "sent");
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

LRESULT CALLBACK ExitPostedHook(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION && (wParam & PM_REMOVE) != 0) {  // a peek that leaves the message queued is not logged
        const auto* m = reinterpret_cast<const MSG*>(lParam);
        LogExitMessage(m->hwnd, m->message, m->wParam, m->lParam, "posted");
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

}  // namespace

// Puts the exit logger's hooks on the game window's thread once the window exists (and again if the game makes a
// new one). Called with the crash logger's periodic refresh.
void WatchGameWindowForExit() {
    const HWND window = static_cast<HWND>(GameWindow());
    if (!window || window == g_exitWatchWindow) return;
    const DWORD thread = GetWindowThreadProcessId(window, nullptr);
    if (!thread) return;  // the window went away in between: tried again on the next call
    UnwatchGameWindowForExit();
    g_exitSentHook = SetWindowsHookExW(WH_CALLWNDPROC, ExitSentHook, nullptr, thread);
    g_exitPostedHook = SetWindowsHookExW(WH_GETMESSAGE, ExitPostedHook, nullptr, thread);
    g_exitWatchWindow = window;  // not retried when a hook failed: the line below says so once
    LogLine("exit logger: %s (the game's window, thread %lu: its close and session-end messages are logged)",
        g_exitSentHook && g_exitPostedHook ? "on" : "partly OFF", thread);
}

namespace {
bool g_tellLastCrash = false;
}

void TellLastCrash(const wchar_t* logPath) {
    g_tellLastCrash = true;
    LogLine("the last run ended in a crash: its log is %ls", logPath);
}

void LastCrashFrame() {
    // Only while the player looks: the notice shows over the game's window in front.
    if (!g_tellLastCrash || !GameAtTitle() || !GameWindow() || TrueForegroundWindow() != GameWindow()) return;
    InfoPanelNotice(L"KH2 closed by itself last time. The mod's guide says how to send the log.", 20000);
    LogLine("told our player that the last run ended in a crash");
    g_tellLastCrash = false;
}

// Takes the exit logger's hooks off (before a new window's, and when the DLL is unloaded while the game runs on).
void UnwatchGameWindowForExit() {
    if (g_exitSentHook) UnhookWindowsHookEx(g_exitSentHook);
    if (g_exitPostedHook) UnhookWindowsHookEx(g_exitPostedHook);
    g_exitSentHook = g_exitPostedHook = nullptr;
    g_exitWatchWindow = nullptr;
}

// A component loaded later (the .NET runtime, for one) can register a vectored handler
// that ends up ahead of ours. Removing ours and registering it again moves it back to
// the front of the list. Called periodically.
void KeepCrashLogFirst() {
    if (g_vehHandle) RemoveVectoredExceptionHandler(g_vehHandle);
    g_vehHandle = AddVectoredExceptionHandler(1, VehCrashFilter);
}

void StartCrashLog() {
    InitExternalDump();
    g_selfCatchEnabled = SettingInt("KH2COOP_OWN_EXCEPT", 1) == 1;
    g_vehHandle = AddVectoredExceptionHandler(1, VehCrashFilter);
    LogLine("crash logger: faults our own __try blocks catch are %s", g_selfCatchEnabled
        ? "taken here, before the .NET runtime's handler" : "left to the normal dispatch (KH2COOP_OWN_EXCEPT=0)");
    // Reserve stack so the handler can still log on this thread after a stack overflow.
    ULONG reserve = 64 * 1024;
    SetThreadStackGuarantee(&reserve);
    const DWORD installThread = GetCurrentThreadId();
    LogLine("crash logger installed (thread %lu)", installThread);
    LogSystemMemory("at start: ");
    InstallAbortHooks();
    // Verified pinned Steam build; local/command-lookup-entry.txt and bytes.
    constexpr std::uint8_t lookupBytes[]{0x40,0x53,0x48,0x83,0xEC,0x30,0x48,0x8B,0x15};
    InstallHook(0x3B68B0,lookupBytes,sizeof(lookupBytes),reinterpret_cast<void*>(TraceCommandLookup),
        reinterpret_cast<void**>(&g_commandLookup),"command lookup flight recorder");
    constexpr std::uint8_t scanBytes[]{0x40,0x55,0x41,0x56,0x48,0x81,0xEC,0xC8,0,0,0};
    constexpr std::uint8_t bartBytes[]{0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57};
    InstallHook(0x407DE0,scanBytes,sizeof(scanBytes),reinterpret_cast<void*>(TraceCommandScan),
        reinterpret_cast<void**>(&g_commandScan),"command BART scan context");
    InstallHook(0x3B6250,bartBytes,sizeof(bartBytes),reinterpret_cast<void*>(TraceBartNext),
        reinterpret_cast<void**>(&g_bartNext),"command BART row context");
}

}  // namespace kh2coop
