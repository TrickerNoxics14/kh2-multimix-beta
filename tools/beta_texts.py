"""The words of the public beta: its name, version, credits, the Mods Manager description and both README files.

The two downloads (tools/make_installer.py --beta makes both) differ only in how they are installed,
so everything after the install steps is written once, in COMMON.
"""
import pathlib
import re

ROOT = pathlib.Path(__file__).resolve().parent.parent
VERSION_FILE = ROOT / "src" / "dll" / "version.hpp"

TITLE = "Kingdom Hearts 2: Multimix (beta)"
# The skin authors (P_CX100 = Roxas and P_CX200 = KH3 clothes: TieuLink; P_CX300 = KH1 clothes: Mikote111). KSX wrote the
# Title Screen Skip LuaBackend mod (built in); our Auto Atlantica is our own code, inspired by his.
CREDITS = ("Mikote111 (KH1 clothes skin)", "TieuLink (Roxas skin and KH3 clothes skin)",
           "KSX (Title Screen Skip, his LuaBackend mod built into this mod; our own Auto Atlantica is inspired by his)")


def version(path=VERSION_FILE):
    """The version the game shows (kModVersion of the beta build), so the downloads never name another one."""
    try:
        found = re.search(r'kModVersion\[\]\s*=\s*"(Beta[^"]*)"', path.read_text(encoding="utf-8"))
    except OSError:
        found = None
    return found.group(1) if found else "Beta 3"


def description():
    return (f"Online co-op for 2 or 3 players for Kingdom Hearts II Final Mix. Open beta ({version()}). Steam version only. "
            "Keep it at the TOP of the mod list, and press Build after installing or updating. "
            "Press ONLINE on the title screen to host or join a party. Everyone should have the newest beta. The beta and the full version play together. Credits: " + "; ".join(CREDITS) + ". "
            "The skins and Title Screen Skip are used with their authors' permission. Research by co-developer JoaoVitorSCS1999 on Mods Manager and Panacea shaped this package.")


OPENKH_HEAD = """Kingdom Hearts 2: Multimix, {version} (build {build})
{line}

Online co-op for 2 or 3 players in Kingdom Hearts II Final Mix. This is an open beta: expect bugs, and please report them.
This zip is for OpenKH Mods Manager. You do not use Mods Manager? Take {other_zip} instead.
Use one of the two, not both.

You need
--------
- KINGDOM HEARTS HD 1.5+2.5 ReMIX on Steam, up to date. The Epic Games Store version does not work.
- OpenKH Mods Manager (https://github.com/OpenKH/OpenKh), set up for KH2 with Panacea (its own setup installs it).
- {version} on every PC that plays the beta. A friend with Beta 3 can still play with you, but some of the fixes only work on
  a PC that has the update. Older betas cannot join. The full version plays with it.

Install
-------
1. Do NOT unzip this file. In Mods Manager choose Install a new mod (Mods tab) and pick {zip}.
   The mod appears as "{title}".
2. Tick it and put it at the TOP of the mod list. When two mods change the same file, the one nearer the top wins. This mod
   brings its own Sora and Keyblade moves and title pictures, so a mod that changes Sora's moves does not work with it.
3. Press Build.
4. Start KH2 from Mods Manager or from Steam. Steam must be running.

Update: install the new zip over the old one (answer Yes), then press Build.
Remove: untick or delete the mod in Mods Manager, then press Build.
Did you use {other_zip} before? Run its Uninstall.cmd first.

"""

INSTALLER_HEAD = """Kingdom Hearts 2: Multimix, {version} (build {build})
{line}

Online co-op for 2 or 3 players in Kingdom Hearts II Final Mix. This is an open beta: expect bugs, and please report them.
This is the installer. You use OpenKH Mods Manager? Take {other_zip} instead. Use one of the
two, not both. Players with either download can play together.

You need
--------
- Windows, and KINGDOM HEARTS HD 1.5+2.5 ReMIX on Steam, up to date. The Epic Games Store version, Steam Deck and Linux are
  not supported.
- {version} on every PC that plays the beta. A friend with Beta 3 can still play with you, but some of the fixes only work on
  a PC that has the update. Older betas cannot join. The full version plays with it.
- About 3 GB of free space.

Install
-------
1. Unzip this file: right-click it > Extract All. Install.cmd does not work from inside the zip.
2. Close the game, then double-click Install.cmd. It finds your game, adds the mod and makes a desktop shortcut,
   "Kingdom Hearts 2 Multimix". It downloads nothing and does not touch your saves.
   Windows may warn about a file from the internet: click More info > Run anyway, or Run.
3. Start KH2 as usual or with the shortcut. Steam must be running.

If it cannot find your game, drag the folder with "KINGDOM HEARTS II FINAL MIX.exe" onto Install.cmd.
Did you have this mod in Mods Manager before? Delete it there and press Build first.
Update: unzip the new version and run its Install.cmd. It replaces whatever version of this mod is there.
Remove: double-click Uninstall.cmd. The game is put back as it was. Your co-op saves ("KH2 Coop saves") and settings
(kh2coop_player.ini) stay in the game folder; delete them yourself if you do not want them.

"""

