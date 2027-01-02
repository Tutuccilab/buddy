"""
compare_reading.py - step 1 of the desktop program (desktop/src/reading.c) against Python buddy.

    python -I desktop/tests/compare_reading.py <check_reading program> [writers] [tiff] [vsi]

  writers  the two TIFF writers against tifffile / skimage.io.imsave: arrays of several types and sizes
  tiff     TIFF stacks as input: test files are made with tifffile, then pipeline.read_image (Python) and
           `check_reading step` (C) run on each; the image folders and the error messages are compared
  vsi      the real .vsi: C reads and writes it; the pixels are compared with the md5 values of Bio-Formats
           (vsi_reference.json) and the files with what readers.save_channel_stacks writes for the same arrays

Everything is written under WORK (/tmp/reading_work); the data folders are only read.
"""
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time
import warnings
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
warnings.filterwarnings("ignore")
import numpy as np
import tifffile

WORK = Path(os.environ.get("READING_WORK", "/tmp/reading_work"))
FIELD_A = Path(os.environ.get("READING_FIELD_A", "/tmp/data/fa/field_A"))
VSI_DIR = Path(os.environ.get("READING_VSI", "/tmp/data/vsi/vsi"))
PROGRAM = None
failures = []


def check(ok, text):
    print(("  ok    " if ok else "  FAIL  ") + text)
    if not ok:
        failures.append(text)
    return ok


def run_c(*args):
    """stdout of check_reading, its log, seconds"""
    tic = time.time()
    p = subprocess.run([str(PROGRAM), *[str(a) for a in args]], capture_output=True, text=True)
    return p.stdout.strip(), p.stderr, time.time() - tic


# ---------------------------------------------------------------------------------------------- TIFF layout
def directories(path):
    """every directory of a TIFF: (offset, [(code, type, count, where, values)], next)"""
    d = open(path, "rb").read()
    big = struct.unpack("<H", d[2:4])[0] == 43
    ifd = struct.unpack("<Q", d[8:16])[0] if big else struct.unpack("<I", d[4:8])[0]
    size = {1: 1, 2: 1, 3: 2, 4: 4, 5: 8, 16: 8}
    fmt = {1: "B", 2: "c", 3: "H", 4: "I", 5: "II", 16: "Q"}
    pages = []
    while ifd:
        cnt = struct.unpack("<Q" if big else "<H", d[ifd:ifd + (8 if big else 2)])[0]
        p, es, room = ifd + (8 if big else 2), 20 if big else 12, 8 if big else 4
        tags = []
        for i in range(cnt):
            e = d[p + i * es:p + (i + 1) * es]
            code, typ = struct.unpack("<HH", e[:4])
            count = struct.unpack("<Q" if big else "<I", e[4:4 + room])[0]
            raw = e[4 + room:]
            n = size[typ] * count
            if n <= room:
                where, data = None, raw[:n]
            else:
                where = struct.unpack("<Q" if big else "<I", raw)[0]
                data = d[where:where + n]
            val = data if typ == 2 else struct.unpack("<" + fmt[typ][0] * (count * len(fmt[typ])), data)
            tags.append((code, typ, count, where, val))
        nxt = struct.unpack("<Q" if big else "<I", d[p + cnt * es:p + cnt * es + room])[0]
        pages.append((ifd, tags, nxt))
        ifd = nxt
    return big, pages


def layout_differences(py_file, c_file):
    """what differs between two TIFFs in how they are built (not in the pixel bytes)"""
    (big_a, a), (big_b, b) = directories(py_file), directories(c_file)
    out = []
    if big_a != big_b:
        out.append(f"BigTIFF {big_a} / {big_b}")
    if len(a) != len(b):
        return out + [f"{len(a)} / {len(b)} directories"]
    for i, ((at_a, ta, _), (at_b, tb, _)) in enumerate(zip(a, b)):
        if [(t[0], t[1]) for t in ta] != [(t[0], t[1]) for t in tb]:
            out.append(f"page {i}: tags {[(t[0], t[1]) for t in ta]} / {[(t[0], t[1]) for t in tb]}")
            continue
        for (code, typ, n_a, w_a, v_a), (_, _, n_b, w_b, v_b) in zip(ta, tb):
            if code == 270:
                continue                                   # compared as text
            if n_a != n_b:
                out.append(f"page {i} tag {code}: count {n_a} / {n_b}")
            elif code not in (273, 279) and v_a != v_b:
                out.append(f"page {i} tag {code}: {v_a} / {v_b}")
            if (w_a is None) != (w_b is None):
                out.append(f"page {i} tag {code}: value inside the entry in one file only")
        for tags, name in ((ta, "Python"), (tb, "C")):
            off = next(t[4] for t in tags if t[0] == 273)
            cnt = next(t[4] for t in tags if t[0] == 279)
            if off[0] % 16 or any(off[k + 1] != off[k] + cnt[k] for k in range(len(off) - 1)):
                out.append(f"page {i}: strips of {name} not at a multiple of 16 or not one after the other")
    return out


