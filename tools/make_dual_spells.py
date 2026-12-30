"""Dual-wield Roxas's own casts: Master Form's casting animations with Sora's timing, written into his motion set.

Usage: py tools/make_dual_spells.py [--kite PATH] [--game-obj DIR] [--out PATH]

Kite's dual-wield Roxas motion set (P_CX500.mset in the mod, his P_EX100.mset as shipped) has no spell motions: the
DLL's composite (body_motion.cpp) fills them with Sora's own, so without this he casts like Sora with one Keyblade. This writes,
for each cast motion (56-65, 67, 68, 70-73; rows motion * 4), a new entry into a copy of Kite's set:
  - Master Form's animation for that motion (P_EX100_TRIF.mset, the same 228-bone rig), byte for byte;
  - Sora's triggers for that motion (P_EX100.mset), retimed in two pieces around the spell's release (frame trigger 17):
    Sora's [0, release] onto Master Form's [0, release], Sora's [release, end] onto Master Form's [release, end]. So the
    spell comes out when Master Form's Keyblades release it, and Sora's chain window (35), reaction-command window (14),
    combo windows (11, 50), no gravity in the air casts (3), turning (28, 21), footsteps (19), face (23), vibration (31)
    and end lockout (frame 16) keep their place around it. Master Form's own triggers (lockout 32, no chain window, no
    gravity for the whole cast) are not used: the look is Master Form's, the timing Sora's.
The composite leaves alone every motion his own set has, so the game plays these as his own, in his game and on his copy
in the other games. Trigger frames count in 60ths of a second. Every other row and byte of Kite's set stays as it was.
His two Keyblades play W_EX010_RX_BTLF_R / _L.mset (the game's Roxas dual-wield Keyblades), which have no casts: the
same rows get Master Form's Keyblade casts (W_EX010_TRIF_R / _L) without their triggers (Master Form's Keyblades hit,
trail and sound during a cast; Sora's Keyblade casts have no triggers), written beside P_CX500.mset in the mod's obj
folder. They only fill empty rows, so the game's own dual-wield Roxas (who never casts) is unchanged.
Built from this PC's game files and Kite's original, never on top of its own output (the cast rows must be DUMM).
"""
import argparse
import os
import struct
import sys
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
from game_files import GAME_OBJ  # noqa: E402
from make_mset import ANB, ROW, ROW_FMT, bones_of, entries  # noqa: E402

WORKSPACE = TOOLS.parent.parent
# The folder of mods to add goes by either of two names; the first one that exists is used.
_KITE_NAME = "Playable Dual Wield Roxas-368-1-0-1772373696"
_KITE_DIRS = [WORKSPACE / d / _KITE_NAME for d in ("A mods i want to add to my mod", "mods i want to add to my mod")]
KITE_MOD = Path(os.environ.get("KH2COOP_DUAL_ROXAS_MOD", str(next((d for d in _KITE_DIRS if d.is_dir()), _KITE_DIRS[-1]))))
KITE_MSET = KITE_MOD / "obj" / "P_EX100.mset"
OUT = WORKSPACE / "runtime" / "mod" / "kh2" / "obj" / "P_CX500.mset"

CAST_MOTIONS = (56, 57, 58, 59, 60, 61, 62, 63, 64, 65, 67, 68, 70, 71, 72, 73)
CAST_ROWS = range(56 * 4, 74 * 4)  # rows 224-295: every variant of the cast motions must be DUMM in Kite's set
ANIM, TRIGGERS = 9, 16
MAGIC_CAST = 17  # frame trigger: the spell comes out (param: the motion it fires for)
BONES = 228


def retime(t, sora_fire, sora_end, master_fire, master_end):
    """Sora's trigger time t (60ths) on Master Form's animation: two pieces meeting at the spell's release."""
    if t < 0:
        return t
    if sora_fire > 0 and t <= sora_fire:
        v = t * master_fire / sora_fire
    else:
        v = master_fire + (t - sora_fire) * (master_end - master_fire) / max(1, sora_end - sora_fire)
    return max(0, min(master_end, int(v + 0.5)))


def _walk(blob):
    """Yield ('range' | 'frame', offset of its time values, count of them) for every trigger in the block."""
    if len(blob) < 4:
        return
    ranges, frames, at = blob[0], blob[1], struct.unpack_from("<H", blob, 2)[0]
    p = 4
    for _ in range(ranges):
        yield "range", p, blob[p + 4], blob[p + 5]
        p += 6 + 2 * blob[p + 5]
    p = at
    for _ in range(frames):
        yield "frame", p, blob[p + 2], blob[p + 3]
        p += 4 + 2 * blob[p + 3]


