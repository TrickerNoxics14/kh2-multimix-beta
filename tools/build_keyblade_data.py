"""Build the merged game tables for the Endless Void Keyblade.

py -3 tools/build_keyblade_data.py --init-baseline   (once: keep the shipped tables as the baseline)
py -3 tools/build_keyblade_data.py                   (build runtime/mod/kh2 from the baseline)

The mod ships whole copies of 03system.bin and 00objentry.bin (SephirothRefightable) and msg/<lang>/sys.bar
(KKDoverSS). This script appends Endless Void's rows to those copies, never to the stock extraction, and never
changes an existing row or message:
  03system 'item': item 602 (Keyblade: went sub 25, stat 167, cell 312, picture 360, texts 0x562E/0x562F),
                   item 603 (ability "Berserking", bit 199, AP 0, texts 0x5630/0x5631), stat 167 (Attack 7,
                   Magic 7, ability 603); 'went': object 0x1301 at sub 25 of the Sora sets 0, 1, 18, 19.
  00objentry:      object 0x1301, a copy of W_EX010_R0's row (2362) named W_EX010_S0.
  sys.bar (us, fr, gr, it, sp): the four English texts.
The output is always built from the baseline, so running it again gives byte-identical files.
Bit 199: no ability row uses it, and a byte scan of the exe found no test of it (Berserk's own test was found the
same way as a control); if a later baseline uses it, the Keyblade falls back to Berserk Charge (item 395).
"""
import argparse
import hashlib
import json
import shutil
import struct
import sys
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
WORKSPACE = TOOLS.parent.parent
MOD = WORKSPACE / "runtime" / "mod" / "kh2"
MANIFEST = WORKSPACE / "runtime" / "extra-mods" / "kh2pcpatch-manifest.json"
BASELINE = WORKSPACE / "runtime" / "extra-mods" / "baseline"
LANGS = ("us", "fr", "gr", "it", "sp")
FILES = ["03system.bin", "00objentry.bin"] + [f"msg/{lang}/sys.bar" for lang in LANGS]

ITEM, ABILITY_ITEM, STAT = 602, 603, 167
SUB, CELL, PICTURE, ICON_KEYBLADE = 25, 312, 360, 4
ABILITY_BIT, BERSERK_CHARGE = 199, 395
TEMPLATE_KEYBLADE, TEMPLATE_STAT, TEMPLATE_ABILITY = 41, 80, BERSERK_CHARGE
OBJECT, TEMPLATE_OBJECT, MODEL = 0x1301, 2362, b"W_EX010_S0"
SORA_SETS = (0, 1, 18, 19)
WENT_KIND_POINTERS = 70
MSG_NAME, MSG_DESC, MSG_ABILITY_NAME, MSG_ABILITY_DESC = 0x562E, 0x562F, 0x5630, 0x5631
TEXTS = {
    MSG_NAME: "Endless Void",
    MSG_DESC: "A Keyblade born in the void\nbetween the stars.",  # menu boxes do not wrap: lines of 45 or less
    MSG_ABILITY_NAME: "Berserking",
    MSG_ABILITY_DESC: "Your combo never ends, even with full MP.\nWhen a foe is on its last HP, your next\nhit is a finisher.",
}

# ---------------------------------------------------------------- KH2 text (international system encoding)
# Read off the game's own messages: "Kingdom Key" = 38 a2 a7 a0 9d a8 a6 01 38 9e b2, "C'mon, let's ..." etc.
_ENC = {" ": 0x01, "\n": 0x02, ".": 0x4F, ",": 0x50, "!": 0x48, "?": 0x49, ":": 0x52, "'": 0xEC}
_ENC.update({chr(ord("A") + i): 0x2E + i for i in range(26)})
_ENC.update({chr(ord("a") + i): 0x9A + i for i in range(26)})
_ENC.update({chr(ord("0") + i): 0x90 + i for i in range(10)})
_DEC = {v: k for k, v in _ENC.items()}


def encode_kh2_text(s: str) -> bytes:
    """Text without the terminator; raises ValueError for a character the table does not hold."""
    try:
        return bytes(_ENC[c] for c in s)
    except KeyError as e:
        raise ValueError(f"no KH2 code for {e.args[0]!r} in {s!r}") from None


def decode_kh2_text(b: bytes) -> str:
    return "".join(_DEC.get(x, f"<{x:02x}>") for x in b)


# ---------------------------------------------------------------- BAR

def bar_rows(data: bytes) -> list:
    if data[:4] != b"BAR\x01":
        raise ValueError("not a BAR file")
    count = struct.unpack_from("<I", data, 4)[0]
    rows = []
    for i in range(count):
        typ, dup, name, off, size = struct.unpack_from("<HH4sII", data, 16 + 16 * i)
        rows.append({"index": i, "type": typ, "dup": dup, "name": name, "off": off, "size": size})
    return rows


