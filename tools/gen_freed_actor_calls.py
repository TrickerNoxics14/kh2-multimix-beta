"""Classifies every table-1 script call for src/dll/freed_actor_rules.hpp and writes src/dll/freed_actor_calls.hpp
(generated, CRLF). Reads the game's exe with capstone (read only; the game does not run).

  kind 0  no actor argument (the call never resolves a handle through exe+0x4AD270 / 0x4AD3F0)
  kind 1  resolves an actor, returns nothing                  -> a stale actor makes the call a no-op (Skip)
  kind 2  resolves an actor, returns a scalar                 -> answers 0
  kind 3  resolves an actor, returns a VECTOR (its function ends in a call/jmp to exe+0x1A8E60) -> ReadSelf

"Resolves an actor" = the function, or a function it calls directly, calls exe+0x4AD270 or exe+0x4AD3F0 (the handle table).

The third number of a row says which of the first four arguments are never an actor. A script names an actor by a box whose
+4 holds the actor's handle, so the function resolves the box, then that link. An argument whose link is never resolved is
something else: a vector, a light, an act table, or the box a search writes the actor it found into. The trap_sysobj_* calls
and trap_obj_each_all take the bare actor handle as their first argument.

Usage: py -3 tools/gen_freed_actor_calls.py [--exe PATH] [--check]     (--check: compare with the header, exit 1 on a difference;
       exits 0 with a note when the exe is not there)
"""
import argparse
import pathlib
import re
import struct
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
DEFAULT_EXE = ROOT.parent / "runtime" / "KINGDOM HEARTS -HD 1.5+2.5 ReMIX-" / "KINGDOM HEARTS II FINAL MIX.exe"
HEADER = ROOT / "src" / "dll" / "freed_actor_calls.hpp"
TRAP_NAMES = ROOT / "src" / "dll" / "trap_names.inc"
BASE = 0x140000000
TABLE1 = 0x755370  # entries of 16 bytes: function pointer, flags
HANDLE_FNS = {0x4AD270, 0x4AD3F0}
VECTOR_TAIL = 0x1A8E60
ALIASES = {"e" + r: "r" + r for r in ("ax", "bx", "cx", "dx", "si", "di", "bp", "sp")}
ALIASES.update({"r%dd" % k: "r%d" % k for k in range(8, 16)})
MEMORY = re.compile(r"[dq]word ptr \[(\w+)(?: \+ (0x[0-9a-f]+|\d+))?\]$")


