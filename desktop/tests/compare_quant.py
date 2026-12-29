"""
Compare the C port of the counting step (desktop/src/quant.c, run by desktop/tests/check_quant) with buddy's Python.

    python -I desktop/tests/compare_quant.py CHECK_QUANT_BINARY FOLDER [FOLDER ...]

Every FOLDER is a prepared image folder with config.json and img.json in it (channel stacks, corrected/ masks,
*_spots.npy, *_dense_regions.npy). The folder is copied to compared/FOLDER.py and compared/FOLDER.c next to it; Python's count_spots, flag_cells and
assign_cell_cycle run on the first copy, check_quant on the second, and then every .csv must be the same byte for byte
(also which files exist) and the "cell_flags" / "cell_cycle" results must be equal. Stale cell_flags.csv / cell_cycle.csv
in FOLDER are kept in both copies, so that deleting them is compared too.

    python -I desktop/tests/compare_quant.py --python-only FOLDER    only run Python in place (makes a reference)
"""
import json
import logging
import os
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
# The last digit of the shape columns depends on the order in which OpenBLAS (inside NumPy) adds numbers, and that
# depends on the processor it finds. quant.c follows the "Haswell" order (PCs since 2013 without AVX-512, AMD Zen), so
# Python is told to use that one here whatever this machine is. Set OPENBLAS_CORETYPE yourself to see another order.
os.environ.setdefault("OPENBLAS_CORETYPE", "Haswell")
# For a cell whose bounding box has more than 65536 pixels (256 x 256) OpenBLAS splits the work over the processor cores,
# and the last digits then also depend on the number of cores. quant.c gives the result of one core.
os.environ.setdefault("OPENBLAS_NUM_THREADS", "1")
# On processors with AVX-512, NumPy (Linux) computes x ** 2 with its own vector routine, which is often one last bit away
# from the pow() of the C library that every other PC (and quant.c) uses: switched off here for the same reason.
try:
    if " avx512f" in open("/proc/cpuinfo").read():
        os.environ.setdefault("NPY_DISABLE_CPU_FEATURES", "AVX512F AVX512CD AVX512_SKX AVX512_CLX AVX512_CNL AVX512_ICL")
except OSError:
    pass


def run_python(folder):
    """count_spots + flag_cells + assign_cell_cycle of buddy/pipeline.py on one folder; returns what the C side needs."""
    from buddy import pipeline
    from buddy.experiment import Experiment
    logging.disable(logging.WARNING)
    folder = Path(folder)
    cfg = json.load(open(folder / "config.json", encoding="utf-8"))
    cfg["inputdir"], cfg["outputdir"] = str(folder.parent), str(folder.parent)
    cfg_file = folder / "config.used.json"
    json.dump(cfg, open(cfg_file, "w", encoding="utf-8"), indent=1)
    exp = Experiment.from_cfg_file(cfg_file)
    error, results = None, {}
    try:
        image = pipeline._load_for_counting(folder / "img.json", exp)
        results = image.results
        results.pop("cell_flags", None)
        results.pop("cell_cycle", None)
        pipeline.count_spots(image)
        pipeline.flag_cells(image)
        pipeline.assign_cell_cycle(image)
    except Exception as e:                                      # noqa: BLE001 - reported, the C side must fail too
        error = f"{type(e).__name__}: {e}"
    settings = {"channels": list(exp.channels), "bud_classification": exp.bud_classification, "cell_flags": exp.cell_flags,
                "cell_cycle": exp.cell_cycle, "parameters": {"scale": exp.parameters["scale"]}}
    results = {"cell_flags": results.get("cell_flags"), "cell_cycle": results.get("cell_cycle")}
    return settings, results, error


def compare(binary, folder):
    folder = Path(folder)
    work = folder.parent / "compared"                           # next to the folders, so that a * pattern does not find the copies
    py, c = work / (folder.name + ".py"), work / (folder.name + ".c")
    work.mkdir(exist_ok=True)
    for copy in (py, c):
        shutil.rmtree(copy, ignore_errors=True)
        shutil.copytree(folder, copy, symlinks=True)
    settings, results, error = run_python(py)
    json.dump(settings, open(c / "quant_config.json", "w", encoding="utf-8"), indent=1)
    run = subprocess.run([binary, str(c), str(c / "quant_config.json"), str(c / "quant_results.json")],
                         capture_output=True, text=True)
    problems = []
    if error is not None:
        if run.returncode == 0:
            problems.append(f"Python failed ({error}) but the C port did not")
        print(f"{folder.name}: Python failed ({error}); C says: {run.stderr.strip()[-200:]}")
        return problems
    if run.returncode != 0:
        return [f"check_quant failed: {run.stderr.strip()[-400:]}"]
    names = sorted({p.name for p in py.glob("*.csv")} | {p.name for p in c.glob("*.csv")})
    for name in names:
        a, b = py / name, c / name
        if not a.is_file() or not b.is_file():
            problems.append(f"{name}: only in {'Python' if a.is_file() else 'C'}")
            continue
        ta, tb = a.read_bytes(), b.read_bytes()
        if ta == tb:
            continue
        la, lb = ta.split(b"\n"), tb.split(b"\n")
        head = la[0].decode().split(",")
        shown = 0
        problems.append(f"{name}: differs ({len(la)} / {len(lb)} lines)")
        for i, (x, y) in enumerate(zip(la, lb)):
            if x != y and shown < 4:
                fx, fy = x.decode(errors="replace").split(","), y.decode(errors="replace").split(",")
                cols = [f"{head[k] if k < len(head) else k}: {p} / {q}" for k, (p, q) in enumerate(zip(fx, fy)) if p != q]
                problems.append(f"    line {i + 1}: " + "; ".join(cols[:4]) + (f" (+{len(cols) - 4})" if len(cols) > 4 else ""))
                shown += 1
        problems.append(f"    {sum(x != y for x, y in zip(la, lb))} lines differ")
    got = json.load(open(c / "quant_results.json", encoding="utf-8"))
    for key in ("cell_flags", "cell_cycle"):
        if json.dumps(got.get(key)) != json.dumps(results[key]):          # same values, same order, 8 vs 8.0 too
            problems.append(f"results[{key}]: Python {json.dumps(results[key])} / C {json.dumps(got.get(key))}")
    print(f"{folder.name}: {len(names)} csv files ({', '.join(names)}) " + ("identical" if not problems else "DIFFERENT"))
    return problems


def main():
    args = sys.argv[1:]
    if args and args[0] == "--python-only":
        _, results, error = run_python(args[1])
        print(json.dumps(results), error or "")
        return 0
    binary, bad = args[0], 0
    for folder in args[1:]:
        problems = compare(binary, folder)
        for p in problems:
            print("   ", p)
        bad += bool(problems)
    print("all the same" if not bad else f"{bad} folder(s) differ")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
