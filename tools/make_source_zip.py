"""The source code that goes next to the public beta (GPL-3.0): dist/KH2-Multimix-Source.zip.

Usage: py -3 tools/make_source_zip.py [--beta-dll build/local-beta/kh2coop.dll]

Whoever gets the program must be able to get the code it was made from, and to build it. So the zip holds src/dll as it is on
disk (the build id is a hash of those bytes: the same bytes give a DLL that joins the same parties), the build script, the
programs that make the generated headers and the mod's own files, the installer's scripts and the license. No history, no
notes, no tests, and nothing of the game.

It is not written when a file is changed but not committed, when the beta DLL was built from other code, or when a file holds
a trace of a person: this PC's names, a user folder, an e-mail or IP address, a Steam ID, or a word from the file named by
KH2COOP_PRIVATE_WORDS (one a line, kept outside the repository).
"""
import argparse
import ast
import getpass
import os
import pathlib
import re
import socket
import subprocess
import sys
import zipfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import beta_texts  # noqa: E402

TOP = "KH2-Multimix-Source"
FOLDERS = ("src/dll/", "tools/installer/", "tools/openkh_package/")
FILES = ("LICENSE", "tools/build_local.ps1", "tools/offsets.json", "tools/session_settings_classes.txt")
SCRIPTS = ("gen_offsets", "gen_session_settings_keys", "gen_trap_names", "gen_freed_actor_calls", "build_keyblade_data", "make_mset",
           "make_title_label", "make_roxas_voice", "make_watch_bar", "make_lobby_poses", "make_lobby_figures", "make_installer",
           "make_openkh_mod", "make_source_zip")
LEFT_OUT = ("tools/installer/PLAYTEST.txt",)  # the full version's installer brings it along
NOTES = "VERIFIED_OFFSETS.md"
README = """Kingdom Hearts 2: Multimix, {version}: source code
{line}

This is the code the beta (build {build}) was made from.

License: GPL-3.0-or-later, see LICENSE. You may use, change and share it under the same license.
Multimix started on 2026-10-29 as a fork of an open-source GPL-3.0 project and has been almost completely rewritten since.
Made by TrickerNoxics14 with contributors.

Building the DLL (Windows)
1. Install the "Desktop development with C++" part of Visual Studio or of its Build Tools.
2. In PowerShell, in this folder:  powershell -ExecutionPolicy Bypass -File tools\\build_local.ps1 -Beta
3. build\\local-beta\\kh2coop.dll is the mod. Put it in place of the one in your install.
Only DLLs of the same code can play together. After a change, everyone in the party needs your build.

What is where
src\\dll                      the mod
tools\\gen_*.py               make the generated headers (offsets.hpp from {notes}, and so on)
tools\\make_*.py              make the mod's own files and the two downloads. They read your own copy of the game.
tools\\installer              the installer's scripts and the licenses of the parts it brings along

Not in here: anything from the game itself, and the character skins, which belong to their authors.

Unofficial fan project. Kingdom Hearts belongs to Square Enix and Disney.
"""


def git(*args):
    return subprocess.run(["git", *args], cwd=ROOT, capture_output=True, text=True, encoding="utf-8", check=True).stdout


def with_imports(names):
    """The scripts and every other script of ours they need."""
    out, todo = set(), list(names)
    while todo:
        name = todo.pop()
        path = ROOT / "tools" / f"{name}.py"
        if name in out or not path.exists():
            continue
        out.add(name)
        for node in ast.walk(ast.parse(path.read_text(encoding="utf-8"))):
            if isinstance(node, ast.Import):
                todo += [a.name for a in node.names]
            elif isinstance(node, ast.ImportFrom) and node.module:
                todo.append(node.module)
    return sorted(out)


