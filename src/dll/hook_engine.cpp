// Our own x64 inline hook engine. See hook_engine.hpp for the design and the known limits.
//
// Choices made where the spec left room:
//  * A function that ends (ret/jmp) before 5 bytes are covered is accepted only when the bytes up to 5 are int3/nop
//    padding (the padding is overwritten by the patch, nobody executes it). int3/ud2/hlt before 5 bytes: Unsupported.
//  * Only the 5 patch bytes are written; the rest of the first copied instruction stays as it was (never executed
//    again, the trampoline owns that instruction).
//  * Remove restores the bytes but never reuses the relay/trampoline slot: a thread that is inside the detour or
//    that returns from a callee into the trampoline must still find valid code there (a slot is 128 bytes).
//  * A call rel32 in the copied range becomes "call [rip+2]; jmp +8; <abs>", so the callee returns into the trampoline
//    (not into the patched bytes); a thread frozen there is not repaired on Disable of a different hook, it does not
//    need to be: the trampoline stays valid for as long as the process lives.
//  * Queue* never fail on the state ("wanted state" semantics); Enable/Disable report AlreadyEnabled/AlreadyDisabled.
#include "hook_engine.hpp"

#include "code_match_rules.hpp"

#include <windows.h>

#include <array>
#include <atomic>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

