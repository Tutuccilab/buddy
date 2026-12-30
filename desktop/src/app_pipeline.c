/* app_pipeline.c - the "buddy pipeline" panel: Pipeline | Config. Runs the steps through engine.h, in the background,
   with a progress bar, the time estimate the engine reports, a log and "Stop after this image". */
#include <stdio.h>
#include <stdlib.h>
#include "app.h"
#include "reel.h"

static const char *const STEP_BUTTON[] = { "1  Read images", "2  Segment cells + nuclei", "3  Spots + buds + counts", "5  Reassign spots" };
static const char *const STEP_NAME[] = { "Read images", "Segment cells + nuclei", "Spots + buds + counts", "Reassign spots" };
#define STUCK_AFTER 180            /* seconds in one "waiting" message after which the status line says it is probably stuck */

static struct {
    char step_status[STEP_COUNT][300], status[700];
    bool status_bad, running, stop_asked;
    EngineStep step;
    EngineStep chain[4];
    int chained;
    bool progress;
    double done, total, per_unit, since;
    char waiting[400];
    double waiting_since;
    struct { char **v; int n, cap; } log;
    char counted_for[2048];
    int images, images_done[STEP_COUNT];       /* of the output folder */
    bool failed[STEP_COUNT];
    double line_time;                          /* the newest lines of the log are lit for a moment */
    int line_first;
    EnginePlan plan;
    int todo, steps;                           /* images of this step; steps of this run (1, or 3 for Run 1-3) */
    double started, end;                       /* of this step; end: when the last estimate says it is done, 0: not known */
    double shown_end;                          /* the whole run; follows the estimates slowly, so that the time left runs down evenly */
    double shown_t, run_started;
    int shown_left;
    int left_out;                              /* files of the input folder that step 1 could not use */
    double megapixels;                         /* of an image of this run; 0: not known yet */
    double pace;                               /* larger or smaller images than the last time: how much longer the step before took than was remembered */
} P;

bool pipeline_running(void) { return P.running; }
bool pipeline_busy(void) { return P.running || P.chained; }

static void set_status(bool bad, const char *fmt, ...) PRINTF(2, 3);
static void set_status(bool bad, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vsnprintf(P.status, sizeof P.status, fmt, a);
    va_end(a);
    P.status_bad = bad;
}
static void format_seconds(char out[32], double s) {
    if (s < 60) snprintf(out, 32, "%d s", MAX(1, (int)(s + 0.5)));
    else if (s < 3600) snprintf(out, 32, "%d min", (int)(s / 60 + 0.5));
    else snprintf(out, 32, "%.1f h", s / 3600);
}

/* ---- the time left: from the estimate of the engine (images done now and earlier in this folder), else from how long an
   image took the last time on this computer (per megapixel: "step_seconds_per_megapixel" in the settings) ---- */
