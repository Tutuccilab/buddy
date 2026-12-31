"""Alignment of the DIC frame (cell masks) to the fluorescence frame (spots): a known shift must be recovered."""
import numpy as np
import pytest
from skimage import io

from buddy.buds.bud_tools import BACKGROUND, BUD
from buddy.paths import ImageFiles
from buddy.segmentation.cleanup import clean_up_masks
from buddy.spots.alignment import align_image, build_distance_map, estimate_alignment_shift, masks_for_shift, score_shift


def make_cells(n=30, size=600, seed=0):
    """random round cells and spots inside them; the spots are moved by (dy, dx) by the caller"""
    rng = np.random.default_rng(seed)
    masks = np.zeros((size, size), np.int64)
    yy, xx = np.ogrid[:size, :size]
    centres = rng.integers(60, size - 60, (n, 2))
    for i, (cy, cx) in enumerate(centres, start=1):
        masks[(yy - cy) ** 2 + (xx - cx) ** 2 < 20 ** 2] = i
    spots = []
    for cy, cx in centres:
        for _ in range(12):                   # spots up to the cell edge: a wrong shift pushes some out of the cell
            a, r = rng.uniform(0, 2 * np.pi), rng.uniform(5, 19)
            spots.append([5, cy + r * np.sin(a), cx + r * np.cos(a)])
    return masks, np.array(spots)


@pytest.mark.parametrize("shift", [(0, 0), (-10, 10), (23, -17), (-60, -45)])
def test_known_shift_is_recovered(shift):
    masks, spots = make_cells()
    dy, dx = shift
    moved = spots.copy(); moved[:, 1] += dy; moved[:, 2] += dx          # spots (fluorescence frame) sit `shift` away from the masks
    mask_shift, spot_shift = estimate_alignment_shift(moved, masks, n_iter=2000, max_shift=100, rng=np.random.default_rng(0))
    # mask_shift is what moves the masks onto the spots; the cost is flat inside a cell, so allow 2 px
    assert abs(mask_shift[0] - dy) <= 2 and abs(mask_shift[1] - dx) <= 2, f"found {mask_shift}, expected {shift}"


def test_distance_map_is_zero_inside_cells_and_capped_outside():
    masks, _ = make_cells(n=5)
    dist = build_distance_map(masks, cutoff=30)
    assert dist[masks > 0].max() == 0
    assert dist.max() <= 30
    assert dist[masks == 0].mean() > 0


def test_score_prefers_the_true_shift():
    masks, spots = make_cells(n=10)
    dist = build_distance_map(masks)
    assert score_shift(spots, dist, 0, 0) > score_shift(spots, dist, 15, 15)
    assert score_shift(spots, dist, 100000, 100000) == -np.inf                 # every spot outside the field


def test_a_shift_may_not_throw_out_the_spots():
    """small field, few cells: a large shift that leaves only a few spots, all in a cell, is not a good alignment"""
    size, rng = 256, np.random.default_rng(3)
    yy, xx = np.ogrid[:size, :size]
    masks, spots = np.zeros((size, size), np.uint16), []
    for i, (cy, cx) in enumerate([(70, 60), (150, 190), (200, 90)], start=1):
        masks[(yy - cy) ** 2 + (xx - cx) ** 2 < 20 ** 2] = i
        a, r = rng.uniform(0, 2 * np.pi, 30), rng.uniform(0, 19, 30)
        spots += [(5, y + 4, x - 6) for y, x in zip(cy + r * np.sin(a), cx + r * np.cos(a))]
    spots = np.array(spots)
    dist = build_distance_map(masks)
    assert score_shift(spots, dist, 190, 0) == -np.inf
    mask_shift, _ = estimate_alignment_shift(spots, masks, rng=np.random.default_rng(0))
    assert abs(mask_shift[0] - 4) <= 3 and abs(mask_shift[1] + 6) <= 3, f"found {mask_shift}"


def test_same_result_every_run():
    masks, spots = make_cells()
    spots[:, 1] += 7; spots[:, 2] -= 3
    a = estimate_alignment_shift(spots, masks, n_iter=1000, rng=np.random.default_rng(0))
    b = estimate_alignment_shift(spots, masks, n_iter=1000, rng=np.random.default_rng(0))
    assert a == b


# ---------------------------------------------------------------------------------------------
# edge cells: dropped from the masks by "remove_edge_cells", but still used to find the shift
# ---------------------------------------------------------------------------------------------
SETTINGS = {"min_cell_area": 20, "expand_px": 0, "remove_edge_cells": True}
SHIFT = (6, -9)


def make_field(folder):
    """cells on a grid, one row cut off by the top edge, one cell without a nucleus; spots of all cells moved by SHIFT"""
    size, rng = 400, np.random.default_rng(1)
    yy, xx = np.ogrid[:size, :size]
    raw, nuclei, spots = np.zeros((size, size), np.uint16), np.zeros((size, size), np.uint16), []
    centres = [(8, x) for x in range(40, 380, 48)] + [(120, 90), (230, 300), (330, 150)]
    for i, (cy, cx) in enumerate(centres, start=1):
        raw[(yy - cy) ** 2 + (xx - cx) ** 2 < 18 ** 2] = i
        nuclei[(yy - cy) ** 2 + (xx - cx) ** 2 < 5 ** 2] = i
        a, r = rng.uniform(0, 2 * np.pi, 60), rng.uniform(0, 17, 60)
        spots += [(5, y, x) for y, x in zip(cy + r * np.sin(a) + SHIFT[0], cx + r * np.cos(a) + SHIFT[1]) if y >= 0]
    raw[380:399, 380:399] = 99                                  # no nucleus: stays out
    files = ImageFiles(folder)
    cells, clean_nuclei, settings, shift_masks = clean_up_masks(raw, nuclei, SETTINGS)
    io.imsave(files.cell_masks_raw, raw, check_contrast=False)
    io.imsave(files.cell_masks, cells, check_contrast=False)
    io.imsave(files.nucleus_masks, clean_nuclei, check_contrast=False)
    return files, np.array(spots), nuclei, settings, shift_masks


