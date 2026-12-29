#!/usr/bin/env bash
# buddy installer for macOS and Linux, for people who use Anaconda (without: install.sh). (Run in a Terminal, from the buddy repo root)
#
#   bash install-anaconda.sh [path-to-napari-buddy] [env-name] [auto|cpu]
#
# Defaults: napari-buddy path = ../napari-buddy, env name = buddy, GPU = auto (CUDA PyTorch when an NVIDIA GPU is found).
# An existing environment of that name is removed first, so the script can be run again after a failed install.
# Every package version comes from constraints/<platform>.txt, so every install gets the same packages.
# Windows: install-anaconda.ps1 (same steps). What the script does, and what to do when it fails: INSTALL.md.

set -euo pipefail

NAPARI_PATH="${1:-../napari-buddy}"
ENV_NAME="${2:-buddy}"
USE_GPU="${3:-auto}"     # auto | cpu

[ -f pyproject.toml ] || { echo "Run this from the buddy repo root (the folder with pyproject.toml)." >&2; exit 1; }
command -v conda >/dev/null 2>&1 || { echo "conda not found: install Miniconda or Anaconda first (INSTALL.md)." >&2; exit 1; }

trap 'echo; echo "buddy was NOT installed: the last step failed (see the lines above). Help: INSTALL.md -> Troubleshooting." >&2' ERR

# packages are unpacked in TMPDIR; on some Linux machines /tmp is too small or not executable
export TMPDIR="${HOME}/.cache/buddy-install-tmp"
mkdir -p "${TMPDIR}"

if conda env list | awk '{print $1}' | grep -qx "${ENV_NAME}"; then
    echo "==> Removing the existing conda environment '${ENV_NAME}'"
    conda env remove --name "${ENV_NAME}" -y
fi

echo "==> Creating conda environment '${ENV_NAME}' (Python 3.12, Java 11 for reading .vsi files, uv)"
conda create --name "${ENV_NAME}" --override-channels -c conda-forge python=3.12 openjdk=11 pip uv -y

# the packages, Omnipose, napari-buddy and the models: the same steps as install.sh, with a check at the end
OPTIONS=(--napari-buddy "${NAPARI_PATH}")
if [ "${USE_GPU}" = "cpu" ]; then OPTIONS+=(--cpu); fi
conda run --no-capture-output -n "${ENV_NAME}" python packaging/finish_install.py "${OPTIONS[@]}"
rm -rf "${TMPDIR}"

echo
echo "Done. Next steps:"
echo "  conda activate ${ENV_NAME}"
echo "  python -m buddy                        # napari with the buddy pipeline panel"
echo "  python -m notebook notebooks           # the analysis notebooks"
echo "  pytest -m 'not slow'                   # fast tests (about a minute)"