COMMON = """New in Beta 3.4
---------------
- The shared bag: items and magic stay, also when the save a friend's game suddenly loads looks much like yours.
- Players 2 and 3 get Drive points and MP for every hit that takes their HP.
- After a Gummi mission the World Map shows everybody's ship again.
- Lingering Will: players 2 and 3 see all of his arrows.
- The flash of an enemy's hit no longer shows twice.
- Drive gauge: with every bar full, the small bar under MAX is full too.

New in Beta 3.3
---------------
- Pressing Start could close the game while Donald and Goofy were with you. Fixed.

New in Beta 3.2
---------------
- The shared bag: another save's bag in a friend's game can no longer empty it for the whole party, magic included.
- Gummi missions: a friend who went back to the World Map waits at the gate and can still fly along with Proceed. The Host's
  Start says so once before it leaves without them.
- Lights and other effects of an enemy no longer stay in a friend's game for good after a bad moment of the connection.
  Data Roxas's light balls did, for players 2 and 3.
- Roxas no longer turns to another player while his light balls are out, which flung them round much too fast.
- The lobby and Change Character no longer show still pictures instead of the characters when you open them again.

New in Beta 3.1
---------------
- Data Marluxia: friends can move again and see their HP, command menu and party.
- The ship fight before the last Xemnas: the game no longer closes when two players fire the Megalaser at the same time.
  One player fires at a time.
- Data Xemnas: two faults around the moment he grabs a player, which could close the Host's game.
- Lingering Will: his arrows stay on the player he aims at, and friends no longer get a second, hidden arrow.
- Drive Forms, summons and MP recharge take as long as when you play alone, and your friends no longer fill your Drive gauge.
- Moving effects of bosses no longer stay where they started on a friend's screen.

Play
----
On the title screen press ONLINE (top left; Y on a controller, O on the keyboard).
- Host: Host a Party, pick 2 or 3 players and Private or Public, then Start the Party. Invite a friend from the list, or tell
  them the six-character code. Then choose Load a Save or New Game.
  The number of players is only a maximum: you can start alone, and friends can join while you play. The Host can change it
  in the game too, and switch the party between Private and Public: the menu > Config > Co-op > Party. The choice is kept
  for the next party. Remove a Player in the same menu, or in Party Options in the lobby, takes somebody out.
  For a new game pick Play with the Party: after Play Alone nobody can join until you are back on the title screen.
  A party you host with the beta holds up to 3 players. Someone with the full version can host up to 6, and you can join.
- Friend: pick Enter a Code, Public Parties or Your Network, or accept a Steam invite. Start KH2 to the title
  screen BEFORE you accept: with KH2 closed, an invite may only open the game. The Host's save loads for you by itself.
- In the lobby the Host and every friend can pick a character with Change Character. Everybody there sees it change.
- Leave the Party asks first.
- Already in a game? Pick Online at a save point: the game asks, goes to the title screen and opens the ONLINE page there.
  Save first.
- Is the Host already playing? Join the same way. You get in when the Host is not in a fight, a menu or a cutscene.
- Cutscenes: Start opens Continue / Skip Scene while the scene plays on. A skip needs the votes of more than half of you;
  the Host can pick Skip a second time to skip at once. The bottom left shows how many want to skip.
  Game Over and a mission's Retry / Quit work the same way.
- Any player can press Start in a fight to pause the game for everybody. To go on, more than half of the players press
  Start. If the Host presses Start and then Start again while it is paused, the game goes on at once.
- Enemy HP: with two or more players, enemies have 50% more HP for each extra player (Up 50). The Host can set Normal,
  Up 50, Up 100 or Up 200. With the default, playing alone is the normal game.
- Lost the connection? ONLINE > Rejoin Last Party. Your place is kept for about 5 minutes.
- Settings: CO-OP CONFIG on the title screen is one page with all the choices side by side. In a game, open the menu >
  Config > Co-op (under Game Mode): Party, Party Rules, Your Screen and Invite a Friend. The Host sets the Party Rules.
NEW GAME and LOAD on the title screen are normal single player.

Also in it: three looks (Roxas, Sora in KH3 clothes, Sora in KH1 clothes), Title Screen Skip and Auto Atlantica (its music
stages count as passed, also when you play alone; turn it off in CO-OP CONFIG). Pick your look with Change Character in the
lobby, or with Character at a save point.

Good to know
------------
- The Host's game runs the story and keeps the save. Friends need no save of their own, and no story progress is saved
  for them.
- The item bag is shared. HP, MP, Drive gauge, level, munny and what you wear are your own.
- Everyone in the party can use, sell and wear what is in the bag, also a stranger from a public party. Open a public party
  only if that is fine for you, and save in a separate slot first.
- What you wear leaves with you: take off the party's gear before you leave for good.
- If the Host goes back to an older save, your munny, battle items and gear go back with it, if you were there when it was
  saved. Gear that save does not have yet does not come along. Your level stays.
- Co-op has its own saves, in the folder "KH2 Coop saves" in the game folder. They start as a copy of yours, made the first
  time. What you play alone later does not show up there. CO-OP CONFIG > Co-op Saves > Copy My Saves Again makes a new copy;
  your old co-op saves stay in that folder.
- LOAD on the title screen does not show the co-op saves. To go on with one alone, host a party and load it there.
- For a backup, copy the folder "KH2 Coop saves" and the file kh2coop_playthroughs.txt, both in the game folder.
- Three backups of the co-op saves are kept beside them. If the file is damaged, the newest good backup is loaded.
- In a party the game goes on behind menus and shops. Find a quiet spot first.
- One summon at a time for the whole party. While it is out nobody can Drive, and the next one can come a minute after it
  left. Stitch's HP and MP are shared out between you. Alone, summons work as always.
- CO-OP CONFIG takes the place of the Theater row on the title screen. Your Theater is back when the mod is off.

Known issues
------------
- Crashes are rare but still possible, also for the Host. Save often.
- After the Host loads an older save, something a friend wore can be missing or be there twice.
- A few enemies can be missing on a friend's screen for a moment after a room change.
- Mickey takes no damage while a friend plays him.
- Other mods that change the game with their own DLL are not supported.
- Donald or Goofy can leave for a moment when another player uses a Drive Form, a summon or a Limit. They come back.
- A few camera shots that film only the boss show just for the Host.
- Before some fights a page explains the rules. Every player closes their own page, so wait for each other there.
- A friend who is grabbed or thrown can shake instead of moving smoothly.

No ONLINE button?
-----------------
{no_button}
- Use the Steam version, up to date. To check it: Steam > right-click the game > Properties > Installed Files > Verify
  integrity of game files.
- Did Steam just update the game? Then the mod stays off until there is a new version of it.
Friends cannot find a party on your network? Allow the game in Windows Firewall.
KH2 closes or says "Not saved!" when you save? Allow it in Windows Security > Ransomware protection > Controlled folder
access, and make sure the disk is not full.

Report a bug
------------
Write it on the page where you downloaded this mod. Say what you were doing, when, how many players there were, who hosted
and which version you have ({version}; the title screen's CO-OP CONFIG shows it). Add the newest logs, best from every player.
{logs}
A log holds game events: rooms, fights, menus, errors. It holds no names, no Steam IDs (only the last 4 digits, to tell players
apart), no public addresses and no Windows user name.
Do not post logs from earlier versions, the settings files (.ini) or crash dumps (.dmp): those can hold private things.

Privacy
-------
No server, no account, no tracking, no updater. The players' games talk directly to each other, through Steam or your own network.
A public party shows your Steam name and its characters to people who look for one, at the title and while you play. Over
Steam, strangers can not join a private party or see your IP address. A network party (home network or Radmin VPN) has no code:
anybody on that network can join.

Credits
-------
Made by TrickerNoxics14 with contributors. Free software (GPL-3.0-or-later): KH2-Multimix-LICENSE.txt{license_place}.
The source code is its own download, KH2-Multimix-Source.zip, on the page you got this from.
Multimix started as a fork of an open-source GPL-3.0 project and has been almost completely rewritten since.
Used with permission:
{credits}
OpenKH (https://github.com/OpenKH/OpenKh, Apache-2.0) made the mod loader and Mods Manager.
JoaoVitorSCS1999's research on Mods Manager and Panacea (https://github.com/JoaoVitorSCS1999/KH-Modding-Workspace) shaped the
packages. Kingdom Hearts belongs to Square Enix and Disney; this is an unofficial fan project.
"""

