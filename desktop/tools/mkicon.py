#!/usr/bin/env python3
"""mkicon.py - makes the program icon from assets/logo.png (needs Pillow; only run when the logo changes).

    python3 tools/mkicon.py          (from the desktop folder)

Writes assets/buddy.ico (linked into buddy.exe through assets/buddy.rc) and src/icon_data.c (the window icon on Linux).
48 pixels and larger are the logo itself; at 16 to 40 pixels its maze lines blur, so those sizes are a simplified drawing
of the same picture: mother cell, bud, orange centre and a few red dots.
"""
import struct, io, sys
from PIL import Image, ImageDraw

def square(logo):
    w, h = logo.size
    box = logo.getbbox()
    logo = logo.crop(box)
    side = max(logo.size)
    out = Image.new("RGBA", (side, side), (0, 0, 0, 0))
    out.paste(logo, ((side - logo.size[0]) // 2, (side - logo.size[1]) // 2))
    return out

def simple(size, ref):
    """the same picture without the maze, drawn 8x too large and scaled down; positions measured on the square logo"""
    k = 8 * size
    im = Image.new("RGBA", (k, k), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    green, blue, orange, red, black = (227, 242, 230, 255), (18, 115, 196, 255), (246, 161, 131, 255), (237, 28, 36, 255), (0, 0, 0, 255)
    line = max(k * 0.045, 8 * 1.2)
    def disc(cx, cy, r, fill, outline=None, width=0):
        d.ellipse([k * (cx - r), k * (cy - r), k * (cx + r), k * (cy + r)], fill=fill, outline=outline, width=int(round(width)))
    disc(0.785, 0.31, 0.185, green, blue, line)            # bud
    disc(0.36, 0.555, 0.35, green, blue, line)             # mother
    disc(0.76, 0.33, 0.185 - line / k, green)              # the opening between them
    if size >= 24:
        d.ellipse([k * 0.14, k * 0.335, k * 0.58, k * 0.775], outline=black, width=int(round(line * 0.55)))   # one ring of the maze
    disc(0.36, 0.555, 0.11 if size >= 24 else 0.13, orange)
    disc(0.36, 0.555, 0.035 if size >= 24 else 0.05, red)
    for x, y in ((0.80, 0.22), (0.87, 0.36), (0.72, 0.38)) if size >= 24 else ((0.80, 0.30),):
        disc(x, y, 0.035 if size >= 24 else 0.055, red)
    return im.resize((size, size), Image.LANCZOS)

def main():
    logo = square(Image.open("assets/logo.png").convert("RGBA"))
    icons = {s: (simple(s, logo) if s <= 40 else logo.resize((s, s), Image.LANCZOS)) for s in (16, 20, 24, 32, 40, 48, 64, 128, 256)}
    # .ico: every size as a PNG entry (Windows Vista and later)
    blobs = []
    for s, im in icons.items():
        b = io.BytesIO(); im.save(b, "PNG"); blobs.append((s, b.getvalue()))
    with open("assets/buddy.ico", "wb") as f:
        f.write(struct.pack("<HHH", 0, 1, len(blobs)))
        at = 6 + 16 * len(blobs)
        for s, data in blobs:
            f.write(struct.pack("<BBBBHHII", s % 256, s % 256, 0, 0, 1, 32, len(data), at)); at += len(data)
        for s, data in blobs: f.write(data)
    with open("src/icon_data.c", "w") as f:
        f.write("/* icon_data.c - the program icon, 64 x 64, 0xAARRGGBB. Made by tools/mkicon.py from assets/logo.png: do not edit. */\n")
        f.write('#include "base.h"\nconst int icon_size = 64;\nconst u32 icon_argb[64 * 64] = {\n')
        px = list(icons[64].convert("RGBA").getdata())
        for i in range(0, len(px), 8):
            f.write("    " + ", ".join("0x%02x%02x%02x%02x" % (a, r, g, b) for r, g, b, a in px[i:i + 8]) + ",\n")
        f.write("};\n")
    sheet = Image.new("RGBA", (16 + sum(s + 16 for s in icons), 256 + 32), (40, 42, 48, 255))
    x = 16
    for s, im in icons.items():
        sheet.paste(im, (x, 16 + 256 - s), im); x += s + 16
    if len(sys.argv) > 1: sheet.save(sys.argv[1])

main()
