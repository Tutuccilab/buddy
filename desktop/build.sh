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
UI="src/main.c src/app.c src/app_config.c src/app_pipeline.c src/app_tuning.c src/app_review.c src/viewer.c \
    src/ui.c src/ui_draw.c src/ui_dialog.c src/font.c src/font_data.c src/plat_x11.c src/plat_win.c"
# the analysis side of engine.h: engine_files.c is real and stays; engine_stub.c holds the placeholders.
# With the real engine: replace src/engine_stub.c by its files (pipeline.c, omnipose.c, spots.c, ...).
ENGINE="src/engine_files.c src/engine_stub.c"
SOURCES=""
for f in $BASE $UI $ENGINE; do
    if [ -f "$f" ]; then SOURCES="$SOURCES $f"; else echo "build.sh: $f is not there (skipped)"; fi
done
# ---------------------------------------------------------------------------------------------------------------------

FLAGS="-std=gnu11 -O2 -g -Wall -Wextra -Wno-format-truncation -Wno-unused-parameter"
what="${1:-all}"

if [ "$what" = all ] || [ "$what" = linux ]; then
    echo "building ./buddy"
    gcc $FLAGS -o buddy $SOURCES -lX11 -lm -lpthread
fi
if [ "$what" = asan ]; then
    echo "building ./buddy_asan"
    gcc $FLAGS -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -o buddy_asan $SOURCES -lX11 -lm -lpthread
fi
if [ "$what" = all ] || [ "$what" = windows ]; then
    if command -v x86_64-w64-mingw32-gcc >/dev/null 2>&1; then
        echo "building ./buddy.exe"
        x86_64-w64-mingw32-gcc $FLAGS -Wa,-muse-unaligned-vector-move -static -mwindows -o buddy.exe $SOURCES \
            -lgdi32 -luser32 -lcomdlg32 -lshell32 -lole32
    else
        echo "build.sh: x86_64-w64-mingw32-gcc is not installed - buddy.exe not built"
        [ "$what" = windows ] && exit 1
    fi
fi
echo "done"