@pytest.mark.parametrize("expand_px", [0, 3])
def test_shift_masks_are_the_masks_without_edge_removal(tmp_path, expand_px):
    files, _, nuclei, _, _ = make_field(tmp_path)
    raw = io.imread(files.cell_masks_raw)
    cells, _, settings, shift_masks = clean_up_masks(raw, nuclei, {**SETTINGS, "expand_px": expand_px})
    kept, _, _, none = clean_up_masks(raw, nuclei, {**SETTINGS, "expand_px": expand_px, "remove_edge_cells": False})
    assert none is None and settings["edge_cells_removed"] == 8
    assert np.array_equal(shift_masks, kept)
    assert 99 not in shift_masks and set(np.unique(cells)) == {0, 9, 10, 11}


@pytest.mark.parametrize("folder_of", ["this version", "an older version"])
def test_edge_cells_are_used_for_the_shift_only(tmp_path, folder_of):
    files, spots, nuclei, settings, shift_masks = make_field(tmp_path)
    if folder_of == "this version":
        io.imsave(files.shift_masks, shift_masks, check_contrast=False)
    else:                                                       # only the raw nuclei with the settings in the name
        io.imsave(tmp_path / "DAPI_masks_model=nuclei_chan=[0,0].tif", nuclei, check_contrast=False)
    record, aligned, _ = align_image(files, spots, overwrite_corrected=True, cleanup_settings=settings)
    assert record["shift_masks"] == "pp+edge"
    assert abs(record["mask_shift"][0] - SHIFT[0]) <= 2 and abs(record["mask_shift"][1] - SHIFT[1]) <= 2
    assert set(np.unique(aligned)) == set(np.unique(io.imread(files.corrected_cells))) == {0, 9, 10, 11}


def test_edge_cells_that_cannot_be_recovered(tmp_path):
    files, spots, nuclei, settings, _ = make_field(tmp_path)
    cells = io.imread(files.cell_masks)
    assert masks_for_shift(files, cells, settings)[1] == "pp"                          # no raw nuclei
    nuclei[nuclei == 10] = 0
    io.imsave(tmp_path / "DAPI_masks_model=other.tif", nuclei, check_contrast=False)   # nuclei of another run
    masks, source = masks_for_shift(files, cells, settings)
    assert source == "pp" and masks is cells
    assert masks_for_shift(files, cells, {**settings, "remove_edge_cells": False})[1] == "pp"


@pytest.mark.parametrize("edited", [False, True])
def test_rerun_moves_corrected_cells_and_buds_together(tmp_path, edited):
    files, spots, _, settings, shift_masks = make_field(tmp_path)
    io.imsave(files.shift_masks, shift_masks, check_contrast=False)
    first, _, _ = align_image(files, spots, overwrite_corrected=True)
    # as if the last run had found another shift
    old = {**first, "mask_shift": [first["mask_shift"][0] + 5, first["mask_shift"][1] - 7]}
    cells = np.roll(io.imread(files.corrected_cells), (5, -7), axis=(0, 1))
    io.imsave(files.aligned_cell_masks, cells, check_contrast=False)
    if edited:
        cells[cells == 11] = 0                                  # a cell deleted by hand stays deleted
    io.imsave(files.corrected_cells, cells, check_contrast=False)
    io.imsave(files.corrected_buds, np.where(cells == 10, BUD, BACKGROUND).astype(np.uint8), check_contrast=False)
    new, aligned, _ = align_image(files, spots, previous=old, overwrite_corrected=True)
    assert new["mask_shift"] == first["mask_shift"]
    want = np.where(aligned == 11, 0, aligned) if edited else aligned
    for _ in range(2):                                          # and a further run leaves them where they are
        assert np.array_equal(io.imread(files.corrected_cells), want)
        assert np.array_equal(io.imread(files.corrected_buds), np.where(aligned == 10, BUD, BACKGROUND))
        align_image(files, spots, previous=new, overwrite_corrected=True)


def test_without_spots_the_earlier_shift_stays(tmp_path):
    files, spots, _, settings, shift_masks = make_field(tmp_path)
    io.imsave(files.shift_masks, shift_masks, check_contrast=False)
    none = np.zeros((0, 3))
    record, aligned, _ = align_image(files, none, overwrite_corrected=True)                # nothing to align with: not moved
    assert record["mask_shift"] == [0, 0] and record["n_spots"] == 0
    assert np.array_equal(aligned, io.imread(files.cell_masks)) and np.array_equal(aligned, io.imread(files.corrected_cells))
    found, aligned, _ = align_image(files, spots, previous=record, overwrite_corrected=True)
    again, _, _ = align_image(files, none, previous=found, overwrite_corrected=True)
    assert found["mask_shift"] != [0, 0] and again["mask_shift"] == found["mask_shift"]
    assert np.array_equal(aligned, io.imread(files.corrected_cells))
