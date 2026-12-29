"""
Compares the C port of spot detection / decomposition / alignment (tests/check_spots.c) with the Python version.

    python -I tests/compare_spots.py <check_spots program> <image folder> <work folder> [channel ..]

image folder: {channel}.tif stacks, DIC_masks_pp.tif, DIC.tif, reference/step3/img.json (focus range per channel) -
the layout of a buddy output folder with its reference results. The Python results of every stage are computed once
with Big-FISH and kept in <work folder>/ref; the C program writes to <work folder>/out.
"""
import json
import subprocess
import sys
import warnings
from pathlib import Path

import numpy as np
from skimage import io

SCALE, RADIUS, SIGMA = [200, 65, 65], [880, 120, 120], [0.75, 2.3, 2.3]


def make_reference(data, ref, ch, r):
    """Every stage of the Python version for one channel, with a fixed threshold (50) and the automatic one."""
    import bigfish.detection as det
    import bigfish.stack as stack
    from bigfish.detection import spot_detection as sd, spot_modeling as sm, utils as du
    from buddy.spots import detection
    img = io.imread(data / f"{ch}.tif")
    filtered = stack.remove_background_gaussian(img, sigma=SIGMA)
    np.save(ref / f"{ch}_filtered.npy", filtered)
    px = du.get_object_radius_pixel(SCALE, RADIUS, 3)
    log = stack.log_filter(filtered, px)
    np.save(ref / f"{ch}_log.npy", log)
    np.save(ref / f"{ch}_localmax.npy", sd.local_maximum_detection(log, px))
    spots, _, _ = detection.detect_spots(img, filtered, r["ifx_1"], r["ifx_2"], 50, SCALE, RADIUS)
    np.save(ref / f"{ch}_spots50.npy", spots)
    spots_a, thr_a, _ = detection.detect_spots(img, filtered, r["ifx_1"], r["ifx_2"], None, SCALE, RADIUS)
    np.save(ref / f"{ch}_spots_auto.npy", spots_a)
    t, c, thr_e = det.get_elbow_values(filtered, voxel_size=SCALE, spot_radius=RADIUS)
    np.save(ref / f"{ch}_curve.npy", np.stack([t.astype(float), c]))
    info = {"threshold_auto": thr_a, "elbow": thr_e}
    for name, sp in (("50", spots), ("auto", spots_a)):
        s3 = np.asarray(sp)[:, :3].copy()
        np.random.seed(0)                                   # the stages of decompose_dense, one by one
        den = stack.remove_background_gaussian(img, sigma=tuple(px))
        reference = du.build_reference_spot(den, s3, SCALE, RADIUS, alpha=0.5)
        info["fit_" + name] = [float(v) for v in sm.modelize_spot(reference, SCALE, RADIUS, return_coord=True)]
        if name == "50":
            np.save(ref / f"{ch}_denoised.npy", den)
        np.save(ref / f"{ch}_ref_{name}.npy", reference)
        dec, dense, reference_2, _ = detection.decompose_spots(img, sp, SCALE, RADIUS)
        assert (reference_2 == reference).all()
        np.save(ref / f"{ch}_decomposed_{name}.npy", dec)
        np.save(ref / f"{ch}_dense_{name}.npy", dense)
    json.dump(info, open(ref / f"{ch}_info.json", "w"), indent=1)


def same(name, a, b):
    a, b = np.asarray(a), np.asarray(b)
    if a.shape != b.shape:
        print(f"  {name}: DIFFERENT shape {a.shape} (C) / {b.shape} (Python)")
        return False
    diff = np.abs(a.astype(np.float64) - b.astype(np.float64))
    n = int((diff > 0).sum())
    print(f"  {name}: " + ("identical" if n == 0 else f"DIFFERENT in {n} of {a.size} values, max abs difference {diff.max():g}") + f"  {a.shape}")
    return n == 0


def table_difference(name, a, b):
    """Two spot tables: identical, or how many rows differ and by how much."""
    if same(name, a, b):
        return True
    sa, sb = {tuple(r) for r in a[:, :3].tolist()}, {tuple(r) for r in b[:, :3].tolist()}
    print(f"    rows only in C: {len(sa - sb)}, only in Python: {len(sb - sa)}")
    if a.shape == b.shape and len(a):
        print(f"    max coordinate difference row by row: {np.abs(a[:, :3] - b[:, :3]).max()}")
    return False


def run(exe, *args):
    out = subprocess.run([str(exe), *map(str, args)], capture_output=True, text=True)
    if out.returncode:
        sys.exit(f"check_spots {' '.join(map(str, args))} failed: {out.stderr}")
    return dict(line.split(" ", 1) for line in out.stdout.splitlines() if " " in line and not line.startswith("curve ")), out.stdout


