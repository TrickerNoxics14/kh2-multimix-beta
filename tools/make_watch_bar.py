"""Draws the name bar shown while a player who is down watches a friend, and writes it to src/dll/watch_bar_art.inc.

Usage: py -3 tools/make_watch_bar.py [--png FILE]     (needs numpy; --png, a look at it in one player's colour, Pillow)

An original drawing, from plain shapes only (no game picture in it): a ring for the face, a dark plate for the name that ends
in a slant, two loose stripes. Two layers, 512 x 112 each, in one 512 x 256 picture of 256 shades: rows 0-111 the bar in
greys, which the game multiplies by the player's color, rows 128-239 its white shine, which stays white.
src/dll/watch_bar.cpp draws it; the numbers it needs (where the ring's middle is) are written along.
"""
import argparse
import pathlib

import numpy as np

W, H, SHEET_H, LIGHT_AT = 512, 112, 256, 128
CX, CY, R, INNER = 54.0, 55.0, 50.0, 40.5          # the ring: middle, outer and inner radius
TOP, BOTTOM = 26.0, 84.0                           # the plate
PLATE = [(54, TOP), (470, TOP), (426, BOTTOM), (54, BOTTOM)]
STRIPES = [[(480, TOP), (492, TOP), (448, BOTTOM), (436, BOTTOM)], [(501, TOP), (507, TOP), (463, BOTTOM), (457, BOTTOM)]]
BODY_SHADES, LIGHT_SHADES = 200, 55                # and shade 0: nothing
OUT = pathlib.Path(__file__).resolve().parent.parent / "src" / "dll" / "watch_bar_art.inc"


def sat(v):
    return np.clip(v, 0, 1)


def smooth(a, b, v):
    t = sat((v - a) / (b - a))
    return t * t * (3 - 2 * t)


def poly(px, py, pts):
    """The distance to a convex shape's edge, negative inside."""
    d, inside = np.full(px.shape, 1e9), np.ones(px.shape, bool)
    for (ax, ay), (bx, by) in zip(pts, pts[1:] + pts[:1]):
        ex, ey = bx - ax, by - ay
        t = sat(((px - ax) * ex + (py - ay) * ey) / (ex * ex + ey * ey))
        d = np.minimum(d, np.hypot(px - ax - ex * t, py - ay - ey * t))
        inside &= (ex * (py - ay) - ey * (px - ax)) >= 0
    return np.where(inside, -d, d)


def draw():
    """(shade, alpha) of the bar and the alpha of its white shine, each H x W, 0 to 1."""
    y, x = np.mgrid[0:H, 0:W] + 0.5
    soft = 0.75
    from_ring = np.hypot(x - CX, y - CY)
    outside = from_ring - R
    plate = np.maximum(poly(x, y, PLATE), -(outside - 3.5))  # a gap, so the ring reads as its own piece
    v, a = np.zeros(x.shape), np.zeros(x.shape)

    def over(cover, shade, alpha):
        nonlocal v, a
        c = cover * alpha
        na = c + a * (1 - c)
        v = np.where(na > 0, (shade * c + v * a * (1 - c)) / np.maximum(na, 1e-6), v)
        a = na

    def inside(d):
        return sat(0.5 - d / soft / 2)

    shadow = np.minimum(poly(x, y, [(px + 2, py + 4) for px, py in PLATE]), np.hypot(x - CX - 2, y - CY - 4) - R)
    over(1 - smooth(-3, 8, shadow), 0, 0.55)
    down = sat((y - TOP) / (BOTTOM - TOP))
    over(inside(plate), 0.10 + 0.42 * down ** 1.6, 0.86)
    # the plate's frame, lit from the upper left by the way each edge faces
    gy, gx = np.gradient(plate)
    lit = -(gx * 0.55 + gy * 0.83) / np.maximum(np.hypot(gx, gy), 1e-6)
    m = sat(-plate / 5.5)
    over(inside(np.maximum(plate, -(plate + 5.5))), sat(0.62 + 0.26 * lit + 0.16 * np.sin(np.pi * m) + 0.10 * lit * (1 - 2 * m)), 1)
    for s in STRIPES:
        over(inside(poly(x, y, s)), 0.95 - 0.40 * down, 1)
    # the disc behind the face, then the ring
    over(inside(from_ring - INNER - 1), 0.16 + 0.30 * sat((y - CY + INNER) / (2 * INNER)) + 0.10 * (1 - sat(from_ring / INNER)), 0.94)
    ring = np.abs(from_ring - (R + INNER) / 2) - (R - INNER) / 2
    t = (from_ring - INNER) / (R - INNER)
    lit = ((CX - x) * 0.55 + (CY - y) * 0.83) / np.maximum(from_ring, 1e-3)
    over(inside(ring), sat(0.46 + 0.40 * np.sin(np.pi * sat(t)) + 0.24 * lit * (1 - 2 * t)), 1)
    on_ring = np.exp(-(((t - 0.42) / 0.20) ** 2)) * smooth(0.25, 0.95, lit) * inside(ring)
    on_line = np.exp(-(((y - TOP - 2.2) / 1.1) ** 2)) * inside(plate) * (1 - smooth(300, 470, x)) * 0.75
    gloss = inside(plate + 6) * smooth(0.48, 0.40, down) * 0.10
    return v, a, sat(np.maximum(np.maximum(on_ring * 0.85, on_line), gloss))