static double seconds_before(EngineStep step) {              /* per megapixel; 0: not known */
    const Json *l = viewer_setting("step_seconds_per_megapixel");
    return l && l->type == J_LIST && (int)step < l->n ? json_num(l->v[step], 0) : 0;
}
static double expected(EngineStep step) { return seconds_before(step) * P.megapixels * (P.pace > 0 ? P.pace : 1); }       /* for an image of this run; 0: not known */
static void remember_seconds(EngineStep step, double seconds) {
    if (P.megapixels <= 0) return;
    seconds /= P.megapixels;
    double old = seconds_before(step);
    if (old > 0) P.pace = CLAMP(seconds / old, 0.1, 20);
    double v[STEP_COUNT];
    for (int i = 0; i < STEP_COUNT; i++) v[i] = i == (int)step ? seconds : seconds_before((EngineStep)i);
    Json *l = json_list();
    for (int i = 0; i < STEP_COUNT; i++) json_push(l, json_float(v[i]));
    viewer_setting_set("step_seconds_per_megapixel", l);
}
/* "about 40 s left", in round numbers that only go down (unless the estimate was far off); false: nothing to say */
static bool time_left(char *out, size_t cap) {
    if (!P.running || !P.end) { P.shown_end = 0; return false; }
    double t = now(), end = MAX(P.end, t);
    for (int i = 0; i < P.chained; i++) {
        double s = expected(P.chain[i]);
        if (s <= 0) { P.shown_end = 0; return false; }
        end += s * P.todo;
    }
    if (!P.shown_end) { P.shown_end = end; P.shown_left = 1 << 30; }
    else P.shown_end += (end - P.shown_end) * MIN((t - P.shown_t) / 2.5, 1);
    P.shown_t = t;
    double left = P.shown_end - t;
    int unit = left < 20 ? 5 : left < 100 ? 10 : left < 3600 ? 60 : 1800, round = MAX((int)(left / unit + 0.5), 1) * unit;
    if (round > P.shown_left && left < P.shown_left * 1.3 + 5) round = P.shown_left;
    P.shown_left = round;
    if (t > P.end + 0.15 * (P.end - P.started) + 5 && !P.chained) snprintf(out, cap, "taking a little longer");
    else if (left < 3) snprintf(out, cap, "almost done");
    else if (round < 100) snprintf(out, cap, "about %d s left", round);
    else if (round < 3600) snprintf(out, cap, "about %d min left", (round + 30) / 60);
    else snprintf(out, cap, "about %.1f h left", round / 3600.0);
    return true;
}
/* how far the running step is, 0..1; within an image by the time (never beyond 95 % of it) */
static double step_fraction(void) {
    if (!P.progress) return 0;
    double part = P.running && P.per_unit > 0 ? MIN((now() - P.since) / P.per_unit, 0.95) : 0;
    return (P.done + (P.done < P.total ? part : 0)) / P.total;
}
/* on the taskbar: the whole run. The steps count for about the time they take */
static void show_taskbar(void) {
    static const double weight[] = { 0.12, 0.23, 0.65, 1 };
    if (!P.running) { plat_progress(-1); return; }
    double f = step_fraction();
    if (P.steps == 3 && P.step <= STEP_SPOTS) {
        double before = 0;
        for (int i = 0; i < (int)P.step; i++) before += weight[i];
        f = before + weight[P.step] * f;
    }
    plat_progress(f);
}
double pipeline_run_seconds(void) { return P.run_started ? now() - P.run_started : 0; }

void pipeline_log(const char *line) {
    if (now() - P.line_time > 0.25) P.line_first = P.log.n;
    P.line_time = now();
    for (const char *p = line; *p;) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (P.log.n >= 4000) {                               /* keep the newest half */
            for (int i = 0; i < 2000; i++) mem_free(P.log.v[i]);
            memmove(P.log.v, P.log.v + 2000, sizeof(char *) * 2000);
            P.log.n = 2000;
            P.line_first = MAX(P.line_first - 2000, 0);
        }
        char stamp[32];
        time_stamp(stamp, "%H:%M:%S");
        char *text = str_fmt("%s  %.*s", stamp, (int)n, p);
        PUSH(P.log, text);
        p += n + (e ? 1 : 0);
    }
    ui_scroll_to_end("pipeline log");
}

/* how many images each step has done, shown under the buttons */
static void show_done(void) {
    Guard g;
    int done[STEP_COUNT] = {0};
    volatile int n = 0;
    if (TRY(&g)) { n = engine_done_counts(A.outputdir, done); guard_ok(&g); }
    P.images = n;
    memcpy(P.images_done, done, sizeof done);
    for (int s = 0; s < 3; s++) {
        if (P.running && P.step == (EngineStep)s) continue;
        if (n) snprintf(P.step_status[s], sizeof P.step_status[s], "%d of %d image(s) done%s", done[s], (int)n, s == 0 && P.left_out ? P.left_out == 1 ? ", 1 file left out (see the log)" : ", some files left out (see the log)" : "");
        else if (!strstr(P.step_status[s], "nothing to do")) P.step_status[s][0] = 0;
    }
    snprintf(P.counted_for, sizeof P.counted_for, "%s", A.outputdir);
}

