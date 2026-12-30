# Kingdom Hearts 2: Multimix (beta)

Play the story of Kingdom Hearts II Final Mix online with one or two friends.

**Download it here:** https://www.nexusmods.com/kingdomhearts2finalmix/mods/470

This repository only has the source code of the beta (Beta 3). You don't need it to play.

Needs KINGDOM HEARTS HD 1.5+2.5 ReMIX on Steam, on Windows. Epic Games does not work.

## Building the DLL (Windows)

1. Install "Desktop development with C++" from Visual Studio or its Build Tools.
2. In PowerShell, in this folder:

   ```powershell
   powershell -ExecutionPolicy Bypass -File tools\build_local.ps1 -Beta
   ```

3. `build\local-beta\kh2coop.dll` is the mod. Put it in place of the one in your install.

Only DLLs of the same code can play together. After a change, everyone in the party needs your build.

## What is where

| Folder | What it is |
|---|---|
| `src/dll` | the mod |
| `tools/gen_*.py` | make the generated headers |
| `tools/make_*.py` | make the mod's own files and the two downloads. They read your own copy of the game |
| `tools/installer` | the installer's scripts and the licenses of the parts it brings along |

Not in here: anything from the game itself, and the character skins, which belong to their authors.

## License

GPL-3.0-or-later, see `LICENSE`. Multimix started on 2026-10-29 as a fork of an open-source GPL-3.0 project and has been almost completely rewritten since.

Unofficial fan project. Kingdom Hearts belongs to Square Enix and Disney.
