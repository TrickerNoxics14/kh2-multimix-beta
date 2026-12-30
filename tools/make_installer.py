"""Build the double-click installer to give to a friend: dist/KH2-Multimix-Installer.zip

Usage: py tools/make_installer.py
       py tools/make_installer.py --beta   (after tools/build_local.ps1 -Beta: the public beta, 2 or 3 players:
                                            dist/KH2-Multimix-Beta-Installer.zip and dist/KH2-Multimix-OpenKH-Beta.zip, same mod files)

Every run collects the mod's files anew from runtime/mod: a beta cut from the last full installer's folder would miss
whatever files are new since that run.

It also writes dist/KH2-Multimix-OpenKH.zip, the same mod files as an OpenKH Mods Manager package (tools/make_openkh_mod.py).

The zip holds Install.cmd / Uninstall.cmd (PowerShell, nothing to install first), the current kh2coop.dll, the OpenKH
Panacea loader (DBGHELP.dll, copied from this PC's runtime/game), Sora's motion sets with the rescue motions and the
title pictures (the CO-OP CONFIG label and the ONLINE button), a kh2coop.ini with the shared co-op settings, and KH2CoopOnline.ps1
(the desktop shortcut runs it with -Play: KH2 starts with no window, hosting and joining happen on the title screen's
ONLINE menu; its Host/Join window is only a developer tool). The installer finds the friend's Steam copy of
KH2, adds the mod to it and can undo it all.

Two extra mods go in too: KKDoverSS and SephirothRefightable (the files their .kh2pcpatch archives put
into runtime/mod/kh2, listed in runtime/extra-mods/kh2pcpatch-manifest.json; every PC needs them, they change rooms and
spawns). Title Screen Skip, invincibility and Auto Atlantica are built into kh2coop.dll. The character skins (Roxas P_CX100, Sora
KH3 P_CX200, Sora in KH1 clothes P_CX300, ~1.4 GB unpacked; Riku on Sora's moves P_CX400 with his HD textures, HUD faces
and voice banks, 316 MB) go in as well: without them the friend sees a skinned player as Sora (character_skin.cpp)
and can't pick a skin.

The motion sets and labels are built from this PC's game files: fine for a private test between owners of the game, but a
public release must build them on the player's PC. Every PC must run the same kh2coop.dll: rebuild the zip after every
change to the DLL and send it again.
"""
import hashlib
import json
import pathlib
import shutil
import sys
import time
import zipfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
WORKSPACE = ROOT.parent
SOURCE = ROOT / "tools" / "installer"
MOD_DLL_PATH = ROOT / "build" / "local" / "kh2coop.dll"
MOD = WORKSPACE / "runtime" / "mod" / "kh2"
PANACEA = WORKSPACE / "runtime" / "game" / "DBGHELP.dll"
# The loader's own DLLs (bass.dll for streamed music and the vgmstream decoders). It finds them in the game folder's
# "dependencies" folder and loads them only when the game first streams music: without them that moment crashes the
# game (0xc06d007e at the title screen).
PANACEA_DEPS = WORKSPACE / "runtime" / "game" / "dependencies"
PANACEA_DEP_NAMES = ("avcodec-vgmstream-59.dll", "avformat-vgmstream-59.dll", "avutil-vgmstream-57.dll", "bass.dll",
                     "bass_vgmstream.dll", "libatrac9.dll", "libcelt-0061.dll", "libcelt-0110.dll", "libg719_decode.dll",
                     "libmpg123-0.dll", "libspeex-1.dll", "libvorbis.dll", "swresample-vgmstream-4.dll")
PATCHES = WORKSPACE / "runtime" / "extra-mods" / "kh2pcpatch-manifest.json"
SKINS = ("P_CX100", "P_CX200", "P_CX300", "P_CX400", "P_CX500")  # Roxas, Sora (KH3), Sora (KH1 clothes), Riku, dual-wield Roxas: characters.inc
# The lobby's pictures (tools/make_lobby_figures.py, lobby_page.cpp): the beams they stand on and every character. Without
# them the lobby is the game's plain list.
LOBBY = "LOBBY_"
LOBBY_PICTURES = ("beam", "sora", "sora_kh1", "sora_kh3", "roxas", "roxas_dual", "riku", "riku_sora")
# Riku's and Roxas's battle voices for every world (tools/make_roxas_voice.py, look_voice.cpp):
# without them a Riku look is silent and a Roxas look speaks with Sora's voice
VOICES = ("voice/us/battle/*0_riku.win32.scd", "voice/us/battle/*0_roxas.win32.scd")

