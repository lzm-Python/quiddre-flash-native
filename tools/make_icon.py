"""Regenerate res/app.ico for Quiddre Flash.

The repository ships source only, so the icon is redrawn from the same
geometry the UI uses in src/ui.cpp (DrawLogo): a Q ring plus a two segment
lightning tail, white on a diagonal purple gradient.

Usage:  python tools/make_icon.py [output.ico]
"""

import os
import sys

from PIL import Image, ImageDraw

SIZES = [16, 20, 24, 32, 40, 48, 64, 128, 256]
SS = 4                      # supersampling factor for smooth edges
BG_FROM = (0x7C, 0x3A, 0xED)
BG_TO = (0xA7, 0x8B, 0xFA)
INK = (255, 255, 255, 255)


def gradient(size: int) -> Image.Image:
    """Diagonal two stop gradient, expanded from a 2x2 seed."""
    seed = Image.new("RGB", (2, 2))
    seed.putpixel((0, 0), BG_FROM)
    seed.putpixel((0, 1), BG_FROM)
    seed.putpixel((1, 0), BG_TO)
    seed.putpixel((1, 1), BG_TO)
    return seed.resize((size, size), Image.BICUBIC).convert("RGBA")


def rounded_mask(size: int) -> Image.Image:
    mask = Image.new("L", (size, size), 0)
    d = ImageDraw.Draw(mask)
    r = int(size * 0.22)
    d.rounded_rectangle([0, 0, size - 1, size - 1], radius=r, fill=255)
    return mask


def render(target: int) -> Image.Image:
    s = target * SS
    canvas = gradient(s)
    canvas.putalpha(rounded_mask(s))

    d = ImageDraw.Draw(canvas)
    cx, cy = s * 0.5, s * 0.44
    r = s * 0.20
    stroke = s * 0.088

    # Q ring
    box = [cx - r, cy - r, cx + r, cy + r]
    d.ellipse(box, outline=INK, width=int(stroke))

    # Lightning tail: thin two segment fold leaving the ring at 45 degrees
    tail = int(s * 0.055)
    pts = [
        (cx + r * 0.66, cy + r * 0.66),
        (cx + r * 1.62, cy + r * 1.46),
        (cx + r * 1.06, cy + r * 1.24),
    ]
    d.line(pts, fill=INK, width=tail, joint="curve")

    return canvas.resize((target, target), Image.LANCZOS)


def main() -> None:
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join("res", "app.ico")
    base = render(1024)
    images = [render(n) for n in SIZES]
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    base.save(out, format="ICO", sizes=[(n, n) for n in SIZES],
              append_images=images)
    print("wrote %s (%d bytes)" % (out, os.path.getsize(out)))


if __name__ == "__main__":
    main()
