"""Compares src/glint.c with the Python package "glint" (PyTorch), channel by channel.

    python tests/compare_glint.py <check_glint program> <network.pt> <mask.tif> <channel1.tif> <channel2.tif> ...

Every channel is the target once, the others are its context. Needs the glint package on PYTHONPATH."""
import subprocess
import sys
import tempfile
import time
from pathlib import Path

import numpy as np
import tifffile
import torch
import glint.core as G


def main(program, net, mask_file, *files):
    mask, stacks = tifffile.imread(mask_file), {f: tifffile.imread(f) for f in files}
    worst, same = 0.0, True
    t0 = time.time()
    g = G.Glint(stacks, mask, {"path": net}, (200, 65, 65), "cpu")
    py_norm = time.time() - t0
    for f in files:
        others = [o for o in files if o != f]
        t0 = time.time()
        x = torch.stack([g.norm[f], torch.stack([g.norm[o] for o in others]).amax(0) if others else torch.zeros_like(g.norm[f])])
        with torch.no_grad():
            score, _, _ = G._predict(g.model, x, g.near)
            peaks = G._peaks(score, g.near)
        spots, cut, _, _ = G.cut_candidates(G.in_mask(peaks, g.mask), score.shape)
        py = time.time() - t0
        with tempfile.TemporaryDirectory() as d:
            t0 = time.time()
            text = subprocess.run([program, net, mask_file, f, *others, d], capture_output=True, text=True, check=True).stdout.strip()
            c = np.loadtxt(Path(d) / "candidates.txt", ndmin=2)
            c_cut = float((Path(d) / "cut.txt").read_text().split()[0])
            c_score = tifffile.imread(Path(d) / "score.tif")
        c_spots = G.cut_candidates(G.in_mask(c, g.mask), score.shape, c_cut)[0]
        diff = float(np.abs(c_score - score.numpy()).max())
        ok = abs(c_cut - cut) < 1e-6 and set(map(tuple, spots)) == set(map(tuple, c_spots))
        worst, same = max(worst, diff), same and ok
        print(f"{Path(f).name}: {'same' if ok else 'DIFFERENT'} | spots {len(spots)} / {len(c_spots)}, cut {cut:.3f} / {c_cut:.3f}, "
              f"largest score difference {diff:.1e} | python {py:.1f} s (normalise all {py_norm:.1f} s) | C: {text}", flush=True)
    print("ALL SAME" if same else "NOT THE SAME", f"(largest score difference {worst:.1e})")
    return 0 if same else 1


if __name__ == "__main__":
    sys.exit(main(*sys.argv[1:]))
