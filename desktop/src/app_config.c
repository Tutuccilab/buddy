/* app_config.c - the Config tab: make or change a config file (the "Create config file" panel of the plugin, which
   could only make new ones). The file is written by engine_config_layout() + json_config(): every setting written
   out, in buddy's order, with the "_about" lines, exactly as buddy's own write_config() does. */
#include <stdio.h>
#include <stdlib.h>
#include "app.h"

enum { BAD_PATCH = 1, BAD_SIGMA = 2, BAD_SCALE = 4, BAD_RADIUS = 8, BAD_CHANNELS = 16, BAD_THRESHOLD = 32, BAD_MODEL = 64, BAD_SAVE = 128 };
static const char *const ORGANISMS[] = { "S.cerevisiae", "E.coli" };
static const char *const BUD_MODELS[] = { "DIC_DAPI_only", "with_ASH1CLB2" };
static const char *const DETECTORS[] = { "threshold", "network" }, *const DETECTOR_NAMES[] = { "LoG detection (standard)", "Glint (neural network)" };
static const char *const IF_PROCESSED[] = { "ask", "skip", "overwrite" };
static const char *const OMNI_KEYS[] = { "diameter", "mask_threshold", "flow_threshold" };

static int index_of(const char *const *list, int n, const char *value, int fallback) {
    for (int i = 0; i < n; i++) if (value && str_eq(list[i], value)) return i;
    return fallback;
}
static Json *number(double v) { return v == (double)(i64)v ? json_int(v) : json_float(v); }

/* "200, 65,65" -> 3 numbers; false when it is not exactly `want` numbers */
static bool parse_numbers(const char *text, int want, double *out) {
    int n = 0;
    const char *p = text;
    for (;;) {
        while (*p == ' ' || *p == ',' || *p == ';') p++;
        if (!*p) break;
        char *end;
        double v = strtod(p, &end);
        if (end == p || n >= want || v != v) return false;
        out[n++] = v;
        p = end;
    }
    return n == want;
}
static void numbers_text(char *out, size_t cap, const Json *list) {
    Buf b = {0};
    for (int i = 0; list && list->type == J_LIST && i < list->n; i++) {
        if (i) buf_str(&b, ", ");
        json_scalar(&b, list->v[i], false);
    }
    snprintf(out, cap, "%s", b.v ? b.v : "");
    mem_free(b.v);
}