namespace kh2coop::hook {

const char* StatusName(Status status) {
    switch (status) {
        case Status::Ok: return "Ok";
        case Status::AlreadyInitialized: return "AlreadyInitialized";
        case Status::NotInitialized: return "NotInitialized";
        case Status::AlreadyCreated: return "AlreadyCreated";
        case Status::NotCreated: return "NotCreated";
        case Status::AlreadyEnabled: return "AlreadyEnabled";
        case Status::AlreadyDisabled: return "AlreadyDisabled";
        case Status::NotExecutable: return "NotExecutable";
        case Status::Unsupported: return "Unsupported";
        case Status::MemoryAlloc: return "MemoryAlloc";
        case Status::MemoryProtect: return "MemoryProtect";
        case Status::ModuleNotFound: return "ModuleNotFound";
        case Status::FunctionNotFound: return "FunctionNotFound";
    }
    return "?";
}

namespace detail {
namespace {

// ---------------------------------------------------------------- instruction length decoder

enum : std::uint16_t {
    kM = 1,        // ModRM
    kI8 = 2,       // imm8
    kI16 = 4,      // imm16
    kIZ = 8,       // imm32 (imm16 with 66, imm32 with REX.W)
    kIV = 16,      // B8+r: imm64 with REX.W, imm16 with 66, else imm32
    kR8 = 32,      // rel8
    kR32 = 64,     // rel32
    kBad = 128,    // invalid in 64-bit mode
    kMoffs = 256,  // A0-A3: 8-byte offset (4 with 67)
    kEnter = 512,  // C8: imm16 + imm8
    kGrp3 = 1024,  // F6/F7: test (reg 0/1) has an immediate
};

constexpr std::array<std::uint16_t, 256> MakeOneByte() {
    std::array<std::uint16_t, 256> t{};
    for (int op = 0; op < 0x40; ++op) {
        const int lo = op & 7;
        t[op] = lo < 4 ? kM : lo == 4 ? kI8 : lo == 5 ? kIZ : kBad;  // 26 2E 36 3E and 0F are handled before the table
    }
    t[0x63] = kM;
    t[0x60] = t[0x61] = kBad;
    t[0x68] = kIZ;
    t[0x69] = kM | kIZ;
    t[0x6A] = kI8;
    t[0x6B] = kM | kI8;
    for (int op = 0x70; op <= 0x7F; ++op) t[op] = kR8;
    t[0x80] = kM | kI8;
    t[0x81] = kM | kIZ;
    t[0x82] = kBad;
    t[0x83] = kM | kI8;
    for (int op = 0x84; op <= 0x8F; ++op) t[op] = kM;
    t[0x9A] = kBad;
    for (int op = 0xA0; op <= 0xA3; ++op) t[op] = kMoffs;
    t[0xA8] = kI8;
    t[0xA9] = kIZ;
    for (int op = 0xB0; op <= 0xB7; ++op) t[op] = kI8;
    for (int op = 0xB8; op <= 0xBF; ++op) t[op] = kIV;
    t[0xC0] = t[0xC1] = kM | kI8;
    t[0xC2] = kI16;
    t[0xC6] = kM | kI8;
    t[0xC7] = kM | kIZ;
    t[0xC8] = kEnter;
    t[0xCA] = kI16;
    t[0xCD] = kI8;
    t[0xCE] = kBad;
    for (int op = 0xD0; op <= 0xD3; ++op) t[op] = kM;
    t[0xD4] = t[0xD5] = t[0xD6] = kBad;
    for (int op = 0xD8; op <= 0xDF; ++op) t[op] = kM;
    for (int op = 0xE0; op <= 0xE3; ++op) t[op] = kR8;
    for (int op = 0xE4; op <= 0xE7; ++op) t[op] = kI8;
    t[0xE8] = t[0xE9] = kR32;
    t[0xEA] = kBad;
    t[0xEB] = kR8;
    t[0xF6] = kM | kGrp3;
    t[0xF7] = kM | kGrp3;
    t[0xFE] = kM;
    t[0xFF] = kM;
    return t;
}

constexpr std::array<std::uint16_t, 256> MakeTwoByte() {
    std::array<std::uint16_t, 256> t{};
    for (int op = 0; op < 256; ++op) t[op] = kM;  // most of the 0F map has a ModRM
    for (int op : {0x05, 0x06, 0x07, 0x08, 0x09, 0x0B, 0x0E, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x37, 0x77, 0xA0, 0xA1,
                   0xA2, 0xA8, 0xA9, 0xAA})
        t[op] = 0;
    for (int op = 0xC8; op <= 0xCF; ++op) t[op] = 0;  // bswap
    for (int op : {0x04, 0x0A, 0x0C, 0x24, 0x25, 0x26, 0x27, 0x36, 0x39, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x7A, 0x7B, 0xA6,
                   0xA7})
        t[op] = kBad;
    for (int op : {0x70, 0x71, 0x72, 0x73, 0xA4, 0xAC, 0xBA, 0xC2, 0xC4, 0xC5, 0xC6, 0x0F}) t[op] = kM | kI8;
    for (int op = 0x80; op <= 0x8F; ++op) t[op] = kR32;
    return t;
}

constexpr auto kOneByte = MakeOneByte();
constexpr auto kTwoByte = MakeTwoByte();

bool IsLegacyPrefix(std::uint8_t b) {
    switch (b) {
        case 0x66: case 0x67: case 0xF0: case 0xF2: case 0xF3: case 0x2E: case 0x36: case 0x3E: case 0x26: case 0x64:
        case 0x65:
            return true;
        default:
            return false;
    }
}

// imm8 after the opcode in VEX/EVEX map 1 (0F)
bool VexMap1HasImm8(std::uint8_t op) {
    return (op >= 0x70 && op <= 0x73) || op == 0xC2 || op == 0xC4 || op == 0xC5 || op == 0xC6;
}

}  // namespace

const char* BranchName(Branch branch) {
    switch (branch) {
        case Branch::None: return "none";
        case Branch::Jmp8: return "jmp8";
        case Branch::Jmp32: return "jmp32";
        case Branch::Jcc8: return "jcc8";
        case Branch::Jcc32: return "jcc32";
        case Branch::Call32: return "call32";
        case Branch::Loop: return "loop";
        case Branch::Xbegin: return "xbegin";
    }
    return "?";
}

bool Decode(const std::uint8_t* c, std::size_t n, std::uint64_t address, Insn& r) {
    r = Insn{};
    std::size_t i = 0;
    std::uint8_t rex = 0;
    for (;;) {
        if (i >= n || i >= 15) return false;
        const std::uint8_t b = c[i];
        if (IsLegacyPrefix(b)) {
            if (b == 0x66) r.opsize66 = true;
            if (b == 0x67) r.addr67 = true;
            rex = 0;
            ++i;
        } else if ((b & 0xF0) == 0x40) {
            rex = b;
            ++i;
        } else {
            break;
        }
    }
    const bool rexW = (rex & 8) != 0;
    const std::uint8_t op = c[i++];
    std::uint16_t fl = 0;
    bool oneByte = false;
    std::uint8_t op2 = 0;

    if (op == 0x0F) {
        if (i >= n) return false;
        op2 = c[i++];
        if (op2 == 0x38) {
            if (i >= n) return false;
            ++i;
            fl = kM;
        } else if (op2 == 0x3A) {
            if (i >= n) return false;
            ++i;
            fl = kM | kI8;
        } else {
            fl = kTwoByte[op2];
            if (op2 >= 0x80 && op2 <= 0x8F) {
                r.branch = Branch::Jcc32;
                r.cc = op2 & 15;
            } else if (op2 == 0x0B) {
                r.end = End::Trap;
            }
        }
    } else if (op == 0xC5 || op == 0xC4) {
        std::uint8_t map = 1;
        if (op == 0xC5) {
            if (i + 1 >= n) return false;
            i += 1;
        } else {
            if (i + 2 >= n) return false;
            map = c[i] & 0x1F;
            i += 2;
        }
        const std::uint8_t opc = c[i++];
        if (map == 1) {
            fl = opc == 0x77 ? 0 : kM;
            if (VexMap1HasImm8(opc)) fl |= kI8;
        } else if (map == 2) {
            fl = kM;
        } else if (map == 3) {
            fl = kM | kI8;
        } else {
            return false;
        }
    } else if (op == 0x62) {
        if (i + 3 >= n) return false;
        const std::uint8_t map = c[i] & 7;
        i += 3;
        const std::uint8_t opc = c[i++];
        if (map == 1) {
            fl = kM | (VexMap1HasImm8(opc) ? kI8 : 0);
        } else if (map == 2 || map == 5 || map == 6) {
            fl = kM;
        } else if (map == 3) {
            fl = kM | kI8;
        } else {
            return false;
        }
    } else {
        oneByte = true;
        fl = kOneByte[op];
    }
    if (fl & kBad) return false;

    std::uint8_t modrm = 0;
    std::uint8_t modrmReg = 0;
    if (fl & kM) {
        if (i >= n) return false;
        modrm = c[i++];
        // mov to/from CR/DR (0F 20-23) ignore the mod field: always register form
        const std::uint8_t mod = (op == 0x0F && op2 >= 0x20 && op2 <= 0x23) ? 3 : modrm >> 6;
        const std::uint8_t rm = modrm & 7;
        modrmReg = (modrm >> 3) & 7;
        std::size_t disp = 0;
        if (mod != 3) {
            std::uint8_t sibBase = 0;
            if (rm == 4) {
                if (i >= n) return false;
                sibBase = c[i++] & 7;
            }
            if (mod == 1) {
                disp = 1;
            } else if (mod == 2) {
                disp = 4;
            } else if (rm == 5) {
                disp = 4;
                r.ripRel = true;
                r.ripOffset = static_cast<std::uint8_t>(i);
            } else if (rm == 4 && sibBase == 5) {
                disp = 4;
            }
        }
        i += disp;
    }

    const std::size_t izSize = rexW ? 4 : r.opsize66 ? 2 : 4;
    std::size_t imm = 0;
    std::size_t relSize = 0;
    if (fl & kI8) imm += 1;
    if (fl & kI16) imm += 2;
    if (fl & kIZ) imm += izSize;
    if (fl & kIV) imm += rexW ? 8 : r.opsize66 ? 2 : 4;
    if (fl & kMoffs) imm += r.addr67 ? 4 : 8;
    if (fl & kEnter) imm += 3;
    if ((fl & kGrp3) && modrmReg < 2) imm += op == 0xF6 ? 1 : izSize;
    if (fl & kR8) relSize = 1;
    if (fl & kR32) relSize = 4;
    if (oneByte && op == 0xC7 && modrm == 0xF8) {  // xbegin rel32 (rel16 with 66)
        r.branch = Branch::Xbegin;
        r.relOffset = static_cast<std::uint8_t>(i);
    }
    if (relSize) r.relOffset = static_cast<std::uint8_t>(i);
    i += imm + relSize;
    if (i > n || i > 15) return false;

    if (oneByte) {
        if (op >= 0x70 && op <= 0x7F) {
            r.branch = Branch::Jcc8;
            r.cc = op & 15;
        } else if (op >= 0xE0 && op <= 0xE3) {
            r.branch = Branch::Loop;
        } else if (op == 0xEB) {
            r.branch = Branch::Jmp8;
            r.end = End::Terminator;
        } else if (op == 0xE9) {
            r.branch = Branch::Jmp32;
            r.end = End::Terminator;
        } else if (op == 0xE8) {
            r.branch = Branch::Call32;
        } else if (op == 0xC3 || op == 0xC2 || op == 0xCB || op == 0xCA) {
            r.end = End::Terminator;
        } else if (op == 0xFF && (modrmReg == 4 || modrmReg == 5)) {
            r.end = End::Terminator;
        } else if (op == 0xFF && (modrmReg == 2 || modrmReg == 3)) {
            r.indirectCall = true;
        } else if (op == 0xCC || op == 0xF4 || op == 0xF1) {
            r.end = End::Trap;
        }
    }
    r.length = static_cast<std::uint8_t>(i);
    if (r.branch != Branch::None) {
        std::int64_t rel = 0;
        if (r.branch == Branch::Jmp8 || r.branch == Branch::Jcc8 || r.branch == Branch::Loop) {
            rel = static_cast<std::int8_t>(c[r.relOffset]);
        } else {
            std::int32_t v;
            std::memcpy(&v, c + r.relOffset, 4);
            rel = v;
        }
        r.rel = rel;
        r.target = address + r.length + static_cast<std::uint64_t>(rel);
    }
    return true;
}

// ---------------------------------------------------------------- trampoline

namespace {

struct Out {
    std::uint8_t* p;
    std::size_t cap;
    std::size_t n = 0;
    bool ok = true;
    void Byte(std::uint8_t b) {
        if (n < cap) p[n++] = b;
        else ok = false;
    }
    void Bytes(const void* d, std::size_t len) {
        for (std::size_t k = 0; k < len; ++k) Byte(static_cast<const std::uint8_t*>(d)[k]);
    }
    void U64(std::uint64_t v) { Bytes(&v, 8); }
};

void EmitAbsJmp(Out& o, std::uint64_t dest) {  // jmp [rip+0]; dq dest   (14 bytes)
    const std::uint8_t head[6] = {0xFF, 0x25, 0, 0, 0, 0};
    o.Bytes(head, 6);
    o.U64(dest);
}

}  // namespace

Status BuildTrampoline(const std::uint8_t* src, std::size_t srcAvail, std::uint64_t srcAddr, std::uint8_t* dst,
                       std::uint64_t dstAddr, std::size_t dstCap, TrampolineInfo& info) {
    info = TrampolineInfo{};
    Out o{dst, dstCap};
    std::size_t off = 0;
    std::uint64_t targets[8];
    std::size_t targetCount = 0;
    while (off < 5) {
        Insn in;
        if (off >= srcAvail || !Decode(src + off, srcAvail - off, srcAddr + off, in)) return Status::Unsupported;
        if (info.count >= 7) return Status::Unsupported;
        info.origOff[info.count] = static_cast<std::uint8_t>(off);
        info.trampOff[info.count] = static_cast<std::uint8_t>(o.n);
        ++info.count;
        const std::uint64_t newAddr = dstAddr + o.n;
        switch (in.branch) {
            case Branch::None:
                if (in.ripRel) {
                    if (in.addr67) return Status::Unsupported;
                    std::int32_t disp;
                    std::memcpy(&disp, src + off + in.ripOffset, 4);
                    const std::int64_t moved =
                        static_cast<std::int64_t>(disp) + static_cast<std::int64_t>(srcAddr + off) -
                        static_cast<std::int64_t>(newAddr);
                    if (moved < INT32_MIN || moved > INT32_MAX) return Status::Unsupported;
                    const std::size_t at = o.n;
                    o.Bytes(src + off, in.length);
                    if (!o.ok) return Status::Unsupported;
                    const std::int32_t fixed = static_cast<std::int32_t>(moved);
                    std::memcpy(dst + at + in.ripOffset, &fixed, 4);
                } else {
                    o.Bytes(src + off, in.length);
                }
                break;
            case Branch::Jmp8:
            case Branch::Jmp32:
                if (in.opsize66) return Status::Unsupported;
                targets[targetCount++] = in.target;
                EmitAbsJmp(o, in.target);
                break;
            case Branch::Jcc8:
            case Branch::Jcc32:
                if (in.opsize66) return Status::Unsupported;
                targets[targetCount++] = in.target;
                o.Byte(static_cast<std::uint8_t>(0x70 | (in.cc ^ 1)));  // inverted condition skips the absolute jump
                o.Byte(14);
                EmitAbsJmp(o, in.target);
                break;
            case Branch::Call32: {
                if (in.opsize66) return Status::Unsupported;
                targets[targetCount++] = in.target;
                const std::uint8_t head[8] = {0xFF, 0x15, 0x02, 0, 0, 0, 0xEB, 0x08};  // call [rip+2]; jmp +8
                o.Bytes(head, 8);
                o.U64(in.target);
                break;
            }
            default:
                return Status::Unsupported;  // loop/jrcxz/xbegin
        }
        off += in.length;
        // The callee would return to target+off, which the 5-byte patch overwrites: refuse.
        if (in.indirectCall && off < 5) return Status::Unsupported;
        if (in.end == End::Trap && off < 5) return Status::Unsupported;
        if (in.end == End::Terminator && off < 5) {
            if (srcAvail < 5) return Status::Unsupported;
            for (std::size_t k = off; k < 5; ++k)
                if (src[k] != 0xCC && src[k] != 0x90) return Status::Unsupported;
            break;
        }
    }
    const std::size_t copied = off;
    for (std::size_t k = 0; k < targetCount; ++k)
        if (targets[k] >= srcAddr && targets[k] < srcAddr + copied) return Status::Unsupported;
    info.copiedLen = static_cast<std::uint8_t>(copied);
    info.outLen = static_cast<std::uint8_t>(o.n);
    info.origOff[info.count] = static_cast<std::uint8_t>(copied);
    info.trampOff[info.count] = static_cast<std::uint8_t>(o.n);
    EmitAbsJmp(o, srcAddr + copied);
    if (!o.ok) return Status::Unsupported;
    return Status::Ok;
}

}  // namespace detail

// ---------------------------------------------------------------- engine

namespace {

constexpr std::size_t kPatchLen = 5;
constexpr std::size_t kSlotSize = 128;   // relay (16) + trampoline (112)
constexpr std::size_t kRelayLen = 16;
constexpr std::size_t kBlockSize = 0x10000;
constexpr std::size_t kSlotsPerBlock = kBlockSize / kSlotSize;
constexpr std::int64_t kReach = 0x7FFF0000;  // a block lies fully within this distance of the target
constexpr std::size_t kTailLen = 14;

struct Hook {
    std::uint8_t* target = nullptr;
    std::uint8_t* relay = nullptr;
    std::uint8_t* tramp = nullptr;
    std::uint8_t orig[kPatchLen] = {};
    detail::TrampolineInfo info;
    bool enabled = false;
    std::uint8_t queued = 0;  // 0 none, 1 enable, 2 disable
};

struct Block {
    std::uint8_t* base;
    std::size_t used;
};

SRWLOCK g_lock = SRWLOCK_INIT;
bool g_init = false;
std::unordered_map<std::uintptr_t, std::unique_ptr<Hook>> g_hooks;
std::vector<Block> g_blocks;

std::atomic<DWORD> g_owner{0};  // thread id that holds g_lock
std::atomic<unsigned> g_lastFrozen{0};  // threads suspended by the last freeze that got through (SelfCheck reports it)

// `ok` is false when the calling thread already holds the lock (a detour of an API the engine itself calls
// re-entered the engine): the caller returns Unsupported instead of deadlocking.
struct Guard {
    bool ok;
    Guard() {
        const DWORD me = GetCurrentThreadId();
        ok = g_owner.load() != me;
        if (ok) {
            AcquireSRWLockExclusive(&g_lock);
            g_owner.store(me);
        }
    }
    ~Guard() {
        if (ok) {
            g_owner.store(0);
            ReleaseSRWLockExclusive(&g_lock);
        }
    }
};

bool IsExecutableProtect(DWORD p) {
    return (p & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0 &&
           (p & (PAGE_GUARD | PAGE_NOACCESS)) == 0;
}

bool IsReadableProtect(DWORD p) {
    return (p & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                 PAGE_EXECUTE_WRITECOPY)) != 0 &&
           (p & (PAGE_GUARD | PAGE_NOACCESS)) == 0;
}

bool IsExecutable(const void* p) {
    MEMORY_BASIC_INFORMATION mbi;
    return VirtualQuery(p, &mbi, sizeof(mbi)) != 0 && mbi.State == MEM_COMMIT && IsExecutableProtect(mbi.Protect);
}

std::size_t ReadCode(const std::uint8_t* from, std::uint8_t* buf, std::size_t max) {
    std::size_t got = 0;
    while (got < max) {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(from + got, &mbi, sizeof(mbi)) == 0 || mbi.State != MEM_COMMIT ||
            !IsReadableProtect(mbi.Protect))
            break;
        const std::uintptr_t end = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        const std::uintptr_t at = reinterpret_cast<std::uintptr_t>(from + got);
        std::size_t chunk = end - at;
        if (chunk > max - got) chunk = max - got;
        std::memcpy(buf + got, from + got, chunk);
        got += chunk;
    }
    return got;
}

bool BlockReaches(const Block& b, std::uintptr_t target) {
    const std::int64_t from = static_cast<std::int64_t>(target + kPatchLen);
    const std::int64_t lo = static_cast<std::int64_t>(reinterpret_cast<std::uintptr_t>(b.base)) - from;
    const std::int64_t hi = lo + static_cast<std::int64_t>(kBlockSize);
    return lo >= -kReach && hi <= kReach;
}

std::uintptr_t AlignUp(std::uintptr_t v, std::uintptr_t a) { return (v + a - 1) & ~(a - 1); }
std::uintptr_t AlignDown(std::uintptr_t v, std::uintptr_t a) { return v & ~(a - 1); }

// A fresh 64 KB RWX block within reach of `target`, found by walking the address space up and then down.
std::uint8_t* AllocNear(std::uintptr_t target) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const std::uintptr_t gran = si.dwAllocationGranularity ? si.dwAllocationGranularity : kBlockSize;
    const std::uintptr_t minApp = reinterpret_cast<std::uintptr_t>(si.lpMinimumApplicationAddress);
    const std::uintptr_t maxApp = reinterpret_cast<std::uintptr_t>(si.lpMaximumApplicationAddress);
    std::uintptr_t lo = target > static_cast<std::uintptr_t>(kReach) ? target + kPatchLen - kReach : 0;
    if (lo < minApp) lo = minApp;
    std::uintptr_t hi = target + kPatchLen + kReach;
    if (hi > maxApp || hi < target) hi = maxApp;

