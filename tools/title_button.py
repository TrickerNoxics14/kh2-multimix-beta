"""The title screen's ONLINE button: a second button beside GAME SETTINGS, on the left, that opens the party lobby.

The PC game draws GAME SETTINGS (top right of the title) with its own layout machinery: title.2ld holds a LAYD layout
whose tables say "show sequence S, animation group A, at (x, y)" for each title state (menus up, menus leaving, ...), and
the picture is a strip in title texture 8 (HD copies 8..11 differ only in the key / pad glyph). ONLINE is the same: one
more sprite strip in a free box of the texture, copies of the GAME SETTINGS animations that draw it (fade in, shown, fade
out: the same timing), and a layout entry beside every GAME SETTINGS entry.

Two halves:
  * the picture (this module, run by tools/make_title_label.py on the player's PC): paint_button() paints the strip into
    the HD title textures 8..11 of every language;
  * the layout entries are added IN MEMORY by the DLL (src/dll/title_layout.cpp, title_button.cpp): a replacement title.2ld
    in the mod folder makes the title draw garbage (it loses the HD textures), so none is shipped. patch_title_2ld() below is
    the reference implementation of the same change on a file; the DLL's builder makes byte-identical output.

Formats (BAR, LAYD, SEQD), checked against the game's own parser (exe+0x190AE0,
0x194D60). The game's files are never kept in the repo.

  patch_title_2ld(data)            bytes of a title.2ld -> bytes with the button's layout entries (reference / tests)
  paint_button(rgba, source, icons, n)  RGBA array of title texture 8..11 -> the same with the button's strip painted in
"""
import struct

import numpy as np
from PIL import Image

# The strip's box on the 256x256 UV sheet (4 HD pixels per unit in the 1024 files, 2 in the 512 files). Empty in every
# title texture of every language (paint_button checks it).
STRIP_U, STRIP_V, STRIP_W, STRIP_H = 12, 162, 116, 22
# Where the button sits in the layout. The title shows layout x from about -86 to 590 (16:9; GAME SETTINGS ends 8 units before the
# right edge). The strip starts 13 units before its picture (a white bar that runs off the left edge), so the picture lands 8-10
# units inside the left edge: the mirror of GAME SETTINGS.
BUTTON_X, BUTTON_Y = -90, 14
BAR_TOP, BAR_BOTTOM = 6, 6  # rows of the strip the white bar leaves free
TITLE_LABEL_TEXT_STYLE = "ONLINE"
GAME_SETTINGS_AGROUPS = (23, 24, 25)  # fade in after a delay, shown, fade out


# ---------------------------------------------------------------------------------------------------------- BAR
def bar_entries(d):
    if d[:4] != b"BAR\x01":
        raise ValueError("not a BAR")
    count = struct.unpack_from("<I", d, 4)[0]
    out = []
    for i in range(count):
        typ, dup, name, off, size = struct.unpack_from("<HH4sII", d, 16 + i * 16)
        out.append(dict(index=i, type=typ, dup=dup, name=name, off=off, size=size))
    return out


# --------------------------------------------------------------------------------------------------------- LAYD
def parse_layd(b):
    if b[:4] != b"LAYD":
        raise ValueError("not a LAYD")
    ver, l1c, l1o, l2c, l2o, sc, so = struct.unpack_from("<7i", b, 4)
    l1 = [struct.unpack_from("<6i", b, l1o + i * 24) for i in range(l1c)]
    l2 = [struct.unpack_from("<hh4i", b, l2o + i * 20) for i in range(l2c)]
    offs = list(struct.unpack_from("<%di" % sc, b, so)) + [len(b)]
    seqs = [bytes(b[offs[i]:offs[i + 1]]) for i in range(sc)]
    return dict(ver=ver, l1=l1, l2=l2, seqs=seqs)


def build_layd(ver, l1, l2, seqs):
    l1o = 0x20
    l2o = l1o + 24 * len(l1)
    so = l2o + 20 * len(l2)
    out = bytearray(struct.pack("<4s7i", b"LAYD", ver, len(l1), l1o, len(l2), l2o, len(seqs), so))
    for e in l1:
        out += struct.pack("<6i", *e)
    for g in l2:
        out += struct.pack("<hh4i", *g)
    pos = so + 4 * len(seqs)
    for s in seqs:
        out += struct.pack("<i", pos)
        pos += len(s)
    for s in seqs:
        out += s
    return bytes(out)


# --------------------------------------------------------------------------------------------------------- SEQD
SECTIONS = (("sprites", 44), ("parts", 20), ("groups", 4), ("anims", 144), ("agroups", 36))