/* fill the form from a config in the layout of the file */
static void form_from(ConfigForm *f, const Json *c) {
    const Json *seg = json_get(c, "segmentation"), *spots = json_get(c, "spots"), *hw = json_get(c, "hardware"), *bud = json_get(c, "bud_classification");
    snprintf(f->inputdir, sizeof f->inputdir, "%s", json_text(json_get(c, "inputdir"), ""));
    snprintf(f->outputdir, sizeof f->outputdir, "%s", json_text(json_get(c, "outputdir"), ""));
    f->if_processed = index_of(IF_PROCESSED, 3, json_text(json_get(c, "if_already_processed"), "ask"), 0);
    f->organism = index_of(ORGANISMS, 2, json_text(json_get(seg, "organism"), ""), 0);
    const Json *ch = json_get(c, "channels");
    f->channels = 0;
    for (int i = 0; ch && i < ch->n && f->channels < COUNT(f->channel); i++) {
        if (ch->keys[i][0] == '_') continue;
        ChannelRow *r = &f->channel[f->channels++];
        memset(r, 0, sizeof *r);
        snprintf(r->mrna, sizeof r->mrna, "%s", json_text(json_get(ch->v[i], "mrna"), ch->keys[i]));
        snprintf(r->filter, sizeof r->filter, "%s", json_text(json_get(ch->v[i], "filter"), ""));
        r->cmap = viewer_colormap(json_text(json_get(ch->v[i], "colormap"), "gray"));
        const Json *t = json_get(ch->v[i], "threshold");
        if (t && t->type == J_NUM) { Buf b = {0}; json_scalar(&b, t, false); snprintf(r->threshold, sizeof r->threshold, "%s", b.v); mem_free(b.v); }
    }
    f->min_cell_area = json_num(json_get(seg, "min_cell_area"), 20);
    f->expand_px = json_num(json_get(seg, "expand_px"), 0);
    f->remove_edge = json_true(json_get(seg, "remove_edge_cells"), false);
    f->use_gpu = json_true(json_get(hw, "use_gpu"), true);
    f->gpu_spots = json_true(json_get(hw, "gpu_spot_detection"), true);
    f->bud_enabled = json_true(json_get(bud, "enabled"), true);
    f->bud_model = index_of(BUD_MODELS, 2, json_text(json_get(bud, "model"), ""), 0);
    snprintf(f->ash_channel, sizeof f->ash_channel, "%s", json_text(json_get(bud, "ash_channel"), "ASH1CLB2"));
    numbers_text(f->patch_size, sizeof f->patch_size, json_get(spots, "patch_size"));
    numbers_text(f->sigma, sizeof f->sigma, json_get(spots, "sigma"));
    numbers_text(f->scale, sizeof f->scale, json_get(spots, "scale"));
    numbers_text(f->spot_radius, sizeof f->spot_radius, json_get(spots, "spot_radius"));
    f->detector = index_of(DETECTORS, 2, json_text(json_get(spots, "detector"), "threshold"), 0);
    snprintf(f->network, sizeof f->network, "%s", json_text(json_get(json_get(spots, "network"), "path"), ""));
    const Json *d = json_get(spots, "decomposition");
    f->alpha = json_num(json_get(d, "alpha"), 0.5); f->beta = json_num(json_get(d, "beta"), 2); f->gamma = json_num(json_get(d, "gamma"), 1);
    snprintf(f->cell_model, sizeof f->cell_model, "%s", json_text(json_get(seg, "cell_model"), "cyto2_omni"));
    snprintf(f->nucleus_model, sizeof f->nucleus_model, "%s", json_text(json_get(seg, "nucleus_model"), "nuclei"));
    f->tile = json_true(json_get(seg, "tile"), false);
    f->min_size = json_num(json_get(seg, "min_size"), 10);
    f->nuclei_min_size = json_num(json_get(seg, "nuclei_min_size"), 10);
    f->use_preset = json_true(json_get(seg, "use_preset"), false);
    engine_config_presets(ORGANISMS[f->organism], f->cells, f->nuclei);
    if (!f->use_preset) for (int i = 0; i < 3; i++) {
        f->cells[i] = json_num(json_get(json_get(seg, "cells"), OMNI_KEYS[i]), f->cells[i]);
        f->nuclei[i] = json_num(json_get(json_get(seg, "nuclei"), OMNI_KEYS[i]), f->nuclei[i]);
    }
    f->bad = 0;
}

void config_defaults(void) {
    ConfigForm *f = &A.form;
    Guard g;
    if (TRY(&g)) {
        Json *example = engine_config_example();
        guard_ok(&g);
        form_from(f, example);
    }
    f->inputdir[0] = f->outputdir[0] = 0;
    f->loaded = NULL;
    f->use_preset = true;
    snprintf(f->status, sizeof f->status, "New config: every setting at buddy's default.");
    f->status_bad = false;
}

void config_load(const char *path, bool quiet) {
    ConfigForm *f = &A.form;
    Guard g;
    Json *volatile full = NULL;
    if (TRY(&g)) {
        full = engine_config_layout(json_load(path));
        guard_ok(&g);
    } else {
        snprintf(f->status, sizeof f->status, "Cannot use %s: %.400s", path_name(path), g.message);
        f->status_bad = true;
        if (!quiet) app_error("Cannot load the config file", g.message);
        return;
    }
    form_from(f, full);
    f->loaded = full;
    snprintf(f->save_path, sizeof f->save_path, "%s", path);
    snprintf(f->status, sizeof f->status, "Loaded %s", path_name(path));
    f->status_bad = false;
}