def bar_replace(data: bytes, tag: bytes, blob: bytes) -> bytes:
    """Replace one entry's data and move every later entry, keeping the file's alignment rule (16 when every
    offset is 16-aligned, else 4) and the original gaps between the later entries."""
    rows = bar_rows(data)
    align = 16 if all(r["off"] % 16 == 0 for r in rows) else 4
    target = next(r for r in rows if r["name"].rstrip(b"\0") == tag)
    old_end = target["off"] + target["size"]
    new_end = target["off"] + len(blob)
    later = [r for r in rows if r["off"] >= old_end and r is not target]

    def up(x):
        return -(-x // align) * align
    delta = up(new_end) - up(old_end)          # 0 for a same-size entry; keeps any original gap after it
    if later:
        old_next = min(r["off"] for r in later)
        if old_next + delta < new_end:
            raise ValueError(f"entry {tag!r} would overlap the next entry")
    out = bytearray(data[:target["off"]]) + blob
    if later:
        out += bytes(old_next + delta - new_end)
        out += data[old_next:]
    else:
        out += data[old_end:]
    for r in rows:
        off = r["off"]
        size = len(blob) if r is target else r["size"]
        if r is not target and off >= old_end:
            off += delta
        struct.pack_into("<HH4sII", out, 16 + 16 * r["index"], r["type"], r["dup"], r["name"], off, size)
    return bytes(out)


def bar_entry(data: bytes, tag: bytes) -> bytes:
    r = next(r for r in bar_rows(data) if r["name"].rstrip(b"\0") == tag)
    return data[r["off"]:r["off"] + r["size"]]


# ---------------------------------------------------------------- 03system

def _item_block(blk: bytes):
    kind, count = struct.unpack_from("<II", blk, 0)
    rows = [blk[8 + 24 * i: 32 + 24 * i] for i in range(count)]
    tail = blk[8 + 24 * count:]
    skind, scount = struct.unpack_from("<II", tail, 0)
    stats = [tail[8 + 16 * i: 24 + 16 * i] for i in range(scount)]
    if len(tail) != 8 + 16 * scount:
        raise ValueError("item entry has bytes after the stat rows")
    return kind, rows, skind, stats


def _row_by_id(rows, rid, fmt="<H"):
    for r in rows:
        if struct.unpack_from(fmt, r, 0)[0] == rid:
            return r
    raise KeyError(rid)


def merge_system(data: bytes) -> tuple:
    kind, rows, skind, stats = _item_block(bar_entry(data, b"item"))
    ids = {struct.unpack_from("<H", r, 0)[0] for r in rows}
    if ITEM in ids or ABILITY_ITEM in ids:
        raise ValueError("baseline already holds item 602/603: build from the shipped copy, not a merged one")
    stat_ids = [struct.unpack_from("<H", s, 0)[0] for s in stats]
    if stat_ids[-1] >= STAT:
        raise ValueError(f"stat {STAT} would not be the last (max is {stat_ids[-1]})")
    used_bits = {struct.unpack_from("<H", r, 4)[0] for r in rows if r[2] == 0x13}
    own_ability = ABILITY_BIT not in used_bits

    keyblade = bytearray(_row_by_id(rows, TEMPLATE_KEYBLADE))
    struct.pack_into("<H", keyblade, 0, ITEM)
    keyblade[2], keyblade[3] = 2, 0
    struct.pack_into("<HHHH", keyblade, 4, SUB, STAT, 0x8000 | MSG_NAME, 0x8000 | MSG_DESC)
    struct.pack_into("<HHHHh", keyblade, 12, 0, 0, 0, CELL, PICTURE)
    keyblade[22], keyblade[23] = 0, ICON_KEYBLADE
    new_rows = [bytes(keyblade)]
    if own_ability:
        ability = bytearray(_row_by_id(rows, TEMPLATE_ABILITY))
        struct.pack_into("<H", ability, 0, ABILITY_ITEM)
        struct.pack_into("<HBB", ability, 4, ABILITY_BIT, 0, 0)       # +6 unused low byte, +7 AP 0
        struct.pack_into("<HH", ability, 8, 0x8000 | MSG_ABILITY_NAME, 0x8000 | MSG_ABILITY_DESC)
        new_rows.append(bytes(ability))

    stat = bytearray(_row_by_id(stats, TEMPLATE_STAT))
    struct.pack_into("<HH", stat, 0, STAT, ABILITY_ITEM if own_ability else BERSERK_CHARGE)
    stat[4:8] = bytes((7, 7, 0, 0))

    all_rows = rows + new_rows
    all_stats = stats + [bytes(stat)]
    blk = (struct.pack("<II", kind, len(all_rows)) + b"".join(all_rows)
           + struct.pack("<II", skind, len(all_stats)) + b"".join(all_stats))
    data = bar_replace(data, b"item", blk)

    went = bytearray(bar_entry(data, b"went"))
    words = list(struct.unpack_from("<%dI" % (len(went) // 4), went, 0))
    starts, p = [], WENT_KIND_POINTERS
    while p < len(words):
        starts.append(p)
        p += words[p]
    for s in SORA_SETS:
        if words[starts[s]] <= SUB or words[starts[s] + SUB] != 0:
            raise ValueError(f"went set {s} sub {SUB} is not free")
        struct.pack_into("<I", went, 4 * (starts[s] + SUB), OBJECT)
    data = bar_replace(data, b"went", bytes(went))
    return data, {"items": [ITEM] + ([ABILITY_ITEM] if own_ability else []), "stat": STAT,
                  "ability": ABILITY_ITEM if own_ability else BERSERK_CHARGE, "went_sets": list(SORA_SETS)}


# ---------------------------------------------------------------- 00objentry

def merge_objentry(data: bytes) -> bytes:
    version, count = struct.unpack_from("<II", data, 0)
    rows = [data[8 + 0x60 * i: 8 + 0x60 * (i + 1)] for i in range(count)]
    tail = data[8 + 0x60 * count:]
    ids = [struct.unpack_from("<I", r, 0)[0] for r in rows]
    if OBJECT in ids or ids[-1] >= OBJECT:
        raise ValueError(f"object {OBJECT:#x} taken or below the last id {ids[-1]:#x}")
    row = bytearray(_row_by_id(rows, TEMPLATE_OBJECT, "<I"))
    struct.pack_into("<I", row, 0, OBJECT)
    row[8:8 + 32] = MODEL.ljust(32, b"\0")
    return struct.pack("<II", version, count + 1) + b"".join(rows) + bytes(row) + tail


# ---------------------------------------------------------------- sys.bar

def merge_messages(data: bytes) -> bytes:
    blk = bar_entry(data, b"sys")
    version, count = struct.unpack_from("<II", blk, 0)
    pairs = [struct.unpack_from("<II", blk, 8 + 8 * k) for k in range(count)]
    ids = [mid for mid, _ in pairs]
    if ids != sorted(ids) or any(mid in ids for mid in TEXTS) or ids[-1] >= min(TEXTS):
        raise ValueError("message table not sorted, or the new ids are taken")
    strings = blk[8 + 8 * count:]
    shift = 8 * len(TEXTS)
    new_pairs = [(mid, off + shift) for mid, off in pairs]
    extra = bytearray()
    base = 8 + 8 * (count + len(TEXTS)) + len(strings)
    for mid, text in sorted(TEXTS.items()):
        new_pairs.append((mid, base + len(extra)))
        extra += encode_kh2_text(text) + b"\x00"
    out = struct.pack("<II", version, len(new_pairs)) + b"".join(struct.pack("<II", *p) for p in new_pairs)
    return bar_replace(data, b"sys", out + strings + bytes(extra))


# ---------------------------------------------------------------- entry points

def init_baseline(mod_dir: Path, manifest: Path, baseline_dir: Path) -> None:
    """Copy the shipped tables into the baseline folder, but only files whose sha256 matches the patch manifest
    (so a merged file can never become the baseline)."""
    known = {}
    for patch in json.loads(Path(manifest).read_text())["patches"].values():
        for f in patch["files"]:
            known[f["dest"]] = f["sha256"]
    baseline_dir = Path(baseline_dir)
    for rel in FILES:
        src = Path(mod_dir) / rel
        digest = hashlib.sha256(src.read_bytes()).hexdigest()
        if known.get(rel) != digest:
            raise SystemExit(f"refusing: {src} is not the shipped copy (sha256 {digest[:12]}, "
                             f"manifest {str(known.get(rel))[:12]})")
        dest = baseline_dir / rel
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, dest)


def build(baseline_dir: Path, out_dir: Path) -> dict:
    baseline_dir, out_dir = Path(baseline_dir), Path(out_dir)
    system, summary = merge_system((baseline_dir / "03system.bin").read_bytes())
    results = {"03system.bin": system,
               "00objentry.bin": merge_objentry((baseline_dir / "00objentry.bin").read_bytes())}
    for lang in LANGS:
        rel = f"msg/{lang}/sys.bar"
        results[rel] = merge_messages((baseline_dir / rel).read_bytes())
    for rel, data in results.items():
        dest = out_dir / rel
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(data)
    summary.update(object=f"{OBJECT:#x}", model=MODEL.decode(), texts=[f"{m:#x}" for m in sorted(TEXTS)],
                   languages=list(LANGS))
    return summary


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--init-baseline", action="store_true",
                    help="copy the shipped tables from runtime/mod/kh2 into runtime/extra-mods/baseline")
    ap.add_argument("--baseline", type=Path, default=BASELINE)
    ap.add_argument("--out", type=Path, default=MOD)
    a = ap.parse_args()
    if a.init_baseline:
        if (a.baseline / "03system.bin").exists():
            print(f"baseline already there: {a.baseline}")
        else:
            init_baseline(MOD, MANIFEST, a.baseline)
            print(f"baseline kept in {a.baseline}")
        return 0
    if not (a.baseline / "03system.bin").exists():
        raise SystemExit(f"no baseline in {a.baseline}: run with --init-baseline first")
    summary = build(a.baseline, a.out)
    print(f"merged tables written to {a.out}: {json.dumps(summary)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
