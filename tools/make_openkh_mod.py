"""The OpenKH Mods Manager package: tools/make_installer.py makes it, dist/KH2-Multimix-OpenKH.zip, and with --beta the open
beta's, dist/KH2-Multimix-OpenKH-Beta.zip.

The beta package is the same tree with the beta DLL (build/local-beta/kh2coop.dll) in place of the normal one, WITHOUT the
files of playable Riku and dual-wield Roxas, of KKD over SS, of the Sephiroth rematch and of Endless Void, and without the three
whole data files and the five sys.bar files (tools/beta_removed_files.py says why: the game's own are used), with its own kh2coop_files.txt (so the DLL's install check
sees exactly what is in the zip) and its own words (tools/beta_texts.py). The beta's installer holds the same files.

The package is generated from the installer's own tree (files/mod/kh2) and the file list the installer
wrote (kh2coop_files.txt): nothing is hand-listed. Zip root: mod.yml, icon.png, preview.png, README_OpenKH.txt, the GPL
license, and every mod file at its mod/kh2-relative path (dll/kh2coop.dll, obj/..., remastered/..., voice/..., the list
kh2coop_files.txt byte for byte as the installer's, and the marker kh2coop_package.txt: "openkh", which makes the DLL's
notices say "press Build in Mods Manager" instead of "run Install.cmd again" (src/dll/install_check.cpp). The marker is not
in the list, so an installer player and an OpenKH player with the same release have the same mod-data id.

Mods Manager's Build copies each asset (method copy) into <openkh>/mod/kh2; Panacea loads <mod_path>/kh2/dll/*.dll. This
package does not ship Panacea or the game-folder files (DBGHELP.dll, kh2coop.ini): see README_OpenKH.txt.

kh2coop.ini is NOT in the package: every setting in the installer's kh2coop.ini (tools/coop_ini.py) equals the DLL's built-in
default (src/dll puppet.cpp, aggro.cpp, world_sync.cpp, load_barrier.cpp, avatar_link.cpp's compared-settings table, ...), the
file's connection line is empty, and the player's own settings file (kh2coop_player.ini) is written into the game folder, which
a Build never touches. So the file would change nothing, and the DLL would not find it in dll/ after a Build anyway.
"""
import hashlib
import pathlib
import re
import struct
import sys
import zipfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import beta_removed_files  # noqa: E402
import beta_texts  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parent.parent
ART = ROOT / "tools" / "openkh_package"
PACKAGE_NAME = "KH2-Multimix-OpenKH.zip"
BETA_PACKAGE_NAME = "KH2-Multimix-OpenKH-Beta.zip"
BETA_DLL = ROOT / "build" / "local-beta" / "kh2coop.dll"
MARKER_NAME = "kh2coop_package.txt"
MARKER_TEXT = b"openkh"
LIST_NAME = "kh2coop_files.txt"
INSTALLER_NAME = "KH2-Multimix-Installer"
BETA_INSTALLER_NAME = "KH2-Multimix-Beta-Installer"
MOD_PREFIX = "mod/kh2/"
ROOT_EXTRAS = ("mod.yml", "icon.png", "preview.png", "README_OpenKH.txt", "KH2-Multimix-LICENSE.txt")

TITLE = "Kingdom Hearts 2: Multimix"
AUTHOR = "TrickerNoxics14"
DESCRIPTION = ("Online co-op for Kingdom Hearts II Final Mix, 2 to 6 players. Steam version only; pre-release. "
               "Keep Kingdom Hearts 2: Multimix at the TOP of the mod list: it replaces whole data files (00objentry.bin, 03system.bin, "
               "07localset.bin), and a mod above it that has them too would replace them. Press Build after installing or updating. "
               "Research by co-developer JoaoVitorSCS1999 on Mods Manager and Panacea shaped this package.")