def retime_triggers(blob, sora_fire, sora_end, master_fire, master_end):
    """Sora's trigger block with every range start / end and frame-trigger frame retimed (same layout, same length)."""
    out = bytearray(blob)
    for kind, p, _type, _count in _walk(blob):
        for k in range(2 if kind == "range" else 1):
            v = struct.unpack_from("<h", out, p + 2 * k)[0]
            struct.pack_into("<h", out, p + 2 * k, retime(v, sora_fire, sora_end, master_fire, master_end))
    return bytes(out)


def fire_frame(blob, motion):
    """The frame of the magic-cast trigger for `motion` (its first param)."""
    for kind, p, trig, count in _walk(blob):
        if kind == "frame" and trig == MAGIC_CAST and count and struct.unpack_from("<h", blob, p + 4)[0] == motion:
            return struct.unpack_from("<h", blob, p)[0]
    raise ValueError(f"no magic-cast trigger for motion {motion}")


def _sub(anb, kind):
    """(row index, row, data) of the ANB's first non-empty entry of that kind."""
    for i, r in enumerate(entries(anb)[1]):
        if r[0] == kind and r[4]:
            return i, r, anb[r[3]:r[3] + r[4]]
    raise ValueError(f"the motion has no entry of type {kind}")


def length60(anb):
    """The animation's length in 60ths of a second (its end frame at its own rate)."""
    _, _, anim = _sub(anb, ANIM)
    end, fps = struct.unpack_from("<ff", anim, 0x124)
    if not (1 <= end <= 4000 and 10 <= fps <= 120):
        raise ValueError(f"odd animation header: end {end}, fps {fps}")
    return int(end / fps * 60 + 0.5)


def _times(anb, motion):
    _, _, trig = _sub(anb, TRIGGERS)
    return fire_frame(trig, motion), length60(anb)


def cast_anb(master_anb, sora_anb, motion):
    """Master Form's ANB for `motion`, its trigger block replaced by Sora's retimed one (appended, 16-aligned)."""
    mf, me = _times(master_anb, motion)
    sf, se = _times(sora_anb, motion)
    _, _, sora_trig = _sub(sora_anb, TRIGGERS)
    trig = retime_triggers(sora_trig, sf, se, mf, me)
    index, (kind, flag, name, _off, _size), _ = _sub(master_anb, TRIGGERS)
    out = bytearray(master_anb)
    out += bytes((16 - len(out) % 16) % 16)
    at = len(out)
    out += trig
    out += bytes((16 - len(out) % 16) % 16)
    struct.pack_into(ROW_FMT, out, ROW * (1 + index), kind, flag, name, at, len(trig))
    return bytes(out)


def _row_anb(blob, row, what):
    kind, _flag, name, off, size = entries(blob)[1][row]
    if kind != ANB or not size or name == b"DUMM":
        raise ValueError(f"{what}: row {row} has no motion")
    return name, blob[off:off + size]


def build(kite, sora, master):
    """Kite's motion set with the cast rows set to Master Form's animations on Sora's retimed triggers."""
    def make(motion):
        mname, master_anb = _row_anb(master, motion * 4, "Master Form's set")
        _sname, sora_anb = _row_anb(sora, motion * 4, "Sora's set")
        if bones_of(master_anb) != BONES:
            raise ValueError(f"motion {motion}: Master Form's animation is not on the {BONES}-bone rig")
        return mname, cast_anb(master_anb, sora_anb, motion)
    out = _set_cast_rows(kite, make, "Kite's set")
    for motion in CAST_MOTIONS:  # check the result as the game will read it
        _, _, _, off, size = entries(out)[1][motion * 4]
        if bones_of(out[off:off + size]) != BONES:
            raise AssertionError(f"motion {motion}: wrong skeleton in the output")
    return out


KEYBLADE_BONES = 12
KEYBLADES = ("R", "L")  # his Keyblades play W_EX010_RX_BTLF_R / _L.mset (weapon +0x158 of both)


def keyblade_anb(master_kb_anb):
    """Master Form's Keyblade motion with its trigger data cut off (the trigger row empty at the end, as in Sora's own
    Keyblade casts): Master Form's Keyblades hit during a cast (range 10, attacks 1065-1099), trail (12) and sound (frame
    8); Sora's Keyblades have no triggers in their casts, so his play the way Sora's do."""
    rows = entries(master_kb_anb)[1]
    index = next((i for i, r in enumerate(rows) if r[0] == TRIGGERS), None)
    if index is None:
        raise ValueError("the Keyblade motion has no trigger row")
    kind, flag, name, off, size = rows[index]
    if not size:
        return master_kb_anb  # already none (Master Form's right Keyblade in some casts)
    if any(r[3] > off for r in rows if r[4]) or off + size != len(master_kb_anb):
        raise ValueError("the Keyblade motion's triggers are not its last entry")
    out = bytearray(master_kb_anb[:off])
    struct.pack_into(ROW_FMT, out, ROW * (1 + index), kind, flag, name, off, 0)
    return bytes(out)