static void run_step(EngineStep step);
static void continue_chain(void) {                         /* the next step, or after the last one the result */
    if (P.chained && !P.stop_asked) {
        EngineStep next = P.chain[0];
        memmove(P.chain, P.chain + 1, sizeof(EngineStep) * (size_t)--P.chained);
        run_step(next);
    } else { P.chained = 0; review_show_result(live_image()); }
}
static void start_now(void *ctx) {
    bool overwrite = ctx != NULL;
    EngineStep step = P.step;
    int todo = P.plan.n_new + (overwrite ? P.plan.n_changed : 0);
    if (step == STEP_READ) {
        P.left_out = P.plan.n_left_out;
        if (P.plan.left_out) app_toast(true, "Left out: %.300s", P.plan.left_out);
        mem_free(P.plan.left_out);
        P.plan.left_out = NULL;
    }
    if (P.plan.text) pipeline_log(P.plan.text);
    mem_free(P.plan.text);
    P.plan.text = NULL;
    if (!todo) {
        snprintf(P.step_status[step], sizeof P.step_status[step], "%s: nothing to do", STEP_NAME[step]);
        continue_chain();
        return;
    }
    /* a step needs a lot of memory: the open image is closed first (as the plugin does) */
    viewer_clear(A.viewer);
    Guard g;
    if (TRY(&g)) {
        engine_start(A.cfg_file, A.inputdir, A.outputdir, step, overwrite, app_engine_notify(), NULL);
        guard_ok(&g);
    } else {
        set_status(true, "Cannot start: %.500s", g.message);
        app_error("The step cannot start", g.message);
        P.chained = 0;
        return;
    }
    P.running = true; P.stop_asked = false; P.progress = false; P.waiting[0] = 0;
    P.todo = todo; P.started = now();
    P.end = expected(step) > 0 ? P.started + expected(step) * todo : 0;
    P.failed[step] = false;
    live_start();
    reel_step(P.steps - 1 - P.chained, P.steps, todo, step);
    P.done = 0; P.total = 1;
    set_status(false, "%s: %d image(s)", STEP_NAME[step], todo);
}
static void overwrite_answer(int button, void *ctx) {
    (void)ctx;
    app_leave_image(start_now, button == 0 ? &P : NULL);
}
static void run_step(EngineStep step) {
    const char *problem = !file_exists(A.cfg_file) || dir_exists(A.cfg_file) ? "choose a config file first"
                        : !A.inputdir[0] ? "choose the input folder first" : !A.outputdir[0] ? "choose the output folder first" : NULL;
    if (problem) { set_status(true, "Cannot start: %s", problem); P.chained = 0; return; }
    Guard g;
    if (TRY(&g)) {
        make_dirs(A.outputdir);
        EnginePlan plan = engine_plan(A.cfg_file, A.inputdir, A.outputdir, step);
        guard_ok(&g);
        mem_free(P.plan.text);
        P.plan = plan;
    } else {
        set_status(true, "Cannot start: %.500s", g.message);
        P.chained = 0;
        return;
    }
    P.step = step;
    if (P.plan.ask) dialog_message("buddy pipeline: already processed", P.plan.text, NULL, "Yes|No", overwrite_answer, NULL);
    else app_leave_image(start_now, P.plan.overwrite ? &P : NULL);
}
static void run(EngineStep step, bool all) {
    P.stop_asked = false;
    P.chained = 0;
    P.steps = all ? 3 : 1;
    P.run_started = now();
    P.pace = 1; P.megapixels = 0;
    if (all) { P.chain[0] = STEP_SEGMENT; P.chain[1] = STEP_SPOTS; P.chained = 2; }
    run_step(step);
}

/* the end of the step. The engine starts from a guess when this folder has no earlier images. What this computer needed the
   last time is nearer, and soon the pace of this run: that memory counts as one image, every image done now as another */
