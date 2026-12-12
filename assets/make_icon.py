"""Draws the BeetleView app icon (a gold flower brooch with a pearl, over fern leaves on ivory silk)
and writes assets/beetleview.ico.

Drawn at 1024 px and downscaled. Small sizes use a simpler drawing with a bigger brooch, so they stay legible.
Needs Pillow:  pip install pillow
Run:           python assets/make_icon.py
"""
import math
from pathlib import Path
from PIL import Image, ImageChops, ImageDraw, ImageFilter

S = 1024
OUT = Path(__file__).with_name("beetleview.ico")
PREVIEW = Path(__file__).with_name("beetleview.png")

IVORY, CHAMPAGNE = (255, 253, 247), (232, 218, 194)
FERN, FERN_DARK = (74, 150, 104), (38, 104, 72)
GOLD_LIGHT, GOLD, GOLD_DARK = (255, 232, 160), (222, 172, 72), (150, 102, 30)


def gradient(c0, c1, angle=90):
    """Linear gradient over the whole canvas (90 = top to bottom, 45 = diagonal)."""
    g = Image.linear_gradient("L").resize((S * 2, S * 2)).rotate(90 - angle, resample=Image.BICUBIC)
    g = g.crop((S // 2, S // 2, S // 2 + S, S // 2 + S))
    lo, hi = g.getextrema()
    g = g.point(lambda v: int((v - lo) * 255 / (hi - lo)))
    return Image.composite(Image.new("RGB", (S, S), c1), Image.new("RGB", (S, S), c0), g).convert("RGBA")


def mask_of(draw):
    m = Image.new("L", (S, S), 0)
    draw(ImageDraw.Draw(m))
    return m


def paint(img, mask, fill):
    layer = fill.copy() if isinstance(fill, Image.Image) else Image.new("RGBA", (S, S), fill + (255,))
    layer.putalpha(mask)
    return Image.alpha_composite(img, layer)


def shadow(img, mask, dy, blur, alpha, color=(70, 48, 20)):
    m = ImageChops.offset(mask, 0, dy).filter(ImageFilter.GaussianBlur(blur)).point(lambda v: v * alpha // 255)
    return paint(img, m, color)


def blade(base, angle, length, width):
    """Pointed leaflet as a polygon."""
    ca, sa = math.cos(angle), math.sin(angle)
    pts = []
    for side in (1, -1):
        ts = range(0, 21) if side == 1 else range(20, -1, -1)
        for i in ts:
            t = i / 20
            w = side * width * math.sin(math.pi * t ** 0.75) / 2
            pts.append((base[0] + ca * length * t - sa * w, base[1] + sa * length * t + ca * w))
    return pts


def fern(d, start, end, bend, size, n):
    """Frond along a curved stem; the leaflets are longest in its lower third."""
    def at(t):
        x = start[0] + (end[0] - start[0]) * t
        y = start[1] + (end[1] - start[1]) * t
        k = bend * math.sin(math.pi * t)
        return x - (end[1] - start[1]) * k, y + (end[0] - start[0]) * k
    d.line([at(i / 40) for i in range(41)], fill=255, width=max(8, size // 14), joint="curve")
    for i in range(n):
        t = 0.06 + 0.9 * i / (n - 1)
        a, b = at(t), at(min(1, t + 0.02))
        dirn = math.atan2(b[1] - a[1], b[0] - a[0])
        length = size * (0.55 + 1.5 * t if t < 0.3 else 1 - 0.8 * (t - 0.3) / 0.7)
        for side in (-1, 1):
            d.polygon(blade(a, dirn + side * 1.05, length, length * 0.27), fill=255)


def brooch(img, cx, cy, r, petals=8):
    gold = gradient(GOLD_LIGHT, GOLD_DARK, 60)
    gold_mid = gradient(GOLD_LIGHT, GOLD, 80)

    def petal_ring(radius, length, width, turn):
        def f(d):
            for i in range(petals):
                a = 2 * math.pi * i / petals + turn
                x, y = cx + math.cos(a) * radius, cy + math.sin(a) * radius
                pts = []
                for k in range(48):
                    t = 2 * math.pi * k / 48
                    u, v = math.cos(t) * length, math.sin(t) * width * (1 + 0.25 * math.cos(t))
                    pts.append((x + math.cos(a) * u - math.sin(a) * v, y + math.sin(a) * u + math.cos(a) * v))
                d.polygon(pts, fill=255)
        return mask_of(f)

    turn = math.pi / petals
    back, front = petal_ring(r * 0.66, r * 0.34, r * 0.21, turn), petal_ring(r * 0.62, r * 0.33, r * 0.19, 0)
    img = shadow(img, ImageChops.lighter(back, front), int(r * 0.07), int(r * 0.07), 130)
    for m in (back, front):
        img = paint(img, m, (138, 92, 26))
        img = paint(img, m.filter(ImageFilter.MinFilter(2 * max(2, int(r * 0.016)) + 1)), gold if m is back else gold_mid)
    # A small pearl on every front petal
    for i in range(petals):
        a = 2 * math.pi * i / petals
        img = pearl(img, cx + math.cos(a) * r * 0.72, cy + math.sin(a) * r * 0.72, r * 0.095)
    # Setting and the big pearl
    ring = mask_of(lambda d: d.ellipse((cx - r * .46, cy - r * .46, cx + r * .46, cy + r * .46), fill=255))
    img = paint(shadow(img, ring, int(r * 0.03), int(r * 0.04), 120), ring, gold)
    return pearl(img, cx, cy, r * 0.37)


def pearl(img, cx, cy, r):
    rim = mask_of(lambda d: d.ellipse((cx - r, cy - r, cx + r, cy + r), fill=255))
    img = paint(img, rim, (196, 172, 146))
    body = mask_of(lambda d: d.ellipse((cx - r * .96, cy - r, cx + r * .9, cy + r * .84), fill=255)).filter(ImageFilter.GaussianBlur(r * .12))
    img = paint(img, ImageChops.multiply(body, rim), (255, 250, 242))
    blush = mask_of(lambda d: d.ellipse((cx - r * .2, cy, cx + r * .7, cy + r * .7), fill=110)).filter(ImageFilter.GaussianBlur(r * .2))
    img = paint(img, ImageChops.multiply(blush, rim), (246, 214, 204))
    shine = mask_of(lambda d: d.ellipse((cx - r * .55, cy - r * .62, cx - r * .05, cy - r * .22), fill=255)).filter(ImageFilter.GaussianBlur(r * .07))
    return paint(img, ImageChops.multiply(shine, rim), (255, 255, 255))


def draw(small):
    img = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    m = 20
    tile = mask_of(lambda d: d.rounded_rectangle((m, m, S - m, S - m), 220, fill=255))
    inner_w = 40 if small else 22
    inner = mask_of(lambda d: d.rounded_rectangle((m + inner_w, m + inner_w, S - m - inner_w, S - m - inner_w), 220 - inner_w, fill=255))
    img = paint(img, tile, gradient(GOLD_LIGHT if not small else GOLD, GOLD_DARK, 60))
    img = paint(img, inner, gradient(IVORY, CHAMPAGNE, 60))

    def leaves(d):
        if small:
            for x, y, turn in ((60, 60, 45), (964, 964, 225)):  # two plain leaves in opposite corners
                for a in (-38, 0, 38):
                    d.polygon(blade((x, y), math.radians(turn + a), 520, 190), fill=255)
        else:
            fern(d, (120, 1010), (400, 60), -0.18, 230, 13)
            fern(d, (904, 14), (624, 964), -0.18, 230, 13)
    lm = ImageChops.multiply(mask_of(leaves), inner)
    img = paint(shadow(img, lm, 8, 10, 50), lm, gradient(FERN, FERN_DARK, 70))
    return brooch(img, 512, 512, 390 if small else 330, 6 if small else 8)


def main():
    big, small = draw(False), draw(True)
    big.resize((256, 256), Image.LANCZOS).save(PREVIEW)
    sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
    frames = [(small if s < 48 else big).resize((s, s), Image.LANCZOS) for s in sizes]
    frames[-1].save(OUT, format="ICO", sizes=[(s, s) for s in sizes], append_images=frames[:-1])
    print("wrote", OUT, "and", PREVIEW)


if __name__ == "__main__":
    main()