    std::uintptr_t a = AlignDown(target, gran);
    while (a < hi) {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof(mbi)) == 0) break;
        const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
        const std::uintptr_t end = base + mbi.RegionSize;
        if (mbi.State == MEM_FREE) {
            const std::uintptr_t c = AlignUp(base > a ? base : a, gran);
            if (c >= lo && c + kBlockSize <= end && c + kBlockSize <= hi) {
                void* p = VirtualAlloc(reinterpret_cast<void*>(c), kBlockSize, MEM_RESERVE | MEM_COMMIT,
                                       PAGE_EXECUTE_READWRITE);
                if (p) return static_cast<std::uint8_t*>(p);
            }
        }
        if (end <= a) break;
        a = end;
    }
    a = AlignDown(target, gran);
    while (a > lo) {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(reinterpret_cast<void*>(a - 1), &mbi, sizeof(mbi)) == 0) break;
        const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
        const std::uintptr_t end = base + mbi.RegionSize;
        if (mbi.State == MEM_FREE) {
            const std::uintptr_t top = end < a ? end : a;
            if (top >= kBlockSize) {
                const std::uintptr_t c = AlignDown(top - kBlockSize, gran);
                if (c >= base && c >= lo && c + kBlockSize <= hi) {
                    void* p = VirtualAlloc(reinterpret_cast<void*>(c), kBlockSize, MEM_RESERVE | MEM_COMMIT,
                                           PAGE_EXECUTE_READWRITE);
                    if (p) return static_cast<std::uint8_t*>(p);
                }
            }
        }
        if (base >= a) break;
        a = base;
    }
    return nullptr;
}