static void estimate(void) {
    double before = expected(P.step), images = (double)P.todo * P.done / P.total, spent = P.since - P.started;
    double each = before > 0 ? (before + spent) / (1 + images) : images >= 1 ? spent / images : 0;
    if (each > 0) P.end = P.since + each * MAX(P.todo - images, 0);
    else P.end = 0;                                         /* the first image on this computer: any time would be a guess */
    P.per_unit = P.end > P.since ? (P.end - P.since) / MAX(P.total - P.done, 1) : 0;
}
void pipeline_image_size(double megapixels) {
    bool first = P.megapixels <= 0;
    P.megapixels = megapixels;
    if (first && P.running && P.progress) estimate();
}

void pipeline_event(const EngineEvent *e) {
    if (e->kind != ENGINE_WAITING) P.waiting[0] = 0;
    live_event(e);
    switch (e->kind) {
    case ENGINE_PROGRESS: {
        P.progress = true; P.done = e->done; P.total = MAX(e->total, 1);
        P.since = now();
        estimate();
        /* the engine's own time ("... · about 2 min left") is left out: one estimate, under the bar */
        const char *dot = strstr(e->text, " \xc2\xb7 ");
        snprintf(P.step_status[e->step], sizeof P.step_status[e->step], "%.*s", dot ? (int)(dot - e->text) : (int)strlen(e->text), e->text);
        break;
    }
    case ENGINE_STATUS: case ENGINE_DETAIL: set_status(false, "%s", e->text); break;
    case ENGINE_WAITING:
        snprintf(P.waiting, sizeof P.waiting, "%s", e->text);
        P.waiting_since = now();
        set_status(false, "%s", e->text);
        break;
    case ENGINE_FINISHED:
        P.running = false;
        if (P.progress && e->failed >= 0 && !P.stop_asked) P.done = P.total;
        set_status(e->failed != 0, "%s", e->text);
        P.failed[e->step] = e->failed != 0;
        if (!e->failed && !P.stop_asked && P.todo > 0) remember_seconds(e->step, (now() - P.started) / P.todo);
        show_done();
        review_results_changed();
        reel_end(e->step);
        if (e->failed < 0) { P.chained = 0; app_error("The step stopped with an error", e->text); }
        else continue_chain();
        if (!P.running) { plat_attention(); show_taskbar(); }
        break;
    }
    ui_refresh();
}
void pipeline_tick(void) {
    show_taskbar();
    if (!P.waiting[0]) return;
    char t[32];
    double waited = now() - P.waiting_since;
    format_seconds(t, waited);
    if (waited > STUCK_AFTER) set_status(true, "%s: still waiting after %s - this is probably stuck. Close the program, start it again and run the step on its own.", P.waiting, t);
    else set_status(false, "%s (%s so far)", P.waiting, t);
}

void pipeline_run_all(void) { run(STEP_READ, true); }
void pipeline_open_review(void) { A.panel = 2; A.sub[2] = 0; review_check(); }
static void open_output(void) { if (dir_exists(A.outputdir)) plat_open_folder(A.outputdir); }

/* "bud_classification": {"enabled": ...} of the chosen config file, shown and changed right in this panel: with it off
   step 3 predicts no buds and no cell gets a cell-cycle phase beyond G1 */