def parse_seqd(b):
    if b[:4] != b"SEQD":
        raise ValueError("not a SEQD")
    head = struct.unpack_from("<12I", b, 0)
    out = {"magic": head[0], "version": head[1]}
    expect = 0x30
    for i, (name, size) in enumerate(SECTIONS):
        count, off = head[2 + 2 * i], head[3 + 2 * i]
        if off != expect:
            raise ValueError("SEQD sections are not contiguous (%s at %#x, expected %#x)" % (name, off, expect))
        out[name] = [bytes(b[off + k * size:off + (k + 1) * size]) for k in range(count)]
        expect = off + count * size
    if expect != len(b):
        raise ValueError("SEQD has %d bytes after its last section" % (len(b) - expect))
    return out


def build_seqd(s):
    head = [s["magic"], s["version"]]
    off = 0x30
    body = bytearray()
    for name, size in SECTIONS:
        head += [len(s[name]), off]
        for rec in s[name]:
            assert len(rec) == size, name
            body += rec
        off += len(s[name]) * size
    return struct.pack("<12I", *head) + bytes(body)


def add_button_to_seqd(seqd, width_uv):
    """Appends the strip sprite, its part and group and copies of the GAME SETTINGS animations that show it.
    Returns (new SEQD bytes, {old animation group: new animation group})."""
    s = parse_seqd(seqd)
    ags = [struct.unpack_from("<hh", rec, 0) for rec in s["agroups"]]
    group_of = set()
    for ag in GAME_SETTINGS_AGROUPS:
        first, count = ags[ag]
        for a in range(first, first + count):
            group_of.add(struct.unpack_from("<i", s["anims"][a], 4)[0])
    if len(group_of) != 1:
        raise ValueError("the GAME SETTINGS animations use %d sprite groups, expected 1" % len(group_of))
    old_group = group_of.pop()
    first_part, part_count = struct.unpack_from("<hh", s["groups"][old_group], 0)
    ref_sprite = struct.unpack_from("<i", s["parts"][first_part + part_count - 1], 16)[0]  # colours: plain 0x80808080

    new_sprite = len(s["sprites"])
    rec = bytearray(s["sprites"][ref_sprite])
    struct.pack_into("<4i", rec, 4, STRIP_U, STRIP_V, STRIP_U + width_uv, STRIP_V + STRIP_H)
    s["sprites"].append(bytes(rec))
    new_part = len(s["parts"])
    s["parts"].append(struct.pack("<5i", 0, 0, width_uv, STRIP_H, new_sprite))
    new_group = len(s["groups"])
    s["groups"].append(struct.pack("<hh", new_part, 1))

    mapping = {}
    for ag in GAME_SETTINGS_AGROUPS:
        first, count = ags[ag]
        base = len(s["anims"])
        for a in range(first, first + count):
            anim = bytearray(s["anims"][a])
            struct.pack_into("<i", anim, 4, new_group)
            s["anims"].append(bytes(anim))
        agroup = bytearray(s["agroups"][ag])
        struct.pack_into("<h", agroup, 0, base)
        mapping[ag] = len(s["agroups"])
        s["agroups"].append(bytes(agroup))
    return build_seqd(s), mapping


# ------------------------------------------------------------------------------------------------------- 2LD
def is_game_settings(entry, texture, sequence):
    tex, seq, ag, _frame, x, y = entry
    return tex == texture and seq == sequence and ag in GAME_SETTINGS_AGROUPS and x > 300 and y in (13, 14)


def patch_title_2ld(data, x=BUTTON_X, y=BUTTON_Y, width_uv=STRIP_W):
    """title.2ld bytes -> title.2ld bytes with the ONLINE button. Raises ValueError when the file is not the game's."""
    entries = bar_entries(data)
    lay = [e for e in entries if data[e["off"]:e["off"] + 4] == b"LAYD"]
    if len(lay) != 1:
        raise ValueError("expected one LAYD entry, found %d" % len(lay))
    e = lay[0]
    if e["off"] + e["size"] + 16 < len(data) or any(o["off"] > e["off"] for o in entries):
        raise ValueError("the LAYD entry is not the last one")
    layd = parse_layd(bytes(data[e["off"]:e["off"] + e["size"]]))
    l1, l2, seqs = layd["l1"], layd["l2"], layd["seqs"]

    found = {(c[0], c[1]) for c in l1 if c[2] in GAME_SETTINGS_AGROUPS and c[4] > 300 and c[5] in (13, 14)}
    if len(found) != 1:
        raise ValueError("cannot find the GAME SETTINGS entries (%s)" % sorted(found))
    texture, sequence = found.pop()
    if any(is_game_settings(c, texture, sequence) and c[4] < 300 for c in l1):
        raise ValueError("already patched")

    seqs = list(seqs)
    seqs[sequence], mapping = add_button_to_seqd(seqs[sequence], width_uv)

    new_l1, new_l2, expect = [], [], 0
    for first, count, *rest in l2:
        if first != expect:
            raise ValueError("layout groups are not contiguous")
        expect = first + count
        start = len(new_l1)
        for c in l1[first:first + count]:
            new_l1.append(c)
            if is_game_settings(c, texture, sequence):
                new_l1.append((c[0], c[1], mapping[c[2]], c[3], x, y))
        new_l2.append((start, len(new_l1) - start, *rest))
    if expect != len(l1):
        raise ValueError("%d layout entries are in no group" % (len(l1) - expect))
    added = len(new_l1) - len(l1)
    if added == 0:
        raise ValueError("no GAME SETTINGS entry in any group")

    new_layd = build_layd(layd["ver"], new_l1, new_l2, seqs)
    out = bytearray(data[:e["off"]])
    out += new_layd
    out += b"\0" * (-len(out) % 16)
    struct.pack_into("<I", out, 16 + e["index"] * 16 + 12, len(new_layd))
    return bytes(out)


