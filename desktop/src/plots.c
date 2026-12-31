/* plots.c - the other side of the image: "Plots" below the image turns it over, and a plot of all counted cells takes its place.
   On the left, in the place of the layers: what goes up, along and into the colour, and the conditions of the images.

   The numbers are those of <channel>.csv and cell_cycle.csv; nothing is computed again. Every dot is one cell. Cells selected
   here stand in the light when the image comes back, and cells picked in the image (Shift) are selected here.

   Conditions: every image has one value of each variable ("condition", "strain", ...). They are guessed once from the config
   ("experiments"), the folders and the names of the images; what is changed by hand is kept in plot_labels.json in the results folder. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "plots.h"
#include "cells.h"
#include "figure.h"

enum { GENES = 8, PHASES = 5, VARS = 4, VALUES = 24, COLUMNS = 480 };
enum { M_RNA, M_BUD, M_SHARE, M_AREA, M_PHASE };             /* what can be measured of a cell; M_PHASE: how many cells are in each phase */
enum { CAT_NONE = -1, CAT_PHASE = VARS, CAT_IMAGE };         /* what splits the cells: a variable (0..VARS-1), or one of these */
static const char *const PHASE[PHASES] = { "G1", "S", "G2", "M", "NA" };
typedef struct {
    int image;                                               /* index in Data.image */
    i32 label;
    int phase;
    bool budded, sel;
    float total[GENES], bud[GENES], area;                    /* RNAs of the whole cell, and in its bud; -1: not counted. area in um2, -1: not known */
    float x0, y0, a0, x1, y1, a1;                            /* on the plot: from there to here. x, y: 0..1 of its width and height, a: how visible */
    Color c;
} Dot;
typedef struct { char *folder, *stem, *source; int cells, value[VARS]; bool old; } Image;      /* value -1: none; old: corrections that are not in the counts yet */
typedef struct { char name[48], value[VALUES][64]; int n; } Variable;
typedef struct {
    struct { Dot *v; int n, cap; } dot;
    struct { Image *v; int n, cap; } image;
    char *gene[GENES]; int cmap[GENES], genes;
    Variable var[VARS]; int vars;
    int unfinished, damaged;
} Data;
typedef struct { int kind, gene; } Measure;
typedef struct { int cells, images; double median, x0, x1; int phase[PHASES]; } Column;      /* one column of dots: a value along, and within it a colour */

static struct {
    struct { char **v; int n, cap; } more;                   /* folders that were added by hand */
    Data d;
    bool open, wanted, loaded, loading, again, stale, relay, unsaved, going;
    char problem[600];
    long version, labels;
    /* what is shown */
    Measure up, along;
    bool numbers;                                            /* along is a number (a scatter plot); otherwise split */
    int split, colour;
    int var, value;                                          /* the variable in view on the left, and the value that is given to images */
    char typed[VARS][VALUES][64];
    Column *col;
    int cats, hues;
    double top, right, changed, radius;
    Rect laid, plot;
    bool drag, painting;
    int px, py, given;
    int selected;
} P = { .split = 0, .colour = CAT_NONE };

bool plots_open(void) { return P.open; }
long plots_version(void) { return P.version; }

