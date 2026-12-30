/* engine_files.c - the parts of engine.h that only need files and masks: the config file (buddy/config.py), the list of
   images and what a step would do with them (buddy/experiment.py, which_images.py), reading one microscope image, and the
   bud masks made by hand (buddy/buds/bud_tools.py). These are real; the computations are in engine_stub.c.

   Many small JSON values are made here and not freed one by one: these functions run a few times per click, and
   inside a TRY block of the caller a failure frees everything anyway. */
#include <stdio.h>
#include <stdlib.h>
#include "engine_internal.h"
#include "reading.h"
#include "imgproc.h"
#include "vsi.h"
#include "spots.h"

/* config_files/config_example.json, as buddy.config.example_config() writes it */
static const char EXAMPLE_CONFIG[] =
    "{\n"
    "  \"_about\": \"buddy config: one block per step, every setting at its default (explained in TUTORIAL.md, section 5)\",\n"
    "  \"_values\": \"true / false switch a setting on or off; null = not set, buddy decides (threshold null = automatic, dic_rotation null = measured per image, ash_channel null in cell_cycle = the ash_channel of bud_classification)\",\n"
    "  \"inputdir\": \"../../test yourself/small example set/YET572 BR4\",\n"
    "  \"outputdir\": \"../../test yourself/small example set/YET572 BR4/output\",\n"
    "  \"if_already_processed\": \"ask\",\n"
    "\n"
    "  \"channels\": {\n"
    "    \"_about\": \"step 1 (read): filter = channel name in the microscope file, threshold null = automatic, tiff_channel for TIFF stacks\",\n"
    "    \"ASH1CLB2\": {\"filter\": \"CY5\", \"mrna\": \"ASH1CLB2\", \"threshold\": 50, \"colormap\": \"magenta\", \"tiff_channel\": null},\n"
    "    \"SRL1\": {\"filter\": \"CY3.5 NAR\", \"mrna\": \"SRL1\", \"threshold\": 50, \"colormap\": \"gold\", \"tiff_channel\": null},\n"
    "    \"SUN4\": {\"filter\": \"CY3\", \"mrna\": \"SUN4\", \"threshold\": 50, \"colormap\": \"lime\", \"tiff_channel\": null},\n"
    "    \"DAPI\": {\"filter\": \"DAPI\", \"mrna\": \"DAPI\", \"threshold\": null, \"colormap\": \"blue\", \"tiff_channel\": null}\n"
    "  },\n"
    "\n"
    "  \"spots\": {\n"
    "    \"_about\": \"step 3 (spots): scale and spot_radius (z, y, x) in nm, sigma (z, y, x) in px - required; patch_size for the in-focus planes; decomposition of dense regions (Big-FISH alpha, beta, gamma), the same for every channel\",\n"
    "    \"scale\": [200, 65, 65],\n"
    "    \"spot_radius\": [880, 120, 120],\n"
    "    \"sigma\": [0.75, 2.3, 2.3],\n"
    "    \"patch_size\": [200, 200],\n"
    "    \"decomposition\": {\"alpha\": 0.5, \"beta\": 2, \"gamma\": 1}\n"
    "  },\n"
    "\n"
    "  \"segmentation\": {\n"
    "    \"_about\": \"step 2 (segment): Omnipose and the mask clean-up. use_preset true = the organism's Omnipose settings (cells / nuclei show them); to tune, set use_preset false and edit cells / nuclei\",\n"
    "    \"organism\": \"S.cerevisiae\",\n"
    "    \"cell_model\": \"cyto2_omni\",\n"
    "    \"nucleus_model\": \"nuclei\",\n"
    "    \"tile\": false,\n"
    "    \"min_size\": 10,\n"
    "    \"nuclei_min_size\": 10,\n"
    "    \"use_preset\": true,\n"
    "    \"cells\": {\"diameter\": 50, \"mask_threshold\": -3, \"flow_threshold\": 1},\n"
    "    \"nuclei\": {\"diameter\": 0, \"mask_threshold\": 0, \"flow_threshold\": 0},\n"
    "    \"min_cell_area\": 20,\n"
    "    \"expand_px\": 0,\n"
    "    \"remove_edge_cells\": false\n"
    "  },\n"
    "\n"
    "  \"bud_classification\": {\n"
    "    \"_about\": \"step 3, bud model: DIC_DAPI_only (any strain) or with_ASH1CLB2 (not for she2/she3); enabled: false = annotate buds by hand\",\n"
    "    \"enabled\": true,\n"
    "    \"model\": \"DIC_DAPI_only\",\n"
    "    \"ash_channel\": \"ASH1CLB2\",\n"
    "    \"overwrite_manual_corrections\": false,\n"
    "    \"weights_dir\": null,\n"
    "    \"snap\": true,\n"
    "    \"dic_rotation\": null\n"
    "  },\n"
    "\n"
    "  \"cell_cycle\": {\n"
    "    \"_about\": \"cell-cycle phase per cell: G1 (unbudded, <= g1_max_ash ASH1/CLB2), S / G2 / M by bud area (um2)\",\n"
    "    \"enabled\": true,\n"
    "    \"ash_channel\": null,\n"
    "    \"g1_max_ash\": 5,\n"
    "    \"s_g2_bud_um2\": 2.0,\n"
    "    \"max_bud_um2\": 15.0,\n"
    "    \"min_length_um\": 2.0,\n"
    "    \"max_length_um\": 20.0\n"
    "  },\n"
    "\n"
    "  \"hardware\": {\n"
    "    \"_about\": \"use_gpu: Omnipose + bud model; gpu_spot_detection: the filters of the spot steps; without a GPU all runs on the CPU\",\n"
    "    \"use_gpu\": true,\n"
    "    \"gpu_spot_detection\": true\n"
    "  },\n"
    "\n"
    "  \"tiff_input\": {\n"
    "    \"_about\": \"step 1, TIFF stacks only: the DIC channel inside the stack and the axis order when the file does not say\",\n"
    "    \"dic_channel\": \"DIC\",\n"
    "    \"tiff_axes\": null\n"
    "  },\n"
    "\n"
    "  \"experiments\": [\n"
    "    {\"strain\": \"YET918\", \"condition\": \"ΔSUN4\"},\n"
    "    {\"strain\": \"YET563\", \"condition\": \"ΔSHE2\"},\n"
    "    {\"strain\": \"YET572\", \"condition\": \"ΔSHE3\"},\n"
    "    {\"strain\": \"YET915\", \"condition\": \"WT\"},\n"
    "    {\"strain\": \"YET916\", \"condition\": \"ΔSSD1\"},\n"
    "    {\"strain\": \"YET919\", \"condition\": \"ΔMPT5\"},\n"
    "    {\"strain\": \"YET921\", \"condition\": \"ΔSEC72\"}\n"
    "  ]\n"
    "}\n";

/* ---- small helpers ---- */
static bool is_comment(const char *key) { return key[0] == '_'; }
static void strs_free(StrList *l) { for (int i = 0; i < l->n; i++) mem_free(l->v[i]); mem_free(l->v); l->v = NULL; l->n = l->cap = 0; }
static Json *parse(const char *text) { return json_parse(text, "built-in settings"); }

static const char PARAMETER_DEFAULTS[] =
    "{\"scale\": null, \"spot_radius\": null, \"sigma\": null, \"patch_size\": [200, 200], "
    "\"decomposition\": {\"alpha\": 0.5, \"beta\": 2, \"gamma\": 1}, \"organism\": \"S.cerevisiae\", \"min_size\": 10, "
    "\"nuclei_min_size\": 10, \"min_cell_area\": 20, \"expand_px\": 0, \"remove_edge_cells\": false, \"use_gpu\": true, "
    "\"gpu_spot_detection\": true, \"dic_channel\": \"DIC\", \"tiff_axes\": null, \"alignment_masks\": \"with_edge_cells\", "
    "\"detector\": \"threshold\", \"network\": {\"path\": null}}";