# ---------------------------------------------------------------------------------------------------- the picture
INK = (46, 46, 46)          # the text colour of the GAME SETTINGS strip
# The button in the game's icon sheet (msg/<language>/fontimage.bar, picture 2; 48 x 48 of 1024): title texture -> column, row.
SHEET_CELLS = {8: (20, 5), 9: (13, 1), 10: (4, 3), 11: (5, 4)}
BUTTON_PX, BUTTON_MIDDLE_PX = 66, 114  # its height and its middle: as big as the button of GAME SETTINGS
TEXT_PX = BUTTON_MIDDLE_PX + 51        # where the word starts


def button_picture(sheet, variant, size_px):
    """The game's own picture of the button (O key, Xbox Y, PlayStation Triangle, the top one of four) from its icon sheet,
    an RGBA image `size_px` high or wide."""
    cell = sheet.shape[1] * 3 // 64  # 48 of 1024
    col, row = SHEET_CELLS[variant]
    icon = sheet[row * cell:(row + 1) * cell, col * cell:(col + 1) * cell]
    ink = icon[:, :, 3] > 8
    if not ink.any():
        raise ValueError("no button picture at %d, %d of the icon sheet" % (col, row))
    rows, cols = np.nonzero(ink.any(axis=1))[0], np.nonzero(ink.any(axis=0))[0]
    icon = Image.fromarray(icon[rows[0]:rows[-1] + 1, cols[0]:cols[-1] + 1])
    f = size_px / max(icon.size)
    return icon.resize((round(icon.width * f), round(icon.height * f)), Image.LANCZOS)


_glyph_cache = {}


def _coverage(rgba):
    """How much of each pixel is dark ink: the strip's text is dark on a white 80 percent bar, so the ink is what stays
    dark after compositing on white."""
    a = rgba[:, :, 3].astype(np.float32) / 255.0
    comp = rgba[:, :, :3].astype(np.float32).mean(axis=2) * a + 255.0 * (1.0 - a)
    return np.clip((255.0 - comp) / (255.0 - INK[0]), 0.0, 1.0)


def _label_glyphs(source):
    """The letters of GAME SETTINGS cut from `source` (an RGBA array of an English 1024 texture 8) as RGBA arrays in the
    text colour: {letter: array}. The strip is [key][gears] GAME SETTINGS, so the text is the last twelve letters."""
    key = id(source)
    if key in _glyph_cache:
        return _glyph_cache[key]
    s = source.shape[1] // 256
    if s != 4:
        raise ValueError("the text source must be a 1024 texture")
    y0, y1 = 232 * s, 254 * s + 4
    cov = _coverage(source[y0:y1])
    ink = cov > 0.35
    rows = np.nonzero(ink[:, 130 * s:].any(axis=1))[0]
    top, bottom = rows.min(), rows.max() + 1
    cols = np.nonzero(ink[top:bottom].any(axis=0))[0]
    runs, start, last = [], None, None
    for x in cols:
        if start is None:
            start = x
        elif x - last > 1:
            runs.append((start, last + 1))
            start = x
        last = x
    runs.append((start, last + 1))
    letters = runs[-12:]
    if len(letters) != 12:
        raise ValueError("found %d runs in the GAME SETTINGS text" % len(runs))
    glyph = {}
    for ch, (a, b) in zip("GAMESETTINGS", letters):
        if ch in glyph:
            continue
        c = cov[top:bottom, max(0, a - 1):b + 1]
        g = np.zeros(c.shape + (4,), np.uint8)
        g[:, :, 0], g[:, :, 1], g[:, :, 2] = INK
        g[:, :, 3] = np.clip(c * 255, 0, 255).astype(np.uint8)
        glyph[ch] = g
    _glyph_cache[key] = glyph
    return glyph