README = """Kingdom Hearts 2: Multimix for OpenKH Mods Manager (build {build})
==================================================================

This zip is for people who use OpenKH Mods Manager. It holds the same mod files as the installer (KH2-Multimix-Installer.zip),
taken from the same tree. If you do not use Mods Manager, use the installer: it does more (see below).

You need: KINGDOM HEARTS HD 1.5+2.5 ReMIX on Steam, up to date, and OpenKH Mods Manager set up for it (Panacea installed by
Mods Manager's own setup). The Epic Games Store version is not supported.

Steps
-----
1. Do NOT unzip this file. In Mods Manager choose Install a new mod (on the Mods tab) and pick this zip file,
   KH2-Multimix-OpenKH.zip. The mod appears as "Kingdom Hearts 2: Multimix".
2. Put Kingdom Hearts 2: Multimix at the TOP of the mod list (drag it, or use the arrows) and tick it. It replaces whole data files
   (00objentry.bin, 03system.bin, 07localset.bin). When two mods change the same file, the one nearer the top wins.
3. Press Build. Mods Manager copies the mod into its mod folder and the game loads it from there.
4. Start KH2 from Mods Manager (Build and Run) or from Steam as usual.
5. On the title screen press ONLINE (top left; Y on a controller, the O key on the keyboard) to host or join a party.
   Everyone in a party needs the same mod version. The in-game notice "Co-op files differ from another player's - use
   the same mod version" means a version differs: an installer player and an OpenKH player with the same release match.
6. After a Mods Manager or mod update, install the new zip over the old one (answer Yes to overwrite) and press Build again.
   If a notice says co-op files are missing, press Build.

What the installer has that this package does not
-------------------------------------------------
- the desktop shortcut and the "Start Kingdom Hearts 2 Multimix" launcher,
- the game version check (Mods Manager does not check which version of KH2 you have: Steam > right-click the game >
  Properties > Installed Files > Verify integrity of game files),
- Panacea itself (DBGHELP.dll and its dependencies folder): Mods Manager installs it. Do not put another loader in the game folder.
- the one-click Uninstall.cmd: untick or delete the mod in Mods Manager and press Build.

Logs
----
The logs (kh2coop_*.log) are in the folder "KH2 Coop logs" in the game folder. The newest 20 are kept, and a Build does not
touch them. After a crash the title screen names the log to send. A log holds game events: rooms, fights, menus, errors.
It holds no player names, no Steam IDs (only the last 4 digits, to tell players apart), no public IP addresses and
no Windows user name. Do not post logs from earlier versions, the settings files (.ini) or crash dumps (.dmp): those can hold
private things.
Your own settings (kh2coop_player.ini) and your co-op saves are in the game folder and stay.

Privacy
-------
The mod has no server, no website, no account, no updater and no usage tracking. Your game talks only to the players in your
party, through Steam or your own network. A party listed in Public Parties shows your Steam name and its
characters to people who search; strangers in it do not see your address.

Credits
-------
Kingdom Hearts 2: Multimix is free software (GPL-3.0-or-later): KH2-Multimix-LICENSE.txt. Made by TrickerNoxics14 with contributors.
OpenKH (https://github.com/OpenKH/OpenKh, Apache-2.0) is the mod loader and Mods Manager. JoaoVitorSCS1999's research
on Mods Manager and Panacea (https://github.com/JoaoVitorSCS1999/KH-Modding-Workspace) shaped this package.
Kingdom Hearts belongs to Square Enix and Disney; this fan project is unofficial.
"""


def beta_removed(rel):
    """True for a path (relative to mod/kh2, with /) that the beta does not ship: playable Riku (P_CX400*, limit/us/riku_cx.bar,
    his voice banks), dual-wield Roxas (P_CX500* and the Keyblades W_EX010_RX*, which only he plays), KKD over SS (W_EX010_30*, its
    picture), the Sephiroth rematch's files, the whole data files 00objentry.bin / 03system.bin / 07localset.bin and the five
    msg/<lang>/sys.bar (the patched copies: the beta uses the game's own, see tools/beta_removed_files.py) and Endless Void (its
    rows live in those tables), and the one-Keyblade Roxas's own moves (P_CX100.mset, P_CX100_KEY.mset). His look (P_CX100),
    the KH3 clothes (P_CX200) and the KH1 clothes (P_CX300) stay."""
    return beta_removed_files.beta_removed(rel)


def yaml_quote(text):
    """A YAML double-quoted scalar: backslash and quote escaped; every path here is plain printable ASCII."""
    if not re.fullmatch(r"[\x20-\x7e]*", text):
        raise ValueError(f"not plain ASCII, will not put it in mod.yml: {text!r}")
    return '"' + text.replace("\\", "\\\\").replace('"', '\\"') + '"'


