#!/usr/bin/env python3
"""mkintro.py - packs the pictures and shapes of the start-up animation into src/intro_data.c.

    python3 tools/mkintro.py <output folder of the example image, e.g. out/field_A>

Only run when the animation needs other data. Needs numpy, scipy and tifffile. The folder is what the program itself writes
for the example image field_A (public: release test-data of this repository) with bud classification on. From it come the
cells, nuclei, spot positions and the outline of the cell with the big bud. The maze is the one of assets/logo.png, traced
as arcs and lines in the logo's own units (its picture scaled to 2000 pixels wide).
"""
import heapq, math, sys, zlib
import numpy as np, tifffile
from scipy import ndimage as ndi

P = 96                                                     # one cell picture: 96 x 96 pixels of the image
HERO, HERO_BUD = (411, 177), (406, 119)                    # y, x of the cell the camera dives into, and of its bud
LM, LB = (722, 789), (1584, 383)                           # centres of mother and bud in the logo


def load(folder):
    rd = lambda f: tifffile.imread(f"{folder}/{f}").astype(float)
    def norm(name, lo, hi):
        a = rd(f"projections/{name}_max.tif"); l, h = np.percentile(a, [lo, hi]); return np.clip((a - l) / (h - l), 0, 1)
    dapi, sun, srl, ash = norm("DAPI", 60, 99.9), norm("SUN4", 70, 99.8), norm("SRL1", 70, 99.8), norm("ASH1CLB2", 70, 99.8)
    dic = rd("aligned_DIC.tif"); dic[dic == 0] = np.median(dic)              # 0: moved in from outside the image
    dic = np.clip(.5 + (dic - np.median(dic)) / 12000, 0, 1)
    dic = np.abs(dic - .5) * 1.5 + np.clip(dic - .5, 0, 1) * 1.2 + .1
    planes = np.dstack([ash * .95 + srl * .85, sun * .95 + srl * .62, ash * .9 + sun * .25 + srl * .05, dapi, dic])
    # cells cut off by the edge of the image fade out there
    y, x = np.indices(dic.shape); planes *= np.clip((np.minimum.reduce([x, y, dic.shape[1] - 1 - x, dic.shape[0] - 1 - y]) - 4) / 12, 0, 1)[..., None]
    # the masks with the cells at the edge, moved to the spots the way the aligned masks were
    masks, pp, al = (tifffile.imread(f"{folder}/{f}") for f in ("DIC_masks_align.tif", "DIC_masks_pp.tif", "aligned_DIC_masks.tif"))
    buds = tifffile.imread(f"{folder}/corrected/bud_corrected_masks.tif") == 1
    _, dy, dx = max(((np.roll(pp, (a, b), (0, 1)) == al).mean(), a, b) for a in range(-8, 9) for b in range(-8, 9))
    masks = ndi.shift(masks, (dy, dx), order=0, cval=0).astype(int)
    extra, _ = ndi.label(buds & (masks == 0))
    masks[extra > 0] = extra[extra > 0] + masks.max()
    cells, pics = [], []
    for l in np.unique(masks)[1:]:
        pieces, n = ndi.label(masks == l)
        m = pieces == 1 + np.argmax(ndi.sum(pieces > 0, pieces, range(1, n + 1)))
        if m.sum() < 120: continue
        iy, ix = (int(round(c)) for c in ndi.center_of_mass(m))
        soft = np.clip(ndi.gaussian_filter(ndi.binary_dilation(m, iterations=5).astype(float), 3), 0, 1)
        tight = np.clip(ndi.gaussian_filter(ndi.binary_dilation(m).astype(float), 1.3), 0, 1)
        z = planes * np.dstack([soft] * 4 + [tight])
        pics.append(np.pad(z, ((P // 2, P // 2), (P // 2, P // 2), (0, 0)))[iy:iy + P, ix:ix + P])
        ny, nx = ndi.center_of_mass(np.where(ndi.binary_dilation(m, iterations=2), dapi, 0) ** 3)
        cells.append([ix, iy, round((nx - ix) * 10), round((ny - iy) * 10), int(dapi[m].max() > .45)])
    spots = []
    for k, ch in enumerate(("SUN4", "SRL1", "ASH1CLB2")):
        spots += [[int(s[2]), int(s[1]), int(s[0]), k] for s in np.load(f"{folder}/{ch}_decomposed_spots.npy")]
    mother = al == al[HERO]
    lab, _ = ndi.label(buds); bud = lab == lab[HERO_BUD]
    return cells, np.array(pics), spots, mother, bud


def angle(c, p): return math.atan2(p[1] - c[1], p[0] - c[0])


def outline(mask, c, a0, a1, n, rot):
    """distance from the centre to the edge of a mask, for n directions from a0 to a1 (in the logo's orientation)"""
    r = []
    for a in np.linspace(a0, a1, n):
        d = 0
        while ndi.map_coordinates(mask.astype(float), [[c[0] + math.sin(a - rot) * d], [c[1] + math.cos(a - rot) * d]], order=1)[0] >= .5: d += .25
        r.append(d)
    return ndi.gaussian_filter1d(np.array(r), 2)


ARCS = [((802, 709), (831, 757), 113), ((812, 624), (911, 779), 189), ((933, 627), (720, 525), 264), ((597, 558), (576, 1008), 264),
        ((690, 1052), (985, 812), 264), ((1024, 632), (768, 454), 339), ((511, 523), (483, 1030), 339), ((1020, 954), (1050, 692), 339),
        ((731, 1129), (935, 1053), 339), ((1056, 545), (686, 376), 415), ((556, 408), (319, 700), 415), ((311, 829), (511, 1147), 415),
        ((1108, 943), (1090, 596), 415), ((638, 1196), (930, 1149), 415), ((1076, 448), (261, 626), 491), ((244, 898), (1053, 1153), 491),
        ((1141, 1048), (1182, 615), 491), ((1186, 463), (165, 690), 566), ((158, 823), (1270, 641), 566), ((1280, 473), (1311, 532), 641)]
LINES = [((802, 709), (933, 627)), ((831, 757), (1280, 473)), ((911, 779), (1050, 692)), ((1182, 615), (1311, 532)), ((1056, 545), (1186, 463)),
         ((686, 376), (720, 525)), ((603, 315), (673, 604)), ((556, 408), (597, 558)), ((87, 752), (383, 771)), ((165, 690), (319, 700)),
         ((158, 829), (311, 829)), ((576, 1008), (511, 1147)), ((655, 967), (533, 1240)), ((690, 1052), (638, 1196)), ((935, 1053), (1053, 1153)),
         ((927, 960), (1158, 1147)), ((1020, 954), (1141, 1048))]


def maze():
    out = []
    for p, q, r in ARCS:                                   # each arc runs counter-clockwise on the screen
        a, b = angle(LM, p), angle(LM, q)
        while b >= a: b -= 2 * math.pi
        out.append([[LM[0] + r * math.cos(t), LM[1] + r * math.sin(t)] for t in np.linspace(a, b, max(3, int(r * (a - b) / 14)))])
    for p, q in LINES:
        out.append([[p[0] + (q[0] - p[0]) * t, p[1] + (q[1] - p[1]) * t] for t in np.linspace(0, 1, max(2, int(math.dist(p, q) / 14)))])
    return out


def routes(walls):
    """the way through the corridors: from the nucleus to the bud, and for each green eater to its place in the logo"""
    q = 4; w, h = 2000 // q, 1547 // q
    yy, xx = np.mgrid[:h, :w] * q
    free = ((xx - LM[0]) ** 2 + (yy - LM[1]) ** 2 < 680 ** 2) | ((xx - LB[0]) ** 2 + (yy - LB[1]) ** 2 < 346 ** 2)
    d2 = np.full((h, w), 1e9)
    for l in walls:
        for (x0, y0), (x1, y1) in zip(l, l[1:]):
            t = np.clip(((xx - x0) * (x1 - x0) + (yy - y0) * (y1 - y0)) / ((x1 - x0) ** 2 + (y1 - y0) ** 2), 0, 1)
            d2 = np.minimum(d2, (xx - x0 - t * (x1 - x0)) ** 2 + (yy - y0 - t * (y1 - y0)) ** 2)
    free &= d2 > 8 ** 2
    room = ndi.distance_transform_edt(free)
    def route(a, b):
        s, e = (int(a[1] / q), int(a[0] / q)), (int(b[1] / q), int(b[0] / q))
        best, prev, heap = {s: 0}, {}, [(0, s)]
        while heap:
            k, u = heapq.heappop(heap)
            if u == e: break
            if k > best[u]: continue
            for dy in (-1, 0, 1):
                for dx in (-1, 0, 1):
                    v = (u[0] + dy, u[1] + dx)
                    if v == u or not free[v]: continue
                    c = k + math.hypot(dy, dx) * (1 + 30 / room[v] ** 2)
                    if c < best.get(v, 1e9): best[v] = c; prev[v] = u; heapq.heappush(heap, (c, v))
        p = [e]
        while p[-1] != s: p.append(prev[p[-1]])
        p = ndi.gaussian_filter1d(np.array(p[::-1], float) * q, 3, axis=0, mode="nearest")
        return [[x, y] for y, x in p[::6]] + [[p[-1][1], p[-1][0]]]
    eaters = [((420, 1240), (406, 469)), ((980, 560), (858, 615)), ((1050, 1010), (1292, 595)), ((620, 1400), (119, 808)), ((800, 1330), (696, 1157))]
    return [route(LM, (1330, 480))] + [route(a, b) for a, b in eaters]


def main():
    cells, pics, spots, mother, bud = load(sys.argv[1])
    hc, bc = ndi.center_of_mass(mother), ndi.center_of_mass(bud)
    rot = angle(LM, LB) - math.atan2(bc[0] - hc[0], bc[1] - hc[1])
    a0, a1 = angle(LM, (1229, 320)), angle(LM, (1407, 693)) - 2 * math.pi
    b0, b1 = angle(LB, (1236, 325)), angle(LB, (1375, 674))
    while a1 >= a0: a1 -= 2 * math.pi
    while a1 < a0 - 2 * math.pi: a1 += 2 * math.pi
    while b1 <= b0: b1 += 2 * math.pi
    walls = maze(); ways = routes(walls)
    # pictures: planes one after the other, 64 levels, each value minus its left neighbour (packs better)
    q = np.round(np.clip(pics, 0, 1) * 63).astype(np.uint8).transpose(3, 0, 1, 2)
    d = q.copy(); d[..., 1:] = q[..., 1:] - q[..., :-1]
    i16 = lambda v: np.array(v, dtype="<i2").tobytes()
    num = []
    for c in cells: num += c
    for s in spots: num += s
    rad = [outline(mother, hc, a0, a1, 120, rot), outline(bud, bc, b0, b1, 70, rot)]
    for r in rad: num += [round(v * 100) for v in r]
    lists = walls + ways
    num += [len(l) for l in lists]
    for l in lists: num += [round(v * 10) for p in l for v in p]
    raw = i16(num) + d.tobytes()
    packed = zlib.compress(raw, 9)
    # five characters for four bytes, from an alphabet that needs no escapes in C
    abc = "".join(chr(c) for c in range(35, 127) if chr(c) not in '\\?"')[:85]
    pad = packed + b"\0" * (-len(packed) % 4)
    text = []
    for i in range(0, len(pad), 4):
        v = int.from_bytes(pad[i:i + 4], "little")
        for _ in range(5): text.append(abc[v % 85]); v //= 85
    text = "".join(text)
    f = lambda v: f"{v:.4f}f"
    with open("src/intro_data.c", "w") as o:
        o.write("/* intro_data.c - pictures and shapes of the start-up animation. Made by tools/mkintro.py: do not edit. */\n#include \"intro_data.h\"\n")
        o.write(f"const IntroHeader intro_header = {{ {len(cells)}, {len(spots)}, {len(walls)}, {len(ways)}, {len(num)}, {len(raw)}, {len(packed)},\n"
                f"    {{ {f(hc[1])}, {f(hc[0])} }}, {{ {f(bc[1])}, {f(bc[0])} }}, {f(rot)}, {{ {f(a0)}, {f(a1)} }}, {{ {f(b0)}, {f(b1)} }} }};\n")
        o.write(f"const char intro_alphabet[86] = \"{abc}\";\nconst char intro_packed[] =\n")
        for i in range(0, len(text), 120): o.write(f'"{text[i:i + 120]}"\n')
        o.write(";\n")
    print(f"{len(cells)} cells, {len(spots)} spots, {len(raw)} bytes packed to {len(packed)}")


main()