std::uint8_t* AcquireSlot(std::uintptr_t target) {
    for (Block& b : g_blocks)
        if (b.used < kSlotsPerBlock && BlockReaches(b, target)) return b.base + kSlotSize * b.used++;
    std::uint8_t* base = AllocNear(target);
    if (!base) return nullptr;
    g_blocks.push_back(Block{base, 1});
    return base;
}

void ReleaseNewestSlot(std::uint8_t* slot) {
    for (Block& b : g_blocks)
        if (slot >= b.base && slot < b.base + kBlockSize && b.base + kSlotSize * (b.used - 1) == slot) --b.used;
}

struct Change {
    Hook* hook;
    bool enable;
    bool skip = false;
};

struct SavedProtect {
    std::uintptr_t page;
    DWORD protect;
};

// ---- thread enumeration without any heap use: NtQuerySystemInformation(SystemProcessInformation) into a buffer
// that was allocated before the first thread was frozen (so it can be repeated while threads are frozen).
using NtQuerySystemInformationFn = LONG(NTAPI*)(ULONG, PVOID, ULONG, PULONG);
constexpr LONG kStatusInfoLengthMismatch = static_cast<LONG>(0xC0000004);
constexpr std::size_t kMaxThreads = 4096;
// x64 layout of SYSTEM_PROCESS_INFORMATION / SYSTEM_THREAD_INFORMATION
constexpr std::size_t kSpiPid = 0x50, kSpiThreads = 0x100, kStiSize = 0x50, kStiTid = 0x30;

