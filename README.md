# Kingdom Hearts 2: Multimix (beta)

Play the story of Kingdom Hearts II Final Mix online with one or two friends.

**Download it here:** https://www.nexusmods.com/kingdomhearts2finalmix/mods/470

Needs KINGDOM HEARTS HD 1.5+2.5 ReMIX on Steam, on Windows. Epic Games does not work.

## Install with a mod manager

This repository is also the mod itself (Beta 3.3), so OpenKH Mods Manager can take it straight from here.

1. Set up [OpenKH Mods Manager](https://github.com/OpenKH/OpenKh) for KH2 with Panacea.
2. Choose Install a new mod, type `TrickerNoxics14/kh2-multimix-beta` and install it. It is about 130 MB.
3. Put it at the top of the mod list, tick it and press Build.
4. Start the game and press ONLINE on the title screen.

Did you install the beta from Nexus before? Remove that one first and use only one of them. You can play together with people who have the Nexus download. The KH3 clothes for Sora are only in the Nexus download: without them, a friend who wears them looks like normal Sora on your screen.

## Building the DLL (Windows)

1. Install "Desktop development with C++" from Visual Studio or its Build Tools.
2. In PowerShell, in this folder:

   ```powershell
   powershell -ExecutionPolicy Bypass -File tools\build_local.ps1 -Beta
   ```

3. `build\local-beta\kh2coop.dll` is the mod. Put it in place of the one in your install.

DLLs with the same number in `src/dll/link_number.hpp` can play together. A change only works on a PC that has your build, so give it to everyone in the party.

## What is where

| Folder | What it is |
|---|---|
| `src/dll` | the mod |
| `tools/gen_*.py` | make the generated headers |
| `tools/make_*.py` | make the mod's own files and the two downloads. They read your own copy of the game |
| `mod.yml`, `dll`, `obj`, `remastered`, `voice` | the finished mod, for mod managers |
| `tools/installer` | the installer's scripts and the licenses of the parts it brings along |

The character skins belong to their authors and are not under the license below.

## License

GPL-3.0-or-later, see `LICENSE`. Multimix started on 2026-10-29 as a fork of an open-source GPL-3.0 project and has been almost completely rewritten since.

Unofficial fan project. Kingdom Hearts belongs to Square Enix and Disney.
