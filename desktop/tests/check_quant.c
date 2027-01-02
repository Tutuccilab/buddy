/* check_quant.c - runs the counting step (src/quant.c) on an image folder, so that tests/compare_quant.py can compare
   the files with the ones Python writes.

     check_quant folder settings.json results.json     count_step() on the folder; settings.json holds "channels" (a
                                                       list of names) and the config blocks "bud_classification",
                                                       "cell_flags", "cell_cycle" and "parameters" (with "scale");
                                                       the "cell_flags" / "cell_cycle" results go to results.json
     check_quant read in.csv out.csv                   a table read as pandas reads it and written again
     check_quant shapes labels.tif out.csv             the shape columns of a label image alone

   build: gcc -std=gnu11 -O2 -Wall -Wextra tests/check_quant.c src/quant.c src/base.c src/image.c src/imgproc.c
              src/deflate.c src/json.c -lm -lpthread -o check_quant                                              */
#include <stdio.h>
#include "../src/quant.h"

static void run(const char *folder, const char *settings_file, const char *results_file) {
    Json *settings = json_load(settings_file), *names = json_get(settings, "channels"), *out = json_dict();
    StrList channels = {0};
    if (!names || names->type != J_LIST) fail("%s: \"channels\" must be a list of names", settings_file);
    for (int i = 0; i < names->n; i++) PUSH(channels, str_dup(json_text(names->v[i], "")));
    QuantResults r = {0};
    count_step(folder, settings, channels, &r);
    json_set(out, "cell_flags", r.cell_flags ? r.cell_flags : json_null());
    json_set(out, "cell_cycle", r.cell_cycle ? r.cell_cycle : json_null());
    char *text = json_dump(out, 1, false);
    file_write(results_file, text, strlen(text));
}

int main(int argc, char **argv) {
    Guard g;
    if (TRY(&g)) {
        if (argc == 4 && str_eq(argv[1], "read")) {
            CellTable t = cell_table_read(argv[2]);
            quant_write_text(argv[3], cell_table_csv(&t));
        } else if (argc == 4 && str_eq(argv[1], "shapes")) {
            Arr labels = tiff_read(argv[2]), dapi = arr_new(U8, 1, labels.h, labels.w);
            Table none = {0};
            CellTable t = spot_assignment(labels, NULL, labels, dapi, none, none);
            t.n = 12;                                         /* image_cell_id, bbox and the shape */
            quant_write_text(argv[3], cell_table_csv(&t));
        } else if (argc == 4) run(argv[1], argv[2], argv[3]);
        else fail("usage: check_quant folder settings.json results.json | read in.csv out.csv | shapes labels.tif out.csv");
        guard_ok(&g);
        return 0;
    }
    fprintf(stderr, "%s\n", g.message);
    return 1;
}