static struct { char file[2048]; i64 time; bool known, enabled; } B;
static void bud_setting_read(void) {
    i64 t = A.cfg_file[0] && !dir_exists(A.cfg_file) ? plat_file_time(A.cfg_file) : 0;
    if (!strcmp(B.file, A.cfg_file) && t == B.time) return;
    snprintf(B.file, sizeof B.file, "%s", A.cfg_file);
    B.time = t; B.known = false;
    if (!t) return;
    Guard g;
    if (TRY(&g)) {
        Json *c = json_load(A.cfg_file);
        B.enabled = json_true(json_get(json_get(c, "bud_classification"), "enabled"), true);
        B.known = c->type == J_DICT;
        guard_ok(&g);
    }
}
static void bud_setting_write(bool enabled) {
    Guard g;
    if (TRY(&g)) {
        Json *c = json_load(A.cfg_file);
        Json *bud = json_get(c, "bud_classification");
        if (!bud || bud->type != J_DICT) { json_set(c, "bud_classification", json_dict()); bud = json_get(c, "bud_classification"); }
        json_set(bud, "enabled", json_bool(enabled));
        char *text = json_dump(c, 1, false);
        file_write(A.cfg_file, text, strlen(text));
        guard_ok(&g);
        set_status(false, "Bud prediction switched %s in %s", enabled ? "on" : "off", path_name(A.cfg_file));
    } else set_status(true, "Could not change %s: %s", path_name(A.cfg_file), g.message);
    B.file[0] = 0;                                              /* read again */
}

/* at the right end of a step's button: done for all images (check mark), at work, waiting for its turn, failed */
static void step_sign(Rect b, int step, bool busy) {
    double cx = b.x + b.w - S(15), cy = b.y + b.h / 2.0, k = ui_scale;
    bool queued = false;
    for (int i = 0; busy && i < P.chained; i++) queued |= (int)P.chain[i] == step;
    bool done = step < 3 && P.images > 0 && P.images_done[step] >= P.images && !(busy && (int)P.step == step) && !queued;
    ui_push_id("step sign", step);
    double t = ui_ease(ui_id("done"), done, 0.35);
    ui_pop_id();
    if (busy && (int)P.step == step) ui_spinner(cx, cy, 6 * k, T.accent_hover);
    else if (queued) for (int i = -1; i <= 1; i++) draw_disc(cx + 5 * k * i, cy, 1.6 * k, T.text_dim);
    else if (P.failed[step]) { draw_line(cx - 4 * k, cy - 4 * k, cx + 4 * k, cy + 4 * k, 1.8 * k, T.error); draw_line(cx - 4 * k, cy + 4 * k, cx + 4 * k, cy - 4 * k, 1.8 * k, T.error); }
    else if (done) ui_tick(cx, cy, 16 * k, t, T.ok);
    if (busy && (int)P.step == step) {                          /* the step at work stands out from the ones that cannot be pressed now */
        draw_round_frame(b, S(6), 1, T.accent);
        draw_text_in(rect_inset(b, S(6)), STEP_BUTTON[step], FONT_NORMAL, T.text, ALIGN_LEFT);
    }
}