// Thread ids of this process into `out` (capacity fixed beforehand). False on any failure, when `out` would
// grow, or when the calling thread is not among them (a layout sanity check).
bool EnumThreadIds(NtQuerySystemInformationFn fn, std::uint8_t* buf, ULONG size, std::vector<DWORD>& out) {
    out.clear();
    ULONG ret = 0;
    if (fn(5 /*SystemProcessInformation*/, buf, size, &ret) < 0) return false;
    const ULONG_PTR pid = GetCurrentProcessId();
    const DWORD me = GetCurrentThreadId();
    bool foundSelf = false;
    std::size_t off = 0;
    for (;;) {
        if (off + kSpiThreads > size) return false;
        const std::uint8_t* e = buf + off;
        ULONG next, nthreads;
        ULONG_PTR p;
        std::memcpy(&next, e, 4);
        std::memcpy(&nthreads, e + 4, 4);
        std::memcpy(&p, e + kSpiPid, sizeof(p));
        if (p == pid) {
            if (off + kSpiThreads + static_cast<std::size_t>(nthreads) * kStiSize > size) return false;
            for (ULONG i = 0; i < nthreads; ++i) {
                ULONG_PTR tid;
                std::memcpy(&tid, e + kSpiThreads + i * kStiSize + kStiTid, sizeof(tid));
                if (out.size() == out.capacity()) return false;
                out.push_back(static_cast<DWORD>(tid));
                if (static_cast<DWORD>(tid) == me) foundSelf = true;
            }
            return foundSelf;
        }
        if (!next) return false;
        off += next;
    }
}

NtQuerySystemInformationFn ResolveNtQuery() {
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    return nt ? reinterpret_cast<NtQuerySystemInformationFn>(
                    reinterpret_cast<void*>(GetProcAddress(nt, "NtQuerySystemInformation")))
              : nullptr;
}

