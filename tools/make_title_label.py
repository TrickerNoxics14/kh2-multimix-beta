"""Builds the title-screen menu label textures for the co-op mod.

Every language's title label sheet gets its THEATER row redrawn with a new
caption, assembled from letters cut out of the game's own label textures;
unless switched off, the ONLINE button strip is painted as well. The results
are written below OUT_DIR under the game-relative path. Nothing that comes
from the game is kept in the repo.

Usage:
  py tools/make_title_label.py [OUT_DIR] [--sheet FILE.png] [--no-mods]
                               [--label TEXT] [--no-button]\n"""
import math
import os
from pathlib import Path
from re import compile as regex
from sys import argv, exit as _quit, path as sys_path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent
sys_path.insert(0, str(HERE))
import title_button  # noqa: E402

REPO = HERE.parent
TITLE_ASSET_BASE = Path(os.environ.get(
    "KH2COOP_ASSET_BASE",
    r"D:\SteamLibrary\steamapps\common\KINGDOM HEARTS openkh\data\kh2"))
OPENKH_INSTALL_DIR = Path(r"D:\SteamLibrary\steamapps\common\KINGDOM HEARTS openkh")
OWN_MOD = "KH2 Coop"

ENGLISH_REL = "remastered/menu/fm/title.2ld/US_title_2ld8.png"
ICON_SHEET_REL = "remastered/msg/us/fontimage.bar/US_fontimage_bar2.png"  # every key and pad button of the game
TITLE_LABEL_FILE_RE = regex(r"^(-|[A-Z]{2}_title_2ld)(8|9|10|11)\.png$")
LANG_OF_PREFIX = dict([("-", "EN"), ("US_", "EN"), ("UK_", "EN"), ("FR_", "FR"),
                       ("GR_", "DE"), ("IT_", "IT"), ("SP_", "ES")])

# Vertical bands (top, bottom) of the menu rows, in a 256-high texture space.
TITLE_ROW_BANDS = dict(new=(33, 53), load=(57, 77), theater=(80, 100), back=(133, 153))
CAP_ORDER = ("theater", "load", "new", "back")
CAPTION_SOURCE_ROW = CAP_ORDER[0]

_ROW_ORDER = ("new", "load", "theater", "back")
_WORDS = {
    "EN": ("NEW GAME", "LOAD", "THEATER", "BACK"),
    "FR": ("NOUVELLE PARTIE", "CHARGER UNE PARTIE", "THÉÂTRE", "RETOUR"),
    "DE": ("NEUES SPIEL", "LADEN", "KINO", "ZURÜCK"),
    "IT": ("NUOVO GIOCO", "CARICA", "TEATRO", "INDIETRO"),
    "ES": ("NUEVA PARTIDA", "CARGAR", "ESCENAS", "ATRÁS"),
}
TITLE_ROW_TEXTS = {lang: dict(zip(_ROW_ORDER, words)) for lang, words in _WORDS.items()}
DEFAULT_LABEL = {
    "EN": "LOAD (CO-OP)",
    "FR": "CHARGER (CO-OP)",
    "DE": "LADEN (KOOP)",
    "IT": "CARICA (CO-OP)",
    "ES": "CARGAR (CO-OP)",
}

INK = 24        # alpha from which a column counts as ink when splitting letters
FAINT = 4       # alpha from which a pixel counts as ink when trimming a letter


def lang_and_copy(name):
    hit = TITLE_LABEL_FILE_RE.match(name)
    if not hit:
        return None, None
    prefix = "-" if name.startswith("-") else name[:3]
    return LANG_OF_PREFIX.get(prefix), int(hit.group(2))


def load_rgba(path):
    return np.array(Image.open(path).convert("RGBA"))


# ---------------------------------------------------------------- sources

def mod_roots(use_mods):
    order = OPENKH_INSTALL_DIR / "mods-KH2.txt"
    if not use_mods or not order.is_file():
        return []
    lines = [ln.strip() for ln in order.read_text(encoding="utf-8").splitlines()]
    return [OPENKH_INSTALL_DIR / "mods" / "kh2" / n for n in lines if n and n != OWN_MOD]


def list_targets(roots):
    found = set()
    for root in [TITLE_ASSET_BASE] + roots:
        for p in root.glob("remastered/menu/*/title.2ld/*.png"):
            if TITLE_LABEL_FILE_RE.match(p.name):
                found.add(p.relative_to(root).as_posix())
    return sorted(found)


def find_source(rel, roots):
    candidates = (root / rel for root in roots + [TITLE_ASSET_BASE])
    return next((p for p in candidates if p.is_file()), None)


# ---------------------------------------------------------------- reading glyphs

def ink_runs(mask, join):
    """[start, end) runs of True; runs parted by fewer than `join` empty columns merge."""
    runs = []
    n = len(mask)
    x = 0
    while x < n:
        if mask[x]:
            begin = x
            while x < n and mask[x]:
                x += 1
            if runs and begin - runs[-1][1] < join:
                runs[-1][1] = x
            else:
                runs.append([begin, x])
        else:
            x += 1
    return runs


