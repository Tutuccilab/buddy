#!/bin/sh
# build.sh - builds the desktop program: ./buddy (Linux) and ./buddy.exe (Windows, cross-compiled with mingw).
#   ./build.sh            both, when the compilers are there
#   ./build.sh linux      only ./buddy
#   ./build.sh windows    only ./buddy.exe
#   ./build.sh asan       ./buddy_asan: a Linux build that checks memory use while it runs (slow, for testing)
# Needs gcc with the X11 headers (libx11-dev), and x86_64-w64-mingw32-gcc for the Windows build. No other libraries.
set -e
cd "$(dirname "$0")"

# ---- the source files: add new ones here ---------------------------------------------------------------------------
# what everything uses
BASE="src/base.c src/image.c src/deflate.c src/json.c src/vsi.c src/imgproc.c"
# the window: toolkit, image canvas, the three panels (plat_x11.c and plat_win.c each compile to nothing on the other system)
UI="src/main.c src/icon_data.c src/intro.c src/intro_data.c src/app.c src/app_config.c src/app_pipeline.c src/app_tuning.c src/app_review.c src/live.c src/reel.c src/stage.c src/land.c src/check.c src/viewer.c src/view3d.c src/gl3d.c src/cells.c src/marks.c src/figure.c src/plots.c src/snake.c src/snake_rules.c src/bleach.c src/bleach_rules.c src/trend.c src/console.c src/console_py.c \
    src/ui.c src/ui_draw.c src/ui_dialog.c src/font.c src/font_data.c src/plat_x11.c src/plat_win.c"
# the analysis side of engine.h: engine_files.c (config, image list), engine.c + pipeline.c (the steps) and the parts
# they call. (src/engine_stub.c holds placeholders for a build of the window alone; it is not used.)
ENGINE="src/engine_files.c src/engine.c src/pipeline.c src/cli.c src/weights.c src/nn.c src/omnipose.c src/cleanup.c \
        src/buds.c src/rng.c src/spots.c src/glint.c src/align.c src/reading.c src/quant.c src/cuda.c src/cuda_ptx.c src/cuda_kernels.c"
# the inner loops of the networks, once per kind of processor; the right one is chosen when the program runs.
# Each needs its own compiler switches, so these three are compiled one by one (see kernels() below).
KERNELS="src/nn_sse.c:-O3 src/nn_avx2.c:-O3,-mavx2,-mfma src/nn_avx512.c:-O3,-mavx512f"
SOURCES=""
for f in $BASE $ENGINE $UI; do
    if [ -f "$f" ]; then SOURCES="$SOURCES $f"; else echo "build.sh: $f is not there (skipped)"; fi
done
# ---------------------------------------------------------------------------------------------------------------------

FLAGS="-std=gnu11 -O2 -g -Wall -Wextra -Wno-format-truncation -Wno-unused-parameter"
# Do not add -ffast-math or -march=native: the masks and spot tables are only the same as buddy's Python version with
# plain floating-point arithmetic (no fused multiply-add) in omnipose.c, buds.c, spots.c and align.c.
what="${1:-all}"

# kernels <compiler> <folder for the object files> [extra switches]: compiles $KERNELS, prints the object files
kernels() {
    cc="$1"; dir="$2"; shift 2
    mkdir -p "$dir"
    for k in $KERNELS; do
        f="${k%%:*}"; opts=$(echo "${k#*:}" | tr ',' ' ')
        o="$dir/$(basename "$f" .c).o"
        $cc -std=gnu11 -g $opts "$@" -c "$f" -o "$o" || exit 1
        printf '%s ' "$o"
    done
}

if [ "$what" = all ] || [ "$what" = linux ]; then
    echo "building ./buddy"
    K=$(kernels gcc build/linux)
    gcc $FLAGS -o buddy $SOURCES $K -lX11 -lm -lpthread -ldl
fi
if [ "$what" = asan ]; then
    echo "building ./buddy_asan"
    K=$(kernels gcc build/asan)
    gcc $FLAGS -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -o buddy_asan $SOURCES $K -lX11 -lm -lpthread -ldl
fi
if [ "$what" = all ] || [ "$what" = windows ]; then
    if command -v x86_64-w64-mingw32-gcc >/dev/null 2>&1; then
        echo "building ./buddy.exe"
        K=$(kernels x86_64-w64-mingw32-gcc build/windows -Wa,-muse-unaligned-vector-move)
        # the icon of buddy.exe (assets/buddy.ico, made by tools/mkicon.py)
        ICON=
        if command -v x86_64-w64-mingw32-windres >/dev/null 2>&1; then
            x86_64-w64-mingw32-windres assets/buddy.rc -O coff -o build/windows/icon.o && ICON=build/windows/icon.o
        fi
        x86_64-w64-mingw32-gcc $FLAGS -Wa,-muse-unaligned-vector-move -static -mwindows -o buddy.exe $SOURCES $K $ICON \
            -lgdi32 -luser32 -lcomdlg32 -lshell32 -lole32
    else
        echo "build.sh: x86_64-w64-mingw32-gcc is not installed - buddy.exe not built"
        [ "$what" = windows ] && exit 1
    fi
fi
echo "done"
