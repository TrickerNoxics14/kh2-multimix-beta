"""Make Endless Void's model and menu-picture files in the mod folder.

py -3 tools/make_endless_void_files.py [--mod DIR]

While there is no game model for it, the model is a stand-in: Oathkeeper's files (W_EX010_10,
item 42, clearly unlike the Kingdom Key) copied under the new name W_EX010_S0, with their HD folders. The menu
picture (item 360) is the family drawing fitted into a square: a 128x128 8-bit swizzled IMGD made by OpenKH's
ImgTool (the game's own picture format, header identical to item-011.imd) plus the 512x512 BGRA32 HD DDS.
Image work goes through .NET System.Drawing in PowerShell, so it needs no Python image package.
"""
import argparse
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

# PowerShell 7 when there is one, else Windows PowerShell (System.Drawing works in both; asking for pwsh alone fails
# with 'the system cannot find the file' on a PC without it).
POWERSHELL = shutil.which("pwsh") or "powershell"

TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
from game_files import EXTRACTED, OPENKH_APPS  # noqa: E402

WORKSPACE = TOOLS.parent.parent
MOD = WORKSPACE / "runtime" / "mod" / "kh2"
IMGTOOL = OPENKH_APPS / "OpenKh.Command.ImgTool.exe"
CONCEPT = WORKSPACE / "keyblades" / "endless_void" / "concept.png"
STAND_IN = "W_EX010_10"
MODEL = "W_EX010_S0"
PICTURE = 360
HD_TEMPLATE = EXTRACTED / "remastered" / "itempic" / "item-011.imd" / "-0.dds"   # stock 512x512 BGRA32 header
PICTURE_SIZE, HD_SIZE, HD_BYTES = 128, 512, 1048704

MODEL_FILES = [f"obj/{MODEL}.mdlx", f"obj/{MODEL}.a.us", f"remastered/obj/{MODEL}.mdlx/-0.dds"]
PICTURE_FILES = [f"itempic/item-{PICTURE}.imd", f"remastered/itempic/item-{PICTURE}.imd/-0.dds"]
# paths the installer copies (folders end with '/')
SHIP = [f"obj/{MODEL}.mdlx", f"obj/{MODEL}.a.us", f"remastered/obj/{MODEL}.mdlx/", f"remastered/obj/{MODEL}.a.us/",
        f"itempic/item-{PICTURE}.imd", f"remastered/itempic/item-{PICTURE}.imd/"]

_FIT_PS = r"""
Add-Type -AssemblyName System.Drawing
$src = [System.Drawing.Image]::FromFile($args[0])
foreach ($spec in @(@($args[1], [int]$args[2], ''), @($args[3], [int]$args[4], $args[5]))) {
  $size = $spec[1]
  $bmp = New-Object System.Drawing.Bitmap -ArgumentList $size, $size, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
  $g = [System.Drawing.Graphics]::FromImage($bmp)
  $g.Clear([System.Drawing.Color]::Transparent)
  $g.InterpolationMode = 'HighQualityBicubic'
  $scale = [Math]::Min($size / $src.Width, $size / $src.Height)
  $w = [int]($src.Width * $scale); $h = [int]($src.Height * $scale)
  $g.DrawImage($src, [int](($size - $w) / 2), [int](($size - $h) / 2), $w, $h)
  $g.Dispose()
  $bmp.Save($spec[0], [System.Drawing.Imaging.ImageFormat]::Png)
  if ($spec[2]) {
    $rect = New-Object System.Drawing.Rectangle 0, 0, $size, $size
    $bits = $bmp.LockBits($rect, 'ReadOnly', ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb))
    $raw = New-Object byte[] ($size * $size * 4)
    [System.Runtime.InteropServices.Marshal]::Copy($bits.Scan0, $raw, 0, $raw.Length)
    $bmp.UnlockBits($bits)
    [System.IO.File]::WriteAllBytes($spec[2], $raw)
  }
  $bmp.Dispose()
}
$src.Dispose()
"""


def _bar_types(data: bytes) -> set:
    count = struct.unpack_from("<I", data, 4)[0]
    return {struct.unpack_from("<H", data, 16 + 16 * i)[0] for i in range(count)}


