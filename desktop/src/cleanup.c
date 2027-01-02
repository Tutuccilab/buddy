/* cleanup.c - see cleanup.h */
#include "cleanup.h"
#include "imgproc.h"

void clean_up_masks(i32 *cells, i32 *nuclei, int h, int w, CleanUp *c)
{
    size_t n = (size_t)h * (size_t)w;
    i32 mc = max_label(cells, n), mn = max_label(nuclei, n);
    i32 *area = NEW(i32, (size_t)mc + 1);
    u8 *has_dapi = NEW(u8, (size_t)mc + 1), *drop = NEW(u8, (size_t)mc + 1);
    for (size_t i = 0; i < n; i++) if (cells[i] > 0) { area[cells[i]]++; if (nuclei[i]) has_dapi[cells[i]] = 1; }
    c->without_dapi = c->too_small = c->edge_cells_removed = c->nuclei_without_cell = 0;
    for (i32 l = 1; l <= mc; l++) {
        if (!area[l]) continue;
        if (!has_dapi[l]) { drop[l] = 1; c->without_dapi++; }
        else if (area[l] < c->min_cell_area) { drop[l] = 1; c->too_small++; }
    }
    for (size_t i = 0; i < n; i++) if (cells[i] > 0 && drop[cells[i]]) cells[i] = 0;
    if (c->remove_edge_cells) {
        memset(drop, 0, (size_t)mc + 1);
        for (size_t i = 0; i < n; i++) if (cells[i] > 0) drop[cells[i]] = 1;       /* 1 = present before */
        clear_border(cells, h, w);
        for (size_t i = 0; i < n; i++) if (cells[i] > 0) drop[cells[i]] = 2;       /* 2 = still present */
        for (i32 l = 1; l <= mc; l++) c->edge_cells_removed += drop[l] == 1;
    }
    u8 *seen = NEW(u8, (size_t)mn + 1);                                            /* 1 = exists, 2 = lies on a cell */
    for (size_t i = 0; i < n; i++) if (nuclei[i] > 0) { if (cells[i] > 0) seen[nuclei[i]] = 2; else if (!seen[nuclei[i]]) seen[nuclei[i]] = 1; }
    for (i32 l = 1; l <= mn; l++) c->nuclei_without_cell += seen[l] == 1;
    for (size_t i = 0; i < n; i++) if (nuclei[i] > 0 && seen[nuclei[i]] == 1) nuclei[i] = 0;
    if (c->expand_px) {
        i32 *grown = NEW_RAW(i32, n);
        expand_labels(cells, h, w, c->expand_px, grown);
        memcpy(cells, grown, n * sizeof(i32));
        mem_free(grown);
    }
    mem_free(area); mem_free(has_dapi); mem_free(drop); mem_free(seen);
}

void left_out_objects(const i32 *raw, const i32 *cells, int h, int w, int min_cell_area, i32 *out)
{
    size_t n = (size_t)h * (size_t)w;
    i32 top = max_label(raw, n);
    i32 *area = NEW(i32, (size_t)top + 1);
    u8 *drop = NEW(u8, (size_t)top + 1);
    for (size_t i = 0; i < n; i++) {
        size_t y = i / (size_t)w, x = i % (size_t)w;
        if (cells[i] > 0 && cells[i] <= top) drop[cells[i]] = 1;
        if (raw[i] <= 0) continue;
        area[raw[i]]++;
        if (y == 0 || x == 0 || y == (size_t)h - 1 || x == (size_t)w - 1) drop[raw[i]] = 1;
    }
    for (size_t i = 0; i < n; i++) out[i] = raw[i] > 0 && !drop[raw[i]] && area[raw[i]] >= min_cell_area ? raw[i] : 0;
    mem_free(area); mem_free(drop);
}

Arr labels_arr(const i32 *labels, int h, int w)
{
    size_t n = (size_t)h * (size_t)w;
    i32 m = max_label(labels, n);
    Arr a = arr_new(m <= 255 ? U8 : m <= 65535 ? U16 : U32, 1, h, w);
    for (size_t i = 0; i < n; i++) {
        if (a.type == U8) ((u8 *)a.p)[i] = (u8)labels[i];
        else if (a.type == U16) ((u16 *)a.p)[i] = (u16)labels[i];
        else ((u32 *)a.p)[i] = (u32)labels[i];
    }
    return a;
}

i32 *labels_from(Arr a)
{
    size_t n = arr_count(a);
    i32 *v = NEW_RAW(i32, n ? n : 1);
    for (size_t i = 0; i < n; i++) v[i] = (i32)arr_get(a, i);
    return v;
}