def harvest(img, lang):
    """Cut the letters out of one label sheet.

    Gives {'glyphs': {char: rgba}, 'rows': {row: {'top','bot','start'}},
           'gaps': [letter gaps], 'words': [word gaps]}; gaps in 1/256 units.
    """
    width = img.shape[1]
    scale = width / 256
    join = max(1, int(0.75 * scale))
    info = {"glyphs": {}, "rows": {}, "gaps": [], "words": []}
    for row, (a, b) in TITLE_ROW_BANDS.items():
        y0, y1 = round(a * scale), round(b * scale)
        band = img[slice(y0, y1)]
        runs = ink_runs((band[..., 3] > INK).any(axis=0), join)
        text = TITLE_ROW_TEXTS[lang][row]
        letters = text.replace(" ", "")
        n = len(letters)
        if len(runs) > n and runs[n][0] - runs[n - 1][1] > 8 * scale:
            runs = runs[:n]
        if len(runs) != n or not runs:
            continue
        # index (counted in letters) of every letter that a space follows
        space_after = {len(text[:k].replace(" ", "")) - 1
                       for k, ch in enumerate(text) if ch == " "}
        tops, bots = [], []
        for ch, (s, e) in [(c, r) for c, r in zip(letters, runs) if c.isascii()]:
            piece = band[:, max(0, s - 1):min(width, e + 1)]
            ink_rows = np.where((piece[..., 3] > FAINT).any(axis=1))[0]
            if len(ink_rows) == 0:
                continue
            t, bt = ink_rows[0], ink_rows[-1] + 1
            info["glyphs"].setdefault(ch, piece[t:bt].copy())
            tops.append(t)
            bots.append(bt)
        for i in range(len(runs) - 1):
            gap = (runs[i + 1][0] - runs[i][1]) / scale
            info["words" if i in space_after else "gaps"].append(gap)
        info["rows"][row] = {
            "top": int(np.median(tops)) if tops else None,
            "bot": int(np.median(bots)) if bots else None,
            "start": runs[0][0],
        }
    return info


_cache = {}


def harvest_file(path, lang):
    key = (str(path), lang)
    if key not in _cache:
        _cache[key] = harvest(load_rgba(path), lang)
    return _cache[key]


def glyph_set(source, copy):
    """The source's own letters first, then those of the same copy in other languages."""
    primary = harvest_file(source, lang_and_copy(source.name)[0])
    glyphs = dict(primary["glyphs"])
    folders = [source.parent] + sorted(TITLE_ASSET_BASE.glob("remastered/menu/*/title.2ld"))
    me = source.resolve()
    for folder in folders:
        for p in sorted(folder.glob(f"*{copy}.png")):
            lang, n = lang_and_copy(p.name)
            if lang is None or n != copy or p.resolve() == me:
                continue
            for ch, g in harvest_file(p, lang)["glyphs"].items():
                glyphs.setdefault(ch, g)
    return primary, glyphs


# ---------------------------------------------------------------- missing letters

def resize(arr, w, h):
    return np.array(Image.fromarray(arr).resize((w, h), Image.LANCZOS))


def at_height(g, h):
    """The glyph scaled to cap height h; the width follows in proportion."""
    if g.shape[0] != h:
        return resize(g, max(1, round(g.shape[1] * h / g.shape[0])), h)
    return g


def get_glyph(ch, glyphs, h):
    """Glyph for `ch` at height h; F, parentheses and the dash are derived from E, C and L."""
    if ch in glyphs:
        return at_height(glyphs[ch], h)
    if ch == "F":
        g = get_glyph("E", glyphs, h).copy()
        g[int(h * 0.72):, max(2, int(g.shape[1] * 0.22)):, 3] = 0
        return g
    if ch in "()":
        c = get_glyph("C", glyphs, h)
        half = c[:, :max(2, int(c.shape[1] * 0.42))]
        return half if ch == "(" else half[:, ::-1].copy()
    if ch == "-":
        l = get_glyph("L", glyphs, h)
        full = np.nonzero((l[..., 3] > INK).mean(axis=1) > 0.6)[0]
        stroke = l[full.min():full.max() + 1] if len(full) else l[-2:]
        stroke = stroke[:, :max(2, int(l.shape[1] * 0.7))]
        canvas = np.zeros((h, stroke.shape[1], 4), np.uint8)
        top = h // 2 - stroke.shape[0] // 2
        canvas[top:top + stroke.shape[0]] = stroke
        return canvas
    raise KeyError(ch)


# ---------------------------------------------------------------- drawing

