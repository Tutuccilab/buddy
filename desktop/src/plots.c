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
#include "trend.h"

enum { GENES = 8, PHASES = 5, VARS = 4, VALUES = 24, COLUMNS = 480, STEPS = 64 };
enum { M_RNA, M_BUD, M_SHARE, M_DENSITY, M_AREA, M_BUD_AREA, M_RATIO, M_PHASE };      /* what can be measured of a cell; before M_AREA: of one RNA. M_RATIO: the share of the area that is in the bud. M_PHASE: how many cells are in each phase */
enum { CAT_NONE = -1, CAT_PHASE = VARS, CAT_IMAGE, CAT_GENE };      /* what splits the cells: a variable (0..VARS-1), or one of these. CAT_GENE: every cell is there once for each RNA */
static const char *const PHASE[PHASES] = { "G1", "S", "G2", "M", "NA" };
/* why a cell has no phase: how the column "why" of cell_cycle.csv begins or what it holds (quant.c, assign_phases), and what is said of it here */
enum { WHY_ELSE, WHYS = 8 };
static const struct { const char *sign, *text; } WHY[WHYS] = {
    { "", "no entry in cell_cycle.csv (run step 3 again)" },
    { "no bud but", "no bud, but more ASH1/CLB2 RNAs than a G1 cell (newborn daughter or missed bud)" },
    { "cell length", "a length that does not fit a single cell" },
    { "nuclei in the mother", "no nucleus or several in the mother" },
    { "without a nucleus (larger", "a large bud without a nucleus" },
    { "nucleus in a small bud", "a nucleus in a very small bud" },
    { "nuclei in the bud", "more than one nucleus in the bud" },
    { "to tell G1 apart", "no bud, and no ASH1/CLB2 counts to call it G1" },
};
typedef struct { float x0, y0, a0, x1, y1, a1, v; int col; Color c; } Spot;      /* on the plot: from there to here. x, y: 0..1 of its width and height, a: how visible. v: the number, -1: none */
typedef struct {
    int image;                                               /* index in Data.image */
    i32 label;
    int phase, why;                                          /* why: of a cell without a phase, index in WHY */
    bool budded, sel;
    float total[GENES], bud[GENES], nascent[GENES], nascent_bud[GENES];      /* RNAs of the whole cell, and in its bud; -1: not counted. nascent: those in dense regions in the nucleus */
    float area, bud_area;                                    /* in um2, the bud included in the first; -1: not known */
    Spot at[2 * GENES];                                      /* the cell (or the mother alone), and its bud when the two are shown apart; with every RNA in the plot these two for each of them */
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
typedef struct { int cells, images; double median, x0, x1, pitch; int phase[PHASES]; float shape[STEPS + 1], lo, hi; } Column;      /* one column of dots: a value along, and within it a colour. shape: how many cells there are around each number from lo to hi, 1 at the most */

static struct {
    struct { char **v; int n, cap; } more;                   /* folders that were added by hand */
    Data d;
    bool open, wanted, loaded, loading, again, stale, relay, unsaved, going;
    char problem[600];
    long version, labels;
    /* what is shown */
    Measure up, along;
    int paper, facet;                                        /* a figure of the paper (PAPER_..), 0: your own choice; the variable of its columns, -2: not chosen */
    bool numbers;                                            /* along is a number (a scatter plot); otherwise split */
    int split, colour;
    int var, value;                                          /* the variable in view on the left, and the value that is given to images */
    char typed[VARS][VALUES][64];
    Column *col;
    int cats, hues, lanes;                                   /* lanes: 2 when mothers and buds are apart (only cells with a bud then), otherwise 1 */
    int parts;                                               /* how many of Dot.at are in use */
    bool pairs, narrow;                                      /* pairs: wanted; narrow: there is no room for it */
    double top, right, changed, radius, shaped, laid_scale;
    u64 look;                                                /* what the shapes belong to: they fade in when it is something else */
    bool own_colour;                                         /* the colour was chosen by hand; before that every column gets that of its condition */
    Rect laid, plot;
    bool drag, painting;
    int px, py, given;
    int selected;
} P = { .split = 0, .colour = CAT_NONE, .lanes = 1, .parts = 2, .facet = -2 };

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
/* the strain of the config that is in the name of an image, or of the folders around it: as a word of its own ("YET91" is not in
   "YET915"), in small letters or capitals */
static bool letter(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static char small(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
static bool has_word(const char *text, const char *word) {
    size_t n = strlen(word);
    for (const char *p = text; n && *p; p++) {
        size_t k = 0;
        while (k < n && small(p[k]) == small(word[k])) k++;
        if (k == n && !(p > text && letter(p[-1])) && !letter(p[n])) return true;
    }
    return false;
}
static const Json *strain_of(const Json *list, const Image *im) {
    for (int k = 0; k < 2; k++) for (int i = 0; list && list->type == J_LIST && i < list->n; i++)
        if (has_word(k ? im->folder : im->stem, json_text(json_get(list->v[i], "strain"), ""))) return list->v[i];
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
        int ci = csv_col(&t, "image_cell_id"), ct = csv_col(&t, "total_RNAs"), cb = csv_col(&t, "total_RNAs_bud"), ca = csv_col(&t, "area_bud"), cs = csv_col(&t, "area"), cn = csv_col(&t, "nascent_RNAs"), cm = csv_col(&t, "nascent_RNAs_bud");
        if (ci < 0 || ct < 0) continue;
        for (int r = 0; r < t.rows; r++) {
            i32 label = (i32)csv_num(&t, r, ci, 0);
            int at = dot_of(d, r, label);
            if (at < 0) {
                Dot c = { .label = label, .phase = PHASES - 1, .area = -1, .bud_area = -1 };
                for (int i = 0; i < GENES; i++) c.total[i] = c.bud[i] = c.nascent[i] = c.nascent_bud[i] = -1;
                at = d->dot.n;
                PUSH(d->dot, c);
            }
            Dot *c = &d->dot.v[at];
            c->total[g] = (float)csv_num(&t, r, ct, 0);
            c->bud[g] = cb < 0 ? 0 : (float)csv_num(&t, r, cb, 0);
            if (cn >= 0) { c->nascent[g] = (float)csv_num(&t, r, cn, 0); c->nascent_bud[g] = cm < 0 ? 0 : (float)csv_num(&t, r, cm, 0); }
            if (ca >= 0 && csv_num(&t, r, ca, 0) > 0) c->budded = true;
            if (um2 > 0) c->bud_area = ca < 0 ? 0 : (float)(csv_num(&t, r, ca, 0) * um2);
            if (cs >= 0 && um2 > 0) c->area = (float)(csv_num(&t, r, cs, 0) * um2);
        }
    }
    if (!counted) return false;
    char *cycle = path_join(folder, "cell_cycle.csv");
    if (file_exists(cycle)) {
        Csv t = csv_read(cycle);
        int ci = csv_col(&t, "image_cell_id"), cp = csv_col(&t, "cell_cycle_phase"), cw = csv_col(&t, "why");
        for (int r = 0; ci >= 0 && cp >= 0 && r < t.rows; r++) {
            int at = dot_of(d, r, (i32)csv_num(&t, r, ci, 0));
            for (int p = 0; at >= 0 && p < PHASES; p++) if (str_eq(t.cell[r][cp], PHASE[p])) d->dot.v[at].phase = p;
            for (int w = 1; at >= 0 && cw >= 0 && w < WHYS; w++) if (strstr(t.cell[r][cw], WHY[w].sign)) d->dot.v[at].why = w;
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
        const Dot *o = &one.dot.v[k];
        for (int i = 0; i < GENES; i++) c.total[i] = c.bud[i] = c.nascent[i] = c.nascent_bud[i] = -1;
        for (int i = 0; i < one.genes; i++) if (to[i] >= 0) { c.total[to[i]] = o->total[i]; c.bud[to[i]] = o->bud[i]; c.nascent[to[i]] = o->nascent[i]; c.nascent_bud[to[i]] = o->nascent_bud[i]; }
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
static bool is_wild(const char *t) { return str_eqi(t, "WT") || str_eqi(t, "wild type") || str_eqi(t, "wild-type") || str_eqi(t, "wildtype"); }
/* takes a guess (one text per image) as a variable, unless it says nothing new: the same for all images, or split like one that is there */
static void variable_try(Data *d, const char *name, char **text, bool alone) {
    if (d->vars == VARS) return;
    Variable *v = &d->var[d->vars];
    memset(v, 0, sizeof *v);
    snprintf(v->name, sizeof v->name, "%s", name);
    for (int i = 0; i < d->image.n; i++) if (text[i] && is_wild(text[i])) { value_for(v, text[i]); break; }      /* what the others are compared with comes first */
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
/* "BR3", "rep2" or "replicate 1" as a word of its own in one of the three folders around the image, or (named) in its name */
static char *replicate_of(const Image *im, bool named) {
    const char *all = im->folder, *from = all + strlen(all);
    for (int k = 0; k < 4 && from > all; k++) {
        const char *end = from;
        while (from > all && from[-1] != '/' && from[-1] != '\\') from--;
        for (const char *p = from; p < end && named == !k; p++) {
            static const char *const sign[] = { "replicate", "biorep", "rep", "br" };
            if (p > from && letter(p[-1])) continue;
            for (int i = 0; i < COUNT(sign); i++) {
                size_t n = strlen(sign[i]), q = 0;
                while (q < n && p + q < end && (p[q] | 32) == sign[i][q]) q++;
                if (q < n) continue;
                if (p + q < end && (p[q] == ' ' || p[q] == '_' || p[q] == '-')) q++;
                size_t digits = q;
                while (p + q < end && p[q] >= '0' && p[q] <= '9') q++;
                if (q > digits && q <= digits + 3 && (p + q == end || !letter(p[q]))) return str_dupn(p, q);
            }
        }
        if (from > all) from--;
    }
    return NULL;
}
static bool is_replicate(const Variable *v) { return (v->name[0] | 32) == 'r' && (v->name[1] | 32) == 'e' && (v->name[2] | 32) == 'p'; }
static void variables_guess(Data *d, const Json *strains) {
    int n = d->image.n, folders = 0;
    char **t = NEW(char *, n + 1);
    bool several = false;
    for (int i = 0; i < n; i++) { const Json *s = strain_of(strains, &d->image.v[i]); t[i] = (char *)json_text(json_get(s, "condition"), json_text(json_get(s, "strain"), "")); }
    variable_try(d, "condition", t, true);
    for (int i = 0; i < n; i++) t[i] = (char *)json_text(json_get(strain_of(strains, &d->image.v[i]), "strain"), "");
    variable_try(d, "strain", t, false);
    for (int named = 0, had = d->vars; named < 2 && d->vars == had; named++) {      /* the folders first, as in the notebook of buddy */
        for (int i = 0; i < n; i++) t[i] = replicate_of(&d->image.v[i], named);
        variable_try(d, "replicate", t, false);
        for (int i = 0; i < n; i++) mem_free(t[i]);
    }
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
    bool has = false, flat = d->vars > 1 && d->var[0].n < 2 && !is_replicate(&d->var[1]);
    if (flat) {                                                 /* a condition that is the same everywhere says less than the names do */
        memmove(d->var, d->var + 1, sizeof(Variable) * (size_t)--d->vars);
        for (int i = 0; i < n; i++) memmove(d->image.v[i].value, d->image.v[i].value + 1, sizeof(int) * (VARS - 1));
    }
    for (int i = 0; i < d->vars; i++) has |= str_eq(d->var[i].name, "condition");
    if (!has && d->vars && !is_replicate(&d->var[0])) snprintf(d->var[0].name, sizeof d->var[0].name, "condition");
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
static bool genes_shown(void) { return !P.numbers && (P.split == CAT_GENE || P.colour == CAT_GENE); }       /* every RNA in one plot */
static void changed(void) {
    if (P.numbers || P.up.kind >= M_AREA || P.d.genes < 2) {
        if (P.split == CAT_GENE) P.split = 0;
        if (P.colour == CAT_GENE) { P.colour = CAT_NONE; P.own_colour = false; }
    }
    if (!P.own_colour) {                                        /* the columns in the colours of the conditions, as in the list on the left */
        int cat = P.numbers ? 0 : P.split;
        if (cat == CAT_GENE) for (cat = P.var; cat > 0 && P.d.var[cat].n < 2; cat--) {}      /* the conditions side by side for every RNA */
        P.colour = cat < P.d.vars && P.d.var[cat].n > 1 ? cat : P.split == CAT_GENE && !P.numbers ? CAT_GENE : CAT_NONE;
    }
    P.version++; P.labels++; P.relay = true; ui_refresh(); }
static void load_done(void *ctx, const char *error) {
    LoadJob *j = ctx;
    P.loading = false; P.loaded = true;
    if (error) snprintf(P.problem, sizeof P.problem, "%s", error);
    else {
        /* the cells that were there keep their place and stay selected; names of genes keep the choice */
        Data was = P.d, *d = &j->d;
        char up[64] = "", along[64] = "";
        if (was.genes) { snprintf(up, sizeof up, "%s", was.gene[P.up.gene]); snprintf(along, sizeof along, "%s", was.gene[P.along.gene]); }
        for (int i = 0; i < d->dot.n; i++) for (int z = 0; z < 2 * GENES; z++) d->dot.v[i].at[z].x0 = -1;
        for (int m = 0; m < d->image.n; m++) for (int q = 0; q < was.image.n; q++) if (str_eq(d->image.v[m].folder, was.image.v[q].folder)) {
            int a = 0, b = 0;
            while (a < d->dot.n && d->dot.v[a].image != m) a++;
            while (b < was.dot.n && was.dot.v[b].image != q) b++;
            for (; a < d->dot.n && d->dot.v[a].image == m; a++) {
                int k = b;
                while (k < was.dot.n && was.dot.v[k].image == q && was.dot.v[k].label < d->dot.v[a].label) k++;
                if (k >= was.dot.n || was.dot.v[k].image != q || was.dot.v[k].label != d->dot.v[a].label) continue;
                Dot *n = &d->dot.v[a], *o = &was.dot.v[k];
                n->sel = o->sel;
                for (int z = 0; z < P.parts; z++) { n->at[z] = o->at[z]; n->at[z].x0 = o->at[z].x1; n->at[z].y0 = o->at[z].y1; n->at[z].a0 = o->at[z].a1; }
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
            for (int i = 0; i < names.n; i++) { char *p = path_join(path, names.v[i]); char *q = path_join(p, "output"); if (!is_results_folder(p)) p = q; if (is_results_folder(p)) { found++; PUSH(P.more, p); } }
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
    if (m.kind == M_BUD_AREA) return c->budded ? c->bud_area : -1;
    if (m.kind == M_RATIO) return c->budded && c->area > 0 ? 100 * c->bud_area / c->area : -1;
    if (m.gene >= P.d.genes || c->total[m.gene] < 0) return -1;
    if (m.kind == M_RNA) return c->total[m.gene];
    if (m.kind == M_DENSITY) return c->area > 0 ? c->total[m.gene] / c->area : -1;
    if (!c->budded) return -1;                                  /* only cells with a bud have a share in it */
    return m.kind == M_BUD ? c->bud[m.gene] : c->total[m.gene] > 0 ? 100 * c->bud[m.gene] / c->total[m.gene] : -1;
}
static void measure_name(char *out, size_t cap, Measure m) {
    const char *g = m.gene < P.d.genes && m.gene >= 0 ? P.d.gene[m.gene] : "";
    if (m.kind == M_AREA) snprintf(out, cap, "Cell size (\xc2\xb5m\xc2\xb2)");
    else if (m.kind == M_BUD_AREA) snprintf(out, cap, "Bud size (\xc2\xb5m\xc2\xb2)");
    else if (m.kind == M_RATIO) snprintf(out, cap, "Share of the area in the bud (%%)");
    else if (m.kind == M_PHASE) snprintf(out, cap, "Cell cycle (%% of the cells)");
    else if (m.gene < 0) snprintf(out, cap, "%s", m.kind == M_RNA ? "Each RNA, per cell" : m.kind == M_BUD ? "Each RNA, in the bud" : m.kind == M_SHARE ? "Each RNA, % in the bud" : "Each RNA, per \xc2\xb5m\xc2\xb2");      /* side by side */
    else snprintf(out, cap, m.kind == M_RNA ? "%s RNAs per cell" : m.kind == M_BUD ? "%s RNAs in the bud" : m.kind == M_SHARE ? "%s share in the bud (%%)" : "%s RNAs per \xc2\xb5m\xc2\xb2", g);
}
static bool is_share(Measure m) { return m.kind == M_SHARE || m.kind == M_RATIO || m.kind == M_PHASE; }
static int cat_count(int cat) {                                 /* one more for "none", when there are cells without */
    if (cat == CAT_NONE) return 1;
    if (cat == CAT_PHASE) return PHASES;
    if (cat == CAT_IMAGE) return P.d.image.n;
    if (cat == CAT_GENE) return P.d.genes;
    bool none = P.d.var[cat].n == 0;
    for (int i = 0; i < P.d.image.n; i++) none |= P.d.image.v[i].value[cat] < 0;
    return P.d.var[cat].n + none;
}
static int cat_of(const Dot *c, int s, int cat) {              /* s: index in Dot.at */
    if (cat == CAT_NONE) return 0;
    if (cat == CAT_GENE) return s / 2;
    if (cat == CAT_PHASE) return c->phase;
    if (cat == CAT_IMAGE) return c->image;
    int v = P.d.image.v[c->image].value[cat];
    return v < 0 ? P.d.var[cat].n : v;
}
static const char *cat_value(int cat, int i) {
    if (cat == CAT_PHASE) return i == PHASES - 1 ? "no phase" : PHASE[i];
    if (cat == CAT_IMAGE) return P.d.image.v[i].stem;
    if (cat == CAT_GENE) return P.d.gene[i];
    if (cat == CAT_NONE) return "all cells";
    return i >= P.d.var[cat].n ? (P.d.var[cat].n ? "no value" : "all cells") : *P.d.var[cat].value[i] ? P.d.var[cat].value[i] : "(no name)";
}
static const char *cat_name(int cat) { return cat == CAT_PHASE ? "cell cycle phase" : cat == CAT_IMAGE ? "image" : cat == CAT_GENE ? "RNA" : cat == CAT_NONE ? "none" : P.d.var[cat].name; }
static Color phase_color(int f, bool paper) {
    static const Color dark[] = { 0xffa3abb8, 0xff2fa58c, 0xff8b6fd6, 0xffd97b48, 0xffdfe2e7 };
    if (paper) return dark[f];
    return f == PHASES - 1 ? 0xff69707d : f == 0 ? 0xff8f97a5 : viewer_phase_color(PHASE[f]);
}
static Color gene_color(Measure m, bool paper);
static Color cat_color(int cat, int i, bool paper) {
    static const Color light[] = { 0xff257de0, 0xfff47230, 0xff00b894, 0xfff2a600, 0xffee7fac, 0xff008a17, 0xff6a4ce2, 0xffec4647 };
    static const Color dark[] = { 0xff338ced, 0xffe76624, 0xff00a888, 0xffd28e05, 0xffe24d8b, 0xff0aac23, 0xff9887ef, 0xffeb6263 };
    if (cat == CAT_PHASE) return phase_color(i, paper);
    if (cat == CAT_GENE) return gene_color((Measure){ M_RNA, i }, paper);
    if (cat < 0 || cat >= VARS || i >= P.d.var[cat].n || i >= COUNT(dark)) return paper ? 0xff8a8f99 : 0xff8f97a5;      /* a ninth one gets no colour of its own: the name says which it is */
    return paper ? light[i] : dark[i];
}
static Color gene_color(Measure m, bool paper) {
    if (m.kind >= M_AREA || m.gene >= P.d.genes) return paper ? 0xff5b616c : 0xffc9ced6;
    Color c = viewer_colormap_color(P.d.cmap[m.gene]);
    /* on white: the shades of the paper (Jnied et al. 2026) for the usual colours */
    static const struct { const char *name; Color c; } print[] = { { "magenta", 0xffcd00cd }, { "gold", 0xffcd9b1d }, { "yellow", 0xffcd9b1d }, { "lime", 0xff228b22 }, { "green", 0xff228b22 } };
    for (int i = 0; paper && i < COUNT(print); i++) if (P.d.cmap[m.gene] == viewer_colormap(print[i].name)) return print[i].c;
    return paper ? color_mix(c, 0xff000000, 0.28) : viewer_marker_color(P.d.cmap[m.gene], true);
}
static Measure up_of(int s) { return genes_shown() ? (Measure){ P.up.kind, s / 2 } : P.up; }      /* what the spot s of a cell shows */
static Color dot_color(const Dot *c, int s, bool paper) { return P.colour == CAT_NONE ? gene_color(up_of(s), paper) : cat_color(P.colour, cat_of(c, s, P.colour), paper); }

static int by_float(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return (x > y) - (x < y); }
static double median(float *v, int n) {
    if (!n) return -1;
    qsort(v, (size_t)n, sizeof *v, by_float);
    return n & 1 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
}
static double nice_step(double top, double least) {           /* least: 1 for what is counted */
    double p = pow(10, floor(log10(MAX(top, least) / 5)));
    static const double k[] = { 1, 2, 5, 10 };
    for (int i = 0; i < 4; i++) if (top / (k[i] * p) <= 6) return MAX(k[i] * p, least);
    return 10 * p;
}
static double least_step(Measure m) { return m.kind == M_DENSITY ? 0.01 : 1; }
static double axis_end(Measure m, double most) { double step = nice_step(most, least_step(m)); return is_share(m) ? 100 : MAX(ceil(most * 1.02 / step) * step, step); }
static double way(void) { double t = ui_since(P.changed, 0.45); return t * t * (3 - 2 * t); }
static bool columns(void) { return P.up.kind == M_PHASE || !P.numbers; }
/* Mother and bud of a cell as two dots with a line between them: in the plots of RNAs per cell and per area, where the columns are wide enough. */
static bool can_pair(void) { return columns() && (P.up.kind == M_RNA || P.up.kind == M_DENSITY); }
/* the phase colours the dots and nothing more: a column for each would be too many */
static int hue_count(void) { return columns() && P.up.kind != M_PHASE && P.colour != P.split && P.colour != CAT_PHASE ? cat_count(P.colour) : 1; }
static int lane_count(int width) {
    P.narrow = false;
    if (!P.pairs || !can_pair()) return 1;
    bool any = false;
    for (int i = 0; i < P.d.dot.n && !any; i++) any = P.d.dot.v[i].budded;
    if (!any) return 1;
    int n = MIN(cat_count(P.split), COLUMNS) * hue_count() * 2;
    P.narrow = n > COLUMNS || width / n < S(44);
    return P.narrow ? 1 : 2;
}
static float part_of(const Dot *c, int part) {                  /* the number of the dot (an even part) or of the bud next to it (an odd one); -1: no dot */
    Measure m = up_of(part);
    float v = measure(c, m);
    if (P.lanes == 1 || v < 0) return part & 1 ? -1 : v;
    if (!c->budded) return -1;
    float bud = MAX(c->bud[m.gene], 0);
    if (m.kind == M_DENSITY) {
        float size = part & 1 ? c->bud_area : c->area - c->bud_area;
        return size > 0 ? (part & 1 ? bud : c->total[m.gene] - bud) / size : -1;
    }
    return part & 1 ? bud : v - bud;
}
/* The shape behind the dots: a kernel density of the numbers in the column (Scott's width), folded back at 0 (and at 100 for a share),
   so that nothing lies outside what is possible. Only between the smallest and the largest number, and not for less than 10 cells. */
enum { FEWEST = 10 };
static void shape_of(Column *q, const float *v, int n, bool share) {      /* v is sorted */
    q->hi = q->lo = 0;
    if (n < FEWEST || v[n - 1] <= v[0]) return;
    double mean = 0, var = 0, most = 0, sum[STEPS + 1];
    for (int i = 0; i < n; i++) mean += v[i] / (double)n;
    for (int i = 0; i < n; i++) var += (v[i] - mean) * (v[i] - mean) / (n - 1.0);
    double h = MAX(sqrt(var) * pow(n, -0.2), (v[n - 1] - v[0]) / 200.0);
    for (int s = 0; s <= STEPS; s++) {
        double y = v[0] + (v[n - 1] - v[0]) * (double)s / STEPS;
        sum[s] = 0;
        for (int i = 0; i < n; i++) {
            if (i && v[i] == v[i - 1]) continue;
            int same = 1;
            while (i + same < n && v[i + same] == v[i]) same++;
            double a = (y - v[i]) / h, b = (y + v[i]) / h, c = (200 - y - v[i]) / h;
            sum[s] += same * (exp(-a * a / 2) + exp(-b * b / 2) + (share ? exp(-c * c / 2) : 0));
        }
        most = MAX(most, sum[s]);
    }
    for (int s = 0; s <= STEPS; s++) q->shape[s] = (float)(sum[s] / most);
    q->lo = v[0]; q->hi = v[n - 1];
}
static void lay_out(Rect r, bool glide) {
    Data *d = &P.d;
    int N = genes_shown() ? 2 * d->genes : 2, n = d->dot.n * N;                    /* spots: s = i % N of cell i / N; s even: the cell or its mother, s + 1: the bud */
    P.parts = N;
    for (int i = 0; i < d->dot.n; i++) for (int s = N; s < 2 * GENES; s++) d->dot.v[i].at[s] = (Spot){ .x0 = -1, .v = -1 };
    double t = way(), most = 0, most_x = 0;
    P.laid = r; P.laid_scale = ui_scale;
    float *w = NEW(float, n + 1);
    mem_free(P.col);
    P.cats = columns() ? cat_count(P.split) : 1;
    P.hues = hue_count();
    if (P.cats * P.hues > COLUMNS) P.hues = 1;
    P.cats = MIN(P.cats, COLUMNS);
    int L = P.lanes, all = P.cats * P.hues * L;
    P.col = NEW(Column, all + 1);
    for (int i = 0; i < n; i++) {
        Dot *c = &d->dot.v[i / N];
        Spot *q = &c->at[i % N];
        q->v = part_of(c, i % N); w[i] = columns() ? 0 : measure(c, P.along);
        if (w[i] < 0) q->v = -1;
        q->col = 0;
        if (columns()) {
            int a = cat_of(c, i % N, P.split);
            if (a >= P.cats) q->v = -1; else q->col = (a * P.hues + (P.hues > 1 ? cat_of(c, i % N, P.colour) : 0)) * L + (L > 1 ? i % N & 1 : 0);
        }
        if (q->v >= 0) { most = MAX(most, q->v); most_x = MAX(most_x, w[i]); P.col[q->col].phase[c->phase]++; P.col[q->col].cells++; }
        if (glide && q->x0 >= 0) { q->x0 += (float)((q->x1 - q->x0) * t); q->y0 += (float)((q->y1 - q->y0) * t); q->a0 += (float)((q->a1 - q->a0) * t); }
    }
    P.top = axis_end(P.up, most); P.right = axis_end(P.along, most_x);
    int crowd = 1;
    float *some = NEW(float, n + 1);
    int *order = NEW(int, n + 1);
    for (int k = 0; k < all; k++) {
        crowd = MAX(crowd, P.col[k].cells);
        int lane = k % L, h = k / L % P.hues, a = k / L / P.hues;
        double group = 1.0 / P.cats, inner = group * (P.hues > 1 ? 0.9 : L > 1 ? 0.8 : 1) / P.hues, one = inner * (L > 1 && P.hues > 1 ? 0.86 : 1) / L;
        P.col[k].x0 = a * group + (group - inner * P.hues) / 2 + h * inner + (inner - one * L) / 2 + lane * one;
        P.col[k].x1 = P.col[k].x0 + one;
    }
    P.radius = CLAMP(3.4 * sqrt(400.0 / crowd), 1.8, 5.2);        /* a few cells: larger dots */
    double px = 2.25 * P.radius * ui_scale;
    double tight = px;
    int rows = MAX((int)(r.h / px), 8);
    if ((P.up.kind == M_RNA || P.up.kind == M_BUD) && r.h / P.top > 0.68 * px) rows = (int)P.top;      /* room for a row of its own for every number */
    for (int k = 0; columns() && P.up.kind != M_PHASE && k < all; k++) {
        /* cells of about the same value lie side by side, so that the shape shows how many there are */
        Column *q = &P.col[k];
        int *count = NEW(int, rows + 2), *seen = NEW(int, rows + 2), m = 0, full = 1;
        double middle = (q->x0 + q->x1) / 2, wide = MIN((q->x1 - q->x0) * r.w * (L > 1 ? 0.5 : 0.84), S(L > 1 ? 90 : 420));      /* room for the lines between mothers and buds */
        for (int i = 0; i < n; i++) { const Spot *z = &d->dot.v[i / N].at[i % N]; if (z->v >= 0 && z->col == k) { some[m] = z->v; order[m++] = i; full = MAX(full, ++count[(int)(z->v / P.top * rows + 1e-4)]); } }
        double pitch = MIN(px, wide / full);
        tight = MIN(tight, pitch);
        q->pitch = pitch;
        for (int z = 0; z < m; z++) {
            Spot *c = &d->dot.v[order[z] / N].at[order[z] % N];
            int row = (int)(c->v / P.top * rows + 1e-4), nth = seen[row]++, side = nth & 1 ? (nth + 1) / 2 : -(nth / 2);
            c->x1 = (float)(middle + (side + (count[row] & 1 ? 0 : -0.5)) * pitch / MAX(r.w, 1));
            c->y1 = (float)(c->v / P.top);
        }
        q->median = median(some, m);
        shape_of(q, some, m, is_share(P.up));
        mem_free(count); mem_free(seen);
    }
    P.radius = CLAMP(tight / 2.25 / ui_scale, 0.7 * P.radius, P.radius);    /* many cells of the same value side by side stay dots */
    for (int i = 0; i < n; i++) {
        Dot *c = &d->dot.v[i / N];
        Spot *q = &c->at[i % N];
        if (!columns() && q->v >= 0) { q->x1 = (float)(w[i] / P.right); q->y1 = (float)(q->v / P.top); }
        if ((i % N & 1) && q->v < 0) { q->x1 = c->at[i % N - 1].x1; q->y1 = c->at[i % N - 1].y1; }      /* the bud goes back into its cell, and comes out of it */
        q->a1 = q->v >= 0 && P.up.kind != M_PHASE;
        q->c = dot_color(c, i % N, false);
        if (q->x0 < 0) { q->x0 = q->x1; q->y0 = 0; q->a0 = 0; }    /* new: it rises from the axis */
        if (!glide) { q->x0 = q->x1; q->y0 = q->y1; q->a0 = q->a1; }
    }
    for (int m = 0; m < d->image.n; m++) {
        bool *in = NEW(bool, all + 1);
        for (int i = 0; i < n; i++) { const Spot *z = &d->dot.v[i / N].at[i % N]; if (d->dot.v[i / N].image == m && z->v >= 0) in[z->col] = true; }
        for (int k = 0; k < all; k++) P.col[k].images += in[k];
        mem_free(in);
    }
    u64 look = 14695981039346656037ull;
    double parts[] = { P.up.kind, P.up.gene, P.split, P.numbers, P.cats, P.hues, L, P.top };
    for (int i = 0; i < COUNT(parts); i++) look = (look ^ (u64)(i64)(parts[i] * 8)) * 1099511628211ull;
    for (int k = 0; k < all; k++) look = (look ^ (u64)(i64)(P.col[k].median * 8) ^ (u64)P.col[k].cells << 32) * 1099511628211ull;
    if (look != P.look) { P.look = look; P.shaped = ui_time(); }
    if (glide) P.changed = ui_time();
    mem_free(w); mem_free(some); mem_free(order);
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
    if (c->phase == PHASES - 1 && n < cap) n += (size_t)snprintf(tip + n, cap - n, "\nno phase: %s", WHY[c->why].text);
    for (int g = 0; g < d->genes && n < cap; g++) if (c->total[g] >= 0) {
        n += (size_t)snprintf(tip + n, cap - n, "\n%s: %.0f", d->gene[g], c->total[g]);
        if (c->budded && n < cap) n += (size_t)snprintf(tip + n, cap - n, ", %.0f in the bud", c->bud[g]);
    }
    if (more && n < cap) n += (size_t)snprintf(tip + n, cap - n, "\n+ %d more cell%s at this place", more, more == 1 ? "" : "s");
}
static void number(char *t, size_t cap, double v, bool share) { snprintf(t, cap, v >= 100 || (share && v >= 10) || v == floor(v) ? "%.0f%s" : share || v >= 10 ? "%.1f%s" : v < 1 ? "%.2g%s" : "%.3g%s", v, share ? " %" : ""); }

static bool has(const Dot *c) { for (int s = 0; s < P.parts; s++) if (c->at[s].v >= 0) return true; return false; }       /* it is in the plot */
/* "15 cells without a phase: 12 no bud, but ...; 3 ..." of the cells in view, or of one category; false: there are none */
static bool why_text(char *t, size_t cap, int k, const char *between) {
    int n[WHYS] = {0}, all = 0, kinds = 0;
    for (int i = 0; i < P.d.dot.n; i++) {
        const Dot *c = &P.d.dot.v[i];
        if (c->phase < PHASES - 1 || !has(c) || (k >= 0 && cat_of(c, 0, P.split) != k)) continue;
        n[c->why]++; all++;
    }
    if (!all) return false;
    for (int w = 0; w < WHYS; w++) kinds += n[w] > 0;
    size_t at = (size_t)snprintf(t, cap, k < 0 ? "%d cell%s without a cell cycle phase: " : "", all, all == 1 ? "" : "s");
    for (bool first = true;; first = false) {                   /* the most frequent first */
        int most = 0;
        for (int w = 1; w < WHYS; w++) if (n[w] > n[most]) most = w;
        if (!n[most] || at >= cap) break;
        at += (size_t)snprintf(t + at, cap - at, kinds > 1 ? "%s%d with %s" : "%s%.0d%s", first ? "" : between, kinds > 1 ? n[most] : 0, WHY[most].text);
        n[most] = 0;
    }
    return true;
}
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
            Color fill = ink->paper ? phase_color(f, true) : color_mix(ink->back, phase_color(f, false), 0.88);
            int here = 0;
            for (int i = 0; P.selected && i < P.d.dot.n; i++) here += P.d.dot.v[i].sel && P.d.dot.v[i].phase == f && cat_of(&P.d.dot.v[i], 0, P.split) == k;
            if (P.selected && !ink->paper) {                      /* bright as far as its cells are selected */
                draw_round(b, S(4), color_alpha(fill, 0.3));
                int part = (int)(b.h * (double)here / c->phase[f] + 0.5);
                if (part) draw_round(rect(b.x, b.y + b.h - part, b.w, part), S(4), fill);
            } else draw_round(b, S(4), fill);
            char t[900];
            const char *name = cat_value(CAT_PHASE, f);
            snprintf(t, sizeof t, "%s  %.0f %%", name, 100.0 * c->phase[f] / all);
            bool dark = ink->paper ? f == 2 || f == 1 : f == PHASES - 1 || (P.selected && here * 2 < c->phase[f]);
            if (b.h >= S(15) && text_width(t, FONT_NORMAL) < w - S(8)) draw_text_in(b, t, FONT_NORMAL, dark ? 0xffffffff : 0xff20242b, ALIGN_CENTER);
            if (can && ui_hovered(b) && !P.drag) {
                int n = snprintf(t, sizeof t, "%s, %s: %d of %d cells\n", cat_value(P.split, k), name, c->phase[f], c->cells);
                if (f == PHASES - 1 && n > 0 && n < (int)sizeof t && why_text(t + n, sizeof t - (size_t)n, k, "\n")) n = (int)strlen(t), snprintf(t + n, sizeof t - (size_t)n, "\n");
                n = (int)strlen(t);
                snprintf(t + n, sizeof t - (size_t)n, "Click to select them");
                draw_round_frame(b, S(4), S(1), 0xffffffff);
                ui_tooltip_now(t);
                ui_cursor(CUR_HAND);
                if (ui_mouse_pressed(0)) {
                    bool add = ui_mods() & MOD_SHIFT;
                    for (int i = 0; i < P.d.dot.n; i++) { Dot *q = &P.d.dot.v[i]; bool in = q->phase == f && cat_of(q, 0, P.split) == k; q->sel = in || (add && q->sel); }
                    selection_changed();
                }
            }
        }
    }
}
static void place(const Dot *c, int part, Rect p, double t, double *x, double *y) {
    const Spot *q = &c->at[part];
    *x = p.x + (q->x0 + (q->x1 - q->x0) * t) * p.w;
    *y = p.y + p.h - (q->y0 + (q->y1 - q->y0) * t) * p.h;
}
static Color column_color(int g, bool paper) {                 /* of the shape behind the dots */
    if (P.colour == CAT_NONE) return P.split == CAT_GENE ? cat_color(CAT_GENE, g / P.lanes / P.hues, paper) : gene_color(P.up, paper);
    if (P.colour == P.split) return cat_color(P.split, g / P.lanes, paper);
    return P.hues > 1 ? cat_color(P.colour, g / P.lanes % P.hues, paper) : paper ? 0xff8a8f99 : 0xff8f97a5;
}
static void draw_shape(Rect p, const Column *q, Color c, Color back, double alpha) {
    double mid = p.x + (q->x0 + q->x1) / 2 * p.w, half = MIN((q->x1 - q->x0) * p.w * 0.42, 170 * ui_scale), y0 = p.y + p.h - q->hi / P.top * p.h, y1 = p.y + p.h - q->lo / P.top * p.h;
    if (q->hi <= q->lo || alpha <= 0.01 || y1 - y0 < 2) return;
    for (int y = (int)ceil(y0); y < (int)floor(y1); y++) {
        double f = (y1 - y - 0.5) / (y1 - y0) * STEPS;
        int s = CLAMP((int)f, 0, STEPS - 1);
        double w = half * (q->shape[s] + (q->shape[s + 1] - q->shape[s]) * CLAMP(f - s, 0, 1));
        int x = (int)(mid - w + 0.5);
        draw_rect(rect(x, y, (int)(mid + w + 0.5) - x, 1), color_alpha(c, 0.15 * alpha));
    }
    Color edge = color_mix(back, c, 0.35 * alpha);              /* solid: the pieces of the edge overlap */
    for (int s = 0; s < STEPS; s++) for (int side = -1; side <= 1; side += 2)
        draw_line(mid + side * half * q->shape[s], y1 + (y0 - y1) * s / STEPS, mid + side * half * q->shape[s + 1], y1 + (y0 - y1) * (s + 1) / STEPS, 1.2 * ui_scale, edge);
}
static double median_half(double w) { return P.lanes > 1 ? MIN(w * 0.26, S(30)) : MIN(w * 0.34, S(90)); }
/* the median of a column: a bar behind the dots, so that it hides none of them, with its number beside it */
static void draw_median(Rect p, const Ink *ink, int g) {
    const Column *c = &P.col[g];
    double k = ui_scale, w = (c->x1 - c->x0) * p.w, x0 = p.x + c->x0 * p.w, mid = x0 + w / 2, half = median_half(w), at = c->median / P.top;
    if (!c->cells) return;
    if (!ink->paper) { ui_push_id("column", g); at = ui_ease(ui_id("median"), at, 0.45); ui_pop_id(); }
    double y = p.y + p.h - at * p.h;
    if (P.lanes == 1) draw_line(mid - half, y, mid + half, y, 2.6 * k, ink->text);      /* mother and bud: the end of the line between the two */
    char num[32];
    number(num, sizeof num, c->median, is_share(P.up));
    if (P.lanes > 1) {                                          /* outside, away from the lines: of the mothers on the left, of the buds on the right */
        int wide = text_width(num, FONT_SMALL | FONT_BOLD) + S(4), x = g & 1 ? (int)mid + S(18) : (int)mid - S(18) - wide;
        draw_text_in(rect(x, (int)y - S(9), wide, S(18)), num, FONT_SMALL | FONT_BOLD, ink->text, g & 1 ? ALIGN_LEFT : ALIGN_RIGHT);
        return;
    }
    int style = P.hues * P.lanes > 1 ? FONT_SMALL | FONT_BOLD : FONT_NORMAL | FONT_BOLD, tw = text_width(num, style), nx = (int)(mid + half) + S(6);
    if (nx + tw > x0 + w + S(8)) return;
    draw_round(rect(nx - S(2), (int)y - S(9), tw + S(4), S(18)), S(4), color_alpha(ink->back, 0.75));
    draw_text_in(rect(nx, (int)y - S(9), tw + S(4), S(18)), num, style, ink->text, ALIGN_LEFT);
}
/* the mouse over the dots: the numbers of a cell, a click, a drag over several. hit: the dot below it, -1: none */
static void touch_dots(Rect p, bool can, bool over, int hit, double radius) {
    Data *d = &P.d;
    int N = P.parts, mx = ui_mouse_x(), my = ui_mouse_y();
    double k = ui_scale;
    if (hit >= 0 && over) {
        int part = hit % N;
        hit /= N;
        Dot *c = &d->dot.v[hit];
        double x, y, x2, y2;
        for (int z = 1; z < N; z += 2) if (c->at[z].a1 > 0) {
            place(c, z - 1, p, 1, &x, &y); place(c, z, p, 1, &x2, &y2);
            draw_line(x, y, x2, y2, 2 * k, 0xffffffff);
        }
        for (int z = 0; z < N; z++) {                           /* with a bud: both ends of its line; with every RNA: all dots of this cell */
            if (c->at[z].a1 <= 0) continue;
            place(c, z, p, 1, &x, &y);
            draw_disc(x, y, radius + 3.5 * k, color_alpha(c->at[z].c, 0.35));
            draw_disc(x, y, radius + 1.5 * k, 0xffffffff);
            draw_disc(x, y, radius, c->at[z].c);
        }
        int more = 0;
        for (int i = 0; i < d->dot.n; i++) { const Spot *q = &d->dot.v[i].at[part]; more += i != hit && q->a1 > 0 && q->x1 == c->at[part].x1 && q->y1 == c->at[part].y1; }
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
    } else if (can && way() >= 1 && ui_hovered(rect_inset(p, -S(24))) && ui_mouse_pressed(0)) { P.drag = true; P.px = mx; P.py = my; }
    if (P.drag) {
        bool far_ = abs(mx - P.px) > S(3) || abs(my - P.py) > S(3), add = ui_mods() & MOD_SHIFT;
        double x0 = MIN(mx, P.px), x1 = MAX(mx, P.px), y0 = MIN(my, P.py), y1 = MAX(my, P.py);
        if (far_) { draw_rect(rect((int)x0, (int)y0, (int)(x1 - x0), (int)(y1 - y0)), 0x18ffffff); draw_box(x0, y0, x1, y1, 1.2 * k, T.text); }
        if (!ui_mouse_down(0)) {
            P.drag = false;
            for (int i = 0; i < d->dot.n; i++) {
                Dot *c = &d->dot.v[i];
                bool in = false;
                for (int z = 0; z < N; z++) { double x, y; place(c, z, p, 1, &x, &y); in |= far_ && c->at[z].a1 > 0 && x >= x0 && x <= x1 && y >= y0 && y <= y1; }
                c->sel = in || (add && c->sel);
            }
            selection_changed();
        }
    }
}
static void draw_dots(Rect p, const Ink *ink, bool can) {
    Data *d = &P.d;
    int N = P.parts, n = N * d->dot.n;
    double t = ink->paper ? 1 : way(), k = ui_scale, radius = MIN(P.radius, P.lanes > 1 ? 3.6 : 9) * k, near = 9 * k;
    int hit = -1, mx = ui_mouse_x(), my = ui_mouse_y();
    bool over = can && ui_hovered(p) && t >= 1 && !P.drag;
    double alpha = columns() ? 0.92 : 0.66;      /* cells with the same two numbers lie on each other: the place gets brighter */
    double shown = ink->paper ? 1 : ui_since(P.shaped, 0.5);
    int all = P.cats * P.hues * P.lanes;
    /* the shape only where the dots lie over each other: otherwise they show it themselves */
    int full = 0, used = 0;
    bool crowded = false;
    for (int g = 0; columns() && P.lanes == 1 && g < all; g++) if (P.col[g].cells) {
        double r = P.radius * P.laid_scale;
        used++; full += P.col[g].pitch < 1.1 * r; crowded |= P.col[g].pitch < 0.5 * r;
    }
    crowded |= 2 * full > used;
    for (int g = 0; crowded && g < all; g++) draw_shape(p, &P.col[g], column_color(g, ink->paper), ink->back, shown * (P.selected && !ink->paper ? 0.55 : 1));
    /* mothers and buds: the cells in grey with a quiet line each, and the medians in colour. With phases it is the other way round */
    bool grey = P.lanes > 1 && P.colour != CAT_PHASE;
    Color quiet = color_mix(ink->back, ink->dim, 0.75);
    int linked = 0;
    for (int i = 1; P.lanes > 1 && i < n; i += 2) linked += d->dot.v[i / N].at[i % N].a1 > 0;
    double thread = CLAMP(0.5 * sqrt(20.0 * P.cats * P.hues / MAX(linked, 1)), 0.12, 0.38);
    for (int pass = 0; pass < 2; pass++) for (int i = 1; i < n; i += 2) {
        const Dot *c = &d->dot.v[i / N];
        const Spot *q = &c->at[i % N];
        double a = ink->paper ? q->a1 : q->a0 + (q->a1 - q->a0) * t;
        if (a <= 0.01 || (P.selected && c->sel) != pass) continue;
        double x0, y0, x1, y1;
        place(c, i % N - 1, p, t, &x0, &y0); place(c, i % N, p, t, &x1, &y1);
        if (pass) draw_line(x0, y0, x1, y1, 1.3 * k, color_alpha(ink->text, MAX(1.6 * thread, 0.3) * a));
        else draw_line(x0, y0, x1, y1, 1 * k, color_alpha(ink->dim, a * (P.selected ? 0.5 * thread : thread)));
    }
    for (int g = 0; columns() && g < all; g++) draw_median(p, ink, g);
    for (int pass = 0; pass < 2; pass++) for (int i = 0; i < n; i++) {      /* the selected ones on top */
        const Dot *c = &d->dot.v[i / N];
        const Spot *q = &c->at[i % N];
        double a = ink->paper ? q->a1 : q->a0 + (q->a1 - q->a0) * t, x, y;
        if (a <= 0.01 || (P.selected && c->sel) != pass) continue;
        place(c, i % N, p, t, &x, &y);
        Color col = ink->paper ? dot_color(c, i % N, true) : q->c;
        bool none = P.colour == CAT_PHASE && c->phase == PHASES - 1;      /* no phase: an open dot */
        if (none) col = phase_color(0, ink->paper);
        if (grey) col = pass ? ink->text : quiet;
        /* a thin edge keeps neighbours apart; not where they lie over each other, it would hide those below */
        double apart = columns() && q->col < all ? CLAMP((P.col[q->col].pitch * (ink->paper ? k / P.laid_scale : 1) / (2 * radius) - 0.8) / 0.2, 0, 1) : 0;
        if (apart > 0) draw_disc(x, y, radius + 0.9 * k, color_alpha(ink->back, 0.75 * a * apart));
        if (pass) { draw_disc(x, y, radius + 1.4 * k, color_alpha(ink->text, a)); draw_disc(x, y, radius, color_alpha(col, a)); }
        else draw_disc(x, y, radius, color_alpha(col, a * (P.selected ? 0.28 : alpha)));
        if (none) draw_disc(x, y, radius * 0.52, color_alpha(ink->back, a));
        if (over && q->a1 > 0) { double z = hypot(x - mx, y - my); if (z <= near) { near = z; hit = i; } }
    }
    for (int g = 0; P.lanes > 1 && g < all; g += 2) {
        const Column *c = &P.col[g];
        if (!c->cells) continue;
        double at[2];
        for (int z = 0; z < 2; z++) {
            at[z] = c[z].median / P.top;
            if (!ink->paper) { ui_push_id("column", g + z); at[z] = ui_ease(ui_id("median"), at[z], 0.45); ui_pop_id(); }
        }
        double x0 = p.x + (c->x0 + c->x1) / 2 * p.w, x1 = p.x + (c[1].x0 + c[1].x1) / 2 * p.w;
        double y0 = p.y + p.h - at[0] * p.h, y1 = p.y + p.h - at[1] * p.h;
        Color col = color_mix(ink->back, grey ? column_color(g, ink->paper) : ink->text, P.selected && !ink->paper ? 0.45 : 1);
        draw_line(x0, y0, x1, y1, 3 * k, col);
        for (int z = 0; z < 2; z++) { draw_disc(z ? x1 : x0, z ? y1 : y0, 6.6 * k, ink->back); draw_disc(z ? x1 : x0, z ? y1 : y0, 5 * k, col); }
    }
    int open = open_image();
    for (int i = 0; !ink->paper && cells_chosen() && i < n; i++) {      /* the cell in the light on the other side */
        const Dot *c = &d->dot.v[i / N];
        double x, y;
        if (c->image != open || c->label != cells_chosen() || c->at[i % N].a1 <= 0) continue;
        place(c, i % N, p, 1, &x, &y);
        draw_ring(x, y, radius + 4 * k, 1.6 * k, 0xffffffff);
    }
    for (int g = 0; columns() && P.hues * P.lanes == 1 && g < all; g++) if (!P.col[g].cells)
        draw_text_in(rect(p.x + (int)(P.col[g].x0 * p.w), p.y + p.h - S(28), (int)((P.col[g].x1 - P.col[g].x0) * p.w), S(20)), "no cells", FONT_SMALL, ink->dim, ALIGN_CENTER);
    /* with the mouse on a median: the images by themselves. Cells of one image are not independent, images nearly are */
    for (int g = 0; over && hit < 0 && columns() && g < all; g++) {
        const Column *c = &P.col[g];
        double w = (c->x1 - c->x0) * p.w, mid = p.x + c->x0 * p.w + w / 2, half = median_half(w), y = p.y + p.h - c->median / P.top * p.h;
        if (!c->cells || fabs(mx - mid) > half + 22 * k || fabs(my - y) > 8 * k) continue;
        float *some = NEW(float, n + 1);
        char tip[900], num[32];
        number(num, sizeof num, c->median, is_share(P.up));
        size_t len = (size_t)snprintf(tip, sizeof tip, "median %s of %d cells", num, c->cells);
        for (int m = 0, r = 0; c->images > 1 && m < d->image.n; m++) {
            int found = 0;
            for (int i = 0; i < n; i++) { const Spot *z = &d->dot.v[i / N].at[i % N]; if (d->dot.v[i / N].image == m && z->v >= 0 && z->col == g) some[found++] = z->v; }
            if (!found) continue;
            double v = median(some, found), ry = p.y + p.h - v / P.top * p.h;
            draw_disc(mid, ry, 5.6 * k, ink->back); draw_ring(mid, ry, 3.9 * k, 1.5 * k, ink->text);
            if (++r > 12 || len >= sizeof tip - 60) continue;
            number(num, sizeof num, v, is_share(P.up));
            len += (size_t)snprintf(tip + len, sizeof tip - len, r == 12 && c->images > 12 ? "\n..." : "\n%.60s: %s (%d)", d->image.v[m].stem, num, found);
            len = MIN(len, sizeof tip - 1);
        }
        mem_free(some);
        ui_tooltip_now(tip);
        break;
    }
    touch_dots(p, can, over, hit, radius);
}
/* ================================================================================== the figures of the paper
   Jnied et al. 2026, doi 10.64898/2026.11.17.763897, after its R code (doi 10.5281/zenodo.24315447, BudSegmentationAnalysis.Rmd):
   a row of panels for every RNA, a column for every condition; box plots as ggplot's geom_boxplot, lines as its geom_smooth(method = "gam"). */
enum { PAPER_OWN, PAPER_COUNT, PAPER_SHARE, PAPER_REPLICATES, PAPER_TEST, PAPER_SIZE, PAPER_BUD, PAPER_NASCENT, PAPER_NASCENT_BUD, PAPERS };
static const struct { const char *item, *title, *caption; } PAPER[PAPERS] = {
    { "your own choice", "", "" },
    { "RNAs by phase (2B, 3B)", "RNAs per cell, by cell cycle phase", "Box: the middle half of the cells, with the median. Whiskers: up to 1.5 times the height of the box. Dots: cells beyond them" },
    { "Bud share by phase (2C, 3C)", "Share of the RNAs in the bud (%), by cell cycle phase", "Box: the middle half of the cells, with the median. A cell without a bud counts as 0 %" },
    { "Bud share by replicate (2D)", "Share of the RNAs in the bud (%), by replicate", "Cells with a bud. Box: the middle half of the cells, with the median" },
    { "Bud share, t tests (S5, S7)", "Share of the RNAs in the bud (%), compared", "" },
    { "RNAs by cell size (4A)", "RNAs per cell, by cell size", "Each dot is a cell. Line: smoothed mean (GAM) with its 95 % band" },
    { "Bud: RNAs by area (4B)", "Share of the RNAs in the bud (%), by the bud's share of the area", "Grey line: RNAs spread evenly over the cell. Above it: enriched in the bud. Coloured line: smoothed mean (GAM) with its 95 % band" },
    { "Nascent RNAs, mother (S6)", "Nascent RNAs in the nucleus of the mother, by cell size", "Each dot is a cell. Line: smoothed mean (GAM) with its 95 % band" },
    { "Nascent RNAs, bud (S6)", "Nascent RNAs in the nucleus of the bud, by bud size", "Each dot is a cell with a bud. Line: smoothed mean (GAM) with its 95 % band" },
};
enum { ROW_HEAD = 30, PAPER_COLUMNS = 12, BOXES = 1200 };
typedef struct { Rect r; int cells; bool line; Trend trend; } Panel;      /* r: in the pixels of the window, inside the plot */
typedef struct { int panel, slot, n; double x0, x1; float lo, q1, median, q3, hi; double mean, var; } Box;      /* x0, x1: 0..1 of the plot */
static struct {
    Panel panel[GENES * PAPER_COLUMNS];
    int rows, cols, slots, over, out, hidden;                /* over: cells beyond the axes, drawn at their edge; out: left out; hidden: conditions without room */
    int col[VALUES + 2], slot[VALUES + 2];                   /* the category of a column, and of a place along (not for images) */
    Box *box; int boxes;
    double left, right, step_x, top, step, sum[GENES * PAPER_COLUMNS][VALUES + 2][2];
    int n[GENES * PAPER_COLUMNS][VALUES + 2];                /* PAPER_TEST: all cells of a condition, for the mean and the t test */
} F;
static bool paper_boxes(void) { return P.paper >= PAPER_COUNT && P.paper <= PAPER_TEST; }
static int replicates(void) { for (int k = 0; k < P.d.vars; k++) if (is_replicate(&P.d.var[k])) return k; return CAT_IMAGE; }
static int facet_now(void) {                                   /* the variable of the columns; CAT_NONE: one column for all */
    if (P.facet >= 0 && P.facet < P.d.vars) return P.facet;
    if (P.facet == CAT_NONE) return CAT_NONE;
    for (int k = 0; k < P.d.vars; k++) if (!is_replicate(&P.d.var[k])) return k;
    return CAT_NONE;
}
/* a number of the cell for this figure; false: it is not in it. x: for the scatter plots */
static bool paper_value(const Dot *c, int g, double *x, double *y) {
    float t = c->total[g];
    double share = t > 0 ? 100.0 * c->bud[g] / t : -1;
    *x = 0;
    if (t < 0) return false;
    switch (P.paper) {
    case PAPER_COUNT: *y = t; return true;
    case PAPER_SHARE: *y = share; return t > 0;
    case PAPER_REPLICATES: *y = share; return t > 0 && c->budded;
    case PAPER_TEST: *y = share; return t > 0 && c->budded && c->phase > 0 && c->phase < PHASES - 1;
    case PAPER_SIZE: *x = c->area; *y = t; return c->area > 4;
    case PAPER_BUD: *x = c->area > 0 ? 100.0 * c->bud_area / c->area : 0; *y = share; return t > 0 && c->budded && c->area > 0;
    case PAPER_NASCENT: *x = c->area; *y = c->nascent[g] - c->nascent_bud[g]; return c->area > 4 && c->nascent[g] >= 0;
    default: *x = c->bud_area; *y = c->nascent_bud[g]; return c->budded && c->bud_area > 0 && c->nascent[g] >= 0;
    }
}
static double quantile(const float *v, int n, double q) { double at = (n - 1) * q; int i = MIN((int)at, MAX(n - 2, 0)); return n < 2 ? v[0] : v[i] + (at - i) * (v[i + 1] - v[i]); }      /* type 7 of R; v is sorted */
static double end_of(float *v, int n, double part) { if (!n) return 0; qsort(v, (size_t)n, sizeof *v, by_float); return quantile(v, n, part); }
static int category_count(int cat, int *list, int most, int *hidden) {      /* the values of a variable that some image has */
    int n = 0;
    *hidden = 0;
    if (cat == CAT_NONE) { list[0] = 0; return 1; }
    for (int k = 0; k <= P.d.var[cat].n; k++) {
        bool there = false;
        for (int i = 0; i < P.d.image.n && !there; i++) there = (P.d.image.v[i].value[cat] < 0 ? P.d.var[cat].n : P.d.image.v[i].value[cat]) == k;
        if (!there) continue;
        if (n < most) list[n++] = k; else ++*hidden;
    }
    return MAX(n, 1);
}
static int place_in(const int *list, int n, int k) { for (int i = 0; i < n; i++) if (list[i] == k) return i; return -1; }
static void lay_paper(Rect r, bool glide) {
    Data *d = &P.d;
    int N = 2 * d->genes, cat = facet_now(), rep = replicates();
    double t = way();
    P.parts = N; P.laid = r; P.laid_scale = ui_scale; P.cats = P.hues = P.lanes = 1;
    mem_free(P.col); P.col = NEW(Column, 1);
    if (cat == rep) rep = CAT_IMAGE;
    F.rows = MAX(d->genes, 1); F.over = F.out = F.hidden = 0;
    bool test = P.paper == PAPER_TEST;
    /* the images of a condition, one after the other: where no replicates are named */
    int *nth = NEW(int, d->image.n + 1), widest = 1, hidden = 0;
    for (int i = 0; i < d->image.n; i++) { for (int q = 0; q < i; q++) nth[i] += cat == CAT_NONE || d->image.v[q].value[cat] == d->image.v[i].value[cat]; widest = MAX(widest, nth[i] + 1); }
    if (test) { F.cols = 3; F.slots = category_count(cat, F.slot, VALUES, &hidden); }
    else {
        F.cols = category_count(cat, F.col, CLAMP(r.w / S(P.paper == PAPER_REPLICATES ? 90 : 74), 1, PAPER_COLUMNS), &F.hidden);
        F.slots = P.paper == PAPER_REPLICATES ? rep == CAT_IMAGE ? MIN(widest, VALUES) : category_count(rep, F.slot, VALUES, &hidden) : PHASES - (F.cols > 1);      /* cells without a phase: only beside a single condition, as in the paper */
    }
    int gap = S(16), head = S(ROW_HEAD), w = (r.w - gap * (F.cols - 1)) / F.cols, h = r.h / F.rows - head;
    for (int k = 0; k < F.rows * F.cols; k++) F.panel[k] = (Panel){ .r = rect(r.x + k % F.cols * (w + gap), r.y + r.h - (F.rows - k / F.cols) * (h + head) + head, w, h) };
    memset(F.n, 0, sizeof F.n); memset(F.sum, 0, sizeof F.sum);
    int n = d->dot.n * d->genes, sub = test ? rep == CAT_IMAGE ? MIN(widest, VALUES) : category_count(rep, F.col, VALUES, &hidden) : 1;
    F.boxes = paper_boxes() ? F.rows * F.cols * F.slots * sub : 0;
    if (F.boxes > BOXES) { sub = MAX(BOXES / (F.rows * F.cols * F.slots), 1); F.boxes = F.rows * F.cols * F.slots * sub; }
    mem_free(F.box); F.box = NEW(Box, F.boxes + 1);
    float *some = NEW(float, n + 1), *many = NEW(float, n + 1);
    double *x = NEW(double, n + 1), *y = NEW(double, n + 1);
    int *panel = NEW(int, n + 1), *group = NEW(int, n + 1), m = 0;
    for (int i = 0; i < n; i++) {
        const Dot *c = &d->dot.v[i / d->genes];
        const Image *im = &d->image.v[c->image];
        int g = i % d->genes, value = cat == CAT_NONE ? 0 : im->value[cat] < 0 ? d->var[cat].n : im->value[cat], col, slot = 0, one = 0;
        panel[i] = -1;
        if (!paper_value(c, g, &x[i], &y[i])) continue;
        int replicate = rep == CAT_IMAGE ? nth[c->image] : place_in(test ? F.col : F.slot, test ? sub : F.slots, im->value[rep] < 0 ? d->var[rep].n : im->value[rep]);
        if (test) { col = c->phase - 1; slot = place_in(F.slot, F.slots, value); one = replicate; }
        else { col = place_in(F.col, F.cols, value); if (paper_boxes()) slot = P.paper == PAPER_REPLICATES ? replicate : c->phase; }
        if (col < 0 || slot < 0 || slot >= F.slots) continue;
        if (P.paper == PAPER_BUD && x[i] > 53) { F.out++; continue; }      /* the limit of the figure in the paper, also for its lines */
        panel[i] = g * F.cols + col;
        group[i] = one >= 0 && one < sub ? (panel[i] * F.slots + slot) * sub + one : -1;
        F.panel[panel[i]].cells++;
        if (test) { F.n[panel[i]][slot]++; F.sum[panel[i]][slot][0] += y[i]; F.sum[panel[i]][slot][1] += y[i] * y[i]; }
        some[m] = (float)y[i]; many[m++] = (float)x[i];
    }
    /* the axes: up to where nearly all cells are, the few beyond stand at the edge. The same for all panels */
    Measure count = { M_RNA, 0 };
    bool share = P.paper == PAPER_SHARE || P.paper == PAPER_REPLICATES || test || P.paper == PAPER_BUD;
    F.top = share ? 100 : axis_end(count, end_of(some, m, 0.995));
    F.step = share ? 25 : nice_step(F.top, 1);
    double from = end_of(many, m, 0.002), to = end_of(many, m, 0.99);
    F.step_x = P.paper == PAPER_BUD ? 25 : nice_step(to - (P.paper == PAPER_NASCENT_BUD ? 0 : from), 1); F.left = P.paper == PAPER_BUD || P.paper == PAPER_NASCENT_BUD ? 0 : floor(from / F.step_x) * F.step_x;
    F.right = P.paper == PAPER_BUD ? 53 : MAX(ceil(to / F.step_x), F.left / F.step_x + 1) * F.step_x;
    double tall = test ? 100 + 13 * MIN(F.slots - 1, 6) : F.top;
    /* boxes */
    int *order = NEW(int, n + 1), *first = NEW(int, F.boxes + 2);
    for (int i = 0; F.boxes && i < n; i++) if (panel[i] >= 0 && group[i] >= 0) first[group[i] + 1]++;
    for (int k = 0; k < F.boxes; k++) first[k + 1] += first[k];
    for (int i = 0; F.boxes && i < n; i++) if (panel[i] >= 0 && group[i] >= 0) order[first[group[i]] + F.box[group[i]].n++] = i;
    for (int k = 0; k < F.boxes; k++) {
        Box *b = &F.box[k];
        b->panel = k / sub / F.slots; b->slot = k / sub % F.slots;
        const Rect *q = &F.panel[b->panel].r;
        int used = 0, at = 0;                                      /* boxes of a condition side by side, without holes for replicates it has not */
        for (int z = k / sub * sub; z < k / sub * sub + sub; z++) { used += F.box[z].n > 0; at += z < k && F.box[z].n > 0; }
        double slot = (double)q->w / F.slots, wide = MIN(slot * (test ? 0.86 : 0.72), S(test ? 110 : 54)), mid = q->x - r.x + slot * (b->slot + 0.5), one = wide / MAX(used, 1);
        b->x0 = (mid - wide / 2 + at * one + (used > 1 ? one * 0.1 : 0)) / MAX(r.w, 1); b->x1 = (mid - wide / 2 + (at + 1) * one - (used > 1 ? one * 0.1 : 0)) / MAX(r.w, 1);
        if (!b->n) continue;
        for (int z = 0; z < b->n; z++) some[z] = (float)y[order[first[k] + z]];
        qsort(some, (size_t)b->n, sizeof *some, by_float);
        b->q1 = (float)quantile(some, b->n, 0.25); b->median = (float)quantile(some, b->n, 0.5); b->q3 = (float)quantile(some, b->n, 0.75);
        float reach = 1.5f * (b->q3 - b->q1) + 1e-4f;             /* a cell right on the limit belongs to the whisker */
        b->lo = b->q1; b->hi = b->q3;
        for (int z = 0; z < b->n; z++) { if (some[z] >= b->q1 - reach) b->lo = MIN(b->lo, some[z]); if (some[z] <= b->q3 + reach) b->hi = MAX(b->hi, some[z]); }
    }
    /* lines */
    for (int k = 0; !paper_boxes() && k < F.rows * F.cols; k++) {
        double *u = NEW(double, F.panel[k].cells + 1), *v = NEW(double, F.panel[k].cells + 1);
        int q = 0;
        for (int i = 0; i < n; i++) if (panel[i] == k) { u[q] = x[i]; v[q++] = y[i]; }
        F.panel[k].line = trend_fit(u, v, q, &F.panel[k].trend);
        mem_free(u); mem_free(v);
    }
    /* the cells */
    for (int i = 0; i < d->dot.n; i++) for (int s = 0; s < 2 * GENES; s++) {
        Dot *c = &d->dot.v[i];
        Spot *q = &c->at[s];
        int k = s & 1 || s >= N ? -1 : i * d->genes + s / 2;
        if (glide && q->x0 >= 0) { q->x0 += (float)((q->x1 - q->x0) * t); q->y0 += (float)((q->y1 - q->y0) * t); q->a0 += (float)((q->a1 - q->a0) * t); }
        q->v = -1; q->a1 = 0; q->col = 0;
        if (k < 0 || panel[k] < 0 || (F.boxes && group[k] < 0)) continue;
        const Rect *p = &F.panel[panel[k]].r;
        double px, up = y[k] / tall;
        if (F.boxes) {
            const Box *b = &F.box[group[k]];
            double side = ((u32)(c->label * 2654435761u + (u32)c->image * 40503u) >> 16) / 65536.0 - 0.5;      /* spread over the width of the box */
            bool beyond = y[k] < b->lo || y[k] > b->hi;
            px = ((b->x0 + b->x1) / 2 + side * (b->x1 - b->x0) * (beyond ? 0.3 : 0.7)) * r.w;
            q->col = group[k];
        } else px = p->x - r.x + (x[k] - F.left) / (F.right - F.left) * p->w;
        F.over += y[k] > F.top || (!F.boxes && (x[k] < F.left || x[k] > F.right));
        px = CLAMP(px, p->x - r.x, p->x - r.x + p->w); up = CLAMP(up, 0, 1);
        q->v = (float)y[k]; q->a1 = 1;
        q->x1 = (float)(px / MAX(r.w, 1)); q->y1 = (float)((r.y + r.h - (p->y + p->h - up * p->h)) / MAX(r.h, 1));
        q->c = gene_color((Measure){ M_RNA, s / 2 }, false);
        if (q->x0 < 0 || !glide) { q->x0 = q->x1; q->y0 = q->y1; q->a0 = glide ? 0 : 1; }
    }
    P.radius = CLAMP(2.6 * sqrt(150.0 / MAX((double)m / MAX(F.rows * F.cols, 1), 1)), 0.9, 3.6);
    P.look = 0;
    if (glide) P.changed = P.shaped = ui_time();
    mem_free(nth); mem_free(some); mem_free(many); mem_free(x); mem_free(y); mem_free(panel); mem_free(group); mem_free(order); mem_free(first);
}
/* two-sided p of Welch's t test, as t.test in R; -1: it cannot be calculated (fewer than two cells, or all the same) */
static double beta_part(double a, double b, double x) {        /* the regularized incomplete beta function, by its continued fraction */
    if (x <= 0 || x >= 1) return x >= 1;
    if (x > (a + 1) / (a + b + 2)) return 1 - beta_part(b, a, 1 - x);
    double c = 1, e = 1 / (1 - (a + b) * x / (a + 1)), f = e;
    for (int m = 1; m < 500; m++) {
        double k = m * (b - m) * x / ((a + 2 * m - 1) * (a + 2 * m));
        e = 1 / (1 + k * e); c = 1 + k / c; f *= e * c;
        k = -(a + m) * (a + b + m) * x / ((a + 2 * m) * (a + 2 * m + 1));
        e = 1 / (1 + k * e); c = 1 + k / c;
        f *= e * c;
        if (fabs(e * c - 1) < 1e-13) break;
    }
    return exp(lgamma(a + b) - lgamma(a) - lgamma(b) + a * log(x) + b * log1p(-x)) * f / a;
}
static double welch(int n1, const double *s1, int n2, const double *s2) {
    if (n1 < 2 || n2 < 2) return -1;
    double m1 = s1[0] / n1, m2 = s2[0] / n2, v1 = MAX(s1[1] - n1 * m1 * m1, 0) / (n1 - 1) / n1, v2 = MAX(s2[1] - n2 * m2 * m2, 0) / (n2 - 1) / n2, v = v1 + v2;
    if (v <= 1e-12) return -1;
    double t2 = (m1 - m2) * (m1 - m2) / v, df = v * v / (v1 * v1 / (n1 - 1) + v2 * v2 / (n2 - 1));
    return beta_part(df / 2, 0.5, df / (df + t2));
}
static double paper_y(const Rect *p, double v) { double tall = P.paper == PAPER_TEST ? 100 + 13 * MIN(F.slots - 1, 6) : F.top; return p->y + p->h - CLAMP(v / tall, 0, 1) * p->h; }
static void paper_facet(char *out, size_t cap, int k) {
    if (P.paper == PAPER_TEST) snprintf(out, cap, "%s", PHASE[k + 1]);
    else if (facet_now() == CAT_NONE) snprintf(out, cap, "all cells");
    else snprintf(out, cap, "%s", cat_value(facet_now(), F.col[k]));
}
static void paper_slot(char *out, size_t cap, int k) {
    int rep = replicates();
    if (rep == facet_now()) rep = CAT_IMAGE;
    if (P.paper == PAPER_TEST) snprintf(out, cap, "%s", cat_value(facet_now(), F.slot[k]));
    else if (P.paper != PAPER_REPLICATES) snprintf(out, cap, "%s", k == PHASES - 1 ? "NA" : PHASE[k]);
    else if (rep == CAT_IMAGE) snprintf(out, cap, "%d", k + 1);
    else snprintf(out, cap, "%s", cat_value(rep, F.slot[k]));
}
static void draw_paper(Rect r, const Ink *ink, bool can) {
    draw_rect(r, ink->back);
    Rect in = rect(r.x + S(28), r.y + S(20), r.w - S(56), r.h - S(32));
    char t[400], u[200], v[200];
    draw_text_in(cut_top(&in, S(26)), PAPER[P.paper].title, FONT_BIG | FONT_BOLD, ink->text, ALIGN_LEFT);
    if (P.paper == PAPER_TEST && P.col) {
        paper_slot(u, sizeof u, 0);
        snprintf(t, sizeof t, "One box per %s. Bar: mean. t test over the cells, against %s: *** p < 0.001, ** < 0.01, * < 0.05, NS not significant", replicates() == CAT_IMAGE || replicates() == facet_now() ? "image" : "replicate", u);
    } else snprintf(t, sizeof t, "%s", PAPER[P.paper].caption);
    Rect small = rect(in.x, in.y - S(2), in.w, in.h);
    int lines = MIN(draw_text_wrap(small, t, FONT_SMALL, ink->dim, false), 3 * line_height(FONT_SMALL));
    draw_text_wrap(rect(small.x, small.y, small.w, lines), t, FONT_SMALL, ink->dim, true);
    cut_top(&in, lines + S(12));
    /* what is not where it belongs is said below the plot */
    size_t at = 0;
    t[0] = 0;
    if (P.col && F.over) at += (size_t)snprintf(t + at, sizeof t - at, "%d dot%s beyond the axes, drawn at the edge. ", F.over, F.over == 1 ? "" : "s");
    if (P.col && F.out) at += (size_t)snprintf(t + at, sizeof t - at, "%d dots left out: more than 53 %% of the area in the bud, the limit of the paper. ", F.out);
    if (P.col && F.hidden) at += (size_t)snprintf(t + at, sizeof t - at, "%d more condition%s without room here. ", F.hidden, F.hidden == 1 ? "" : "s");
    if (P.paper == PAPER_SHARE || P.paper == PAPER_BUD) at += (size_t)snprintf(t + at, sizeof t - at, "Cells without this RNA have no share and are not shown.");
    bool none = false;
    for (int i = 0; P.col && !paper_boxes() && i < F.rows * F.cols; i++) none |= !F.panel[i].line;
    if (none) at += (size_t)snprintf(t + at, sizeof t - at, " The smoothed line needs a dozen cells of at least 10 different sizes.");
    if (at) draw_text_in(cut_bottom(&in, S(18)), t, FONT_SMALL, ink->dim, ALIGN_LEFT);
    Rect title = cut_bottom(&in, paper_boxes() ? S(6) : S(24)), names = cut_bottom(&in, S(24)), heads = cut_top(&in, S(20));
    cut_left(&in, S(44)); cut_left(&title, S(44));
    Rect p = in;
    if (p.w < S(60) || p.h < S(60) * P.d.genes) return;
    if (!ink->paper) {
        bool size = p.x != P.laid.x || p.y != P.laid.y || p.w != P.laid.w || p.h != P.laid.h;
        if (P.relay || size) { bool glide = P.relay && P.laid.w; P.relay = false; lay_paper(p, glide); }
        P.plot = r;
    }
    if (paper_boxes() ? !F.boxes : false) return;
    double k = ui_scale, z = k / P.laid_scale, came = ink->paper ? 1 : way();
    int hover = -1;
    for (int i = 0; i < F.rows * F.cols; i++) {
        const Panel *q = &F.panel[i];
        Rect a = rect(p.x + (int)((q->r.x - P.laid.x) * z + 0.5), p.y + (int)((q->r.y - P.laid.y) * z + 0.5), (int)(q->r.w * z + 0.5), (int)(q->r.h * z + 0.5));
        int g = i / F.cols, c = i % F.cols;
        Color col = gene_color((Measure){ M_RNA, g }, ink->paper);
        if (!c) draw_text_in(rect(a.x, a.y - S(ROW_HEAD - 7), p.w, S(18)), P.d.gene[g], FONT_NORMAL | FONT_BOLD, col, ALIGN_LEFT);
        if (!g) { paper_facet(u, sizeof u, c); snprintf(v, sizeof v, "%s", u); draw_text_in(rect(a.x, heads.y + S(4), a.w, S(20)), v, FONT_NORMAL | FONT_BOLD, ink->text, ALIGN_CENTER); }
        for (double y = 0; y <= F.top + 1e-9; y += F.step) {
            int at_y = (int)(paper_y(&a, y) + 0.5);
            draw_rect(rect(a.x, at_y, a.w, MAX(S(1), 1)), y > 0 ? ink->grid : color_mix(ink->grid, ink->dim, 0.6));
            if (c || (a.h * F.step / F.top < S(15) && fmod(y / F.step, 2) > 0.5)) continue;
            snprintf(t, sizeof t, "%g", y);
            draw_text_in(rect(a.x - S(76), at_y - S(9), S(68), S(18)), t, FONT_SMALL, ink->dim, ALIGN_RIGHT);
        }
        for (double x = F.left; !paper_boxes() && x <= F.right + 1e-9; x += F.step_x) {
            int at_x = a.x + (int)((x - F.left) / (F.right - F.left) * a.w + 0.5);
            draw_rect(rect(at_x, a.y + a.h, MAX(S(1), 1), S(4)), ink->dim);
            if (g < F.rows - 1 || (c < F.cols - 1 && at_x > a.x + a.w - S(4)) || (a.w * F.step_x / (F.right - F.left) < S(22) && fmod(x / F.step_x, 2) > 0.5)) continue;
            snprintf(t, sizeof t, "%g", x);
            draw_text_in(rect(at_x - S(30), names.y + S(6), S(60), S(16)), t, FONT_SMALL, ink->dim, ALIGN_CENTER);
        }
        for (int s = 0; paper_boxes() && g == F.rows - 1 && s < F.slots; s++) {
            paper_slot(t, sizeof t, s);
            draw_text_in(rect(a.x + a.w * s / F.slots, names.y + S(4), a.w / F.slots, S(18)), t, FONT_SMALL, ink->dim, ALIGN_CENTER);
        }
        if (P.paper == PAPER_BUD) { clip_push(a); draw_line(a.x, a.y + a.h, a.x + a.w, paper_y(&a, F.right), 1.6 * k, color_mix(ink->back, ink->dim, 0.8)); clip_pop(); }
    }
    if (!paper_boxes()) draw_text_in(title, P.paper == PAPER_BUD ? "Share of the area in the bud (%)" : P.paper == PAPER_NASCENT_BUD ? "Bud size (\xc2\xb5m\xc2\xb2)" : "Cell size, with the bud (\xc2\xb5m\xc2\xb2)", FONT_NORMAL | FONT_BOLD, ink->text, ALIGN_CENTER);
    /* the cells: small and grey; of the box plots only those beyond the whiskers, and all where there are fewer than ten */
    double radius = P.radius * k, near = 7 * k, mx = ui_mouse_x(), my = ui_mouse_y();
    bool over = can && ui_hovered(rect_inset(p, -S(2))) && came >= 1 && !P.drag;
    int hit = -1, N = P.parts;
    Color grey = color_mix(ink->back, ink->paper ? 0xff6b7079 : 0xffa9b0bc, 0.72);
    if (F.boxes) radius = 1.5 * k;
    for (int pass = 0; pass < 2; pass++) for (int i = 0; i < P.d.dot.n; i++) {
        const Dot *c = &P.d.dot.v[i];
        if ((P.selected && c->sel) != pass) continue;
        for (int s = 0; s < N; s += 2) {
            const Spot *q = &c->at[s];
            double a = ink->paper ? q->a1 : q->a0 + (q->a1 - q->a0) * came, x, y;
            if (a <= 0.01) continue;
            bool alone = false;
            if (F.boxes) { const Box *b = &F.box[q->col]; alone = b->n < 10 || q->v < b->lo || q->v > b->hi; if (!alone && !pass) continue; }
            place(c, s, p, came, &x, &y);
            Color col = F.boxes ? gene_color((Measure){ M_RNA, s / 2 }, ink->paper) : grey;
            if (pass) { draw_disc(x, y, MAX(radius, 2 * k) + 1.3 * k, color_alpha(ink->text, a)); draw_disc(x, y, MAX(radius, 2 * k), color_alpha(gene_color((Measure){ M_RNA, s / 2 }, ink->paper), a)); }
            else draw_disc(x, y, radius, color_alpha(col, a * (P.selected ? 0.35 : F.boxes ? 0.8 : 0.9)));
            if (over && q->a1 > 0) { double far_ = hypot(x - mx, y - my); if (far_ <= near) { near = far_; hit = i * N + s; } }
        }
    }
    for (int i = 0; !paper_boxes() && i < F.rows * F.cols; i++) {
        const Panel *q = &F.panel[i];
        if (!q->line) { if (!q->cells) draw_text_in(rect(p.x + (int)((q->r.x - P.laid.x) * z), p.y + (int)((q->r.y + q->r.h / 2 - P.laid.y) * z) - S(9), (int)(q->r.w * z), S(18)), "no cells", FONT_SMALL, ink->dim, ALIGN_CENTER); continue; }
        Rect a = rect(p.x + (int)((q->r.x - P.laid.x) * z + 0.5), p.y + (int)((q->r.y - P.laid.y) * z + 0.5), (int)(q->r.w * z + 0.5), (int)(q->r.h * z + 0.5));
        Color col = gene_color((Measure){ M_RNA, i / F.cols }, ink->paper);
        double tall = F.top / a.h, wide = (F.right - F.left) / a.w;
        clip_push(a);
        for (int x = 0; x < a.w; x++) {                         /* the band, a column of pixels at a time */
            double f = (F.left + (x + 0.5) * wide - q->trend.x0) / (q->trend.x1 - q->trend.x0) * TREND;
            if (f < 0 || f > TREND) continue;
            int s = MIN((int)f, TREND - 1);
            double y = q->trend.y[s] + (q->trend.y[s + 1] - q->trend.y[s]) * (f - s), h = q->trend.half[s] + (q->trend.half[s + 1] - q->trend.half[s]) * (f - s);
            int y0 = a.y + a.h - (int)((y + h) / tall + 0.5), y1 = a.y + a.h - (int)((y - h) / tall + 0.5);
            draw_rect(rect(a.x + x, y0, 1, y1 - y0), color_alpha(col, 0.34 * came));
        }
        for (int s = 0; s < TREND; s++) {
            double step = (q->trend.x1 - q->trend.x0) / TREND, x0 = q->trend.x0 + s * step;
            draw_line(a.x + (x0 - F.left) / wide, a.y + a.h - q->trend.y[s] / tall, a.x + (x0 + step - F.left) / wide, a.y + a.h - q->trend.y[s + 1] / tall, 2.8 * k, came >= 1 ? col : color_mix(ink->back, col, came));
        }
        clip_pop();
    }
    for (int i = 0; i < F.boxes; i++) {
        const Box *b = &F.box[i];
        if (!b->n) continue;
        const Panel *q = &F.panel[b->panel];
        Rect a = rect(p.x + (int)((q->r.x - P.laid.x) * z + 0.5), p.y + (int)((q->r.y - P.laid.y) * z + 0.5), (int)(q->r.w * z + 0.5), (int)(q->r.h * z + 0.5));
        Color col = color_mix(ink->back, gene_color((Measure){ M_RNA, b->panel / F.cols }, ink->paper), came * (P.selected && !ink->paper ? 0.6 : 1));
        double x0 = p.x + b->x0 * p.w, x1 = p.x + b->x1 * p.w, mid = (x0 + x1) / 2, y1 = paper_y(&a, MIN(b->q1, F.top)), y3 = paper_y(&a, MIN(b->q3, F.top)), ym = paper_y(&a, MIN(b->median, F.top)), line = MIN(1.6 * k, (x1 - x0) / 5);
        if (b->q3 > b->q1) draw_rect(rect((int)x0, (int)y3, (int)(x1 - x0), (int)(y1 - y3)), color_alpha(col, 0.10));
        if (b->hi > b->q3) draw_line(mid, y3, mid, paper_y(&a, MIN(b->hi, F.top)), line, col);
        if (b->lo < b->q1) draw_line(mid, y1, mid, paper_y(&a, b->lo), line, col);
        draw_box(x0, y3, x1, y1, line, col);
        draw_line(x0, ym, x1, ym, 1.9 * line, col);
        if (over && hit < 0 && mx >= x0 - 3 * k && mx <= x1 + 3 * k && my >= MIN(y3, paper_y(&a, MIN(b->hi, F.top))) - 4 * k && my <= MAX(y1, paper_y(&a, b->lo)) + 4 * k) { hover = i; draw_round_frame(rect((int)x0 - S(3), (int)y3 - S(3), (int)(x1 - x0) + S(6), (int)(y1 - y3) + S(6)), S(3), S(1), 0xffffffff); }
    }
    for (int i = 0; P.paper == PAPER_TEST && i < F.rows * F.cols; i++) {
        const Panel *q = &F.panel[i];
        Rect a = rect(p.x + (int)((q->r.x - P.laid.x) * z + 0.5), p.y + (int)((q->r.y - P.laid.y) * z + 0.5), (int)(q->r.w * z + 0.5), (int)(q->r.h * z + 0.5));
        double slot = (double)a.w / F.slots, half = MIN(slot * 0.44, S(56));
        for (int s = 0; s < F.slots; s++) {
            if (!F.n[i][s]) continue;
            double y = paper_y(&a, F.sum[i][s][0] / F.n[i][s]), x = a.x + slot * (s + 0.5);
            draw_line(x - half, y, x + half, y, 3 * k, ink->text);
            if (!s || s > 6 || !F.n[i][0]) continue;
            double pv = welch(F.n[i][0], F.sum[i][0], F.n[i][s], F.sum[i][s]), top = paper_y(&a, 100 + 13 * s - 5), from = a.x + slot / 2;
            if (pv < 0) continue;
            Color c = color_mix(ink->back, ink->dim, 0.8);
            draw_line(from, top, x, top, 1.1 * k, c); draw_line(from, top, from, top + 3 * k, 1.1 * k, c); draw_line(x, top, x, top + 3 * k, 1.1 * k, c);
            const char *sign = pv < 0.001 ? "***" : pv < 0.01 ? "**" : pv < 0.05 ? "*" : "NS";
            Rect word = rect((int)((from + x) / 2) - S(12), (int)top - S(7), S(24), S(14));
            draw_rect(word, ink->back);
            draw_text_in(rect(word.x, word.y + (*sign == '*' ? S(2) : 0), word.w, word.h), sign, FONT_SMALL, ink->text, ALIGN_CENTER);
            Rect wide = rect((int)from, (int)top - S(7), (int)(x - from), S(14));
            if (can && ui_hovered(wide)) {
                paper_slot(u, sizeof u, 0); paper_slot(v, sizeof v, s);
                snprintf(t, sizeof t, "%s: mean %.1f %% of %d cells\n%s: mean %.1f %% of %d cells\nWelch's t test: p = %.2g", u, F.sum[i][0][0] / F.n[i][0], F.n[i][0], v, F.sum[i][s][0] / F.n[i][s], F.n[i][s], pv);
                ui_tooltip_now(t);
            }
        }
    }
    if (ink->paper) return;
    if (hover >= 0 && !P.drag) {
        const Box *b = &F.box[hover];
        char lo[32], mid[32], hi[32];
        bool share = F.top == 100 && P.paper != PAPER_COUNT;
        number(lo, sizeof lo, b->q1, share); number(mid, sizeof mid, b->median, share); number(hi, sizeof hi, b->q3, share);
        paper_facet(u, sizeof u, b->panel % F.cols); paper_slot(v, sizeof v, b->slot);
        snprintf(t, sizeof t, "%s, %s, %s: %d cells\nmedian %s, middle half %s to %s\nClick to select them", P.d.gene[b->panel / F.cols], u, v, b->n, mid, lo, hi);
        ui_tooltip_now(t);
        ui_cursor(CUR_HAND);
        if (ui_mouse_pressed(0)) {
            bool add = ui_mods() & MOD_SHIFT;
            for (int i = 0; i < P.d.dot.n; i++) { Dot *c = &P.d.dot.v[i]; const Spot *q = &c->at[b->panel / F.cols * 2]; c->sel = (q->a1 > 0 && q->col == hover) || (add && c->sel); }
            selection_changed();
        }
        return;
    }
    touch_dots(p, can, over, hit, MAX(radius, 2 * k));
}
static void draw_plot(Rect r, const Ink *ink, bool can) {
    if (P.paper) { draw_paper(r, ink, can); return; }
    draw_rect(r, ink->back);
    Rect in = rect(r.x + S(28), r.y + S(20), r.w - S(56), r.h - S(32));
    char t[200], u[100];
    if (!ink->paper) { int lanes = lane_count(in.w - S(44)); if (lanes != P.lanes) { P.lanes = lanes; P.relay = true; } }
    if (P.lanes > 1) snprintf(t, sizeof t, P.up.kind == M_DENSITY ? genes_shown() ? "Each RNA per \xc2\xb5m\xc2\xb2, mother and bud" : "%s RNAs per \xc2\xb5m\xc2\xb2, mother and bud" : genes_shown() ? "Each RNA, mother and bud" : "%s RNAs, mother and bud", P.d.gene[P.up.gene]); else measure_name(t, sizeof t, (Measure){ P.up.kind, genes_shown() ? -1 : P.up.gene });
    Rect head = cut_top(&in, S(26));
    draw_text_in(head, t, FONT_BIG | FONT_BOLD, ink->text, ALIGN_LEFT);
    if (P.up.kind != M_PHASE) {
        draw_text_in(rect(in.x, in.y - S(2), in.w, S(18)), !columns() ? "Each dot is a cell" : P.lanes > 1 ? "Thin lines: one cell each, from mother to bud. Thick line: medians" : "Each dot is a cell. Bar: median", FONT_SMALL, ink->dim, ALIGN_LEFT);
        cut_top(&in, S(12));
    }
    /* the colours, where they are not already named below the columns */
    bool named = columns() && (P.up.kind == M_PHASE || P.colour == P.split || P.hues > 1);
    cut_left(&head, text_width(t, FONT_BIG | FONT_BOLD) + S(20));
    for (int i = cat_count(P.colour) - 1; P.colour != CAT_NONE && !named && i >= 0; i--) {
        const char *n = cat_value(P.colour, i);
        int w = text_width(n, FONT_SMALL) + S(26);
        if (w > head.w) break;
        Rect q = cut_right(&head, w);
        bool none = P.colour == CAT_PHASE && i == PHASES - 1;
        if (none) draw_ring(q.x + S(12), q.y + q.h / 2.0, 3.2 * ui_scale, 1.7 * ui_scale, phase_color(0, ink->paper));
        else draw_disc(q.x + S(12), q.y + q.h / 2.0, 4 * ui_scale, cat_color(P.colour, i, ink->paper));
        draw_text_in(rect(q.x + S(20), q.y, q.w - S(20), q.h), n, FONT_SMALL, ink->dim, ALIGN_LEFT);
    }
    cut_top(&in, S(14));
    /* below a plot with phases: why some cells have none. Also in the saved figure */
    char why[900];
    if ((P.up.kind == M_PHASE || P.colour == CAT_PHASE || (columns() && P.split == CAT_PHASE)) && P.col && why_text(why, sizeof why, -1, "; ")) {
        Rect foot = in;
        int h = MIN(draw_text_wrap(foot, why, FONT_SMALL, ink->dim, false), 3 * line_height(FONT_SMALL));
        foot = cut_bottom(&in, h);
        draw_text_wrap(foot, why, FONT_SMALL, ink->dim, true);
        cut_bottom(&in, S(8));
    }
    Rect names = cut_bottom(&in, columns() ? S(46) + (P.hues > 1 ? S(16) : 0) + (P.lanes > 1 ? S(16) : 0) : S(48));
    cut_left(&in, S(44)); cut_left(&names, S(44));
    Rect p = in;
    if (p.w < S(60) || p.h < S(60)) return;
    if (!ink->paper) {
        bool size = p.x != P.laid.x || p.y != P.laid.y || p.w != P.laid.w || p.h != P.laid.h;
        if (P.relay || size) { bool glide = P.relay && P.laid.w; P.relay = false; lay_out(p, glide); }
        P.plot = r;
    }
    double top = P.top, step = is_share(P.up) ? 20 : nice_step(top, least_step(P.up));
    for (double v = 0; v <= top + 1e-9; v += step) {
        int y = p.y + p.h - (int)(v / top * p.h + 0.5);
        draw_rect(rect(p.x, y, p.w, MAX(S(1), 1)), v ? ink->grid : color_mix(ink->grid, ink->dim, 0.5));
        snprintf(t, sizeof t, "%g", v);
        draw_text_in(rect(p.x - S(76), y - S(10), S(66), S(20)), t, FONT_NORMAL, ink->dim, ALIGN_RIGHT);
    }
    if (P.up.kind == M_PHASE) draw_phases(p, ink, can); else draw_dots(p, ink, can);
    if (!columns()) {
        step = is_share(P.along) ? 20 : nice_step(P.right, least_step(P.along));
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
        for (int z = 0; z < P.hues * P.lanes; z++) {
            const Column *c = &P.col[k * P.hues * P.lanes + z];
            if (P.lanes == 1 || !(z & 1)) cells = P.colour == CAT_GENE && P.hues > 1 ? MAX(cells, c->cells) : cells + c->cells;      /* for every RNA the same cells: counted once */
            if (P.lanes == 1) continue;
            Rect q = rect(p.x + (int)(c->x0 * p.w) - S(3), n.y, (int)((c->x1 - c->x0) * p.w) + S(6), S(16));
            if ((c->x1 - c->x0) * p.w >= S(60)) draw_text_in(q, z & 1 ? "bud" : "mother", FONT_SMALL, ink->dim, ALIGN_CENTER);
        }
        if (P.lanes > 1) cut_top(&n, S(16));
        for (int h = 0; h < P.hues; h++) {
            const Column *c = &P.col[(k * P.hues + h) * P.lanes], *end = c + P.lanes - 1;
            if (P.hues < 2) continue;
            Rect q = rect(p.x + (int)(c->x0 * p.w), n.y, (int)((end->x1 - c->x0) * p.w), S(16));
            const char *name = cat_value(P.colour, h);
            int w = MIN(text_width(name, FONT_SMALL), q.w - S(10));
            if (w < S(6)) { draw_disc(q.x + q.w / 2.0, q.y + q.h / 2.0, 3.4 * ui_scale, cat_color(P.colour, h, ink->paper)); continue; }
            int x = q.x + (q.w - w - S(10)) / 2;
            draw_disc(x + S(3), q.y + q.h / 2.0, 3.4 * ui_scale, cat_color(P.colour, h, ink->paper));
            draw_text_in(rect(x + S(10), q.y, w + S(2), q.h), name, FONT_SMALL, ink->dim, ALIGN_LEFT);
        }
        if (P.hues > 1) cut_top(&n, S(18));
        draw_text_in(cut_top(&n, S(19)), cat_value(P.split, k), FONT_NORMAL | FONT_BOLD, ink->text, ALIGN_CENTER);
        snprintf(t, sizeof t, P.lanes > 1 || P.up.kind == M_BUD || P.up.kind == M_SHARE || P.up.kind == M_BUD_AREA || P.up.kind == M_RATIO ? "%d cells with a bud" : "%d cells", cells);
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
    Ink ink = { 0xff0f1115, 0xfff4f6fa, T.text_dim, 0xff1e2229, false };
    clip_push(r);
    draw_plot(r, &ink, true);
    clip_pop();
    if (P.selected && ui_key(KEY_ESCAPE, 0)) select_none();
}

/* ================================================================================== on the left */
static bool is_same(Measure a, Measure b) { return a.kind == b.kind && (a.gene == b.gene || a.kind >= M_AREA); }
static int measures(Measure *m, bool up) {
    int n = 0;
    for (int kind = M_RNA; up && P.d.genes > 1 && kind < M_AREA; kind++) m[n++] = (Measure){ kind, -1 };
    for (int kind = M_RNA; kind < M_AREA; kind++) for (int g = 0; g < P.d.genes; g++) m[n++] = (Measure){ kind, g };
    for (int kind = M_AREA; kind < M_PHASE; kind++) m[n++] = (Measure){ kind, 0 };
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
    enum { MOST = 4 * GENES + 8 };
    static char up_name[MOST][100], along_name[MOST][100];       /* the open list keeps pointing at them */
    static const char *up_item[MOST], *along_item[MOST + VARS + 3], *colour_item[VARS + 3];
    Measure m[MOST];
    int n = measures(m, true), at = 0, now_at;
    for (int i = 0; i < n; i++) { measure_name(up_name[i], sizeof up_name[i], m[i]); up_item[i] = up_name[i]; if (is_same(m[i], (Measure){ P.up.kind, genes_shown() ? -1 : P.up.gene })) at = i; }
    if (ui_combo(field(col, "Up"), "up", up_item, n, &at, 0)) {
        bool all = m[at].gene < 0;
        P.up = (Measure){ m[at].kind, all ? P.up.gene : m[at].gene };
        if (all && !genes_shown()) { P.numbers = false; P.split = CAT_GENE; }      /* the RNAs along, the conditions beside each other in colour */
        if (!all && P.split == CAT_GENE) P.split = P.colour >= 0 && P.colour < P.d.vars ? P.colour : 0;
        if (!all && P.colour == CAT_GENE) { P.colour = CAT_NONE; P.own_colour = false; }
        changed();
    }
    /* along: what splits the cells first, then the numbers */
    int cat[VARS + 3], cats = 0;
    bool every = P.d.genes > 1 && P.up.kind < M_AREA;
    for (int i = 0; i < P.d.vars; i++) cat[cats++] = i;
    cat[cats++] = CAT_PHASE; cat[cats++] = CAT_IMAGE;
    if (P.up.kind == M_PHASE) cat[cats - 2] = CAT_IMAGE, cats--;
    if (every) cat[cats++] = CAT_GENE;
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
    int c = 0, colour[VARS + 3];
    colour[c] = CAT_NONE; colour_item[c++] = "none";
    for (int i = 0; i < P.d.vars; i++) { colour[c] = i; colour_item[c++] = P.d.var[i].name; }
    colour[c] = CAT_PHASE; colour_item[c++] = "cell cycle phase";
    if (every && !P.numbers) { colour[c] = CAT_GENE; colour_item[c++] = "RNA"; }
    at = 0;
    for (int i = 0; i < c; i++) if (colour[i] == P.colour) at = i;
    if (ui_combo(field(col, "Colour"), "colour", colour_item, c, &at, P.up.kind == M_PHASE ? UI_DISABLED : 0)) { P.colour = colour[at]; P.own_colour = true; changed(); }
    if (can_pair()) {
        Rect row = cut_top(col, ROW);
        cut_top(col, GAP);
        cut_left(&row, S(58));
        if (ui_check(row, P.pairs && P.narrow ? "link (too many columns)" : "link mothers and buds", &P.pairs, 0)) changed();
        ui_tooltip(row, P.pairs && P.narrow ? "Too many columns to show it here: choose fewer along or in colour" : "Only the cells with a bud: the RNAs in the mother\nand those in its bud, with a line between them");
    }
}
static void paper_axes(Rect *col) {
    static const char *item[VARS + 1];
    int n = 0, at = facet_now();
    for (; n < P.d.vars; n++) item[n] = P.d.var[n].name;
    item[n] = "all together";
    if (at == CAT_NONE) at = n;
    if (ui_combo(field(col, P.paper == PAPER_TEST ? "Groups" : "Columns"), "facet", item, n + 1, &at, 0)) { P.facet = at == n ? CAT_NONE : at; changed(); }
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
            if (first && P.split != P.var && P.colour != P.var) { if (columns() && P.split != CAT_GENE) P.split = P.var; else P.colour = P.var; }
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
    static const char *figure[PAPERS];
    for (int i = 0; i < PAPERS; i++) figure[i] = PAPER[i].item;
    Rect which = field(&col, "Figure");
    if (ui_combo(which, "figure", figure, PAPERS, &P.paper, 0)) { P.drag = false; changed(); }
    ui_tooltip(which, "The figures of the buddy paper (Jnied et al. 2026) with your cells,\nor a plot of your own choice");
    if (P.paper) paper_axes(&col); else axes(&col);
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
    buf_str(&b, d->vars ? ",folder,image,cell,phase,budded,area_um2,bud_area_um2" : "folder,image,cell,phase,budded,area_um2,bud_area_um2");
    for (int g = 0; g < d->genes; g++) for (int k = 0; k < 5; k++) {
        static const char *const what[] = { "%s", "%s_bud", "%s_mother", "%s_nascent", "%s_nascent_bud" };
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
        buf_str(&b, ",");
        if (c->bud_area >= 0) buf_fmt(&b, "%g", c->bud_area);
        for (int g = 0; g < d->genes; g++) {
            if (c->total[g] < 0) buf_str(&b, ",,,");
            else buf_fmt(&b, ",%g,%g,%g", c->total[g], c->bud[g], c->total[g] - c->bud[g]);
            if (c->nascent[g] < 0) buf_str(&b, ",,");
            else buf_fmt(&b, ",%g,%g", c->nascent[g], c->nascent_bud[g]);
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
    buf_str(&b, "image, cell, phase, budded, area_um2, bud_area_um2, selected");
    for (int g = 0; g < P.d.genes; g++) buf_fmt(&b, ", %s", P.d.gene[g]);
    if (P.d.genes) buf_fmt(&b, " (and %s_bud, %s_mother, %s_nascent)", P.d.gene[0], P.d.gene[0], P.d.gene[0]);
    return b.v;
}
static void python_column(char *out, size_t cap, Measure m) {
    if (m.kind == M_AREA || m.kind == M_RATIO) snprintf(out, cap, "area_um2");
    else if (m.kind == M_BUD_AREA) snprintf(out, cap, "bud_area_um2");
    else snprintf(out, cap, m.kind == M_RNA || m.kind == M_DENSITY ? "%s" : "%s_bud", m.gene < P.d.genes ? P.d.gene[m.gene] : "");
}
#define MEDIAN "sns.pointplot(%s, x=\"%s\", y=\"%s\", estimator=\"median\", errorbar=None, linestyle=\"none\", marker=\"_\", markersize=50, markeredgewidth=2.5, color=\"0.1\")\n"
/* a figure of the paper with seaborn; its smooth line (a GAM) is not in seaborn, a cubic one stands in for it */
static void paper_code(Buf *b) {
    int cat = facet_now(), rep = replicates();
    char col[80] = "", by[80] = "", name[80];
    if (cat != CAT_NONE) column_name(col, sizeof col, cat_name(cat));
    column_name(by, sizeof by, cat_name(rep));
    bool nascent = P.paper == PAPER_NASCENT || P.paper == PAPER_NASCENT_BUD, share = !nascent && P.paper != PAPER_COUNT && P.paper != PAPER_SIZE;
    buf_str(b, "colours = {");
    for (int g = 0; g < P.d.genes; g++) buf_fmt(b, "%s\"%s\": \"#%06x\"", g ? ", " : "", P.d.gene[g], (unsigned)(gene_color((Measure){ M_RNA, g }, true) & 0xffffff));
    buf_str(b, "}\n# a row for every RNA of every cell\nrnas = cells.melt([");
    bool twice = str_eq(by, col);
    for (int k = 0; k < 2; k++) if (k ? !twice : *col) buf_fmt(b, "\"%s\", ", k ? by : col);
    buf_str(b, "\"phase\", \"budded\", \"area_um2\", \"bud_area_um2\"], list(colours), \"RNA\", \"RNAs\")\n");
    if (share) buf_str(b, "rnas[\"share\"] = 100 * cells.melt(value_vars=[rna + \"_bud\" for rna in colours]).value / rnas.RNAs\n");
    if (P.paper == PAPER_NASCENT) buf_str(b, "rnas[\"nascent\"] = cells.melt(value_vars=[rna + \"_nascent\" for rna in colours]).value - cells.melt(value_vars=[rna + \"_nascent_bud\" for rna in colours]).value\n");
    if (P.paper == PAPER_NASCENT_BUD) buf_str(b, "rnas[\"nascent\"] = cells.melt(value_vars=[rna + \"_nascent_bud\" for rna in colours]).value\n");
    if (P.paper == PAPER_BUD) buf_str(b, "rnas[\"bud_area\"] = 100 * rnas.bud_area_um2 / rnas.area_um2\nrnas = rnas[rnas.budded & (rnas.bud_area <= 53) & (rnas.RNAs > 0)]\n");
    if (P.paper == PAPER_REPLICATES || P.paper == PAPER_NASCENT_BUD) buf_str(b, "rnas = rnas[rnas.budded]\n");
    if (P.paper == PAPER_SIZE || P.paper == PAPER_NASCENT) buf_str(b, "rnas = rnas[rnas.area_um2 > 4]\n");
    const char *y = nascent ? "nascent" : share ? "share" : "RNAs", *x = P.paper == PAPER_REPLICATES ? by : P.paper == PAPER_BUD ? "bud_area" : P.paper == PAPER_NASCENT_BUD ? "bud_area_um2" : P.paper == PAPER_TEST ? *col ? col : "RNA" : paper_boxes() ? "phase" : "area_um2";
    snprintf(name, sizeof name, *col ? ", col=\"%s\"" : "", col);
    if (P.paper == PAPER_TEST) buf_fmt(b, "rnas = rnas[rnas.phase.isin([\"S\", \"G2\", \"M\"])]\nrnas[\"phase\"] = rnas.phase.cat.remove_unused_categories()\ng = sns.catplot(rnas, kind=\"box\", x=\"%s\", y=\"share\", hue=\"RNA\", palette=colours, row=\"RNA\", col=\"phase\",\n", x);
    else if (paper_boxes()) buf_fmt(b, "g = sns.catplot(rnas, kind=\"box\", x=\"%s\", y=\"%s\", hue=\"RNA\", palette=colours, row=\"RNA\"%s,\n", x, y, name);
    else buf_fmt(b, "g = sns.lmplot(rnas, x=\"%s\", y=\"%s\", hue=\"RNA\", palette=colours, row=\"RNA\"%s, order=3, n_boot=100,\n", x, y, name);
    buf_str(b, paper_boxes() ? "                fill=False, linewidth=1.2, fliersize=2, legend=False, margin_titles=True)\n" : "               scatter_kws=dict(s=3, color=\"0.5\"), legend=False, facet_kws=dict(margin_titles=True))\n");
    if (P.paper == PAPER_BUD) buf_str(b, "for ax in g.axes.flat: ax.plot([0, 53], [0, 53], color=\"0.8\", zorder=0)\n");
    buf_fmt(b, "g.set_titles(row_template=\"{row_name}\", col_template=\"{col_name}\")\ng.set_axis_labels(\"\", \"%s\")\n", share ? "RNAs in the bud (%)" : nascent ? "nascent RNAs" : "RNAs per cell");
    if (!paper_boxes()) buf_fmt(b, "g.figure.supxlabel(\"%s\", fontsize=12)\n", P.paper == PAPER_BUD ? "share of the area in the bud (%)" : P.paper == PAPER_NASCENT_BUD ? "bud size (um2)" : "cell size (um2)");
    if (share) buf_str(b, "g.set(ylim=(0, 100))\n"); else buf_fmt(b, "g.set(ylim=(0, rnas.%s.quantile(0.995)))\n", y);
    buf_str(b, "g.figure.set_size_inches(plt.rcParams[\"figure.figsize\"])");
}
/* what is calculated from the columns of the table; false: nothing, the column is there */
static bool python_new(Buf *b, const char *data, const char *to, Measure m) {
    const char *g = m.gene < P.d.genes ? P.d.gene[m.gene] : "";
    if (m.kind == M_SHARE) buf_fmt(b, "%s[\"%s\"] = 100 * %s[\"%s_bud\"] / %s[\"%s\"]\n", data, to, data, g, data, g);
    else if (m.kind == M_DENSITY) buf_fmt(b, "%s[\"%s\"] = %s[\"%s\"] / %s.area_um2\n", data, to, data, g, data);
    else if (m.kind == M_RATIO) buf_fmt(b, "%s[\"%s\"] = 100 * %s.bud_area_um2 / %s.area_um2\n", data, to, data, data);
    else return false;
    return true;
}
static bool of_budded(Measure m) { return m.kind == M_BUD || m.kind == M_SHARE || m.kind == M_BUD_AREA || m.kind == M_RATIO; }
char *plots_code(void) {
    Buf b = {0};
    if (P.paper) { paper_code(&b); return b.v; }
    char up[100], along[100], hue[140] = "", name[80], title[120];
    const char *data = "cells";
    python_column(up, sizeof up, P.up);
    if (columns()) column_name(along, sizeof along, P.split == CAT_PHASE ? "phase" : cat_name(P.split)); else python_column(along, sizeof along, P.along);
    column_name(name, sizeof name, P.colour == CAT_PHASE ? "phase" : cat_name(P.colour));
    if (P.up.kind == M_PHASE) {
        buf_fmt(&b, "sns.histplot(cells, x=\"%s\", hue=\"phase\", palette=phases, multiple=\"fill\", shrink=0.7)\nplt.ylabel(\"share of the cells\")\nsns.despine()", along);
        return b.v;
    }
    if (genes_shown()) {                                        /* a row for every RNA of every cell */
        const char *tail = P.up.kind == M_BUD ? "_bud" : "", *other = P.split == CAT_GENE ? P.colour == CAT_GENE || P.colour == CAT_NONE ? "" : name : along;
        bool two = *other && P.colour != P.split && P.colour != CAT_NONE && P.colour != CAT_PHASE;
        const char *by = P.colour == CAT_PHASE ? "phase" : two ? P.colour == CAT_GENE ? "RNA" : name : P.split == CAT_GENE ? "RNA" : along;
        if (P.up.kind == M_DENSITY) { buf_str(&b, "per_um2 = cells.copy()\n"); data = "per_um2"; }
        else if (P.up.kind != M_RNA) { buf_str(&b, "budded = cells[cells.budded].copy()\n"); data = "budded"; }
        if (P.up.kind == M_SHARE || P.up.kind == M_DENSITY) {
            buf_str(&b, "for rna in [");
            for (int g = 0; g < P.d.genes; g++) buf_fmt(&b, "%s\"%s\"", g ? ", " : "", P.d.gene[g]);
            buf_str(&b, P.up.kind == M_DENSITY ? "]:\n    per_um2[rna] = per_um2[rna] / per_um2.area_um2\n" : "]:\n    budded[rna] = 100 * budded[rna + \"_bud\"] / budded[rna]\n");
        }
        buf_str(&b, "colours = {");
        for (int g = 0; g < P.d.genes; g++) buf_fmt(&b, "%s\"%s%s\": \"#%06x\"", g ? ", " : "", P.d.gene[g], tail, (unsigned)(gene_color((Measure){ M_RNA, g }, true) & 0xffffff));
        buf_fmt(&b, "}\nrnas = %s.melt([%s%s%s], list(colours), \"RNA\", \"RNAs\")\n", data, *other ? "\"" : "", other, *other ? "\"" : "");
        char how[400];
        snprintf(how, sizeof how, "rnas, x=\"%s\", y=\"RNAs\", hue=\"%s\"%s", P.split == CAT_GENE ? "RNA" : along, by, str_eq(by, "RNA") ? ", palette=colours" : str_eq(by, "phase") ? ", palette=phases" : "");
        if (two) buf_fmt(&b, "sns.boxplot(%s, fill=False, fliersize=0, legend=False)\n", how);
        else buf_fmt(&b, MEDIAN, "rnas", P.split == CAT_GENE ? "RNA" : along, "RNAs");
        buf_fmt(&b, "sns.stripplot(%s, size=4, alpha=0.6%s)\n", how, two ? ", dodge=True" : str_eq(by, "phase") ? "" : ", legend=False");
        buf_fmt(&b, "plt.xlabel(\"\")\nplt.ylabel(\"%s\")\nsns.despine()", P.up.kind == M_RNA ? "RNAs per cell" : P.up.kind == M_BUD ? "RNAs in the bud" : P.up.kind == M_DENSITY ? "RNAs per um2" : "share in the bud (%)");
        return b.v;
    }
    bool narrow = P.narrow, pairs = lane_count(COLUMNS * S(40)) > 1;      /* the plot itself is not drawn while the console is open */
    P.narrow = narrow;
    if (of_budded(P.up) || (!columns() && of_budded(P.along))) { buf_str(&b, "budded = cells[cells.budded].copy()\n"); data = "budded"; }
    else if (!pairs && (P.up.kind == M_DENSITY || (!columns() && P.along.kind == M_DENSITY))) { buf_str(&b, "per_um2 = cells.copy()\n"); data = "per_um2"; }
    if (!pairs && python_new(&b, data, "up", P.up)) snprintf(up, sizeof up, "up");
    if (!columns() && python_new(&b, data, "along", P.along)) snprintf(along, sizeof along, "along");
    bool phases = columns() && P.colour == CAT_PHASE && P.split != CAT_PHASE, apart = columns() && P.colour != CAT_NONE && P.colour != P.split && !phases;
    if (P.colour != CAT_NONE) snprintf(hue, sizeof hue, ", hue=\"%s\"%s", name, P.colour == CAT_PHASE ? ", palette=phases" : "");
    if (pairs) {
        const char *g = P.d.gene[P.up.gene];
        buf_fmt(&b, "# every cell with a bud: a line from the mother to its bud\npairs = cells[cells.budded].melt([\"%s\"%s%s%s, \"area_um2\", \"bud_area_um2\"], [\"%s_mother\", \"%s_bud\"], \"part\", \"RNAs\", ignore_index=False)\n",
                along, apart || phases ? ", \"" : "", apart || phases ? name : "", apart || phases ? "\"" : "", g, g);
        buf_fmt(&b, "pairs = pairs.reset_index(names=\"cell\").sort_values(\"%s\", kind=\"stable\")\n", along);
        if (P.up.kind == M_DENSITY) buf_fmt(&b, "pairs[\"RNAs\"] /= pairs.bud_area_um2.where(pairs.part == \"%s_bud\", pairs.area_um2 - pairs.bud_area_um2)\n", g);
        buf_fmt(&b, "pairs[\"x\"] = pairs.part.str.split(\"_\").str[-1] + \"\\n\" + pairs[\"%s\"].astype(str)\n", along);
        bool coloured = apart || phases;
        buf_fmt(&b, "sns.lineplot(pairs, x=\"x\", y=\"RNAs\"%s, units=\"cell\", estimator=None, marker=\"o\", lw=0.8, alpha=0.5)\n", coloured ? hue : ", color=\"0.7\"");
        if (!coloured) buf_fmt(&b, "sns.lineplot(pairs, x=\"x\", y=\"RNAs\", hue=\"%s\", estimator=\"median\", errorbar=None, marker=\"o\", ms=9, lw=3, legend=False)\n", along);
        buf_fmt(&b, "plt.xlabel(\"\")\nplt.ylabel(\"%s RNAs%s\")\nsns.despine()", g, P.up.kind == M_DENSITY ? " per um2" : "");
        return b.v;
    }
    if (columns()) {
        const char *quiet = apart || phases ? "" : ", legend=False";
        if (apart) buf_fmt(&b, "sns.boxplot(%s, x=\"%s\", y=\"%s\"%s, fill=False, fliersize=0, legend=False)\n", data, along, up, hue);
        else buf_fmt(&b, MEDIAN, data, along, up);
        buf_fmt(&b, "sns.%s(%s, x=\"%s\", y=\"%s\"%s%s, size=5, alpha=0.8%s)\n", P.d.dot.n < 600 ? "swarmplot" : "stripplot", data, along, up, hue, apart ? ", dodge=True" : "", P.colour == CAT_NONE ? "" : quiet);
    } else buf_fmt(&b, "sns.scatterplot(%s, x=\"%s\", y=\"%s\"%s, s=45, alpha=0.75)\n", data, along, up, hue);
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
    b = cut_right(&r, S(130));
    if (ui_button(b, "Python console", console_open() ? UI_ON : 0)) console_toggle();
    ui_tooltip(b, "Write your own plot of these cells with seaborn (key P)");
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
    Rect clear = cut_right(&in, S(54));
    if (ui_button(clear, "Clear", UI_FLAT) || (!A.viewer->area_wanted && !A.viewer->area_drag && ui_key(KEY_ESCAPE, 0))) { select_none(); cells_choose(A.viewer, 0, false); return; }
    ui_tooltip(clear, "Let the cells go (Escape, or a click beside them)");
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
/* a click in the image beside the selected cells: they are let go. On one of them: that one comes into the light, all stay selected */
static void clicked(Viewer *v, i32 label) {
    (void)v;
    if (!P.selected) return;
    int at = open_image();
    for (int i = 0; label && i < P.d.dot.n; i++) if (P.d.dot.v[i].sel && P.d.dot.v[i].image == at && P.d.dot.v[i].label == label) return;
    select_none();
}
void plots_flip(void) { P.wanted = true; ui_refresh(); }
void plots_before_frame(void) {
    static char folder[2048];
    static long emptied = -1;
    if (!viewer_picked) { viewer_picked = pick; viewer_clicked = clicked; }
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
