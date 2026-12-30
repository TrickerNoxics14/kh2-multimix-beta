"""The lobby page's own pictures: obj/LOBBY_<character id>.a.us (a character, standing), obj/LOBBY_beam.a.us, and their HD pictures.

Usage: py -3 tools/make_lobby_figures.py PICTURES_DIR [MOD_DIR]
  PICTURES_DIR holds <character id>.png (cut-outs with a see-through background, any size); MOD_DIR is the mod folder the
  files go into (default ../runtime/mod/kh2).
Every character stands on the same row of the picture and is as tall beside Sora as in the game (src/dll/lobby_page_layout.hpp:
kFigureField, kFigureFoot, kFigureHigh); a picture whose Keyblade hangs below its feet says so in SHAPES.
Each file is laid out like a character's own menu face (obj/P_CX400.a.us): a BAR with two entries named "face", a picture of
256 colours (IMGD) and a layout (SEQD) whose look 0 is the whole picture. src/dll/lobby_page.cpp FigureOf reads it through
face_file.cpp. The game shows the HD picture (remastered/obj/LOBBY_<id>.a.us/-0.dds) in its place, cut for cut.
"""
import io
import pathlib
import struct
import sys

import numpy as np
from PIL import Image

FIELD, FOOT, SORA = 256, 224, 212  # lobby_page_layout.hpp
SHARP = 3                          # how much finer the HD picture of a character is
PILLAR, PILLAR_EDGE, PILLAR_TOP = 128, 6, 20  # lobby_page_layout.hpp: its field, free on both sides, the row its top's middle is on
LOOKED_DOWN = 12.0                 # degrees; the characters are tipped as much (lobby_poses.cpp kTipped)
SHAPES = {                         # height (Sora 1), what of it is below the floor's line, its middle
    "roxas": (1.05, 0.024, 0.5), "riku": (1.05, 0.024, 0.5), "riku_sora": (1.05, 0.024, 0.5), "roxas_dual": (1.16, 0.115, 0.47)}


def on_field(art, name, fine):
    """The character on its field, `fine` times as large."""
    art = art.convert("RGBA").crop(art.convert("RGBA").getchannel("A").point(lambda a: 255 if a > 8 else 0).getbbox())
    tall, below, middle = SHAPES.get(name, (1.0, 0.025, 0.5))
    h = SORA * tall
    w, top, left = art.width * h / art.height, FOOT + below * h - h, FIELD / 2 - art.width * h / art.height * middle
    assert left >= 1 and top >= 1 and left + w <= FIELD - 1 and top + h <= FIELD - 1, f"{name} does not fit its field"
    out = Image.new("RGBA", (FIELD * fine, FIELD * fine), (0, 0, 0, 0))
    out.paste(art.resize((round(w * fine), round(h * fine)), Image.LANCZOS), (round(left * fine), round(top * fine)))
    return out


def pillar(fine):
    """The round pillar the characters stand and sit on, after the ones of the game's box art: polished, bright at both outlines
    and on top, a soft band of light left of its darker middle. It is seen from slightly above (LOOKED_DOWN), so its top is a
    narrow oval round row PILLAR_TOP; from row PILLAR_CAP down it only goes on and may be drawn as long as is needed."""
    over = 4
    n, rows = PILLAR * fine * over, 256 * fine * over
    half = (PILLAR / 2 - PILLAR_EDGE) * fine * over
    x = ((np.arange(n) + .5) - n / 2)[None] / half                             # -1 to 1: its outlines
    y = ((np.arange(rows) + .5) - PILLAR_TOP * fine * over)[:, None] / half    # down from the middle of its top
    flat = np.sin(np.radians(LOOKED_DOWN))
    front = np.sqrt(np.clip(1 - x * x, 0, 1)) * flat                           # the top's front edge
    on_top = x * x + (y / flat) ** 2 <= 1
    solid = on_top | ((np.abs(x) <= 1) & (y > 0))
    deep, middle, pale, white = (np.array(k, np.float32) for k in ((78, 90, 122), (134, 147, 176), (205, 214, 229), (250, 252, 255)))

    def mix(a, b, t):
        return a + (b - a) * np.clip(t, 0, 1)[..., None].astype(np.float32)
    angle = np.arcsin(np.clip(x, -1, 1)) / np.pi + .5                          # 0 to 1 round the side in view
    rim = np.minimum(angle, 1 - angle)
    side = mix(np.broadcast_to(middle, x.shape + (3,)), deep, smooth(0, 1, 1 - np.abs(angle - .60) / .27))
    side = mix(side, pale, .8 * smooth(0, 1, 1 - np.abs(angle - .30) / .11))
    side = mix(side, white, 1 - smooth(.10, .23, rim))
    down = y - front
    shade = .50 * np.exp(-((down - .30) / .42) ** 2) * smooth(.10, .30, rim)   # what sits or stands up there darkens it
    body = mix(np.broadcast_to(side, y.shape[:1] + side.shape[1:]), np.array((44, 54, 92), np.float32), shade)
    body = mix(body, pale, .20 * smooth(.9, 3.2, down) * smooth(.05, .25, rim))
    body = mix(body, white, np.exp(-(down / .030) ** 2))                       # the rounded edge
    body = mix(body, deep, .35 * np.exp(-((down - .085) / .035) ** 2))
    far = np.sqrt(x * x + (y / flat) ** 2)
    top = mix(np.broadcast_to(np.array((212, 221, 236), np.float32), far.shape + (3,)), white, smooth(-.9, .9, y / flat - .4 * x))
    top = mix(top, np.array((70, 82, 124), np.float32), .24 * np.exp(-(far / .66) ** 2))   # the shadow under them
    top = mix(top, white, smooth(.90, .96, far))
    colour = np.where(on_top[..., None], top, body) * solid[..., None]
    out = np.concatenate([colour, 255.0 * solid[..., None]], -1).reshape(256 * fine, over, PILLAR * fine, over, 4).mean((1, 3))
    out[..., :3] /= np.maximum(out[..., 3:] / 255, 1e-3)
    return Image.fromarray(np.clip(out + .5, 0, 255).astype("uint8"), "RGBA")