/* what cannot be saved; errors gets one line per problem */
static void form_check(ConfigForm *f, Buf *errors) {
    double v[3];
    f->bad = 0;
    if (!parse_numbers(f->patch_size, 2, v) || v[0] < 1 || v[1] < 1) { f->bad |= BAD_PATCH; buf_str(errors, "patch_size: two whole numbers (y, x), e.g. 200, 200\n"); }
    if (!parse_numbers(f->sigma, 3, v) || v[0] <= 0 || v[1] <= 0 || v[2] <= 0) { f->bad |= BAD_SIGMA; buf_str(errors, "sigma: three numbers above 0 (z, y, x in pixels), e.g. 0.75, 2.3, 2.3\n"); }
    if (!parse_numbers(f->scale, 3, v) || v[0] <= 0 || v[1] <= 0 || v[2] <= 0) { f->bad |= BAD_SCALE; buf_str(errors, "scale: three numbers above 0 (z, y, x in nm), e.g. 200, 65, 65\n"); }
    if (!parse_numbers(f->spot_radius, 3, v) || v[0] <= 0 || v[1] <= 0 || v[2] <= 0) { f->bad |= BAD_RADIUS; buf_str(errors, "spot_radius: three numbers above 0 (z, y, x in nm), e.g. 880, 120, 120\n"); }
    int named = 0;
    for (int i = 0; i < f->channels; i++) {
        ChannelRow *r = &f->channel[i];
        char *name = str_trim(r->mrna), *filter = str_trim(r->filter), *thr = str_trim(r->threshold);
        if (*name) {
            named++;
            if (!*filter) { f->bad |= BAD_CHANNELS; buf_fmt(errors, "channel %s: the filter (the channel's name in the microscope file) is missing\n", name); }
            for (int k = 0; k < i; k++) { char *other = str_trim(f->channel[k].mrna); if (str_eq(other, name)) { f->bad |= BAD_CHANNELS; buf_fmt(errors, "channel %s is there twice\n", name); } mem_free(other); }
            double t;
            if (*thr && !str_eqi(thr, "none") && (!parse_numbers(thr, 1, &t) || t < 0)) { f->bad |= BAD_THRESHOLD; buf_fmt(errors, "channel %s: the threshold must be a number (or empty = automatic)\n", name); }
        }
        mem_free(name); mem_free(filter); mem_free(thr);
    }
    if (!named) { f->bad |= BAD_CHANNELS; buf_str(errors, "add at least one channel with an mRNA name\n"); }
    char *cm = str_trim(f->cell_model), *nm = str_trim(f->nucleus_model);
    if (!*cm || !*nm) { f->bad |= BAD_MODEL; buf_str(errors, "Omnipose: the cell model and the nucleus model need a name\n"); }
    mem_free(cm); mem_free(nm);
}