// A buffer big enough for the whole process list (with room to grow). Null on failure.
std::uint8_t* AllocProcessBuffer(NtQuerySystemInformationFn fn, ULONG& size) {
    size = 1u << 20;
    for (int attempt = 0; attempt < 4; ++attempt) {
        auto* buf = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        if (!buf) return nullptr;
        ULONG need = 0;
        const LONG st = fn(5, buf, size, &need);
        if (st >= 0 && need * 2 <= size) return buf;  // at least 2x headroom
        VirtualFree(buf, 0, MEM_RELEASE);
        if (st >= 0 || st == kStatusInfoLengthMismatch) size = (need > size ? need : size) * 2 + (1u << 20);
        else return nullptr;
    }
    return nullptr;
}

// Where a frozen thread at `rip` must continue so that it survives the change (or `rip` itself).
std::uintptr_t MovedRip(const Change& c, std::uintptr_t rip) {
    const Hook& h = *c.hook;
    const detail::TrampolineInfo& info = h.info;
    if (c.enable) {
        const std::uintptr_t off = rip - reinterpret_cast<std::uintptr_t>(h.target);
        if (off > 0 && off < info.copiedLen)
            for (std::uint8_t k = 0; k < info.count; ++k)
                if (info.origOff[k] == off) return reinterpret_cast<std::uintptr_t>(h.tramp) + info.trampOff[k];
    } else {
        const std::uintptr_t off = rip - reinterpret_cast<std::uintptr_t>(h.tramp);
        if (off < info.outLen)
            for (std::uint8_t k = 0; k < info.count; ++k)
                if (info.trampOff[k] == off) return reinterpret_cast<std::uintptr_t>(h.target) + info.origOff[k];
    }
    return rip;
}

void WritePatch(const Hook& h, bool enable) {
    std::uint8_t bytes[kPatchLen];
    if (enable) {
        const std::int32_t rel = static_cast<std::int32_t>(h.relay - (h.target + kPatchLen));
        bytes[0] = 0xE9;
        std::memcpy(bytes + 1, &rel, 4);
    } else {
        std::memcpy(bytes, h.orig, kPatchLen);
    }
    std::memcpy(h.target, bytes, kPatchLen);
    FlushInstructionCache(GetCurrentProcess(), h.target, kPatchLen);
}

// All changes in one freeze. Everything that allocates happens before the first SuspendThread.
Status ApplyChanges(std::vector<Change>& changes) {
    Status result = Status::Ok;
    constexpr std::uintptr_t kPage = 0x1000;
    // Page protections, one entry per page and change, restored in the reverse order (two hooks on one page: the
    // second capture sees RWX, restoring last-to-first leaves the first capture's original value in place).
    std::vector<SavedProtect> saved;
    saved.reserve(changes.size() * 2);
    for (Change& c : changes) {
        const std::uintptr_t t = reinterpret_cast<std::uintptr_t>(c.hook->target);
        for (std::uintptr_t page = t & ~(kPage - 1); page <= ((t + kPatchLen - 1) & ~(kPage - 1)); page += kPage) {
            MEMORY_BASIC_INFORMATION mbi;
            DWORD ignored = 0;
            if (VirtualQuery(reinterpret_cast<void*>(page), &mbi, sizeof(mbi)) == 0 ||
                !VirtualProtect(reinterpret_cast<void*>(page), kPage, PAGE_EXECUTE_READWRITE, &ignored)) {
                c.skip = true;
                result = Status::MemoryProtect;
                break;
            }
            saved.push_back(SavedProtect{page, mbi.Protect});
        }
    }

    // Everything that allocates happens here, before the first SuspendThread.
    std::vector<HANDLE> handles;  // suspended threads
    std::vector<DWORD> seen;      // every thread id looked at (suspended or not)
    std::vector<DWORD> ids;
    handles.reserve(kMaxThreads);
    seen.reserve(kMaxThreads);
    ids.reserve(kMaxThreads);
    const NtQuerySystemInformationFn ntQuery = ResolveNtQuery();
    ULONG bufSize = 0;
    std::uint8_t* buf = ntQuery ? AllocProcessBuffer(ntQuery, bufSize) : nullptr;
    const DWORD self = GetCurrentThreadId();

    // Freeze: suspend, then look again for threads that appeared meanwhile, until a pass finds none new.
    bool froze = buf != nullptr;
    for (int pass = 0; froze; ++pass) {
        if (pass == 16 || !EnumThreadIds(ntQuery, buf, bufSize, ids)) {
            froze = false;
            break;
        }
        bool anyNew = false;
        for (DWORD tid : ids) {
            if (tid == self) continue;
            bool known = false;
            for (DWORD s : seen)
                if (s == tid) { known = true; break; }
            if (known) continue;
            if (seen.size() == seen.capacity()) { froze = false; break; }
            seen.push_back(tid);
            anyNew = true;
            HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, tid);
            if (!h) continue;  // cannot be opened: skipped (spec)
            if (SuspendThread(h) == static_cast<DWORD>(-1)) {
                CloseHandle(h);
                continue;
            }
            handles.push_back(h);
        }
        if (!anyNew) break;
    }

    if (froze) g_lastFrozen.store(static_cast<unsigned>(handles.size()));

    // ---- frozen: no allocation, no locks below this line until ResumeThread
    bool apply = froze;
    if (apply) {
        for (HANDLE t : handles) {
            CONTEXT ctx;
            ctx.ContextFlags = CONTEXT_CONTROL;
            if (!GetThreadContext(t, &ctx)) {
                DWORD code = 0;
                if (GetExitCodeThread(t, &code) && code != STILL_ACTIVE) continue;  // the thread is gone
                apply = false;  // position unknown: patch nothing
                break;
            }
            const std::uintptr_t rip = static_cast<std::uintptr_t>(ctx.Rip);
            for (Change& c : changes) {
                if (c.skip) continue;
                const std::uintptr_t moved = MovedRip(c, rip);
                if (moved == rip) continue;
                ctx.Rip = moved;
                if (!SetThreadContext(t, &ctx)) {
                    c.skip = true;  // the thread would resume inside the new bytes
                    result = Status::MemoryProtect;
                }
                break;
            }
        }
    }
    if (apply)
        for (const Change& c : changes)
            if (!c.skip) WritePatch(*c.hook, c.enable);
    for (HANDLE t : handles) ResumeThread(t);
    // ---- running again
    for (HANDLE t : handles) CloseHandle(t);
    if (buf) VirtualFree(buf, 0, MEM_RELEASE);
    for (std::size_t k = saved.size(); k-- > 0;) {
        DWORD ignored = 0;
        VirtualProtect(reinterpret_cast<void*>(saved[k].page), kPage, saved[k].protect, &ignored);
    }
    if (!apply) return Status::MemoryProtect;
    for (Change& c : changes)
        if (!c.skip) c.hook->enabled = c.enable;
    return result;
}

