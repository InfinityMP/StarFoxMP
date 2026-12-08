#!/usr/bin/env python3
"""Placeholder pictures for StarFoxMP's Discord welcome (native/src/ui_welcome.c), drawn from nothing but the numbers
below.

    python tools/art/make_welcome_art.py [--out DIR]

Writes into native/package/assets (the mod's folder assets/ once built), under the names the mod reads:

    community-bg.jpg     1280 x 720: a night sky. A dark blue to violet gradient, three soft clouds of colour broken
                         up by value noise, and some four hundred stars, a few with a glint.
    community-logo.png   512 x 512, RGBA, transparent outside its round badge: a four-pointed star in the middle of a
                         tilted orbit, and two small discs on that orbit, one blue and one orange (two players
                         around the same star).

They stand in until the real art replaces them under the same names: the mod cuts any size to its box and runs
without either file. Original art: no picture, font or asset of anyone else's goes in. The random numbers have a
fixed seed, so a run draws the same pixels. Needs Pillow, which only writes the two files.
"""
import argparse
import math
import pathlib
import random

from PIL import Image

ROOT = pathlib.Path(__file__).resolve().parents[2]
OUT = ROOT / "native" / "package" / "assets"


# ---- the sky --------------------------------------------------------------------------------------------------------
def smooth(t):
    return t * t * (3 - 2 * t)


