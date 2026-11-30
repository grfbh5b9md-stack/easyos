#!/usr/bin/env python3
"""Turn a wallpaper PNG into the easyOS splash blob.

The splash runs before anything else exists, so it cannot decode images:
this pre-bakes the artwork into a 256-colour indexed blob that easyboot
blits with nearest-neighbour scaling.

Format:  "ESPL" | u16 w | u16 h | 768 bytes palette | w*h palette indices

Usage: mksplash.py ART.png OUT.bin [--preview out.png]
"""

import os
import struct
import sys

from PIL import Image, ImageDraw, ImageFilter, ImageFont

ART_W, ART_H = 1280, 800

FONTS = [
    "/System/Library/Fonts/Menlo.ttc",
    "/System/Library/Fonts/Supplemental/Andale Mono.ttf",
    "/System/Library/Fonts/SFNSMono.ttf",
]


def cover(im, tw, th):
    """Scale so the frame can be cropped from the top-left corner.

    Cropping away the bottom-right sliver also removes the generator's
    watermark, which always sits in that corner - no inpainting needed."""
    w, h = im.size
    margin_x, margin_y = int(tw * 0.11), int(th * 0.10)
    scale = max((tw + margin_x) / w, (th + margin_y) / h)
    nw, nh = int(w * scale + 0.5), int(h * scale + 0.5)
    im = im.resize((nw, nh), Image.LANCZOS)
    return im.crop((0, 0, tw, th))


LOGO_ROWS = ["####  ##   ### #   #  ##   ###", "#    #  # #    #   # #  # #   ",
             "###  ####  ##   # #  #  #  ## ", "#    #  #    #   #   #  #    #",
             "#### #  # ###    #    ##   ### "]


def brand(im, cell=20, alpha=205, color=(0x36, 0xd3, 0xe3)):
    """Stamp the easyOS block wordmark, same glyphs as the boot splash."""
    w, h = im.size
    lw, lh = 30 * cell, 5 * cell
    x = (w - lw) // 2   # centred: a 4:3 screen crops the sides, not the mark
    y = int(h * 0.56)
    layer = Image.new("RGBA", im.size, (0, 0, 0, 0))
    d = ImageDraw.Draw(layer)
    for r, row in enumerate(LOGO_ROWS):
        for i, ch in enumerate(row):
            if ch == "#":
                x0, y0 = x + i * cell, y + r * cell
                d.rectangle([x0, y0, x0 + cell - 2, y0 + cell - 2],
                            fill=color + (alpha,))
    # a quiet version line under the mark
    small = None
    for path in FONTS:
        if not os.path.exists(path):
            continue
        try:
            small = ImageFont.truetype(path, int(cell * 0.95), index=0)
            break
        except Exception:
            continue
    if small is not None:
        d.text((x + 3, y + lh + int(cell * 0.7)), "a very small gnu/linux  -  0.1",
               font=small, fill=(0xb2, 0xc8, 0xda, 235))

    base = im.convert("RGBA")
    base.alpha_composite(layer)
    return base.convert("RGB")


def main():
    if len(sys.argv) < 3:
        sys.stderr.write(__doc__)
        return 2
    src, out = sys.argv[1], sys.argv[2]
    preview = None
    if "--preview" in sys.argv:
        preview = sys.argv[sys.argv.index("--preview") + 1]
    png = None
    if "--png" in sys.argv:
        png = sys.argv[sys.argv.index("--png") + 1]
    png = None
    if "--png" in sys.argv:
        png = sys.argv[sys.argv.index("--png") + 1]

    im = Image.open(src).convert("RGB")
    im = cover(im, ART_W, ART_H)
    if "--brand" in sys.argv:
        im = brand(im)

    # a touch darker and slightly blue: the logo and progress bar sit on top
    im = im.point(lambda v: int(v * 0.92))

    pal = im.quantize(colors=256, method=Image.MEDIANCUT, dither=Image.NONE)
    raw = pal.tobytes()
    palette = pal.getpalette()[: 256 * 3]
    palette += [0] * (768 - len(palette))

    with open(out, "wb") as fh:
        fh.write(b"ESPL")
        fh.write(struct.pack("<HH", ART_W, ART_H))
        fh.write(bytes(palette))
        fh.write(raw)

    print("splash  %dx%d -> %s (%.0f KiB)" % (ART_W, ART_H, out, len(raw) / 1024 + 0.75))
    if png:
        pal.convert("RGB").save(png)
        print("png     %s" % png)
    if png:
        pal.convert("RGB").save(png)
        print("png     %s" % png)
    if preview:
        pal.convert("RGB").save(preview)
        print("preview %s" % preview)
    return 0


if __name__ == "__main__":
    sys.exit(main())
