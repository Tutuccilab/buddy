"""
Second half of the installation: everything that goes into the environment, made by pixi (pixi.toml: Python, Java, uv)
or by conda (install-anaconda.ps1 / .sh). All installers and `pixi run setup` run this; it uses only the standard
library, and stops with a message as soon as a step fails.

    1. PyTorch: the build with NVIDIA support when there is an NVIDIA graphics card, else the smaller processor build
    2. buddy with napari, Jupyter and the test tools; versions from constraints/<platform>.txt
    3. Omnipose, without its own dependency list (INSTALL.md -> Omnipose)
    4. napari-buddy: the folder next to this repository; downloaded from GitHub when it is not there
    5. the trained models (Omnipose, bud models), so that buddy works offline afterwards
    6. a check that everything imports, and that the models load
    7. --shortcut: buddy in the start menu / applications menu (Windows: also on the desktop)

It can be run again at any time; what is already there is kept.
"""
import argparse
import hashlib
import html
import http.client
import io
import os
import platform
import re
import shutil
import subprocess
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
PREFIX = Path(sys.prefix)
STAMP = PREFIX / "buddy-install.txt"
SYSTEM = {"Windows": "windows", "Linux": "linux", "Darwin": "macos"}[platform.system()]
CONSTRAINTS = REPO / "constraints" / f"{SYSTEM}.txt"
TORCH_INDEX = "https://download.pytorch.org/whl/"
WINDOWS_CUDA = "cu121"
PLUGIN_REPO = "https://github.com/Tutuccilab/napari-buddy"
NEEDED_GB = {"gpu": 10, "cpu": 4}     # measured on Windows: 6.6 and 3.4 GB, and 2.5 GB for the PyTorch download


def say(text):
    print(f"\n==> {text}", flush=True)


def run(*args):
    subprocess.run([str(a) for a in args], check=True)


def retry(function, attempts=4):
    """A dropped connection should not end the installation."""
    for attempt in range(1, attempts + 1):
        try:
            return function()
        except (OSError, EOFError, http.client.HTTPException, zipfile.BadZipFile) as e:
            if attempt == attempts:
                raise
            print(f"    {e}; trying again ({attempt + 1} of {attempts})", flush=True)
            time.sleep(5 * attempt)


def uv_install(*args):
    os.environ.setdefault("UV_HTTP_RETRIES", "8")
    run("uv", "pip", "install", "--python", sys.executable, *args)


def pinned(package):
    return re.search(rf"^{package}==(\S+)", CONSTRAINTS.read_text(encoding="utf-8"), re.M).group(1)


def installed(package):
    from importlib.metadata import PackageNotFoundError, version
    try:
        return version(package)
    except PackageNotFoundError:
        return None


def has_nvidia_card():
    exe = shutil.which("nvidia-smi")
    if not exe:
        return False
    try:
        return subprocess.run([exe, "-L"], capture_output=True, text=True, timeout=60).stdout.startswith("GPU ")
    except (OSError, subprocess.TimeoutExpired):
        return False


def fingerprint(plugin, gpu):
    """Changes when an installation step would do something else than last time."""
    h = hashlib.sha256(f"{gpu} {plugin}".encode())
    for f in (CONSTRAINTS, REPO / "pyproject.toml", plugin / "pyproject.toml", Path(__file__)):
        h.update(f.read_bytes() if f.exists() else b"")
    return h.hexdigest()