static Json *block_of(Json *cfg, const char *name) {
    Json *b = json_get(cfg, name);
    if (!b || b->type != J_DICT) { b = json_dict(); json_set(cfg, name, b); }
    return b;
}
static Json *form_to_json(const ConfigForm *f) {
    Json *c;
    double v[3];
    if (f->loaded) c = json_copy(f->loaded);
    else {
        c = engine_config_example();
        json_set(c, "_about", json_str("buddy config made with the buddy desktop program: one block per step, every setting written out (explained in TUTORIAL.md, section 5)"));
        json_set(c, "experiments", json_list());
    }
    json_set(c, "inputdir", json_str(f->inputdir));
    json_set(c, "outputdir", json_str(f->outputdir));
    json_set(c, "if_already_processed", json_str(IF_PROCESSED[f->if_processed]));
    /* channels, in the order of the rows; settings of a channel that have no field here (tiff_channel) are kept */
    Json *old = json_get(c, "channels"), *channels = json_dict();
    if (old && old->type == J_DICT) for (int i = 0; i < old->n; i++) if (old->keys[i][0] == '_') json_set(channels, old->keys[i], json_copy(old->v[i]));
    for (int i = 0; i < f->channels; i++) {
        const ChannelRow *r = &f->channel[i];
        char *name = str_trim(r->mrna), *filter = str_trim(r->filter), *thr = str_trim(r->threshold);
        if (*name) {
            Json *was = json_get(old, name);
            Json *e = was && was->type == J_DICT ? json_copy(was) : json_dict();
            json_set(e, "filter", json_str(filter));
            json_set(e, "mrna", json_str(name));
            double t;
            json_set(e, "threshold", *thr && parse_numbers(thr, 1, &t) ? json_int((double)(i64)t) : json_null());
            json_set(e, "colormap", json_str(viewer_colormaps[r->cmap]));
            json_set(channels, name, e);
        }
    }
    json_set(c, "channels", channels);
    Json *spots = block_of(c, "spots");
    if (parse_numbers(f->scale, 3, v)) json_set(spots, "scale", json_ints(v, 3));
    if (parse_numbers(f->spot_radius, 3, v)) json_set(spots, "spot_radius", json_ints(v, 3));
    if (parse_numbers(f->sigma, 3, v)) json_set(spots, "sigma", json_ints(v, 3));
    if (parse_numbers(f->patch_size, 2, v)) { v[0] = (double)(i64)v[0]; v[1] = (double)(i64)v[1]; json_set(spots, "patch_size", json_ints(v, 2)); }
    json_set(spots, "detector", json_str(DETECTORS[f->detector]));
    char *net = str_trim(f->network);
    json_set(block_of(spots, "network"), "path", *net ? json_str(net) : json_null());
    Json *d = json_dict();
    json_set(d, "alpha", number(f->alpha)); json_set(d, "beta", number(f->beta)); json_set(d, "gamma", number(f->gamma));
    json_set(spots, "decomposition", d);
    Json *seg = block_of(c, "segmentation");
    json_set(seg, "organism", json_str(ORGANISMS[f->organism]));
    char *cm = str_trim(f->cell_model), *nm = str_trim(f->nucleus_model);
    json_set(seg, "cell_model", json_str(cm));
    json_set(seg, "nucleus_model", json_str(nm));
    json_set(seg, "tile", json_bool(f->tile));
    json_set(seg, "min_size", json_int(f->min_size));
    json_set(seg, "nuclei_min_size", json_int(f->nuclei_min_size));
    json_set(seg, "use_preset", json_bool(f->use_preset));
    double pc[3], pn[3];
    engine_config_presets(ORGANISMS[f->organism], pc, pn);
    Json *cells = block_of(seg, "cells"), *nuclei = block_of(seg, "nuclei");
    for (int i = 0; i < 3; i++) {                           /* the preset's values while use_preset is on (buddy ignores them then) */
        json_set(cells, OMNI_KEYS[i], number(f->use_preset ? pc[i] : f->cells[i]));
        json_set(nuclei, OMNI_KEYS[i], number(f->use_preset ? pn[i] : f->nuclei[i]));
    }
    json_set(seg, "min_cell_area", json_int(f->min_cell_area));
    json_set(seg, "expand_px", json_int(f->expand_px));
    json_set(seg, "remove_edge_cells", json_bool(f->remove_edge));
    Json *hw = block_of(c, "hardware");
    json_set(hw, "use_gpu", json_bool(f->use_gpu));
    json_set(hw, "gpu_spot_detection", json_bool(f->gpu_spots));
    Json *bud = block_of(c, "bud_classification");
    json_set(bud, "enabled", json_bool(f->bud_enabled));
    json_set(bud, "model", json_str(BUD_MODELS[f->bud_model]));
    char *ash = str_trim(f->ash_channel);
    json_set(bud, "ash_channel", *ash ? json_str(ash) : json_null());
    return c;
}