OPENKH_NO_BUTTON = """- In Mods Manager: is Panacea set up, is the mod ticked, did you press Build?"""
OPENKH_LOGS = """The logs are the kh2coop_*.log files in the folder "KH2 Coop logs" in the game folder (Steam: right-click the game > Manage >
Browse local files). The newest 20 are kept, and a Build does not touch them. After a crash the title screen names the log."""

INSTALLER_NO_BUTTON = """- Run Install.cmd again: an antivirus can take a file away."""
INSTALLER_LOGS = """Double-click SendLogs.cmd: it puts the newest three on your desktop as KH2Coop-logs.zip. Attach that file."""


def _readme(head, build, **words):
    words.update(title=TITLE, version=version(), build=build, credits="\n".join("- " + c for c in CREDITS))
    words["line"] = "=" * len(f"Kingdom Hearts 2: Multimix, {words['version']} (build {build})")
    return (head + COMMON).format(**words)


def openkh_readme(build, zip_name, installer_zip):
    return _readme(OPENKH_HEAD, build, zip=zip_name, other_zip=installer_zip, no_button=OPENKH_NO_BUTTON, logs=OPENKH_LOGS,
                   license_place="")


def installer_readme(build, openkh_zip):
    return _readme(INSTALLER_HEAD, build, other_zip=openkh_zip, no_button=INSTALLER_NO_BUTTON, logs=INSTALLER_LOGS,
                   license_place=" (the licenses folder)")