def big_download(url, path, sha256, attempts=6):
    """A large file, continued where it stopped: after a lost connection, and when the installer is run again."""
    for attempt in range(1, attempts + 1):
        have = path.stat().st_size if path.exists() else 0
        try:
            request = urllib.request.Request(url, headers={"Range": f"bytes={have}-"} if have else {})
            with urllib.request.urlopen(request, timeout=60) as r:
                if r.status != 206:
                    have = 0                                # the server starts from the beginning again
                total = have + int(r.headers["Content-Length"])
                if have:
                    print(f"    continuing at {have / 1e6:.0f} of {total / 1e6:.0f} MB", flush=True)
                shown = have * 20 // total
                with open(path, "ab" if have else "wb") as f:
                    while block := r.read(1 << 20):
                        f.write(block)
                        have += len(block)
                        if have * 20 // total > shown:      # a line for every 5 %
                            shown = have * 20 // total
                            print(f"    {shown * 5:3d} %  ({have / 1e6:.0f} of {total / 1e6:.0f} MB)", flush=True)
            if have < total:
                raise ConnectionError("the connection was lost")
            break
        except urllib.error.HTTPError as e:
            if e.code != 416:                               # 416: it was already complete
                raise
            break
        except OSError as e:
            if attempt == attempts:
                raise
            print(f"    {e}; trying again ({attempt} of {attempts - 1})", flush=True)
            time.sleep(5 * attempt)
    with open(path, "rb") as f:
        good = hashlib.file_digest(f, "sha256").hexdigest() == sha256
    if not good:
        path.unlink()
        raise OSError(f"the download of {path.name} is damaged")


def torch_wheel(index, version):
    """(address, sha256) of the PyTorch file for this computer, from the index page; None when it is not found."""
    system = "win_amd64" if SYSTEM == "windows" else "(?:many)?linux[a-z0-9_]*x86_64"
    python = f"cp{sys.version_info.major}{sys.version_info.minor}"
    file = rf"torch-{re.escape(version)}-{python}-{python}-{system}\.whl"
    with urllib.request.urlopen(f"{index}/torch/", timeout=60) as r:
        for link in re.findall(r'href="([^"]+)"', r.read().decode()):
            address, _, digest = html.unescape(link).partition("#sha256=")
            if digest and re.fullmatch(file, urllib.parse.unquote(address.rsplit("/", 1)[-1])):
                return urllib.parse.urljoin(f"{index}/torch/", address), digest
    return None


def install_torch(gpu):
    """The right build of the pinned version. Linux with a card: the normal PyPI package, step 2 installs it."""
    if SYSTEM == "macos" or (SYSTEM == "linux" and gpu):
        if "+cpu" in (installed("torch") or ""):       # a card since the last installation
            run("uv", "pip", "uninstall", "--python", sys.executable, "torch", "torchvision")
        return
    build = WINDOWS_CUDA if gpu else "cpu"
    wanted = {p: f"{pinned(p)}+{build}" for p in ("torch", "torchvision")}
    if all(installed(p) == v for p, v in wanted.items()):
        return
    say(f"PyTorch for {'your NVIDIA graphics card (2.5 GB, the longest step)' if gpu else 'the processor'}")
    index = TORCH_INDEX + build
    found = torch_wheel(index, wanted["torch"])
    if found:
        file = PREFIX / urllib.parse.unquote(found[0].rsplit("/", 1)[-1])
        big_download(found[0], file, found[1])
        uv_install("--no-deps", file)
        file.unlink()
    else:
        uv_install("--no-deps", "--index-url", index, f"torch=={wanted['torch']}")
    uv_install("--no-deps", "--index-url", index, f"torchvision=={wanted['torchvision']}")


def get_plugin(plugin, update=False):
    there = (plugin / "pyproject.toml").exists()
    if there and not update:
        return
    say(f"Downloading napari-buddy to {plugin}")
    if (REPO / ".git").exists() and shutil.which("git"):
        run("git", "clone", PLUGIN_REPO, plugin)
        return

    def fetch():
        with urllib.request.urlopen(f"{PLUGIN_REPO}/archive/refs/heads/main.zip", timeout=60) as r:
            return zipfile.ZipFile(io.BytesIO(r.read()))
    archive = retry(fetch)
    unpacked, old = (plugin.with_name(plugin.name + end) for end in ("-download", "-previous"))
    shutil.rmtree(unpacked, ignore_errors=True)
    archive.extractall(unpacked)
    if there:
        shutil.rmtree(old, ignore_errors=True)
        plugin.rename(old)
    next(unpacked.iterdir()).rename(plugin)
    unpacked.rmdir()