def _picture(png_source: Path, mod_dir: Path) -> None:
    with tempfile.TemporaryDirectory(prefix="kh2_evpic_") as t:
        t = Path(t)
        small, big, raw = t / "item.png", t / "item_hd.png", t / "item_hd.bgra"
        script = t / "fit.ps1"
        script.write_text(_FIT_PS, encoding="utf-8")
        subprocess.run([POWERSHELL, "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File", str(script), str(png_source),
                        str(small), str(PICTURE_SIZE), str(big), str(HD_SIZE), str(raw)], check=True,
                       capture_output=True)
        imd = mod_dir / f"itempic/item-{PICTURE}.imd"
        imd.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run([str(IMGTOOL), "imd", str(small), "-o", str(imd), "-b", "8", "-s"], check=True,
                       capture_output=True)
        dds = mod_dir / f"remastered/itempic/item-{PICTURE}.imd/-0.dds"
        dds.parent.mkdir(parents=True, exist_ok=True)
        header = HD_TEMPLATE.read_bytes()[:128]
        dds.write_bytes(header + raw.read_bytes())


_RAW_PS = r"""
Add-Type -AssemblyName System.Drawing
$src = [System.Drawing.Image]::FromFile($args[0])
$w = [int]$args[1]; $h = [int]$args[2]
$bmp = New-Object System.Drawing.Bitmap -ArgumentList $w, $h, ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.InterpolationMode = 'HighQualityBicubic'
$g.DrawImage($src, 0, 0, $w, $h)
$g.Dispose()
$rect = New-Object System.Drawing.Rectangle 0, 0, $w, $h
$bits = $bmp.LockBits($rect, 'ReadOnly', ([System.Drawing.Imaging.PixelFormat]::Format32bppArgb))
$raw = New-Object byte[] ($w * $h * 4)
[System.Runtime.InteropServices.Marshal]::Copy($bits.Scan0, $raw, 0, $raw.Length)
$bmp.UnlockBits($bits)
[System.IO.File]::WriteAllBytes($args[3], $raw)
$bmp.Dispose(); $src.Dispose()
"""
RIKU_SKIN = TOOLS / "riku_skin"
BUILD = TOOLS.parent / "build" / "riku_skin"
MODEL_FILES_IN = ("endless_void_game.obj", "endless_void_game.png", "endless_void_menu.png")
HD_MODEL_SIZE = (1024, 512)   # the stock W_EX010_10's HD texture: 1024x512 BGRA32, 2097280 bytes with its header


def _raw_bgra(png: Path, width: int, height: int) -> bytes:
    with tempfile.TemporaryDirectory(prefix="kh2_evraw_") as t:
        t = Path(t)
        script, raw = t / "raw.ps1", t / "img.bgra"
        script.write_text(_RAW_PS, encoding="utf-8")
        subprocess.run([POWERSHELL, "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File", str(script), str(png), str(width),
                        str(height), str(raw)], check=True, capture_output=True)
        return raw.read_bytes()


def _riku_skin() -> list:
    subprocess.run(["dotnet", "build", str(RIKU_SKIN / "RikuSkin.csproj"), "-c", "Release", "-o", str(BUILD), "-v", "q",
                    "-nologo"], check=True, capture_output=True)
    return ["dotnet", str(BUILD / "riku_skin.dll")]