def make_mod_yml(asset_paths, beta=False, twins=None):
    """One copy asset per stored file; `twins` ({path: the stored path with the same bytes}) become its `multi` targets."""
    lines = [f"title: {yaml_quote(beta_texts.TITLE if beta else TITLE)}", f"originalAuthor: {yaml_quote(AUTHOR)}",
             f"description: {yaml_quote(beta_texts.description() if beta else DESCRIPTION)}", "assets:"]
    twins = twins or {}
    extra = {}
    for path, stored in sorted(twins.items()):
        extra.setdefault(stored, []).append(f"{{name: {yaml_quote(path)}}}")
    for path in asset_paths:
        if path in twins:
            continue
        q = yaml_quote(path)
        multi = f", multi: [{', '.join(extra[path])}]" if path in extra else ""
        lines.append(f"- {{name: {q}, method: copy, source: [{{name: {q}}}]{multi}}}")
    return "\n".join(lines) + "\n"


_SCALAR = r'"((?:[\x20\x21\x23-\x5b\x5d-\x7e]|\\\\|\\")*)"'
_NAME = r"\{name: " + _SCALAR + r"\}"
_ASSET = re.compile(r"- \{name: " + _SCALAR + r", method: copy, source: \[" + _NAME + r"\]"
                    r"(?:, multi: \[(" + _NAME + r"(?:, " + _NAME + r")*)\])?\}")


def _unquote(text):
    return re.sub(r'\\(["\\])', r"\1", text)


def parse_mod_yml(text):
    """A strict reader for exactly the mod.yml this file writes (fixed keys, double-quoted scalars, one flow-style asset per
    line). Anything else is an error: returns (title, author, description, [(name, source_name)]), one pair per target file."""
    lines = text.split("\n")
    if lines.pop() != "":
        raise ValueError("mod.yml does not end with a line end")
    if "\r" in text or "\t" in text:
        raise ValueError("mod.yml has a CR or a tab")
    scalars = {}
    for key in ("title", "originalAuthor", "description"):
        line = lines.pop(0)
        m = re.fullmatch(key + ": " + _SCALAR, line)
        if not m:
            raise ValueError(f"mod.yml: line is not '{key}: \"...\"': {line[:80]!r}")
        scalars[key] = _unquote(m.group(1))
    if lines[0] == "game: kh2":  # the public repo's has it (make_beta_repo.py)
        lines.pop(0)
    if lines.pop(0) != "assets:":
        raise ValueError("mod.yml: 'assets:' expected")
    assets = []
    for line in lines:
        m = _ASSET.fullmatch(line)
        if not m:
            raise ValueError(f"mod.yml: bad asset line: {line[:100]!r}")
        source = _unquote(m.group(2))
        assets.append((_unquote(m.group(1)), source))
        assets.extend((_unquote(n), source) for n in re.findall(_NAME, m.group(3) or ""))
    return scalars["title"], scalars["originalAuthor"], scalars["description"], assets


def png_size(data):
    if data[:8] != b"\x89PNG\r\n\x1a\n" or data[12:16] != b"IHDR":
        raise ValueError("not a PNG")
    return struct.unpack(">II", data[16:24])


def parse_file_list(text):
    out = []
    for line in text.splitlines():
        if line and not line.startswith("#"):
            sha, size, rel = line.split("\t", 2)
            out.append((sha, int(size), rel))
    return out


def read_file_list(path):
    return parse_file_list(path.read_text(encoding="utf-8"))


def beta_file_list(list_path, beta_dll):
    """The beta's kh2coop_files.txt: the installer's list without the removed files and with the beta DLL's row, same order and header."""
    rows = []
    for line in list_path.read_text(encoding="utf-8").splitlines():
        if line and not line.startswith("#"):
            sha, size, rel = line.split("\t", 2)
            if rel.startswith(MOD_PREFIX) and beta_removed(rel[len(MOD_PREFIX):]):
                continue
            if rel == MOD_PREFIX + "dll/kh2coop.dll":
                data = pathlib.Path(beta_dll).read_bytes()
                sha, size = hashlib.sha256(data).hexdigest(), str(len(data))
            line = f"{sha}\t{size}\t{rel}"
        rows.append(line)
    return ("\n".join(rows) + "\n").encode("utf-8")


def twins(list_bytes):
    """{zip path: the stored zip path with the same bytes} from a kh2coop_files.txt: those are not stored again."""
    first, out = {}, {}
    for sha, _, rel in parse_file_list(list_bytes.decode("utf-8")):
        if rel.startswith(MOD_PREFIX) and first.setdefault(sha, rel) != rel:
            out[rel[len(MOD_PREFIX):]] = first[sha][len(MOD_PREFIX):]
    return out


