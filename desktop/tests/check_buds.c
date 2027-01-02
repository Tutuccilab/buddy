/* check_buds model weights.pt DIC.tif DAPI.tif ASH.tif|- cells.tif out_prefix [rotation|- [left_out.tif]] : the bud model on one image
   check_buds tools cells.tif bud_masks.tif out_prefix : linking buds to mothers and merging them (bud_tools.py)
   check_buds max file.vsi channel out.tif : maximum projection of a .vsi channel as TIFF
   The images may be stacks; DAPI and ASH are projected. */
#include <stdio.h>
#include <stdlib.h>
#include "../src/buds.h"
#include "../src/cleanup.h"
#include "../src/vsi.h"
int main(int c, char **v) {
    if (c == 5 && str_eq(v[1], "max")) {
        Vsi *vs = vsi_open(v[2]);
        tiff_write(v[4], max_project(vsi_read(vs, atoi(v[3]))), NULL);
        return 0;
    }
    if (c == 5 && str_eq(v[1], "tools")) {
        Arr a = tiff_read(v[2]), b = tiff_read(v[3]);
        i32 *cells = labels_from(a);
        BudAssignment as = assign_buds_to_mothers(cells, b.p, a.h, a.w);
        i32 *merged = merge_buds_into_mothers(cells, &as, a.h, a.w);
        tiff_write(str_fmt("%sbud_labeled.tif", v[4]), labels_arr(as.bud_labeled, a.h, a.w), NULL);
        tiff_write(str_fmt("%sbud_cc.tif", v[4]), labels_arr(as.bud_cc, a.h, a.w), NULL);
        tiff_write(str_fmt("%smerged.tif", v[4]), labels_arr(merged, a.h, a.w), NULL);
        Buf t = {0};
        for (int i = 0; i < as.n; i++) buf_fmt(&t, "%d,%d,%d\n", i + 1, as.links[i].mother, as.links[i].own);
        file_write(str_fmt("%slinks.csv", v[4]), t.v ? t.v : "", t.n);
        u8 *seed = NEW(u8, (size_t)a.h * a.w);
        build_bud_seed(cells, a.h, a.w, 0.5, NULL, seed);
        Arr s = arr_new(U8, 1, a.h, a.w); memcpy(s.p, seed, (size_t)a.h * a.w);
        tiff_write(str_fmt("%sseed.tif", v[4]), s, NULL);
        return 0;
    }
    if (c < 8) return 2;
    BudModel m = bud_model_load(v[1], v[2]);
    if (c > 8 && !str_eq(v[8], "-")) m.dic_rotation = atoi(v[8]);
    Arr dic = arr_to(tiff_read(v[3]), F32), dapi = arr_to(max_project(tiff_read(v[4])), F32), ash = {0}, cm = tiff_read(v[6]);
    if (m.uses_ash) ash = arr_to(max_project(tiff_read(v[5])), F32);
    i32 *cells = labels_from(cm);
    i32 *left_out = c > 9 ? labels_from(tiff_read(v[9])) : NULL;
    double t = now();
    BudResult r = buds_classify(&m, dic.p, dic.h, dic.w, dapi.p, dapi.h, dapi.w, ash.p, ash.h, ash.w, cells, left_out, cm.h, cm.w);
    printf("%s: %d cells, %d pairs, %d flags, rotation %d, light %.17g %.17g %d, %.2fs (%s)\n", m.name, r.n_cells, r.n_pairs, r.n_flags,
           r.rotation, r.light_angle, r.light_consistency, r.light_cells, now() - t, nn_backend());
    buds_write_csv(&r, str_fmt("%sbud_flags.csv", v[7]), str_fmt("%sbud_pairs.csv", v[7]), str_fmt("%sbud_model_cells.csv", v[7]));
    Arr merged = labels_arr(r.cell_masks, r.h, r.w), buds = arr_new(U8, 1, r.h, r.w);
    memcpy(buds.p, r.bud_masks, (size_t)r.h * r.w);
    tiff_write(str_fmt("%sDIC_corrected_masks.tif", v[7]), arr_to(merged, U16), NULL);
    tiff_write(str_fmt("%sbud_corrected_masks.tif", v[7]), buds, NULL);
    return 0;
}