static const char CHANNEL_DEFAULTS[] = "{\"filter\": null, \"mrna\": null, \"threshold\": null, \"colormap\": \"gray\", \"tiff_channel\": null}";
static const char SEGMENTATION_FILE_DEFAULTS[] =
    "{\"organism\": \"S.cerevisiae\", \"cell_model\": \"cyto2_omni\", \"nucleus_model\": \"nuclei\", \"tile\": false, \"min_size\": 10, "
    "\"nuclei_min_size\": 10, \"use_preset\": false, \"cells\": {}, \"nuclei\": {}, \"min_cell_area\": 20, \"expand_px\": 0, \"remove_edge_cells\": false}";
static const char BUD_DEFAULTS[] =
    "{\"enabled\": true, \"model\": \"DIC_DAPI_only\", \"ash_channel\": \"ASH1CLB2\", \"overwrite_manual_corrections\": false, "
    "\"weights_dir\": null, \"snap\": true, \"dic_rotation\": null}";
static const char CELL_FLAG_DEFAULTS[] =
    "{\"enabled\": true, \"ash_channel\": null, \"fold\": 8, \"nucleus_area\": 0.5, \"nucleus_intensity\": 0.7, \"max_gap_px\": 10}";
static const char CELL_CYCLE_DEFAULTS[] =
    "{\"enabled\": true, \"ash_channel\": null, \"g1_max_ash\": 5, \"s_g2_bud_um2\": 2.0, \"max_bud_um2\": 15.0, \"min_length_um\": 2.0, \"max_length_um\": 20.0}";
#define OMNIPOSE_COMMON "\"rescale\": null, \"invert\": false, \"transparency\": true, \"omni\": true, \"cluster\": true, \"resample\": true, " \
                        "\"verbose\": false, \"niter\": null, \"augment\": false, \"affinity_seg\": false, "
static const char PRESET_YEAST[] = "{" OMNIPOSE_COMMON "\"channels\": [1, 2], \"mask_threshold\": -3, \"flow_threshold\": 1, \"min_size\": 10, \"diameter\": 50}";
static const char PRESET_ECOLI[] = "{" OMNIPOSE_COMMON "\"channels\": [1, 2], \"mask_threshold\": 0, \"flow_threshold\": 0, \"min_size\": 20, \"diameter\": 0}";
static const char PRESET_NUCLEUS[] = "{" OMNIPOSE_COMMON "\"channels\": [0, 0], \"mask_threshold\": 0.0, \"flow_threshold\": 0.0, \"min_size\": 10, \"diameter\": 0.0}";
static const char *const SPOT_KEYS[] = { "scale", "spot_radius", "sigma", "patch_size", "decomposition", "alignment_masks", "detector", "network" };
static const char *const HARDWARE_KEYS[] = { "use_gpu", "gpu_spot_detection" };
static const char *const TIFF_INPUT_KEYS[] = { "dic_channel", "tiff_axes" };
static const char *const SEG_PARAMETER_KEYS[] = { "organism", "min_size", "nuclei_min_size", "min_cell_area", "expand_px", "remove_edge_cells" };
static const char *const BLOCK_ORDER[] = { "inputdir", "outputdir", "if_already_processed", "channels", "spots", "segmentation", "bud_classification",
                                           "cell_cycle", "hardware", "tiff_input", "experiments", "cell_flags" };
static const char *const TOP_LEVEL[] = { "inputdir", "outputdir", "if_already_processed", "channels", "tiff_input", "segmentation", "spots", "hardware",
                                         "bud_classification", "cell_flags", "cell_cycle", "experiments", "cfg_file", "parameters" };

static Json *preset_of(const char *organism) {
    if (str_eq(organism, "S.cerevisiae")) return parse(PRESET_YEAST);
    if (str_eq(organism, "E.coli")) return parse(PRESET_ECOLI);
    return NULL;
}
void engine_config_presets(const char *organism, double cells[3], double nuclei[3]) {
    static const char *const keys[] = { "diameter", "mask_threshold", "flow_threshold" };
    Json *c = preset_of(organism), *n = parse(PRESET_NUCLEUS);
    if (!c) c = parse(PRESET_YEAST);
    for (int i = 0; i < 3; i++) { cells[i] = json_num(json_get(c, keys[i]), 0); nuclei[i] = json_num(json_get(n, keys[i]), 0); }
}
Json *engine_config_example(void) { return json_parse(EXAMPLE_CONFIG, "the example config"); }

/* defaults + the user's values; unknown keys are reported (a typo would otherwise be ignored) */
static Json *fill(const Json *block, const char *defaults_text, const char *where) {
    Json *defaults = parse(defaults_text), *out = json_dict();
    for (int i = 0; i < defaults->n; i++) {
        Json *v = block && block->type == J_DICT ? json_get(block, defaults->keys[i]) : NULL;
        json_set(out, defaults->keys[i], json_copy(v ? v : defaults->v[i]));
    }
    if (block && block->type == J_DICT)
        for (int i = 0; i < block->n; i++)
            if (!is_comment(block->keys[i]) && !json_get(defaults, block->keys[i]))
                log_line("config \"%s\": unknown setting \"%s\" is ignored", where, block->keys[i]);
    return out;
}
static Json *pick_keys(const Json *from, const char *const *keys, int n) {
    Json *out = json_dict();
    for (int i = 0; i < n; i++) json_set(out, keys[i], json_copy(json_get(from, keys[i])));
    return out;
}

