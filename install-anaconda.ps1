# buddy installer for Windows, for people who use Anaconda (without: install.bat). (Run from the Anaconda Prompt, in the buddy repo root)
#
#   powershell -ExecutionPolicy Bypass -File install-anaconda.ps1
#
# Optional args:
#   -NapariBuddyPath "..\napari-buddy"      path to the napari-buddy repo
#   -EnvName "buddy"                        conda env name
#   -CPU                                    do not install the GPU (CUDA) version of PyTorch
#
# An existing environment of that name is removed first, so the script can be run again after a failed install.
# Every package version comes from constraints\windows.txt, so every install gets the same packages.
# macOS / Linux: install-anaconda.sh (same steps). What the script does, and what to do when it fails: INSTALL.md.

param(
    [string]$NapariBuddyPath = "..\napari-buddy",
    [string]$EnvName = "buddy",
    [switch]$CPU          # add -CPU to skip the GPU version of PyTorch
)
$ErrorActionPreference = "Stop"

if (-not (Test-Path "pyproject.toml")) { throw "Run this from the buddy repo root (the folder with pyproject.toml)." }
if (-not (Get-Command conda -ErrorAction SilentlyContinue)) { throw "conda not found: run this in the Anaconda Prompt (INSTALL.md)." }

function Check($What) { if ($LASTEXITCODE -ne 0) { Write-Host "`nbuddy was NOT installed: $What failed (see the lines above)." -ForegroundColor Red; exit 1 } }

if ((conda env list) -match "^$EnvName\s") {
    Write-Host "==> Removing the existing conda environment '$EnvName'"
    conda env remove --name $EnvName -y
    Check "removing the old environment (is buddy, napari or Jupyter still open?)"
}

Write-Host "==> Creating conda environment '$EnvName' (Python 3.12, Java 11 for reading .vsi files, uv)"
conda create --name $EnvName --override-channels -c conda-forge python=3.12 openjdk=11 pip uv -y
Check "making the conda environment"

# the packages, Omnipose, napari-buddy and the models: the same steps as install.bat, with a check at the end
$Options = @("--napari-buddy", $NapariBuddyPath)
if ($CPU) { $Options += "--cpu" }
conda run --no-capture-output -n $EnvName python packaging/finish_install.py @Options
Check "the installation"

Write-Host ""
Write-Host "Done. Next steps:" -ForegroundColor Green
Write-Host "  conda activate $EnvName"
Write-Host "  python -m buddy                        # napari with the buddy pipeline panel"
Write-Host "  python -m notebook notebooks           # the analysis notebooks"
Write-Host "  pytest -m 'not slow'                   # fast tests (about a minute)"