def same_image(py_file, c_file, label, identical=False):
    """pixels, type, shape and axes as tifffile sees them, and the layout; identical: the same bytes are expected"""
    with tifffile.TiffFile(py_file) as ta, tifffile.TiffFile(c_file) as tb:
        sa, sb = ta.series[0], tb.series[0]
        pa, pb = ta.pages[0], tb.pages[0]
        seen = (sa.axes, sa.shape, str(sa.dtype), ta.is_ome, ta.is_shaped, ta.is_bigtiff, int(pa.compression), pa.rowsperstrip, len(pa.dataoffsets), pa.software)
        seen_c = (sb.axes, sb.shape, str(sb.dtype), tb.is_ome, tb.is_shaped, tb.is_bigtiff, int(pb.compression), pb.rowsperstrip, len(pb.dataoffsets), pb.software)
        pixels = np.array_equal(sa.asarray(), sb.asarray())
        xml_a, xml_b = ta.ome_metadata, tb.ome_metadata
    ok = check(seen == seen_c and pixels, f"{label}: axes {seen[0]} shape {seen[1]} {seen[2]}, compression {seen[6]}, {seen[8]} strip(s) of {seen[7]} rows"
               + ("" if seen == seen_c else f"  C: {seen_c}") + ("" if pixels else "  PIXELS DIFFER"))
    if identical:
        same = Path(py_file).read_bytes() == Path(c_file).read_bytes()
        check(same, f"{label}: the same file byte for byte")
        return ok and same
    diff = layout_differences(py_file, c_file)
    check(not diff, f"{label}: same directories (tags, types, counts, values, strips)" + ("" if not diff else ": " + "; ".join(diff[:4])))
    if xml_a or xml_b:
        def plain(x):
            x = re.sub(r'UUID="[^"]*"', 'UUID=""', x or "")
            return re.sub(r'Creator="[^"]*"', 'Creator=""', x)
        check(plain(xml_a) == plain(xml_b), f"{label}: same OME-XML but for UUID and Creator")
    return ok and not diff


