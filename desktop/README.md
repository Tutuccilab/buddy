# buddy desktop (first try-out build)

One program, no Python and no installation: `buddy.exe` (Windows) or `./buddy` (Linux, needs only X11).
Keep the `models` folder next to the program, or choose where it is: **models folder** in the buddy pipeline panel
(remembered; empty = `models` next to the program). When a model is missing, the message offers to choose the folder.
The folder the models were last found in is remembered as well, so a program that was moved away from its models still
finds them. From the command line: `--models <folder>`.

## Start
- Double-click `buddy.exe`. Three panels on the right: **buddy pipeline**, **Spot tuning**, **Correct images**.
- Pipeline: choose your config file (the same .json as for buddy 0.6), the input and the output folder, then run step 1, 2, 3.
  Use a NEW, empty output folder for the first tests, so that nothing made by the Python version is overwritten.
- Correct images: choose the output folder and press "Open images".

## The start-up animation
One of twenty short films of 3 seconds plays when the program starts (never the same one twice in a row). Each starts from yeast
cells, DAPI nuclei or FISH spots and ends in the logo: from a dive into a field of cells to a colony that grows, a stack of focal
planes that is projected, and a cell cycle that runs as a clock. The cells, nuclei and spots are those of the
example image field_A. Any key or click skips it. To turn it off: the check box in the middle of the empty window
(`"start_animation": false` in `.buddy-desktop/settings.json` in your home folder). `buddy --animation fish` plays a
chosen one (`dive`, `fish`, `escape`, `colony`, `stack`, `microscope`, `division`, `segmentation`, `count`, `landscape`, `burst`, `cycle`, `petri`,
`hunt`, `catch`, `school`, `fireworks`, `chase`, `lantern`, `lock`, `none`). Code: `src/intro.c`; `tests/check_intro.c` draws single frames and times them.

## Movement in the window
- While steps 1-3 run, the middle of the window shows the image the step works on: the channels fade in, the cells and nuclei light
  up when they are found, cells that the clean-up takes out fade away, spots pop up per channel with their number below the picture,
  and the masks slide to where the alignment puts them. The pictures are small copies of what the step has in memory; nothing
  in the results depends on them. The log says what they cost (`....seconds: pictures for the live view`).
- When a step is done, the image it worked on opens in the same place with its layers. With several images the arrows under the
  picture go to the others; each is read when it is shown. A next step never waits for that.
- With several images a row of small pictures below the view shows them all: a bar with one piece per step says how far each one is
  (red: it failed), with its number of cells below it. After the run a click opens that image; the wheel moves the row.
- Cells worth a look (layer "check these buds") have a bright cyan line around their outline, the same colour
  for every kind; two cells that may belong together have one line
  around both. The mouse on such a cell says in two short lines what it is and what to check; the reason with its numbers is in
  `bud_flags.csv` and `cell_flags.csv`. A ring beside a marked cell: something there looks like a bud, but was left out in step 2 because it
  has no nucleus; it counts once it is painted and linked, and the whole mark goes at that moment (an undo brings it back). The button "to check" below the image
  says how many there are; a click or the key N goes to the next one.
- With the move tool a click on a cell brings it to the front: the other cells step back into the dark and its number, phase and spots stay
  beside it. Esc or a click beside the cell shows all of them again; taking a brush does too.
- The dots of the spots are small and a little see-through while the whole image is in view, and crisp once zoomed in. S, G2 and M stand
  at the edge of the cell, where there is room, and the outline takes their tint there.
- The layer list has one row per channel, with its number of spots; a click folds out its layers (spots, filtered, raw). The buttons
  above the list show or hide the spots, the filtered or the raw images of all channels. Both choices stay for the next images.
- "Figure", below the image, saves the view as it is (also the 3D view) as a PNG of about 2000 pixels, with a scale bar;
  the lines around cells to check are left out. Code: `src/figure.c`.
- The log is one line with the newest message; a click opens it in place. It opens by itself when something fails or a file is left out.
- Files of the input folder that cannot be used (damaged, or without a DIC image) are named in the log and in a message; the others are run.
- Images open as maximum projections. Unticking "max projection" reads the z-stacks of the layers that are shown in the background;
  after that both are there and switching takes no time.
- Buttons, tabs, lists, the zoom and new results glide or fade in. A click always does its work at once, the movement follows.
- The window draws only while something moves, and beside a running step it draws at most 15 to 30 pictures per second.
  An idle window uses nothing.