def make(mod_dir: Path, source: str = "stand-in", model_dir: Path | None = None) -> None:
    """Write the model files and the picture into mod_dir. source 'stand-in' copies Oathkeeper's files under the
    new name; 'model' converts the game model in model_dir: its OBJ on
    Oathkeeper's skeleton and collision (tools/riku_skin weapon), its 1024x512 texture as the HD texture, its menu
    render as the picture. The effects file (.a.us: trail, sounds) stays Oathkeeper's in both."""
    mod_dir = Path(mod_dir)
    if source not in ("stand-in", "model"):
        raise ValueError(f"unknown source {source!r}")
    obj = mod_dir / "obj"
    obj.mkdir(parents=True, exist_ok=True)
    for ext in ("mdlx", "a.us"):
        shutil.copyfile(EXTRACTED / "original" / "obj" / f"{STAND_IN}.{ext}", obj / f"{MODEL}.{ext}")
    for ext in ("mdlx", "a.us"):
        dest = mod_dir / "remastered" / "obj" / f"{MODEL}.{ext}"
        if dest.exists():
            shutil.rmtree(dest)
        shutil.copytree(EXTRACTED / "remastered" / "obj" / f"{STAND_IN}.{ext}", dest)
    if source == "stand-in":
        _picture(CONCEPT, mod_dir)
        return
    model_dir = Path(model_dir)
    missing = [n for n in MODEL_FILES_IN if not (model_dir / n).is_file()]
    if missing:
        raise FileNotFoundError(f"the game model in {model_dir} lacks {', '.join(missing)}")
    subprocess.run(_riku_skin() + ["weapon", str(EXTRACTED / "original" / "obj" / f"{STAND_IN}.mdlx"),
                                   str(model_dir / "endless_void_game.obj"), str(obj / f"{MODEL}.mdlx")],
                   check=True, capture_output=True)
    hd = mod_dir / "remastered" / "obj" / f"{MODEL}.mdlx" / "-0.dds"
    header = hd.read_bytes()[:128]   # the stand-in's own 1024x512 BGRA32 header
    if struct.unpack_from("<II", header, 12) != (HD_MODEL_SIZE[1], HD_MODEL_SIZE[0]):
        raise ValueError(f"{STAND_IN}'s HD texture is not {HD_MODEL_SIZE[0]}x{HD_MODEL_SIZE[1]}")
    hd.write_bytes(header + _raw_bgra(model_dir / "endless_void_game.png", *HD_MODEL_SIZE))
    _picture(model_dir / "endless_void_menu.png", mod_dir)


def check(mod_dir: Path) -> list:
    """Every problem with the files in mod_dir; an empty list means they are all there and well-formed."""
    mod_dir = Path(mod_dir)
    problems = [f"missing {rel}" for rel in MODEL_FILES + PICTURE_FILES if not (mod_dir / rel).is_file()]
    if problems:
        return problems
    mdlx = (mod_dir / MODEL_FILES[0]).read_bytes()
    if mdlx[:4] != b"BAR\x01" or not _bar_types(mdlx) >= {4, 7, 23}:
        problems.append(f"{MODEL_FILES[0]} is not a model BAR (model, texture, collision)")
    if (mod_dir / MODEL_FILES[1]).read_bytes()[:4] != b"BAR\x01":
        problems.append(f"{MODEL_FILES[1]} is not a BAR")
    # its effects' HD textures (trail, sparks): shipped as a folder, so a missing one would be skipped silently
    if not any((mod_dir / "remastered" / "obj" / f"{MODEL}.a.us").glob("*.dds")):
        problems.append(f"missing remastered/obj/{MODEL}.a.us/ (its effects' HD textures)")
    imd = (mod_dir / PICTURE_FILES[0]).read_bytes()
    if imd[:4] != b"IMGD" or struct.unpack_from("<HH", imd, 28) != (PICTURE_SIZE, PICTURE_SIZE):
        problems.append(f"{PICTURE_FILES[0]} is not a {PICTURE_SIZE}x{PICTURE_SIZE} IMGD")
    dds = (mod_dir / PICTURE_FILES[1]).read_bytes()
    if len(dds) != HD_BYTES or dds[:4] != b"DDS " or struct.unpack_from("<II", dds, 12) != (HD_SIZE, HD_SIZE):
        problems.append(f"{PICTURE_FILES[1]} is not a {HD_SIZE}x{HD_SIZE} BGRA32 DDS")
    return problems


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--mod", type=Path, default=MOD)
    ap.add_argument("--source", choices=["stand-in", "model"],
                    help="default: the modeled Keyblade when its files are there, else the stand-in")
    ap.add_argument("--model-dir", type=Path, default=WORKSPACE / "keyblades" / "endless_void" / "game_model")
    a = ap.parse_args()
    if a.source is None:
        a.source = "model" if all((a.model_dir / n).is_file() for n in MODEL_FILES_IN) else "stand-in"
    make(a.mod, a.source, a.model_dir)
    problems = check(a.mod)
    for rel in SHIP:
        print(f"  {rel}")
    if problems:
        print("FAIL: " + "; ".join(problems))
        return 1
    print(f"Endless Void files ({a.source}) written to {a.mod}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