Status ChangeOne(Hook& h, bool enable) {
    std::vector<Change> one;
    one.push_back(Change{&h, enable});
    return ApplyChanges(one);
}

}  // namespace

Status Init() {
    Guard g;
    if (!g.ok) return Status::Unsupported;
    if (g_init) return Status::AlreadyInitialized;
    g_init = true;
    return Status::Ok;
}

Status Create(void* targetPtr, void* detour, void** original) {
    Guard g;
    if (!g.ok) return Status::Unsupported;
    if (!g_init) return Status::NotInitialized;
    if (!targetPtr) return Status::NotExecutable;
    if (!detour) return Status::Unsupported;
    const std::uintptr_t key = reinterpret_cast<std::uintptr_t>(targetPtr);
    if (g_hooks.find(key) != g_hooks.end()) return Status::AlreadyCreated;
    if (!IsExecutable(targetPtr)) return Status::NotExecutable;

    std::uint8_t code[32];
    const std::size_t got = ReadCode(static_cast<const std::uint8_t*>(targetPtr), code, sizeof(code));
    for (const auto& e : g_hooks) {
        const std::uintptr_t other = e.first;
        // Two 5-byte patches that overlap would corrupt each other.
        if (other + kPatchLen > key && other < key + kPatchLen) return Status::Unsupported;
        // An enabled patch inside the window we are about to decode: show the original bytes instead.
        if (other > key && other < key + sizeof(code))
            for (std::size_t k = 0; k < kPatchLen && (other - key) + k < got; ++k)
                code[(other - key) + k] = e.second->orig[k];
    }
    std::uint8_t* slot = AcquireSlot(key);
    if (!slot) return Status::MemoryAlloc;
    std::uint8_t* relay = slot;
    std::uint8_t* tramp = slot + kRelayLen;

    std::uint8_t built[detail::kTrampolineMax];
    detail::TrampolineInfo info;
    Status st = detail::BuildTrampoline(code, got, key, built, reinterpret_cast<std::uint64_t>(tramp), sizeof(built),
                                        info);
    if (st != Status::Ok) {
        ReleaseNewestSlot(slot);
        return st;
    }
    // Another hook's patch inside the bytes this trampoline copies (or that it jumps back into) can never work:
    // the copy would hold, or jump into, a half of that patch.
    for (const auto& e : g_hooks)
        if (e.first + kPatchLen > key && e.first < key + info.copiedLen) {
            ReleaseNewestSlot(slot);
            return Status::Unsupported;
        }
    const std::int64_t reach = relay - reinterpret_cast<std::uint8_t*>(key + kPatchLen);
    if (reach < INT32_MIN || reach > INT32_MAX) {
        ReleaseNewestSlot(slot);
        return Status::MemoryAlloc;
    }

    std::memset(slot, 0xCC, kSlotSize);
    const std::uint8_t relayHead[6] = {0xFF, 0x25, 0, 0, 0, 0};
    std::memcpy(relay, relayHead, 6);
    const std::uint64_t detourAddr = reinterpret_cast<std::uint64_t>(detour);
    std::memcpy(relay + 6, &detourAddr, 8);
    std::memcpy(tramp, built, info.outLen + kTailLen);
    FlushInstructionCache(GetCurrentProcess(), slot, kSlotSize);

    auto hook = std::make_unique<Hook>();
    hook->target = static_cast<std::uint8_t*>(targetPtr);
    hook->relay = relay;
    hook->tramp = tramp;
    std::memcpy(hook->orig, code, kPatchLen);
    hook->info = info;
    g_hooks.emplace(key, std::move(hook));
    if (original) *original = tramp;
    return Status::Ok;
}