- In Correct images the cell under the mouse lights up, with its number, phase and detected spots beside it; a bud lights up with its
  mother. The tab "Cells" lists all cells: a click lets the view glide to one. What an undo or a correction changed glows for a
  moment, and the bud links follow an undo. In Spot tuning the number of spots follows the threshold slider (the same number Run finds).
- Spot tuning shows what a detection works out, over the image. LoG detection: the maximum projection of the LoG image comes in, then
  the threshold goes down from the brightest spot to the chosen one and the spots light up as it passes them. Glint: the image as
  the network reads it, then block by block its answer (the highest score over all planes), then all candidates and the cut it
  chose. The spots are in the layer list before the last part starts; a click or the wheel ends it. The results do not depend on it.
- Decompose shows how up to four dense regions in view were fitted, each in a small card beside it, all on one scale (`src/land.c`). The grey
  line is the brightness of the denoised pixels along the straight line closest to its mRNAs (marked in the ring). Every mRNA adds a coloured curve in the order in which
  they were found: the fit with it and those before it. Dashed, from the start: the average spot of the image, to which one mRNA was fitted, on the same scales, under every clear peak of the grey line. It starts after the calculation (`EngineLand` in
  `src/engine.h`), which does not wait for it, and takes about 3 seconds; a click ends it.
- Below the threshold slider: how many spots there are of every LoG value. While the slider is not where the last Run was, the image shows
  the spots that stay (blue; orange for a blue channel), would go (red) and would come (white), with their numbers below the slider.
- The time left of a run is shown next to "Stop after this image"; how long the steps took on this computer is remembered for it
  (per megapixel, `step_seconds_per_megapixel` in the settings). On Windows the button in the taskbar shows the progress and flashes when the run is done.
- To turn it off: "movement in the window" in the middle of the empty window (`"movement": false` in `.buddy-desktop/settings.json`).
- Code: `ui_ease`, `ui_since` and `ui_motion_wait` in `src/ui.c`, the cells in `src/cells.c`, the Spot tuning in `src/stage.c` (pictures: `EngineLook` in `src/engine.h`), the
  live view in `src/live.c`, its pictures `EnginePreview` in
  `src/engine.h` and `preview_...` in `src/pipeline.c`.

## Several folders in one go
- `+  Add folder...` below the Run button adds another folder with images (or a folder with several experiments in it: all of them). `Run 1-3` then
  does one folder after the other, each with its own output folder next to the first one. A click on a row shows and changes its folders and config.
- All questions come before the first folder. A folder or image that goes wrong turns red and the others go on; the row says why under the mouse.
  "Stop after this image" stops the whole queue. Windows does not fall asleep during a run.
- Code: "the queue" in `src/app_pipeline.c`.

## Spot tuning on an area, and on other images
- Filter and Detect: "Select an area", then drag over the image (or hold Shift and drag). Only that part is computed, at once. LoG detection finds the same
  spots there as with the whole image; Glint sets its cut from the candidates in the area, so its result can differ. The cross at the corner, or
  "Whole image", takes the area away. The pipeline always takes whole images. Code: "an area" in `src/app_tuning.c`, `area_draw` in `src/viewer.c`.
- An image that the pipeline opened can be used in Spot tuning at once, with the values it was computed with. Its z-stacks are read when Run
  needs them. The results of the pipeline stay as they are.
- Detect, after Run: "Try it on other images" shows three other images of the folder below this one. Their spots follow the threshold slider.
  With Glint they show Glint's spots, with a cut of its own for every image. It looks at the busiest 1024 x 1024 pixels of each (512 x 512 when an
  area of at most that size is selected). The size never follows the speed of the computer, because the cut depends on what is in the part.

## Plots: the image turned over
- **Plots** below the image (or the key F) turns it over: every dot is one cell of the results, with the median of every group. **Image** (or F) turns back. *Up*, *Along* and *Colour* on the left choose what is shown: RNAs per cell, in the bud, the share in the
  bud, cell size, or the cell cycle phases. *Each RNA* puts all of them in one plot, and *RNA* can be chosen along or in colour, like a condition.
- **link mothers and buds**: only the cells with a bud, with a thin grey line from the RNAs in the mother to those in its bud, and a thick line
  between the two medians.
