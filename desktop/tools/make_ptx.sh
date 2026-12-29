#!/bin/sh
# make_ptx.sh - compiles src/cuda_kernels.c for NVIDIA cards and writes the result, as text in a C file, to
# src/cuda_ptx.c. Only needed after a change of cuda_kernels.c or cuda_kernels.h; needs clang with the NVPTX target
# (the Ubuntu package "clang" has it). Run from anywhere:  sh tools/make_ptx.sh
set -e
cd "$(dirname "$0")/.."
tmp=$(mktemp)
trap 'rm -f "$tmp"' EXIT
# sm_50: cards from the GTX 750 / GTX 900 series on. No C library on the card: -ffreestanding.
clang --target=nvptx64-nvidia-cuda -march=sm_50 -O3 -ffreestanding -fno-math-errno -Wall -Wextra -S src/cuda_kernels.c -o "$tmp"

# every kernel must be there, and nothing may be left for a library to provide
for k in $(sed -n '/define CUDA_KERNELS/,/^$/p' src/cuda_kernels.h | grep -o 'K([a-z_0-9]*)' | sed 's/K(\(.*\))/\1/'); do
    grep -q "^\.visible \.entry $k($" "$tmp" || { echo "make_ptx: kernel $k is missing" >&2; exit 1; }
done
if grep -nE '\.extern|\.func|call\.uni|\.weak' "$tmp" >&2; then echo "make_ptx: the PTX needs something from outside" >&2; exit 1; fi
grep -q '^\.target sm_50$' "$tmp" || { echo "make_ptx: unexpected target" >&2; exit 1; }

{
    echo "/* cuda_ptx.c - made by tools/make_ptx.sh from cuda_kernels.c; do not change by hand."
    echo "   $(clang --version | head -1), $(grep '^\.version' "$tmp"), $(grep '^\.target' "$tmp") */"
    echo '#include "cuda_kernels.h"'
    echo 'const char cuda_ptx[] ='
    grep -v '^[[:space:]]*//' "$tmp" | sed -e 's/[[:space:]]*\/\/.*$//' -e '/^[[:space:]]*$/d' -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e 's/\t/ /g' -e 's/^/"/' -e 's/$/\\n"/'
    echo ';'
} > src/cuda_ptx.c
echo "src/cuda_ptx.c: $(grep -c '\.entry' "$tmp") kernels, $(grep '^\.version' "$tmp"), $(grep '^\.target' "$tmp")"