namespace {

// Copies `len` bytes without letting a bad address take the process down; false = unreadable.
bool SafeCopyBytes(const void* from, std::uint8_t* to, std::size_t len) {
    __try {
        std::memcpy(to, from, len);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace

Status OriginalBytes(const void* addr, std::size_t len, std::uint8_t* out, std::size_t* overlaid) {
    static_assert(kPatchLen == code_match::kPatchLen, "code_match_rules.hpp patch length differs from the engine's");
    if (overlaid) *overlaid = 0;
    if (!out) return Status::Unsupported;
    if (len == 0) return Status::Ok;
    Guard g;
    // The calling thread holds the lock already: answer with the raw bytes and say so (never a match by luck).
    if (!g.ok) return SafeCopyBytes(addr, out, len) ? Status::Unsupported : Status::MemoryProtect;
    if (!SafeCopyBytes(addr, out, len)) return Status::MemoryProtect;
    const std::uintptr_t from = reinterpret_cast<std::uintptr_t>(addr);
    std::size_t replaced = 0;
    for (const auto& e : g_hooks) {
        code_match::Patch p{e.first, {}};
        std::memcpy(p.orig, e.second->orig, kPatchLen);
        replaced += code_match::OverlayOriginal(from, out, len, &p, 1);
    }
    if (overlaid) *overlaid = replaced;
    return Status::Ok;
}

Status CreateApi(const wchar_t* module, const char* proc, void* detour, void** original, void** targetOut) {
    HMODULE m = GetModuleHandleW(module);
    if (!m) return Status::ModuleNotFound;
    FARPROC p = GetProcAddress(m, proc);
    if (!p) return Status::FunctionNotFound;
    void* target = reinterpret_cast<void*>(p);
    if (targetOut) *targetOut = target;
    return Create(target, detour, original);
}

Status Enable(void* target) {
    Guard g;
    if (!g.ok) return Status::Unsupported;
    if (!g_init) return Status::NotInitialized;
    auto it = g_hooks.find(reinterpret_cast<std::uintptr_t>(target));
    if (it == g_hooks.end()) return Status::NotCreated;
    if (it->second->enabled) return Status::AlreadyEnabled;
    it->second->queued = 0;
    return ChangeOne(*it->second, true);
}

Status Disable(void* target) {
    Guard g;
    if (!g.ok) return Status::Unsupported;
    if (!g_init) return Status::NotInitialized;
    auto it = g_hooks.find(reinterpret_cast<std::uintptr_t>(target));
    if (it == g_hooks.end()) return Status::NotCreated;
    if (!it->second->enabled) return Status::AlreadyDisabled;
    it->second->queued = 0;
    return ChangeOne(*it->second, false);
}

Status Remove(void* target) {
    Guard g;
    if (!g.ok) return Status::Unsupported;
    if (!g_init) return Status::NotInitialized;
    auto it = g_hooks.find(reinterpret_cast<std::uintptr_t>(target));
    if (it == g_hooks.end()) return Status::NotCreated;
    Status st = Status::Ok;
    if (it->second->enabled) st = ChangeOne(*it->second, false);
    if (st != Status::Ok && it->second->enabled) return st;  // could not restore the bytes: keep the record
    g_hooks.erase(it);  // the relay/trampoline slot stays allocated (see the top of this file)
    return Status::Ok;
}

Status QueueEnable(void* target) {
    Guard g;
    if (!g.ok) return Status::Unsupported;
    if (!g_init) return Status::NotInitialized;
    auto it = g_hooks.find(reinterpret_cast<std::uintptr_t>(target));
    if (it == g_hooks.end()) return Status::NotCreated;
    it->second->queued = 1;
    return Status::Ok;
}

Status QueueDisable(void* target) {
    Guard g;
    if (!g.ok) return Status::Unsupported;
    if (!g_init) return Status::NotInitialized;
    auto it = g_hooks.find(reinterpret_cast<std::uintptr_t>(target));
    if (it == g_hooks.end()) return Status::NotCreated;
    it->second->queued = 2;
    return Status::Ok;
}

Status ApplyQueued() {
    Guard g;
    if (!g.ok) return Status::Unsupported;
    if (!g_init) return Status::NotInitialized;
    std::vector<Change> changes;
    changes.reserve(g_hooks.size());
    for (auto& entry : g_hooks) {
        Hook& h = *entry.second;
        if (h.queued == 1 && !h.enabled) changes.push_back(Change{&h, true});
        else if (h.queued == 2 && h.enabled) changes.push_back(Change{&h, false});
        h.queued = 0;
    }
    if (changes.empty()) return Status::Ok;
    return ApplyChanges(changes);
}

namespace {
int SelfCheckDetour() { return 2; }
}  // namespace

Status SelfCheck(SelfCheckResult& out) {
    out = SelfCheckResult{};
    Status st = Init();
    if (st != Status::Ok && st != Status::AlreadyInitialized) {
        out.step = "init";
        return st;
    }
    constexpr std::size_t kCodeSize = 0x1000;
    auto* code = static_cast<std::uint8_t*>(
        VirtualAlloc(nullptr, kCodeSize, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!code) {
        out.step = "allocating the test function";
        return Status::MemoryAlloc;
    }
    const std::uint8_t body[] = {0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3};  // mov eax, 1 ; ret
    std::memset(code, 0xCC, 64);
    std::memcpy(code, body, sizeof(body));
    FlushInstructionCache(GetCurrentProcess(), code, 64);

    using Fn = int (*)();
    const Fn target = reinterpret_cast<Fn>(code);
    void* tramp = nullptr;
    bool created = false;
    if (target() != 1) {
        out.step = "the unhooked call";
        st = Status::Unsupported;
    } else if ((st = Create(code, reinterpret_cast<void*>(&SelfCheckDetour), &tramp)) != Status::Ok) {
        out.step = "create (memory near the target)";
    } else if (created = true, (st = Enable(code)) != Status::Ok) {
        out.step = "enable (thread freeze and patch write)";
    } else if (out.frozen = g_lastFrozen.load(), target() != 2) {
        out.step = "the hooked call";
        st = Status::Unsupported;
    } else if (reinterpret_cast<Fn>(tramp)() != 1) {
        out.step = "the trampoline call";
        st = Status::Unsupported;
    } else if ((st = Disable(code)) != Status::Ok) {
        out.step = "disable";
    } else if (target() != 1) {
        out.step = "the call after disable";
        st = Status::Unsupported;
    }
    // Remove restores the bytes when the hook is still on. Free the test function only once the engine has
    // forgotten it (a record that points at freed memory could clash with a later hook at a reused address).
    const Status removed = created ? Remove(code) : Status::Ok;
    if (removed == Status::Ok) VirtualFree(code, 0, MEM_RELEASE);
    if (st == Status::Ok && removed != Status::Ok) {
        out.step = "remove";
        st = removed;
    }
    return st;
}

}  // namespace kh2coop::hook