sys.path.insert(0, str(ROOT / "tools"))
import beta_texts  # noqa: E402
import make_openkh_mod  # noqa: E402
from coop_ini import FRIEND_INI_TEMPLATE  # noqa: E402  the shared co-op settings, one source of truth

PS_SCRIPTS = ("install.ps1", "uninstall.ps1", "collect_logs.ps1", "find_game.ps1", "private.ps1")

README = """Kingdom Hearts 2: Multimix - setup for the second PC (build {build})
====================================================================

You need: KINGDOM HEARTS HD 1.5+2.5 ReMIX, up to date, on Steam (Steam running and signed in). The Epic Games Store
version is not supported: the mod is made and tested on Steam only.
A copy of KINGDOM HEARTS II on its own (only its files, without the rest of the collection, to save space) works too:
Install.cmd looks for it on your desktop, in Documents, Downloads or Games and on your drives; or drag the folder that
holds "KINGDOM HEARTS II FINAL MIX.exe" onto Install.cmd. Start such a copy with the "Kingdom Hearts 2 Multimix" desktop shortcut.

This is an installer, not an OpenKH Mods Manager mod: do not add this zip in Mods Manager (it says the mod.yml file is
missing). Run Install.cmd as below; if you already use Mods Manager, Install.cmd adds the co-op mod to it.
If you want to manage the mod in Mods Manager yourself, use the other download, KH2-Multimix-OpenKH.zip (same mod files, same
version; it has its own README_OpenKH.txt): add that zip in Mods Manager, put Kingdom Hearts 2: Multimix at the top and press Build. It has
no desktop shortcut and no Install.cmd. You can play with friends who use the installer: the same release matches.

1. Unzip this folder anywhere (right-click the zip, Extract All). Install.cmd does not work from inside the zip.
2. Double-click Install.cmd. It finds your game and adds the mod; it asks nothing else.
   Windows may warn first, because the file came from the internet: on "Windows protected your PC" click More info,
   then Run anyway; on "Open File - Security Warning" click Run.
   If it stops, the box at the end says what to do; install.log in this folder has the details.
   It checks your game version first and changes nothing if it is not the one the mod was made for (Steam > right-click
   the game > Properties > Installed Files > Verify integrity of game files puts it back).
   It will not touch your saves. If you already use OpenKH (Mods Manager / Panacea), your loader stays as it is and the
   co-op mod is added to its mod folder; after you press Build in Mods Manager, run Install.cmd again.
   If a different loader is in the game folder (for example LuaBackend), it stops and says so.
3. Start KH2 as usual (Steam: KINGDOM HEARTS HD 1.5+2.5 ReMIX, then KH2), or with the
   "Kingdom Hearts 2 Multimix" shortcut on your desktop, which starts KH2 straight away. There is no window to fill in any more:
   everything happens in the game.
4. On the title screen press ONLINE (top left, beside GAME SETTINGS: Y on a controller, the O key on the keyboard).
   HOST: Host a Party. Choose Players (2 to 6), the Lobby (Private: only friends you invite or who have your code;
   Public: anyone can find your party in Public Parties) and the Connection (Steam, or Network for Radmin VPN / LAN),
   then Start the Party. Invite a friend from the list (they accept it in the Steam chat) or give them the six-character
   code the party shows. Then choose Load a Save (or New Game): your
   save loads on every PC at the same time. Only the host keeps a save; the others play the host's save and nothing is
   written on their PC. Party Options makes the lobby private or public, or leaves the party (leaving asks first).
   Players is only a maximum: you can start alone and friends can join while you play (for a new game pick Play with the
   Party, not Play Alone). In the lobby everybody can pick a character with Change Character, and all see it change.
   Beta players can join your party. A party hosted with the beta holds up to 3 players.
   JOIN: accept the host's invite in the Steam chat (your game joins by itself; start KH2 to its title screen first), or
   press ONLINE and pick Public Parties (pick one), Enter a Code (up and down change a letter, left and right move, then
   confirm), or Your Network (Radmin VPN or the same home network: the host is found by itself, nothing to type). Then
   wait in the party: the host picks the save and you are taken into it. Leave the Party takes you back.
   The host can take somebody out: Remove a Player, in Party Options or in the game under Config > Co-op.
   DROPPED OUT? Start the game, press ONLINE > Rejoin Last Party (the first row): you come back into the running game with
   your own level, munny and gear, and the others play on. Your place is kept for about 5 minutes; during a boss fight you
   wait until it ends.
5. CO-OP CONFIG on the title screen is one page with all the choices side by side (party rules, your screen,
   controller and achievements, co-op saves). In a game open the menu > Config > Co-op, under Game Mode: Party (who is in, the
   party code and, for a host on Steam, Invite a Friend), Party Rules (enemy HP, invincible, Auto Atlantica; the host
   decides them for everyone) and Your Screen (name tags, spectate, cutscenes, the connection panel). Your look (Sora, Roxas, Roxas with two Keyblades (Roxas - Dual Wield), Sora KH3, Sora KH1 in his KH1 clothes, Riku with Sora's moves or Riku with
   his own) is picked with Change Character in the lobby, or at a save point: Character. NEW GAME and LOAD play normal single player (co-op stays off).
   PAUSE: any player can press Start in a fight to pause the game for everybody. To go on, more than half of the players
   press Start. If the host presses Start and then Start again while it is paused, the game goes on at once.
   ENEMY HP: with two or more players, enemies have 50% more HP for each extra player (Up 50). The host can set Normal,
   Up 50, Up 100 or Up 200. With the default, playing alone is the normal game.
6. If something goes wrong, double-click SendLogs.cmd: it puts KH2Coop-logs.zip on your desktop; send that to the host.
   It holds the newest logs and your mod settings: game events, no player names, no Steam IDs, no public addresses, no
   Windows user name. Do not post logs from earlier versions, the .ini files or .dmp files as they are.
   PLAYTEST.txt lists what to try and what to send back.
7. The mod needs the game closed when you run Install.cmd. If the game is open, close it first.

Everyone with the full version needs the same build ({build}); different builds ignore each other. The beta and the full
version play together.
If something goes wrong, send the host the newest log: the kh2coop_*.log in <game folder>\\kh2coop_mod\\kh2\\dll\\
(with OpenKH Mods Manager: the folder of kh2coop.dll). SendLogs.cmd collects them for you.

Also in it: KKD over SS and Sephiroth refightable (both PCs need the same), Title Screen Skip and Auto Atlantica
(on by default; the host can turn it off in Party Rules).

Remove it: double-click Uninstall.cmd. The game is put back as it was; your co-op saves (the "KH2 Coop saves"
folder) and your own settings (kh2coop_player.ini) stay in the game folder for a later install.

Kingdom Hearts 2: Multimix is free software (GPL-3.0-or-later); the licenses are in the licenses folder. The mod loader (DBGHELP.dll) is
OpenKH's Panacea (https://github.com/OpenKH/OpenKh, Apache-2.0, licenses/OpenKH-LICENSE.txt).
The OpenKH Mods Manager package was shaped by co-developer JoaoVitorSCS1999's research on Mods Manager and Panacea
(https://github.com/JoaoVitorSCS1999/KH-Modding-Workspace).
"""

