# Running something on the graphics card

Short notes for adding a network or a filter to the card code. The details are in the comments of the files named here.

## The pieces

- `src/cuda.c` talks to the NVIDIA driver (`nvcuda.dll` / `libcuda.so.1`) directly. No CUDA toolkit is needed to build
  or to run. `cuda_start()` finds a card, loads the kernels and runs a self-test against the processor.
- `src/cuda_kernels.c` holds the kernels as plain C. `tools/make_ptx.sh` compiles it with clang to PTX text in
  `src/cuda_ptx.c`. Run it after every change of `cuda_kernels.c` or `cuda_kernels.h`, and commit `cuda_ptx.c`.
- `tests/cuda_emu.c` is a driver that runs the same kernels on the processor, so everything can be checked without a
  card: `gcc -O3 -march=native -ffp-contract=off -shared -fPIC tests/cuda_emu.c -o libcuda_emu.so -lpthread -lm`, then
  start the program with `BUDDY_CUDA_LIB=./libcuda_emu.so`. It is slow (seconds per small image).

## A network

A network is a list of operations (`Net`, `Op` in `src/nn.h`), built from a weights file as `net_omnipose` and `net_bud`
in `src/nn.c` do. `nn_run()` sends it to the card when `use_gpu` is on and a card was found, else to the processor;
`cuda_run()` returning false always means "the processor does it".

- A new network that only uses the existing kinds of operation needs no card code at all: write its `net_...` function.
- A new kind of operation needs four things: the processor version in `nn.c`, a kernel in `cuda_kernels.c`, its name in
  `CUDA_KERNELS` (`cuda_kernels.h`), and its line in `run_op`, `threads_for` and `nn_out_size`. Add it to the self-test
  in `cuda.c` (`self_test`), which compares card and processor at the start.
- Every kernel has the same 16 parameters (`CUDA_PARAMS`). Feature maps are float, image x row x column x channel.
- Network results on the card differ from the processor by rounding (about 1e-5 on the outputs), because sums are made
  in another order. That is accepted for the networks, not for the filters below.

### Stacks (Glint)

`OP_CONV3`, `OP_POOL3`, `OP_JOIN3` and `OP_SUM3` work on stacks: one map with the planes below each other (height = planes x
rows), stored channel by channel. The batch stays "one image = one tile". `card_net` in `src/glint.c` builds the network and `card_run`
fills in the number of planes and the part of the tile that is kept. The versions of these operations in `nn.c` are
plain loops, only there to check the card; without a card Glint uses its own faster code (`unet`). The first
version of the convolution (direct sums, channels last) took 80 ms per tile on an RTX 3070 Laptop, slower than its
processor: neighbouring threads read values far apart, so nearly every read left the cache. Now it is Winograd in three
kernels (`k_wino_in`, `k_wino_mul`, `k_wino_out`) with neighbouring threads reading neighbouring values. The log gives
the seconds per operation. Check:
`tests/check_glint.c` with `card` as the last word compares scores, positions, cut and spots of both ways.

## Launch sizes

Windows resets the graphics driver when one launch keeps the card busy for 2 seconds. The convolution is therefore cut
into launches of a limited number of multiplications. The size adapts: it starts at 2^30, doubles up to 2^32 while a
full launch takes under 0.1 s and halves above 0.3 s. Too small is slow as well: 2^27 left most of an RTX 3070 idle.
Keep any new long-running kernel under about half a second per launch on a slow card.

`buddy --gpu-timing [crops size]` times the convolution variants and launch sizes on the bud network and writes
`buddy_gpu_timing.txt`. `--large-launches` adds 2^34 and the two 16-channel variants; do not use that on a computer
someone is working on. On an RTX 3070 Laptop the default (8 channels per thread, by tile, launches of 2^32) was the
fastest: 0.35 s for 16 crops against 2.1 s on the processor and 1.9 s with launches of 2^27; the 16-channel variants
were 10 to 30 times slower.

## Filters that must match the processor exactly

The background and LoG filter of the spot detection run on the card when `gpu_spot_detection` is true (`cuda_filter` in
`cuda.c`, kernels `k_s_...`). Their results are the same as on the processor, bit for bit. What makes that hold:

- doubles, and the same sums in the same order as `spots.c`;
- `#pragma clang fp contract(off)` before those kernels, so that a multiplication and an addition are never merged
  (check `cuda_ptx.c`: those kernels must contain no `fma`);
- `card_agrees` in `spots.c` runs a small stack through card and processor before the card is trusted and compares the
  sums as doubles. When they differ, the processor does the work and the log says so.

A new detection method on the card should follow the same pattern if its results have to be identical: a processor
version first, the card version with the same order of operations, and a comparison at run time with a fallback.

## Memory

The card's free memory is asked before work starts. Networks split the batch, filters take fewer rows per strip, and
when it still does not fit the processor does that piece. Nothing may assume a size of the card.