/* ================================================================================== reading */
typedef struct { StrList sources; char cfg[2048]; Data d; } LoadJob;
static bool is_image_folder(const char *folder) { char *p = path_join(folder, "img.json"); bool yes = file_exists(p); mem_free(p); return yes; }
static bool is_results_folder(const char *folder) {
    if (!dir_exists(folder)) return false;
    StrList names = dir_list(folder);
    bool yes = false;
    for (int i = 0; i < names.n; i++) { if (!yes) { char *p = path_join(folder, names.v[i]); yes = is_image_folder(p); mem_free(p); } mem_free(names.v[i]); }
    mem_free(names.v);
    return yes;
}
/* the strain of the config that is in the name of an image: as a word of its own ("YET91" is not in "YET915") */
static bool letter(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static const Json *strain_of(const Json *list, const char *stem) {
    for (int i = 0; list && list->type == J_LIST && i < list->n; i++) {
        const char *s = json_text(json_get(list->v[i], "strain"), "");
        size_t n = strlen(s);
        for (const char *p = n ? strstr(stem, s) : NULL; p; p = strstr(p + 1, s)) if (!(p > stem && letter(p[-1])) && !letter(p[n])) return list->v[i];
    }
    return NULL;
}
static int gene_for(Data *d, const char *name, int cmap) {
    for (int i = 0; i < d->genes; i++) if (str_eq(d->gene[i], name)) return i;
    if (d->genes == GENES) return -1;
    d->gene[d->genes] = str_dup(name);
    d->cmap[d->genes] = cmap;
    return d->genes++;
}
/* the cell with this label; the tables of an image list the same cells in the same order, so it is nearly always row `row` */
static int dot_of(const Data *d, int row, i32 label) {
    if (row < d->dot.n && d->dot.v[row].label == label) return row;
    for (int i = 0; i < d->dot.n; i++) if (d->dot.v[i].label == label) return i;
    return -1;
}
/* one image by itself, so that a damaged table leaves nothing behind of it; false: no counts yet */
static bool read_image(Data *d, const char *folder) {
    char *file = path_join(folder, "img.json");
    Json *meta = json_load(file);
    const Json *results = json_get(meta, "results"), *scale = json_get(json_get(meta, "parameters"), "scale");
    if (!str_eq(json_text(json_get(meta, "last_run"), ""), "spots") || !results || results->type != J_DICT) return false;
    double um2 = scale && scale->type == J_LIST && scale->n == 3 ? json_num(scale->v[1], 0) * json_num(scale->v[2], 0) / 1e6 : 0;
    Image im = { .folder = str_dup(folder), .stem = str_dup(path_name(folder)) };
    i64 counted = 0;
    for (int k = 0; k < results->n; k++) {
        const Json *ch = results->v[k];
        if (ch->type != J_DICT || !json_get(ch, "colormap") || str_eq(results->keys[k], "DAPI")) continue;
        char *name = str_fmt("%s.csv", results->keys[k]), *csv = path_join(folder, name);
        if (!file_exists(csv)) continue;
        int g = gene_for(d, results->keys[k], viewer_colormap(json_text(json_get(ch, "colormap"), "cyan")));
        if (g < 0) continue;
        counted = MAX(counted, file_time(csv));
        Csv t = csv_read(csv);
        int ci = csv_col(&t, "image_cell_id"), ct = csv_col(&t, "total_RNAs"), cb = csv_col(&t, "total_RNAs_bud"), ca = csv_col(&t, "area_bud"), cs = csv_col(&t, "area");
        if (ci < 0 || ct < 0) continue;
        for (int r = 0; r < t.rows; r++) {
            i32 label = (i32)csv_num(&t, r, ci, 0);
            int at = dot_of(d, r, label);
            if (at < 0) {
                Dot c = { .label = label, .phase = PHASES - 1, .area = -1 };
                for (int i = 0; i < GENES; i++) c.total[i] = c.bud[i] = -1;
                at = d->dot.n;
                PUSH(d->dot, c);
            }
            Dot *c = &d->dot.v[at];
            c->total[g] = (float)csv_num(&t, r, ct, 0);
            c->bud[g] = cb < 0 ? 0 : (float)csv_num(&t, r, cb, 0);
            if (ca >= 0 && csv_num(&t, r, ca, 0) > 0) c->budded = true;
            if (cs >= 0 && um2 > 0) c->area = (float)(csv_num(&t, r, cs, 0) * um2);
        }
    }
    if (!counted) return false;
    char *cycle = path_join(folder, "cell_cycle.csv");
    if (file_exists(cycle)) {
        Csv t = csv_read(cycle);
        int ci = csv_col(&t, "image_cell_id"), cp = csv_col(&t, "cell_cycle_phase");
        for (int r = 0; ci >= 0 && cp >= 0 && r < t.rows; r++) {
            int at = dot_of(d, r, (i32)csv_num(&t, r, ci, 0));
            for (int p = 0; at >= 0 && p < PHASES; p++) if (str_eq(t.cell[r][cp], PHASE[p])) d->dot.v[at].phase = p;
        }
    }
    char *fixed = path_join(folder, "corrected/bud_corrected_masks.tif");
    im.old = file_exists(fixed) && file_time(fixed) > counted;
    im.cells = d->dot.n;
    PUSH(d->image, im);
    return true;
}
static void take_image(LoadJob *j, const char *source, const char *folder) {
    Guard g;
    Data one = {0};
    volatile bool read = false, counted = false;
    if (TRY(&g)) { Data d = {0}; counted = read_image(&d, folder); one = d; guard_ok(&g); read = true; }
    if (!read) { log_line("Plots: %s left out: %s", folder, g.message); j->d.damaged++; return; }
    if (!counted) { j->d.unfinished++; return; }
    Data *d = &j->d;
    Image im = one.image.v[0];
    im.source = str_dup(source);
    int to[GENES];                                              /* another folder may have its channels in another order */
    for (int i = 0; i < one.genes; i++) to[i] = gene_for(d, one.gene[i], one.cmap[i]);
    for (int k = 0; k < one.dot.n; k++) {
        Dot c = one.dot.v[k];
        c.image = d->image.n;
        for (int i = 0; i < GENES; i++) c.total[i] = c.bud[i] = -1;
        for (int i = 0; i < one.genes; i++) if (to[i] >= 0) { c.total[to[i]] = one.dot.v[k].total[i]; c.bud[to[i]] = one.dot.v[k].bud[i]; }
        PUSH(d->dot, c);
    }
    PUSH(d->image, im);
    mem_free(one.dot.v); mem_free(one.image.v);
}

/* ---- the conditions ---- */
static int value_for(Variable *v, const char *name) {
    if (!*name) return -1;
    for (int i = 0; i < v->n; i++) if (str_eq(v->value[i], name)) return i;
    if (v->n == VALUES) return -1;
    snprintf(v->value[v->n], sizeof v->value[0], "%s", name);
    return v->n++;
}
/* takes a guess (one text per image) as a variable, unless it says nothing new: the same for all images, or split like one that is there */
static void variable_try(Data *d, const char *name, char **text, bool alone) {
    if (d->vars == VARS) return;
    Variable *v = &d->var[d->vars];
    memset(v, 0, sizeof *v);
    snprintf(v->name, sizeof v->name, "%s", name);
    for (int i = 0; i < d->image.n; i++) d->image.v[i].value[d->vars] = value_for(v, text[i] ? text[i] : "");
    if (v->n < (alone ? 1 : 2)) return;
    for (int k = 0; k < d->vars; k++) {
        bool same = true;
        for (int i = 0; same && i < d->image.n; i++) for (int q = 0; q < i; q++)
            if ((d->image.v[i].value[k] == d->image.v[q].value[k]) != (d->image.v[i].value[d->vars] == d->image.v[q].value[d->vars])) { same = false; break; }
        if (same) return;
    }
    d->vars++;
}
static char *name_part(const char *stem, int at) {              /* "WT_30min_02": the parts between _ - and spaces */
    for (const char *p = stem; *p;) {
        size_t n = strcspn(p, "_- ,;()");
        if (n && !at--) return str_dupn(p, n);
        p += n + (p[n] != 0);
    }
    return NULL;
}
static void variables_guess(Data *d, const Json *strains) {
    int n = d->image.n, folders = 0;
    char **t = NEW(char *, n + 1);
    bool several = false;
    for (int i = 0; i < n; i++) { const Json *s = strain_of(strains, d->image.v[i].stem); t[i] = (char *)json_text(json_get(s, "condition"), json_text(json_get(s, "strain"), "")); }
    variable_try(d, "condition", t, true);
    for (int i = 0; i < n; i++) t[i] = (char *)json_text(json_get(strain_of(strains, d->image.v[i].stem), "strain"), "");
    variable_try(d, "strain", t, false);
    for (int i = 0; i < n; i++) { t[i] = (char *)path_name(d->image.v[i].source); folders += i && !str_eq(d->image.v[i].source, d->image.v[0].source); }
    if (folders) variable_try(d, "folder", t, false);
    for (int part = 0; part < 12 && n > 2; part++) {            /* a part of the names that several images share, with a letter in it (numbers count the images) */
        Variable *v = NEW(Variable, 1);
        bool all = true, words = false;
        for (int i = 0; i < n; i++) {
            t[i] = name_part(d->image.v[i].stem, part);
            if (!t[i]) { all = false; break; }
            value_for(v, t[i]);
            for (const char *p = t[i]; *p; p++) words |= letter(*p) && !(*p >= '0' && *p <= '9');
        }
        if (all && words && v->n > 1 && v->n <= 12 && v->n < n) variable_try(d, several ? "name part" : "name", t, false);
        several |= all;
        mem_free(v);
        if (!all) break;
    }
    bool has = false, flat = d->vars > 1 && d->var[0].n < 2;
    if (flat) {                                                 /* a condition that is the same everywhere says less than the names do */
        memmove(d->var, d->var + 1, sizeof(Variable) * (size_t)--d->vars);
        for (int i = 0; i < n; i++) memmove(d->image.v[i].value, d->image.v[i].value + 1, sizeof(int) * (VARS - 1));
    }
    for (int i = 0; i < d->vars; i++) has |= str_eq(d->var[i].name, "condition");
    if (!has && d->vars) snprintf(d->var[0].name, sizeof d->var[0].name, "condition");
    if (!d->vars) { d->vars = 1; memset(&d->var[0], 0, sizeof d->var[0]); snprintf(d->var[0].name, sizeof d->var[0].name, "condition"); for (int i = 0; i < n; i++) d->image.v[i].value[0] = -1; }
    mem_free(t);
}
static char *labels_file(const char *source) {
    char *dir = is_image_folder(source) ? path_dir(source) : str_dup(source), *p = path_join(dir, "plot_labels.json");
    mem_free(dir);
    return p;
}
/* what was set by hand: {"variables": {"condition": ["WT", ...]}, "images": {"name": {"condition": "WT"}}} */
static bool variables_read(Data *d, const StrList *sources) {
    Data was = *d;
    volatile bool any = false;
    d->vars = 0;
    memset(d->var, 0, sizeof d->var);
    for (int i = 0; i < d->image.n; i++) for (int k = 0; k < VARS; k++) d->image.v[i].value[k] = -1;
    for (volatile int s = 0; s < sources->n; s++) {
        char *file = labels_file(sources->v[s]);
        if (!file_exists(file)) continue;
        Guard g;
        Json *volatile j = NULL;
        if (TRY(&g)) { j = json_load(file); guard_ok(&g); } else log_line("Plots: %s", g.message);
        const Json *vars = json_get(j, "variables"), *images = json_get(j, "images");
        if (!vars || vars->type != J_DICT) continue;
        any = true;
        for (int k = 0; k < vars->n; k++) {
            int at = 0;
            while (at < d->vars && !str_eq(d->var[at].name, vars->keys[k])) at++;
            if (at == VARS) continue;
            if (at == d->vars) { snprintf(d->var[at].name, sizeof d->var[at].name, "%s", vars->keys[k]); d->vars++; }
            const Json *list = vars->v[k];
            for (int i = 0; list->type == J_LIST && i < list->n; i++) value_for(&d->var[at], json_text(list->v[i], ""));
            for (int i = 0; i < d->image.n; i++) if (str_eq(d->image.v[i].source, sources->v[s]))
                d->image.v[i].value[at] = value_for(&d->var[at], json_text(json_get(json_get(images, d->image.v[i].stem), vars->keys[k]), ""));
        }
    }
    if (!any || !d->vars) { d->vars = was.vars; memcpy(d->var, was.var, sizeof d->var); return false; }
    return true;
}
static void labels_save(void) {
    const Data *d = &P.d;
    P.unsaved = false;
    for (volatile int s = 0; s < d->image.n; s++) {
        const char *source = d->image.v[s].source;
        bool done = false;
        for (int i = 0; i < s; i++) done |= str_eq(d->image.v[i].source, source);
        if (done) continue;
        Json *all = json_dict(), *vars = json_dict(), *images = json_dict();
        for (int k = 0; k < d->vars; k++) {
            Json *l = json_list();
            for (int i = 0; i < d->var[k].n; i++) if (*d->var[k].value[i]) json_push(l, json_str(d->var[k].value[i]));
            json_set(vars, d->var[k].name, l);
        }
        for (int i = 0; i < d->image.n; i++) if (str_eq(d->image.v[i].source, source)) {
            Json *one = json_dict();
            for (int k = 0; k < d->vars; k++) if (d->image.v[i].value[k] >= 0) json_set(one, d->var[k].name, json_str(d->var[k].value[d->image.v[i].value[k]]));
            json_set(images, d->image.v[i].stem, one);
        }
        json_set(all, "variables", vars); json_set(all, "images", images);
        char *file = labels_file(source), *text = json_dump(all, 2, false);
        Guard g;
        if (TRY(&g)) { file_write(file, text, strlen(text)); guard_ok(&g); }
        else app_toast(true, "The conditions could not be kept: %s", g.message);
        mem_free(file); mem_free(text);
    }
}
static void load_work(void *ctx) {
    LoadJob *j = ctx;
    const Json *strains = NULL;
    Guard g;
    if (*j->cfg && file_exists(j->cfg) && !dir_exists(j->cfg)) {
        Json *volatile cfg = NULL;
        if (TRY(&g)) { cfg = json_load(j->cfg); guard_ok(&g); }
        strains = json_get(cfg, "experiments");
    }
    for (int s = 0; s < j->sources.n; s++) {
        const char *source = j->sources.v[s];
        if (is_image_folder(source)) { take_image(j, source, source); continue; }
        if (!dir_exists(source)) continue;
        StrList names = dir_list(source);
        for (int i = 0; i < names.n; i++) {
            check_cancel();
            char *folder = path_join(source, names.v[i]);
            if (is_image_folder(folder)) take_image(j, source, folder);
        }
    }
    variables_guess(&j->d, strains);
    if (!variables_read(&j->d, &j->sources)) variables_guess((j->d.vars = 0, &j->d), strains);
}
static void data_free(Data *d) {
    for (int i = 0; i < d->image.n; i++) { mem_free(d->image.v[i].folder); mem_free(d->image.v[i].stem); mem_free(d->image.v[i].source); }
    for (int i = 0; i < d->genes; i++) mem_free(d->gene[i]);
    mem_free(d->dot.v); mem_free(d->image.v);
    memset(d, 0, sizeof *d);
}
static void load_now(void);
static void to_image(void);
long plots_labels_version(void) { return P.labels; }
static void changed(void) { P.version++; P.labels++; P.relay = true; ui_refresh(); }
static void load_done(void *ctx, const char *error) {
    LoadJob *j = ctx;
    P.loading = false; P.loaded = true;
    if (error) snprintf(P.problem, sizeof P.problem, "%s", error);
    else {
        /* the cells that were there keep their place and stay selected; names of genes keep the choice */
        Data was = P.d, *d = &j->d;
        char up[64] = "", along[64] = "";
        if (was.genes) { snprintf(up, sizeof up, "%s", was.gene[P.up.gene]); snprintf(along, sizeof along, "%s", was.gene[P.along.gene]); }
        for (int i = 0; i < d->dot.n; i++) d->dot.v[i].x0 = -1;
        for (int m = 0; m < d->image.n; m++) for (int q = 0; q < was.image.n; q++) if (str_eq(d->image.v[m].folder, was.image.v[q].folder)) {
            int a = 0, b = 0;
            while (a < d->dot.n && d->dot.v[a].image != m) a++;
            while (b < was.dot.n && was.dot.v[b].image != q) b++;
            for (; a < d->dot.n && d->dot.v[a].image == m; a++) {
                int k = b;
                while (k < was.dot.n && was.dot.v[k].image == q && was.dot.v[k].label < d->dot.v[a].label) k++;
                if (k >= was.dot.n || was.dot.v[k].image != q || was.dot.v[k].label != d->dot.v[a].label) continue;
                Dot *n = &d->dot.v[a], *o = &was.dot.v[k];
                n->sel = o->sel; n->x0 = n->x1 = o->x1; n->y0 = n->y1 = o->y1; n->a0 = n->a1 = o->a1;
                b = k;
            }
        }
        P.d = *d;
        data_free(&was);
        P.up.gene = P.along.gene = 0;
        for (int i = 0; i < P.d.genes; i++) { if (str_eq(P.d.gene[i], up)) P.up.gene = i; if (str_eq(P.d.gene[i], along)) P.along.gene = i; }
        if (P.split >= P.d.vars && P.split < VARS) P.split = 0;
        if (P.colour >= P.d.vars && P.colour < VARS) P.colour = CAT_NONE;
        P.var = MIN(P.var, P.d.vars - 1); P.value = MIN(P.value, MAX(P.d.var[P.var].n - 1, 0));
        P.problem[0] = 0; P.unsaved = false;
        P.selected = 0;
        for (int i = 0; i < P.d.dot.n; i++) P.selected += P.d.dot.v[i].sel;
        changed();
    }
    for (int i = 0; i < j->sources.n; i++) mem_free(j->sources.v[i]);
    mem_free(j->sources.v);
    free(j);
    if (P.again) load_now();
}
static void add_source(StrList *l, const char *folder) {
    if (!*folder || !dir_exists(folder)) return;
    char *full = path_full(folder);
    for (int i = 0; i < l->n; i++) if (str_eq(l->v[i], full)) { mem_free(full); return; }
    PUSH(*l, full);
}
static void load_now(void) {
    if (P.loading) { P.again = true; return; }
    if (P.unsaved) labels_save();
    P.again = P.stale = false; P.loading = true;
    LoadJob *j = calloc(1, sizeof *j);
    Guard g;
    if (TRY(&g)) {
        for (int i = 0; pipeline_queue_output(i); i++) add_source(&j->sources, pipeline_queue_output(i));
        add_source(&j->sources, A.outputdir);
        for (int i = 0; i < P.more.n; i++) add_source(&j->sources, P.more.v[i]);
        guard_ok(&g);
    }
    snprintf(j->cfg, sizeof j->cfg, "%s", A.cfg_file);
    app_job("Reading the counts\xe2\x80\xa6", load_work, load_done, j);
}
void plots_results_changed(void) { P.stale = true; }
static void folder_picked(const char *path, void *ctx) {
    (void)ctx;
    Guard g;
    volatile int found = 0;
    if (TRY(&g)) {
        if (is_image_folder(path) || is_results_folder(path)) { found = 1; PUSH(P.more, str_dup(path)); }
        else {                                                  /* a folder with results folders in it: all of them */
            StrList names = dir_list(path);
            for (int i = 0; i < names.n; i++) { char *p = path_join(path, names.v[i]); if (is_results_folder(p)) { found++; PUSH(P.more, p); } }
        }
        guard_ok(&g);
    }
    if (found) load_now(); else app_toast(true, "%s holds no results of buddy: choose the output folder of a run", path_name(path));
}

/* ================================================================================== the selection */
static void to_image(void) {                                    /* the light on the cells of the open image follows */
    const char *open = review_open_folder_name();
    struct { i32 *v; int n, cap; } l = {0};
    char *full = *open ? path_full(open) : NULL;
    int at = -1;
    for (int m = 0; full && m < P.d.image.n; m++) if (str_eq(P.d.image.v[m].folder, full)) at = m;
    for (int i = 0; at >= 0 && P.selected && i < P.d.dot.n; i++) if (P.d.dot.v[i].image == at && P.d.dot.v[i].sel) PUSH(l, P.d.dot.v[i].label);
    /* cells are selected, but none of them here: nothing is dimmed */
    cells_select(l.v, l.n);
    mem_free(l.v); mem_free(full);
}
static void selection_changed(void) {
    P.selected = 0;
    for (int i = 0; i < P.d.dot.n; i++) P.selected += P.d.dot.v[i].sel;
    P.version++;
    to_image();
    ui_refresh();
}
static void select_none(void) { for (int i = 0; i < P.d.dot.n; i++) P.d.dot.v[i].sel = false; selection_changed(); }
void plots_select_rows(const int *rows, int n) {
    for (int i = 0; i < P.d.dot.n; i++) P.d.dot.v[i].sel = false;
    for (int i = 0; i < n; i++) if (rows[i] >= 0 && rows[i] < P.d.dot.n) P.d.dot.v[rows[i]].sel = true;
    selection_changed();
}
static int open_image(void) {                                   /* which one is on the other side; -1: none of these */
    static char was[2048]; static int at; static long version = -1;
    const char *open = review_open_folder_name();
    if (version == P.version && str_eq(open, was)) return at;
    version = P.version; at = -1;
    snprintf(was, sizeof was, "%s", open);
    char *full = *open ? path_full(open) : NULL;
    for (int m = 0; full && m < P.d.image.n; m++) if (str_eq(P.d.image.v[m].folder, full)) at = m;
    mem_free(full);
    return at;
}
/* Shift + drag or click in the image */
static struct { Area a; bool click, on; } waiting;              /* the counts were not read yet */
static void pick(Viewer *v, Area a, bool click) {
    if (!P.loaded) { waiting.a = a; waiting.click = click; waiting.on = true; if (!P.loading) load_now(); return; }
    int at = open_image(), n = 0;
    const Cells *cs = cells_of_view(v);
    if (at < 0 || !cs) { app_toast(true, "This image has no counts yet: run step 3 first"); return; }
    Layer *masks = viewer_find(v, "DIC masks");
    i32 under = click && masks ? viewer_label_at(masks, 0, a.y0, a.x0) : 0;
    for (int i = 0; i < P.d.dot.n; i++) {
        Dot *d = &P.d.dot.v[i];
        if (d->image != at) continue;
        const Cell *c = cell_find(cs, d->label);
        if (!c) continue;
        if (click) { if (d->label == under) { d->sel = !d->sel; n++; } }
        else if (c->cy >= a.y0 && c->cy < a.y1 && c->cx >= a.x0 && c->cx < a.x1) { d->sel = true; n++; }
    }
    if (n) { cells_choose(v, 0, false); selection_changed(); }
}

/* ================================================================================== what is shown */
static float measure(const Dot *c, Measure m) {                 /* -1: this cell has no such number */
    if (m.kind == M_AREA) return c->area;
    if (m.kind == M_PHASE) return 0;
    if (m.gene >= P.d.genes || c->total[m.gene] < 0) return -1;
    if (m.kind == M_RNA) return c->total[m.gene];
    if (!c->budded) return -1;                                  /* only cells with a bud have a share in it */
    return m.kind == M_BUD ? c->bud[m.gene] : c->total[m.gene] > 0 ? 100 * c->bud[m.gene] / c->total[m.gene] : -1;
}
static void measure_name(char *out, size_t cap, Measure m) {
    const char *g = m.gene < P.d.genes ? P.d.gene[m.gene] : "";
    if (m.kind == M_AREA) snprintf(out, cap, "Cell size (\xc2\xb5m\xc2\xb2)");
    else if (m.kind == M_PHASE) snprintf(out, cap, "Cell cycle (%% of the cells)");
    else snprintf(out, cap, m.kind == M_RNA ? "%s RNAs per cell" : m.kind == M_BUD ? "%s RNAs in the bud" : "%s share in the bud (%%)", g);
}
static bool is_share(Measure m) { return m.kind == M_SHARE || m.kind == M_PHASE; }
static int cat_count(int cat) {                                 /* one more for "none", when there are cells without */
    if (cat == CAT_NONE) return 1;
    if (cat == CAT_PHASE) return PHASES;
    if (cat == CAT_IMAGE) return P.d.image.n;
    bool none = P.d.var[cat].n == 0;
    for (int i = 0; i < P.d.image.n; i++) none |= P.d.image.v[i].value[cat] < 0;
    return P.d.var[cat].n + none;
}
static int cat_of(const Dot *c, int cat) {
    if (cat == CAT_NONE) return 0;
    if (cat == CAT_PHASE) return c->phase;
    if (cat == CAT_IMAGE) return c->image;
    int v = P.d.image.v[c->image].value[cat];
    return v < 0 ? P.d.var[cat].n : v;
}
static const char *cat_value(int cat, int i) {
    if (cat == CAT_PHASE) return PHASE[i];
    if (cat == CAT_IMAGE) return P.d.image.v[i].stem;
    if (cat == CAT_NONE) return "all cells";
    return i >= P.d.var[cat].n ? (P.d.var[cat].n ? "no value" : "all cells") : *P.d.var[cat].value[i] ? P.d.var[cat].value[i] : "(no name)";
}
static const char *cat_name(int cat) { return cat == CAT_PHASE ? "cell cycle phase" : cat == CAT_IMAGE ? "image" : cat == CAT_NONE ? "none" : P.d.var[cat].name; }
static Color phase_color(int f, bool paper) {
    static const Color dark[] = { 0xffb9c0cb, 0xff2fa58c, 0xff8b6fd6, 0xffd97b48, 0xffdfe2e7 };
    if (paper) return dark[f];
    return f == PHASES - 1 ? 0xff69707d : f == 0 ? 0xff8f97a5 : viewer_phase_color(PHASE[f]);
}
static Color cat_color(int cat, int i, bool paper) {
    static const Color light[] = { 0xff257de0, 0xfff47230, 0xff00b894, 0xfff2a600, 0xffee7fac, 0xff008a17, 0xff6a4ce2, 0xffec4647 };
    static const Color dark[] = { 0xff338ced, 0xffe76624, 0xff00a888, 0xffd28e05, 0xffe24d8b, 0xff0aac23, 0xff9887ef, 0xffeb6263 };
    if (cat == CAT_PHASE) return phase_color(i, paper);
    if (cat < 0 || cat >= VARS || i >= P.d.var[cat].n || i >= COUNT(dark)) return paper ? 0xff8a8f99 : 0xff8f97a5;      /* a ninth one gets no colour of its own: the name says which it is */
    return paper ? light[i] : dark[i];
}
static Color gene_color(Measure m, bool paper) {
    if (m.kind == M_AREA || m.gene >= P.d.genes) return paper ? 0xff5b616c : 0xffc9ced6;
    Color c = viewer_colormap_color(P.d.cmap[m.gene]);
    return paper ? color_mix(c, 0xff000000, 0.28) : viewer_marker_color(P.d.cmap[m.gene], true);
}
static Color dot_color(const Dot *c, bool paper) { return P.colour == CAT_NONE ? gene_color(P.up, paper) : cat_color(P.colour, cat_of(c, P.colour), paper); }

static int by_float(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return (x > y) - (x < y); }
static double median(float *v, int n) {
    if (!n) return -1;
    qsort(v, (size_t)n, sizeof *v, by_float);
    return n & 1 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
}
static double nice_step(double top) {
    double p = pow(10, floor(log10(MAX(top, 1) / 5)));
    static const double k[] = { 1, 2, 5, 10 };
    for (int i = 0; i < 4; i++) if (top / (k[i] * p) <= 6) return MAX(k[i] * p, 1);
    return 10 * p;
}
static double axis_end(Measure m, double most) { double step = nice_step(most); return is_share(m) ? 100 : MAX(ceil(most * 1.02 / step) * step, step); }
static double way(void) { double t = ui_since(P.changed, 0.45); return t * t * (3 - 2 * t); }
static bool columns(void) { return P.up.kind == M_PHASE || !P.numbers; }
static void lay_out(Rect r, bool glide) {
    Data *d = &P.d;
    int n = d->dot.n;
    double t = way(), most = 0, most_x = 0;
    P.laid = r;
    float *v = NEW(float, n + 1), *w = NEW(float, n + 1);
    mem_free(P.col);
    P.cats = columns() ? cat_count(P.split) : 1;
    P.hues = columns() && P.up.kind != M_PHASE && P.colour != P.split ? cat_count(P.colour) : 1;
    if (P.cats * P.hues > COLUMNS) P.hues = 1;
    P.cats = MIN(P.cats, COLUMNS);
    P.col = NEW(Column, P.cats * P.hues + 1);
    int *at = NEW(int, n + 1);
    for (int i = 0; i < n; i++) {
        Dot *c = &d->dot.v[i];
        v[i] = measure(c, P.up); w[i] = columns() ? 0 : measure(c, P.along);
        if (w[i] < 0) v[i] = -1;
        at[i] = 0;
        if (columns()) { int a = cat_of(c, P.split); at[i] = a >= P.cats ? -1 : a * P.hues + (P.hues > 1 ? cat_of(c, P.colour) : 0); }
        if (at[i] < 0) v[i] = -1;
        if (v[i] >= 0) { most = MAX(most, v[i]); most_x = MAX(most_x, w[i]); P.col[at[i]].phase[c->phase]++; }
        if (glide && c->x0 >= 0) { c->x0 += (float)((c->x1 - c->x0) * t); c->y0 += (float)((c->y1 - c->y0) * t); c->a0 += (float)((c->a1 - c->a0) * t); }
    }
    P.top = axis_end(P.up, most); P.right = axis_end(P.along, most_x);
    int crowd = 1;
    float *some = NEW(float, n + 1);
    int *order = NEW(int, n + 1);
    for (int k = 0; k < P.cats * P.hues; k++) {
        int cells = 0;
        for (int i = 0; i < n; i++) cells += v[i] >= 0 && at[i] == k;
        P.col[k].cells = cells;
        crowd = MAX(crowd, cells);
        double group = 1.0 / P.cats, inner = group * (P.hues > 1 ? 0.9 : 1) / P.hues;
        P.col[k].x0 = (k / P.hues) * group + (group - inner * P.hues) / 2 + (k % P.hues) * inner;
        P.col[k].x1 = P.col[k].x0 + inner;
    }
    P.radius = CLAMP(3.1 * sqrt(400.0 / crowd), 1.8, 4.6);        /* a few cells: larger dots */
    double px = 2.25 * P.radius * ui_scale;
    double tight = px;
    int rows = MAX((int)(r.h / px), 8);
    if ((P.up.kind == M_RNA || P.up.kind == M_BUD) && r.h / P.top > 0.68 * px) rows = (int)P.top;      /* room for a row of its own for every number */
    for (int k = 0; columns() && P.up.kind != M_PHASE && k < P.cats * P.hues; k++) {
        /* cells of about the same value lie side by side, so that the shape shows how many there are */
        Column *q = &P.col[k];
        int *count = NEW(int, rows + 2), *seen = NEW(int, rows + 2), m = 0, full = 1;
        double middle = (q->x0 + q->x1) / 2, wide = MIN((q->x1 - q->x0) * r.w * 0.84, S(420));
        for (int i = 0; i < n; i++) if (v[i] >= 0 && at[i] == k) { some[m] = v[i]; order[m++] = i; full = MAX(full, ++count[(int)(v[i] / P.top * rows + 1e-4)]); }
        double pitch = MIN(px, wide / full);
        tight = MIN(tight, pitch);
        for (int z = 0; z < m; z++) {
            Dot *c = &d->dot.v[order[z]];
            int row = (int)(v[order[z]] / P.top * rows + 1e-4), nth = seen[row]++, side = nth & 1 ? (nth + 1) / 2 : -(nth / 2);
            c->x1 = (float)(middle + (side + (count[row] & 1 ? 0 : -0.5)) * pitch / MAX(r.w, 1));
            c->y1 = (float)(v[order[z]] / P.top);
        }
        q->median = median(some, m);
        mem_free(count); mem_free(seen);
    }
    P.radius = CLAMP(tight / 2.25 / ui_scale, 0.7 * P.radius, P.radius);    /* many cells of the same value side by side stay dots */
    for (int i = 0; i < n; i++) {
        Dot *c = &d->dot.v[i];
        if (!columns() && v[i] >= 0) { c->x1 = (float)(w[i] / P.right); c->y1 = (float)(v[i] / P.top); }
        c->a1 = v[i] >= 0 && P.up.kind != M_PHASE;
        c->c = dot_color(c, false);
        if (c->x0 < 0) { c->x0 = c->x1; c->y0 = 0; c->a0 = 0; }    /* new: it rises from the axis */
        if (!glide) { c->x0 = c->x1; c->y0 = c->y1; c->a0 = c->a1; }
    }
    for (int m = 0; m < d->image.n; m++) {
        bool *in = NEW(bool, P.cats * P.hues);
        for (int i = 0; i < n; i++) if (d->dot.v[i].image == m && v[i] >= 0) in[at[i]] = true;
        for (int k = 0; k < P.cats * P.hues; k++) P.col[k].images += in[k];
        mem_free(in);
    }
    if (glide) P.changed = ui_time();
    mem_free(v); mem_free(w); mem_free(some); mem_free(order); mem_free(at);
}

/* ================================================================================== the plot */
static void go_to(int image, i32 label) {
    if (pipeline_busy()) { app_toast(true, "A run is going on: the image can be opened when it is done"); return; }
    if (image != open_image()) review_open_image(P.d.image.v[image].folder);
    else if (label) cells_choose(A.viewer, 0, false);
    P.wanted = P.going = P.open;                               /* from the plot: turn to the image that was just asked for */
    ui_refresh();
}
static void cell_text(char *tip, size_t cap, const Dot *c, int more) {
    const Data *d = &P.d;
    size_t n = (size_t)snprintf(tip, cap, "%s, cell %d", d->image.v[c->image].stem, c->label);
    if (c->phase < PHASES - 1 && n < cap) n += (size_t)snprintf(tip + n, cap - n, "  (%s)", PHASE[c->phase]);
    for (int g = 0; g < d->genes && n < cap; g++) if (c->total[g] >= 0) {
        n += (size_t)snprintf(tip + n, cap - n, "\n%s: %.0f", d->gene[g], c->total[g]);
        if (c->budded && n < cap) n += (size_t)snprintf(tip + n, cap - n, ", %.0f in the bud", c->bud[g]);
    }
    if (more && n < cap) n += (size_t)snprintf(tip + n, cap - n, "\n+ %d more cell%s at this place", more, more == 1 ? "" : "s");
}
static void number(char *t, size_t cap, double v, bool share) { snprintf(t, cap, v >= 10 || v == floor(v) ? "%.0f%s" : "%.1f%s", v, share ? " %" : ""); }

static void draw_phases(Rect p, const Ink *ink, bool can) {
    double pitch = (double)p.w / MAX(P.cats, 1);
    for (int k = 0; k < P.cats; k++) {
        const Column *c = &P.col[k];
        int w = (int)MIN(pitch * 0.62, S(150)), x = p.x + (int)(pitch * (k + 0.5)) - w / 2, all = MAX(c->cells, 1);
        double y = p.y + p.h;
        for (int f = 0; f < PHASES; f++) {
            double part_of = (double)c->phase[f] / all;
            if (!ink->paper) { ui_push_id("bar", k * PHASES + f); part_of = ui_ease(ui_id("part"), part_of, 0.3); ui_pop_id(); }
            double h = part_of * p.h;
            if (!c->phase[f]) { y -= h; continue; }
            Rect b = rect(x, (int)(y - h + 0.5), w, MAX((int)(y + 0.5) - (int)(y - h + 0.5) - S(2), 1));
            y -= h;
            Color fill = phase_color(f, ink->paper);
            int here = 0;
            for (int i = 0; P.selected && i < P.d.dot.n; i++) here += P.d.dot.v[i].sel && P.d.dot.v[i].phase == f && cat_of(&P.d.dot.v[i], P.split) == k;
            if (P.selected && !ink->paper) {                      /* bright as far as its cells are selected */
                draw_round(b, S(4), color_alpha(fill, 0.3));
                int part = (int)(b.h * (double)here / c->phase[f] + 0.5);
                if (part) draw_round(rect(b.x, b.y + b.h - part, b.w, part), S(4), fill);
            } else draw_round(b, S(4), fill);
            char t[160];
            const char *name = f == PHASES - 1 ? "not known" : PHASE[f];
            snprintf(t, sizeof t, "%s  %.0f %%", name, 100.0 * c->phase[f] / all);
            bool dark = ink->paper ? f == 2 || f == 1 : f == PHASES - 1 || (P.selected && here * 2 < c->phase[f]);
            if (b.h >= S(15) && text_width(t, FONT_NORMAL) < w - S(8)) draw_text_in(b, t, FONT_NORMAL, dark ? 0xffffffff : 0xff20242b, ALIGN_CENTER);
            if (can && ui_hovered(b) && !P.drag) {
                snprintf(t, sizeof t, "%s, %s: %d of %d cells\nClick to select them", cat_value(P.split, k), name, c->phase[f], c->cells);
                draw_round_frame(b, S(4), S(1), 0xffffffff);
                ui_tooltip_now(t);
                ui_cursor(CUR_HAND);
                if (ui_mouse_pressed(0)) {
                    bool add = ui_mods() & MOD_SHIFT;
                    for (int i = 0; i < P.d.dot.n; i++) { Dot *q = &P.d.dot.v[i]; bool in = q->phase == f && cat_of(q, P.split) == k; q->sel = in || (add && q->sel); }
                    selection_changed();
                }
            }
        }
    }
}
static void draw_dots(Rect p, const Ink *ink, bool can) {
    Data *d = &P.d;
    double t = ink->paper ? 1 : way(), k = ui_scale, radius = P.radius * k, near = 9 * k;
    int hit = -1, mx = ui_mouse_x(), my = ui_mouse_y();
    bool over = can && ui_hovered(p) && t >= 1 && !P.drag;
    double alpha = columns() ? (P.radius > 3.4 ? 0.85 : 0.7) : 0.62;      /* cells with the same two numbers lie on each other: the place gets brighter */
    for (int pass = 0; pass < 2; pass++) for (int i = 0; i < d->dot.n; i++) {      /* the selected ones on top */
        const Dot *c = &d->dot.v[i];
        double a = ink->paper ? c->a1 : c->a0 + (c->a1 - c->a0) * t;
        if (a <= 0.01 || (P.selected && c->sel) != pass) continue;
        double x = p.x + (c->x0 + (c->x1 - c->x0) * t) * p.w, y = p.y + p.h - (c->y0 + (c->y1 - c->y0) * t) * p.h;
        Color col = ink->paper ? dot_color(c, true) : c->c;
        if (pass) { draw_disc(x, y, radius + 1.4 * k, color_alpha(ink->text, a)); draw_disc(x, y, radius, color_alpha(col, a)); }
        else draw_disc(x, y, radius, color_alpha(col, a * (P.selected ? 0.28 : alpha)));
        if (over && c->a1 > 0) { double q = hypot(x - mx, y - my); if (q <= near) { near = q; hit = i; } }
    }
    int open = open_image();
    for (int i = 0; !ink->paper && cells_chosen() && i < d->dot.n; i++) {      /* the cell in the light on the other side */
        const Dot *c = &d->dot.v[i];
        if (c->image == open && c->label == cells_chosen() && c->a1 > 0) draw_ring(p.x + c->x1 * p.w, p.y + p.h - c->y1 * p.h, radius + 4 * k, 1.6 * k, 0xffffffff);
    }
    float *some = NEW(float, d->dot.n + 1);
    for (int g = 0; columns() && g < P.cats * P.hues; g++) {
        const Column *c = &P.col[g];
        double x0 = p.x + c->x0 * p.w, w = (c->x1 - c->x0) * p.w, mid = x0 + w / 2, half = MIN(w * 0.30, S(74));
        if (!c->cells) { if (P.hues == 1) draw_text_in(rect((int)x0, p.y + p.h - S(28), (int)w, S(20)), "no cells", FONT_SMALL, ink->dim, ALIGN_CENTER); continue; }
        ui_push_id("column", g);
        double at = c->median / P.top;
        if (!ink->paper) at = ui_ease(ui_id("median"), at, 0.45);
        ui_pop_id();
        double y = p.y + p.h - at * p.h;
        /* the images by themselves: a ring at the median of each. Cells of one image are not independent, images nearly are */
        for (int m = 0, r = 0; c->images > 1 && c->images <= 12 && P.hues == 1 && w > S(90) && t >= 1 && m < d->image.n; m++) {
            int n = 0;
            for (int i = 0; i < d->dot.n; i++) if (d->dot.v[i].image == m && cat_of(&d->dot.v[i], P.split) == g) { float v = measure(&d->dot.v[i], P.up); if (v >= 0) some[n++] = v; }
            if (!n) continue;
            double x = mid + (r++ - (c->images - 1) / 2.0) * MIN(2 * half / c->images, 15 * k), v = median(some, n), ry = p.y + p.h - v / P.top * p.h;
            draw_disc(x, ry, 5.6 * k, ink->back);
            draw_ring(x, ry, 3.9 * k, 1.5 * k, ink->text);
            if (over && hypot(x - mx, ry - my) < 6 * k) {
                char tip[400], num[32];
                number(num, sizeof num, v, is_share(P.up));
                snprintf(tip, sizeof tip, "%s\nmedian of this image: %s (%d cells)", d->image.v[m].stem, num, n);
                ui_tooltip_now(tip);
                hit = -1; over = false;
            }
        }
        draw_line(mid - half, y, mid + half, y, 4.5 * k, color_alpha(ink->back, 0.8));
        draw_line(mid - half, y, mid + half, y, 2 * k, ink->text);
        char num[32];
        number(num, sizeof num, c->median, is_share(P.up));
        int style = P.hues > 1 ? FONT_SMALL : FONT_NORMAL | FONT_BOLD, tw = text_width(num, style), nx = (int)(mid + half) + S(5);
        if (nx + tw > x0 + w + S(8)) continue;
        draw_round(rect(nx - S(2), (int)y - S(9), tw + S(4), S(18)), S(4), color_alpha(ink->back, 0.75));
        draw_text_in(rect(nx, (int)y - S(9), tw + S(4), S(18)), num, style, ink->text, ALIGN_LEFT);
    }
    mem_free(some);
    if (hit >= 0 && over) {
        Dot *c = &d->dot.v[hit];
        double x = p.x + c->x1 * p.w, y = p.y + p.h - c->y1 * p.h;
        draw_disc(x, y, radius + 3.5 * k, color_alpha(c->c, 0.35));
        draw_disc(x, y, radius + 1.5 * k, 0xffffffff);
        draw_disc(x, y, radius, c->c);
        int more = 0;
        for (int i = 0; i < d->dot.n; i++) more += i != hit && d->dot.v[i].a1 > 0 && d->dot.v[i].x1 == c->x1 && d->dot.v[i].y1 == c->y1;
        char tip[700];
        cell_text(tip, sizeof tip, c, more);
        snprintf(tip + strlen(tip), sizeof tip - strlen(tip), "\nClick to select, double-click to see it");
        ui_tooltip_now(tip);
        ui_cursor(CUR_HAND);
        if (ui_double_click()) {
            for (int i = 0; i < d->dot.n; i++) d->dot.v[i].sel = i == hit;
            selection_changed();
            go_to(c->image, c->label);
        } else if (ui_mouse_pressed(0)) {
            bool add = ui_mods() & MOD_SHIFT, was = c->sel;
            for (int i = 0; i < d->dot.n; i++) if (i == hit) d->dot.v[i].sel = !add || !was; else if (!add) d->dot.v[i].sel = false;
            selection_changed();
        }
    } else if (can && t >= 1 && ui_hovered(rect_inset(p, -S(24))) && ui_mouse_pressed(0)) { P.drag = true; P.px = mx; P.py = my; }
    if (P.drag) {
        bool far_ = abs(mx - P.px) > S(3) || abs(my - P.py) > S(3), add = ui_mods() & MOD_SHIFT;
        double x0 = MIN(mx, P.px), x1 = MAX(mx, P.px), y0 = MIN(my, P.py), y1 = MAX(my, P.py);
        if (far_) { draw_rect(rect((int)x0, (int)y0, (int)(x1 - x0), (int)(y1 - y0)), 0x18ffffff); draw_box(x0, y0, x1, y1, 1.2 * k, ink->text); }
        if (!ui_mouse_down(0)) {
            P.drag = false;
            for (int i = 0; i < d->dot.n; i++) {
                Dot *c = &d->dot.v[i];
                double x = p.x + c->x1 * p.w, y = p.y + p.h - c->y1 * p.h;
                bool in = far_ && c->a1 > 0 && x >= x0 && x <= x1 && y >= y0 && y <= y1;
                c->sel = in || (add && c->sel);
            }
            selection_changed();
        }
    }
}
static void draw_plot(Rect r, const Ink *ink, bool can) {
    draw_rect(r, ink->back);
    Rect in = rect(r.x + S(28), r.y + S(20), r.w - S(56), r.h - S(32));
    char t[200], u[100];
    measure_name(t, sizeof t, P.up);
    Rect head = cut_top(&in, S(26));
    draw_text_in(head, t, FONT_BIG | FONT_BOLD, ink->text, ALIGN_LEFT);
    /* the colours, where they are not already named below the columns */
    bool named = columns() && (P.up.kind == M_PHASE || P.colour == P.split || P.hues > 1);
    cut_left(&head, text_width(t, FONT_BIG | FONT_BOLD) + S(20));
    for (int i = cat_count(P.colour) - 1; P.colour != CAT_NONE && !named && i >= 0; i--) {
        const char *n = cat_value(P.colour, i);
        int w = text_width(n, FONT_SMALL) + S(26);
        if (w > head.w) break;
        Rect q = cut_right(&head, w);
        draw_disc(q.x + S(12), q.y + q.h / 2.0, 4 * ui_scale, cat_color(P.colour, i, ink->paper));
        draw_text_in(rect(q.x + S(20), q.y, q.w - S(20), q.h), n, FONT_SMALL, ink->dim, ALIGN_LEFT);
    }
    cut_top(&in, S(14));
    Rect names = cut_bottom(&in, columns() ? P.hues > 1 ? S(62) : S(46) : S(48));
    cut_left(&in, S(44)); cut_left(&names, S(44));
    Rect p = in;
    if (p.w < S(60) || p.h < S(60)) return;
    if (!ink->paper) {
        bool size = p.x != P.laid.x || p.y != P.laid.y || p.w != P.laid.w || p.h != P.laid.h;
        if (P.relay || size) { bool glide = P.relay && P.laid.w; P.relay = false; lay_out(p, glide); }
        P.plot = r;
    }
    double top = P.top, step = is_share(P.up) ? 20 : nice_step(top);
    for (double v = 0; v <= top + 1e-9; v += step) {
        int y = p.y + p.h - (int)(v / top * p.h + 0.5);
        draw_rect(rect(p.x, y, p.w, MAX(S(1), 1)), v ? ink->grid : color_mix(ink->grid, ink->dim, 0.5));
        snprintf(t, sizeof t, "%g", v);
        draw_text_in(rect(p.x - S(76), y - S(10), S(66), S(20)), t, FONT_NORMAL, ink->dim, ALIGN_RIGHT);
    }
    if (P.up.kind == M_PHASE) draw_phases(p, ink, can); else draw_dots(p, ink, can);
    if (!columns()) {
        step = is_share(P.along) ? 20 : nice_step(P.right);
        for (double v = 0; v <= P.right + 1e-9; v += step) {
            int x = p.x + (int)(v / P.right * p.w + 0.5);
            draw_rect(rect(x, p.y + p.h, MAX(S(1), 1), S(4)), ink->dim);
            snprintf(t, sizeof t, "%g", v);
            draw_text_in(rect(x - S(40), names.y + S(6), S(80), S(18)), t, FONT_NORMAL, ink->dim, ALIGN_CENTER);
        }
        measure_name(t, sizeof t, P.along);
        snprintf(u, sizeof u, "%d cells", P.col[0].cells);
        draw_text_in(rect(names.x, names.y + S(26), names.w, S(20)), t, FONT_NORMAL | FONT_BOLD, ink->text, ALIGN_CENTER);
        draw_text_in(rect(names.x, names.y + S(26), names.w, S(20)), u, FONT_SMALL, ink->dim, ALIGN_RIGHT);
        return;
    }
    for (int k = 0; k < P.cats; k++) {
        Rect n = rect(p.x + p.w * k / P.cats + S(3), names.y + S(6), p.w / P.cats - S(6), names.h - S(6));
        int cells = 0;
        for (int h = 0; h < P.hues; h++) {
            const Column *c = &P.col[k * P.hues + h];
            cells += c->cells;
            if (P.hues < 2) continue;
            Rect q = rect(p.x + (int)(c->x0 * p.w), n.y, (int)((c->x1 - c->x0) * p.w), S(16));
            const char *name = cat_value(P.colour, h);
            int w = MIN(text_width(name, FONT_SMALL), q.w - S(10));
            if (w < S(6)) { draw_disc(q.x + q.w / 2.0, q.y + q.h / 2.0, 3.4 * ui_scale, cat_color(P.colour, h, ink->paper)); continue; }
            int x = q.x + (q.w - w - S(10)) / 2;
            draw_disc(x + S(3), q.y + q.h / 2.0, 3.4 * ui_scale, cat_color(P.colour, h, ink->paper));
            draw_text_in(rect(x + S(10), q.y, w + S(2), q.h), name, FONT_SMALL, ink->dim, ALIGN_LEFT);
        }
        if (P.hues > 1) cut_top(&n, S(18));
        draw_text_in(cut_top(&n, S(19)), cat_value(P.split, k), FONT_NORMAL | FONT_BOLD, ink->text, ALIGN_CENTER);
        snprintf(t, sizeof t, P.up.kind == M_BUD || P.up.kind == M_SHARE ? "%d with a bud" : "%d cells", cells);
        draw_text_in(cut_top(&n, S(16)), t, FONT_SMALL, ink->dim, ALIGN_CENTER);
    }
}
static void tell(Rect r, const char *head, const char *text) {
    draw_rect(r, T.canvas);
    draw_text_in(rect(r.x, r.y + r.h / 2 - S(34), r.w, S(28)), head, FONT_BIG | FONT_BOLD, T.text, ALIGN_CENTER);
    draw_text_in(rect(r.x, r.y + r.h / 2 - S(2), r.w, S(22)), text, FONT_NORMAL, T.text_dim, ALIGN_CENTER);
}
void plots_canvas(Rect r) {
    if (console_open()) { Rect c = cut_bottom(&r, console_height(r)); console_draw(c); if (console_picture(r)) return; }
    if (!P.d.dot.n) {
        if (P.loading || !P.loaded) { draw_rect(r, T.canvas); if (P.loading) ui_spinner(r.x + r.w / 2.0, r.y + r.h / 2.0, 17 * ui_scale, T.accent_hover); return; }
        tell(r, "No counts yet", *P.problem ? P.problem : "Run steps 1-3 of the pipeline, or add a results folder on the left.");
        return;
    }
    Ink ink = { T.canvas, 0xffffffff, T.text_dim, 0xff1c1f25, false };
    clip_push(r);
    draw_plot(r, &ink, true);
    clip_pop();
    if (P.selected && ui_key(KEY_ESCAPE, 0)) select_none();
}

/* ================================================================================== on the left */
static bool is_same(Measure a, Measure b) { return a.kind == b.kind && (a.gene == b.gene || a.kind == M_AREA || a.kind == M_PHASE); }
static int measures(Measure *m, bool up) {
    int n = 0;
    for (int kind = M_RNA; kind <= M_SHARE; kind++) for (int g = 0; g < P.d.genes; g++) m[n++] = (Measure){ kind, g };
    m[n++] = (Measure){ M_AREA, 0 };
    if (up) m[n++] = (Measure){ M_PHASE, 0 };
    return n;
}
static Rect field(Rect *col, const char *label) {
    Rect row = cut_top(col, ROW);
    cut_top(col, GAP);
    draw_text_in(cut_left(&row, S(58)), label, FONT_NORMAL, T.text_dim, ALIGN_LEFT);
    return row;
}
static void axes(Rect *col) {
    enum { MOST = 3 * GENES + 2 };
    static char up_name[MOST][100], along_name[MOST][100];       /* the open list keeps pointing at them */
    static const char *up_item[MOST], *along_item[MOST + VARS + 2], *colour_item[VARS + 2];
    Measure m[MOST];
    int n = measures(m, true), at = 0, now_at;
    for (int i = 0; i < n; i++) { measure_name(up_name[i], sizeof up_name[i], m[i]); up_item[i] = up_name[i]; if (is_same(m[i], P.up)) at = i; }
    if (ui_combo(field(col, "Up"), "up", up_item, n, &at, 0)) { P.up = m[at]; changed(); }
    /* along: what splits the cells first, then the numbers */
    int cat[VARS + 2], cats = 0;
    for (int i = 0; i < P.d.vars; i++) cat[cats++] = i;
    cat[cats++] = CAT_PHASE; cat[cats++] = CAT_IMAGE;
    if (P.up.kind == M_PHASE) cat[cats - 2] = CAT_IMAGE, cats--;
    at = 0;
    for (int i = 0; i < cats; i++) { along_item[i] = cat_name(cat[i]); if (!P.numbers && cat[i] == P.split) at = i; }
    n = P.up.kind == M_PHASE ? 0 : measures(m, false);
    for (int i = 0; i < n; i++) { measure_name(along_name[i], sizeof along_name[i], m[i]); along_item[cats + i] = along_name[i]; if (P.numbers && is_same(m[i], P.along)) at = cats + i; }
    now_at = at;
    if (P.up.kind == M_PHASE && P.split == CAT_PHASE) { P.split = 0; changed(); }
    if (ui_combo(field(col, "Along"), "along", along_item, cats + n, &at, 0) && at != now_at) {
        P.numbers = at >= cats;
        if (P.numbers) P.along = m[at - cats]; else P.split = cat[at];
        changed();
    }
    int c = 0, colour[VARS + 2];
    colour[c] = CAT_NONE; colour_item[c++] = "none";
    for (int i = 0; i < P.d.vars; i++) { colour[c] = i; colour_item[c++] = P.d.var[i].name; }
    colour[c] = CAT_PHASE; colour_item[c++] = "cell cycle phase";
    at = 0;
    for (int i = 0; i < c; i++) if (colour[i] == P.colour) at = i;
    if (ui_combo(field(col, "Colour"), "colour", colour_item, c, &at, P.up.kind == M_PHASE ? UI_DISABLED : 0)) { P.colour = colour[at]; changed(); }
}
static void by_hand(void) { P.unsaved = true; changed(); }
static void new_value(Variable *v) {
    if (v->n == VALUES) return;
    P.value = v->n;
    v->value[v->n++][0] = 0;
    ui_push_id("value", P.value); ui_focus("name"); ui_pop_id();
    by_hand();
}
static void conditions(Rect *col) {
    Data *d = &P.d;
    Rect row = cut_top(col, ROW);
    ui_heading(&(Rect){ row.x, row.y, row.w - S(110), row.h }, "Conditions");
    if (ui_button(cut_right(&row, S(96)), "+  Variable", d->vars < VARS ? 0 : UI_DISABLED)) {
        Variable *v = &d->var[d->vars];
        memset(v, 0, sizeof *v);
        snprintf(v->name, sizeof v->name, d->vars ? "variable %d" : "condition", d->vars + 1);
        for (int i = 0; i < d->image.n; i++) d->image.v[i].value[d->vars] = -1;
        P.var = d->vars++; P.value = 0;
        ui_focus("variable");
        by_hand();
    }
    ui_tooltip(rect(row.x + row.w, row.y, S(96), row.h), "One more thing that differs between the images, for example the strain or the time.");
    cut_top(col, GAP);
    if (d->vars > 1) {
        const char *names[VARS];
        for (int i = 0; i < d->vars; i++) names[i] = d->var[i].name;
        if (ui_tabs(cut_top(col, S(28)), names, d->vars, &P.var)) P.value = 0;
        cut_top(col, S(6));
    }
    Variable *v = &d->var[P.var];
    row = field(col, "Name");
    ui_push_id("variable", P.var);
    ui_pop_id();
    if (ui_text(row, "variable", v->name, sizeof v->name, UI_LEFT)) by_hand();
    /* the values: the chosen one is given to the images that are clicked below */
    int gone = -1;
    for (int k = 0; k < v->n; k++) {
        ui_push_id("value", k);
        Rect line = cut_top(col, S(28)), all = line;
        cut_top(col, S(3));
        int images = 0;
        for (int i = 0; i < d->image.n; i++) images += d->image.v[i].value[P.var] == k;
        double on = ui_ease(ui_id("on"), k == P.value, 0.16), over = ui_ease(ui_id("over"), ui_hovered(all), 0.12);
        draw_round(all, S(6), color_mix(color_mix(T.panel, T.panel_alt, over), T.select, on * 0.8));
        Rect dot = cut_left(&line, S(26)), x = cut_right(&line, S(26)), n = cut_right(&line, S(66));
        draw_disc(dot.x + S(13), dot.y + dot.h / 2.0, 5 * ui_scale, cat_color(P.var, k, false));
        if (ui_button(rect_inset(x, S(2)), "\xc3\x97", UI_FLAT)) gone = k;
        ui_tooltip(x, "Take this one away; its images have none then");
        if (ui_touch(ui_id("dot"), dot).pressed || ui_touch(ui_id("n"), n).pressed) { P.value = k; ui_refresh(); }
        if (ui_hovered(line) && ui_mouse_pressed(0)) P.value = k;
        if (ui_text(rect_inset(line, S(2)), "name", v->value[k], sizeof v->value[k], UI_LEFT)) by_hand();
        char t[40];
        snprintf(t, sizeof t, "%d image%s", images, images == 1 ? "" : "s");
        draw_text_in(n, t, FONT_SMALL, T.text_dim, ALIGN_RIGHT);
        ui_pop_id();
    }
    if (gone >= 0) {
        for (int i = 0; i < d->image.n; i++) { int *q = &d->image.v[i].value[P.var]; *q = *q == gone ? -1 : *q > gone ? *q - 1 : *q; }
        memmove(v->value[gone], v->value[gone + 1], sizeof v->value[0] * (size_t)(--v->n - gone));
        P.value = CLAMP(P.value > gone ? P.value - 1 : P.value, 0, MAX(v->n - 1, 0));
        ui_focus_none();
        by_hand();
    }
    row = cut_top(col, ROW);
    if (ui_button(cut_left(&row, S(84)), "+  New", v->n < VALUES ? 0 : UI_DISABLED)) new_value(v);
    cut_top(col, S(10));
    /* the images: a click, or a drag over several, gives them the chosen value */
    char t[200];
    if (v->n) snprintf(t, sizeof t, "Click or drag over the images that are %s:", *v->value[P.value] ? v->value[P.value] : "this one");
    else snprintf(t, sizeof t, "Images");
    ui_wrap(col, t, T.text_dim);
    cut_top(col, S(4));
    if (!ui_mouse_down(0)) P.painting = false;
    int open = open_image();
    for (int i = 0; i < d->image.n; i++) {
        Image *im = &d->image.v[i];
        Rect line = cut_top(col, S(24)), all = line;
        ui_push_id("image", i);
        bool in = ui_hovered(all);
        if (in) draw_round(all, S(5), T.panel_alt);
        if (in && ui_mouse_pressed(0) && v->n) { P.painting = true; P.given = im->value[P.var] == P.value ? -1 : P.value; }      /* a click on one that has it takes it off again */
        if (P.painting && in && im->value[P.var] != P.given) {
            bool first = true;                                    /* a new variable comes into the plot with its first image */
            for (int m = 0; m < d->image.n; m++) first &= d->image.v[m].value[P.var] < 0;
            if (first && P.split != P.var && P.colour != P.var) { if (columns()) P.split = P.var; else P.colour = P.var; }
            im->value[P.var] = P.given;
            by_hand();
        }
        if (in) ui_cursor(CUR_HAND);
        Rect dot = cut_left(&line, S(26));
        if (im->value[P.var] >= 0) draw_disc(dot.x + S(13), dot.y + dot.h / 2.0, 5 * ui_scale, cat_color(P.var, im->value[P.var], false));
        else draw_ring(dot.x + S(13), dot.y + dot.h / 2.0, 4.4 * ui_scale, 1.2 * ui_scale, T.text_off);
        snprintf(t, sizeof t, "%d cells", im->cells);
        draw_text_in(cut_right(&line, S(58)), t, FONT_SMALL, T.text_off, ALIGN_RIGHT);
        draw_text_in(line, im->stem, FONT_NORMAL | (i == open ? FONT_BOLD : 0), T.text, ALIGN_LEFT);
        if (text_width(im->stem, FONT_NORMAL) > line.w) ui_tooltip(line, im->stem);
        ui_pop_id();
    }
    if (P.unsaved && !ui_mouse_down(0) && !ui_typing()) labels_save();
}
void plots_left(Rect r) {
    draw_rect(r, T.panel);
    Rect in = rect_inset(r, S(10)), col = ui_scroll_begin("plots left", in);
    ui_heading(&col, "Plot");
    axes(&col);
    cut_top(&col, S(10));
    if (P.d.image.n) conditions(&col);
    cut_top(&col, S(10));
    Rect row = cut_top(&col, ROW), b = cut_left(&row, S(130));
    if (ui_button(b, "+  Add folder\xe2\x80\xa6", 0)) dialog_pick(PICK_FOLDER, "Choose an output folder of buddy, or a folder with several of them", A.outputdir, NULL, folder_picked, NULL);
    ui_tooltip(b, "Results of another experiment, to compare with these");
    for (int i = 0; i < P.more.n; i++) {                       /* the added ones, to take them away again */
        cut_top(&col, S(3));
        Rect line = cut_top(&col, S(26)), x = cut_right(&line, S(26));
        ui_push_id("more", i);
        draw_text_in(line, path_name(P.more.v[i]), FONT_NORMAL, T.text_dim, ALIGN_LEFT);
        ui_tooltip(line, P.more.v[i]);
        bool off = ui_button(rect_inset(x, S(2)), "\xc3\x97", UI_FLAT);
        ui_tooltip(x, "Leave this folder out of the plot; nothing on disk changes");
        ui_pop_id();
        if (off) {
            mem_free(P.more.v[i]);
            memmove(P.more.v + i, P.more.v + i + 1, sizeof *P.more.v * (size_t)(--P.more.n - i));
            P.stale = true;
            ui_refresh();
        }
    }
    cut_top(&col, S(8));
    int old = 0;
    char t[200];
    for (int i = 0; i < P.d.image.n; i++) old += P.d.image.v[i].old;
    if (old) { snprintf(t, sizeof t, "%d image%s corrected after counting: \"5 Reassign spots\" brings these numbers up to date.", old, old == 1 ? " was" : "s were"); ui_wrap(&col, t, T.warn); cut_top(&col, GAP); }
    if (P.d.unfinished) { snprintf(t, sizeof t, "%d image%s without counts left out.", P.d.unfinished, P.d.unfinished == 1 ? "" : "s"); app_note(&col, t, false); }
    if (P.d.damaged) { snprintf(t, sizeof t, "%d image%s could not be read, see the log.", P.d.damaged, P.d.damaged == 1 ? "" : "s"); app_note(&col, t, true); }
    ui_scroll_end(col);
}

/* ================================================================================== tables, figures, code */
static void column_name(char *out, size_t cap, const char *name) { snprintf(out, cap, "%s", name); for (char *p = out; *p; p++) if (*p == '"' || *p == '\\' || *p == '\n') *p = '_'; }
char *plots_table(bool for_python) {
    const Data *d = &P.d;
    Buf b = {0};
    if (!for_python) buf_str(&b, "\xef\xbb\xbf");              /* so that Excel reads names such as ΔSHE3 */
    char name[80];
    for (int k = 0; k < d->vars; k++) { column_name(name, sizeof name, d->var[k].name); csv_field(&b, name, k == 0); }
    buf_str(&b, d->vars ? ",folder,image,cell,phase,budded,area_um2" : "folder,image,cell,phase,budded,area_um2");
    for (int g = 0; g < d->genes; g++) for (int k = 0; k < 3; k++) {
        static const char *const what[] = { "%s", "%s_bud", "%s_mother" };
        snprintf(name, sizeof name, what[k], d->gene[g]);
        csv_field(&b, name, false);
    }
    buf_str(&b, ",selected\n");
    for (int i = 0; i < d->dot.n; i++) {
        const Dot *c = &d->dot.v[i];
        const Image *im = &d->image.v[c->image];
        for (int k = 0; k < d->vars; k++) {
            const char *value = im->value[k] < 0 ? "" : d->var[k].value[im->value[k]];
            csv_field(&b, *value || !for_python ? value : "no value", k == 0);      /* seaborn would leave out cells with none without a word */
        }
        csv_field(&b, path_name(im->source), !d->vars); csv_field(&b, im->stem, false);
        buf_fmt(&b, ",%d,%s,%s,", c->label, PHASE[c->phase], c->budded ? "True" : "False");
        if (c->area >= 0) buf_fmt(&b, "%g", c->area);
        for (int g = 0; g < d->genes; g++) {
            if (c->total[g] < 0) buf_str(&b, ",,,");
            else buf_fmt(&b, ",%g,%g,%g", c->total[g], c->bud[g], c->total[g] - c->bud[g]);
        }
        buf_str(&b, c->sel ? ",True\n" : ",False\n");
    }
    return b.v;
}
Json *plots_order(void) {
    Json *all = json_dict(), *l = json_list();
    char name[80];
    for (int f = 0; f < PHASES; f++) json_push(l, json_str(PHASE[f]));
    for (int k = 0; k < P.d.vars; k++) {
        Json *v = json_list();
        for (int i = 0; i < P.d.var[k].n; i++) {
            bool twice = !*P.d.var[k].value[i];
            for (int q = 0; q < i; q++) twice |= str_eq(P.d.var[k].value[q], P.d.var[k].value[i]);
            if (!twice) json_push(v, json_str(P.d.var[k].value[i]));
        }
        json_push(v, json_str("no value"));
        column_name(name, sizeof name, P.d.var[k].name);
        json_set(all, name, v);
    }
    json_set(all, "phase", l);
    return all;
}
char *plots_column_names(void) {
    Buf b = {0};
    char name[80];
    buf_str(&b, "cells has one row per cell: ");
    for (int k = 0; k < P.d.vars; k++) { column_name(name, sizeof name, P.d.var[k].name); buf_fmt(&b, "%s, ", name); }
    buf_str(&b, "image, cell, phase, budded, area_um2, selected");
    for (int g = 0; g < P.d.genes; g++) buf_fmt(&b, ", %s", P.d.gene[g]);
    if (P.d.genes) buf_fmt(&b, " (and %s_bud, %s_mother)", P.d.gene[0], P.d.gene[0]);
    return b.v;
}
static void python_column(char *out, size_t cap, Measure m) {
    if (m.kind == M_AREA) snprintf(out, cap, "area_um2");
    else snprintf(out, cap, m.kind == M_RNA ? "%s" : "%s_bud", m.gene < P.d.genes ? P.d.gene[m.gene] : "");
}
char *plots_code(void) {
    Buf b = {0};
    char up[100], along[100], hue[140] = "", name[80], title[120];
    const char *data = "cells";
    python_column(up, sizeof up, P.up);
    if (columns()) column_name(along, sizeof along, P.split == CAT_PHASE ? "phase" : cat_name(P.split)); else python_column(along, sizeof along, P.along);
    column_name(name, sizeof name, P.colour == CAT_PHASE ? "phase" : cat_name(P.colour));
    if (P.up.kind == M_PHASE) {
        buf_fmt(&b, "sns.histplot(cells, x=\"%s\", hue=\"phase\", multiple=\"fill\", shrink=0.7)\nplt.ylabel(\"share of the cells\")\nsns.despine()", along);
        return b.v;
    }
    if (P.up.kind == M_BUD || P.up.kind == M_SHARE || (!columns() && (P.along.kind == M_BUD || P.along.kind == M_SHARE))) { buf_str(&b, "budded = cells[cells.budded].copy()\n"); data = "budded"; }
    if (P.up.kind == M_SHARE) { buf_fmt(&b, "budded[\"up\"] = 100 * budded[\"%s\"] / budded[\"%s\"]\n", up, P.d.gene[P.up.gene]); snprintf(up, sizeof up, "up"); }
    if (!columns() && P.along.kind == M_SHARE) { buf_fmt(&b, "budded[\"along\"] = 100 * budded[\"%s\"] / budded[\"%s\"]\n", along, P.d.gene[P.along.gene]); snprintf(along, sizeof along, "along"); }
    if (P.colour != CAT_NONE) snprintf(hue, sizeof hue, ", hue=\"%s\"%s", name, columns() && P.colour != P.split ? ", dodge=True" : "");
    if (columns()) {
        if (strstr(hue, "dodge")) buf_fmt(&b, "sns.boxplot(%s, x=\"%s\", y=\"%s\", hue=\"%s\", fill=False, fliersize=0, legend=False)\n", data, along, up, name);
        else buf_fmt(&b, "sns.violinplot(%s, x=\"%s\", y=\"%s\", color=\"0.9\", inner=\"quart\", cut=0)\n", data, along, up);
        buf_fmt(&b, "sns.stripplot(%s, x=\"%s\", y=\"%s\"%s, size=4, alpha=0.7)\n", data, along, up, hue);
    } else buf_fmt(&b, "sns.scatterplot(%s, x=\"%s\", y=\"%s\"%s, alpha=0.7)\n", data, along, up, hue);
    measure_name(title, sizeof title, P.up);
    buf_fmt(&b, "plt.ylabel(\"%s\")\n", title);
    if (!columns()) { measure_name(title, sizeof title, P.along); buf_fmt(&b, "plt.xlabel(\"%s\")\n", title); }
    buf_str(&b, "sns.despine()");
    return b.v;
}
static char *figure_file;
static void figure_picked(const char *path, void *ctx) {
    (void)ctx;
    if (console_open() && console_save(path)) return;
    mem_free(figure_file); figure_file = str_dup(path); ui_refresh();
}
static void figure_write(void) {
    Rect was = P.plot;
    int k = CLAMP((int)ceil(2000.0 / MAX(was.w, 1)), 2, 4), w = was.w * k, h = was.h * k;
    if (w > 8 && h > 8 && P.d.dot.n) {
        u32 *px = NEW(u32, (size_t)w * (size_t)h);
        double scale = ui_scale;
        ui_scale *= k;
        draw_target(px, w, h);
        Ink ink = { 0xffffffff, 0xff16181c, 0xff5b616c, 0xffe6e8ec, true };
        draw_plot(rect(0, 0, w, h), &ink, false);
        ui_scale = scale;
        Guard g;
        if (TRY(&g)) { png_save(figure_file, px, w, h); guard_ok(&g); app_toast(false, "Figure saved: %s  (%d x %d)", path_name(figure_file), w, h); }
        else app_toast(true, "The figure could not be saved: %s", g.message);
        mem_free(px);
    }
    mem_free(figure_file);
    figure_file = NULL;
}
static void table_picked(const char *path, void *ctx) {
    (void)ctx;
    char *t = plots_table(false);
    Guard g;
    if (TRY(&g)) { file_write(path, t, strlen(t)); guard_ok(&g); app_toast(false, "Table saved: %s  (%d cells)", path_name(path), P.d.dot.n); }
    else app_toast(true, "The table could not be saved: %s", g.message);
    mem_free(t);
}
static void save_as(const char *title, const char *name, const char *ext, PickDone done) {
    char *path = path_join(A.outputdir, name);
    dialog_pick(PICK_SAVE, title, path, ext, done, NULL);
    mem_free(path);
}

/* ================================================================================== below and above, and the turn */
static void where_selected(int *images, int *here, int *before, int *after, int *at) {
    int open = open_image();
    *images = *here = *at = 0; *before = *after = -1;
    int *n = NEW(int, P.d.image.n + 1);
    for (int i = 0; i < P.d.dot.n; i++) if (P.d.dot.v[i].sel) n[P.d.dot.v[i].image]++;
    for (int m = 0; m < P.d.image.n; m++) {
        if (!n[m]) continue;
        ++*images;
        if (m == open) { *here = n[m]; *at = *images; }
        else if (m < open) *before = m;
        else if (*after < 0) *after = m;
    }
    mem_free(n);
}
void plots_bar(Rect r) {
    Rect b = cut_left(&r, S(86));
    if (ui_button(b, "Image", UI_PRIMARY)) plots_flip();
    ui_tooltip(b, "Turn back to the image (key F)");
    cut_left(&r, S(14));
    b = cut_right(&r, S(78));
    if (ui_button(b, "Python", console_open() ? UI_ON : 0)) console_toggle();
    ui_tooltip(b, "Make your own plot of these cells with seaborn");
    cut_right(&r, S(6));
    b = cut_right(&r, S(62));
    if (ui_button(b, "Figure", P.d.dot.n ? 0 : UI_DISABLED)) save_as("Save this plot", "plot.png", console_open() ? ".png .pdf .svg" : ".png", figure_picked);
    ui_tooltip(b, console_open() ? "Save Python's picture. The name decides the kind: .png, .pdf or .svg" : "Save this plot as a picture (PNG) on white, for a slide or a paper");
    cut_right(&r, S(6));
    b = cut_right(&r, S(58));
    if (ui_button(b, "Table", P.d.dot.n ? 0 : UI_DISABLED)) save_as("Save all cells as one table", "cells.csv", ".csv", table_picked);
    ui_tooltip(b, "One table (CSV) of all cells with their conditions, phase and RNAs");
    cut_right(&r, S(10));
    char t[200];
    int images, here, before, after, at;
    if (!P.selected) { if (P.d.dot.n && !console_open()) draw_text_in(r, "Drag over cells to select them, then turn back to see them in the image.", FONT_NORMAL, T.text_off, ALIGN_LEFT); return; }
    where_selected(&images, &here, &before, &after, &at);
    snprintf(t, sizeof t, "%d cell%s selected in %d image%s", P.selected, P.selected == 1 ? "" : "s", images, images == 1 ? "" : "s");
    draw_text_in(cut_left(&r, text_width(t, FONT_NORMAL) + S(8)), t, FONT_NORMAL, T.text, ALIGN_LEFT);
    if (r.w > S(60) && ui_button(cut_left(&r, S(54)), "Clear", UI_FLAT)) select_none();
}
void plots_button(Rect r) {
    if (ui_button(r, "Plots", 0)) plots_flip();
    ui_tooltip(r, "Turn the image over: the counts of all cells as a plot (key F)");
}
int plots_strip_height(void) { return P.selected && !P.open && A.viewer->w > 0 && !pipeline_running() ? S(34) : 0; }
void plots_strip(Rect r) {
    int images, here, before, after, at;
    char t[200];
    where_selected(&images, &here, &before, &after, &at);
    draw_rect(r, T.window);
    Rect in = rect(r.x + S(12), r.y + S(4), r.w - S(24), ROW);
    if (ui_button(cut_right(&in, S(54)), "Clear", UI_FLAT)) { select_none(); return; }
    if (images > 1 || !here) {
        Rect b = cut_right(&in, S(28));
        if (ui_button(b, "\xe2\x96\xb6", after < 0 ? UI_DISABLED : 0)) go_to(after, 0);
        ui_tooltip(b, "The next image with selected cells");
        cut_right(&in, S(4));
        b = cut_right(&in, S(28));
        if (ui_button(b, "\xe2\x97\x80", before < 0 ? UI_DISABLED : 0)) go_to(before, 0);
        ui_tooltip(b, "The image with selected cells before this one");
        cut_right(&in, S(10));
    }
    draw_disc(in.x + S(5), in.y + in.h / 2.0, 4 * ui_scale, 0xfff2f6ff);
    cut_left(&in, S(18));
    if (images == 1 && here) snprintf(t, sizeof t, "%d selected cell%s", here, here == 1 ? "" : "s");
    else if (!here) snprintf(t, sizeof t, "None of the %d selected cells is in this image", P.selected);
    else snprintf(t, sizeof t, "%d of the %d selected cells are here, in image %d of %d", here, P.selected, at, images);
    draw_text_in(in, t, FONT_NORMAL, T.text, ALIGN_LEFT);
}

static struct { u32 *px; int w, h; double since; } turn;       /* the side that goes away */
static Rect side;                                              /* where it was in the last frame */
void plots_flip(void) { P.wanted = true; ui_refresh(); }
void plots_before_frame(void) {
    static char folder[2048];
    static long emptied = -1;
    if (!viewer_picked) viewer_picked = pick;
    A.viewer->picking = !pipeline_running() && *review_open_folder_name();
    if (strcmp(folder, review_open_folder_name()) || emptied != A.viewer->emptied) { snprintf(folder, sizeof folder, "%s", review_open_folder_name()); emptied = A.viewer->emptied; to_image(); }
    if (figure_file) figure_write();
    if (waiting.on && P.loaded && !P.loading) { waiting.on = false; pick(A.viewer, waiting.a, waiting.click); }
    static char out[2048];
    if (P.open && !P.loading && !pipeline_busy() && (P.stale || !P.loaded || strcmp(out, A.outputdir))) { snprintf(out, sizeof out, "%s", A.outputdir); load_now(); }
    if (!P.wanted) return;
    P.wanted = false;
    if (ui_motion && side.w > 0) {
        int pw;
        const u32 *px = ui_pixels(&pw);
        mem_free(turn.px);
        turn.w = side.w; turn.h = side.h; turn.px = NEW_RAW(u32, (size_t)side.w * (size_t)side.h);
        for (int y = 0; y < side.h; y++) memcpy(turn.px + (size_t)y * (size_t)side.w, px + (size_t)(side.y + y) * (size_t)pw + side.x, sizeof(u32) * (size_t)side.w);
        turn.since = now();
    }
    P.open = !P.open;
    P.drag = false;
    if (!P.open) {
        if (P.unsaved) labels_save();
        /* the image with the first selected cells, when the one that was open has none */
        int images, here, before, after, at;
        where_selected(&images, &here, &before, &after, &at);
        if (P.selected && !here && !P.going && !pipeline_busy()) go_to(before >= 0 ? before : after, 0);
    }
    P.going = false;
}
typedef struct { const u32 *src; u32 *px; int pw; Rect r; double c, s; } TurnJob;
static void turn_rows(void *ctx, int band) {
    const TurnJob *j = ctx;
    int w = j->r.w, h = j->r.h, y0 = h * band / 16, y1 = h * (band + 1) / 16;
    double far_ = 2.2 * w;
    for (int x = 0; x < w; x++) {                              /* every column of the window shows one column of the turned side */
        double q = x + 0.5 - w / 2.0, u = q * far_ / (far_ * j->c - q * j->s), k = far_ / (far_ + u * j->s);
        int from = (int)floor(u + w / 2.0);
        bool in = from >= 0 && from < w && k > 0;
        u32 light = (u32)(256 * CLAMP(0.45 + 0.55 * j->c, 0, 1));
        for (int y = y0; y < y1; y++) {
            u32 *p = j->px + (size_t)(j->r.y + y) * (size_t)j->pw + j->r.x + x;
            int up = in ? (int)floor((y + 0.5 - h / 2.0) / k + h / 2.0) : -1;
            if (up < 0 || up >= h) { *p = 0xff060709; continue; }
            u32 c = j->src[(size_t)up * (size_t)w + (size_t)from];
            *p = ((c & 0xff00ff) * light >> 8 & 0xff00ff) | ((c & 0x00ff00) * light >> 8 & 0x00ff00);
        }
    }
}
void plots_turn(Rect r) {
    side = r;
    double t = ui_since(turn.since, 0.36);
    if (!turn.since || t >= 1 || r.w != turn.w || r.h != turn.h) { if (turn.px) { mem_free(turn.px); turn.px = NULL; } turn.since = 0; return; }
    TurnJob j = { .r = r };
    j.px = ui_pixels(&j.pw);
    double a = t * t * (3 - 2 * t) * 3.14159265;
    u32 *now_px = NULL;
    j.src = turn.px;
    if (a > 1.5707963) {                                       /* the other half: what was drawn in this frame comes round */
        now_px = NEW_RAW(u32, (size_t)r.w * (size_t)r.h);
        for (int y = 0; y < r.h; y++) memcpy(now_px + (size_t)y * (size_t)r.w, j.px + (size_t)(r.y + y) * (size_t)j.pw + r.x, sizeof(u32) * (size_t)r.w);
        j.src = now_px; a -= 3.14159265;
    }
    j.c = MAX(cos(a), 0.001); j.s = sin(a);
    parallel_draw(16, turn_rows, &j);
    mem_free(now_px);
}