# ---------------------------------------------------------------------------------------------- 1. the writers
def writers():
    from skimage import io
    from buddy.reading import readers
    print("== the TIFF writers against tifffile ==")
    folder = WORK / "writers"
    shutil.rmtree(folder, ignore_errors=True)
    (folder / "py").mkdir(parents=True); (folder / "c").mkdir()
    rng = np.random.default_rng(1)
    real = tifffile.imread(FIELD_A / "DAPI.tif")
    arrays = {
        "u16_41x512x512": real,
        "u16_3strips": real[:6, :500, :300].repeat(2, axis=1),          # 1000 rows of 600 bytes: strips of 436 rows
        "u8_odd": rng.integers(0, 255, (5, 7, 13), dtype=np.uint8),
        "i16": (real[:3, :60, :90].astype(np.int32) - 3000).astype(np.int16),
        "f32": real[:4, :64, :80].astype(np.float32) * 0.37,
        "f64": real[:2, :33, :31].astype(np.float64) / 7,
        "u32": real[:2, :33, :31].astype(np.uint32) * 70000,
        "one_plane": real[:1, :100, :120],
        "name_with_&<>": real[:2, :20, :30],
        # for the compressor: nothing to gain, everything to gain, both in one strip, strips larger than a block
        "noise_u16": rng.integers(0, 65536, (2, 300, 500), dtype=np.uint16),
        "zeros": np.zeros((2, 300, 500), np.uint16),
        "masks": np.kron(rng.integers(0, 40, (2, 30, 50)), np.ones((1, 16, 16))).astype(np.int32),
        "half_noise": np.concatenate([rng.integers(0, 4000, (2, 200, 600), dtype=np.uint16), np.full((2, 200, 600), 65535, np.uint16)], axis=2),
        "wide": np.concatenate([real[:2, :5].reshape(2, 5, -1).repeat(300, axis=2)[:, :, :140000], rng.integers(0, 300, (2, 5, 30000), dtype=np.uint16)], axis=2),
    }
    for name, a in arrays.items():
        stem = re.sub(r"\W", "_", name)
        source = folder / f"{stem}_in.tif"
        tifffile.imwrite(source, a, photometric="minisblack")
        # the stack: readers.save_channel_stacks (it also writes the projection and a DIC image)
        channel = name if "&" in name else stem
        py = folder / "py" / stem
        py.mkdir()
        readers.save_channel_stacks(py, {channel: a}, a[0])
        c = folder / "c" / stem
        c.mkdir()
        run_c("ome", source, c / f"{channel}.tif", channel)
        run_c("save_projection", source, c / f"{channel}.tif")
        run_c("plain", source, c / "DIC.tif", "2d")
        same_image(py / f"{channel}.tif", c / f"{channel}.tif", f"{name} stack")
        same_image(py / "projections" / f"{channel}_max.tif", c / "projections" / f"{channel}_max.tif", f"{name} projection", identical=True)
        same_image(py / "DIC.tif", c / "DIC.tif", f"{name} 2D image", identical=True)
        if a.shape[0] not in (3, 4):                                     # (imsave writes 3 or 4 planes as a colour image)
            io.imsave(py / "plain_stack.tif", a, check_contrast=False)
            run_c("plain", source, c / "plain_stack.tif")
            same_image(py / "plain_stack.tif", c / "plain_stack.tif", f"{name} plain 3D stack", identical=True)
        sizes = (py / f"{channel}.tif").stat().st_size, (c / f"{channel}.tif").stat().st_size
        print(f"        {name}: OME-TIFF {sizes[0]} bytes (Python) / {sizes[1]} bytes (C), {100 * sizes[1] / sizes[0] - 100:+.1f} %")
        # the C program reads Python's file and Python reads C's: same pixels
        out, _, _ = run_c("md5", py / f"{channel}.tif")
        check(out.split()[-1] == hashlib.md5(np.ascontiguousarray(a).tobytes()).hexdigest(), f"{name}: C reads Python's stack ({out})")


# ---------------------------------------------------------------------------------------------- 2. TIFF stacks as input
CHANNELS = {"ASH1CLB2": {"filter": "CY5", "mrna": "ASH1CLB2", "threshold": 50, "colormap": "magenta"},
            "SRL1": {"filter": "CY3.5 NAR", "mrna": "SRL1", "threshold": 50, "colormap": "gold"},
            "SUN4": {"filter": "CY3", "mrna": "SUN4", "threshold": 50, "colormap": "lime"},
            "DAPI": {"filter": "DAPI", "mrna": "DAPI", "threshold": None, "colormap": "blue"}}
FILTERS = ["CY5", "CY3.5 NAR", "CY3", "DAPI"]


def with_index(indices):
    return {k: dict(v, tiff_channel=i) for (k, v), i in zip(CHANNELS.items(), indices)}