def main():
    warnings.simplefilter("ignore")
    exe, data, work = Path(sys.argv[1]).resolve(), Path(sys.argv[2]), Path(sys.argv[3])
    channels = sys.argv[4:] or ["ASH1CLB2", "SRL1", "SUN4"]
    ref, out = work / "ref", work / "out"
    ref.mkdir(parents=True, exist_ok=True)
    results = json.load(open(data / "reference" / "step3" / "img.json"))["results"]
    ok = True

    # random numbers
    import numpy.random as npr
    lines = []
    npr.seed(0)
    n = 1
    while n <= 3000:
        v = list(range(n)); npr.shuffle(v); lines.append(" ".join(map(str, v)) + " "); n = n * 3 + 1
    for seed in (0, 1, 0x123456789abcdef):
        g = npr.default_rng(seed)
        lines.append(" ".join(str(int(g.integers(-200, 201))) for _ in range(2000)) + " ")
        lines.append(f"{int(g.integers(0, 1 << 40))} {int(g.integers(-5, 4294967291))} {int(g.integers(3, 4))} {int(g.bit_generator.random_raw())}")
    good = run(exe, "rng")[1].split("\n")[:len(lines)] == lines
    print("random numbers (shuffle with seed 0, default_rng(..).integers):", "identical" if good else "DIFFERENT")
    ok &= good

    # the gaussian filter on doubles. NumPy's exp (SIMD, depends on the processor) and the exp of the C library differ in
    # the last bit of some kernel weights, so the bit-for-bit comparison uses SciPy's own filter with weights from math.exp.
    import math
    from scipy import ndimage as ndi

    def weights(sigma, order):
        radius = int(4 * sigma + 0.5)
        x = np.arange(-radius, radius + 1)
        phi = np.array([math.exp(-0.5 / (sigma * sigma) * float(v * v)) for v in x])
        phi = phi / phi.sum()
        q0 = 1 / -(sigma * sigma)
        return phi if order == 0 else (x.astype(float) ** 2 * (q0 * q0) + q0) * phi

    a = np.random.default_rng(5).random((9, 70, 45)) * 3 - 1
    a.tofile(work / "filter_in.raw")
    print("gaussian filter of doubles:")
    for sigma, order, mode in (((0.75, 2.3, 2.3), (0, 0, 0), "nearest"), ((4.4, 1.846, 1.846), (2, 0, 0), "reflect"), ((4.4, 1.846, 1.846), (0, 2, 0), "reflect"),
                               ((1.3, 0, 2.5), (0, 0, 2), "reflect"), ((30.0, 3.1, 50.0), (2, 0, 0), "nearest")):
        run(exe, "filter", work / "filter_in.raw", *a.shape, *sigma, *order, mode, work / "filter_out.raw")
        c = np.fromfile(work / "filter_out.raw").reshape(a.shape)
        p = a
        for axis in range(3):
            if sigma[axis] > 1e-15:
                p = ndi.correlate1d(p, weights(sigma[axis], order[axis])[::-1], axis, mode=mode)
        ok &= same(f"sigma {sigma} order {order} {mode}, scipy correlate1d with C-library exp weights (bit for bit)", c, p)
        print(f"    against scipy gaussian_filter (NumPy exp): max abs difference {np.abs(c - ndi.gaussian_filter(a, sigma, order=order, mode=mode)).max():.3g}")

    for ch in channels:
        r = results[ch]
        if not (ref / f"{ch}_info.json").is_file():
            print(f"{ch}: computing the Python reference (slow)")
            make_reference(data, ref, ch, r)
        info = json.load(open(ref / f"{ch}_info.json"))
        for name in ("50", "auto"):
            print(f"{ch}, threshold {name}:")
            o = out / f"{ch}_{name}"
            c, _ = run(exe, "run", data / f"{ch}.tif", o, f"threshold={name}", f"focus={r['ifx_1']},{r['ifx_2']}")
            if name == "50":
                ok &= same("filtered image", io.imread(o / "filtered.tif"), np.load(ref / f"{ch}_filtered.npy"))
                ok &= same("LoG image", io.imread(o / "log.tif"), np.load(ref / f"{ch}_log.npy"))
                ok &= same("local maxima", io.imread(o / "maxima.tif") > 0, np.load(ref / f"{ch}_localmax.npy"))
                ok &= same("denoised image (decomposition)", io.imread(o / "denoised.tif"), np.load(ref / f"{ch}_denoised.npy"))
                ok &= table_difference("spots == reference/step3 of the image folder", np.load(o / "spots.npy"), np.load(data / "reference" / "step3" / f"{ch}_spots.npy"))
                ok &= table_difference("dense regions == reference/step3", np.load(o / "dense_regions.npy"), np.load(data / "reference" / "step3" / f"{ch}_dense_regions.npy"))
            else:
                curve = np.loadtxt(o / "curve.txt").T.reshape(2, -1)
                pc = np.load(ref / f"{ch}_curve.npy")
                good = curve.shape == pc.shape and np.array_equal(curve[0], pc[0])
                print(f"  threshold curve: {curve.shape[1]} points (Python {pc.shape[1]}), thresholds {'identical' if good else 'DIFFERENT'}, "
                      f"max abs difference of the smoothed log counts {np.abs(curve[1] - pc[1]).max() if curve.shape == pc.shape else 'n/a'}")
                good &= float(c["threshold"]) == info["threshold_auto"] == float(c["curve_threshold"])
                print(f"  automatic threshold: {c['threshold']} (Python {info['threshold_auto']})", "identical" if good else "DIFFERENT")
                ok &= good
            ok &= table_difference("spots", np.load(o / "spots.npy"), np.load(ref / f"{ch}_spots{'50' if name == '50' else '_auto'}.npy"))
            ok &= same("reference spot", io.imread(o / "reference_spot.tif"), np.load(ref / f"{ch}_ref_{name}.npy"))
            fit_c, fit_p = np.array(c["fit"].split(), float), np.array(info["fit_" + name])
            print("  gaussian fit (mu z y x, sigma z yx, amplitude, background), relative difference to scipy curve_fit:",
                  " ".join(f"{v:.1e}" for v in np.abs(fit_c - fit_p) / np.abs(fit_p)), f"({c['fit_evaluations']} evaluations)")
            ok &= table_difference("decomposed spots", np.load(o / "decomposed_spots.npy"), np.load(ref / f"{ch}_decomposed_{name}.npy"))
            ok &= table_difference("dense regions", np.load(o / "dense_regions.npy"), np.load(ref / f"{ch}_dense_{name}.npy"))
            print("  seconds:", " ".join(f"{k[5:]} {v}" for k, v in c.items() if k.startswith("time_")))

        from buddy.spots import detection
        masks = [p for p in (data / "DIC_masks.tif", data / "DIC_masks_pp.tif") if p.is_file()]
        if masks:
            c, _ = run(exe, "focus", data / f"{ch}.tif", masks[0])
            patch = detection.find_high_density_patch(io.imread(masks[0]), patch_size=(200, 200))
            f = detection.find_focus(io.imread(data / f"{ch}.tif"), patch, (200, 200))
            got = {k: int(c[k]) for k in ("z_max_focus", "ifx_1", "ifx_2")}
            good = got == f and tuple(map(int, c["patch"].split())) == tuple(patch) and all(got[k] == r[k] for k in got)
            print(f"{ch}: focus {got}, patch {c['patch']} (Python {f}, {tuple(map(int, patch))}; img.json {r['z_max_focus']} {r['ifx_1']} {r['ifx_2']}):",
                  "identical" if good else "DIFFERENT", f" {c['time_focus']} s")
            ok &= good

    # alignment, with the spots of the reference
    if (data / "DIC_masks_pp.tif").is_file():
        from buddy.spots import alignment
        tables = [data / "reference" / "step3" / f"{ch}_spots.npy" for ch in ("ASH1CLB2", "SRL1", "SUN4") if (data / "reference" / "step3" / f"{ch}_spots.npy").is_file()]
        dic = data / "DIC.tif"
        c, _ = run(exe, "align", data / "DIC_masks_pp.tif", dic if dic.is_file() else "-", out / "align", *tables)
        spots = np.concatenate([np.load(t)[:, :3] for t in tables]).astype(float)
        cells = io.imread(data / "DIC_masks_pp.tif")
        h, w = max(cells.shape[0], int(spots[:, 1].max()) + 1), max(cells.shape[1], int(spots[:, 2].max()) + 1)
        padded = alignment.pad_to(cells, h, w)
        mask_shift, spot_shift = alignment.estimate_alignment_shift(spots, padded, rng=np.random.default_rng(0))
        got = tuple(map(int, c["mask_shift"].split())), tuple(map(int, c["spot_shift"].split()))
        good = got == (tuple(map(int, mask_shift)), tuple(map(int, spot_shift)))
        print(f"alignment: mask shift {got[0]}, spot shift {got[1]} (Python {mask_shift}, {spot_shift}):", "identical" if good else "DIFFERENT", f" {c['time_align']} s")
        ok &= good
        from scipy.ndimage import shift as ndi_shift
        ok &= same("aligned cell masks == scipy shift", io.imread(out / "align" / "aligned_DIC_masks.tif"), ndi_shift(padded, mask_shift, order=0, mode="constant", cval=0))
        if (data / "reference" / "step3" / "aligned_DIC_masks.tif").is_file():
            ok &= same("aligned cell masks == reference/step3", io.imread(out / "align" / "aligned_DIC_masks.tif"), io.imread(data / "reference" / "step3" / "aligned_DIC_masks.tif"))
        if dic.is_file():
            ok &= same("aligned DIC == scipy shift", io.imread(out / "align" / "aligned_DIC.tif"),
                       ndi_shift(alignment.pad_to(io.imread(dic), h, w), mask_shift, order=0, mode="constant", cval=0))
    print("ALL IDENTICAL" if ok else "SOME RESULTS DIFFER (see above)")


if __name__ == "__main__":
    main()
