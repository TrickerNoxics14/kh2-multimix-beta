"""Make Roxas's battle voice bank for every world (look_voice.cpp: a Roxas look speaks with Roxas's lines).

  py tools/make_roxas_voice.py --stock-root <OpenKH extraction of KH2, with original/> [--out runtime/mod/kh2]

The game has Roxas's battle voice only for Twilight Town (voice/us/battle/tt0_roxas.win32.scd, the prologue's player,
member 14 "roxas"). A room loads the player's bank as <world>0_<member name>.win32.scd, so a Roxas look in any other
world finds no bank. This writes a copy of tt0_roxas under every other world's name. Files of the game's own are never
written.
"""
import argparse
import pathlib
import shutil
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
# The worlds' voice file prefixes, in the game's order (exe+0x717210)
VOICE_WORLDS = ('zz', 'es', 'tt', 'di', 'hb', 'bb', 'he', 'al', 'mu', 'po', 'lk', 'lm', 'dc', 'wi', 'nm', 'wm', 'ca', 'tr', 'eh')
SOURCE = 'tt0_roxas.win32.scd'


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--stock-root', type=pathlib.Path, required=True)
    p.add_argument('--out', type=pathlib.Path, default=ROOT.parent / 'runtime' / 'mod' / 'kh2')
    a = p.parse_args()
    voice_src = a.stock_root / 'original' / 'voice' / 'us' / 'battle'
    source = voice_src / SOURCE
    if not source.is_file():
        sys.exit(f'{source} is missing: no Roxas voice banks (a Roxas look keeps Sora\'s voice)')
    dest = a.out / 'voice' / 'us' / 'battle'
    dest.mkdir(parents=True, exist_ok=True)
    made = 0
    for world in VOICE_WORLDS:
        name = f'{world}0_roxas.win32.scd'
        if (voice_src / name).is_file():
            continue  # the game's own (tt)
        shutil.copyfile(source, dest / name)
        made += 1
    print(f'{made} Roxas voice banks in {dest}')


if __name__ == '__main__':
    main()
