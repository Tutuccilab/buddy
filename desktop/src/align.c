/* align.c - the shift between the DIC frame and the fluorescence frame, from the spots and the cell masks. */
#include "align.h"
#include "imgproc.h"
#include "rng.h"
#include <math.h>

/* sums must round as in NumPy (see spots.c) */
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

AlignSettings align_defaults(void)
{
    AlignSettings s = { 4000, 200, 20, 50, 0 };
    return s;
}

/* np.sum: neighbours added in pairs (8 running sums per block of 128), blocks of 8192 one after the other */
static double pair_sum(const double *a, size_t n)
{
    if (n < 8) {
        double r = 0;
        for (size_t i = 0; i < n; i++) r += a[i];
        return r;
    }
    if (n <= 128) {
        double r[8];
        size_t i;
        for (i = 0; i < 8; i++) r[i] = a[i];
        for (i = 8; i < n - n % 8; i += 8) for (int j = 0; j < 8; j++) r[j] += a[i + (size_t)j];
        double res = ((r[0] + r[1]) + (r[2] + r[3])) + ((r[4] + r[5]) + (r[6] + r[7]));
        for (; i < n; i++) res += a[i];
        return res;
    }
    size_t half = n / 2;
    half -= half % 8;
    return pair_sum(a, half) + pair_sum(a + half, n - half);
}

static double numpy_sum(const double *a, size_t n)
{
    double r = 0;
    for (size_t i = 0; i < n; i += 8192) r += pair_sum(a + i, MIN((size_t)8192, n - i));
    return r;
}

static void need_plane(Arr a, const char *what)
{
    if (!a.p || a.d != 1 || a.h < 1 || a.w < 1) fail("alignment: %s must be one image plane", what);
}

/* alignment.build_distance_map: scipy.ndimage.distance_transform_edt of the background, clipped */
double *distance_map(Arr masks, double cutoff)
{
    need_plane(masks, "the cell mask");
    int h = masks.h, w = masks.w;
    size_t n = (size_t)h * (size_t)w;
    u8 *background = NEW_RAW(u8, n);
    i32 *nearest = NEW_RAW(i32, n);
    for (size_t i = 0; i < n; i++) background[i] = !(arr_get(masks, i) > 0);
    edt(background, h, w, NULL, nearest);
    double *dist = NEW_RAW(double, n);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        size_t i = (size_t)y * (size_t)w + (size_t)x;
        /* without any cell SciPy measures from the pixel above the top-left corner */
        double dy = nearest[i] < 0 ? y + 1 : y - nearest[i] / w, dx = nearest[i] < 0 ? x : x - nearest[i] % w;
        dist[i] = fmin(sqrt(dy * dy + dx * dx), cutoff);
    }
    mem_free(background); mem_free(nearest);
    return dist;
}

typedef struct { const i64 *v; int n, cols; const double *dist; int h, w; double *values; } Scorer;

/* alignment.score_shift */
static double score(const Scorer *s, int dy, int dx)
{
    size_t k = 0;
    for (int i = 0; i < s->n; i++) {
        i64 y = s->v[(size_t)i * (size_t)s->cols + 1] + dy, x = s->v[(size_t)i * (size_t)s->cols + 2] + dx;
        if (y >= 0 && y < s->h && x >= 0 && x < s->w) s->values[k++] = s->dist[(size_t)y * (size_t)s->w + (size_t)x];
    }
    /* A shift that moves more than a quarter of the spots out of the image is not allowed: on a small image a large
       shift would leave a few spots that happen to lie in a cell, and score perfectly. */
    if (!k || 4 * (i64)k < 3 * (i64)s->n) return -INFINITY;
    return -(numpy_sum(s->values, k) / (double)k);
}

double shift_score(Table spots, const double *dist, int h, int w, int dy, int dx)
{
    if (spots.n > 0 && spots.cols < 3) fail("alignment: the spots need the columns z, y, x");
    Scorer s = { spots.v, spots.n, spots.cols, dist, h, w, NEW_RAW(double, MAX(spots.n, 1)) };
    double r = score(&s, dy, dx);
    mem_free(s.values);
    return r;
}

