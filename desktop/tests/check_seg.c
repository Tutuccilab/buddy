/* check_seg clean cells.tif nuclei.tif min_area expand_px edge(0|1) out_prefix : the clean-up alone, on masks from files
   check_seg cells.pt nuclei.pt DIC.tif DAPI.tif out_prefix [tile] : flows and masks as raw files, for comparison with Omnipose */
#include <stdio.h>
#include <stdlib.h>
#include "../src/omnipose.h"
#include "../src/vsi.h"
#include "../src/cleanup.h"
int main(int c, char **v) {
    if (c == 8 && str_eq(v[1], "clean")) {
        Arr a = tiff_read(v[2]), b = tiff_read(v[3]);
        i32 *cells = labels_from(a), *nuc = labels_from(b);
        CleanUp cu = {atoi(v[4]), atoi(v[5]), atoi(v[6]) != 0, 0, 0, 0, 0};
        clean_up_masks(cells, nuc, a.h, a.w, &cu);
        printf("without dapi %d, small %d, edge %d, nuclei without cell %d\n", cu.without_dapi, cu.too_small, cu.edge_cells_removed, cu.nuclei_without_cell);
        tiff_write(str_fmt("%scells_pp.tif", v[7]), labels_arr(cells, a.h, a.w), NULL);
        tiff_write(str_fmt("%snuclei_pp.tif", v[7]), labels_arr(nuc, a.h, a.w), NULL);
        return 0;
    }
    if (c < 6) return 2;
    Arr dic = arr_to(tiff_read(v[3]), F32), dapi;
    if (str_endsi(v[4], ".vsi")) {                 /* DAPI = last channel; its projection is also written as TIFF */
        Vsi *vs = vsi_open(v[4]);
        Arr mx = max_project(vsi_read(vs, vsi_channels(vs).n - 1));
        tiff_write(str_fmt("%sdapi_max.tif", v[5]), mx, NULL);
        dapi = arr_to(mx, F32);
    } else dapi = arr_to(max_project(tiff_read(v[4])), F32);
    int h = dic.h, w = dic.w;
    for (int k = 0; k < 2; k++) {
        Net *net = net_omnipose(weights_load(v[1 + k]), k ? "nuclei" : "cells");
        OmniSettings s = k ? omni_nuclei() : omni_cells();
        s.tile = c > 6;
        double t = now();
        Flows f = k ? omnipose_flows(net, dapi.p, NULL, h, w, &s) : omnipose_flows(net, NULL, dic.p, h, w, &s);
        double t1 = now();
        i32 *m = omnipose_masks(&f, &s);
        int n = 0; for (int i = 0; i < h * w; i++) if (m[i] > n) n = m[i];
        if (!k) printf("%d x %d\n", h, w);
        printf("%s: network %.2fs, masks %.2fs, %d objects (%s)\n", net->name, t1 - t, now() - t1, n, nn_backend());
        char name[400];
        snprintf(name, 400, "%s%s_flows.f32", v[5], net->name); file_write(name, f.v, (size_t)h * w * f.c * 4);
        snprintf(name, 400, "%s%s_mask.i32", v[5], net->name); file_write(name, m, (size_t)h * w * 4);
    }
    return 0;
}
