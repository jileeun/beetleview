"""Draws the BeetleView app icon (a cute green beetle) and writes assets/beetleview.ico.

Rendered once at 1024 px and downscaled, so every size in the .ico comes from the same drawing.
Needs Pillow:  pip install pillow
Run:           python assets/make_icon.py
"""
from pathlib import Path
from PIL import Image, ImageDraw, ImageFilter

S = 1024
NAVY = (43, 45, 66, 255)
OUT = Path(__file__).with_name("beetleview.ico")
PREVIEW = Path(__file__).with_name("beetleview.png")


def ell(d, cx, cy, rx, ry, **kw):
    d.ellipse((cx - rx, cy - ry, cx + rx, cy + ry), **kw)


def shell_layer():
    """Green shell with a vertical gradient, clipped to an ellipse."""
    cx, cy, rx, ry = 512, 625, 318, 330
    grad = Image.new("RGBA", (S, S))
    top, bottom = (110, 231, 160), (26, 150, 104)
    gd = ImageDraw.Draw(grad)
    for y in range(S):
        t = min(1.0, max(0.0, (y - (cy - ry)) / (2 * ry)))
        c = tuple(int(top[i] + (bottom[i] - top[i]) * t) for i in range(3)) + (255,)
        gd.line([(0, y), (S, y)], fill=c)
    mask = Image.new("L", (S, S), 0)
    ell(ImageDraw.Draw(mask), cx, cy, rx, ry, fill=255)
    layer = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    layer.paste(grad, (0, 0), mask)
    d = ImageDraw.Draw(layer)
    # Spots (darker green) and the wing split
    for x, y, r in [(372, 690, 58), (652, 690, 58), (430, 860, 38), (594, 860, 38)]:
        ell(d, x, y, r, r, fill=(20, 120, 84, 255))
    d.line([(512, 380), (512, cy + ry - 6)], fill=(20, 110, 78, 255), width=20)
    # Soft highlight
    hl = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    ell(ImageDraw.Draw(hl), 370, 520, 78, 44, fill=(255, 255, 255, 120))
    hl = hl.rotate(28, center=(370, 520)).filter(ImageFilter.GaussianBlur(6))
    layer = Image.alpha_composite(layer, Image.composite(hl, Image.new("RGBA", (S, S)), mask))
    d = ImageDraw.Draw(layer)
    ell(d, cx, cy, rx, ry, outline=NAVY, width=26)
    return layer


def draw():
    img = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)

    # Legs (behind the shell)
    for side in (-1, 1):
        for y, dx, dy in [(520, 300, -40), (650, 330, 0), (780, 300, 50)]:
            x0 = 512 + side * 200
            x1 = 512 + side * dx
            d.line([(x0, y), (x1, y + dy)], fill=NAVY, width=44)
            ell(d, x1, y + dy, 24, 24, fill=NAVY)

    # Antennae with pink tips
    for side in (-1, 1):
        pts = [(512 + side * 70, 250), (512 + side * 120, 160), (512 + side * 190, 105)]
        d.line(pts, fill=NAVY, width=32, joint="curve")
        ell(d, 512 + side * 200, 98, 46, 46, fill=(255, 133, 162, 255), outline=NAVY, width=18)

    img = Image.alpha_composite(img, shell_layer())
    d = ImageDraw.Draw(img)

    # Head
    ell(d, 512, 335, 205, 158, fill=NAVY)
    # Eyes
    for side in (-1, 1):
        ex = 512 + side * 84
        ell(d, ex, 318, 66, 70, fill=(255, 255, 255, 255))
        ell(d, ex + side * 10, 334, 38, 42, fill=(20, 20, 30, 255))
        ell(d, ex + side * 10 - 14, 318, 13, 13, fill=(255, 255, 255, 255))
    # Cheeks + smile
    for side in (-1, 1):
        ell(d, 512 + side * 150, 408, 34, 20, fill=(255, 133, 162, 230))
    d.arc((470, 370, 554, 440), start=20, end=160, fill=(255, 255, 255, 255), width=14)
    return img


def fit(img, margin=0.03):
    """Crops to the drawing and centres it on a square canvas so small sizes stay legible."""
    l, t, r, b = img.getbbox()
    side = int(max(r - l, b - t) * (1 + 2 * margin))
    sq = Image.new("RGBA", (side, side), (0, 0, 0, 0))
    sq.paste(img.crop((l, t, r, b)), ((side - (r - l)) // 2, (side - (b - t)) // 2))
    return sq.resize((S, S), Image.LANCZOS)


def main():
    big = fit(draw())
    big.resize((256, 256), Image.LANCZOS).save(PREVIEW)
    sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
    frames = [big.resize((s, s), Image.LANCZOS) for s in sizes]
    frames[-1].save(OUT, format="ICO", sizes=[(s, s) for s in sizes], append_images=frames[:-1])
    print("wrote", OUT, "and", PREVIEW)


if __name__ == "__main__":
    main()
