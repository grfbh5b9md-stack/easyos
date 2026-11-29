#!/usr/bin/env python3
"""Draw the dock icons as normal desktop app icons.

Previously these were thin cyan line art on a dark tile, which read as a TUI.
Now each one is a filled gradient tile with a white glyph, the way desktop
icons normally look.
"""
import os

from PIL import Image, ImageDraw, ImageFilter

OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                   "src/rootfs/usr/share/easyos/icons")
S = 128
RADIUS = 30
WHITE = (255, 255, 255, 255)


def gradient(size, top, bottom):
    im = Image.new("RGB", (1, size), top)
    px = im.load()
    for y in range(size):
        f = y / max(size - 1, 1)
        px[0, y] = tuple(int(top[i] + (bottom[i] - top[i]) * f) for i in range(3))
    return im.resize((size, size))


def tile(top, bottom):
    """Rounded gradient tile with a soft shadow, returns (image, draw)."""
    grad = gradient(S, top, bottom).convert("RGBA")

    mask = Image.new("L", (S, S), 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, S - 1, S - 1], radius=RADIUS, fill=255)

    shadow = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    shadow.paste((0, 0, 0, 110), (0, 0, S, S), mask)
    shadow = shadow.filter(ImageFilter.GaussianBlur(7))

    canvas = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    canvas.alpha_composite(shadow, (0, 3))

    face = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    face.paste(grad, (0, 0), mask)

    hl = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    ImageDraw.Draw(hl).rounded_rectangle([6, 5, S - 7, S // 2], radius=RADIUS // 2,
                                         fill=(255, 255, 255, 26))
    face.alpha_composite(hl)

    canvas.alpha_composite(face)
    return canvas, ImageDraw.Draw(canvas)


def term():
    im, d = tile((44, 54, 72), (18, 24, 34))
    d.line([(34, 44), (56, 62), (34, 80)], fill=WHITE, width=9, joint="curve")
    d.line([(66, 82), (92, 82)], fill=WHITE, width=9)
    return im


def files():
    im, d = tile((96, 165, 250), (37, 99, 235))
    # tab first, then the body, so the tab stays visible above it
    d.rounded_rectangle([28, 30, 66, 48], radius=8, fill=WHITE)
    d.rounded_rectangle([28, 44, 100, 98], radius=10, fill=WHITE)
    d.rounded_rectangle([38, 56, 90, 88], radius=5, fill=(37, 99, 235, 255))
    return im


def edit():
    im, d = tile((251, 191, 36), (217, 119, 6))
    d.rounded_rectangle([32, 26, 88, 102], radius=8, fill=WHITE)
    for y in (48, 62, 76):
        d.rounded_rectangle([44, y, 76, y + 6], radius=3, fill=(217, 119, 6, 255))
    d.polygon([(78, 78), (100, 56), (108, 64), (86, 86)], fill=(31, 41, 55, 255))
    return im


def calc():
    im, d = tile((52, 211, 153), (4, 120, 87))
    d.rounded_rectangle([30, 24, 98, 104], radius=12, fill=WHITE)
    d.rounded_rectangle([40, 34, 88, 52], radius=5, fill=(4, 120, 87, 255))
    for row in range(3):
        for col in range(3):
            x = 40 + col * 17
            y = 62 + row * 14
            d.rounded_rectangle([x, y, x + 11, y + 9], radius=2, fill=(4, 120, 87, 255))
    return im


def image():
    im, d = tile((192, 132, 252), (124, 58, 237))
    d.rounded_rectangle([26, 34, 102, 96], radius=10, fill=WHITE)
    d.ellipse([68, 44, 88, 64], fill=(250, 204, 21, 255))
    d.polygon([(32, 90), (58, 58), (76, 80), (88, 68), (98, 90)], fill=(124, 58, 237, 255))
    return im


def clock():
    im, d = tile((56, 189, 248), (2, 132, 199))
    d.ellipse([26, 26, 102, 102], fill=WHITE)
    d.line([(64, 64), (64, 40)], fill=(15, 23, 42, 255), width=8)
    d.line([(64, 64), (84, 74)], fill=(15, 23, 42, 255), width=8)
    d.ellipse([58, 58, 70, 70], fill=(15, 23, 42, 255))
    return im


def main():
    os.makedirs(OUT, exist_ok=True)
    for name, fn in (("term", term), ("files", files), ("edit", edit),
                     ("calc", calc), ("image", image), ("clock", clock)):
        fn().save(os.path.join(OUT, name + ".png"))
        print("icon", name)


if __name__ == "__main__":
    main()
