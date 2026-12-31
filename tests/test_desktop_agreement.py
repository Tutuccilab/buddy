"""
Python buddy and the buddy desktop app (desktop/, a separate program in C) must give the same results. Every test runs
the same step with both programs on the test field and compares everything they write: spots, dense regions, masks,
images, tables and the shift between spots and masks.

When you change the analysis in one program, these tests fail until the other one does the same.

    desktop/build.sh linux                                  # makes the program (Windows: desktop/buddy.exe)
    pytest tests/test_desktop_agreement.py                  # both programs, about a minute
    pytest tests/test_desktop_agreement.py -m slow          # also Omnipose and the bud model

The program is desktop/buddy(.exe), or the one in the environment variable BUDDY_DESKTOP. Without it the tests are
skipped - or fail, when BUDDY_REQUIRE_DESKTOP is set (GitHub workflow).
"""
import json
import os
import shutil
import subprocess
from pathlib import Path

import numpy as np
import pandas as pd
import pytest
import tifffile

STEM = "field_A"
CHANNELS = ("ASH1CLB2", "SRL1", "SUN4", "DAPI")
SAVED_MASKS = ("DIC_masks.tif", "DIC_masks_pp.tif", "DAPI_masks.tif")
CORRECTED = ("DIC_corrected_masks.tif", "DAPI_corrected_masks.tif", "bud_corrected_masks.tif")


@pytest.fixture(scope="session")
def desktop_program():
    here = Path(__file__).resolve().parents[1] / "desktop"
    candidates = [os.environ.get("BUDDY_DESKTOP"), here / ("buddy.exe" if os.name == "nt" else "buddy")]
    for path in candidates:
        if path and Path(path).is_file():
            return str(Path(path).resolve())
    message = "the desktop program is not built (desktop/build.sh, or set BUDDY_DESKTOP to the program)"
    if os.environ.get("BUDDY_REQUIRE_DESKTOP"):
        pytest.fail(message)
    pytest.skip(message)


def _make_input(field_a, root, bud_model):
    """The test field as input of step 1: one ImageJ stack with the channels, the DIC image next to it, and a config."""
    (root / "input").mkdir(parents=True)
    cfg = json.loads((field_a / "config.json").read_text(encoding="utf-8"))
    stack = np.stack([tifffile.imread(field_a / f"{ch}.tif") for ch in CHANNELS], axis=1)
    names = [cfg["channels"][ch]["filter"] for ch in CHANNELS]
    tifffile.imwrite(root / "input" / f"{STEM}.tif", stack, imagej=True,
                     metadata={"axes": "ZCYX", "Labels": names * len(stack)})
    shutil.copy(field_a / "DIC.tif", root / "input" / f"{STEM}_DIC.tif")
    cfg.update(inputdir=str(root / "input"), outputdir=str(root / "output"), if_already_processed="overwrite")
    cfg["bud_classification"]["enabled"] = bud_model
    (root / "config.json").write_text(json.dumps(cfg, indent=1), encoding="utf-8")


class _Desktop:
    def __init__(self, root, program):
        self.root, self.program = root, program

    def run(self, step):
        done = subprocess.run([self.program, "--run", str(self.root / "config.json"), "--step", step, "--overwrite",
                               "--log", str(self.root / "log.txt")], capture_output=True, text=True, timeout=1800,
                              encoding="utf-8", errors="replace")
        log = self.root / "log.txt"
        text = log.read_text(encoding="utf-8", errors="replace") if log.is_file() else done.stderr
        assert done.returncode == 0, f"desktop app, step {step}: exit code {done.returncode}\n{text[-3000:]}"


class _Python:
    def __init__(self, root):
        from buddy.experiment import Experiment
        self.exp = Experiment.from_cfg_file(root / "config.json")
        self.exp.use_gpu = False
        self.exp.parameters.update(use_gpu=False, gpu_spot_detection=False)
        self.json_file = root / "output" / STEM / "img.json"

    def run(self, step):
        from buddy import pipeline
        if step == "read":
            self.exp.create_image_list()
            for item in self.exp.images.values():
                pipeline.read_image(item, self.exp)
        elif step == "segment":
            self.exp.init_omnipose(use_GPU=False)
            pipeline.segment_image(self.json_file, self.exp)
        elif step == "spots":
            if self.exp.bud_classification["enabled"]:
                self.exp.init_bud_model()
            pipeline.spots_image(self.json_file, self.exp)
            pipeline.buds_and_counts(self.json_file, self.exp)
        else:
            pipeline.reassign_image(self.json_file, self.exp)


def _both(field_a, tmp_path, program, bud_model=False):
    for name in ("python", "desktop"):
        _make_input(field_a, tmp_path / name, bud_model)
    folders = [tmp_path / name / "output" / STEM for name in ("python", "desktop")]
    return (_Python(tmp_path / "python"), _Desktop(tmp_path / "desktop", program)), folders


def _copy_to(folders, field, names):
    for folder in folders:
        folder.mkdir(parents=True, exist_ok=True)
        for name in names:
            shutil.copy(field / name, folder / name)


