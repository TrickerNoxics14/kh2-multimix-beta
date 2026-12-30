"""Make the longer motion sets that the downed / rescue feature needs.

The PC's own extracted game files are read and two modified copies written:
  P_EX100.mset  receives motions 252 (lying down) and 253 (getting up)
  W_EX010.mset  receives motion 253 (what the Keyblade does while getting up)

Each motion is lifted out of a nested "type 20" entry of P_EX200.mset and put
in as an ordinary entry at slot (motion id * 4). Existing entries are left
byte for byte as they were.

Usage: py tools/make_mset.py [out_folder]"""
import os
from pathlib import Path
from struct import pack, unpack_from
from sys import argv

ROOT = Path(__file__).resolve().parent.parent
SRC = Path(os.environ.get(
    "KH2COOP_ASSET_OBJ",
    r"D:\SteamLibrary\steamapps\common\KINGDOM HEARTS openkh\data\kh2\obj"))
OUTPUT_DIR = (Path(argv[1]) if len(argv) > 1
       else ROOT / "build" / "mod_assets" / "obj")

DONOR = "P_EX200.mset"
EXPECTED_ENTRIES = 839
ROW = 16          # bytes per table row; the file header is as long
ANB, NEST, BONES = 17, 20, 9
ROW_FMT = "<HH4sII"

# file name -> (bones the motions must have, {motion id: (donor entry, sub index)})
MSET_PATCH_TARGETS = {  # one entry per file to patch
    "P_EX100.mset": (228, {252: (1008, 2), 253: (1012, 1)}),
    "W_EX010.mset": (12, {253: (1012, 5)}),
}


def entries(blob):
    """Give ((two header words), rows); each row is [type, flag, name, offset, size]."""
    if blob[:4] != b"BAR\x01":
        raise AssertionError("not a BAR")
    total, w1, w2 = unpack_from("<III", blob, 4)
    table = [list(unpack_from(ROW_FMT, blob, ROW * (1 + n))) for n in range(total)]
    return (w1, w2), table


def bones_of(anb):
    """Bone count read from a motion's skeleton block; None if it has none."""
    block = next((r for r in entries(anb)[1] if r[0] == BONES), None)
    if block is None:
        return None
    if block[4] < 0xA2:
        raise AssertionError("short skeleton block")
    return unpack_from("<H", anb, block[3] + 0xA0)[0]


def pick_motion(donor, row, sub, bones):
    """Take sub-motion `sub` from a nested donor archive and check its skeleton."""
    kind, _flag, _name, off, size = row
    if kind != NEST:
        raise AssertionError("donor entry is not a nested archive")
    nested = donor[off:off + size]
    ikind, _iflag, iname, ioff, isize = entries(nested)[1][sub]
    if ikind != ANB:
        raise AssertionError("sub-motion is not an ANB")
    read_actor_motion = nested[ioff:ioff + isize]
    if bones_of(read_actor_motion) != bones:
        raise AssertionError("wrong skeleton")
    return iname, read_actor_motion


def build(name, bones, wanted, donor, donor_rows):
    blob = (SRC / name).read_bytes()
    tail, rows = entries(blob)
    old = len(rows)
    if old != EXPECTED_ENTRIES:
        raise AssertionError(
            f"{name}: {old} entries, expected {EXPECTED_ENTRIES} "
            "(game update or another mod?)")

    picked = {}
    for mid, (d_idx, sub) in wanted.items():
        drow = donor_rows[d_idx]
        iname, data = pick_motion(donor, drow, sub, bones)
        picked[mid * 4] = (iname, data)
        print(f"{name} motion {mid}: Mickey entry {d_idx} "
              f"({drow[2].decode('latin1')}) sub {sub} "
              f"-> slot {mid * 4}, {len(data)} bytes")

    count = max(picked) + 1
    shift = ROW * (count - old)
    dummy_off = next(r for r in rows if r[2] == b"DUMM")[3] + shift

    # new motion data follows the moved original data, each blob 16-aligned
    cursor = len(blob) + shift
    extra = bytearray()
    where = {}
    for slot in sorted(picked):
        padding = (16 - cursor % 16) % 16
        extra += bytes(padding)
        cursor += padding
        where[slot] = cursor
        extra += picked[slot][1]
        cursor += len(picked[slot][1])

    table = bytearray()
    for kind, flag, rname, off, size in rows:
        table += pack(ROW_FMT, kind, flag, rname, off + shift, size)
    for slot in range(old, count):
        if slot not in picked:
            table += pack(ROW_FMT, ANB, 1, b"DUMM", dummy_off, 0)
            continue
        iname, data = picked[slot]
        table += pack(ROW_FMT, ANB, 0, iname, where[slot], len(data))

    out = b"".join((b"BAR\x01", pack("<III", count, *tail), bytes(table),
                    blob[ROW + old * ROW:], bytes(extra)))

    # check: untouched entries identical, new slots carry the right skeleton
    for i, (_k, _f, _n, off, size) in enumerate(rows):
        moved = off + shift
        if out[moved:moved + size] != blob[off:off + size]:
            raise AssertionError(f"entry {i} changed")
    for slot, (_iname, data) in picked.items():
        if bones_of(out[where[slot]:where[slot] + len(data)]) != bones:
            raise AssertionError("wrong skeleton in output")

    OUTPUT_DIR.mkdir(exist_ok=True, parents=True)
    target = OUTPUT_DIR / name
    target.write_bytes(out)
    print(f"{target}: {count} entries, {len(out)} bytes (was {len(blob)})")


def main() -> None:
    donor = (SRC / DONOR).read_bytes()
    donor_rows = entries(donor)[1]
    for name, (bones, wanted) in MSET_PATCH_TARGETS.items():
        build(name, bones, wanted, donor, donor_rows)


if __name__ == "__main__":
    main()