/* alignment.estimate_alignment_shift = monte_carlo_align + refine_shift */
void estimate_shift(Table spots, Arr masks, const AlignSettings *a, int mask_shift[2], int spot_shift[2])
{
    if (spots.n > 0 && spots.cols < 3) fail("alignment: the spots need the columns z, y, x");
    double *dist = distance_map(masks, a->cutoff);
    Scorer s = { spots.v, spots.n, spots.cols, dist, masks.h, masks.w, NEW_RAW(double, MAX(spots.n, 1)) };

    /* random shifts; the first of the best ones is kept */
    Pcg random;
    pcg_seed(&random, a->seed);
    int best[2] = { 0, 0 };
    double best_score = -INFINITY;
    for (int i = 0; i < a->n_iter; i++) {
        int dy = (int)pcg_integers(&random, -(i64)a->max_shift, (i64)a->max_shift + 1);
        int dx = (int)pcg_integers(&random, -(i64)a->max_shift, (i64)a->max_shift + 1);
        double v = score(&s, dy, dx);
        if (v > best_score) { best_score = v; best[0] = dy; best[1] = dx; }
    }

    /* every shift around it */
    int from[2] = { best[0], best[1] };
    best_score = score(&s, from[0], from[1]);
    for (int dy = from[0] - a->radius; dy <= from[0] + a->radius; dy++) for (int dx = from[1] - a->radius; dx <= from[1] + a->radius; dx++) {
        double v = score(&s, dy, dx);
        if (v > best_score) { best_score = v; best[0] = dy; best[1] = dx; }
    }
    spot_shift[0] = best[0]; spot_shift[1] = best[1];
    mask_shift[0] = -best[0]; mask_shift[1] = -best[1];
    mem_free(dist); mem_free(s.values);
}

Arr pad_image(Arr a, int h, int w)
{
    need_plane(a, "an image to pad");
    Arr out = arr_new(a.type, 1, h, w);
    size_t size = (size_t)type_size(a.type);
    int rows = MIN(a.h, h), cols = MIN(a.w, w);
    for (int y = 0; y < rows; y++)
        memcpy((char *)out.p + (size_t)y * (size_t)w * size, (char *)a.p + (size_t)y * (size_t)a.w * size, (size_t)cols * size);
    return out;
}

Arr shift_image(Arr a, int dy, int dx)
{
    need_plane(a, "an image to move");
    Arr out = arr_new(a.type, 1, a.h, a.w);
    size_t size = (size_t)type_size(a.type);
    int x0 = MAX(0, dx), x1 = MIN(a.w, a.w + dx);                 /* columns of the result that get a pixel */
    if (x1 <= x0) return out;
    for (int y = MAX(0, dy); y < MIN(a.h, a.h + dy); y++)
        memcpy((char *)out.p + ((size_t)y * (size_t)a.w + (size_t)x0) * size,
               (char *)a.p + ((size_t)(y - dy) * (size_t)a.w + (size_t)(x0 - dx)) * size, (size_t)(x1 - x0) * size);
    return out;
}

static Arr read_plane(const char *path)
{
    Arr a = tiff_read(path);
    if (a.d != 1) fail("alignment: %s has %d planes, one was expected", path, a.d);
    return a;
}

/* reads an image, moves it on the canvas and writes it back */
static void move_file(const char *path, int h, int w, int dy, int dx)
{
    Arr a = read_plane(path), padded = pad_image(a, h, w), moved = shift_image(padded, dy, dx);
    tiff_write(path, moved, NULL);
    arr_free(&a); arr_free(&padded); arr_free(&moved);
}

