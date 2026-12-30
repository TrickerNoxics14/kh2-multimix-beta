"""Where the tools find the game's own extracted files and OpenKH's programs. Neither is part of this repo.

Both sit in the workspace's research folder, next to the repo. KH2COOP_EXTRACTED names another folder with original/ and
remastered/ in it, KH2COOP_ASSET_OBJ another folder with only the game's obj files, KH2COOP_OPENKH_APPS OpenKH's Apps folder.
"""
import os
from pathlib import Path

RESEARCH = Path(__file__).resolve().parents[2] / "research"
EXTRACTED = Path(os.environ.get("KH2COOP_EXTRACTED", RESEARCH / "kh2_extract"))
GAME_OBJ = Path(os.environ.get("KH2COOP_ASSET_OBJ", EXTRACTED / "original" / "obj"))
OPENKH_APPS = Path(os.environ.get("KH2COOP_OPENKH_APPS", RESEARCH / "openkh" / "bin" / "openkh" / "Apps"))
