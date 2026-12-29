#!/usr/bin/env bash
# buddy installer for Linux and macOS (Apple Silicon):  bash install.sh
# Nothing else is needed (no Anaconda, no Git, no administrator rights). Windows: install.bat (same steps).
#
#   --cpu                    do not install the NVIDIA build of PyTorch
#   --folder DIR             where to install (default: ~/buddy-app)
#   --napari-buddy DIR       the napari-buddy folder (default: next to this one; downloaded when it is not there)
#
# In a git clone buddy is installed in the clone itself, so changes to the code work at once. Unpacked from a zip it
# is first copied to the buddy-app folder, so the download can be deleted. Running it again updates or repairs.
# 1. pixi (one program, a fixed version) makes the environment with Python and Java (pixi.toml, pixi.lock)
# 2. packaging/finish_install.py installs the Python packages (constraints/<platform>.txt) and the models
set -euo pipefail

PIXI_VERSION=0.87.0
case "$(uname -s)-$(uname -m)" in
    Linux-x86_64) PIXI_FILE=pixi-x86_64-unknown-linux-musl; PIXI_SHA256=8b101f60fcd7a3792e5788f92477f9e5d77ab7aa57f30ab25e244fbf7bac6aa7 ;;
    Darwin-arm64) PIXI_FILE=pixi-aarch64-apple-darwin;      PIXI_SHA256=7883851c1e442d13745b3a1c83c18a760869e55519e6e85177c359faf48d29f1 ;;
    *) echo "buddy runs on Linux (x86_64), Macs with Apple Silicon and Windows, not on $(uname -s) $(uname -m)." >&2; exit 1 ;;
esac

retry() {     # a dropped connection should not end the installation
    local attempt
    for attempt in 1 2 3; do
        if "$@"; then return 0; fi
        echo "    That did not work; trying again in $((5 * attempt)) seconds ($((attempt + 1)) of 4)..."
        sleep $((5 * attempt))
    done
    "$@"
}

SOURCE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
FOLDER="${HOME}/buddy-app"
[ -e "$(dirname "${SOURCE}")/installed-by-buddy.txt" ] && FOLDER="$(dirname "${SOURCE}")"     # started from an installed copy
PLUGIN="$(dirname "${SOURCE}")/napari-buddy"
OPTIONS=(--shortcut)
while [ $# -gt 0 ]; do
    case "$1" in
        --cpu)          OPTIONS+=(--cpu); shift ;;
        --folder)       FOLDER="$2"; shift 2 ;;
        --napari-buddy) PLUGIN="$2"; shift 2 ;;
        *)              echo "unknown option $1 (see the first lines of install.sh)" >&2; exit 1 ;;
    esac
done
trap 'echo; echo "buddy was not installed. You can simply run the installer again. Help: INSTALL.md -> Troubleshooting." >&2' ERR

copy_version() {   # from, to, previous
    # the new version goes next to the old one first; the environment and the downloaded models move over, and the
    # rest of the old version (perhaps with your own notebooks and config files) is kept in "previous"
    local new="$2.new" old keep
    rm -rf "${new}"
    cp -R "$1" "${new}"
    if [ -e "$2" ]; then
        mkdir -p "$3"
        old="$3/$(basename "$2")"
        mv "$2" "${old}"
        for keep in .pixi .tools; do
            if [ -e "${old}/${keep}" ]; then mv "${old}/${keep}" "${new}/${keep}"; fi
        done
        if [ -d "${old}/buddy/models" ]; then find "${old}/buddy/models" -name '*.pt' -exec mv {} "${new}/buddy/models/" \; ; fi
    fi
    mv "${new}" "$2"
}

APP="${SOURCE}"
if [ ! -e "${SOURCE}/.git" ]; then
    mkdir -p "${FOLDER}"
    FOLDER="$(cd "${FOLDER}" && pwd)"
    APP="${FOLDER}/buddy"
    MARKER="${FOLDER}/installed-by-buddy.txt"
    if [ -n "$(ls -A "${FOLDER}")" ] && [ ! -e "${MARKER}" ]; then
        echo "${FOLDER} already exists and was not made by this installer. Choose another folder with --folder." >&2
        exit 1
    fi
    if [ "${SOURCE}" != "${APP}" ]; then
        echo "==> Copying buddy to ${FOLDER}"
        echo "Made by buddy's installer. To uninstall buddy: delete this folder and the buddy shortcut." > "${MARKER}"
        PREVIOUS="${FOLDER}/previous-$(date +%Y%m%d-%H%M%S)"
        copy_version "${SOURCE}" "${APP}" "${PREVIOUS}"
        if [ -e "${PLUGIN}/pyproject.toml" ]; then copy_version "${PLUGIN}" "${FOLDER}/napari-buddy" "${PREVIOUS}"
        else OPTIONS+=(--update-napari-buddy); fi     # the zip of GitHub has buddy only
        PLUGIN="${FOLDER}/napari-buddy"
    fi
    # everything in one folder, so deleting it removes everything
    export PIXI_CACHE_DIR="${FOLDER}/cache/pixi" UV_CACHE_DIR="${FOLDER}/cache/uv"
fi

# packages are unpacked in TMPDIR; on some Linux machines /tmp is too small or not executable
export TMPDIR="${APP}/.tools/tmp"
mkdir -p "${TMPDIR}"

PIXI="${APP}/.tools/pixi-${PIXI_VERSION}/pixi"
if [ ! -x "${PIXI}" ]; then
    echo "==> Downloading pixi ${PIXI_VERSION}"
    mkdir -p "$(dirname "${PIXI}")"
    URL="https://github.com/prefix-dev/pixi/releases/download/v${PIXI_VERSION}/${PIXI_FILE}.tar.gz"
    if command -v curl >/dev/null 2>&1; then retry curl -fsSL -o "${PIXI}.tar.gz" "${URL}"
    else retry wget -q -O "${PIXI}.tar.gz" "${URL}"; fi
    if command -v sha256sum >/dev/null 2>&1; then SUM=$(sha256sum "${PIXI}.tar.gz"); else SUM=$(shasum -a 256 "${PIXI}.tar.gz"); fi
    if [ "${SUM%% *}" != "${PIXI_SHA256}" ]; then
        rm "${PIXI}.tar.gz"; echo "The download of pixi is damaged; please try again." >&2; exit 1
    fi
    tar -xzf "${PIXI}.tar.gz" -C "$(dirname "${PIXI}")"
    rm "${PIXI}.tar.gz"
fi

echo "==> Python and Java"
retry "${PIXI}" install --locked --manifest-path "${APP}/pixi.toml"
"${PIXI}" run --locked --manifest-path "${APP}/pixi.toml" python "${APP}/packaging/finish_install.py" --napari-buddy "${PLUGIN}" "${OPTIONS[@]}"
rm -rf "${TMPDIR}"

echo
echo "Done. Start 'buddy' from your applications menu, or with: ${APP}/.pixi/envs/default/bin/python -P -m buddy"