def download(url, path):
    """Through a temporary name, so an interrupted download never looks like a finished one."""
    if path.exists():
        return
    print(f"    {path.name}", flush=True)
    path.parent.mkdir(parents=True, exist_ok=True)
    part = path.with_name(path.name + ".part")

    def fetch():
        with urllib.request.urlopen(url, timeout=60) as r, open(part, "wb") as f:
            shutil.copyfileobj(r, f)
            size = r.headers.get("Content-Length")
            if size and f.tell() != int(size):
                raise OSError("the connection was lost")
    retry(fetch)
    part.replace(path)


def get_models(card_expected):
    """Runs in the finished environment (--models), after the packages are installed."""
    import logging
    print("    Starting PyTorch and Omnipose for the first time. This can take a few minutes, because the virus scanner\n"
          "    reads every new file once. Nothing is wrong; please wait...", flush=True)
    logging.disable(logging.WARNING)       # only errors: the packages' own lines ("Using CPU") mislead here
    from buddy.buds import bud_model
    from buddy.config import SEGMENTATION_DEFAULTS
    from buddy.segmentation import masks
    omnipose = masks.check_omnipose()
    print("    Omnipose and its models: for noncommercial use only (University of Washington licence,\n"
          "    https://github.com/kevinjohncutler/omnipose/blob/main/LICENSE)", flush=True)
    names = [SEGMENTATION_DEFAULTS["cell_model"], SEGMENTATION_DEFAULTS["nucleus_model"]]
    for name in names:
        file = f"{name}torch_0"
        download(f"{omnipose._MODEL_URL}/{file}", omnipose.MODEL_DIR / file)
    for model in bud_model.MODELS.values():
        download(bud_model.WEIGHTS_URL.format(file=model["file"]), Path(bud_model.DEFAULT_WEIGHTS_DIR) / model["file"])

    say("Checking the installation (the first start is slow)")
    import torch

    from buddy.reading.vsi import bioformats_version
    for name in names:
        print(f"    Omnipose model {name}", flush=True)
        omnipose.CellposeModel(gpu=torch.cuda.is_available(), model_type=name)
    # the first load after an installation can take minutes (virus scan, CUDA start-up); done here, buddy starts faster
    print("    bud model", flush=True)
    bud_model.BudModel.load("DIC_DAPI_only", use_gpu=True)
    print("    napari and Java", flush=True)
    import napari
    import napari_buddy  # noqa: F401
    card = torch.cuda.get_device_name(0) if torch.cuda.is_available() else "none, buddy uses the processor"
    print(f"    Bio-Formats {bioformats_version()} | napari {napari.__version__} | PyTorch {torch.__version__}\n"
          f"    graphics card: {card}", flush=True)
    if card_expected and not torch.cuda.is_available():
        print("\n    WARNING: this computer has an NVIDIA graphics card, but PyTorch cannot use it. buddy works, only slower.\n"
              "    Usually a newer NVIDIA driver helps (https://www.nvidia.com/drivers); then run the installer again.", flush=True)