static void config_save(void) {
    ConfigForm *f = &A.form;
    Buf errors = {0};
    form_check(f, &errors);
    char *path = str_trim(f->save_path);
    if (!*path) { f->bad |= BAD_SAVE; buf_str(&errors, "choose where to save the file (\"save as\")\n"); }
    if (errors.n) {
        int problems = 0;
        for (char *p = errors.v; *p; p++) problems += *p == '\n';
        snprintf(f->status, sizeof f->status, "Not saved: %d setting(s) need a look.", problems);
        f->status_bad = true;
        app_error("The config cannot be saved yet", errors.v);
        mem_free(errors.v); mem_free(path);
        return;
    }
    char *out = str_endsi(path, ".json") ? str_dup(path) : str_fmt("%s.json", path);
    Guard g;
    Json *volatile full = NULL;
    if (TRY(&g)) {
        full = engine_config_layout(form_to_json(f));
        char *text = json_config(full), *dir = path_dir(out);
        Buf b = {0};
        buf_str(&b, text);
        buf_str(&b, "\n");
        if (*dir) make_dirs(dir);
        file_write(out, b.v, b.n);
        guard_ok(&g);
    } else {
        snprintf(f->status, sizeof f->status, "Not saved: %.400s", g.message);
        f->status_bad = true;
        app_error("The config file could not be saved", g.message);
        return;
    }
    f->loaded = full;
    snprintf(f->save_path, sizeof f->save_path, "%s", out);
    snprintf(f->status, sizeof f->status, "Saved: %s", out);
    f->status_bad = false;
    if (!A.cfg_file[0] || str_eq(A.cfg_file, out)) {        /* the pipeline uses this file: show its folders there */
        snprintf(A.cfg_file, sizeof A.cfg_file, "%s", out);
        app_set_config(A.cfg_file);
        snprintf(f->status, sizeof f->status, "Saved: %s", out);
    }
}

void config_set_value(const char *cfg_file, const char *block, const char *key, Json *value) {
    Json *full = engine_config_layout(json_load(cfg_file));
    Json *where = full;
    char *path = str_dup(block ? block : "");
    for (char *p = path; *p;) {                             /* "channels/SUN4": one name per level */
        char *slash = strchr(p, '/');
        if (slash) *slash = 0;
        Json *next = json_get(where, p);
        if (!next || next->type != J_DICT) fail("%s has no block \"%s\"", path_name(cfg_file), p);
        where = next;
        if (!slash) break;
        p = slash + 1;
    }
    json_set(where, key, value);
    full = engine_config_layout(full);
    char *text = json_config(full);
    Buf b = {0};
    buf_str(&b, text);
    buf_str(&b, "\n");
    file_write(cfg_file, b.v, b.n);
}

/* ---- the tab ---- */
static void save_picked(const char *path, void *ctx) { (void)ctx; snprintf(A.form.save_path, sizeof A.form.save_path, "%s", path); }
static void loaded_picked(const char *path, void *ctx) { (void)ctx; config_load(path, false); }
static bool number_row(Rect *col, const char *label, const char *tip, double *v, double lo, double hi, double step, int decimals, int flags) {
    Rect r = app_field(col, label);
    Rect whole = rect(r.x - S(128), r.y, r.w + S(128), r.h);
    bool changed = ui_number(cut_left(&r, S(140)), label, v, lo, hi, step, decimals, flags);
    if (tip) ui_tooltip(whole, tip);
    return changed;
}
static void text_row(Rect *col, const char *label, const char *tip, char *buf, int cap, bool bad) {
    Rect r = app_field(col, label);
    Rect whole = rect(r.x - S(128), r.y, r.w + S(128), r.h);
    ui_text(r, label, buf, cap, bad ? UI_INVALID : 0);
    if (tip && !ui_typing()) ui_tooltip(whole, tip);
}
static void check_row(Rect *col, const char *label, const char *tip, bool *v) {
    Rect r = cut_top(col, ROW);
    cut_top(col, S(2));
    ui_check(r, label, v, 0);
    if (tip) ui_tooltip(r, tip);
}