def address_table():
    """The lines of the address notes that gen_offsets.py reads, with their headings; the research around them and the days
    it was done stay out."""
    kept, part = [], ""
    for line in (ROOT / NOTES).read_text(encoding="utf-8").splitlines():
        if line.startswith("#"):
            part = "G" if line.startswith("## G.") else "C" if line.startswith("### Fields of `actor`") else ""
            if part:
                kept += ["", line]
        elif (part == "G" and line.startswith("- `exe+0x")) or (part == "C" and line.startswith("- `actor+")):
            line = re.sub(r"\s*\b20\d\d-\d\d-\d\d(, F\d+)?\.?$", "", line)
            kept.append(re.sub(r"\s*\b20\d\d-\d\d-\d\d( \d\d:\d\d)?", "", line))
    return "# The addresses and fields the mod uses (tools/gen_offsets.py reads this)\n" + "\n".join(kept) + "\n"


def traces():
    user, words = getpass.getuser(), []
    extra = os.environ.get("KH2COOP_PRIVATE_WORDS")
    if extra:
        words = [w.strip() for w in pathlib.Path(extra).read_text(encoding="utf-8").splitlines() if w.strip()]
    named = "|".join(re.escape(w) for w in {user, user.replace("-", " "), socket.gethostname()})
    return {
        "a name of this PC": re.compile(named, re.I),
        "a private word": re.compile(r"\b(?:" + "|".join(map(re.escape, words)) + r")\b", re.I) if words else re.compile(r"(?!)"),
        "a user folder": re.compile(r"[A-Z]:[\\/]+Users[\\/]+(?!Name\b)\w", re.I),
        "an e-mail address": re.compile(r"[\w.+-]{3,}@[\w-]{2,}\.(?:com|net|org|ae|io|gg)\b"),
        "a Steam ID": re.compile(r"\b7656119\d{10}\b"),
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--beta-dll", type=pathlib.Path, default=ROOT / "build" / "local-beta" / "kh2coop.dll")
    a = ap.parse_args()
    listed = git("ls-files").splitlines()
    names = [f for f in listed if (f in FILES or f.startswith(FOLDERS)) and f not in LEFT_OUT] + [f"tools/{n}.py" for n in with_imports(SCRIPTS)]
    problems = [f"{f} is not in the repository" for f in names if f not in listed]
    problems += [f"changed but not committed: {line[3:]}" for line in git("status", "--porcelain", "--", *names, "src/dll", NOTES).splitlines()]
    said = subprocess.run(["powershell", "-NoProfile", "-File", str(ROOT / "tools" / "build_local.ps1"), "-Beta", "-PrintBuildId"],
                          capture_output=True, text=True, check=True).stdout
    build = re.search(r"0x([0-9a-f]{8})", said)[1]
    if not a.beta_dll.exists() or bytes.fromhex(build)[::-1] not in a.beta_dll.read_bytes():
        problems.append(f"{a.beta_dll} was not built from this code (build {build})")

    version = beta_texts.version()
    head = f"Kingdom Hearts 2: Multimix, {version}: source code"
    held = {f: (ROOT / f).read_bytes() for f in names}
    held[NOTES] = address_table().encode("utf-8")
    held["README.txt"] = README.format(version=version, line="=" * len(head), build=build, notes=NOTES).replace("\n", "\r\n").encode("utf-8")
    for f, data in held.items():
        if f.endswith(".png"):
            continue
        text = data.decode("utf-8", errors="replace")
        for what, rx in traces().items():
            for m in rx.finditer(text):
                problems.append(f"{what} in {f}:{text.count(chr(10), 0, m.start()) + 1}")
    if problems:
        print("\n".join(problems[:40]))
        sys.exit(f"{len(problems)} problem(s): no source zip")
    out = ROOT / "dist" / f"{TOP}.zip"
    out.parent.mkdir(exist_ok=True)
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        for f in sorted(held):
            z.writestr(zipfile.ZipInfo(f"{TOP}/{f}", (2026, 1, 1, 0, 0, 0)), held[f], zipfile.ZIP_DEFLATED)
    print(f"{out}: {len(held)} files, {out.stat().st_size / 1e6:.1f} MB, build {build}")


if __name__ == "__main__":
    main()