REMOVED_MOTIONS = (280, 281)  # a removed team-up move, with animations from another game: they must not ship


def mset_has_motion(path, motion):
    """True when the motion set (a BAR: count at +4, 16-byte entries from +0x10: type, name, offset, size) has a real
    entry for `motion` (entry motion x 4, as tools/make_mset.py places it), not a DUMM row."""
    data = pathlib.Path(path).read_bytes()
    if data[:4] != b"BAR\x01":
        return False
    count = int.from_bytes(data[4:8], "little", signed=True)
    index = motion * 4
    if index >= count:
        return False
    entry = 0x10 + 0x10 * index
    name, size = data[entry + 4:entry + 8], int.from_bytes(data[entry + 12:entry + 16], "little")
    return name != b"DUMM" and size > 0


def dual_casts_missing(path):
    """The cast motions dual-wield Roxas's motion set lacks ([] when it has them all): his own casts, Master Form's
    animations on Sora's timing, are written into P_CX500.mset by tools/make_dual_spells.py."""
    import make_dual_spells
    path = pathlib.Path(path)
    if not path.is_file():
        return list(make_dual_spells.CAST_MOTIONS)
    return [m for m in make_dual_spells.CAST_MOTIONS if not mset_has_motion(path, m)]


def cmd(script, args, kit):
    """A .cmd of the folder `kit` that runs script.ps1 next to it (with `args` after it). Double-clicked inside the zip,
    Windows runs a lone copy from TEMP without the rest of the folder: say so in plain words instead of a PowerShell error."""
    return ('@echo off\r\ncd /d "%~dp0"\r\n'
            f'if not exist "%~dp0{script}" goto unzip\r\n'
            'if not exist "%~dp0files\\" goto unzip\r\n'
            f'powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0{script}"{args}\r\necho.\r\npause\r\nexit /b\r\n'
            ':unzip\r\necho.\r\n'
            'echo +--- What to do -----------------------------------------------------------\r\n'
            'echo ^| This was opened from inside the zip, so the rest of the installer is not here.\r\n'
            f'echo ^| Close this window, right-click {kit}.zip, choose Extract All,\r\n'
            'echo ^| then double-click this file in the unzipped folder.\r\n'
            'echo +---------------------------------------------------------------------------\r\n'
            'echo.\r\npause\r\nexit /b 1\r\n')


