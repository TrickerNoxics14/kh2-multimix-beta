"""Dual-wield Roxas on Sora's skeleton.

py -3 tools/make_dual_roxas_rig.py [--install] [--output <runtime/mod/kh2>]

Kite's models and motions (KH2COOP_DUAL_ROXAS_MOD) are on Roxas's 229-bone rig (the game's P_EX110_BTLF). Every other
animation the game plays on the player is made for Sora's 228-bone rig: his casts (Master Form's, tools/make_dual_spells.py),
the motions his own set lacks (Sora's, body_motion.cpp's composite), cutscenes and field events, Limits, summons,
reaction commands. On Roxas's bones those draw a broken body (casts, idle, cutscenes). Both rigs are
one template with the same bind pose for the body's joints (140 of his bones have a Sora bone with the same bind matrix),
so here:
  1. each of his models (P_EX100 and the _NM / _TR / _WI / _XM worlds) is moved onto that Sora model's skeleton
     (tools/riku_skin rebone: his mesh and textures, Sora's skeleton, bone data, shadow and hit spheres);
  2. his 43 motions are carried onto Sora's skeleton (tools/riku_session roxas: baked with the game's animation code,
     every twin joint's rotation and position), each played back on the converted model as a check;
  3. his motion set is his own with those rows, plus his casts (Master Form's on Sora's timing, make_dual_spells.build);
  4. his effects files are the regular Roxas look's (P_CX100<world>.a.us: Sora's effects, which name Sora's bones, with
     Roxas's HUD face) and their HD textures.
Writes to build/dual_roxas_sora/out/obj (and remastered/); --install copies them into the mod folder after backing up what
they replace (coop-anything/local/backups/dual_roxas_roxas_rig_<time>/) and updates P_CX500-manifest.json.
"""
import argparse
import hashlib
import json
import re
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parent
WORKSPACE = ROOT.parent
sys.path.insert(0, str(TOOLS))
import make_dual_spells  # noqa: E402
import bar_compact  # noqa: E402
from make_mset import ANB, ROW, ROW_FMT, bones_of, entries  # noqa: E402

PREFIX = "P_CX500"
WORLDS = ("", "_NM", "_TR", "_WI", "_XM")
SORA_BONES, ROXAS_BONES = 228, 229
BUILD = ROOT / "build" / "dual_roxas_sora"
MAX_PLAYED_ERROR = 2.0  # model units: the converted motions played back on the converted model, against his own poses


def dotnet_tool(project_dir: Path, dll: Path, out_dir=None) -> list:
    """Build a C# tool (quiet) and give the command line that runs it."""
    cmd = ["dotnet", "build", str(project_dir), "-c", "Release", "-v", "q", "-nologo"]
    if out_dir:
        cmd += ["-o", str(out_dir)]
    subprocess.run(cmd, check=True, capture_output=True)
    return ["dotnet", str(dll)]


def set_rows(target: bytes, rows: dict) -> bytes:
    """target (a motion set) with each row index in `rows` set to that ANB, appended 16-aligned; name, kind and flag kept.
    A size-0 row that pointed at a replaced row's data points at the new data too, DUMM placeholders included (Kite's 780
    point at rows 0 and 4; left on the old data they would keep 970 KB of it in the file). The old data is left in
    place: bar_compact.compact() drops it once nothing points at it."""
    table = entries(target)[1]
    out = bytearray(target)
    old_offsets = {table[i][3]: i for i in rows}
    placed = {}
    for i, data in sorted(rows.items()):
        kind, flag, name, off, size = table[i]
        if kind != ANB or not size:
            raise ValueError(f"row {i} is not a filled ANB row")
        out += bytes((16 - len(out) % 16) % 16)
        at = len(out)
        out += data
        struct.pack_into(ROW_FMT, out, ROW * (1 + i), kind, flag, name, at, len(data))
        placed[i] = at
    for i, (kind, flag, name, off, size) in enumerate(table):
        if i not in rows and size == 0 and off in old_offsets:
            struct.pack_into(ROW_FMT, out, ROW * (1 + i), kind, flag, name, placed[old_offsets[off]], 0)
    return bytes(out)