static void pipeline_tab(Rect r) {
    bool busy = P.running;
    Rect col = ui_scroll_begin("pipeline tab", r);
    if (app_path_row(&col, "config file", A.cfg_file, sizeof A.cfg_file, PICK_OPEN, ".json", "Choose a config file")) {
        app_set_config(A.cfg_file);
        if (file_exists(A.cfg_file) && !dir_exists(A.cfg_file)) set_status(false, "Config: %s", path_name(A.cfg_file));
    }
    app_path_row(&col, "input folder", A.inputdir, sizeof A.inputdir, PICK_FOLDER, NULL, "Choose the folder with the microscope images");
    app_path_row(&col, "output folder", A.outputdir, sizeof A.outputdir, PICK_FOLDER, NULL, "Choose the folder for the results");
    {   /* the folder with the networks; empty = the folder "models" next to the program. Remembered, not part of the config. */
        static bool edited;
        if (app_path_row(&col, "models folder", A.models, sizeof A.models, PICK_FOLDER, NULL, "Choose the folder with the models")) edited = true;
        if (edited && !ui_typing()) { edited = false; app_models_changed(); }
    }
    if (strcmp(P.counted_for, A.outputdir) && !ui_typing()) show_done();
    Rect row = cut_top(&col, ROW);
    if (ui_button(cut_left(&row, S(170)), "Create config file\xe2\x80\xa6", busy ? UI_DISABLED : 0)) { A.sub[0] = 1; if (!A.form.save_path[0]) config_defaults(); }
    cut_left(&row, GAP);
    Rect of = cut_left(&row, S(150));
    if (ui_button(of, "Open output folder", dir_exists(A.outputdir) ? 0 : UI_DISABLED)) open_output();
    ui_tooltip(of, "Show the results in the file manager");
    cut_top(&col, S(4));
    ui_heading(&col, "Steps");
    for (int s = 0; s < 5; s++) {
        Rect b = cut_top(&col, ROW);
        if (s == 3) {
            if (ui_button(b, "4  Check and correct", (busy ? UI_DISABLED : 0) | UI_LEFT)) pipeline_open_review();
            ui_tooltip(b, "Opens the images in the Correct images panel (previous / save / save + next / skip)");
            cut_top(&col, S(6));
            continue;
        }
        int step = s < 3 ? s : STEP_REASSIGN;
        if (ui_button(b, STEP_BUTTON[step], (busy ? UI_DISABLED : 0) | UI_LEFT)) run((EngineStep)step, false);
        step_sign(b, step, busy);
        if (P.step_status[step][0]) {
            Rect st = cut_top(&col, S(20));
            draw_text_in(rect(st.x + S(8), st.y, st.w - S(8), st.h), P.step_status[step], FONT_SMALL, busy && P.step == (EngineStep)step ? T.text : T.text_dim, ALIGN_LEFT);
        } else cut_top(&col, S(6));
    }
    cut_top(&col, S(2));
    bud_setting_read();
    if (B.known) {
        Rect br = cut_top(&col, ROW);
        bool on = B.enabled;
        if (ui_check(br, "predict buds with the bud model (in step 3)", &on, busy ? UI_DISABLED : 0)) bud_setting_write(on);
        ui_tooltip(br, "\"bud_classification\": \"enabled\" in the config file. Needed for the bud masks, the mother-bud pairs and the cell-cycle phases S, G2 and M.");
        if (!B.enabled) app_note(&col, "Bud prediction is OFF in this config: step 3 predicts no buds, and the cell-cycle phases stay G1 or unknown. "
                                       "Tick the box and run step 3 again, or annotate the buds by hand in Correct images.", true);
    }
    Rect all = cut_top(&col, ROW);
    if (ui_button(all, "Run 1-3  (read, segment, spots + buds + counts)", (busy ? UI_DISABLED : 0) | UI_PRIMARY)) run(STEP_READ, true);
    cut_top(&col, S(10));
    ui_progress(cut_top(&col, S(16)), step_fraction(), busy, NULL);
    cut_top(&col, S(8));
    row = cut_top(&col, ROW);
    if (ui_button(cut_left(&row, S(190)), P.stop_asked && busy ? "Stopping after this image\xe2\x80\xa6" : "Stop after this image", busy && !P.stop_asked ? 0 : UI_DISABLED)) {
        engine_stop_after_image();
        P.stop_asked = true;
    }
    char left[64];
    if (time_left(left, sizeof left)) draw_text_in(row, left, FONT_NORMAL, T.text, ALIGN_RIGHT);
    cut_top(&col, GAP);
    if (!P.status[0] && !busy) set_status(false, "%s", file_exists(A.cfg_file) && !dir_exists(A.cfg_file) ? "Ready." : "Choose a config file.");
    app_note(&col, P.status, P.status_bad);
    /* The log: one line with the newest message while all goes well; a click opens it in place, and it opens by itself
       when something went wrong. */
    static bool open, by_itself, known;
    static int had;
    if (!known) { known = true; open = json_true(viewer_setting("log_open"), false); }
    int trouble = P.status_bad + (P.left_out > 0);
    for (int i = 0; i < STEP_COUNT; i++) trouble += P.failed[i];
    if (!P.log.n) trouble = 0;
    if (trouble > had && !open) open = by_itself = true;
    if (!trouble && by_itself) open = by_itself = false;             /* the next run goes well again */
    had = trouble;
    Rect head = cut_top(&col, S(26));
    double wide = ui_ease(ui_id("log open"), open, 0.18);
    if (open) {
        Rect copy = cut_right(&head, S(56));
        if (ui_button(copy, "Copy", P.log.n ? UI_FLAT : UI_FLAT | UI_DISABLED)) {
            Buf b = {0};
            for (int i = 0; i < P.log.n; i++) { buf_str(&b, P.log.v[i]); buf_str(&b, "\n"); }
            plat_clipboard_set(b.v ? b.v : "");
            mem_free(b.v);
        }
    }
    draw_round(head, S(4), T.field);
    if (ui_selectable(head, "log line", false)) { open = !open; by_itself = false; viewer_setting_set("log_open", json_bool(open)); }
    ui_tooltip(head, open ? "Fold the log to one line" : "Show the whole log here");
    viewer_fold_arrow(head.x + S(12), head.y + head.h / 2.0, ui_id("log arrow"), !open);
    draw_text_in(rect(head.x + S(24), head.y, S(30), head.h), "Log", FONT_NORMAL | FONT_BOLD, T.text, ALIGN_LEFT);
    if (wide < 1) {
        double new_line = 1 - ui_smooth(ui_since(P.line_time, 1.6));
        const char *last = P.log.n ? P.log.v[P.log.n - 1] : "what the steps report appears here";
        while (*last == ' ') last++;
        draw_text_in(rect(head.x + S(58), head.y, head.w - S(66), head.h), last, FONT_SMALL,
                     color_alpha(!P.log.n ? T.text_off : strstr(last, "WARNING") ? T.warn : color_mix(T.text_dim, T.text, new_line), 1 - wide), ALIGN_LEFT);
    }
    if (wide <= 0) { ui_scroll_end(col); return; }
    cut_top(&col, S(4));
    int space = r.y + r.h - col.y - S(4);
    Rect box = cut_top(&col, (int)(MAX(space, S(150)) * ui_smooth(wide)));
    draw_round(box, S(4), T.field);
    Rect lines = ui_scroll_begin("pipeline log", rect_inset(box, S(4)));
    Rect clip = clip_now();
    int lh = line_height(FONT_SMALL) + S(2);
    double lit = 1 - ui_smooth(ui_since(P.line_time, 1.6));
    if (!P.log.n) draw_text_in(cut_top(&lines, S(24)), " What the steps report appears here.", FONT_SMALL, T.text_off, ALIGN_LEFT);
    for (int i = 0; i < P.log.n; i++) {
        /* long lines are wrapped: a log that cuts its lines off hides the part that matters */
        bool is_long = text_width(P.log.v[i], FONT_SMALL) > lines.w - S(4);
        int h = is_long ? draw_text_wrap(rect(0, 0, lines.w - S(4), 0), P.log.v[i], FONT_SMALL, 0, false) + S(2) : lh;
        Color c = i >= P.line_first ? color_mix(T.text_dim, T.text, lit) : T.text_dim;
        Rect line = cut_top(&lines, h);
        if (line.y + h < clip.y || line.y > clip.y + clip.h) continue;
        if (is_long) draw_text_wrap(rect(line.x + S(2), line.y + S(1), line.w - S(4), h), P.log.v[i], FONT_SMALL, c, true);
        else draw_text_in(rect(line.x + S(2), line.y, line.w - S(4), line.h), P.log.v[i], FONT_SMALL, c, ALIGN_LEFT);
    }
    ui_scroll_end(lines);
    ui_scroll_end(col);
}

void pipeline_panel(Rect r) {
    static const char *const tabs[] = { "Pipeline", "Config" };
    ui_tabs(cut_top(&r, S(28)), tabs, 2, &A.sub[0]);
    cut_top(&r, S(8));
    Rect p = app_page_begin("pipeline page", A.sub[0], r);
    if (A.sub[0] == 0) pipeline_tab(p); else config_panel(p);
    app_page_end(r);
}