CMDS = (("Install.cmd", "install.ps1", ' "%~1"'),  # a game folder dropped onto Install.cmd
        ("SendLogs.cmd", "collect_logs.ps1", ""), ("Uninstall.cmd", "uninstall.ps1", ""))


TITLE_LABELS = 48  # the title's CO-OP CONFIG / ONLINE pictures: one per title texture of every language
FILE_LIST = pathlib.Path("mod") / "kh2" / "kh2coop_files.txt"  # inside files/: copied into the mod folder with the rest
FILE_LIST_HEADER = "# KH2 Co-op install file list v1: sha256, size, path under files/ (written by tools/make_installer.py)"


def write_file_list(files):
    """What a complete install holds: one line per file under `files` (itself left out), sorted, as
    'sha256<TAB>size<TAB>path' with / in the path. Install.cmd checks the kit against it before
    copying and the copied files after; the DLL checks the mod folder at start and sends the list's hash to the others
    (two games with different mod files are told). Returns the list's path."""
    target = files / FILE_LIST
    lines = [FILE_LIST_HEADER]
    for path in sorted((p for p in files.rglob("*") if p.is_file() and p != target), key=lambda p: p.relative_to(files).as_posix()):
        with open(path, "rb") as f:
            sha = hashlib.file_digest(f, "sha256").hexdigest()
        lines.append(f"{sha}\t{path.stat().st_size}\t{path.relative_to(files).as_posix()}")
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_bytes(("\n".join(lines) + "\n").encode("utf-8"))
    return target


def read_file_list(path):
    """[(sha256, size, path)] from a file list written by write_file_list."""
    out = []
    for line in path.read_text(encoding="utf-8").splitlines():
        if line and not line.startswith("#"):
            sha, size, rel = line.split("\t", 2)
            out.append((sha, int(size), rel))
    return out


def twins(rows):
    """{path: the first path with the same bytes} of the mod files that need not be stored twice."""
    first, out = {}, {}
    for sha, _, rel in rows:
        if rel.startswith("mod/") and first.setdefault(sha, rel) != rel:
            out[rel] = first[sha]
    return out


def archive_problems(archive, files, kit=make_openkh_mod.INSTALLER_NAME):
    """Every file of the file list is in the zip under <kit>/files/ with its size, itself or (left out as a
    duplicate) its twin (the zip is read back)."""
    with zipfile.ZipFile(archive) as z:
        sizes = {i.filename: i.file_size for i in z.infolist()}
    rows = read_file_list(files / FILE_LIST)
    stored = twins(rows)
    want = [(rel, stored.get(rel, rel), size) for _, size, rel in rows]
    want.append((FILE_LIST.as_posix(), FILE_LIST.as_posix(), (files / FILE_LIST).stat().st_size))
    return [rel for rel, at, size in want if sizes.get(f"{kit}/files/{at}") != size]


def write_archive(out, archive, kit=make_openkh_mod.INSTALLER_NAME):
    """Zips the folder `out` as <kit>/... into `archive`. A mod file with the same bytes as an earlier one of
    the file list is left out: the install scripts copy that one to both places."""
    listed = out / "files" / FILE_LIST
    skip = {out / "files" / rel for rel in twins(read_file_list(listed))} if listed.is_file() else set()
    with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as z:
        for path in sorted(out.rglob("*")):
            if not path.is_file() or path in skip:
                continue
            z.write(path, pathlib.Path(kit) / path.relative_to(out))