static Config validate(const Json *cfg) {
    Config c = {0};
    if (!cfg || cfg->type != J_DICT) fail("config: the file must hold one { ... } block");
    static const char *const needed[] = { "inputdir", "outputdir", "channels" };
    for (int i = 0; i < COUNT(needed); i++) if (!json_get(cfg, needed[i])) fail("config: \"%s\" is missing", needed[i]);
    for (int i = 0; i < cfg->n; i++) {
        bool known = is_comment(cfg->keys[i]);
        for (int k = 0; k < COUNT(TOP_LEVEL) && !known; k++) known = str_eq(cfg->keys[i], TOP_LEVEL[k]);
        if (!known) log_line("config: unknown top-level block \"%s\" is ignored", cfg->keys[i]);
    }
    /* the flat parameters: a "parameters" block (buddy <= 0.5) underneath, the blocks of the new layout win */
    Json *flat = json_dict();
    const Json *old = json_get(cfg, "parameters");
    if (old && old->type == J_DICT) for (int i = 0; i < old->n; i++) if (!is_comment(old->keys[i])) json_set(flat, old->keys[i], json_copy(old->v[i]));
    struct { const char *block; const char *const *keys; int n; } parts[] = {
        { "spots", SPOT_KEYS, COUNT(SPOT_KEYS) }, { "hardware", HARDWARE_KEYS, COUNT(HARDWARE_KEYS) },
        { "tiff_input", TIFF_INPUT_KEYS, COUNT(TIFF_INPUT_KEYS) }, { "segmentation", SEG_PARAMETER_KEYS, COUNT(SEG_PARAMETER_KEYS) } };
    for (int p = 0; p < COUNT(parts); p++) {
        const Json *b = json_get(cfg, parts[p].block);
        if (!b || b->type != J_DICT) continue;
        for (int i = 0; i < parts[p].n; i++) { Json *v = json_get(b, parts[p].keys[i]); if (v) json_set(flat, parts[p].keys[i], json_copy(v)); }
        if (p < 3) for (int i = 0; i < b->n; i++) {
            bool known = is_comment(b->keys[i]);
            for (int k = 0; k < parts[p].n && !known; k++) known = str_eq(b->keys[i], parts[p].keys[k]);
            if (!known) log_line("config \"%s\": unknown setting \"%s\" is ignored", parts[p].block, b->keys[i]);
        }
    }
    c.flat = fill(flat, PARAMETER_DEFAULTS, "parameters");
    json_set(c.flat, "decomposition", fill(json_get(c.flat, "decomposition"), "{\"alpha\": 0.5, \"beta\": 2, \"gamma\": 1}", "spots/decomposition"));
    /* "threshold": the LoG filter and a threshold per channel; "network": Glint, which sets its own cut in every image */
    const char *detector = json_text(json_get(c.flat, "detector"), "");
    if (!str_eq(detector, "threshold") && !str_eq(detector, "network")) fail("config \"spots\": \"detector\" must be \"threshold\" or \"network\" (Glint), not \"%s\"", detector);
    if (!json_get(json_get(c.flat, "network"), "path")) { Json *n = json_dict(); json_set(n, "path", json_null()); json_set(c.flat, "network", n); }
    Buf missing = {0};
    for (int i = 0; i < 3; i++) if (json_is_null(json_get(c.flat, SPOT_KEYS[i]))) buf_fmt(&missing, "%s\"%s\"", missing.n ? ", " : "", SPOT_KEYS[i]);
    if (missing.n) fail("config \"spots\": %s must be set (voxel size, spot radius and filter sigma in z, y, x)", missing.v);
    const char *organism = json_text(json_get(c.flat, "organism"), "");
    if (!preset_of(organism)) fail("config \"segmentation\": \"organism\" must be \"S.cerevisiae\" or \"E.coli\", not \"%s\"", organism);
    /* Omnipose */
    Json *seg = fill(json_get(cfg, "segmentation"), SEGMENTATION_FILE_DEFAULTS, "segmentation");
    static const char *const omni_keys[] = { "cell_model", "nucleus_model", "tile", "use_preset", "cells", "nuclei" };
    c.omni = pick_keys(seg, omni_keys, COUNT(omni_keys));
    Json *known = parse(PRESET_NUCLEUS);
    json_set(known, "tile", json_bool(false));
    for (int w = 4; w < 6; w++) {
        const Json *given = json_get(c.omni, omni_keys[w]);
        Json *over = json_dict();
        if (given && given->type == J_DICT) for (int i = 0; i < given->n; i++) {
            if (is_comment(given->keys[i])) continue;
            if (!json_get(known, given->keys[i])) fail("config \"segmentation/%s\": unknown Omnipose setting \"%s\"", omni_keys[w], given->keys[i]);
            json_set(over, given->keys[i], json_copy(given->v[i]));
        }
        json_set(c.omni, omni_keys[w], over);
    }
    const Json *use = json_get(c.omni, "use_preset");
    if (!use || use->type != J_BOOL) fail("config \"segmentation\": \"use_preset\" must be true or false");
    /* channels */
    const Json *channels = json_get(cfg, "channels");
    if (channels->type != J_DICT) fail("config: \"channels\" must be a { ... } block with one entry per channel");
    c.channels = json_dict();
    for (int i = 0; i < channels->n; i++) {
        const char *name = channels->keys[i];
        if (is_comment(name)) continue;
        char *where = str_fmt("channels/%s", name);
        Json *ch = fill(channels->v[i], CHANNEL_DEFAULTS, where);
        if (json_is_null(json_get(ch, "filter"))) fail("config \"channels/%s\": \"filter\" (the channel name in the microscope file) is missing", name);
        if (json_is_null(json_get(ch, "mrna"))) json_set(ch, "mrna", json_str(name));
        json_set(c.channels, name, ch);
        mem_free(where);
    }
    c.bud = fill(json_get(cfg, "bud_classification"), BUD_DEFAULTS, "bud_classification");
    const Json *turn = json_get(c.bud, "dic_rotation");
    if (!json_is_null(turn) && !(turn->type == J_NUM && (turn->num == 0 || turn->num == 1 || turn->num == 2 || turn->num == 3)))
        fail("config \"bud_classification\": \"dic_rotation\" must be null or 0, 1, 2 or 3 (x 90 degrees)");
    c.cell_flags = fill(json_get(cfg, "cell_flags"), CELL_FLAG_DEFAULTS, "cell_flags");
    c.cell_cycle = fill(json_get(cfg, "cell_cycle"), CELL_CYCLE_DEFAULTS, "cell_cycle");
    c.policy = json_text(json_get(cfg, "if_already_processed"), json_get(cfg, "if_already_processed") ? "?" : "ask");
    if (!str_eq(c.policy, "ask") && !str_eq(c.policy, "skip") && !str_eq(c.policy, "overwrite"))
        fail("config: \"if_already_processed\" must be \"ask\", \"skip\" or \"overwrite\"");
    c.experiments = json_get(cfg, "experiments") ? json_copy(json_get(cfg, "experiments")) : json_list();
    c.inputdir = json_text(json_get(cfg, "inputdir"), "");
    c.outputdir = json_text(json_get(cfg, "outputdir"), "");
    return c;
}

static void add_comments(Json *out, const Json *from) {
    if (from && from->type == J_DICT) for (int i = 0; i < from->n; i++) if (is_comment(from->keys[i])) json_set(out, from->keys[i], json_copy(from->v[i]));
}
static void add_all(Json *out, const Json *from) { for (int i = 0; i < from->n; i++) if (!is_comment(from->keys[i])) json_set(out, from->keys[i], json_copy(from->v[i])); }

Json *engine_config_layout(const Json *cfg) {
    Config c = validate(cfg);
    Json *out = json_dict();
    add_comments(out, cfg);
    for (int b = 0; b < COUNT(BLOCK_ORDER); b++) {
        const char *key = BLOCK_ORDER[b];
        Json *block = json_dict();
        add_comments(block, json_get(cfg, key));
        if (b < 3) { json_set(out, key, json_str(b == 0 ? c.inputdir : b == 1 ? c.outputdir : c.policy)); continue; }
        else if (str_eq(key, "channels")) add_all(block, c.channels);
        else if (str_eq(key, "spots")) add_all(block, pick_keys(c.flat, SPOT_KEYS, COUNT(SPOT_KEYS)));
        else if (str_eq(key, "hardware")) add_all(block, pick_keys(c.flat, HARDWARE_KEYS, COUNT(HARDWARE_KEYS)));
        else if (str_eq(key, "tiff_input")) add_all(block, pick_keys(c.flat, TIFF_INPUT_KEYS, COUNT(TIFF_INPUT_KEYS)));
        else if (str_eq(key, "segmentation")) {
            static const char *const a[] = { "cell_model", "nucleus_model", "tile" }, *const m[] = { "min_size", "nuclei_min_size" },
                              *const u[] = { "use_preset", "cells", "nuclei" }, *const cl[] = { "min_cell_area", "expand_px", "remove_edge_cells" };
            json_set(block, "organism", json_copy(json_get(c.flat, "organism")));
            add_all(block, pick_keys(c.omni, a, 3));
            add_all(block, pick_keys(c.flat, m, 2));
            add_all(block, pick_keys(c.omni, u, 3));
            add_all(block, pick_keys(c.flat, cl, 3));
        } else if (str_eq(key, "bud_classification")) add_all(block, c.bud);
        else if (str_eq(key, "cell_cycle")) add_all(block, c.cell_cycle);
        else if (str_eq(key, "experiments")) { json_set(out, key, c.experiments); continue; }
        else if (str_eq(key, "cell_flags")) {
            if (json_equal(c.cell_flags, parse(CELL_FLAG_DEFAULTS))) continue;          /* not meant to be tuned: written only when changed */
            add_all(block, c.cell_flags);
        }
        json_set(out, key, block);
    }
    return out;
}

