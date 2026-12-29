# Installing buddy

This is the only place where installation is described; the README, the tutorial and napari-buddy point here.
You do not need Anaconda, Git, Java or administrator rights: the installer brings everything along (Python 3.12, Java
for `.vsi` files, napari with the napari-buddy plugin, Jupyter, the trained models). You need internet during the
installation and about 4 GB of disk space, or 7 GB with an NVIDIA graphics card (mostly PyTorch;
10 GB must be free during the installation).

## Install buddy to use it

1. Download buddy: [the code as a zip](https://github.com/Tutuccilab/buddy/archive/refs/heads/main.zip).
2. Unpack it (Windows: right-click the zip, **Extract All...**).
3. **Windows:** double-click `install.bat` in the unpacked folder.
   **Linux and Mac (Apple Silicon):** open a terminal in the unpacked folder and run `bash install.sh`.
4. Wait until it says **Done**: about 5 to 15 minutes, most of it the download of PyTorch.
5. Start **buddy** from the desktop or the start menu (Linux: the applications menu; Mac: `buddy.command` in the
   Applications folder of your home folder). It opens napari with the buddy pipeline panel.

**Windows shows a blue "Windows protected your PC" box?** Windows does that for downloads that are not signed by a
registered publisher, and buddy is not. Click **More info**, then **Run anyway**. If your virus scanner removes a file
instead, see [Troubleshooting](#troubleshooting).

buddy is installed in the folder `buddy-app` in your user folder, so you can delete the download afterwards.

- **Update:** download the new zip and install it the same way. The files of the previous version (also notebooks and
  config files you changed) are kept in `buddy-app/previous-<date>`.
- **Repair:** run the installer again; it continues with what is missing.
- **Uninstall:** delete the folder `buddy-app` and the buddy shortcuts. The Omnipose models (`.cellpose`) and
  the log (`.buddy`) are in your user folder.
- **Another folder or drive:** on Windows, the installer offers another drive when yours is nearly full. To choose the
  folder yourself: `install.bat -Folder "D:\buddy-app"` or `bash install.sh --folder /data/buddy-app`.
- **Notebooks:** open a terminal in `buddy-app/buddy` and run the pixi program in `.tools`, for example on Windows
  `.tools\pixi-0.87.0\pixi.exe run notebook`.

Omnipose and its models are for noncommercial use only
([licence](https://github.com/kevinjohncutler/omnipose/blob/main/LICENSE)).

## Install buddy to work on the code

```
git clone https://github.com/Tutuccilab/buddy
git clone https://github.com/Tutuccilab/napari-buddy
cd buddy
```
Then run `install.bat` (Windows) or `bash install.sh` (Linux, Mac). In a git clone, buddy and napari-buddy run from
the two folders themselves, so your changes work the next time you start buddy. (Without a napari-buddy folder next to
buddy, the installer clones it for you.)

For daily work, install [pixi](https://pixi.sh) (or use the copy in `.tools`):

| command, in the buddy folder | what it does |
|---|---|
| `pixi run buddy` | opens napari with the buddy pipeline panel |
| `pixi run test` | the fast tests |
| `pixi run lint` | the code style check, as on GitHub |
| `pixi run notebook` | the analysis notebooks |
| `pixi shell` | a terminal inside the environment, for anything else |

With pixi you can also skip the installer: after cloning, `pixi run buddy` installs what is missing and starts. After a
`git pull` it also installs new or changed packages.

## What the installer does

1. It downloads [pixi](https://pixi.sh), one program of a fixed version, into the folder `.tools`.
2. pixi makes the environment in the folder `.pixi`: Python 3.12, Java 11 and uv, in the versions of `pixi.lock`.
3. `packaging/finish_install.py` installs PyTorch, buddy, napari and Jupyter with uv, in the versions of
   `constraints/<platform>.txt` (the ones buddy is tested with), then Omnipose (see "Omnipose" below) and napari-buddy.
4. It downloads the Omnipose models and the bud models, loads each once as a check, and makes the shortcut.

## GPU (recommended)

Omnipose, the bud model and spot detection run much faster on an NVIDIA GPU. PyTorch is pinned to 2.5.1.
- **Linux:** the normal PyPI wheel of torch 2.5.1 is the CUDA 12.4 build and brings its CUDA libraries along
  (`nvidia-*-cu12` packages); it works with any NVIDIA driver from 525 on. Nothing to swap. Without a GPU the
  installer takes the much smaller CPU wheel instead.
- **Windows:** the installer takes the CUDA 12.1 build, which has its CUDA libraries inside, when it finds an NVIDIA
  card (skip with `install.bat -CPU`; on Linux `bash install.sh --cpu`).
- **macOS:** CPU only.

Do not mix: a CUDA build from the PyTorch index installed with `--no-deps` on **Linux** lacks its `nvidia-*`
libraries and will not import. On Linux, use the PyPI wheel.

Then set `"use_gpu": true` in the `"hardware"` block of your config file (the default). Without a
GPU everything still runs, on the CPU.

With a GPU, the background filter, spot detection and the denoising step of spot decomposition also run on it (`"gpu_spot_detection": true`, the
default). They give the same spots as Big-FISH. If the GPU runs out of memory, buddy falls back to
Big-FISH on the CPU for that channel. The automatic threshold (`"threshold": null`) works on both.
Which one was used is written to `img.json` (`filter_backend`, `detection_backend`, `decomposition_backend`).

## Bud-model weights

The installer downloads the two trained bud models (`bud_model_DIC_DAPI_only_v2.pt`, `bud_model_with_ASH1CLB2_v2.pt`,
~100 MB each) to `buddy/models/`. By hand: they are on the GitHub release page of this repository (release
`bud-models`); put them in `buddy/models/`, or in any folder you give as `"weights_dir"` in the config file.

## With Anaconda instead

For people who already use Anaconda or Miniconda and want buddy as a conda environment. In the `buddy` folder, run:

- **Windows** (Anaconda Prompt): `powershell -ExecutionPolicy Bypass -File install-anaconda.ps1`
- **Linux, macOS** (Terminal): `bash install-anaconda.sh`

It makes the environment `buddy` with the same package versions as the installer above. **An existing environment called
`buddy` is removed first.** Options, such as another environment name, are in the first lines of the scripts.
Start buddy with:
```
conda activate buddy
python -m buddy
```

By hand, the same steps are:
```
conda create --name buddy python=3.12 conda-forge::openjdk=11
conda activate buddy
python -m pip install -c constraints/windows.txt -e ".[test,napari,notebooks]"
python -m pip install --no-deps omnipose==1.1.4
python -m pip install -c constraints/windows.txt -e ../napari-buddy
```
(`constraints/linux.txt` or `constraints/macos.txt` on those platforms.) Leaving out `-c` works too, but then pip
takes the newest version of every package, and new releases of Big-FISH, scikit-image or Omnipose change the
results or break the install. On Windows with an NVIDIA card, add the CUDA build of PyTorch:
```
python -m pip install --force-reinstall --no-deps "torch==2.5.1" "torchvision==0.20.1" --index-url https://download.pytorch.org/whl/cu121
```
Python 3.10, 3.11 or 3.12 (the constraints are made for 3.12; 3.13 has no PyTorch 2.5.1).

## Test it

```
pixi run test                              # fast tests (~1 min)
pixi run python -m pytest -m slow          # Omnipose, the bud model, one real .vsi
```

The tests download a small test field on first use (release `test-data-v3`, 70 MB; the slow `.vsi` test also `test-data-vsi`, 400 MB) and should finish with no errors. For a private repository the download goes through the GitHub CLI (`gh auth login` once).

## Good to know

- **Omnipose.** `pip install omnipose` pulls in about a hundred packages (aicsimageio, networkit, dask-image, ...)
  of which segmentation uses a dozen. buddy therefore lists those dozen itself in `pyproject.toml` and installs
  `omnipose` with `--no-deps`. The omnipose wheel includes its own copy of `cellpose_omni`; the separate
  `cellpose-omni` package on PyPI (0.9.1) is older and, installed next to it, overwrites that copy - Omnipose then
  silently runs as plain Cellpose (`>>cyto<< model set to be used` in the log, 0 cells, a `niter` error on the
  nuclei). Never install it; `pip uninstall cellpose-omni` + `pip install --force-reinstall --no-deps
  omnipose==1.1.4` repairs an environment that has it. `buddy.segmentation.masks.check_omnipose()` (run by the
  installers) checks that the real Omnipose is in place. (One of the unused packages, `aicsimageio`, is imported by
  `cellpose_omni.io` at import time without being needed; `masks.py` registers an empty stand-in for it.) (Omnipose's own GUI, `omnipose` on the command line, needs its `gui` extra: `pip install
  "omnipose[gui]"`.)
- **Updating the pinned versions.** After changing `pyproject.toml`, regenerate the three constraint files (the
  command is in their first lines; run it in `pixi shell`), run the tests, commit. For Python, Java and uv:
  `pixi update`. Only change
  `torch==` / `torchvision==` together with the CUDA index (`WINDOWS_CUDA` in `packaging/finish_install.py`).
- **Launch with `python -m`** in a conda environment: `python -m buddy`, `python -m napari`, `python -m notebook`.
  The bare commands can start a broken copy of another environment that is first on your PATH.
- **Java for `.vsi` files.** Reading Olympus `.vsi` files goes through Bio-Formats (Java). Bio-Formats itself is a
  pip package (`bioformats_jar`, the 6.7.0 jar + JPype), so nothing is downloaded on first use; Java comes from
  conda-forge (`openjdk` 11 in `pixi.toml`; pixi and the buddy shortcut set `JAVA_HOME`).
  Another Java works too: JPype finds it through `JAVA_HOME`.
- **No GPU?** Nothing to do: buddy falls back to the CPU (or set `"use_gpu": false` in the config).
- **Apple Silicon + Omnipose.** If `mahotas` or `edt` fail to build (no wheel for your Python), install the
  Xcode command-line tools (`xcode-select --install`) and run the installer again; if Omnipose itself fails, see
  Troubleshooting.

## Troubleshooting

- **The installer stops halfway** (a lost connection, not enough disk space): run it again, it continues
  where it stopped, also halfway the large PyTorch download. buddy is only installed when you have read **Done**.
- **Your virus scanner blocks or removes a file.** The installer downloads one program, `pixi.exe`, signed by its
  makers (prefix.dev), and checks that it is the exact version buddy was tested with. Whether to allow it is up to
  you or your IT department; without it, use "With Anaconda instead" above.
- **buddy does not open.** What it printed is in `buddy.log` in the folder `.buddy` in your user folder. Add it when
  you [report the problem](https://github.com/Tutuccilab/buddy/issues).
- **Linux: `Could not load the Qt platform plugin "xcb"`.** Some desktop libraries are missing. On Ubuntu / Debian:
  `sudo apt install libgl1 libegl1 libxkbcommon-x11-0 libxcb-xinerama0 libxcb-icccm4 libxcb-image0 libxcb-keysyms1
  libxcb-render-util0 libxcb-randr0 libxcb-shape0`.
- **Omnipose on macOS.** If the Omnipose step fails, install it from source
  (see [this issue](https://github.com/kevinjohncutler/omnipose/issues/14)):
  ```
  conda activate buddy
  pip install --no-deps git+https://github.com/kevinjohncutler/omnipose.git
  ```
- **`import torch` fails on Linux with a missing `libcudnn` / `libcublas`:** a CUDA build from the PyTorch index
  was installed with `--no-deps` (older installers did this). `pip install --force-reinstall "torch==2.5.1"
  "torchvision==0.20.1"` from PyPI brings the libraries along.
- **Java not found when reading `.vsi` files** (e.g. an environment made by hand, or with an older installer):
  `conda install -c conda-forge openjdk=11`, then deactivate and reactivate the environment. Check with
  `java -version`. If it is still not found, set `JAVA_HOME` once: `conda env config vars set JAVA_HOME=%CONDA_PREFIX%\Library\lib\jvm`
  (Windows) or `conda env config vars set JAVA_HOME=$CONDA_PREFIX/lib/jvm` (macOS / Linux), and reactivate.
- **A `.vsi` file does not read** (buddy <= 0.5.1 said "Bio-Formats does not support this image" when the
  Bio-Formats download of the first read had failed; since 0.5.2 Bio-Formats is installed with buddy and there is
  no download). To see what Bio-Formats makes of a file:
  `python -c "from buddy.reading.vsi import BioFormatsFile; f = BioFormatsFile(r'path/to/file.vsi'); print(f.series_names, f.shape(0))"`.
  Another Bio-Formats version can be tried without reinstalling: set `BIOFORMATS_JAR` to the path of a
  `bioformats_package.jar` (from downloads.openmicroscopy.org) before starting Python.
- **Step 3 (or step 2 in napari) sits at "loading the bud model" for minutes.** The first load of the bud-model weights
  after an install is slow (Windows scans the 93 MB file on its first read, CUDA starts up); the installer does one
  load at the end for that reason, and later loads take about 15 s. The napari panel shows how long it has been
  waiting. If it stays there for more than ten minutes, close napari and run step 3 again: it then loads the model
  before anything else used the GPU.
- **CUDA out of memory in step 2** (small GPU, e.g. 4 GB): set `"segmentation": {"tile": true}` in the config file
  (Omnipose on tiles) or `"use_gpu": false`; the error message says so too. See TUTORIAL.md, section 2.1.
- **Omnipose GUI** (optional, handy for finding segmentation settings): run `omnipose` from the command line.