def _o_from_g(g):
    """O: the left part of the game's G (its curve, before the bar in the middle) and the same mirrored."""
    h, w = g.shape[:2]
    middle = g[int(h * .35):int(h * .65), :, 3] > 60
    stem = int(np.nonzero(middle.all(axis=0))[0].max()) + 1 if middle.all(axis=0).any() else w // 5
    empty = np.nonzero(~middle[:, stem:].any(axis=0))[0]
    if not len(empty):
        raise ValueError("no gap inside the G")
    left = g[:, :stem + int(empty.max()) // 2 + 1]
    left = left[:, :w // 2]
    straight = np.repeat(left[:, -1:], w - 2 * left.shape[1], axis=1)
    return np.concatenate([left, straight, left[:, ::-1]], axis=1)


def label_image(source_texture, height_px):
    """ONLINE in the style of the GAME SETTINGS text, as an RGBA array `height_px` tall at 4 px per UV unit."""
    glyph = _label_glyphs(source_texture)
    n, i, e, g = glyph["N"], glyph["I"], glyph["E"], glyph["G"]
    ch = n.shape[0]
    stem = max(3, int(round(np.mean((i[:, :, 3] > 100).sum(axis=1)))))
    # L: the E without its upper arms
    l = e.copy()
    arm = max(3, int(round(ch * 0.2)))
    l[: ch - arm, stem + 2:, 3] = 0
    o = _o_from_g(g)
    gap = max(3, int(round(ch * 0.09)))
    parts = [o, n, l, i, n, e]
    width = sum(p.shape[1] for p in parts) + gap * (len(parts) - 1)
    out = np.zeros((height_px, width, 4), np.uint8)
    top = (height_px - ch) // 2
    x = 0
    for p in parts:
        sub = out[top:top + ch, x:x + p.shape[1]]
        np.maximum(sub, p[: sub.shape[0], : sub.shape[1]], out=sub)
        x += p.shape[1] + gap
    return out


def strip_image(source_texture, sheet, variant):
    """The whole button strip at 4 px per UV unit: [key or pad button] ONLINE."""
    w, h = STRIP_W * 4, STRIP_H * 4
    text = Image.fromarray(label_image(source_texture, 40))
    x = TEXT_PX
    # the white bar behind the button: the GAME SETTINGS strip has one too (80 percent white, soft at its open end);
    # this one starts off the left edge of the screen
    bar = np.zeros((h, w, 4), np.uint8)
    bar[:, :, :3] = 255
    ramp = np.arange(w, dtype=np.float32)
    alpha = 204.0 * np.clip((x + text.width + 64 - ramp) / 40.0, 0, 1)  # hard at the screen edge, soft where it ends
    bar[BAR_TOP:h - BAR_BOTTOM, :, 3] = alpha.astype(np.uint8)[None, :]
    strip = Image.fromarray(bar)
    button = button_picture(sheet, variant, BUTTON_PX)
    strip.alpha_composite(button, (BUTTON_MIDDLE_PX - button.width // 2, (h - button.height) // 2))
    strip.alpha_composite(text, (x, (h - text.height) // 2))
    if x + text.width > w:
        raise ValueError("the label does not fit its box (%d > %d)" % (x + text.width, w))
    return strip


def paint_button(rgba, source_texture, sheet, variant):
    """`rgba`: array of one title texture (variant = 8..11, its file number); returns a copy with the strip in its box."""
    h, w = rgba.shape[:2]
    scale = w // 256
    box = (STRIP_U * scale, STRIP_V * scale, (STRIP_U + STRIP_W) * scale, (STRIP_V + STRIP_H) * scale)
    if rgba[box[1]:box[3], box[0]:box[2], 3].any():
        raise ValueError("the strip's box is not empty in this texture")
    strip = strip_image(source_texture, sheet, variant)
    strip = strip.resize((STRIP_W * scale, STRIP_H * scale), Image.LANCZOS) if scale != 4 else strip
    out = rgba.copy()
    out[box[1]:box[3], box[0]:box[2]] = np.array(strip)
    return out


if __name__ == "__main__":
    import sys
    # preview: py tools/title_button.py <english texture 8 png> <english icon sheet png> <out.png>
    src, icons = (np.array(Image.open(p).convert("RGBA")) for p in sys.argv[1:3])
    sheet = Image.new("RGBA", (STRIP_W * 4 + 20, (STRIP_H * 4 + 10) * 4 + 10), (255, 255, 255, 255))
    for i, v in enumerate((8, 9, 10, 11)):
        sheet.alpha_composite(strip_image(src, icons, v), (10, 10 + i * (STRIP_H * 4 + 10)))
    sheet.convert("RGB").save(sys.argv[3])