def tiff_cases(folder):
    """name -> dict(file, dic, channels, tiff_input); the files are written here"""
    stacks = np.stack([tifffile.imread(FIELD_A / f"{c}.tif")[15:25, 100:260, 200:440] for c in CHANNELS])     # C Z Y X
    dic = tifffile.imread(FIELD_A / "DIC.tif")[100:260, 200:440]
    dic_stack = np.stack([np.roll(dic, z, axis=0) for z in range(10)])                                          # a "DIC channel": every plane differs
    five = np.concatenate([stacks, dic_stack[None]])                                                            # C Z Y X with DIC as channel 4
    zcyx, zcyx5 = stacks.transpose(1, 0, 2, 3), five.transpose(1, 0, 2, 3)
    cases = {}

    def case(name, write, dic_file=True, channels=CHANNELS, expect_error=False, file=None, **tiff_input):
        d = folder / name
        d.mkdir(parents=True)
        file = file or "img_01.tif"
        write(d / file)
        if dic_file:
            tifffile.imwrite(d / "img_DIC_01.tif", dic)
        cases[name] = dict(dir=d, file=file, dic="img_DIC_01.tif" if dic_file else None, channels=channels, tiff_input=tiff_input, expect_error=expect_error)

    ome = dict(ome=True, photometric="minisblack")
    case("ome_zcyx", lambda p: tifffile.imwrite(p, zcyx, metadata={"axes": "ZCYX", "Channel": {"Name": FILTERS}}, **ome), file="img_01.ome.tif")
    case("ome_zcyx_zlib", lambda p: tifffile.imwrite(p, zcyx, compression="zlib", metadata={"axes": "ZCYX", "Channel": {"Name": FILTERS}}, **ome))
    case("ome_zcyx_lzw_tiles", lambda p: tifffile.imwrite(p, zcyx, compression="lzw", tile=(64, 64), metadata={"axes": "ZCYX", "Channel": {"Name": FILTERS}}, **ome))
    case("ome_czyx_dic_channel", lambda p: tifffile.imwrite(p, five[[3, 4, 2, 0, 1]], metadata={"axes": "CZYX", "Channel": {"Name": ["DAPI", " dic ", "SUN4", "CY5", "SRL1"]}}, **ome), dic_file=False)
    case("ome_dic_other_name", lambda p: tifffile.imwrite(p, zcyx5, metadata={"axes": "ZCYX", "Channel": {"Name": FILTERS + ["Brightfield"]}}, **ome), dic_file=False, dic_channel="brightfield")
    case("ome_dic_file_wins", lambda p: tifffile.imwrite(p, zcyx5, metadata={"axes": "ZCYX", "Channel": {"Name": FILTERS + ["DIC"]}}, **ome))
    case("ome_extra_channels", lambda p: tifffile.imwrite(p, zcyx5[:, [4, 0, 1, 2, 3, 0]], metadata={"axes": "ZCYX", "Channel": {"Name": ["GFP"] + FILTERS + ["TL"]}}, **ome))
    case("ome_t1", lambda p: tifffile.imwrite(p, zcyx[None], metadata={"axes": "TZCYX", "Channel": {"Name": FILTERS}}, **ome))
    case("ome_t2", lambda p: tifffile.imwrite(p, np.stack([zcyx[:3], zcyx[3:6]]), metadata={"axes": "TZCYX", "Channel": {"Name": FILTERS}}, **ome), expect_error=True)
    case("ome_cyx_one_plane", lambda p: tifffile.imwrite(p, five[:, 4], metadata={"axes": "CYX", "Channel": {"Name": FILTERS + ["DIC"]}}, **ome), dic_file=False)
    case("ome_zyx_one_channel", lambda p: tifffile.imwrite(p, stacks[3], metadata={"axes": "ZYX", "Channel": {"Name": ["DAPI"]}}, **ome), channels={"DAPI": CHANNELS["DAPI"]})
    case("ome_uint8", lambda p: tifffile.imwrite(p, (zcyx >> 6).astype(np.uint8), metadata={"axes": "ZCYX", "Channel": {"Name": FILTERS}}, **ome))
    case("ome_float32", lambda p: tifffile.imwrite(p, zcyx5.astype(np.float32) / 3, metadata={"axes": "ZCYX", "Channel": {"Name": FILTERS + ["DIC"]}}, **ome), dic_file=False)
    case("ome_names_by_key_and_mrna", lambda p: tifffile.imwrite(p, zcyx, metadata={"axes": "ZCYX", "Channel": {"Name": ["far red", "SRL1", " CY3 ", "nuclei"]}}, **ome),
         channels={"ASH1CLB2": dict(CHANNELS["ASH1CLB2"], filter="far red"), "probe2": dict(CHANNELS["SRL1"], filter="x"), "SUN4": CHANNELS["SUN4"],
                   "DAPI": dict(CHANNELS["DAPI"], filter="nuclei")})
    case("ome_wrong_name", lambda p: tifffile.imwrite(p, zcyx, metadata={"axes": "ZCYX", "Channel": {"Name": ["CY5", "Cy3.5", "CY3", "DAPI"]}}, **ome), expect_error=True)
    case("ome_no_names", lambda p: tifffile.imwrite(p, zcyx, metadata={"axes": "ZCYX"}, **ome), expect_error=True)
    case("ome_no_names_index", lambda p: tifffile.imwrite(p, zcyx5, metadata={"axes": "ZCYX"}, **ome), dic_file=False, channels=with_index([3, 2, 1, 0]), dic_channel="4")
    case("ome_index_out_of_range", lambda p: tifffile.imwrite(p, zcyx, metadata={"axes": "ZCYX"}, **ome), channels=with_index([0, 1, 2, 4]), expect_error=True)
    case("ome_index_overrides_names", lambda p: tifffile.imwrite(p, zcyx, metadata={"axes": "ZCYX", "Channel": {"Name": FILTERS}}, **ome),
         channels=dict(CHANNELS, ASH1CLB2=dict(CHANNELS["ASH1CLB2"], tiff_channel=2)))
    labels = [f for _ in range(10) for f in FILTERS]
    case("imagej_labels", lambda p: tifffile.imwrite(p, zcyx, imagej=True, metadata={"axes": "ZCYX", "Labels": labels}))
    case("imagej_big_endian", lambda p: tifffile.imwrite(p, zcyx5, imagej=True, byteorder=">", metadata={"axes": "ZCYX", "Labels": [f for _ in range(10) for f in FILTERS + ["DIC"]]}), dic_file=False)
    case("imagej_no_labels", lambda p: tifffile.imwrite(p, zcyx, imagej=True, metadata={"axes": "ZCYX"}), expect_error=True)
    case("imagej_no_labels_index", lambda p: tifffile.imwrite(p, zcyx, imagej=True, metadata={"axes": "ZCYX"}), channels=with_index([0, 1, 2, 3]))
    case("imagej_czyx_as_tzcyx", lambda p: tifffile.imwrite(p, zcyx[None], imagej=True, metadata={"axes": "TZCYX", "Labels": labels}))
    case("shaped_czyx_tiff_axes", lambda p: tifffile.imwrite(p, five[:, :, :, :], photometric="minisblack"), dic_file=False, channels=with_index([0, 1, 2, 3]), tiff_axes="CZYX", dic_channel=4)
    case("shaped_lower_case_axes", lambda p: tifffile.imwrite(p, zcyx5, photometric="minisblack"), dic_file=False, channels=with_index([0, 1, 2, 3]), tiff_axes="zcyx", dic_channel="4")
    case("shaped_no_tiff_axes", lambda p: tifffile.imwrite(p, five, photometric="minisblack"), channels=with_index([0, 1, 2, 3]), expect_error=True)
    case("shaped_with_axes", lambda p: tifffile.imwrite(p, zcyx5, photometric="minisblack", metadata={"axes": "ZCYX"}), channels=with_index([0, 1, 2, 3]))
    case("shaped_size_1_axis", lambda p: tifffile.imwrite(p, five[:, None], photometric="minisblack"), channels=with_index([0, 1, 2, 3]), tiff_axes="CQZYX")
    case("shaped_wrong_tiff_axes", lambda p: tifffile.imwrite(p, five, photometric="minisblack"), channels=with_index([0, 1, 2, 3]), tiff_axes="CTYX", expect_error=True)
    case("pages_czyx_tiff_axes", lambda p: tifffile.imwrite(p, five, photometric="minisblack", metadata=None), channels=with_index([0, 1, 2, 3]), tiff_axes="CZYX", expect_error=True)
    case("pages_zyx_tiff_axes", lambda p: tifffile.imwrite(p, stacks[3], photometric="minisblack", metadata=None), channels={"DAPI": dict(CHANNELS["DAPI"], tiff_channel=0)}, tiff_axes="ZYX")
    case("pages_cyx_tiff_axes", lambda p: tifffile.imwrite(p, five[:, 2], photometric="minisblack", metadata=None), dic_file=False, channels=with_index([0, 1, 2, 3]), tiff_axes="CYX", dic_channel="4")
    case("pages_no_tiff_axes", lambda p: tifffile.imwrite(p, stacks[3], photometric="minisblack", metadata=None), channels={"DAPI": dict(CHANNELS["DAPI"], tiff_channel=0)}, expect_error=True)
    case("two_d_file", lambda p: tifffile.imwrite(p, dic), expect_error=True)
    case("no_dic_anywhere", lambda p: tifffile.imwrite(p, zcyx, metadata={"axes": "ZCYX", "Channel": {"Name": FILTERS}}, **ome), dic_file=False, expect_error=True)
    case("dic_index_out_of_range", lambda p: tifffile.imwrite(p, zcyx, metadata={"axes": "ZCYX", "Channel": {"Name": FILTERS}}, **ome), dic_file=False, dic_channel="7", expect_error=True)
    case("dic_index_is_a_config_channel", lambda p: tifffile.imwrite(p, zcyx, metadata={"axes": "ZCYX", "Channel": {"Name": FILTERS}}, **ome), dic_channel="2")
    return cases