def write_kit(out, readme):
    """What both editions have beside files/: the scripts, the .cmd files that start them, the README and the licenses."""
    for name in PS_SCRIPTS:
        shutil.copy2(SOURCE / name, out / name)
    for name, script, args in CMDS:
        (out / name).write_bytes(cmd(script, args, out.name).encode("ascii"))
    (out / "README.txt").write_text(readme, encoding="utf-8")
    (out / "licenses").mkdir()
    shutil.copy2(ROOT / "LICENSE", out / "licenses" / "KH2-Multimix-LICENSE.txt")
    # Panacea (DBGHELP.dll) is OpenKH's, Apache-2.0: its license and its notice go with it.
    for path in sorted((SOURCE / "licenses").iterdir()):
        shutil.copy2(path, out / "licenses" / path.name)


def pack(out):
    """The kit folder's zip beside it, read back."""
    archive = out.parent / (out.name + ".zip")
    archive.unlink(missing_ok=True)
    write_archive(out, archive, out.name)
    lost = archive_problems(archive, out / "files", out.name)
    if lost:
        archive.unlink()
        raise SystemExit(f"the zip read back lacks {len(lost)} listed file(s) or has them at another size: {lost[:5]}")
    return archive


def build_beta(full_files, beta_dll, dist):
    """The public beta's two downloads from the full installer's tree: the installer folder and zip, and the OpenKH zip.
    Both take make_openkh_mod.package_files' list, so they hold the same mod files."""
    out = dist / make_openkh_mod.BETA_INSTALLER_NAME
    package = make_openkh_mod.package_files(full_files, beta_dll)
    del package[make_openkh_mod.MARKER_NAME]  # it says "a Mods Manager package"
    build = hashlib.sha256(beta_dll.read_bytes()).hexdigest()[:12]
    if out.exists():
        shutil.rmtree(out)
    files = out / "files"
    for rel, source in package.items():
        target = files / "mod" / "kh2" / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        if isinstance(source, bytes):
            target.write_bytes(source)
        else:
            shutil.copy2(source, target)
    for _, _, rel in read_file_list(files / FILE_LIST):
        if not rel.startswith("mod/"):  # the loader, its DLLs, the launcher and the shared settings: as the full installer's
            (files / rel).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(full_files / rel, files / rel)
    write_kit(out, beta_texts.installer_readme(build + "-beta", make_openkh_mod.BETA_PACKAGE_NAME))
    archive = pack(out)
    print(f"{archive}  {archive.stat().st_size / 1e6:.1f} MB  ({beta_texts.version()}, beta kh2coop.dll {build}, "
          f"{len(package)} mod files; the zip read back)")
    zipped = dist / make_openkh_mod.BETA_PACKAGE_NAME
    count, size = make_openkh_mod.build(full_files, zipped, build, beta_dll)
    print(f"{zipped}  {size / 1e6:.1f} MB  ({count} assets; the package checks passed)")


def main(argv):
    if argv not in ([], ["--beta"]):
        raise SystemExit("usage: py tools/make_installer.py [--beta]")
    if argv:
        if not make_openkh_mod.BETA_DLL.is_file():
            raise SystemExit(f"missing: {make_openkh_mod.BETA_DLL}\nfirst: powershell -File tools/build_local.ps1 -Beta")
        tree = ROOT / "build" / "beta_tree"
        collect(tree)
        build_beta(tree / "files", make_openkh_mod.BETA_DLL, ROOT / "dist")
        shutil.rmtree(tree)
        return
    out = ROOT / "dist" / make_openkh_mod.INSTALLER_NAME
    counts = collect(out)
    build = hashlib.sha256(MOD_DLL_PATH.read_bytes()).hexdigest()[:12]
    write_kit(out, README.format(build=build))
    shutil.copy2(SOURCE / "PLAYTEST.txt", out / "PLAYTEST.txt")
    archive = pack(out)
    print(f"{archive}  {archive.stat().st_size / 1e6:.1f} MB  (kh2coop.dll {build}, {counts}, the zip read back)")
    # The same mod files for OpenKH Mods Manager, from the tree and the list just written (its own checks fail the build).
    package = ROOT / "dist" / make_openkh_mod.PACKAGE_NAME
    count, size = make_openkh_mod.build(out / "files", package, build)
    print(f"{package}  {size / 1e6:.1f} MB  ({count} assets, kh2coop.dll {build}; the package checks passed)")