static void general_tab(Rect *col) {
    ConfigForm *f = &A.form;
    app_path_row(col, "input folder", f->inputdir, sizeof f->inputdir, PICK_FOLDER, NULL, "Choose the folder with the microscope images");
    app_path_row(col, "output folder", f->outputdir, sizeof f->outputdir, PICK_FOLDER, NULL, "Choose the folder for the results");
    app_note(col, "A folder that does not start at the root (e.g. \"output\") is relative to the folder of the config file.", false);
    Rect r = app_field(col, "organism");
    if (ui_combo(cut_left(&r, S(160)), "organism", ORGANISMS, 2, &f->organism, 0) && f->use_preset) engine_config_presets(ORGANISMS[f->organism], f->cells, f->nuclei);
    ui_heading(col, "Channels (in order of acquisition)");
    Rect head = cut_top(col, S(18));
    int wi = S(18), wc = S(88), wt = S(50), wx = S(26), g = S(4);
    int flex = (head.w - wi - wc - wt - wx - 4 * g) / 2;
    cut_left(&head, wi);
    draw_text_in(cut_left(&head, flex + g), "mRNA", FONT_SMALL, T.text_dim, ALIGN_LEFT);
    draw_text_in(cut_left(&head, flex + g), "filter", FONT_SMALL, T.text_dim, ALIGN_LEFT);
    draw_text_in(cut_left(&head, wc + g), "colour", FONT_SMALL, T.text_dim, ALIGN_LEFT);
    Rect th = cut_left(&head, wt + g + wx);
    draw_text_in(th, "threshold", FONT_SMALL, T.text_dim, ALIGN_LEFT);
    ui_tooltip(rect(th.x - 2 * flex, th.y, 2 * flex + th.w, th.h), "mRNA: name of the channel in the results.\nfilter: its name in the microscope file (e.g. CY5).\nthreshold: for spot detection; empty = automatic.");
    cut_top(col, S(2));
    int remove = -1;
    for (int i = 0; i < f->channels; i++) {
        ChannelRow *c = &f->channel[i];
        Rect row = cut_top(col, ROW);
        cut_top(col, g);
        ui_push_id("channel", i);
        char idx[16];
        snprintf(idx, sizeof idx, "%d.", i + 1);
        draw_text_in(cut_left(&row, wi), idx, FONT_NORMAL, T.text_off, ALIGN_LEFT);
        char *name = str_trim(c->mrna), *filter = str_trim(c->filter);
        bool bad_row = (f->bad & BAD_CHANNELS) && (*name ? !*filter : false);
        ui_text(cut_left(&row, flex), "mrna", c->mrna, sizeof c->mrna, 0);
        cut_left(&row, g);
        ui_text(cut_left(&row, flex), "filter", c->filter, sizeof c->filter, bad_row ? UI_INVALID : 0);
        cut_left(&row, g);
        ui_combo(cut_left(&row, wc), "cmap", viewer_colormaps, viewer_colormap_count, &c->cmap, 0);
        cut_left(&row, g);
        double t;
        char *thr = str_trim(c->threshold);
        bool bad_thr = *thr && !str_eqi(thr, "none") && (!parse_numbers(thr, 1, &t) || t < 0);
        ui_text(cut_left(&row, wt), "thr", c->threshold, sizeof c->threshold, bad_thr ? UI_INVALID : 0);
        cut_left(&row, g);
        if (ui_button(row, "\xc3\x97##remove", UI_FLAT)) remove = i;
        ui_tooltip(row, "Remove this channel");
        mem_free(name); mem_free(filter); mem_free(thr);
        ui_pop_id();
    }
    if (remove >= 0) { memmove(&f->channel[remove], &f->channel[remove + 1], sizeof(ChannelRow) * (size_t)(f->channels - remove - 1)); f->channels--; ui_refresh(); }
    Rect add = cut_top(col, ROW);
    if (ui_button(cut_left(&add, S(130)), "+ add channel", f->channels < COUNT(f->channel) ? 0 : UI_DISABLED)) {
        ChannelRow *c = &f->channel[f->channels++];
        memset(c, 0, sizeof *c);
        c->cmap = viewer_colormap("green");
    }
    cut_top(col, GAP);
    ui_heading(col, "Mask clean-up (step 2)");
    number_row(col, "min_cell_area (px)", "Cells smaller than this are dropped", &f->min_cell_area, 0, 100000, 1, 0, 0);
    number_row(col, "expand_px (px)", "Grow every cell by this many pixels", &f->expand_px, 0, 50, 1, 0, 0);
    check_row(col, "remove cells touching the image edge", NULL, &f->remove_edge);
    ui_heading(col, "GPU");
    check_row(col, "use GPU for Omnipose and the bud model", NULL, &f->use_gpu);
    check_row(col, "use GPU for the spot filters", "Background filter, LoG filter and local maxima on an NVIDIA card, with the same result", &f->gpu_spots);
    ui_heading(col, "Bud classification");
    check_row(col, "automatic bud classification", "Off: annotate the buds by hand in Correct images", &f->bud_enabled);
    r = app_field(col, "bud model");
    ui_combo(cut_left(&r, S(180)), "bud model", BUD_MODELS, 2, &f->bud_model, f->bud_enabled ? 0 : UI_DISABLED);
    text_row(col, "ASH1/CLB2 channel", "The channel the with_ASH1CLB2 model uses (and the cell-cycle call)", f->ash_channel, sizeof f->ash_channel, false);
    ui_heading(col, "Re-running steps");
    r = app_field(col, "if already processed");
    ui_combo(cut_left(&r, S(140)), "if processed", IF_PROCESSED, 3, &f->if_processed, 0);
    ui_tooltip(r, "Images that were processed with other settings:\nask = a yes/no question, skip = never overwrite, overwrite = always");
}
static void spots_tab(Rect *col) {
    ConfigForm *f = &A.form;
    app_note(col, "Spot detection (step 3) - the \"spots\" block of the config file", false);
    Rect r = app_field(col, "detector");
    ui_combo(cut_left(&r, S(200)), "detector", DETECTOR_NAMES, 2, &f->detector, 0);
    app_note(col, "Glint is slower than LoG detection (about 50 s instead of 30 s per image on a graphics card), and its spot counts might be off "
             "in certain cases. LoG detection is the standard.", f->detector == 1);
    if (f->detector == 1) {
        app_path_row(col, "Glint network", f->network, sizeof f->network, PICK_OPEN, ".pt", "Choose the Glint network file");
        app_note(col, "Glint finds the spots with a trained network and sets its own cut in every image: the thresholds of the channels are not used. "
                 "Empty = glint_v5rd250_s0.pt in the models folder. Trained on voxels of 200 x 65 x 65 nm.", false);
    }
    text_row(col, "patch_size (y, x)", "Patch with the most cells, used to find the planes that are in focus", f->patch_size, sizeof f->patch_size, f->bad & BAD_PATCH);
    text_row(col, "sigma (z, yx, yx)", "Width of the background filter in pixels", f->sigma, sizeof f->sigma, f->bad & BAD_SIGMA);
    text_row(col, "scale (z, yx, yx)", "Size of a voxel in nm", f->scale, sizeof f->scale, f->bad & BAD_SCALE);
    text_row(col, "spot_radius nm", "Expected radius of a spot in nm (z, yx, yx)", f->spot_radius, sizeof f->spot_radius, f->bad & BAD_RADIUS);
    ui_heading(col, "Decomposition of dense regions");
    app_note(col, "The same for every channel.", false);
    number_row(col, "alpha", "Intensity of one molecule as a fraction of the reference spot; lower = more molecules per dense region", &f->alpha, 0, 1, 0.05, 2, 0);
    number_row(col, "beta", "A dense region must be at least beta x the reference spot; lower = more regions", &f->beta, 0, 100, 0.5, 2, 0);
    number_row(col, "gamma", "Width of the denoising filter before the regions are found (x spot radius)", &f->gamma, 0, 10, 0.5, 2, 0);
    app_note(col, "Find sigma, scale, spot_radius and the thresholds with the Spot tuning panel.", false);
}
static void omnipose_tab(Rect *col) {
    ConfigForm *f = &A.form;
    app_note(col, "Omnipose (step 2) - the \"segmentation\" block of the config file", false);
    text_row(col, "cell model", NULL, f->cell_model, sizeof f->cell_model, (f->bad & BAD_MODEL) && !*f->cell_model);
    text_row(col, "nucleus model", NULL, f->nucleus_model, sizeof f->nucleus_model, (f->bad & BAD_MODEL) && !*f->nucleus_model);
    check_row(col, "tile: run the networks on tiles", "Less GPU memory; set it on \"CUDA out of memory\"", &f->tile);
    number_row(col, "min_size", "Smallest cell (px)", &f->min_size, 0, 100000, 1, 0, 0);
    number_row(col, "nuclei_min_size", "Smallest nucleus (px)", &f->nuclei_min_size, 0, 100000, 1, 0, 0);
    check_row(col, "use the organism's preset", "Uncheck to tune the cells / nuclei settings below (saved as use_preset false)", &f->use_preset);
    if (f->use_preset) engine_config_presets(ORGANISMS[f->organism], f->cells, f->nuclei);
    int off = f->use_preset ? UI_DISABLED : 0;
    static const char *const names[2][3] = { { "diameter##cells", "mask_threshold##cells", "flow_threshold##cells" }, { "diameter##nuclei", "mask_threshold##nuclei", "flow_threshold##nuclei" } };
    ui_heading(col, "Cells");
    for (int i = 0; i < 3; i++) number_row(col, names[0][i], NULL, &f->cells[i], -10, 10000, 0.5, -1, off);
    ui_heading(col, "Nuclei");
    for (int i = 0; i < 3; i++) number_row(col, names[1][i], NULL, &f->nuclei[i], -10, 10000, 0.5, -1, off);
    Rect r = cut_top(col, ROW);
    if (ui_button(cut_left(&r, S(190)), "reset to buddy's presets", off)) engine_config_presets(ORGANISMS[f->organism], f->cells, f->nuclei);
    cut_top(col, GAP);
    app_note(col, "Other Omnipose settings: edit the saved file (they are kept when it is loaded and saved here).", false);
}