- **Figure**, the first choice on the left, has the figures of the buddy paper (Jnied et al. 2026, doi 10.64898/2026.11.17.763897) with your cells: RNAs
  per cell by phase (2B, 3B), the share of the RNAs in the bud by phase (2C, 3C) and by replicate (2D), RNAs by cell size (4A), the share of the RNAs in the
  bud by the bud's share of the area (4B), t tests between conditions (S5, S7) and nascent RNAs by size (S6). There is a row for every RNA and a column for
  every condition. In 4B the grey line is what a bud holds when the RNAs are spread evenly over the cell; above it they are enriched in the bud.
  The calculations follow the paper's R code (doi 10.5281/zenodo.24315447): boxes with whiskers of at most 1.5 times their height; the smoothed line
  is mgcv's `s(x, bs = "cs")` with REML and its 95 % band (`src/trend.c`); Welch's t test over the cells, which takes cells of one image as independent.
  With the paper's own table (9,018 cells of five strains) the boxes and tests are those of R; the lines differ from R's by less than a third of their
  band, because rounding decides a small part of mgcv's penalty. A click on a box selects its cells. Replicates are found in names such as `BR3` or
  `rep2`, of the folders around the images or else of the images; otherwise every image counts as one.
- *Each RNA, per um2* and *RNAs per um2* are counts divided by the area of the cell; with *link mothers and buds* the mother and the bud each by their own area.
- With so many cells that the dots lie over each other, a shape behind them shows how many there are around each number (a kernel density with
  Scott's width, folded back at 0, drawn from the smallest to the largest number, for 10 cells or more).
- With the mouse on a median: the medians of its images.
- Cells without a cell cycle phase are open dots; the line below the plot says why they have none (the column `why` of `cell_cycle.csv`).
- Drag over dots or click them (Shift adds) and turn back: those cells are lit in the images, the others are dim, and the arrows above the image go to
  the next image with selected cells. It works the other way round too: hold Shift and drag over cells in the image, then turn it over.
  A double-click on a dot opens the image of that cell. Escape, or a click in the image beside the selected cells, lets them go.
- Conditions: the names of files, folders and experiments give a first guess. `+  New` makes a condition; type its name and click, or drag over, its
  images. `+  Variable` is for a second thing that differs, for example the time. They are kept in `plot_labels.json` in the output folder; the results
  themselves are not changed. `+  Add folder...` shows the results of another output folder next to these.
- **Table** saves all cells with their conditions as one csv file, **Figure** saves the plot as a picture on white.
- **Python console** (or the key P, also from the image) opens a console for plots of your own, with pandas as `pd`, matplotlib as `plt` and seaborn as `sns`. It starts with the code of the plot on
  screen. `cells` has one row per cell; `select(cells[cells.SRL1 > 20])` selects cells, also in the images. Ctrl+Enter runs. Figure then saves
  .png, .pdf or .svg.
  buddy brings no Python along: it uses one on the computer that has seaborn, first the one of the Python version of buddy (`buddy-app`), otherwise
  the one of "Choose Python...". Everything except this console works without. The code runs on your computer with your rights, as in any Python.
- Code: `src/plots.c`; the console is `src/console.c` with `tools/console.py` (after a change: `tools/mkconsole.py`).

## The 3D view
Below an image that has z-stacks: **3D** (or the key 3). It is for looking; corrections are made in the flat image, and choosing a tool
such as paint goes back to it. Nothing in the results depends on the 3D view.
- Drag turns, the wheel zooms at the mouse, the right button moves, the arrow keys turn in steps. **above**, **tilted** and **side**
  go to a fixed direction, **swing** rocks the image slowly, **height** stretches the z direction (x1 = true proportions, from the voxel size in the config).
- From above it is exactly the maximum projection. The channels keep their colour, contrast and visibility from the layer list.
- Plane 0 is the floor, with the DIC image and the cell masks on it. The masks are flat, so the outlines are drawn as straight glass walls:
  they show which spots are counted for a cell, not how high the cell is.
- Detected and decomposed spots are small balls at their own height. With the mouse on one: its plane, height and cell, and a line down to the floor.
- Drawing uses OpenGL 3.3 of the graphics driver (any make of card, nothing to install). Without it the processor draws the same picture, less smoothly.
  The log says which (`3D view: drawn by ...`); `BUDDY_3D=cpu` or `BUDDY_3D=gl` as environment variable forces one.
  While it moves the picture may be a little coarser, it is sharp when it stops.
- Code: `src/view3d.c` (camera, controls, processor drawing), `src/gl3d.c` (graphics card). `tests/check_view3d.c` checks the maximum projection,
  the proportions and that both ways of drawing agree.

## A break: Snake and Photobleach
The small snake below the image (or the key B) turns the window into a game with the cells of the open image. The names below the field choose the game;
the next break begins with the one that was played last.

Snake: eat the cells.
- The arrow keys (or W A S D) steer, Space pauses, Esc or "Back to work" returns to the image as it was. A wall or its own body ends the game;
  so does a snake that fills the whole field, which is the perfect game.
- Every cell makes the snake longer and a little faster, and becomes dots in it with the colour of the cell. A cell without detected spots gives one
  tile, the cell with the most spots gives the most, the others lie in between by their number of spots (all channels together); what is left of a tile counts for
  the next cell. While the snake grows its tail stands still; the most is chosen so that an average cell gives 0.45 of the steps between two cells,
  `sqrt(tiles / cells)`, and the tail keeps moving. It is never above 5 tiles or below 1.5 (2.9 in the example image).
- In the first round the cells lie where they are in the image. When all are eaten they come back at random places.

Photobleach: the cells rise and then sink towards the glass, and the microscope's objective bleaches them with flashes of light.
- The arrow keys (or A and D) or the mouse move the objective, Space or the mouse button (held down: one flash after the other) shines, P pauses, Esc goes back.
- A cell takes one flash when it has no detected spots and four when it has the most of the image; each one takes a part of its light. The last one makes it fall
  apart into its spots.
- Three cells on the glass end the game; the green lamps on the objective are the chances that are left. A round in which none lands gives one back.
  The cells keep the pattern of the image in the first round and come at random places after that, a tenth faster every round. At most 48 cells take part in a round.

Both games:
- The game plays on a copy: images, masks, unsaved corrections and results stay as they are, and steps 1-3 go on, with the time left below the field.
  While no cells are on screen, for example during a run, it uses the cells of the example image.
- It pauses by itself when another window comes to the front or buddy has a question. The best results are kept as `snake_best` and `bleach_best` in the settings.
- Code: `src/snake.c` (the break itself, the picture, Snake), `src/bleach.c` (Photobleach), `src/snake_rules.c` and `src/bleach_rules.c` (the rules; `tests/check_snake.c`
  and `tests/check_bleach.c` play them).

## Measuring the window
    buddy.exe config.json --test-run
Runs steps 1-3 in the window by itself, opens the result, glides over twelve cells, turns the 3D view for 7 seconds, writes the run time and how long the pictures
took to `buddy_window_timing.txt` in the output folder, and closes. Use a new output folder: images that are done are not run again.
Exit code 0: done; 2: an error or a question stopped it (its text is in that file); 3: the window was closed before the end.
- `buddy image.vsi --test-glint` runs Glint in Spot tuning on that image and then "Try it on other images", writes the times and any error to the same
  file in the output folder of the config, and closes (exit codes as above). The config is `config.json` next to the image.

## Command line (no window)
    buddy.exe --run config.json --step all --outputdir D:\test_out
Steps: read, segment, spots, reassign, all. The log is also written to `<output folder>\buddy_log.txt`.

## Spot detection: LoG detection, or Glint
Config > Spots > **detector** (in the config file: `"spots": {"detector": "threshold"}` or `"network"`).
- `LoG detection (standard)` (the default): the LoG filter and the thresholds of buddy 0.6. Its results are unchanged.
- `Glint (neural network)`: the trained 3D network. It can also be tried on one image in Spot tuning, Detect. It is slower (about 43 s instead of 26 s per image on a graphics card)
  and its spot counts might be off in certain cases. It needs `models/glint_v5rd250_s0.pt` (or the file named in
  "Glint network") and sets its own cut in every image, so the thresholds of the channels are not used. The dense regions
  are split by the same code and the same alpha, beta and gamma as before.
- With `"gpu_spot_detection": true` and an NVIDIA card Glint runs on the card. The first tile goes through card and
  processor; when their scores differ by more than 0.001 the processor does the work, and the log says so.
  The first version gave the same spots on an RTX 3070 Laptop; the faster one has only run on the emulated card.
- On the processor a field of 41 x 2304 x 2304 with three colours took about 2.2 minutes on 4 cores (0.7 minutes with
  thresholds) and 5.2 GB of memory (2.5 GB).
- Checks: `tests/compare_glint.py` compares the calls with the Python package of Glint.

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