bool align_image(const AlignFiles *f, Table spots, const Alignment *previous, bool overwrite_corrected,
                 const AlignSettings *s, Alignment *record, Arr *aligned_masks, Arr *aligned_dic)
{
    if (aligned_masks) memset(aligned_masks, 0, sizeof *aligned_masks);
    if (aligned_dic) memset(aligned_dic, 0, sizeof *aligned_dic);
    if (spots.n && spots.cols < 3) fail("alignment: the spots need the columns z, y, x");
    if (!file_exists(f->cell_masks)) { log_line("..no cell masks found, skipping alignment"); return false; }
    Arr cells = read_plane(f->cell_masks), dic = { U8, 0, 0, 0, NULL };
    bool has_dic = f->dic && file_exists(f->dic);
    if (has_dic) dic = read_plane(f->dic);

    /* one canvas for all, so that every spot lies on every image */
    i64 max_y = 0, max_x = 0;
    for (int i = 0; i < spots.n; i++) {
        max_y = MAX(max_y, spots.v[(size_t)i * (size_t)spots.cols + 1]);
        max_x = MAX(max_x, spots.v[(size_t)i * (size_t)spots.cols + 2]);
    }
    int h = (int)MAX((i64)MAX(cells.h, has_dic ? dic.h : 0), max_y + 1), w = (int)MAX((i64)MAX(cells.w, has_dic ? dic.w : 0), max_x + 1);
    Arr padded = pad_image(cells, h, w);
    arr_free(&cells);

    Alignment r;
    memset(&r, 0, sizeof r);
    if (!spots.n) {
        /* an image without any spot, such as a control without probes: its cells count too, with 0 RNAs. There is nothing to
           find a shift with, so the one of an earlier run stays, or none */
        if (previous) { memcpy(r.mask_shift, previous->mask_shift, sizeof r.mask_shift); memcpy(r.spot_shift, previous->spot_shift, sizeof r.spot_shift); }
        log_line("..no spots found in any channel: the masks can't be aligned, the cells are counted with 0 spots");
    } else if (f->shift_masks && file_exists(f->shift_masks)) {
        /* spots of cells that the clean-up removed (at the edge, without a nucleus) pull the shift off: with every cell in
           the masks each spot has its cell */
        Arr every = read_plane(f->shift_masks), every_padded = pad_image(every, MAX(h, every.h), MAX(w, every.w));
        estimate_shift(spots, every_padded, s, r.mask_shift, r.spot_shift);
        arr_free(&every); arr_free(&every_padded);
        log_line("..shift found with the cells in %s", path_name(f->shift_masks));
    } else estimate_shift(spots, padded, s, r.mask_shift, r.spot_shift);
    int dy = r.mask_shift[0], dx = r.mask_shift[1];
    log_line("..spots->mask shift (%d, %d), applying (dy=%d, dx=%d) to DIC + cell masks (cell mask source: pp)", r.spot_shift[0], r.spot_shift[1], dy, dx);
    r.target_h = h; r.target_w = w; r.n_spots = spots.n; r.from_pp = true;

    Arr moved = shift_image(padded, dy, dx);
    arr_free(&padded);
    tiff_write(f->aligned_cell_masks, moved, NULL);
    if (has_dic) {
        Arr dic_padded = pad_image(dic, h, w), dic_moved = shift_image(dic_padded, dy, dx);
        tiff_write(f->aligned_dic, dic_moved, NULL);
        arr_free(&dic); arr_free(&dic_padded);
        if (aligned_dic) *aligned_dic = dic_moved; else arr_free(&dic_moved);
    }

    if (overwrite_corrected) {
        /* corrected/ masks are what the spots are counted with; existing ones were perhaps corrected by hand */
        const char *dst = f->corrected_cells;
        char *dir = path_dir(dst);
        make_dirs(dir);
        mem_free(dir);
        if (!file_exists(dst)) {
            tiff_write(dst, moved, NULL);
            log_line("..wrote aligned cell masks to corrected/");
        } else if (previous && previous->from_pp) {
            int ddy = dy - previous->mask_shift[0], ddx = dx - previous->mask_shift[1];
            if (ddy || ddx) {
                move_file(dst, h, w, ddy, ddx);
                log_line("..moved corrected cell masks by the change in shift (%d, %d)", ddy, ddx);
            } else log_line("..corrected cell masks already aligned, left as they are");
        } else if (!previous) {
            move_file(dst, h, w, dy, dx);
            log_line("..shifted existing corrected cell masks into the fluorescence frame");
        } else {
            log_line("..%s was aligned by an older buddy version (shift relative to earlier corrected masks) - left as it is; "
                     "delete it to rebuild it from the Omnipose masks", path_name(dst));
        }
    }
    if (record) *record = r;
    if (aligned_masks) *aligned_masks = moved; else arr_free(&moved);
    return true;
}