void config_panel(Rect r) {
    ConfigForm *f = &A.form;
    static const char *const tabs[] = { "General", "Spots", "Omnipose" };
    ui_tabs(cut_top(&r, S(28)), tabs, 3, &A.config_tab);
    cut_top(&r, S(8));
    /* the save row stays at the bottom */
    int note_h = f->status[0] ? draw_text_wrap(rect(0, 0, r.w, 0), f->status, FONT_NORMAL, 0, false) + GAP : 0;
    Rect bottom = cut_bottom(&r, 2 * (ROW + GAP) + note_h + S(8));
    cut_bottom(&r, S(4));
    Rect col = ui_scroll_begin("config tab", r);
    if (A.config_tab == 0) general_tab(&col);
    else if (A.config_tab == 1) spots_tab(&col);
    else omnipose_tab(&col);
    cut_top(&col, S(8));
    ui_scroll_end(col);
    draw_rect(cut_top(&bottom, 1), T.border);
    cut_top(&bottom, S(7));
    Rect field = app_field(&bottom, "save as");
    Rect browse = cut_right(&field, S(34));
    cut_right(&field, S(4));
    ui_text(field, "save path", f->save_path, sizeof f->save_path, f->bad & BAD_SAVE ? UI_INVALID : 0);
    if (ui_button(browse, "\xe2\x80\xa6##save as", 0)) dialog_pick(PICK_SAVE, "Save the config file as", f->save_path[0] ? f->save_path : A.cfg_file, ".json", save_picked, NULL);
    Rect row = cut_top(&bottom, ROW);
    cut_top(&bottom, GAP);
    if (ui_button(cut_left(&row, S(120)), "Save config", UI_PRIMARY)) config_save();
    cut_left(&row, GAP);
    if (ui_button(cut_left(&row, S(84)), "Load\xe2\x80\xa6", 0)) dialog_pick(PICK_OPEN, "Load a config file", f->save_path[0] ? f->save_path : A.cfg_file, ".json", loaded_picked, NULL);
    cut_left(&row, GAP);
    Rect d = cut_left(&row, S(84));
    if (ui_button(d, "Defaults", 0)) { char keep[2048]; snprintf(keep, sizeof keep, "%s", f->save_path); config_defaults(); snprintf(f->save_path, sizeof f->save_path, "%s", keep); }
    ui_tooltip(d, "Every setting back to buddy's default (the example config)");
    if (f->status[0]) ui_wrap(&bottom, f->status, f->status_bad ? T.error : T.text_dim);
}
