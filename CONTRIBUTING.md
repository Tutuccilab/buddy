# Contributing to buddy and napari-buddy

Ideas, bug reports and code are all welcome, also when you know only a little Python. Not sure whether something
fits? [Open an issue](https://github.com/Tutuccilab/buddy/issues) and ask.

## What lives where

| Part | What it is | Language |
|---|---|---|
| [buddy](https://github.com/Tutuccilab/buddy) (`buddy/`) | the analysis: reading, segmentation, spots, buds, counts | Python |
| [napari-buddy](https://github.com/Tutuccilab/napari-buddy) | the windows and image layers in napari | Python |
| desktop app (`desktop/` in buddy) | the same analysis as one small program, for people who only want to use buddy | C |

**New ideas go into the Python code first.** You do not need to know C: once an idea has proved itself, a maintainer
can bring it to the desktop app. For a layer colour, a button or a panel, start in napari-buddy; for anything that
changes a number, a mask or a table, start in buddy. The code map in the [README](README.md) shows which file does what.

## Make a change

1. Install buddy and napari-buddy side by side, as [INSTALL.md](INSTALL.md) describes. They are installed
   "editable": change a file, restart napari (or the notebook), and you see the result.
2. Make a branch: `git switch -c my-idea`. (No write access? Fork the repository on GitHub first.)
3. Change the code. If you fix a bug, add a small test that failed before; the files in `tests/` are good examples.
4. Run the checks from the repository's folder, in the buddy environment:
   ```
   ruff check buddy tests
   pytest -m "not slow"
   ```
   The test image (70 MB) is downloaded the first time.
5. Push and open a pull request. Say what changes for the user; for something visible, add a picture. GitHub runs the
   same tests on Linux and Windows.

## When results change

`tests/test_regression.py` compares buddy with saved results on a small test image, so it fails when a count or a mask
changes. If that was not your plan, it found a bug. If it was, say so in the pull request and show what changed. A
maintainer then renews the saved results (`tests/make_reference.py`).

`tests/test_desktop_agreement.py` runs Python buddy and the desktop app on the same image and compares every file they
write. After a change to the analysis it fails until the desktop app does the same. **That should not stop you:** open
the pull request anyway and mention it. These are the counterparts:

| Python | Desktop app (`desktop/src/`) |
|---|---|
| `buddy/reading/` | `reading.c`, `vsi.c` |
| `buddy/segmentation/` | `omnipose.c`, `cleanup.c` |
| `buddy/spots/` | `spots.c`, `align.c` |
| `buddy/buds/` | `buds.c` |
| `buddy/quantification/` | `quant.c` |
| `buddy/pipeline.py`, `buddy/config.py` | `pipeline.c`, `engine_files.c` |
| `napari_buddy/_display.py` (colours, contrast) | `app_review.c`, `viewer.c` |

To run the comparison yourself on Linux, build the app with `sh desktop/build.sh linux` (needs `gcc` and `libx11-dev`)
and run `pytest tests/test_desktop_agreement.py`. Add `-m slow` to include Omnipose and the bud model. Without the
app the comparison is skipped.