def resolved_arguments(code, start):
    """Follows the call's argument block (rcx) through one function: (slots resolved as a box, slots whose link is resolved)."""
    regs, stack, boxes, links = {"rcx": ("args", 0)}, {}, set(), set()

    def place(text):
        m = MEMORY.match(text)
        return (m.group(1), int(m.group(2) or "0", 0)) if m else None

    def value(text):
        text = ALIASES.get(text, text)
        at = place(text)
        if at is None:
            return regs.get(text)
        base, offset = at
        if base == "rsp":
            return stack.get(offset)
        what = regs.get(base)
        if what and what[0] == "args":
            return ("handle", (what[1] + offset) // 8)
        if what and what[0] == "box" and offset == 4:
            return ("link", what[1])
        return None

    for ins in code:
        if ins.mnemonic == "int3":
            break
        ops = ins.op_str.split(", ", 1)
        if ins.mnemonic in ("mov", "movsxd", "lea") and len(ops) == 2:
            at = place(ops[0])
            if at is None:
                regs[ALIASES.get(ops[0], ops[0])] = value(ops[1])
            elif at[0] == "rsp":
                stack[at[1]] = value(ops[1])
        elif ins.mnemonic in ("call", "jmp"):
            m = re.match(r"0x([0-9a-f]+)$", ins.op_str)
            target = int(m.group(1), 16) - BASE if m else None
            inside = target is not None and start <= target < start + 0x400
            if ins.mnemonic == "jmp" and inside:
                continue
            what = regs.get("rcx") if target in HANDLE_FNS else None
            regs["rax"] = None
            if what and what[0] == "handle":
                boxes.add(what[1])
                regs["rax"] = ("box", what[1])
            elif what and what[0] == "link":
                links.add(what[1])
            for r in ("rcx", "rdx", "r8", "r9"):
                regs[r] = None
            if ins.mnemonic == "jmp" and target is not None:
                break
    return boxes, links


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=str(DEFAULT_EXE))
    ap.add_argument("--check", action="store_true")
    a = ap.parse_args()
    exe = pathlib.Path(a.exe)
    if not exe.exists():
        print("exe not found, nothing to do: " + str(exe))
        return 0
    import capstone

    d = exe.read_bytes()
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    ns = struct.unpack_from("<H", d, pe + 6)[0]
    osz = struct.unpack_from("<H", d, pe + 20)[0]
    so = pe + 24 + osz
    secs = []
    for i in range(ns):
        o = so + 40 * i
        vs, va, rs, rp = struct.unpack_from("<IIII", d, o + 8)
        secs.append((va, vs, rp, rs))

    def rd(rva, n):
        for va, vs, rp, rs in secs:
            if va <= rva < va + max(vs, rs):
                return d[rp + rva - va:rp + rva - va + n]
        return b""

    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)

    def scan(rva):
        out = {"vec": False, "res": False, "calls": set()}
        for ins in md.disasm(rd(rva, 0x400), BASE + rva):
            if ins.mnemonic in ("call", "jmp"):
                m = re.match(r"0x([0-9a-f]+)$", ins.op_str)
                if m:
                    t = int(m.group(1), 16) - BASE
                    if t == VECTOR_TAIL:
                        out["vec"] = True
                    if t in HANDLE_FNS:
                        out["res"] = True
                    if not (rva <= t < rva + 0x400):
                        out["calls"].add(t)
            if ins.mnemonic == "int3":
                break
        return out

    rows = []
    for line in TRAP_NAMES.read_text().splitlines():
        m = re.match(r'TRAP_ROW\("(\w+)", (\d+), (\d+), (0x[0-9A-Fa-f]+)\)', line)
        if m and int(m.group(2)) == 1:
            rows.append((int(m.group(3)), m.group(1), int(m.group(4), 16)))
    kinds = []
    for idx, name, flags in sorted(rows):
        e = TABLE1 + 16 * idx
        fn = struct.unpack_from("<Q", rd(e, 8))[0] - BASE
        exe_flags = struct.unpack_from("<I", rd(e + 8, 4))[0]
        if exe_flags != flags:
            raise SystemExit("flags differ for %s: exe %#x, trap_names.inc %#x" % (name, exe_flags, flags))
        o = scan(fn)
        res = o["res"]
        for c in sorted(o["calls"]):
            if c not in HANDLE_FNS and c != VECTOR_TAIL:
                res = res or scan(c)["res"]
        returns = bool(flags & 0x40000000)
        if not res:
            kind = 0
        elif returns and o["vec"]:
            kind = 3
        elif returns:
            kind = 2
        else:
            kind = 1
        boxes, links = resolved_arguments(md.disasm(rd(fn, 0x400), BASE + fn), fn)
        never = boxes - links
        if name.startswith("trap_sysobj_") or name == "trap_obj_each_all":
            never.discard(0)
        kinds.append((idx, name, kind, sum(1 << s for s in never if s < 4) if kind else 0))

    lines = [
        "// GENERATED by tools/gen_freed_actor_calls.py from the game's exe (do not edit by hand; run the tool with --check).",
        "// What each table-1 script call does with an actor argument.",
        "#pragma once",
        "#include <cstdint>",
        "",
        "namespace kh2coop::freed_actor {",
        "",
        "struct CallKind {",
        "    std::uint16_t index;",
        "    std::uint8_t kind;  // 0 no actor, 1 actor + no result, 2 actor + scalar result, 3 actor + vector result",
        "    std::uint8_t notActors;  // bit i: argument i (0..3) is never an actor",
        "};",
        "",
        "// Every row of table 1 in trap_names.inc, in index order (%d rows)." % len(kinds),
        "constexpr CallKind kTable1Kinds[] = {",
    ]
    for idx, name, kind, never in kinds:
        lines.append("    {%d, %d, %d},  // %s" % (idx, kind, never, name))
    lines += ["};", "", "}  // namespace kh2coop::freed_actor", ""]
    text = "\r\n".join(lines)
    if a.check:
        cur = HEADER.read_bytes().decode("utf-8") if HEADER.exists() else ""
        if cur != text:
            print("freed_actor_calls.hpp differs from the exe scan")
            return 1
        print("freed_actor_calls.hpp matches the exe scan (%d rows, kinds: %s)" % (
            len(kinds), {k: sum(1 for x in kinds if x[2] == k) for k in range(4)}))
        return 0
    HEADER.write_bytes(text.encode("utf-8"))
    print("wrote %s (%d rows, kinds: %s)" % (HEADER, len(kinds), {k: sum(1 for x in kinds if x[2] == k) for k in range(4)}))
    return 0


if __name__ == "__main__":
    sys.exit(main())
