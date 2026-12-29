# Makes src/font_data.c from DejaVuSans.ttf: the outlines (quadratic curves) of the characters the program needs.
import sys
from fontTools.ttLib import TTFont
ttf, out = sys.argv[1], sys.argv[2]
f = TTFont(ttf)
cmap = f.getBestCmap()
glyf = f['glyf']; hmtx = f['hmtx']
ranges = [(0x20, 0x7e), (0xa0, 0x17f), (0x18f, 0x192), (0x1fa, 0x1ff), (0x218, 0x21b), (0x2c6, 0x2c7), (0x2d8, 0x2dd),
          (0x384, 0x3ce), (0x400, 0x45f), (0x490, 0x491), (0x2010, 0x2026), (0x2030, 0x2030), (0x2032, 0x2033), (0x2039, 0x203a),
          (0x20ac, 0x20ac), (0x2122, 0x2122), (0x2190, 0x2195), (0x21b6, 0x21b7), (0x21ba, 0x21bb), (0x2202, 0x2202), (0x2206, 0x2206),
          (0x220f, 0x2212), (0x2219, 0x221a), (0x221e, 0x221e), (0x2248, 0x2248), (0x2260, 0x2265), (0x25a0, 0x25a1), (0x25b2, 0x25b3),
          (0x25b6, 0x25b7), (0x25bc, 0x25bd), (0x25c0, 0x25c1), (0x25cb, 0x25cb), (0x25cf, 0x25cf), (0x2713, 0x2717), (0xfffd, 0xfffd)]
cps = [c for a, b in ranges for c in range(a, b + 1) if c in cmap]
data, index = [], []
for cp in cps:
    name = cmap[cp]
    g = glyf[name]
    coords, ends, flags = g.getCoordinates(glyf)
    index.append((cp, len(data)))
    data.append(hmtx[name][0])
    data.append(len(ends))
    start = 0
    for e in ends:
        data.append(e + 1 - start)
        for i in range(start, e + 1):
            x, y = coords[i]
            data.append(int(round(x)) * 2 + (flags[i] & 1))
            data.append(int(round(y)))
        start = e + 1
hhea = f['hhea']; xh = glyf[cmap[ord('x')]].yMax; ch = glyf[cmap[ord('H')]].yMax
with open(out, 'w') as o:
    o.write('/* font_data.c - glyph outlines of DejaVu Sans (see desktop/THIRD_PARTY.md), made by a script from DejaVuSans.ttf.\n'
            '   Per glyph: advance, number of contours, then per contour: number of points, and x * 2 + on_curve, y for each point\n'
            '   (TrueType quadratic outlines, in font units). */\n#include "font.h"\n')
    o.write(f'const int font_units = {f["head"].unitsPerEm}, font_ascent = {hhea.ascent}, font_descent = {-hhea.descent}, '
            f'font_xheight = {xh}, font_capheight = {ch};\n')
    o.write(f'const int font_glyph_count = {len(index)};\n')
    o.write('const unsigned short font_codes[] = {\n')
    for i in range(0, len(index), 20):
        o.write(','.join(str(c) for c, _ in index[i:i + 20]) + ',\n')
    o.write('};\nconst int font_offsets[] = {\n')
    for i in range(0, len(index), 20):
        o.write(','.join(str(p) for _, p in index[i:i + 20]) + ',\n')
    o.write('};\nconst short font_points[] = {\n')
    for i in range(0, len(data), 40):
        o.write(','.join(str(v) for v in data[i:i + 40]) + ',\n')
    o.write('};\n')
print(len(cps), 'glyphs', len(data), 'numbers', min(data), max(data))