def package_files(files, beta_dll=None):
    """{zip path: bytes source path or bytes} of the mod's own files: the tree under files/mod/kh2 (the list file included),
    cross-checked against kh2coop_files.txt's mod/kh2 entries (sizes and sha256) so a stale list never ships."""
    mod = files / "mod" / "kh2"
    list_path = mod / LIST_NAME
    listed = {rel[len(MOD_PREFIX):]: (sha, size) for sha, size, rel in read_file_list(list_path) if rel.startswith(MOD_PREFIX)}
    on_disk = {p.relative_to(mod).as_posix(): p for p in mod.rglob("*") if p.is_file()}
    on_disk.pop(LIST_NAME)
    if set(on_disk) != set(listed):
        raise SystemExit("the installer tree and its kh2coop_files.txt disagree: only on disk " +
                         str(sorted(set(on_disk) - set(listed))[:5]) + ", only listed " + str(sorted(set(listed) - set(on_disk))[:5]))
    for rel, path in on_disk.items():
        sha, size = listed[rel]
        with open(path, "rb") as handle:
            digest = hashlib.file_digest(handle, "sha256").hexdigest()
        if path.stat().st_size != size or digest != sha:
            raise SystemExit(f"{rel} differs from kh2coop_files.txt (build the installer again)")
    out = dict(on_disk)
    out[LIST_NAME] = list_path
    if beta_dll is not None:  # no Riku, no dual-wield Roxas, the beta DLL, a list that matches
        for rel in [r for r in out if beta_removed(r)]:
            del out[rel]
        out["dll/kh2coop.dll"] = pathlib.Path(beta_dll)
        out[LIST_NAME] = beta_file_list(list_path, beta_dll)
    if MARKER_NAME in out:
        raise SystemExit(f"the installer tree holds {MARKER_NAME}: only the package has the marker")
    out[MARKER_NAME] = MARKER_TEXT
    clash = [n for n in ROOT_EXTRAS if n in out]
    if clash:
        raise SystemExit(f"mod files would clash with the package's own root files: {clash}")
    return out


def preview_art(beta):
    """The picture Mods Manager shows. The beta has its own: it names 2 or 3 players."""
    return (ART / ("preview_beta.png" if beta else "preview.png")).read_bytes()


def build(files, archive, build_id, beta_dll=None):
    """Writes the package zip from `files` (the installer's tree). Returns (asset count, size in bytes).
    beta_dll: the open beta of 2 or 3 players: that DLL, no Riku / dual-wield Roxas files, the beta's title and credits."""
    beta = beta_dll is not None
    if beta and not pathlib.Path(beta_dll).is_file():
        raise SystemExit(f"no beta DLL at {beta_dll}: powershell -File tools/build_local.ps1 -Beta")
    assets = package_files(files, beta_dll)
    paths = sorted(assets)
    icon = (ART / "icon.png").read_bytes()
    preview = preview_art(beta)
    if png_size(icon) != (128, 128):
        raise SystemExit("icon.png must be 128x128 (powershell -File tools/openkh_package/make_art.ps1)")
    width, height = png_size(preview)
    if width > 512 or height > 288:
        raise SystemExit("preview.png must be at most 512x288")
    listed = assets[LIST_NAME]
    same = twins(listed if isinstance(listed, bytes) else listed.read_bytes())
    mod_yml = make_mod_yml(paths, beta, same).encode("ascii")
    parse_mod_yml(mod_yml.decode("ascii"))  # a strict check of the exact form make_mod_yml writes
    archive = pathlib.Path(archive)
    if archive.exists():
        archive.unlink()
    with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        z.writestr("mod.yml", mod_yml)
        z.writestr("icon.png", icon)
        z.writestr("preview.png", preview)
        readme = (beta_texts.openkh_readme(build_id + "-beta", BETA_PACKAGE_NAME, BETA_INSTALLER_NAME + ".zip") if beta
                  else README.format(build=build_id))
        z.writestr("README_OpenKH.txt", readme.replace("\n", "\r\n").encode("utf-8"))
        z.write(ROOT / "LICENSE", "KH2-Multimix-LICENSE.txt")
        for path in (p for p in paths if p not in same):
            source = assets[path]
            if isinstance(source, bytes):
                z.writestr(path, source)
            else:
                z.write(source, path)
    problems = check_package(archive, files, beta_dll)
    if problems:
        archive.unlink()
        raise SystemExit("the OpenKH package failed its own checks:\n  " + "\n  ".join(problems[:20]))
    return len(paths), archive.stat().st_size


