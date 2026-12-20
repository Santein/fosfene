# SPDX-License-Identifier: GPL-3.0-only
"""The icon: the tunnel scene in the NEON palette, 64x64 (store, x4) and 50x50 (launcher, x2)."""
import math
from pathlib import Path
from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
STOPS = [(5, 0, 15), (59, 10, 140), (224, 33, 138), (34, 211, 238), (255, 255, 255)]


def colour(v):
    v = max(0, min(255, int(v)))
    a, b, f = STOPS[v // 64], STOPS[v // 64 + 1], v % 64 / 63
    return tuple(round(x + (y - x) * f) for x, y in zip(a, b))


def draw(n, scale, path):
    im = Image.new("RGB", (n, n))
    for y in range(n):
        for x in range(n):
            dx, dy = (x + .5) / n * 2 - 1, (y + .5) / n * 2 - 1
            r, a = math.hypot(dx, dy), math.atan2(dy, dx)
            d = 1.15 / (r + .05)
            swirl = math.sin(a * 4 + d * 1.6)
            v = (205 if (d * 1.5 + a / math.pi) % 2 < 1 else 92) + 34 * swirl
            im.putpixel((x, y), colour(v * min(1, r * 2.1)))
    im.resize((n * scale, n * scale), Image.Resampling.NEAREST).save(path, optimize=True)


draw(64, 4, ROOT / "store/icon.png")
draw(50, 2, ROOT / "packaging/visuals_100.png")