def _set_cast_rows(target, make, what):
    """target with each cast row set to make(motion) -> (name, data), appended 16-aligned; the cast rows must be DUMM."""
    rows = entries(target)[1]
    taken = [i for i in CAST_ROWS if i < len(rows) and rows[i][2] != b"DUMM"]
    if len(rows) < CAST_ROWS.stop or taken:
        raise ValueError(f"{what}: the cast rows are not empty ({taken[:4]}...): use the original, not a built set")
    out = bytearray(target)
    for motion in CAST_MOTIONS:
        name, data = make(motion)
        out += bytes((16 - len(out) % 16) % 16)
        at = len(out)
        out += data
        struct.pack_into(ROW_FMT, out, ROW * (1 + motion * 4), ANB, 0, name, at, len(data))
    return bytes(out)


def build_keyblade(target, master_kb):
    """One of his Keyblades' motion sets (W_EX010_RX_BTLF_R / _L) with Master Form's Keyblade casts (TRIF_R / _L)."""
    def make(motion):
        name, kb = _row_anb(master_kb, motion * 4, "Master Form's Keyblade set")
        if bones_of(kb) != KEYBLADE_BONES:
            raise ValueError(f"motion {motion}: Master Form's Keyblade motion is not on the {KEYBLADE_BONES}-bone rig")
        return name, keyblade_anb(kb)
    out = _set_cast_rows(target, make, "his Keyblade's set")
    for motion in CAST_MOTIONS:
        _, _, _, off, size = entries(out)[1][motion * 4]
        if bones_of(out[off:off + size]) != KEYBLADE_BONES:
            raise AssertionError(f"motion {motion}: wrong Keyblade skeleton in the output")
    return out


def write_keyblades(obj, game_obj=None):
    """Write his two Keyblades' sets (the game's W_EX010_RX_BTLF_R / _L with Master Form's Keyblade casts) into obj."""
    game_obj = Path(game_obj or GAME_OBJ)
    written = []
    for side in KEYBLADES:
        out = build_keyblade((game_obj / f"W_EX010_RX_BTLF_{side}.mset").read_bytes(),
                             (game_obj / f"W_EX010_TRIF_{side}.mset").read_bytes())
        target = Path(obj) / f"W_EX010_RX_BTLF_{side}.mset"
        target.write_bytes(out)
        written.append(target)
    return written


def report(sora, master):
    """One line per cast motion: what it takes from where, and how much each piece is stretched."""
    lines = []
    for motion in CAST_MOTIONS:
        mname, master_anb = _row_anb(master, motion * 4, "Master Form's set")
        sname, sora_anb = _row_anb(sora, motion * 4, "Sora's set")
        mf, me = _times(master_anb, motion)
        sf, se = _times(sora_anb, motion)
        before = mf / sf if sf else 0.0
        after = (me - mf) / max(1, se - sf)
        lines.append(f"motion {motion}: {mname.decode()} (release {mf} of {me}) with {sname.decode()}'s triggers "
                     f"(release {sf} of {se}): x{before:.2f} before, x{after:.2f} after")
    return lines


def refresh_manifest(out):
    """tools/import_dual_roxas.py's P_CX500-manifest.json (beside obj/) records every file's size and hash: keep the
    motion set's entry true to the built file (a no-op when there is no manifest or no entry)."""
    import hashlib
    import json
    out = Path(out)
    manifest = out.parent.parent / "P_CX500-manifest.json"
    if not manifest.is_file():
        return
    data = json.loads(manifest.read_text(encoding="utf-8"))
    blob = out.read_bytes()
    for entry in data.get("files", []):
        if entry.get("path") == f"obj/{out.name}":
            entry["size"], entry["sha256"] = len(blob), hashlib.sha256(blob).hexdigest()
            entry["casts"] = "tools/make_dual_spells.py (Master Form's animations, Sora's timing)"
    manifest.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--kite", type=Path, default=KITE_MSET, help="Kite's original motion set (his obj/P_EX100.mset)")
    ap.add_argument("--game-obj", type=Path, default=GAME_OBJ, help="the game's extracted obj folder")
    ap.add_argument("--out", type=Path, default=OUT)
    a = ap.parse_args()
    sora = (a.game_obj / "P_EX100.mset").read_bytes()
    master = (a.game_obj / "P_EX100_TRIF.mset").read_bytes()
    out = build(a.kite.read_bytes(), sora, master)
    for line in report(sora, master):
        print(line)
    a.out.parent.mkdir(parents=True, exist_ok=True)
    a.out.write_bytes(out)
    refresh_manifest(a.out)
    print(f"{a.out}: {len(entries(out)[1])} rows, {len(out)} bytes ({len(CAST_MOTIONS)} casts)")
    for target in write_keyblades(a.out.parent, a.game_obj):
        print(f"{target}: his Keyblade's set with Master Form's Keyblade casts (no triggers)")


if __name__ == "__main__":
    main()