def check_package(archive, files, beta_dll=None):
    """The built-in checks (each problem is one line; [] = all good): the zip reads back, mod.yml is valid and has the fixed
    layout, every target's source is in the zip with the target's listed size and sha256, the target count is the installer's mod/kh2 entries
    plus the list file itself plus the marker, the marker says openkh, the list is byte for byte the installer's, icon and
    preview have their sizes. For the beta (beta_dll): its title, credits and DLL, no removed file, its own list."""
    beta = beta_dll is not None
    list_path = files / "mod" / "kh2" / LIST_NAME
    list_bytes = beta_file_list(list_path, beta_dll) if beta else list_path.read_bytes()
    problems = []
    with zipfile.ZipFile(archive) as z:
        bad = z.testzip()
        if bad:
            problems.append(f"the zip does not read back: {bad}")
            return problems
        names = {i.filename: i for i in z.infolist()}
        if len(names) != len(z.infolist()):
            problems.append("duplicate entries in the zip")
        for extra in ROOT_EXTRAS:
            if extra not in names:
                problems.append(f"root file missing: {extra}")
        if problems:
            return problems
        try:
            title, author, description, assets = parse_mod_yml(z.read("mod.yml").decode("ascii"))
        except (ValueError, UnicodeDecodeError) as e:
            return [f"mod.yml is not valid: {e}"]
        if (title, author) != ((beta_texts.TITLE if beta else TITLE), AUTHOR) or not description:
            problems.append("mod.yml title or author is wrong")
        if beta:
            problems += [f"beta credit missing from mod.yml: {c}" for c in beta_texts.CREDITS if c not in description]
            problems += [f"removed file in the beta zip: {n}" for n in names if beta_removed(n)]
            if z.read("dll/kh2coop.dll") != pathlib.Path(beta_dll).read_bytes():
                problems.append("dll/kh2coop.dll is not the beta DLL")
            readme = z.read("README_OpenKH.txt").decode("utf-8")
            problems += [f"beta credit missing from the README: {c}" for c in beta_texts.CREDITS if c not in readme]
        listed = [(sha, size, rel[len(MOD_PREFIX):]) for sha, size, rel in parse_file_list(list_bytes.decode("utf-8")) if rel.startswith(MOD_PREFIX)]
        want = len(listed) + 2  # the list file itself (it is not in its own list) and the marker
        if len(assets) != want:
            problems.append(f"{len(assets)} assets in mod.yml, expected {want} (listed mod/kh2 entries {len(listed)} + {LIST_NAME} + {MARKER_NAME})")
        source_of = dict(assets)
        if len(source_of) != len(assets):
            problems.append("mod.yml names a target twice")
        for name, source in assets:
            if source not in names:
                problems.append(f"asset {name}: the source is not in the zip")
        hashes = {}
        for sha, size, rel in listed:
            source = source_of.get(rel)
            info = names.get(source)
            if info is None:
                problems.append(f"{rel}: not installed by mod.yml")
                continue
            if source not in hashes:
                hashes[source] = hashlib.sha256(z.read(source)).hexdigest()
            if info.file_size != size:
                problems.append(f"{rel}: {info.file_size} bytes in the zip, {size} in {LIST_NAME}")
            elif hashes[source] != sha:
                problems.append(f"{rel}: sha256 differs from {LIST_NAME}")
        if z.read(MARKER_NAME) != MARKER_TEXT:
            problems.append(f"{MARKER_NAME} is not '{MARKER_TEXT.decode()}'")
        if z.read(LIST_NAME) != list_bytes:
            problems.append(f"{LIST_NAME} is not byte for byte the {'beta list' if beta else 'installer' + chr(39) + 's'}")
        if {source for _, source in assets} != {n for n in names if n not in ROOT_EXTRAS}:
            problems.append("the zip holds files that mod.yml does not list (or the other way round)")
        if png_size(z.read("icon.png")) != (128, 128):
            problems.append("icon.png is not 128x128")
        width, height = png_size(z.read("preview.png"))
        if width > 512 or height > 288:
            problems.append("preview.png is bigger than 512x288")
        if z.read("preview.png") != preview_art(beta):
            problems.append(f"preview.png is not the {'beta' if beta else 'full version'}'s picture")
    return problems