def metrics(primary, scale, row_h):
    """Cap line (inside the row), letter gap, word gap (px) and left margin (px)."""
    cap = None
    for r in CAP_ORDER:
        info = primary["rows"].get(r)
        if info and info["top"] is not None:
            cap = (info["top"], info["bot"])
            break
    if cap is None:
        cap = (int(3 * scale / 4), int(row_h - 3 * scale / 4))
    gap = (float(np.median(primary["gaps"])) if primary["gaps"] else 3.0) * scale
    word = float(np.median(primary["words"])) * scale if primary["words"] else gap * 3
    starts = [i["start"] / scale for i in primary["rows"].values()]
    left = float(min(starts)) * scale if starts else 0.0
    return cap, gap, word, left


def move_window(pieces, start, gap, word, f):
    """Lay the glyphs out from x=`start`: ([(glyph, x)], x after the last one).

    A None piece is a space. Spacing is scaled by f.
    """
    x = start
    spots = []
    for p in pieces:
        if p is not None:
            x += gap * f if spots else 0.0
            spots.append((p, x))
            x += p.shape[1]
        else:
            x += (word - gap) * f
    return spots, x


def build_label(source_img, text, glyphs, primary):
    scale = source_img.shape[1] / 256
    y0, y1 = (round(v * scale) for v in TITLE_ROW_BANDS[CAPTION_SOURCE_ROW])
    height = y1 - y0
    (top, bot), gap, word, left = metrics(primary, scale, height)
    pieces = [None if ch == " " else get_glyph(ch, glyphs, bot - top) for ch in text]

    def extent(f):
        return move_window(pieces, 0.0, gap, word, f)[1]

    room = 256 * scale - left - scale
    f = 1.0
    while extent(f) > room and f > 0.2:
        f -= 0.05
    total = extent(f)

    strip = np.zeros((height, int(np.ceil(256 * scale)), 4), np.uint8)
    for p, x in move_window(pieces, left, gap, word, f)[0]:
        xi = int(round(x))
        w = min(p.shape[1], strip.shape[1] - xi)
        area = strip[top:bot, xi:xi + w]
        strip[top:bot, xi:xi + w] = np.maximum(area, p[:, :w])
    if total > room:
        strip = resize(strip, int(strip.shape[1] * room / total), height)

    result = source_img.copy()
    result[y0:y1] = 0
    n = min(strip.shape[1], result.shape[1])
    result[y0:y1, :n] = strip[:, :n]
    return result


# ---------------------------------------------------------------- main

def contact_sheet(images, path):
    cols, cw, ch = 4, 512, 252
    rows = math.ceil(len(images) / cols)
    sheet = Image.new("RGBA", (cols * cw, rows * ch), (40, 40, 60, 255))
    for i, arr in enumerate(images):
        s = arr.shape[1] / 256
        crop = Image.fromarray(arr[round(30 * s):round(156 * s)]).resize((cw, ch), Image.LANCZOS)
        sheet.alpha_composite(crop, ((i % cols) * cw, (i // cols) * ch))
    sheet.save(path)


def take_option(args, flag):
    """Remove `flag VALUE` from args and give back VALUE; None if the flag is absent."""
    if flag not in args:
        return None
    at = args.index(flag)
    value = args[at + 1]
    del args[at:at + 2]
    return value


def main() -> None:
    args = argv[1:]
    use_mods = "--no-mods" not in args
    button = "--no-button" not in args
    sheet = take_option(args, "--sheet")
    fixed = take_option(args, "--label")
    args = [a for a in args if a not in ("--no-mods", "--no-button")]
    out_dir = Path(args[0]) if args else REPO / "build" / "mod_assets"

    roots = mod_roots(use_mods)
    english = None
    if button:
        src = find_source(ENGLISH_REL, roots)
        if src is None:
            _quit("the English title texture (US_title_2ld8.png) was not found: "
                  "cannot draw the ONLINE button")
        english = load_rgba(src)
        src = find_source(ICON_SHEET_REL, roots)
        if src is None:
            _quit(f"the game's icon sheet ({ICON_SHEET_REL}) was not found: cannot draw the ONLINE button")
        icons = load_rgba(src)

    done = []
    jobs = []
    for rel in list_targets(roots):
        lang, copy = lang_and_copy(rel.rsplit("/", 1)[-1])
        source = find_source(rel, roots)
        if lang is not None and source is not None:
            jobs.append((rel, lang, copy, source))
    for rel, lang, copy, source in jobs:
        text = DEFAULT_LABEL[lang] if fixed is None else fixed
        primary, glyphs = glyph_set(source, copy)
        try:
            img = build_label(load_rgba(source), text, glyphs, primary)
        except KeyError as missing:
            print(f"skipped {rel}: no letter {missing} in this texture set")
            continue
        if button:
            img = title_button.paint_button(img, english, icons, copy)
        dest = out_dir / rel
        dest.parent.mkdir(exist_ok=True, parents=True)
        Image.fromarray(img).save(dest)
        try:
            note = str(source.relative_to(TITLE_ASSET_BASE))
        except ValueError:
            note = source.name
        print(f"{rel}: {text} from {note}")
        done.append(img)

    if sheet and done:
        contact_sheet(done, sheet)
    print(f"{len(done)} label textures -> {out_dir}")


if __name__ == "__main__":
    main()