def smooth(a, b, x):
    t = np.clip((x - a) / (b - a), 0, 1)
    return t * t * (3 - 2 * t)


def bleed(im):
    """The see-through texels take their neighbours' colour, so no dark line shows round the art when the game scales it."""
    solid = im.copy()
    for r in (1, 2, 4, 8, 16):
        small = im.resize((max(1, im.width // r), max(1, im.height // r)), Image.BOX).resize(im.size, Image.BILINEAR)
        under = small.convert("RGBa").convert("RGBA")
        solid = Image.composite(solid, under, solid.getchannel("A").point(lambda a: 255 if a else 0))
    return Image.merge("RGBA", (*solid.split()[:3], im.getchannel("A")))


def picture(im):
    """IMGD, 8 bits a texel, not swizzled; the 256 colours in the PS2's order (entries 8-15 and 16-23 of each 32 change places)."""
    q = im.quantize(256, method=Image.Quantize.FASTOCTREE)
    colours = q.getpalette("RGBA") + [0] * 1024
    rows = [colours[i * 4:i * 4 + 4] for i in range(256)]
    pal = bytearray(1024)
    for i, (r, g, b, a) in enumerate(rows):
        at = (i & ~0x18) | ((i & 0x08) << 1) | ((i & 0x10) >> 1)
        pal[at * 4:at * 4 + 4] = bytes((r, g, b, (a + 1) // 2))
    data = q.tobytes()
    w, h = im.size
    head = struct.pack("<4s5I", b"IMGD", 0x100, 0x40, len(data), 0x40 + len(data), 0x400)
    head += struct.pack("<2H2H2H2H", 0xFFFF, 0xFFFF, w, h, w.bit_length() - 1, h.bit_length() - 1, w // 64, 0x13)
    head += struct.pack("<2H2HI2HII", 0xFFFF, 0xFFFF, 16, 16, 1, 5, 3, 0, 3)
    assert len(head) == 0x40
    return head + data + bytes(pal)


def layout(size):
    """SEQD: one sprite (the whole picture), one part, one group, one still animation, one look."""
    w, h = size
    grey = 0x80808080
    sprite = struct.pack("<5i2f4I", 0, 0, 0, w, h, 0.0, 0.0, grey, grey, grey, grey)
    part = struct.pack("<5i", -(w // 2), -h, w - w // 2, 0, 0)
    group = struct.pack("<2H", 0, 1)
    anim = struct.pack("<8H", 241, 0, 0, 0, 0, 0, 60, 0) + struct.pack("<32f", *[0.0] * 14, *[1.0] * 6, *[0.0] * 12)
    anim = anim[:0x88] + struct.pack("<2I", grey, grey)
    look = struct.pack("<4H7i", 0, 1, 0, 0, 60, 0, 0, 0, 0, 0, 0)
    out, at = b"", 48
    table = []
    for block in (sprite, part, group, anim, look):
        table.append(struct.pack("<2I", 1, at))
        out += block
        at += len(block)
    return b"SEQD" + struct.pack("<I", 0x150) + b"".join(table) + out


def container(img, seq):
    body, at, entries = b"", 0x30, b""
    for kind, data in ((0x18, img), (0x19, seq)):
        entries += struct.pack("<I4s2I", kind, b"face", at, len(data))
        data += bytes(-len(data) % 16)
        body += data
        at += len(data)
    return struct.pack("<4s3I", b"BAR\x01", 2, 0, 0) + entries + body


def write(mod, name, small, sharp):
    data = container(picture(small), layout(small.size))
    (mod / "obj" / name).write_bytes(data)
    hd = mod / "remastered/obj" / name
    hd.mkdir(parents=True, exist_ok=True)
    out = io.BytesIO()
    sharp.save(out, "DDS", pixel_format="DXT5")
    dds = bytearray(out.getvalue())
    # as the game's own files say it: the picture's bytes, no bits per texel (Pillow's own numbers end in no texture at all)
    struct.pack_into("<I", dds, 20, sharp.width * sharp.height)
    struct.pack_into("<I", dds, 88, 0)
    (hd / "-0.dds").write_bytes(dds)
    print(f"{name}: {len(data)} bytes, HD {(hd / '-0.dds').stat().st_size} bytes")


def main():
    src = pathlib.Path(sys.argv[1])
    mod = pathlib.Path(sys.argv[2]) if len(sys.argv) > 2 else pathlib.Path(__file__).resolve().parents[2] / "runtime/mod/kh2"
    write(mod, "LOBBY_beam.a.us", bleed(pillar(1)), bleed(pillar(4)))
    for png in sorted(src.glob("*.png")):
        art = Image.open(png)
        write(mod, f"LOBBY_{png.stem}.a.us", bleed(on_field(art, png.stem, 1)), bleed(on_field(art, png.stem, SHARP)))


if __name__ == "__main__":
    main()