def folder_files(folder):
    return sorted(str(p.relative_to(folder)).replace("\\", "/") for p in Path(folder).rglob("*") if p.is_file() and p.name != "img.json")


def tiff_input():
    import logging
    from buddy import pipeline
    from buddy.experiment import Experiment
    logging.disable(logging.CRITICAL)
    print("== TIFF stacks as input: pipeline.read_image (Python) against read_step (C) ==")
    folder = WORK / "tiff_input"
    shutil.rmtree(folder, ignore_errors=True)
    cases = tiff_cases(folder)
    seconds = [0.0, 0.0]
    for name, case in cases.items():
        d = case["dir"]
        cfg = {"inputdir": str(d), "outputdir": str(d / "py"), "channels": case["channels"], "if_already_processed": "overwrite",
               "spots": {"scale": [200, 65, 65], "spot_radius": [880, 120, 120], "sigma": [0.75, 2.3, 2.3]}, "tiff_input": case["tiff_input"]}
        exp = Experiment(cfg)
        (d / "c_config.json").write_text(json.dumps({"channels": exp.channels, "parameters": exp.parameters}))
        params = {"vsi_file": case["file"], "cell_file": case["dic"], "valid": True}
        py_error, py_folder = None, d / "py" / exp.stem_of(case["file"])
        tic = time.time()
        try:
            pipeline.read_image(params, exp)
        except Exception as e:                                           # noqa: BLE001
            cause = e.__cause__ or e
            py_error = f"{type(cause).__name__}: {cause}"
        seconds[0] += time.time() - tic
        c_folder = d / "c" / exp.stem_of(case["file"])
        out, log, took = run_c("step", d / case["file"], d / case["dic"] if case["dic"] else "-", c_folder, d / "c_config.json")
        seconds[1] += took
        c_error = out[7:] if out.startswith("ERROR: ") else None
        print(f" {name}")
        if py_error or c_error:
            check(bool(py_error) and bool(c_error) and case["expect_error"], "both refuse the file" if py_error and c_error else "only one of the two refuses the file")
            print(f"        Python: {py_error}\n        C:      {c_error}")
            if c_error:
                left = folder_files(c_folder) if c_folder.exists() else []
                check(not left, f"C wrote nothing before the error {left if left else ''}")
            continue
        check(not case["expect_error"], "both read the file")
        result = json.loads(out)
        files_py, files_c = folder_files(py_folder), folder_files(c_folder)
        check(files_py == files_c, f"same files: {files_c}" + ("" if files_py == files_c else f"  Python: {files_py}"))
        for f in files_py:
            if f in files_c:
                same_image(py_folder / f, c_folder / f, f, identical="/" in f or f == "DIC.tif")
        meta = json.loads((py_folder / "img.json").read_text())
        check(json.dumps(meta["results"]) == json.dumps(result["results"]), f'img.json "results": {json.dumps(result["results"])}'
              + ("" if json.dumps(meta["results"]) == json.dumps(result["results"]) else f'  Python: {json.dumps(meta["results"])}'))
        check(sorted(meta) == ["cell_file", "last_run", "parameters", "results", "savepath", "stem", "time", "vsi_file"], f"img.json of Python has the keys {list(meta)}")
        # C's is_stack against Python's
        from buddy.reading.tiff_input import is_stack
        info, c_info = is_stack(d / case["file"]), json.loads(run_c("info", d / case["file"])[0])
        same = info is not None and c_info is not None and (info["axes"], list(info["shape"]), info["channel_names"], info["ome"], info["imagej"]) == \
            (c_info["axes"], c_info["shape"], c_info["channel_names"], c_info["ome"], c_info["imagej"])
        check(same, f"is_stack: {c_info}" + ("" if same else f"  Python: {info}"))
    print(f" time for all cases: Python {seconds[0]:.1f} s, C {seconds[1]:.1f} s (with starting the program {len(cases)} times)")
    logging.disable(logging.NOTSET)


