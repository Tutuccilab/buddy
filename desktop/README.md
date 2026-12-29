# buddy desktop (first try-out build)

One program, no Python and no installation: `buddy.exe` (Windows) or `./buddy` (Linux, needs only X11).
Keep the `models` folder next to the program.

## Start
- Double-click `buddy.exe`. Three panels on the right: **buddy pipeline**, **Spot tuning**, **Correct images**.
- Pipeline: choose your config file (the same .json as for buddy 0.6), the input and the output folder, then run step 1, 2, 3.
  Use a NEW, empty output folder for the first tests, so that nothing made by the Python version is overwritten.
- Correct images: choose the output folder and press "Open images".

## Command line (no window)
    buddy.exe --run config.json --step all --outputdir D:\test_out
Steps: read, segment, spots, reassign, all. The log is also written to `<output folder>\buddy_log.txt`.

## Graphics card
With `"use_gpu": true` in the config ("hardware" block) the networks run on an NVIDIA card through the installed
driver (nothing else is needed). The log says which is used:
- `graphics card: NVIDIA ..., test passed` : the card is used.
- `... running on the processor` with the reason: the card is not used; results are the same, only slower.
Set `"use_gpu": false` to force the processor.

## State of this build
- Compared with buddy 0.6.0 (Python) on Linux: masks, spots, dense regions, alignment, bud masks and all tables identical
  on the test images. The Windows program and the CUDA part have not run on a real computer yet.
- Not included: training notebook, the data wrangling / plotting notebooks, compressed .ets files, microscope formats
  other than Olympus .vsi and TIFF stacks.
- Omnipose and its models are licensed for noncommercial use only (University of Washington). The font is DejaVu Sans
  (see THIRD_PARTY.md).