class Noise:
    """Value noise: random values on a grid of `cell` pixels, blended smoothly between its points."""

    def __init__(self, rng, width, height, cell):
        self.cell = cell
        self.cols = width // cell + 2
        self.grid = [[rng.random() for _ in range(self.cols)] for _ in range(height // cell + 2)]

    def row(self, y, width):
        gy, ty = divmod(y / self.cell, 1)
        top, bottom, ty = self.grid[int(gy)], self.grid[int(gy) + 1], smooth(ty)
        line = [top[i] + (bottom[i] - top[i]) * ty for i in range(self.cols)]
        out = []
        for x in range(width):
            gx, tx = divmod(x / self.cell, 1)
            gx = int(gx)
            out.append(line[gx] + (line[gx + 1] - line[gx]) * smooth(tx))
        return out


def sky(width=1280, height=720):
    rng = random.Random(0x5F0C5)
    # the clouds: centre (in the picture's width and height), radius (in its height), colour, strength
    clouds = [(0.22, 0.30, 0.55, (24, 120, 150), 0.55),
              (0.78, 0.62, 0.60, (120, 52, 176), 0.60),
              (0.52, 0.95, 0.45, (196, 64, 124), 0.38)]
    coarse, fine = Noise(rng, width, height, 128), Noise(rng, width, height, 40)
    img = [[0.0] * (width * 3) for _ in range(height)]
    for y in range(height):
        v = y / (height - 1)
        n1, n2 = coarse.row(y, width), fine.row(y, width)
        line = img[y]
        for x in range(width):
            u = x / (width - 1)
            d = (u + v) / 2                          # the gradient runs from the top left to the bottom right
            r, g, b = 7 + 17 * d, 9 + 5 * d, 30 + 30 * d
            n = 0.35 + 0.65 * (0.7 * n1[x] + 0.3 * n2[x])
            for cx, cy, rad, col, k in clouds:
                dx, dy = (u - cx) * width / height, v - cy
                w = math.exp(-(dx * dx + dy * dy) / (rad * rad * 0.5)) * k * n
                r += col[0] * w
                g += col[1] * w
                b += col[2] * w
            line[x * 3], line[x * 3 + 1], line[x * 3 + 2] = r, g, b
    # the stars: a bright core with a soft halo, added to the sky; one in twenty has a four-armed glint
    for i in range(420):
        sx, sy = rng.uniform(0, width), rng.uniform(0, height)
        size = 0.7 + 2.0 * rng.random() ** 3
        light = 110 + 145 * rng.random()
        tint = rng.choice([(1.0, 1.0, 1.0), (0.82, 0.9, 1.0), (1.0, 0.93, 0.8), (0.9, 0.84, 1.0)])
        glint = i % 20 == 0
        if glint:
            size, light = 2.4 + rng.random() * 0.8, 255
        reach = int(size * (9 if glint else 4)) + 1
        for y in range(max(0, int(sy) - reach), min(height, int(sy) + reach + 1)):
            line = img[y]
            for x in range(max(0, int(sx) - reach), min(width, int(sx) + reach + 1)):
                dx, dy = x + 0.5 - sx, y + 0.5 - sy
                w = math.exp(-(dx * dx + dy * dy) / (size * size * 0.6))
                if glint:
                    w += 0.55 * math.exp(-abs(dx * dy) * 1.6) * math.exp(-(dx * dx + dy * dy) / (size * size * 14))
                for c in range(3):
                    line[x * 3 + c] += light * tint[c] * w
    data = b"".join(bytes(min(255, max(0, int(v + 0.5))) for v in line) for line in img)
    return Image.frombytes("RGB", (width, height), data)


# ---- the emblem -----------------------------------------------------------------------------------------------------
def emblem(side=512, samples=3):
    c = side / 2
    tilt = math.radians(-24)
    ct, st = math.cos(tilt), math.sin(tilt)
    badge_r, rim = side * 0.485, side * 0.016                           # the round badge and its rim's width
    orbit_a, orbit_b, stroke = side * 0.37, side * 0.16, side * 0.02    # the orbit's half axes, half its line's width
    star_r, star_p = side * 0.25, 0.56                                  # |x|^p + |y|^p <= r^p: four points, hollow sides
    disc_r = side * 0.052
    discs = [(math.radians(205), (86, 196, 255)), (math.radians(25), (255, 150, 86))]
    disc_at = [(orbit_a * math.cos(t), orbit_b * math.sin(t), col) for t, col in discs]

    def sample(px, py):
        """The colour and cover (r, g, b, a) of one point: the discs over the star over the orbit over the badge."""
        x, y = px - c, py - c
        far = math.hypot(x, y)
        if far > badge_r:
            return 0, 0, 0, 0.0
        if far > badge_r - rim:
            return 110, 150, 255, 1.0
        k = far / badge_r                                    # the badge: dark blue, a little lighter in the middle
        ground = (30 - 16 * k, 34 - 18 * k, 78 - 36 * k, 1.0)
        ox, oy = x * ct + y * st, -x * st + y * ct           # in the orbit's own axes
        for dx, dy, col in disc_at:
            d = math.hypot(ox - dx, oy - dy)
            if d <= disc_r:
                k = 1 - 0.25 * (d / disc_r) ** 2             # a little darker at its edge
                return col[0] * k, col[1] * k, col[2] * k, 1.0
            if d <= disc_r * 1.4:                            # a clear ring around a disc: it stands off the orbit
                return ground
        s = abs(x) ** star_p + abs(y) ** star_p
        if s <= star_r ** star_p:
            k = far / star_r                                 # white in the middle, a warm yellow at the points
            return 255, 255 - 28 * k, 255 - 110 * k, 1.0
        # the orbit: how far the point is from the ellipse, measured along the ellipse's normal
        e = math.hypot(ox / orbit_a, oy / orbit_b)
        if e > 0:
            grad = math.hypot(ox / (orbit_a * orbit_a), oy / (orbit_b * orbit_b)) / e
            if abs(e - 1) / grad <= stroke and s > (star_r * 1.14) ** star_p:
                k = (ox / orbit_a + 1) / 2                   # blue at one end, violet at the other
                return 96 + 80 * k, 190 - 80 * k, 255, 1.0
        return ground

    out = bytearray(side * side * 4)
    n = samples * samples
    for y in range(side):
        for x in range(side):
            r = g = b = a = 0.0
            for i in range(n):
                sr, sg, sb, sa = sample(x + (i % samples + 0.5) / samples, y + (i // samples + 0.5) / samples)
                r, g, b, a = r + sr * sa, g + sg * sa, b + sb * sa, a + sa
            if a > 0:
                at = (y * side + x) * 4
                out[at:at + 4] = bytes((int(r / a + 0.5), int(g / a + 0.5), int(b / a + 0.5), int(255 * a / n + 0.5)))
    return Image.frombytes("RGBA", (side, side), bytes(out))


def main():
    ap = argparse.ArgumentParser(description="Placeholder pictures for StarFoxMP's Discord welcome.")
    ap.add_argument("--out", type=pathlib.Path, default=OUT)
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    sky().save(args.out / "community-bg.jpg", quality=88, optimize=True)
    emblem().save(args.out / "community-logo.png", optimize=True)
    for name in ("community-bg.jpg", "community-logo.png"):
        print("wrote", args.out / name, (args.out / name).stat().st_size, "bytes")


if __name__ == "__main__":
    main()