/* a config file, with its folders made absolute (they are relative to the file) and replaced by the given ones */
static Json *load_config(const char *cfg_file, const char *inputdir, const char *outputdir) {
    Json *cfg = json_load(cfg_file);
    if (cfg->type != J_DICT) fail("%s: not a config file", cfg_file);
    char *full = path_full(cfg_file), *dir = path_dir(full);
    const char *given[2] = { inputdir, outputdir };
    static const char *const keys[2] = { "inputdir", "outputdir" };
    for (int i = 0; i < 2; i++) {
        const char *v = json_text(json_get(cfg, keys[i]), NULL);
        if (given[i] && *given[i]) json_set(cfg, keys[i], json_str(given[i]));
        else if (v && *v && !path_is_abs(v)) { char *j = path_join(dir, v), *a = path_full(j); json_set(cfg, keys[i], json_str(a)); mem_free(j); mem_free(a); }
    }
    mem_free(full); mem_free(dir);
    return cfg;
}

/* ---- the images of an experiment ---- */
static bool in_class(char ch) { return (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == ' ' || ch == '\t' || ch == ',' || ch == '.' || ch == '_'; }
/* Name of an image's folder from its file name: Experiment.stem_of() - the scene names ("_CY5, CY3.5 NAR, CY3, DAPI") and ".ome" are taken out. */
static char *stem_of(const char *file_name) {
    char *s = path_stem(file_name);
    for (char *p = strstr(s, "_CY"); p; p = strstr(p + 1, "_CY")) {
        char *e = p + 3;
        while (*e && in_class(*e)) e++;
        char *found = NULL;
        for (char *q = e - 4; q >= p + 4; q--) if (!memcmp(q, "DAPI", 4)) { found = q; break; }
        if (found) { memmove(p, found + 4, strlen(found + 4) + 1); break; }
    }
    size_t n = strlen(s);
    if (n > 4 && !strcmp(s + n - 4, ".ome")) s[n - 4] = 0;
    return s;
}
static char *find_dic_file(const char *inputdir, const char *stem) {
    char *names[3] = { str_fmt("%s_DIC.tif", stem), str_fmt("%s_DIC.tiff", stem), NULL };
    size_t n = strlen(stem);
    if (n > 3 && stem[n - 3] == '_' && stem[n - 2] >= '0' && stem[n - 2] <= '9' && stem[n - 1] >= '0' && stem[n - 1] <= '9')
        names[2] = str_fmt("%.*s_DIC%s.tif", (int)(n - 3), stem, stem + n - 3);
    else names[2] = str_fmt("%s.tif", stem);
    char *found = NULL;
    for (int i = 0; i < 3; i++) {
        char *p = path_join(inputdir, names[i]);
        if (!found && file_exists(p) && !(i == 2 && !strstr(names[2], "_DIC"))) found = str_dup(names[i]);
        mem_free(p); mem_free(names[i]);
    }
    return found;
}
static EngineStage stage_of(const Json *meta) {
    const char *last = json_text(json_get(meta, "last_run"), "");
    return str_eq(last, "spots") ? STAGE_SPOTS : str_eq(last, "segment") ? STAGE_SEGMENTED : str_eq(last, "configure") ? STAGE_READ : STAGE_NONE;
}
static Json *load_quietly(const char *path) {                 /* NULL when the file is absent or damaged */
    if (!file_exists(path)) return NULL;
    Guard g;
    Json *volatile j = NULL;
    if (TRY(&g)) { j = json_load(path); guard_ok(&g); }
    return j;
}
static void image_status(EngineImage *im) {
    char *json = path_join(im->folder, "img.json"), *flags = path_join(im->folder, "bud_flags.csv");
    char *bud = path_join(im->folder, "corrected/bud_corrected_masks.tif");
    Json *meta = load_quietly(json);
    im->stage = meta ? stage_of(meta) : STAGE_NONE;
    if (meta && im->stage == STAGE_NONE) im->stage = STAGE_READ;        /* an img.json without last_run: at least read */
    im->bud_model = file_exists(flags);
    im->corrected = file_exists(bud);
    mem_free(json); mem_free(flags); mem_free(bud);
}
static bool tiff_is_stack(const char *path, const char *dic_channel, bool *has_dic, bool *broken) {      /* false also for a file that cannot be read */
    Guard g;
    volatile bool stack = false, dic = false, read = false;
    if (TRY(&g)) {
        TiffInfo info = tiff_info(path);
        stack = info.planes > 1;
        for (int k = 0; k < info.channels.n; k++) if (str_eqi(info.channels.v[k], dic_channel)) dic = true;
        read = true;
        guard_ok(&g);
    }
    *has_dic = dic; *broken = !read;
    return stack;
}
static int by_stem(const void *a, const void *b) { return strcmp(((const EngineImage *)a)->stem, ((const EngineImage *)b)->stem); }

EngineImages engine_list_images(const char *cfg_file, const char *inputdir, const char *outputdir) {
    EngineImages list = {0};
    char *dic_channel = str_dup("DIC");
    if (cfg_file && *cfg_file && file_exists(cfg_file)) {
        Json *cfg = load_config(cfg_file, inputdir, outputdir);
        Config c = validate(cfg);
        const Json *d = json_get(c.flat, "dic_channel");
        mem_free(dic_channel);
        dic_channel = d && d->type == J_NUM ? str_fmt("%d", (int)d->num) : str_dup(json_text(d, "DIC"));
    }
    if (inputdir && *inputdir && dir_exists(inputdir)) {
        StrList names = dir_list(inputdir);
        for (int i = 0; i < names.n; i++) {
            const char *name = names.v[i];
            bool vsi = str_endsi(name, ".vsi"), tif = str_endsi(name, ".tif") || str_endsi(name, ".tiff");
            if (!vsi && !tif) continue;
            char *stem = stem_of(name), *dic = NULL;
            bool ok = false;
            const char *why = NULL;
            if (vsi) {
                char *raw = path_stem(name), *sub = str_fmt("_%s_", raw), *data = path_join(inputdir, sub);
                dic = find_dic_file(inputdir, stem);
                ok = dir_exists(data) && dic;
                if (!dir_exists(data)) why = "its folder _..._ with the pixel data is missing"; else if (!dic) why = "no DIC image next to it";
                mem_free(raw); mem_free(sub); mem_free(data);
            } else {
                size_t n = strlen(stem);
                bool is_dic = str_ends(stem, "_DIC") || (n > 7 && !memcmp(stem + n - 7, "_DIC_", 5) && stem[n - 2] >= '0' && stem[n - 2] <= '9' && stem[n - 1] >= '0' && stem[n - 1] <= '9');
                if (!is_dic) {
                    char *path = path_join(inputdir, name);
                    bool has_dic = false, broken = false, stack = tiff_is_stack(path, dic_channel, &has_dic, &broken);
                    dic = find_dic_file(inputdir, stem);
                    bool digits = *dic_channel != 0;
                    for (const char *p = dic_channel; *p; p++) if (*p < '0' || *p > '9') digits = false;
                    ok = stack && (dic || has_dic || digits);
                    if (broken) why = "the file is damaged or not complete"; else if (stack && !ok) why = "no DIC image next to it";
                    mem_free(path);
                }
            }
            if (ok) {
                EngineImage im = { stem, str_dup(name), dic, NULL, STAGE_NONE, false, false };
                im.folder = path_join(outputdir && *outputdir ? outputdir : inputdir, stem);
                bool twice = false;
                for (int k = 0; k < list.n; k++) if (str_eq(list.v[k].stem, stem)) twice = true;
                if (!twice) { PUSH(list, im); continue; }
            }
            if (why) PUSH(list.left_out, str_fmt("%s (%s)", name, why));
            mem_free(stem); mem_free(dic);
        }
        strs_free(&names);
    }
    if (list.n) qsort(list.v, (size_t)list.n, sizeof *list.v, by_stem);
    int from_input = list.n;
    if (outputdir && *outputdir && dir_exists(outputdir)) {
        StrList names = dir_list(outputdir);
        for (int i = 0; i < names.n; i++) {
            char *folder = path_join(outputdir, names.v[i]), *json = path_join(folder, "img.json");
            bool known = false;
            for (int k = 0; k < from_input; k++) if (str_eq(list.v[k].stem, names.v[i])) known = true;
            if (!known && file_exists(json)) {
                EngineImage im = { str_dup(names.v[i]), NULL, NULL, folder, STAGE_NONE, false, false };
                PUSH(list, im);
            } else mem_free(folder);
            mem_free(json);
        }
        strs_free(&names);
    }
    for (int i = 0; i < list.n; i++) image_status(&list.v[i]);
    mem_free(dic_channel);
    return list;
}
void engine_images_free(EngineImages *list) {
    for (int i = 0; i < list->n; i++) { mem_free(list->v[i].stem); mem_free(list->v[i].source); mem_free(list->v[i].dic); mem_free(list->v[i].folder); }
    mem_free(list->v);
    strs_free(&list->left_out);
    memset(list, 0, sizeof *list);
}

int engine_done_counts(const char *outputdir, int done[STEP_COUNT]) {
    memset(done, 0, sizeof(int) * STEP_COUNT);
    if (!outputdir || !*outputdir || !dir_exists(outputdir)) return 0;
    StrList names = dir_list(outputdir);
    int n = 0;
    for (int i = 0; i < names.n; i++) {
        char *folder = path_join(outputdir, names.v[i]), *json = path_join(folder, "img.json");
        if (file_exists(json)) {
            Json *meta = load_quietly(json);
            EngineStage s = meta ? stage_of(meta) : STAGE_NONE;
            n++;
            done[STEP_READ] += s >= STAGE_READ; done[STEP_SEGMENT] += s >= STAGE_SEGMENTED; done[STEP_SPOTS] += s >= STAGE_SPOTS;
        }
        mem_free(folder); mem_free(json);
    }
    strs_free(&names);
    return n;
}

/* ---- which images a step has to do (buddy/which_images.py) ---- */
static Json *with_bool(const Json *v) { return json_bool(json_true(v, false)); }
static Json *segmentation_changes(const Json *flat, const Json *omni) {
    Json *changed = json_dict();
    if (!omni) return changed;
    Json *defaults = parse("{\"cell_model\": \"cyto2_omni\", \"nucleus_model\": \"nuclei\", \"tile\": false}");
    for (int i = 0; i < defaults->n; i++) {
        Json *v = json_get(omni, defaults->keys[i]);
        if (v && !json_equal(v, defaults->v[i])) json_set(changed, defaults->keys[i], json_copy(v));
    }
    const char *organism = json_text(json_get(flat, "organism"), NULL);
    Json *preset = organism ? preset_of(organism) : NULL;
    if (preset && !json_true(json_get(omni, "use_preset"), false)) {
        Json *presets[2] = { preset, parse(PRESET_NUCLEUS) };
        static const char *const which[2] = { "cells", "nuclei" };
        for (int w = 0; w < 2; w++) {
            const Json *given = json_get(omni, which[w]);
            Json *over = json_dict();
            if (given && given->type == J_DICT) for (int i = 0; i < given->n; i++)
                if (!json_equal(given->v[i], json_get(presets[w], given->keys[i]))) json_set(over, given->keys[i], json_copy(given->v[i]));
            if (over->n) json_set(changed, which[w], over);
        }
    }
    return changed;
}
static Json *segment_settings(const Json *p, const Json *omni) {
    Json *s = json_dict();
    json_set(s, "organism", json_copy(json_get(p, "organism")));
    json_set(s, "min_size", json_copy(json_get(p, "min_size")));
    json_set(s, "nuclei_min_size", json_get(p, "nuclei_min_size") ? json_copy(json_get(p, "nuclei_min_size")) : json_int(10));
    json_set(s, "min_cell_area", json_get(p, "min_cell_area") ? json_copy(json_get(p, "min_cell_area")) : json_int(20));
    json_set(s, "expand_px", json_get(p, "expand_px") ? json_copy(json_get(p, "expand_px")) : json_int(0));
    json_set(s, "remove_edge_cells", with_bool(json_get(p, "remove_edge_cells")));
    Json *changed = segmentation_changes(p, omni);
    if (changed->n) json_set(s, "segmentation", changed);
    return s;
}
static Json *list_or_empty(const Json *v) { return v && v->type == J_LIST ? json_copy(v) : json_list(); }
static Json *step_settings(const Config *c, EngineStep step) {
    Json *s = json_dict();
    if (step == STEP_READ) {
        Json *ch = json_dict();
        for (int i = 0; i < c->channels->n; i++) json_set(ch, c->channels->keys[i], json_copy(json_get(c->channels->v[i], "filter")));
        json_set(s, "channels", ch);
    } else if (step == STEP_SEGMENT) s = segment_settings(c->flat, c->omni);
    else {
        static const char *const keys[] = { "sigma", "scale", "spot_radius", "patch_size" };
        for (int i = 0; i < 4; i++) json_set(s, keys[i], list_or_empty(json_get(c->flat, keys[i])));
        Json *thr = json_dict();
        for (int i = 0; i < c->channels->n; i++) {
            if (str_eq(c->channels->keys[i], "DAPI")) continue;
            Json *t = json_get(c->channels->v[i], "threshold");
            json_set(thr, c->channels->keys[i], json_is_null(t) ? json_str("auto") : json_copy(t));
        }
        json_set(s, "thresholds", thr);
        if (str_eq(json_text(json_get(c->flat, "detector"), ""), "network")) {                 /* Glint does not use the thresholds */
            json_set(s, "detector", json_str("network"));
            json_set(s, "network", json_copy(json_get(json_get(c->flat, "network"), "path")));
            json_set(s, "thresholds", json_str("not used"));
        }
        if (json_true(json_get(c->bud, "enabled"), false)) {
            const char *model = json_text(json_get(c->bud, "model"), "");
            char *m = str_eq(model, "with_ASH1CLB2") ? str_fmt("%s (%s)", model, json_text(json_get(c->bud, "ash_channel"), "None")) : str_dup(model);
            json_set(s, "bud_model", json_str(m));
            mem_free(m);
        } else json_set(s, "bud_model", json_str("off"));
        Json *d = json_get(c->flat, "decomposition"), *dd = parse("{\"alpha\": 0.5, \"beta\": 2, \"gamma\": 1}"), *dc = json_dict();
        for (int i = 0; d && i < d->n; i++) if (!json_equal(d->v[i], json_get(dd, d->keys[i]))) json_set(dc, d->keys[i], json_copy(d->v[i]));
        if (dc->n) json_set(s, "decomposition", dc);
    }
    return s;
}
/* the settings an image was processed with: recorded in img.json, or worked out for images of older versions */
static Json *recorded_settings(const Json *meta, EngineStep step, const char *folder, const Config *c, bool *reconstructed) {
    static const char *const names[] = { "read", "segment", "spots" };
    const Json *results = json_get(meta, "results");
    Json *rec = json_get(json_get(results, "settings"), names[step]);
    *reconstructed = !rec;
    if (rec) return rec;
    const Json *p = json_get(meta, "parameters");
    Json *s = json_dict();
    if (step == STEP_READ) {
        Json *ch = json_dict();
        for (int i = 0; i < c->channels->n; i++) {
            char *file = str_fmt("%s/%s.tif", folder, c->channels->keys[i]);
            if (file_exists(file)) json_set(ch, c->channels->keys[i], json_copy(json_get(c->channels->v[i], "filter")));
            mem_free(file);
        }
        json_set(s, "channels", ch);
    } else if (step == STEP_SEGMENT) s = segment_settings(p ? p : json_dict(), c->omni);
    else {
        static const char *const keys[] = { "sigma", "scale", "spot_radius", "patch_size" };
        for (int i = 0; i < 4; i++) json_set(s, keys[i], list_or_empty(json_get(p, keys[i])));
        Json *thr = json_dict();
        if (results && results->type == J_DICT) for (int i = 0; i < results->n; i++) {
            const Json *v = results->v[i];
            if (v->type == J_DICT && json_get(v, "colormap")) json_set(thr, results->keys[i], json_get(v, "threshold") ? json_copy(json_get(v, "threshold")) : json_null());
        }
        json_set(s, "thresholds", thr);
        const Json *bud = json_get(results, "bud_classification");
        json_set(s, "bud_model", json_str(bud && bud->type == J_DICT ? json_text(json_get(bud, "model"), "off") : "off"));
    }
    return s;
}
static void value_text(Buf *b, const Json *v) {
    if (!v) buf_str(b, "-");
    else if (v->type == J_STR) buf_str(b, v->str);
    else json_python(b, v);
}
static int by_text(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static void differences(const Json *old, const Json *new, const char *prefix, StrList *out) {
    StrList keys = {0};
    for (int i = 0; i < old->n; i++) PUSH(keys, old->keys[i]);
    for (int i = 0; i < new->n; i++) if (!json_get(old, new->keys[i])) PUSH(keys, new->keys[i]);
    if (keys.n) qsort(keys.v, (size_t)keys.n, sizeof(char *), by_text);
    for (int i = 0; i < keys.n; i++) {
        const Json *a = json_get(old, keys.v[i]), *b = json_get(new, keys.v[i]);
        if (a && b && a->type == J_DICT && b->type == J_DICT) {
            char *deeper = str_fmt("%s%s ", prefix, keys.v[i]);
            differences(a, b, deeper, out);
            mem_free(deeper);
        } else if (!(a && b) || !json_equal(a, b)) {
            Buf t = {0};
            buf_fmt(&t, "%s%s: ", prefix, keys.v[i]);
            value_text(&t, a);
            buf_str(&t, " \xe2\x86\x92 ");
            value_text(&t, b);
            bool twice = false;
            for (int k = 0; k < out->n; k++) if (str_eq(out->v[k], t.v)) twice = true;
            if (twice) mem_free(t.v); else PUSH(*out, t.v);
        }
    }
    mem_free(keys.v);
}

EnginePlan engine_plan_todo(const char *cfg_file, const char *inputdir, const char *outputdir, EngineStep step, bool overwrite, StrList *todo) {
    EnginePlan plan = {0};
    Json *cfg = load_config(cfg_file, inputdir, outputdir);
    Config c = validate(cfg);
    StrList folders = {0};                          /* the image folders the step looks at */
    if (step == STEP_READ) {
        EngineImages images = engine_list_images(cfg_file, c.inputdir, c.outputdir);
        for (int i = 0; i < images.n; i++) if (images.v[i].source) PUSH(folders, str_dup(images.v[i].folder));
        if (images.left_out.n) {
            Buf w = {0};
            for (int i = 0; i < images.left_out.n; i++) buf_fmt(&w, "%s%s", i ? "; " : "", images.left_out.v[i]);
            plan.left_out = w.v; plan.n_left_out = images.left_out.n;
        }
        engine_images_free(&images);
        if (!folders.n) fail("No .vsi images or TIFF stacks (with a DIC image) found in %s%s%s", c.inputdir, plan.left_out ? ". Left out: " : "", plan.left_out ? plan.left_out : "");
    } else if (dir_exists(c.outputdir)) {
        StrList names = dir_list(c.outputdir);
        for (int i = 0; i < names.n; i++) {
            char *folder = path_join(c.outputdir, names.v[i]), *json = path_join(folder, "img.json");
            if (file_exists(json)) PUSH(folders, folder); else mem_free(folder);
            mem_free(json);
        }
        strs_free(&names);
    }
    if (step == STEP_REASSIGN) {
        plan.n_new = folders.n;
        plan.text = str_fmt("step 5 (reassign spots): %d image(s)", folders.n);
        if (todo) { *todo = folders; return plan; }
        strs_free(&folders);
        return plan;
    }
    Json *current = step_settings(&c, step);
    StrList diffs = {0};
    int with_corrections = 0;
    bool any_reconstructed = false;
    for (int i = 0; i < folders.n; i++) {
        char *json = path_join(folders.v[i], "img.json");
        Json *meta = load_quietly(json);
        mem_free(json);
        EngineStage stage = meta ? stage_of(meta) : STAGE_NONE;
        if (!meta || (int)stage < (int)step + 1) { plan.n_new++; if (todo) PUSH(*todo, str_dup(folders.v[i])); continue; }
        bool reconstructed;
        Json *recorded = recorded_settings(meta, step, folders.v[i], &c, &reconstructed);
        StrList own = {0};
        differences(recorded, current, "", &own);
        if (!own.n) { plan.n_same++; continue; }
        plan.n_changed++;
        if (todo && overwrite) PUSH(*todo, str_dup(folders.v[i]));
        any_reconstructed |= reconstructed;
        for (int k = 0; k < own.n; k++) {
            bool twice = false;
            for (int m = 0; m < diffs.n; m++) if (str_eq(diffs.v[m], own.v[k])) twice = true;
            if (twice) mem_free(own.v[k]); else PUSH(diffs, own.v[k]);
        }
        mem_free(own.v);
        char *corrected = path_join(folders.v[i], "corrected");
        if (dir_exists(corrected)) { StrList in = dir_list(corrected); with_corrections += in.n > 0; strs_free(&in); }
        mem_free(corrected);
    }
    static const char *const names[] = { "step 1 (read)", "step 2 (segment)", "step 3 (spots)" };
    Buf t = {0};
    buf_fmt(&t, "%s: %d new, %d already processed with these settings (skipped), %d processed with other settings", names[step], plan.n_new, plan.n_same, plan.n_changed);
    if (plan.left_out) buf_fmt(&t, "\n  WARNING: %d file(s) left out: %s", plan.n_left_out, plan.left_out);
    if (plan.n_changed) {
        if (diffs.n) qsort(diffs.v, (size_t)diffs.n, sizeof(char *), by_text);
        buf_str(&t, "\n  what changed: ");
        for (int i = 0; i < diffs.n && i < 12; i++) buf_fmt(&t, "%s%s", i ? "; " : "", diffs.v[i]);
        if (diffs.n > 12) buf_str(&t, " ...");
        if (any_reconstructed) buf_str(&t, "\n  (some images were processed by an older buddy version: their settings are partly reconstructed)");
        if (step == STEP_READ) buf_str(&t, "\n  re-reading resets these images: steps 2 and 3 run again for them, and their corrected/ masks are moved aside in step 2");
        else if (step == STEP_SEGMENT && with_corrections)
            buf_fmt(&t, "\n  %d of them have corrected masks (step 3 alignment / bud model / your step-4 corrections): these no longer fit new cell masks "
                    "and are moved to corrected_replaced_<date-time>/", with_corrections);
        else if (step == STEP_SPOTS) buf_str(&t, "\n  hand-corrected masks from step 4 are kept");
        plan.ask = str_eq(c.policy, "ask");
        plan.overwrite = str_eq(c.policy, "overwrite");
        if (plan.ask) buf_fmt(&t, "\n\nOverwrite these %d image(s)?", plan.n_changed);
    }
    plan.text = t.v;
    strs_free(&diffs); strs_free(&folders);
    return plan;
}

/* ---- spot tuning: reading one image ---- */
static EngineRead read_image(const char *cfg_file, const char *image_file, const char *dic_file, const char *only) {      /* only: this channel, without DIC; NULL: all */
    EngineRead r = {0};
    if (!cfg_file || !file_exists(cfg_file)) fail("Choose a config file first (it says which channels the image has).");
    if (!image_file || !file_exists(image_file)) fail("Choose the microscope image (.vsi or a TIFF stack) first.");
    Json *cfg = load_config(cfg_file, NULL, NULL);
    Config c = validate(cfg);
    if (str_endsi(image_file, ".tif") || str_endsi(image_file, ".tiff")) {
        StackRead st = read_stack_memory(image_file, c.channels, c.flat);
        for (int i = 0; i < st.names.n; i++) {
            if (only && !str_eq(st.names.v[i], only)) { arr_free(&st.stacks[i]); continue; }
            const char *colormap = "gray";
            for (int k = 0; k < c.channels->n; k++)
                if (str_eq(c.channels->keys[k], st.names.v[i]) || str_eq(json_text(json_get(c.channels->v[k], "mrna"), ""), st.names.v[i]))
                    colormap = json_text(json_get(c.channels->v[k], "colormap"), "gray");
            EngineChannel ch = { st.names.v[i], str_dup(colormap), st.stacks[i] };
            r.channel = mem_grow(r.channel, sizeof ch * (size_t)r.n, sizeof ch * (size_t)(r.n + 1));
            r.channel[r.n++] = ch;
        }
        if (!r.n) fail("%s: none of its channels is in the config", path_name(image_file));
        r.dic = st.dic;
    } else if (!str_endsi(image_file, ".vsi")) {
        fail("%s: buddy desktop reads Olympus .vsi images and TIFF stacks (.tif, .tiff)", path_name(image_file));
    } else {
        Vsi *v = vsi_open(image_file);
        StrList filters = vsi_channels(v);
        log_line("reading %s (channels: %s)", image_file, vsi_series(v));
        for (int i = 0; i < filters.n; i++) {
            const Json *found = NULL;
            for (int k = 0; k < c.channels->n; k++) if (str_eq(json_text(json_get(c.channels->v[k], "filter"), ""), filters.v[i])) found = c.channels->v[k];
            if (!found) { log_line("..ignoring channel '%s' (not a \"filter\" in the config)", filters.v[i]); continue; }
            if (only && !str_eq(json_text(json_get(found, "mrna"), filters.v[i]), only)) continue;
            check_cancel();
            EngineChannel ch = { str_dup(json_text(json_get(found, "mrna"), filters.v[i])), str_dup(json_text(json_get(found, "colormap"), "gray")), vsi_read(v, i) };
            r.channel = mem_grow(r.channel, sizeof ch * (size_t)r.n, sizeof ch * (size_t)(r.n + 1));
            r.channel[r.n++] = ch;
        }
        vsi_close(v);
        if (!r.n) fail("%s: none of its channels (%s) is a \"filter\" of the config", path_name(image_file), vsi_series(v));
    }
    if (only) { arr_free(&r.dic); return r; }
    /* the DIC image: the aligned copy of an earlier run when there is one */
    char *stem = stem_of(path_name(image_file)), *folder = path_join(c.outputdir, stem), *aligned = path_join(folder, "aligned_DIC.tif");
    if (r.dic.p) ;                                              /* the DIC channel of the stack */
    else if (*c.outputdir && file_exists(aligned)) r.dic = tiff_read(aligned);
    else if (dic_file && *dic_file && file_exists(dic_file) && !dir_exists(dic_file)) r.dic = tiff_read(dic_file);
    else {
        char *dir = path_dir(image_file), *name = find_dic_file(dir, stem);
        if (name) { char *p = path_join(dir, name); r.dic = tiff_read(p); mem_free(p); }
        mem_free(dir); mem_free(name);
    }
    mem_free(stem); mem_free(folder); mem_free(aligned);
    return r;
}
EngineRead engine_read_image(const char *cfg_file, const char *image_file, const char *dic_file) { return read_image(cfg_file, image_file, dic_file, NULL); }
Arr engine_read_channel(const char *cfg_file, const char *image_file, const char *channel) {
    EngineRead r = read_image(cfg_file, image_file, NULL, channel);
    if (!r.n) fail("%s has no channel %s", path_name(image_file), channel);
    return r.channel[0].stack;
}
void engine_read_free(EngineRead *r) {
    arr_free(&r->dic);
    for (int i = 0; i < r->n; i++) { mem_free(r->channel[i].name); mem_free(r->channel[i].colormap); arr_free(&r->channel[i].stack); }
    mem_free(r->channel);
    memset(r, 0, sizeof *r);
}

Table engine_threshold(Arr log, Arr maxima, double threshold) {
    if (!log.p || !maxima.p || arr_count(log) != arr_count(maxima)) fail("Run Detect first: the LoG image and the local maxima of this channel are needed.");
    /* as the pipeline does it: one spot per connected group of maxima above the threshold (Big-FISH spots_thresholding) */
    Table spots = log.type == U16 && maxima.type == U8 ? spots_above(log, maxima, threshold) : (Table){0};
    if (!(log.type == U16 && maxima.type == U8)) fail("Run Detect again: the LoG image is not in the expected form.");
    Table t = { NEW(i64, (size_t)spots.n * 4 + 1), spots.n, 4 };
    for (int i = 0; i < spots.n; i++) {
        i64 *r = spots.v + (size_t)i * (size_t)spots.cols, *o = t.v + (size_t)i * 4;
        o[0] = r[0]; o[1] = r[1]; o[2] = r[2];
        o[3] = (i64)arr_get(log, ((size_t)r[0] * (size_t)log.h + (size_t)r[1]) * (size_t)log.w + (size_t)r[2]);
    }
    mem_free(spots.v);
    return t;
}

/* ---- bud masks by hand (buddy/buds/bud_tools.py) ---- */
static int by_double(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }
void engine_seed_buds(const i32 *cells, int h, int w, const u8 *earlier, u8 *buds, EngineBoxes *small, EngineBoxes *not_round) {
    size_t n = (size_t)h * (size_t)w;
    Regions regions = region_props(cells, h, w, true);
    double *areas = NEW(double, regions.n + 1);
    for (int i = 0; i < regions.n; i++) areas[i] = regions.v[i].area;
    if (regions.n) qsort(areas, (size_t)regions.n, sizeof(double), by_double);
    double median = !regions.n ? 0 : regions.n % 2 ? areas[regions.n / 2] : (areas[regions.n / 2 - 1] + areas[regions.n / 2]) / 2;
    double limit = 0.5 * median;
    i32 top = max_label(cells, n);
    u8 *is_small = NEW(u8, (size_t)top + 1);
    for (int i = 0; i < regions.n; i++) {
        Region *r = &regions.v[i];
        EngineBox box = { r->y0, r->x0, r->y1, r->x1 };
        if (r->area < limit) { is_small[r->label] = 1; if (small) PUSH(*small, box); }
        else if ((r->solidity < 0.93 || r->eccentricity > 0.85) && not_round) PUSH(*not_round, box);
    }
    for (size_t i = 0; i < n; i++) {
        u8 v = cells[i] > 0 ? (is_small[cells[i]] ? BUD : BUD_MOTHER) : BUD_BACKGROUND;
        if (earlier && earlier[i] == BUD) v = BUD;
        buds[i] = v;
    }
    mem_free(areas); mem_free(is_small); mem_free(regions.v);
}

typedef struct { i32 label; int count; } Tally;
typedef struct { Tally *v; int n, cap; } Tallies;
static void tally(Tallies *t, i32 label) {
    for (int i = 0; i < t->n; i++) if (t->v[i].label == label) { t->v[i].count++; return; }
    Tally x = { label, 1 };
    PUSH(*t, x);
}
static int by_count(const void *a, const void *b) {                 /* most pixels first, then the lower label */
    const Tally *x = a, *y = b;
    return x->count != y->count ? (y->count > x->count) - (y->count < x->count) : (x->label > y->label) - (x->label < y->label);
}

int engine_link_buds(i32 *cells, const u8 *buds, int h, int w) {
    size_t n = (size_t)h * (size_t)w;
    i32 top = max_label(cells, n);
    /* connected bud pixels per cell, so two touching buds of different cells stay separate buds */
    i32 *key = NEW_RAW(i32, n), *cc = NEW(i32, n);
    int *area = NEW(int, (size_t)top + 1), *mother_area = NEW(int, (size_t)top + 1);
    for (size_t i = 0; i < n; i++) {
        bool bud = buds[i] == BUD;
        key[i] = bud ? cells[i] + 1 : 0;
        if (cells[i] > 0) { area[cells[i]]++; if (!bud) mother_area[cells[i]]++; }
    }
    int count = label_parts(key, 1, h, w, false, cc);
    /* the pixels of each bud, one after the other */
    int *start = NEW(int, (size_t)count + 2), *pixel = NEW_RAW(int, n ? n : 1);
    for (size_t i = 0; i < n; i++) if (cc[i]) start[cc[i] + 1]++;
    for (int k = 1; k <= count + 1; k++) start[k] += start[k - 1];
    int *at = NEW_RAW(int, (size_t)count + 2);
    memcpy(at, start, sizeof(int) * (size_t)(count + 2));
    for (size_t i = 0; i < n; i++) if (cc[i]) pixel[at[cc[i]]++] = (int)i;
    i32 *mother_of = NEW(i32, (size_t)count + 1);
    struct { i32 *v; int n, cap; } own_all = {0};               /* the cells that are part of the bud at hand */
    u8 *mark = NEW(u8, n);
    Regions regions = {0};
    int *region_of = NULL;
    int linked = 0;
    for (int k = 1; k <= count; k++) {
        int size = start[k + 1] - start[k];
        Tallies under = {0};
        for (int j = start[k]; j < start[k + 1]; j++) if (cells[pixel[j]] > 0) tally(&under, cells[pixel[j]]);
        if (under.n) qsort(under.v, (size_t)under.n, sizeof(Tally), by_count);
        /* linked already: the bud carries the label of a cell that also has mother pixels */
        if (under.n && mother_area[under.v[0].label] > size / 2) { mother_of[k] = under.v[0].label; mem_free(under.v); continue; }
        /* the bud: the cells lying mostly inside it, else the painted pixels themselves */
        int first_own = own_all.n;
        for (int i = 0; i < under.n; i++) if ((double)under.v[i].count / area[under.v[i].label] > 0.5) PUSH(own_all, under.v[i].label);
        int n_own = own_all.n - first_own;
        mem_free(under.v);
        struct { int *v; int n, cap; } region = {0};
        if (n_own) {
            if (!region_of) {
                regions = region_props(cells, h, w, false);
                region_of = NEW(int, (size_t)top + 1);
                for (int i = 0; i < regions.n; i++) region_of[regions.v[i].label] = i;
            }
            for (int o = 0; o < n_own; o++) {
                i32 label = own_all.v[first_own + o];
                Region *r = &regions.v[region_of[label]];
                for (int y = r->y0; y < r->y1; y++) for (int x = r->x0; x < r->x1; x++) if (cells[(size_t)y * (size_t)w + (size_t)x] == label) PUSH(region, y * w + x);
            }
        } else for (int j = start[k]; j < start[k + 1]; j++) PUSH(region, pixel[j]);
        for (int j = 0; j < region.n; j++) mark[region.v[j]] = 1;
        /* the cell that touches the bud most along a ring of 1 pixel */
        Tallies ring = {0};
        struct { int *v; int n, cap; } seen = {0};
        static const int dy[4] = { -1, 1, 0, 0 }, dx[4] = { 0, 0, -1, 1 };
        for (int j = 0; j < region.n; j++) {
            int y = region.v[j] / w, x = region.v[j] % w;
            for (int d = 0; d < 4; d++) {
                int yy = y + dy[d], xx = x + dx[d];
                if (yy < 0 || yy >= h || xx < 0 || xx >= w) continue;
                int q = yy * w + xx;
                if (mark[q]) continue;
                mark[q] = 2;
                PUSH(seen, q);
                i32 label = cells[q];
                bool is_own = false;
                for (int o = 0; o < n_own; o++) if (own_all.v[first_own + o] == label) is_own = true;
                if (label > 0 && !is_own) tally(&ring, label);
            }
        }
        for (int j = 0; j < region.n; j++) mark[region.v[j]] = 0;
        for (int j = 0; j < seen.n; j++) mark[seen.v[j]] = 0;
        if (ring.n) {
            qsort(ring.v, (size_t)ring.n, sizeof(Tally), by_count);
            i32 mother = ring.v[0].label;
            /* a bud made of cells must be no larger than its mother (a normal cell is never merged into a smaller neighbour) */
            if (!(n_own && region.n > area[mother])) { mother_of[k] = mother; linked++; }
        }
        own_all.n = first_own;
        mem_free(ring.v); mem_free(seen.v); mem_free(region.v);
    }
    /* merge: the cells of each linked bud get the label of its mother; painted pixels on background join her too */
    i32 *original = NEW_RAW(i32, n);
    memcpy(original, cells, sizeof(i32) * n);
    for (int k = 1; k <= count; k++) {
        i32 mother = mother_of[k];
        if (!mother) continue;
        Tallies under = {0};
        for (int j = start[k]; j < start[k + 1]; j++) if (original[pixel[j]] > 0) tally(&under, original[pixel[j]]);
        for (int i = 0; i < under.n; i++) {
            i32 label = under.v[i].label;
            if (label == mother || !((double)under.v[i].count / area[label] > 0.5)) continue;
            if (!region_of) {
                regions = region_props(original, h, w, false);
                region_of = NEW(int, (size_t)top + 1);
                for (int r = 0; r < regions.n; r++) region_of[regions.v[r].label] = r;
            }
            Region *r = &regions.v[region_of[label]];
            for (int y = r->y0; y < r->y1; y++) for (int x = r->x0; x < r->x1; x++) {
                size_t q = (size_t)y * (size_t)w + (size_t)x;
                if (original[q] == label) cells[q] = mother;
            }
        }
        for (int j = start[k]; j < start[k + 1]; j++) if (original[pixel[j]] == 0) cells[pixel[j]] = mother;
        mem_free(under.v);
    }
    mem_free(key); mem_free(cc); mem_free(area); mem_free(mother_area); mem_free(start); mem_free(pixel); mem_free(at); mem_free(mother_of);
    mem_free(own_all.v); mem_free(mark); mem_free(regions.v); mem_free(region_of); mem_free(original);
    return linked;
}

/* ---- for pipeline.c (engine_internal.h) ---- */
EnginePlan engine_plan(const char *cfg_file, const char *inputdir, const char *outputdir, EngineStep step) {
    return engine_plan_todo(cfg_file, inputdir, outputdir, step, false, NULL);
}
Json *engine_load_config(const char *cfg_file, const char *inputdir, const char *outputdir) { return load_config(cfg_file, inputdir, outputdir); }
Config engine_validate(const Json *cfg) { return validate(cfg); }
Json *engine_preset(const char *organism) { return organism ? preset_of(organism) : parse(PRESET_NUCLEUS); }
Json *engine_step_settings(const Config *c, EngineStep step) { return step_settings(c, step); }
char *engine_stem_of(const char *file_name) { return stem_of(file_name); }