def shades(v, a, n, rounds=40):
    """The n (shade, alpha) pairs that stand best for a layer's pixels, and each pixel's (k-means on what is seen)."""
    seen = np.round(np.stack([v * a, a], -1).reshape(-1, 2) * 255) / 255
    kinds, back, count = np.unique(seen, axis=0, return_inverse=True, return_counts=True)
    weight = np.sqrt(count)
    # start with the shades most of the layer has (the plate's slow change from row to row shows every missing one)
    common = np.argsort(-count, kind="stable")[:n // 2]
    rest = np.setdiff1d(np.arange(len(kinds)), common)
    centre = kinds[np.concatenate([common, rest[np.linspace(0, len(rest) - 1, n - len(common)).round().astype(int)]])].copy()
    for _ in range(rounds):
        near = ((kinds[:, None] - centre[None]) ** 2).sum(-1).argmin(1)
        for k in np.unique(near):
            mine = near == k
            centre[k] = np.average(kinds[mine], axis=0, weights=weight[mine])
    near = ((kinds[:, None] - centre[None]) ** 2).sum(-1).argmin(1)
    return np.stack([sat(centre[:, 0] / np.maximum(centre[:, 1], 1e-6)), centre[:, 1]], -1), near[back.reshape(-1)].reshape(v.shape)


def sheet():
    """The 256 (shade, alpha) pairs and the picture (SHEET_H x W, a pair's number a pixel)."""
    v, a, light = draw()
    pairs, pixels = np.zeros((256, 2)), np.zeros((SHEET_H, W), np.uint8)
    body, at = shades(v, a, BODY_SHADES)
    pairs[1:1 + BODY_SHADES] = body
    pixels[:H] = np.where(a > 1 / 255, at + 1, 0)
    white, at = shades(np.ones_like(light), light, LIGHT_SHADES)
    pairs[1 + BODY_SHADES:] = white
    pixels[LIGHT_AT:LIGHT_AT + H] = np.where(light > 1 / 255, at + 1 + BODY_SHADES, 0)
    return pairs, pixels


def packed(data):
    """Runs: a count (1-255) and its byte, over and over."""
    out, i = bytearray(), 0
    while i < len(data):
        n = 1
        while n < 255 and i + n < len(data) and data[i + n] == data[i]:
            n += 1
        out += bytes((n, data[i]))
        i += n
    return bytes(out)


def listing(name, data):
    rows = [",".join(str(b) for b in data[i:i + 36]) + "," for i in range(0, len(data), 36)]
    return f"constexpr unsigned char {name}[{len(data)}] = {{\n" + "\n".join(rows) + "\n};\n"


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--png")
    args = ap.parse_args()
    pairs, pixels = sheet()
    runs = packed(pixels.tobytes())
    grey = np.round(np.stack([pairs[:, 0] * 255, pairs[:, 1] * 128], -1)).astype(np.uint8)
    text = ("// Written by tools/make_watch_bar.py (our own drawing): the name bar's picture. Do not edit.\n"
            f"constexpr int kBarW = {W}, kBarH = {H}, kBarSheetH = {SHEET_H}, kBarLightAt = {LIGHT_AT};\n"
            f"constexpr float kRingX = {CX}f, kRingY = {CY}f, kRingInner = {INNER}f, kRingOuter = {R}f;\n"
            f"constexpr float kPlateTop = {TOP}f, kPlateBottom = {BOTTOM}f, kPlateLeft = {CX + R}f, kPlateRight = 430.0f;  // the name's room\n"
            "// each shade: its grey (times the player's color), its alpha (0x80 = solid)\n"
            + listing("kBarShades", grey.tobytes()) + "// the picture's pixels, in runs: how many, which shade\n" + listing("kBarRuns", runs))
    OUT.write_bytes(text.replace("\n", "\r\n").encode("ascii"))
    print(f"{OUT.name}: {len(runs)} bytes of runs for {pixels.size} pixels")
    if args.png:
        from PIL import Image
        v, a = pairs[pixels, 0], pairs[pixels, 1]
        color = np.array([40, 140, 255]) / 255 * 1.12
        rgb = np.clip(v[:H, :, None] * color, 0, 1)
        la = a[LIGHT_AT:LIGHT_AT + H]
        na = la + a[:H] * (1 - la)
        rgb = (la[..., None] + rgb * (a[:H] * (1 - la))[..., None]) / np.maximum(na, 1e-6)[..., None]
        look = Image.fromarray((np.dstack([rgb, na]) * 255).round().astype("uint8"), "RGBA")
        back = Image.new("RGBA", look.size, (90, 110, 100, 255))
        back.alpha_composite(look)
        back.convert("RGB").resize((W * 2, H * 2), Image.LANCZOS).save(args.png)


if __name__ == "__main__":
    main()