def problems(obj: Path) -> list:
    """What is wrong with dual-wield Roxas's files in obj (empty: all on Sora's skeleton); used by make_installer.py."""
    out = []
    mset = obj / f"{PREFIX}.mset"
    if not mset.is_file():
        return [f"missing obj/{PREFIX}.mset"]
    blob = mset.read_bytes()
    wrong = [i for i, r in enumerate(entries(blob)[1]) if r[0] == ANB and r[4] and r[2] != b"DUMM"
             and bones_of(blob[r[3]:r[3] + r[4]]) not in (SORA_BONES,)]
    if wrong:
        out.append(f"obj/{PREFIX}.mset has {len(wrong)} rows not on Sora's {SORA_BONES}-bone skeleton (first {wrong[:5]})")
    for w in WORLDS:
        model = obj / f"{PREFIX}{w}.mdlx"
        if not model.is_file():
            out.append(f"missing obj/{model.name}")
            continue
        bones = model_bones(model)
        if bones != SORA_BONES:
            out.append(f"obj/{model.name} has {bones} bones, not Sora's {SORA_BONES} (run tools/make_dual_roxas_rig.py)")
    return out


def model_bones(path: Path) -> int:
    """The bone count of a .mdlx's model entry (type 4): u16 at +0x10 after the entry's 0x90 reserved bytes."""
    blob = path.read_bytes()
    for kind, flag, name, off, size in entries(blob)[1]:
        if kind == 4 and size:
            return struct.unpack_from("<H", blob, off + 0x90 + 0x10)[0]
    return -1


def build(kite: Path, game_obj: Path, mod_obj: Path, out: Path) -> dict:
    """Make every file under out/obj and out/remastered/obj; returns a report."""
    skin = dotnet_tool(TOOLS / "riku_skin" / "RikuSkin.csproj", ROOT / "build" / "riku_skin" / "riku_skin.dll", ROOT / "build" / "riku_skin")
    session = dotnet_tool(TOOLS / "riku_session" / "RikuSession.csproj",
                          TOOLS / "riku_session" / "bin" / "Release" / "net9.0" / "riku_session.dll")
    obj = out / "obj"
    if out.exists():
        shutil.rmtree(out)
    obj.mkdir(parents=True)
    report = {"models": [], "effects": []}
    for w in WORLDS:
        src = kite / "obj" / f"P_EX100{w}.mdlx"
        if not src.is_file():
            raise SystemExit(f"Kite's mod has no obj/{src.name}")
        r = subprocess.run(skin + ["rebone", str(src), str(game_obj / f"P_EX100{w}.mdlx"), str(obj / f"{PREFIX}{w}.mdlx")],
                           check=True, capture_output=True, text=True)
        report["models"].append(r.stdout.strip())
    motions = out / "motions"
    r = subprocess.run(session + ["roxas", "--src-mdlx", str(kite / "obj" / "P_EX100.mdlx"), "--src-mset",
                                  str(kite / "obj" / "P_EX100.mset"), "--out-dir", str(motions), "--obj", str(game_obj),
                                  "--check-mdlx", str(obj / f"{PREFIX}.mdlx")], check=True, capture_output=True, text=True)
    last = r.stdout.strip().splitlines()[-1]
    m = re.search(r"converted (\d+) rows .*played back ([\d.]+) units", last)
    if not m or float(m.group(2)) > MAX_PLAYED_ERROR:
        raise SystemExit(f"the motions did not convert well enough: {last}")
    report["motions"] = last
    rows = {int(p.stem.split("_")[1]): p.read_bytes() for p in sorted(motions.glob("row_*.anb"))}
    kite_set = (kite / "obj" / "P_EX100.mset").read_bytes()
    left = [i for i, row in enumerate(entries(kite_set)[1]) if row[0] == ANB and row[4] and row[2] != b"DUMM"
            and bones_of(kite_set[row[3]:row[3] + row[4]]) == ROXAS_BONES and i not in rows]
    if left:
        raise SystemExit(f"rows of his set not converted: {left}")
    carried = set_rows(kite_set, rows)
    mset = make_dual_spells.build(carried, (game_obj / "P_EX100.mset").read_bytes(), (game_obj / "P_EX100_TRIF.mset").read_bytes())
    # The game loads the set whole: the rows replaced above and each converted row's old animation would still take
    # file-heap room (4.48 MB instead of about 2.4; a copy of him then has no room for its Drive Form body).
    mset = bar_compact.compact(mset)
    (obj / f"{PREFIX}.mset").write_bytes(mset)
    for w in WORLDS:
        aus = mod_obj / f"P_CX100{w}.a.us"
        if not aus.is_file():
            raise SystemExit(f"the regular Roxas look has no {aus.name} (install it first)")
        shutil.copyfile(aus, obj / f"{PREFIX}{w}.a.us")
        hd = mod_obj.parent / "remastered" / "obj" / f"P_CX100{w}.a.us"
        files = sorted(p for p in hd.glob("*.dds")) if hd.is_dir() else []
        for f in files:
            dest = out / "remastered" / "obj" / f"{PREFIX}{w}.a.us" / f.name
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(f, dest)
        report["effects"].append(f"{PREFIX}{w}.a.us = P_CX100{w}.a.us ({len(files)} HD textures)")
    found = problems(obj)
    if found:
        raise SystemExit("the built files are not right: " + "; ".join(found))
    return report