def collect(out):
    """out/files: every file of the full version as it is on this PC now, checked, with its list. Returns what it holds, in words."""
    missing = [p for p in (MOD_DLL_PATH, PANACEA, PATCHES, MOD / "obj" / "P_EX100.mset", MOD / "obj" / "W_EX010.mset",
                           *(PANACEA_DEPS / n for n in PANACEA_DEP_NAMES))
               if not p.exists()]
    if missing:
        raise SystemExit("missing: " + ", ".join(map(str, missing)) + "\nbuild first: powershell -File tools/build_local.ps1")
    # Each skin's base model and its .a.us (the DLL uses a model only with both), and Riku's voice banks: a friend
    # without them sees that look as Sora, or a silent Riku.
    skins = [MOD / "obj" / f"{prefix}{ext}" for prefix in SKINS for ext in (".mdlx", ".a.us")]
    missing = [p for p in skins if not p.exists()]
    lobby = [p for name in LOBBY_PICTURES
             for p in (MOD / "obj" / f"{LOBBY}{name}.a.us", MOD / "remastered" / "obj" / f"{LOBBY}{name}.a.us" / "-0.dds") if not p.exists()]
    if lobby:
        raise SystemExit("missing lobby pictures: " + ", ".join(map(str, lobby)) + "\nmake them: py tools/make_lobby_figures.py <their pictures>")
    for voices in VOICES:
        if len(list(MOD.glob(voices))) < 18:
            missing.append(MOD / voices)
    if missing:
        raise SystemExit("missing skin files: " + ", ".join(map(str, missing)) + "\nthe Riku skin and its voice: py "
                         "tools/make_riku_skin.py --stock-root <OpenKH extraction of KH2>; Roxas's voice: py tools/make_roxas_voice.py "
                         "--stock-root <the same>")
    left = [f"{name} {motion}" for name in ("P_EX100.mset", "W_EX010.mset") for motion in REMOVED_MOTIONS
            if mset_has_motion(MOD / "obj" / name, motion)]
    if left:
        raise SystemExit("motions of a removed move are still in the sets (" + ", ".join(left) + "): py tools/drop_motions.py")
    # Dual-wield Roxas's own casts: without them he casts with Sora's one-Keyblade animations.
    for name in ("P_CX500.mset", "W_EX010_RX_BTLF_R.mset", "W_EX010_RX_BTLF_L.mset"):
        casts = dual_casts_missing(MOD / "obj" / name)
        if casts:
            raise SystemExit(f"{name} lacks dual-wield Roxas's casts (motions {casts}): py tools/make_dual_spells.py")
    # Dual-wield Roxas must be on Sora's skeleton: his models and motions on Roxas's rig draw a broken body for every
    # animation of Sora's (casts, idle, cutscenes).
    import make_dual_roxas_rig
    rig = make_dual_roxas_rig.problems(MOD / "obj")
    if rig:
        raise SystemExit("dual-wield Roxas: " + "; ".join(rig) + "\nmake them: py tools/make_dual_roxas_rig.py --install")
    # Endless Void: the merged 03system.bin,
    # 00objentry.bin and sys.bar files are rebuilt from the kept baseline every time (a later change to a shipped table
    # is re-merged, never copied over), and the Keyblade's model and picture files must be in the mod folder.
    import build_keyblade_data
    import make_endless_void_files
    if not (build_keyblade_data.BASELINE / "03system.bin").exists():
        raise SystemExit("no table baseline: py tools/build_keyblade_data.py --init-baseline")
    build_keyblade_data.build(build_keyblade_data.BASELINE, MOD)
    system = (MOD / "03system.bin").read_bytes()
    _, item_rows, _, _ = build_keyblade_data._item_block(build_keyblade_data.bar_entry(system, b"item"))
    if not any(row[:2] == build_keyblade_data.ITEM.to_bytes(2, "little") for row in item_rows):
        raise SystemExit("the merged 03system.bin lacks item 602 (Endless Void)")
    problems = make_endless_void_files.check(MOD)
    if problems:
        raise SystemExit("Endless Void files: " + "; ".join(problems) + "\nmake them: py tools/make_endless_void_files.py")
    # Required, or a build without them ships silently: Sora Riku's
    # Eternal Session moves and the title's CO-OP CONFIG / ONLINE pictures (every language's title textures).
    if not (MOD / "limit" / "us" / "riku_cx.bar").is_file():
        raise SystemExit("missing limit/us/riku_cx.bar (Sora Riku's Eternal Session moves): see tools/riku_session")
    title_labels = len(list((MOD / "remastered" / "menu").glob("*/title.2ld/*.png")))
    if title_labels < TITLE_LABELS:
        raise SystemExit(f"only {title_labels} of the {TITLE_LABELS} title label pictures (remastered/menu/*/title.2ld/*.png): "
                         'py tools/make_title_label.py --label "CO-OP CONFIG"')
    if out.exists():
        shutil.rmtree(out)
    files = out / "files"
    (files / "mod" / "kh2" / "dll").mkdir(parents=True)
    (files / "mod" / "kh2" / "obj").mkdir()
    shutil.copy2(MOD_DLL_PATH, files / "mod" / "kh2" / "dll" / "kh2coop.dll")
    # Sora's sets, and dual-wield Roxas's Keyblades' (his Keyblade casts: tools/make_dual_spells.py)
    for name in ("P_EX100.mset", "W_EX010.mset", "W_EX010_RX_BTLF_R.mset", "W_EX010_RX_BTLF_L.mset"):
        shutil.copy2(MOD / "obj" / name, files / "mod" / "kh2" / "obj" / name)
    # Sora Riku's Eternal Session moves (riku.bar's Riku motions on Sora's skeleton): without the
    # file he plays the Limit's Sora moves (eternal_session.cpp).
    (files / "mod" / "kh2" / "limit" / "us").mkdir(parents=True)
    shutil.copy2(MOD / "limit" / "us" / "riku_cx.bar", files / "mod" / "kh2" / "limit" / "us" / "riku_cx.bar")
    labels = 0
    # The title row says CO-OP CONFIG in every language and the ONLINE button's picture is in the same textures
    # (tools/make_title_label.py --label "CO-OP CONFIG"); the DLL adds the button to the title layout itself.
    label_root = MOD
    for png in (label_root / "remastered" / "menu").glob("*/title.2ld/*.png"):
        target = files / "mod" / "kh2" / png.relative_to(label_root)
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(png, target)
        labels += 1
    patched = 0
    for patch in json.loads(PATCHES.read_text(encoding="utf-8"))["patches"].values():
        for f in patch["files"]:
            target = files / "mod" / "kh2" / f["dest"]
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(MOD / f["dest"], target)
            patched += 1
    # The skins: every file the skin importers put in the mod folder under each prefix (obj/P_CX100*.mdlx / .a.us /
    # .mset and remastered/obj/P_CX100*/ textures), as it is on disk (P_CX100- and P_CX300-texture-policy.json moved some away).
    skin_files = 0
    for prefix in (*SKINS, LOBBY):
        for path in sorted(list((MOD / "obj").glob(prefix + "*")) + list((MOD / "remastered" / "obj").glob(prefix + "*/**/*"))):
            if path.is_file():
                target = files / "mod" / "kh2" / path.relative_to(MOD)
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(path, target)
                skin_files += 1
    for path in sorted(p for voices in VOICES for p in MOD.glob(voices)):
        target = files / "mod" / "kh2" / path.relative_to(MOD)
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(path, target)
        skin_files += 1
    # Endless Void's model, effects, HD textures and menu picture (new names: Panacea serves them from the mod folder).
    keyblade_files = 0
    for rel in make_endless_void_files.SHIP:
        source = MOD / rel
        for path in (sorted(p for p in source.rglob("*") if p.is_file()) if rel.endswith("/") else [source]):
            target = files / "mod" / "kh2" / path.relative_to(MOD)
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(path, target)
            keyblade_files += 1
    shutil.copy2(PANACEA, files / "DBGHELP.dll")
    (files / "dependencies").mkdir()
    for name in PANACEA_DEP_NAMES:
        shutil.copy2(PANACEA_DEPS / name, files / "dependencies" / name)
    shutil.copy2(SOURCE / "KH2CoopOnline.ps1", files / "KH2CoopOnline.ps1")
    (files / "kh2coop.ini").write_text(FRIEND_INI_TEMPLATE.format(connection=""), encoding="utf-8")
    listed = len(read_file_list(write_file_list(files)))  # last: every file under files/ is in place
    return (f"{labels} title labels, {patched} KKD/Sephiroth files, {skin_files} skin files: {', '.join(SKINS)}, "
            f"{keyblade_files} Endless Void files; {listed} files in the install list")


if __name__ == "__main__":
    main(sys.argv[1:])