def make_shortcut():
    if SYSTEM == "windows":
        # the start menu and the desktop as Windows reports them (the desktop may be in OneDrive)
        script = """
$shell = New-Object -ComObject WScript.Shell
foreach ($place in 'Programs', 'Desktop') {
    $link = $shell.CreateShortcut((Join-Path $shell.SpecialFolders.Item($place) 'buddy.lnk'))
    $link.TargetPath = $env:BUDDY_PYTHON
    $link.Arguments = '-P -m buddy'
    $link.WorkingDirectory = $env:USERPROFILE
    $link.IconLocation = $env:BUDDY_ICON
    $link.Description = 'buddy: mRNA counting in yeast cells'
    $link.Save()
}"""
        env = {**os.environ, "BUDDY_PYTHON": str(PREFIX / "pythonw.exe"), "BUDDY_ICON": str(REPO / "packaging" / "buddy.ico")}
        subprocess.run(["powershell", "-NoProfile", "-Command", script], check=True, env=env)
        print("    'buddy' is on your desktop and in the start menu")
    elif SYSTEM == "linux":
        folder = Path(os.environ.get("XDG_DATA_HOME") or Path.home() / ".local" / "share") / "applications"
        folder.mkdir(parents=True, exist_ok=True)
        (folder / "buddy.desktop").write_text(
            "[Desktop Entry]\nType=Application\nName=buddy\nComment=mRNA counting in yeast cells\n"
            f'Exec="{sys.executable}" -P -m buddy\nIcon={REPO / "packaging" / "buddy.png"}\n'
            "Terminal=false\nCategories=Science;\n", encoding="utf-8")
        print("    'buddy' is in your applications menu")
    else:
        command = Path.home() / "Applications" / "buddy.command"
        command.parent.mkdir(exist_ok=True)
        command.write_text(f'#!/bin/sh\nexec "{sys.executable}" -P -m buddy\n', encoding="utf-8")
        command.chmod(0o755)
        print(f"    start buddy with {command}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cpu", action="store_true", help="do not install the NVIDIA build of PyTorch")
    parser.add_argument("--napari-buddy", type=Path, default=REPO.parent / "napari-buddy", help="folder of napari-buddy")
    parser.add_argument("--update-napari-buddy", action="store_true", help="download the newest napari-buddy")
    parser.add_argument("--shortcut", action="store_true", help="add buddy to the start menu / applications menu")
    parser.add_argument("--if-needed", action="store_true", help="do nothing when the installation is up to date")
    parser.add_argument("--models", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--card-expected", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.models:
        return get_models(args.card_expected)

    old = STAMP.read_text(encoding="utf-8").splitlines() if STAMP.exists() else []
    # `pixi run buddy` later on keeps the choices of the installation
    cpu = args.cpu or (args.if_needed and "cpu" in old[1:2])
    plugin = args.napari_buddy.resolve()
    if args.if_needed and len(old) > 2 and args.napari_buddy == parser.get_default("napari_buddy"):
        plugin = Path(old[2])
    gpu = not cpu and SYSTEM != "macos" and has_nvidia_card()
    if args.if_needed and old and old[0] == fingerprint(plugin, gpu):
        return
    STAMP.unlink(missing_ok=True)

    need, free = NEEDED_GB["gpu" if gpu else "cpu"], shutil.disk_usage(PREFIX).free / 1e9
    if free < need and not installed("torch"):
        sys.exit(f"Not enough disk space: buddy needs about {need} GB, {free:.0f} GB is free on the disk of {REPO}.")

    get_plugin(plugin, args.update_napari_buddy)
    install_torch(gpu)
    say("buddy, napari, Jupyter and Omnipose")
    # one command for buddy and the plugin: the plugin asks for "buddy", which is not on PyPI
    uv_install("-c", CONSTRAINTS, "-e", f"{REPO}[test,napari,notebooks]", "-e", plugin)
    uv_install("--no-deps", f"omnipose=={pinned('omnipose')}")
    say("The trained models")
    run(sys.executable, "-W", "ignore", __file__, "--models", *(["--card-expected"] if gpu else []))
    if args.shortcut:
        say("Shortcut")
        make_shortcut()
    STAMP.write_text(f"{fingerprint(plugin, gpu)}\n{'cpu' if args.cpu or cpu else 'auto'}\n{plugin}\n", encoding="utf-8")


if __name__ == "__main__":
    try:
        main()
    except subprocess.CalledProcessError as e:
        sys.exit(f"\nThis step failed: {' '.join(map(str, e.cmd))[:300]}\nRun the installer again to continue where it "
                 "stopped. If it fails again: INSTALL.md -> Troubleshooting.")
    except OSError as e:
        sys.exit(f"\nThis step failed: {e}\nCheck the internet connection and the disk space, and run the installer again to "
                 "continue where it stopped.")