def install(out: Path, mod: Path) -> dict:
    """Copy the built files into the mod folder (mod = <mod_path>/kh2), after backing up every file they replace (and
    clearing the effects' HD folders they refill); P_CX500-manifest.json is brought up to date."""
    stamp = time.strftime("%Y%m%d-%H%M%S")
    backup = WORKSPACE / "coop-anything" / "local" / "backups" / f"dual_roxas_roxas_rig_{stamp}"
    plan = [(p, mod / p.relative_to(out)) for p in sorted(out.rglob("*")) if p.is_file() and not p.is_relative_to(out / "motions")]
    hd_dirs = {d.parent for _, d in plan if d.parent.name.endswith(".a.us") and "remastered" in d.parts}
    old = [d for _, d in plan if d.exists()] + [f for h in hd_dirs if h.is_dir() for f in h.glob("*") if f.is_file()]
    for f in sorted(set(old)):
        dest = backup / f.relative_to(mod)
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(f, dest)
    for h in hd_dirs:
        if h.is_dir():
            for f in h.glob("*"):
                if f.is_file():
                    f.unlink()
    for s, d in plan:
        d.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(s, d)
    manifest = mod / f"{PREFIX}-manifest.json"
    data = json.loads(manifest.read_text(encoding="utf-8")) if manifest.is_file() else {"prefix": PREFIX, "files": []}
    rel = {d.relative_to(mod).as_posix() for _, d in plan}
    keep = [e for e in data.get("files", []) if e.get("path") not in rel and not (
        any(e.get("path", "").startswith(f"remastered/obj/{h.name}/") for h in hd_dirs))]
    for s, d in plan:
        blob = d.read_bytes()
        keep.append({"path": d.relative_to(mod).as_posix(), "source": "tools/make_dual_roxas_rig.py (Sora's skeleton)",
                     "size": len(blob), "sha256": hashlib.sha256(blob).hexdigest()})
    data["files"] = keep
    data["rig"] = "sora (tools/make_dual_roxas_rig.py)"
    manifest.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
    return {"installed": len(plan), "backed_up": len(set(old)), "backup": str(backup)}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--output", type=Path, default=WORKSPACE / "runtime" / "mod" / "kh2")
    ap.add_argument("--install", action="store_true", help="copy the result into the mod folder (with a backup)")
    a = ap.parse_args()
    mod = a.output.resolve()
    report = build(make_dual_spells.KITE_MOD, make_dual_spells.GAME_OBJ, mod / "obj", BUILD / "out")
    print(json.dumps(report, indent=1))
    if a.install:
        print(json.dumps(install(BUILD / "out", mod), indent=1))


if __name__ == "__main__":
    main()