# ---------------------------------------------------------------------------------------------- 3. the real .vsi
def vsi():
    from buddy.reading import readers
    print("== the .vsi file ==")
    reference = json.loads((VSI_DIR / "vsi_reference.json").read_text())
    folder = WORK / "vsi"
    shutil.rmtree(folder, ignore_errors=True)
    folder.mkdir(parents=True)
    (folder / "config.json").write_text(json.dumps({"channels": CHANNELS, "parameters": {"dic_channel": "DIC", "tiff_axes": None}}))
    out, log, took = run_c("step", VSI_DIR / reference["vsi"], VSI_DIR / reference["dic"], folder / "c", folder / "config.json")
    if out.startswith("ERROR"):
        check(False, out)
        return
    result = json.loads(out)
    print(f"  read_step: {result['seconds']:.2f} s ({took:.2f} s with starting the program); channels {result['channels']} from {result['sources']}, "
          f"{result['dtype']} {result['shape']}, DIC {result['dic_dtype']} {result['dic_shape']}")
    check(result["channels"] == list(reference["channels"]), f"channels in the order of the file: {result['channels']}")
    check(json.dumps(result["results"]) == json.dumps({"ASH1CLB2": {}, "SRL1": {}, "SUN4": {}, "settings": {"read": {"channels": {k: v["filter"] for k, v in CHANNELS.items()}}}}),
          f'img.json "results": {json.dumps(result["results"])}')
    files = folder_files(folder / "c")
    expected = sorted(["DIC.tif"] + [f"{c}.tif" for c in CHANNELS] + [f"projections/{c}_max.tif" for c in CHANNELS])
    check(files == expected, f"files: {files}")
    # the pixels: what tifffile reads from C's files against the md5 of what Bio-Formats read
    tic = time.time()
    arrays = {c: tifffile.imread(folder / "c" / f"{c}.tif") for c in CHANNELS}
    print(f"  (tifffile reads the four stacks back in {time.time() - tic:.1f} s)")
    for c, a in arrays.items():
        ref = reference["channels"][c]
        md5 = hashlib.md5(a.tobytes()).hexdigest()
        check(md5 == ref["md5"] and list(a.shape) == ref["shape"] and str(a.dtype) == ref["dtype"], f"{c}.tif read by tifffile: {a.dtype} {a.shape} md5 {md5} = Bio-Formats reference")
    dic = tifffile.imread(folder / "c" / "DIC.tif")
    source = tifffile.imread(VSI_DIR / reference["dic"])
    check(np.array_equal(dic, source) and dic.dtype == source.dtype, f"DIC.tif = the DIC file read by tifffile: {dic.dtype} {dic.shape}, md5 {hashlib.md5(dic.tobytes()).hexdigest()} (reference {reference['dic_md5']})")
    # Python's writer on the same arrays: projections and DIC are the same files, the stacks have the same layout
    tic = time.time()
    (folder / "py").mkdir()
    readers.save_channel_stacks(folder / "py", arrays, source)
    print(f"  (readers.save_channel_stacks writes them in {time.time() - tic:.1f} s)")
    for f in expected:
        same_image(folder / "py" / f, folder / "c" / f, f, identical="/" in f or f == "DIC.tif")
    sizes = [sum((folder / w / f"{c}.tif").stat().st_size for c in CHANNELS) for w in ("py", "c")]
    print(f"        the four stacks: {sizes[0] / 1e6:.0f} MB (Python) / {sizes[1] / 1e6:.0f} MB (C), {100 * sizes[1] / sizes[0] - 100:+.1f} %")
    # channel_projection (C, from C's and from Python's stack) against numpy
    for w in ("c", "py"):
        out, log, took = run_c("projection", folder / w, "DAPI", folder / f"projection_from_{w}.tif")
        got = tifffile.imread(folder / f"projection_from_{w}.tif")
        check(np.array_equal(got, arrays["DAPI"].max(axis=0)), f"channel_projection(DAPI) from the stack written by {'C' if w == 'c' else 'Python'} = numpy max ({log.strip().splitlines()[-1]})")
    out, _, _ = run_c("projection", folder / "c", "GFP", folder / "none.tif")
    check(out.startswith("ERROR") and "is missing: it is written by step 1 (read)" in out, f"missing stack: {out}")


if __name__ == "__main__":
    PROGRAM = Path(sys.argv[1]).resolve()
    parts = sys.argv[2:] or ["writers", "tiff", "vsi"]
    os.environ["CHECK_QUIET"] = "1"
    tic = time.time()
    if "writers" in parts:
        writers()
    if "tiff" in parts:
        tiff_input()
    if "vsi" in parts:
        vsi()
    print(f"{len(failures)} failure(s), {time.time() - tic:.0f} s")
    for f in failures:
        print("  FAIL  " + f)
    sys.exit(1 if failures else 0)