def _rows(a):
    return a[np.lexsort(a.T[::-1])] if len(a) else a


def _assert_same_table(name, a, b):
    # the bud model's scores differ in the 6th digit between two implementations of a network
    atol = 1e-4 if name.startswith("bud_") else 1e-6
    assert list(a.columns) == list(b.columns), f"{name}: other columns"
    assert len(a) == len(b), f"{name}: Python {len(a)} rows, desktop app {len(b)}"
    for column in a.columns:
        if pd.api.types.is_numeric_dtype(a[column]) and pd.api.types.is_numeric_dtype(b[column]):
            same = np.isclose(a[column].astype(float), b[column].astype(float), rtol=1e-6, atol=atol, equal_nan=True)
        else:
            same = (a[column].fillna("") == b[column].fillna("")).to_numpy()
        assert same.all(), (f"{name}, column {column}: Python {a[column][~same].tolist()[:5]}, "
                            f"desktop app {b[column][~same].tolist()[:5]}")


def assert_same_results(python, desktop):
    """Every image, spot list and table of the two image folders is there in both and the same."""
    def files(folder):
        return {p.relative_to(folder).as_posix() for p in folder.rglob("*") if p.suffix in (".tif", ".npy", ".csv")}
    assert files(python) == files(desktop), f"files of one program only: {sorted(files(python) ^ files(desktop))}"
    assert files(python), "nothing was written"
    for name in sorted(files(python)):
        if name.endswith(".csv"):
            _assert_same_table(name, pd.read_csv(python / name), pd.read_csv(desktop / name))
            continue
        load = np.load if name.endswith(".npy") else tifffile.imread
        a, b = load(python / name), load(desktop / name)
        assert a.shape == b.shape, f"{name}: Python {a.shape}, desktop app {b.shape}"
        if name.endswith(".npy"):
            a, b = _rows(a), _rows(b)                                              # the order of spots means nothing
        assert np.allclose(a, b, rtol=0, atol=1e-6), f"{name}: {int((a != b).sum())} of {a.size} values differ"
    a, b = (json.loads((f / "img.json").read_text(encoding="utf-8")).get("results", {}).get("alignment") or {}
            for f in (python, desktop))
    for key in ("mask_shift", "shift_masks"):
        assert a.get(key) == b.get(key), f"alignment, {key}: Python {a.get(key)}, desktop app {b.get(key)}"


def test_same_results_from_the_same_masks(field_a, tmp_path, desktop_program):
    """steps 1 (read), 3 (spots, alignment, counts) and 5 (counts after correction), with the saved Omnipose masks"""
    programs, folders = _both(field_a, tmp_path, desktop_program)
    for program in programs:
        program.run("read")
    assert_same_results(*folders)
    _copy_to(folders, field_a, SAVED_MASKS)
    for program in programs:
        program.run("spots")
    assert len(np.load(folders[0] / "SRL1_spots.npy")) > 100                       # there was something to compare
    assert_same_results(*folders)
    _copy_to([f / "corrected" for f in folders], field_a / "manual", CORRECTED)
    for program in programs:
        program.run("reassign")
    assert_same_results(*folders)


def _set_threshold(program_root, threshold):
    config = program_root / "config.json"
    cfg = json.loads(config.read_text(encoding="utf-8"))
    for channel in cfg["channels"].values():
        if channel["threshold"] is not None:
            channel["threshold"] = threshold
    config.write_text(json.dumps(cfg, indent=1), encoding="utf-8")


def test_same_results_without_any_spot(field_a, tmp_path, desktop_program):
    """an image without a spot in any channel, such as a control without probes: all its cells are counted, with 0 RNAs"""
    _, folders = _both(field_a, tmp_path, desktop_program)
    for name in ("python", "desktop"):
        _set_threshold(tmp_path / name, 100000)
    programs = _Python(tmp_path / "python"), _Desktop(tmp_path / "desktop", desktop_program)
    for program in programs:
        program.run("read")
    _copy_to(folders, field_a, SAVED_MASKS)
    for program in programs:
        program.run("spots")
    assert_same_results(*folders)
    cells = np.unique(tifffile.imread(field_a / "DIC_masks_pp.tif"))
    for channel in ("ASH1CLB2", "SRL1", "SUN4"):
        assert len(np.load(folders[0] / f"{channel}_spots.npy")) == 0
        assert len(pd.read_csv(folders[0] / f"{channel}.csv")) == len(cells[cells > 0])


@pytest.mark.slow
def test_same_results_from_scratch(field_a, tmp_path, desktop_program):
    """steps 1 to 3 as a user runs them: also the Omnipose masks and the buds of the bud model"""
    programs, folders = _both(field_a, tmp_path, desktop_program, bud_model=True)
    for step in ("read", "segment", "spots"):
        for program in programs:
            program.run(step)
        assert_same_results(*folders)
    assert len(pd.read_csv(folders[0] / "bud_pairs.csv")) > 0
