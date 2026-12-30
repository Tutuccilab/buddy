/* app_pipeline.c - the "buddy pipeline" panel: Pipeline | Config. Runs the steps through engine.h, in the background,
   with a progress bar, the time estimate the engine reports, a log and "Stop after this image". */
#include <stdio.h>
#include <stdlib.h>
#include "app.h"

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
} P;

bool pipeline_running(void) { return P.running; }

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
        if (n) snprintf(P.step_status[s], sizeof P.step_status[s], "%d of %d image(s) done", done[s], (int)n);
        else if (!strstr(P.step_status[s], "nothing to do")) P.step_status[s][0] = 0;
    }
    snprintf(P.counted_for, sizeof P.counted_for, "%s", A.outputdir);
}

static void run_step(EngineStep step);
static void continue_chain(void) {
    if (P.chained && !P.stop_asked) {
        EngineStep next = P.chain[0];
        memmove(P.chain, P.chain + 1, sizeof(EngineStep) * (size_t)--P.chained);
        run_step(next);
    } else P.chained = 0;
}
static void start_now(void *ctx) {
    bool overwrite = ctx != NULL;
    EngineStep step = P.step;
    int todo = P.plan.n_new + (overwrite ? P.plan.n_changed : 0);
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
    P.failed[step] = false;
    live_start();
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
    if (all) { P.chain[0] = STEP_SEGMENT; P.chain[1] = STEP_SPOTS; P.chained = 2; }
    run_step(step);
}

void pipeline_event(const EngineEvent *e) {
    if (e->kind != ENGINE_WAITING) P.waiting[0] = 0;
    live_event(e);
    switch (e->kind) {
    case ENGINE_PROGRESS: {
        double left = MAX(e->total - e->done, 1);
        P.progress = true; P.done = e->done; P.total = MAX(e->total, 1);
        P.per_unit = e->seconds_left > 0 ? e->seconds_left / left : 0;
        P.since = now();
        snprintf(P.step_status[e->step], sizeof P.step_status[e->step], "%s", e->text);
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
        show_done();
        review_results_changed();
        if (e->failed < 0) { P.chained = 0; app_error("The step stopped with an error", e->text); }
        else continue_chain();
        break;
    }
    ui_refresh();
}
void pipeline_tick(void) {
    if (!P.waiting[0]) return;
    char t[32];
    double waited = now() - P.waiting_since;
    format_seconds(t, waited);
    if (waited > STUCK_AFTER) set_status(true, "%s: still waiting after %s - this is probably stuck. Close the program, start it again and run the step on its own.", P.waiting, t);
    else set_status(false, "%s (%s so far)", P.waiting, t);
}

static void review_go(void *ctx) { (void)ctx; A.panel = 2; A.sub[2] = 0; review_open_experiment(); }
void pipeline_open_review(void) { app_leave_image(review_go, NULL); }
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
            if (ui_button(b, "4  Check and correct", (busy ? UI_DISABLED : 0) | UI_LEFT)) app_leave_image(review_go, NULL);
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
    /* progress: moves within an image by the time estimate (never beyond 95 % of the image) */
    double f = 0;
    if (P.progress) {
        double part = busy && P.per_unit > 0 ? MIN((now() - P.since) / P.per_unit, 0.95) : 0;
        f = (P.done + (P.done < P.total ? part : 0)) / P.total;
    }
    ui_progress(cut_top(&col, S(16)), f, busy, NULL);
    cut_top(&col, S(8));
    row = cut_top(&col, ROW);
    if (ui_button(cut_left(&row, S(190)), P.stop_asked && busy ? "Stopping after this image\xe2\x80\xa6" : "Stop after this image", busy && !P.stop_asked ? 0 : UI_DISABLED)) {
        engine_stop_after_image();
        P.stop_asked = true;
    }
    cut_top(&col, GAP);
    if (!P.status[0] && !busy) set_status(false, "%s", file_exists(A.cfg_file) && !dir_exists(A.cfg_file) ? "Ready." : "Choose a config file.");
    app_note(&col, P.status, P.status_bad);
    /* the log */
    Rect head = cut_top(&col, S(24));
    Rect copy = cut_right(&head, S(56));
    draw_text_in(head, "Log", FONT_NORMAL | FONT_BOLD, T.text, ALIGN_LEFT);
    if (ui_button(copy, "Copy", P.log.n ? UI_FLAT : UI_FLAT | UI_DISABLED)) {
        Buf b = {0};
        for (int i = 0; i < P.log.n; i++) { buf_str(&b, P.log.v[i]); buf_str(&b, "\n"); }
        plat_clipboard_set(b.v ? b.v : "");
        mem_free(b.v);
    }
    cut_top(&col, S(4));
    int space = r.y + r.h - col.y - S(4);
    Rect box = cut_top(&col, MAX(space, S(150)));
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
