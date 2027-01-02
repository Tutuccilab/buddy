/* app.c - the window as a whole: the layout, the work done in the background, the dialogs every panel uses. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>
#include "app.h"
#include "figure.h"
#include "cells.h"
#include "check.h"
#include "plots.h"
#include "snake.h"
#include "intro.h"
#include "view3d.h"

App A;
static u32 *pixels;
static int win_w, win_h;
static const char *shot_path;
static int shots;

/* ---- messages from other threads: handled by the window's thread when it wakes up ---- */
typedef enum { MSG_JOB, MSG_ENGINE, MSG_LOG, MSG_PREVIEW } MsgKind;
typedef struct Job { JobFn fn; JobDone done; void *ctx; bool failed; char error[2048]; } Job;
typedef struct { MsgKind kind; Job *job; EngineEvent event; char *text; EnginePreview *preview; } Msg;
static struct { Msg *v; int n, cap; } inbox;               /* malloc, not mem: filled by other threads */
static Mutex *inbox_lock;

static void post(Msg m) {
    mutex_lock(inbox_lock);
    if (inbox.n == inbox.cap) { inbox.cap = inbox.cap ? inbox.cap * 2 : 64; inbox.v = realloc(inbox.v, sizeof(Msg) * (size_t)inbox.cap); }
    if (inbox.v) inbox.v[inbox.n++] = m;
    mutex_unlock(inbox_lock);
    plat_wake();
}
static char *copy_text(const char *s) {
    size_t n = s ? strlen(s) : 0;
    char *c = malloc(n + 1);
    if (c) { memcpy(c, s ? s : "", n); c[n] = 0; }
    return c;
}
static void job_thread(void *arg) {
    Job *j = arg;
    Guard g;
    if (TRY(&g)) { j->fn(j->ctx); guard_ok(&g); }
    else { j->failed = true; memcpy(j->error, g.message, sizeof j->error); }
    Msg m = { .kind = MSG_JOB, .job = j };
    post(m);
}
static double job_since;
void app_job(const char *what, JobFn fn, JobDone done, void *ctx) {
    Job *j = calloc(1, sizeof *j);
    j->fn = fn; j->done = done; j->ctx = ctx;
    if (!A.jobs++) job_since = now();
    app_status("%s", what);
    thread_start(job_thread, j);
}
static void engine_notify(const EngineEvent *e, void *user) {
    (void)user;
    Msg m = { .kind = MSG_ENGINE, .event = *e, .text = copy_text(e->text) };
    m.event.text = NULL;
    post(m);
}
EngineNotify app_engine_notify(void) { return engine_notify; }
static void log_to_window(const char *line) {
    Msg m = { .kind = MSG_LOG, .text = copy_text(line) };
    post(m);
}
static void preview_to_window(EnginePreview *p) {
    Msg m = { .kind = MSG_PREVIEW, .preview = p };
    post(m);
}
static void read_inbox(void) {
    for (;;) {
        mutex_lock(inbox_lock);
        if (!inbox.n) { mutex_unlock(inbox_lock); return; }
        Msg m = inbox.v[0];
        memmove(inbox.v, inbox.v + 1, sizeof(Msg) * (size_t)--inbox.n);
        mutex_unlock(inbox_lock);
        if (m.kind == MSG_JOB) {
            A.jobs--;
            if (!A.jobs) A.status[0] = 0;
            m.job->done(m.job->ctx, m.job->failed ? m.job->error : NULL);
            free(m.job);
        } else if (m.kind == MSG_ENGINE) {
            m.event.text = m.text ? m.text : "";
            pipeline_event(&m.event);
        } else if (m.kind == MSG_PREVIEW) live_take(m.preview);
        else pipeline_log(m.text ? m.text : "");
        free(m.text);
    }
}

/* ---- the folder of the model files -------------------------------------------------------------------------------
   Remembered in the settings twice: as it was chosen, and as the way from the program's folder to it. The second is
   tried first, so that the program and its models can move together (another computer, a USB stick). The folder the
   models were last found in is remembered too: a program moved away from its models folder still finds them. */
static char models_worked[2048];
static void slashes(char *p) { for (; *p; p++) if (*p == '\\') *p = '/'; }
/* the way from folder `from` to `to`, NULL when there is none (another drive) */
static char *way_between(const char *from, const char *to) {
    char *a = str_dup(from), *b = str_dup(to);
    slashes(a); slashes(b);
    size_t la = strlen(a), lb = strlen(b);
    while (la > 1 && a[la - 1] == '/') a[--la] = 0;
    while (lb > 1 && b[lb - 1] == '/') b[--lb] = 0;
    size_t same = 0, i = 0;
    for (;; i++) {                                           /* the folders both paths start with */
        bool end_a = !a[i] || a[i] == '/', end_b = !b[i] || b[i] == '/';
        if (end_a && end_b) { same = i; if (!a[i] || !b[i]) break; continue; }
        if (end_a || end_b || a[i] != b[i]) break;
    }
    if (same == 0 && a[0] != '/') return NULL;               /* nothing in common: C: and D: */
    Buf out = {0};
    for (const char *q = a + same; *q; q++) if (*q == '/' && q[1]) buf_add(&out, "../", 3);
    const char *rest = b + same;
    while (*rest == '/') rest++;
    buf_add(&out, rest, strlen(rest));
    if (!out.n) buf_add(&out, ".", 1);
    buf_add(&out, "", 1);
    return out.v;
}
static void models_tell(void) { engine_models_folders(A.models, models_worked); }
void app_models_changed(void) {
    Json *m = json_dict();
    char *exe = exe_dir(), *way = *A.models ? way_between(exe, A.models) : NULL;
    json_set(m, "path", json_str(A.models));
    json_set(m, "from_program", way ? json_str(way) : json_null());
    viewer_setting_set("models_folder", m);
    viewer_settings_save();
    models_tell();
}
static void models_start(void) {
    const Json *m = viewer_setting("models_folder");
    const char *path = json_text(json_get(m, "path"), ""), *way = json_text(json_get(m, "from_program"), "");
    char *exe = exe_dir(), *moved = *way ? path_join(exe, way) : NULL;
    snprintf(A.models, sizeof A.models, "%s", moved && dir_exists(moved) ? moved : path);
    snprintf(models_worked, sizeof models_worked, "%s", json_text(viewer_setting("models_found_in"), ""));
    models_tell();
}
/* once a frame: the folder a model was just found in is kept for the next time */
static void models_watch(void) {
    const char *found = engine_models_found_in();
    char now_in[2048];
    snprintf(now_in, sizeof now_in, "%s", found);
    if (!*now_in || !strcmp(now_in, models_worked) || !dir_exists(now_in)) return;
    snprintf(models_worked, sizeof models_worked, "%s", now_in);
    viewer_setting_set("models_found_in", json_str(models_worked));
    models_tell();
}
static void models_picked(const char *path, void *ctx) {
    (void)ctx;
    snprintf(A.models, sizeof A.models, "%s", path);
    app_models_changed();
    app_status("Models folder: %s. Run the step again.", A.models);
}
static void models_asked(int button, void *ctx) {
    (void)ctx;
    if (button == 0) dialog_pick(PICK_FOLDER, "Choose the folder with the models", *A.models ? A.models : NULL, NULL, models_picked, NULL);
}

void app_error(const char *what, const char *message) {
    if (strstr(message, "The model file ") && strstr(message, " was not found")) {       /* see find_weights in pipeline.c */
        dialog_message(what, message, NULL, "Choose models folder\xe2\x80\xa6|Close", models_asked, NULL);
        return;
    }
    /* a long message: the first line as the text, the rest as details */
    const char *nl = strchr(message, '\n');
    if (nl && strlen(message) > 300) {
        char *first = str_dupn(message, (size_t)(nl - message));
        dialog_message(what, first, nl + 1, "OK", NULL, NULL);
        mem_free(first);
    } else dialog_message(what, message, NULL, "OK", NULL, NULL);
}
void app_status(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vsnprintf(A.status, sizeof A.status, fmt, a);
    va_end(a);
    ui_refresh();
}

/* ---- over the image: a background job is running; something is done ---- */
static struct { char text[300]; bool bad; double since; } toast;
void app_toast(bool bad, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vsnprintf(toast.text, sizeof toast.text, fmt, a);
    va_end(a);
    toast.bad = bad; toast.since = now();
    ui_refresh();
}
static Rect pill(Rect canvas, int w, int y, double alpha) {
    w = MIN(w, canvas.w - S(24));
    Rect p = rect(canvas.x + (canvas.w - w) / 2, y, w, S(34));
    draw_round(p, S(17), color_alpha(0xf0202329, alpha));
    draw_round_frame(p, S(17), 1, color_alpha(T.border_strong, alpha));
    return p;
}
void app_canvas_messages(Rect c) {
    clip_push(c);
    if (A.jobs && A.status[0] && now() - job_since > 0.25) {      /* a job that is done at once needs no sign */
        char text[660], t[16] = "";
        int s = (int)(now() - job_since);
        if (s >= 2) snprintf(t, sizeof t, "   %d s", s);
        snprintf(text, sizeof text, "%s%s", A.status, t);
        double a = ui_smooth(ui_since(job_since + 0.25, 0.2));
        /* as wide as with three digits, so that it does not jump every second */
        Rect p = pill(c, text_width(A.status, FONT_NORMAL) + text_width("   000 s", FONT_NORMAL) + S(56), c.y + S(14) - (int)(S(8) * (1 - a)), a);
        ui_spinner(p.x + S(20), p.y + p.h / 2.0, 6.5 * ui_scale, color_alpha(T.accent_hover, a));
        draw_text_in(rect(p.x + S(38), p.y, p.w - S(50), p.h), text, FONT_NORMAL, color_alpha(T.text, a), ALIGN_LEFT);
    } else if (A.jobs) ui_ticking();
    double age = now() - toast.since, stay = toast.bad ? 6 : 3;
    if (toast.text[0] && age < stay + (ui_motion ? 0.3 : 0)) {
        double in = ui_since(toast.since, 0.3), a = ui_smooth(in) * (ui_motion ? CLAMP((stay + 0.3 - age) / 0.3, 0, 1) : 1);
        Rect p = pill(c, text_width(toast.text, FONT_NORMAL) + S(56), c.y + c.h - S(34) - S(16) + (int)(S(14) * (1 - ui_spring(in))), a);
        double cx = p.x + S(20), cy = p.y + p.h / 2.0, r = 8 * ui_scale;
        draw_disc(cx, cy, r, color_alpha(toast.bad ? T.error : T.ok, a));
        if (toast.bad) { draw_line(cx, cy - r * 0.5, cx, cy + r * 0.1, 1.8 * ui_scale, 0xff101215); draw_disc(cx, cy + r * 0.5, 1.1 * ui_scale, 0xff101215); }
        else ui_tick(cx, cy, 2 * r * 0.9, ui_since(toast.since + 0.12, 0.3), color_alpha(0xff101215, a));
        draw_text_in(rect(p.x + S(38), p.y, p.w - S(50), p.h), toast.text, FONT_NORMAL, color_alpha(T.text, a), ALIGN_LEFT);
        if (age > stay) ui_moving(); else ui_wake_in(stay - age);
    }
    clip_pop();
}
static struct { double t; Rect r; } page[4];
static int pages;
Rect app_page_begin(const char *name, int which, Rect r) {
    static struct { Id id; int page; double since; } seen[8];
    Id id = ui_id(name);
    int i = 0;
    while (i < COUNT(seen) - 1 && seen[i].id && seen[i].id != id) i++;
    if (seen[i].id != id) { seen[i].id = id; seen[i].page = which; seen[i].since = 0; }
    if (seen[i].page != which) { seen[i].page = which; seen[i].since = ui_time(); }
    double t = ui_smooth(ui_since(seen[i].since, 0.2));
    if (pages < COUNT(page)) { page[pages].t = t; page[pages].r = r; }
    pages++;
    clip_push(r);
    return rect(r.x, r.y + (int)(S(10) * (1 - t) + 0.5), r.w, r.h);
}
void app_page_end(Rect r) {
    clip_pop();
    if (--pages < COUNT(page) && page[pages].t < 1) draw_rect(r, color_alpha(T.panel, 1 - page[pages].t));
}

/* ---- rows of a form ---- */
Rect app_field(Rect *col, const char *label) {
    Rect row = cut_top(col, ROW);
    cut_top(col, GAP);
    Rect l = cut_left(&row, S(128));
    const char *hash = strstr(label, "##");                     /* "text##id" as for buttons */
    char shown[128];
    snprintf(shown, sizeof shown, "%.*s", hash ? (int)(hash - label) : 127, label);
    draw_text_in(rect(l.x, l.y, l.w - S(6), l.h), shown, FONT_NORMAL, T.text_dim, ALIGN_LEFT);
    if (text_width(shown, FONT_NORMAL) > l.w - S(6)) ui_tooltip(l, shown);
    return row;
}
static struct { char *buf; int cap; bool changed; } picked;
static void pick_done(const char *path, void *ctx) {
    (void)ctx;
    if (!picked.buf) return;
    snprintf(picked.buf, (size_t)picked.cap, "%s", path);
    picked.changed = true;
}
bool app_path_row(Rect *col, const char *label, char *buf, int cap, PickMode mode, const char *ext, const char *title) {
    Rect row = app_field(col, label);
    bool changed = false;
    ui_push_id(label, 0);
    Rect browse = cut_right(&row, S(34));
    cut_right(&row, S(4));
    if (ui_text(row, "path", buf, cap, 0)) changed = true;
    if (!ui_typing() && *buf) ui_tooltip(row, buf);
    if (ui_button(browse, "\xe2\x80\xa6##browse", 0)) {
        picked.buf = buf; picked.cap = cap; picked.changed = false;
        dialog_pick(mode, title, *buf ? buf : (*A.cfg_file ? A.cfg_file : NULL), ext, pick_done, NULL);
    }
    ui_tooltip(browse, mode == PICK_FOLDER ? "Choose a folder" : "Choose a file");
    ui_pop_id();
    if (picked.changed && picked.buf == buf) { picked.changed = false; picked.buf = NULL; changed = true; }
    return changed;
}
void app_note(Rect *col, const char *text, bool bad) {
    if (!text || !*text) return;
    ui_wrap(col, text, bad ? T.error : T.text_dim);
    cut_top(col, GAP);
}

/* a config file was chosen in one of the panels */
void app_set_config(const char *path) {
    if (path != A.cfg_file) snprintf(A.cfg_file, sizeof A.cfg_file, "%s", path);
    if (!file_exists(A.cfg_file) || dir_exists(A.cfg_file)) return;
    Guard g;
    if (TRY(&g)) {
        Json *cfg = json_load(A.cfg_file);
        char *full = path_full(A.cfg_file), *dir = path_dir(full);
        static const char *const keys[2] = { "inputdir", "outputdir" };
        char *out[2] = { A.inputdir, A.outputdir };
        for (int i = 0; i < 2; i++) {
            const char *v = json_text(json_get(cfg, keys[i]), "");
            if (!*v) continue;
            char *joined = path_is_abs(v) ? str_dup(v) : path_join(dir, v), *abs = path_full(joined);
            snprintf(out[i], sizeof A.inputdir, "%s", abs);
        }
        guard_ok(&g);
        config_load(A.cfg_file, true);
    } else {
        app_status("Cannot read %s", path_name(A.cfg_file));
        app_error("The config file could not be read", g.message);
    }
}

/* ---- leaving an image with unsaved corrections ---- */
static struct { void (*go)(void *); void *ctx; } leaving;
static void leave_answer(int button, void *ctx) {
    (void)ctx;
    if (button == 0) review_save(leaving.go, leaving.ctx);
    else if (button == 1) leaving.go(leaving.ctx);
}
void app_leave_image(void (*go)(void *ctx), void *ctx) {
    if (!review_unsaved()) { go(ctx); return; }
    leaving.go = go; leaving.ctx = ctx;
    dialog_message("Unsaved corrections", "The masks of this image were changed and not saved yet.\n\nSave them first?", NULL,
                   "Save|Discard|Cancel", leave_answer, NULL);
}
static void quit_now(void *ctx) { (void)ctx; A.quit = true; }
static void quit_answer(int button, void *ctx) { (void)ctx; if (button == 0) app_leave_image(quit_now, NULL); }
static void want_quit(void) {
    if (dialog_open()) return;
    if (pipeline_running())
        dialog_message("A step is running", "The pipeline is still working. Closing the program stops it in the middle of an image.\n\nClose anyway?", NULL,
                       "Close|Keep running", quit_answer, NULL);
    else app_leave_image(quit_now, NULL);
}

/* ---- the frame ---- */
static void save_ppm(void) {
    if (!shot_path) return;
    char *path = NULL;
    if (shots++) {
        const char *dot = strrchr(shot_path, '.');
        path = dot ? str_fmt("%.*s_%d%s", (int)(dot - shot_path), shot_path, shots, dot) : str_fmt("%s_%d", shot_path, shots);
    } else path = str_dup(shot_path);
    FILE *f = fopen(path, "wb");
    if (f) {
        fprintf(f, "P6\n%d %d\n255\n", win_w, win_h);
        u8 *row = malloc(3 * (size_t)win_w);
        for (int y = 0; y < win_h && row; y++) {
            for (int x = 0; x < win_w; x++) { u32 p = pixels[(size_t)y * (size_t)win_w + (size_t)x]; row[3 * x] = (u8)(p >> 16); row[3 * x + 1] = (u8)(p >> 8); row[3 * x + 2] = (u8)p; }
            fwrite(row, 1, 3 * (size_t)win_w, f);
        }
        free(row);
        fclose(f);
    }
    mem_free(path);
}

static void left_dock(Rect r) {
    draw_rect(r, T.panel);
    Rect in = rect_inset(r, S(10));
    draw_text_in(cut_top(&in, S(22)), "Layer", FONT_SMALL, T.text_off, ALIGN_LEFT);
    Rect controls = in;
    int list_h = MAX(in.h - S(240), MIN(S(120), in.h / 2));      /* the controls need about 210, the list gets the rest */
    Rect list = cut_bottom(&in, list_h);
    review_channel_buttons(&list);
    draw_text_in(cut_bottom(&in, S(24)), "Layers", FONT_SMALL, T.text_off, ALIGN_LEFT);
    cut_bottom(&in, S(6));
    controls.h = in.h;
    Rect col = ui_scroll_begin("layer controls", controls);
    viewer_layer_controls(A.viewer, &col);
    ui_scroll_end(col);
    viewer_layer_list(A.viewer, list);
}
static void right_dock(Rect r) {
    draw_rect(r, T.panel);
    Rect in = rect_inset(r, S(10));
    static const char *const panels[] = { "buddy pipeline", "Spot tuning", "Correct images" };
    ui_tabs(cut_top(&in, S(30)), panels, 3, &A.panel);
    cut_top(&in, S(8));
    Rect p = app_page_begin("panel", A.panel, in);
    if (A.panel != 0) pipeline_away = true;
    if (A.panel == 0) pipeline_panel(p);
    else if (A.panel == 1) tuning_panel(p);
    else review_panel(p);
    app_page_end(in);
}
static void open_folder_picked(const char *path, void *ctx) { (void)ctx; review_open_folder(path); }

static void frame(void) {
    models_watch();
    figure_before_frame(A.viewer);
    plots_before_frame();
    snake_before_frame();
    double game = snake_share();             /* the break: the panels slide out of the window and the image fills it */
    ui_begin(pixels, win_w, win_h);
    Rect win = rect(0, 0, win_w, win_h);
    ui_block(dialog_open() || game > 0);    /* the four parts below cover the whole window; the canvas still holds the last picture, see viewer.c */
    Rect body = win;
    Rect status = cut_bottom(&body, S(24));
    int max_side = MAX((int)(win_w / ui_scale) - 300, 500);
    A.left_w = CLAMP(A.left_w, 220, MAX(max_side - A.right_w, 220));
    A.right_w = CLAMP(A.right_w, 340, MAX(max_side - A.left_w, 340));
    Rect left = cut_left(&body, S(A.left_w)), right = cut_right(&body, S(A.right_w));
    if (game > 0) {
        int l = (int)(left.w * game + 0.5), q = (int)(right.w * game + 0.5);
        left.x -= l; right.x += q; body.x -= l; body.w += l + q;
    }
    bool plots = plots_open();                               /* the image is turned over */
    if (game < 1) {
        if (plots) plots_left(left); else left_dock(left);
        right_dock(right);
        ui_splitter("left splitter", rect(left.x + left.w - S(3), left.y, S(6), left.h), &A.left_w, 220, 520, 1);
        ui_splitter("right splitter", rect(right.x - S(3), right.y, S(6), right.h), &A.right_w, 340, 760, -1);
    }
    Rect dims = cut_bottom(&body, S(34));
    draw_rect(dims, T.window);
    review_tick();
    bool result = review_shows_result();
    if (A.viewer->w > 0 && !pipeline_running() && !result) live_clear();
    /* the counts of the run stay below its result, until the image is opened for corrections */
    Rect sheet = rect(body.x, body.y, body.w, body.h + dims.h);
    if (game > 0) {
        ui_block(dialog_open());
        snake_canvas(body);
        snake_bar(dims);
        app_canvas_messages(body);
        draw_rect(status, 0xff17181c);
        snake_keys();
        ui_block(false);
        dialog_frame(win);
        ui_end();
        return;
    }
    int strip = plots_strip_height();
    if (strip) plots_strip(cut_top(&body, strip));
    int lines = plots || (A.viewer->w > 0 && A.panel != 0) ? 0 : live_caption_height(body);
    if (lines) live_caption(cut_bottom(&body, lines));
    A.viewer->areas = A.panel == 1 && (A.sub[1] == 1 || A.sub[1] == 2);     /* Filter and Detect: an area can be drawn */
    int row = A.panel == 1 && !plots ? check_height(body) : 0;             /* Spot tuning: other images at the same threshold */
    if (row) check_draw(cut_bottom(&body, row));
    view3d_beside_step(pipeline_running());
    if (plots) plots_canvas(body); else viewer_canvas(A.viewer, body);
    Rect line = rect(dims.x + S(12), dims.y + S(4), dims.w - S(24), ROW);
    if (plots) plots_bar(line);
    else { plots_button(cut_left(&line, S(86))); cut_left(&line, S(6)); snake_button(cut_left(&line, S(32))); cut_left(&line, S(10)); viewer_dims(A.viewer, line); }
    plots_turn(sheet);
    app_canvas_messages(body);
    /* the status bar: what is under the mouse on the left, what the program is doing on the right */
    draw_rect(status, 0xff17181c);
    Rect st = rect(status.x + S(10), status.y, status.w - S(20), status.h);
    if (A.status[0]) {
        int w = MIN(text_width(A.status, FONT_SMALL), st.w / 2);
        draw_text_in(cut_right(&st, w), A.status, FONT_SMALL, A.jobs ? T.warn : T.text_dim, ALIGN_LEFT);
        cut_right(&st, S(16));
    }
    if (!plots) draw_text_in(st, A.viewer->status[0] ? A.viewer->status : A.viewer->w ? "wheel: zoom   drag: move   Ctrl+wheel: z" : "", FONT_SMALL,
                 A.viewer->status[0] ? T.text : T.text_off, ALIGN_LEFT);
    /* keys */
    if (ui_key('F', 0)) plots_flip();
    if (ui_key('P', 0)) {                                       /* the Python console, from the image as well */
        if (plots || !console_open()) console_toggle();
        if (!plots) plots_flip();
    }
    if (!plots && ui_key('B', 0)) snake_toggle();
    if (!plots) { viewer_keys(A.viewer); review_keys(); }
    if (ui_key('O', MOD_CTRL)) dialog_pick(PICK_FOLDER, "Open an image folder (with img.json)", A.outputdir, NULL, open_folder_picked, NULL);
    ui_block(false);
    dialog_frame(win);
    ui_end();
}
static void resize(void) {
    int w, h;
    plat_size(&w, &h);
    if (w == win_w && h == win_h && pixels) return;
    win_w = MAX(w, 1); win_h = MAX(h, 1);
    free(pixels);
    pixels = calloc((size_t)win_w * (size_t)win_h, 4);
    if (!pixels) { fprintf(stderr, "not enough memory for the window\n"); exit(1); }
}
/* the program's window, and the start-up animation over it while that plays */
static void whole_frame(void) {
    if (!intro_covers()) frame();
    if (!intro_active()) return;
    intro_draw(pixels, win_w, win_h, ui_scale);
    if (!intro_active()) { frame(); return; }
    if (intro_covers()) {
        draw_target(pixels, win_w, win_h);
        draw_text_in(rect(0, win_h - S(30), win_w - S(14), S(20)), "click or press a key to skip", FONT_SMALL, 0xff5b6470, ALIGN_RIGHT);
    }
}
static void live_redraw(void) { resize(); whole_frame(); plat_present(pixels, win_w, win_h); }

/* which film: the one asked for, or any but the one of last time. -1: none */
static int choose_film(const char *asked) {
    if (asked) { for (int i = 0; i < INTRO_KINDS; i++) if (str_eq(asked, intro_names[i])) return i; return -1; }
    if (shot_path || !json_true(viewer_setting("start_animation"), true)) return -1;
    int last = -1, n = (int)((u32)((u64)time(NULL) * 2654435761u ^ (u64)(now() * 1e6)) >> 7 & 0xffff);
    const char *was = json_text(viewer_setting("last_animation"), "");
    for (int i = 0; i < INTRO_KINDS; i++) if (str_eq(was, intro_names[i])) last = i;
    int k = last < 0 ? n % INTRO_KINDS : (last + 1 + n % (INTRO_KINDS - 1)) % INTRO_KINDS;
    viewer_setting_set("last_animation", json_str(intro_names[k]));
    viewer_settings_save();
    return k;
}

extern const int icon_size;                                 /* icon_data.c: the logo */
extern const u32 icon_argb[];
static void make_icon(void) { plat_icon(icon_argb, icon_size); }

/* ---- --test-run: runs steps 1-3 by itself, opens the result, glides over some cells, writes how long the pictures took
   to buddy_window_timing.txt in the output folder and closes. For measuring on another computer; nothing is overwritten ---- */
static struct { bool on, glint; int stage, cell, code; double since, start, run, last; struct { float *v; int n, cap; } draw[3], gap[3]; } auto_run;
static int by_float(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return (x > y) - (x < y); }
static void auto_frame(double tic, double done) {          /* a picture was drawn; 0: during the run, 1: after it, 2: the 3D view turns */
    if (!auto_run.on || auto_run.stage < 1) return;
    int k = auto_run.stage == 5 ? 2 : auto_run.stage > 1;
    if (auto_run.stage == 4) { auto_run.last = 0; return; }
    PUSH(auto_run.draw[k], (float)((done - tic) * 1000));
    if (auto_run.last && ui_motion_wait() >= 0) PUSH(auto_run.gap[k], (float)((done - auto_run.last) * 1000));
    auto_run.last = ui_motion_wait() >= 0 ? done : 0;
}
static void auto_line(Buf *b, const char *what, float *v, int n) {
    if (!n) return;
    qsort(v, (size_t)n, sizeof *v, by_float);
    buf_fmt(b, "%-46s %6d   median %6.1f   90%% %6.1f   99%% %6.1f   slowest %6.1f ms\n", what, n, v[n / 2], v[n * 9 / 10], v[n * 99 / 100], v[n - 1]);
}
static void auto_write(const char *text) {
    Guard g;
    if (TRY(&g)) { make_dirs(A.outputdir); char *file = path_join(A.outputdir, "buddy_window_timing.txt"); file_write(file, text, strlen(text)); guard_ok(&g); }
    printf("%s", text);
}
static bool auto_step(void) {                              /* true: it did something, the window must be drawn */
    int stage = auto_run.stage, cell = auto_run.cell;
    double t = now() - auto_run.since;
    bool cells = A.viewer->w > 0 && !A.jobs;
    if (auto_run.stage == 0 && t > 1 && !auto_run.glint) { auto_run.stage = 1; auto_run.start = now(); pipeline_run_all(); return true; }
    const char *asks = dialog_open() && !pipeline_running() && !A.jobs ? dialog_text() : NULL;
    if (asks) {                                            /* an error, or a question such as "already processed" */
        char *said = str_fmt("the test run stopped, because the window said:\n%s\n", asks);
        auto_write(said);
        mem_free(said);
        auto_run.code = 2; A.quit = true;
        return true;
    }
    if (auto_run.glint) {                                  /* --test-glint */
        static Buf b;
        bool good = true;
        if (t <= 1) return false;
        if (tuning_test_glint(&b, &good)) { auto_write(b.v); auto_run.code = good ? 0 : 2; A.quit = true; }
        return !A.jobs;
    }
    if (auto_run.stage == 1 && !pipeline_busy() && !dialog_open() && now() - auto_run.start > 0.2) {
        auto_run.run = now() - auto_run.start; auto_run.stage = 2; auto_run.since = now(); auto_run.last = 0;
        pipeline_open_review();
    } else if (auto_run.stage == 2 && cells && t > 1) { auto_run.stage = 3; auto_run.since = 0; A.sub[2] = 2; }
    else if (auto_run.stage == 3 && t > 0.7) {
        const Cells *c = cells_of_view(A.viewer);
        if (c && c->n && auto_run.cell < 12) { cells_choose(A.viewer, c->v[(auto_run.cell++ * 7) % c->n].label, true); auto_run.since = now(); }
        else { auto_run.stage = 4; auto_run.since = now(); view3d_toggle(A.viewer); }
    } else if (auto_run.stage == 4 && (view3d_open() || t > 30)) { auto_run.stage = 5; auto_run.since = now(); auto_run.last = 0; view3d_swing(true); }
    if ((stage == 5 && t > (view3d_open() ? 7 : 0)) || (stage == 2 && t > 60)) {      /* stage, not auto_run.stage: t belongs to it */
        Buf b = {0};
        buf_fmt(&b, "window %d x %d, movement %s\nrun of steps 1-3: %.2f s\n", win_w, win_h, ui_motion ? "on" : "off", auto_run.run);
        auto_line(&b, "during the run: time to draw a picture", auto_run.draw[0].v, auto_run.draw[0].n);
        auto_line(&b, "during the run: time between pictures", auto_run.gap[0].v, auto_run.gap[0].n);
        auto_line(&b, "looking at the result: time to draw a picture", auto_run.draw[1].v, auto_run.draw[1].n);
        auto_line(&b, "looking at the result: time between pictures", auto_run.gap[1].v, auto_run.gap[1].n);
        auto_line(&b, "3D view turning: time to draw a picture", auto_run.draw[2].v, auto_run.draw[2].n);
        auto_line(&b, "3D view turning: time between pictures", auto_run.gap[2].v, auto_run.gap[2].n);
        view3d_report(&b);
        auto_write(b.v);
        mem_free(b.v);
        auto_run.code = 0; A.quit = true;
    }
    return stage != auto_run.stage || cell != auto_run.cell;
}

int app_main(int argc, char **argv) {
    const char *volatile open = NULL, *volatile film = NULL;
    for (int i = 1; i < argc; i++) {
        if (str_eq(argv[i], "--animation") && i + 1 < argc) film = argv[++i];
        else if (str_eq(argv[i], "--test-run")) { auto_run.on = true; auto_run.code = 3; film = "none"; }     /* 3: closed before it was done */
        else if (str_eq(argv[i], "--test-glint")) { auto_run.on = auto_run.glint = true; auto_run.code = 3; film = "none"; }
        else if (str_eq(argv[i], "--screenshot") && i + 1 < argc) shot_path = argv[++i];
        else if (str_eq(argv[i], "--scale") && i + 1 < argc) {
#ifdef _WIN32
            _putenv_s("BUDDY_SCALE", argv[++i]);
#else
            setenv("BUDDY_SCALE", argv[++i], 1);
#endif
        } else if (str_eq(argv[i], "--help") || str_eq(argv[i], "-h")) {
            printf("buddy [config.json | image folder | img.json] [--scale 1.5] [--screenshot file.ppm] [--animation dive|fish|escape|colony|stack|microscope|division|segmentation|\n      count|landscape|burst|cycle|petri|hunt|catch|school|fireworks|chase|lantern|lock|none]\n      [--test-run: runs steps 1-3 of the config, looks at the result, turns it in 3D, writes buddy_window_timing.txt in the output folder and closes;\n       exit code 0: done, 2: an error or a question stopped it (it is in that file), 3: the window was closed]\n      [image --test-glint: Spot tuning, Glint on that image and then \"Try it on other images\"; writes the times to the same file and closes, same exit codes]\n");
            return 0;
        } else if (argv[i][0] != '-' || !argv[i][1]) open = argv[i];
    }
    Guard g;
    /* This guard stays for the whole run. An error that nothing else catches (it should not happen: every action has
       its own guard and shows a dialog) ends up here, so the user at least sees why the program stops. */
    if (!TRY(&g)) { plat_fatal(g.message); return 1; }
    plat_open("buddy", 1440, 860, 1000, 620);
    inbox_lock = mutex_new();
    ui_init(plat_scale());
    make_icon();
    A.viewer = viewer_new();
    A.left_w = 300; A.right_w = 404; A.panel = 0;           /* a new session starts at the pipeline */
    config_defaults();
    log_hook = log_to_window;
    engine_preview = preview_to_window;
    models_start();
    viewer_empty = live_canvas;
    ui_motion = json_true(viewer_setting("movement"), true);
    plat_live_redraw(live_redraw);
    resize();
    if (open) {
        if (str_endsi(open, ".json") && !str_eq(path_name(open), "img.json")) { A.panel = 0; app_set_config(open); }
        else if (str_eq(path_name(open), "img.json")) { char *dir = path_dir(open); review_open_folder(dir); mem_free(dir); }
        else if ((str_endsi(open, ".vsi") || str_endsi(open, ".tif") || str_endsi(open, ".tiff")) && !dir_exists(open)) { A.panel = 1; tuning_open_file(open); }
        else review_open_folder(open);
    }
    int kind = choose_film(film);
    if (kind >= 0) intro_start(kind);
    double shown = 0, cost = 0;                             /* shown: when the last picture was begun, 0: draw the next one at once */
    const double share = 40.0 / CLAMP(cpu_count(), 4, 16);  /* beside a step: a tenth of one core of four, a bit of sixteen */
    bool first = true;
    auto_run.since = now();
    while (!A.quit) {
        PlatEvent e = {0};
        double wake = ui_next_wake();
        if (pipeline_running()) wake = wake < 0 ? 0.5 : MIN(wake, 0.5);
        double gap = ui_motion_wait();
        bool busy = pipeline_running() || A.jobs;
        if (gap >= 0) {
            /* beside the analysis the window draws less often, but never so seldom that movement looks broken */
            if (busy) gap = MAX(gap, CLAMP(cost * share, 1 / 30.0, 1 / 15.0));
            gap = MAX(shown + gap - now(), 0);
            wake = wake < 0 ? gap : MIN(wake, gap);
        }
        bool only_look = false;                              /* the test run looks 20 times a second whether it can go on; that draws nothing */
        if (auto_run.on) {
            if (auto_step()) wake = 0;
            else if (wake < 0 || wake > 0.05) { wake = 0.05; only_look = true; }
        }
        if (intro_active()) wake = 0;
        bool got = first ? false : plat_event(&e, wake < 0 ? -1 : (int)ceil(wake * 1000));
        if (!got && !first && only_look && !A.quit) continue;
        first = false;
        if (got) {
            if (intro_active()) {                                /* a key or a click ends the animation and does nothing else */
                if (e.type == PE_KEY || e.type == PE_DOWN) intro_skip();
                else if (e.type == PE_DROP || e.type == PE_CLOSE) intro_stop();
                if (e.type == PE_KEY || e.type == PE_TEXT || e.type == PE_DOWN || e.type == PE_UP || e.type == PE_WHEEL) e.type = PE_NONE;
            }
            if (e.type == PE_CLOSE) want_quit();
            else if (e.type == PE_RESIZE) resize();
            else if (e.type == PE_WAKE) read_inbox();
            else if (e.type == PE_BLUR) snake_rest();
            else if (e.type == PE_DROP && plat_dropped()) {
                const char *p = plat_dropped();
                if (str_endsi(p, ".json") && !str_eq(path_name(p), "img.json")) { A.panel = 0; app_set_config(p); }
                else if (str_eq(path_name(p), "img.json")) { char *dir = path_dir(p); review_open_folder(dir); mem_free(dir); }
                else if ((str_endsi(p, ".vsi") || str_endsi(p, ".tif") || str_endsi(p, ".tiff")) && !dir_exists(p)) { A.panel = 1; tuning_open_file(p); }
                else review_open_folder(p);
            }
            ui_event(&e);
        }
        read_inbox();                                        /* also when the wake-up itself went missing */
        if (pipeline_running()) pipeline_tick();
        resize();
        if (intro_active() && dialog_open()) intro_stop();       /* there is something to read or answer */
        if (intro_active()) {
            whole_frame();
            plat_present(pixels, win_w, win_h);
            if (!plat_vsync()) { double left = shown + 1 / 60.0 - now(); if (left > 0) sleep_ms((int)(left * 1000)); }
            shown = now();
            first = !intro_active();                             /* the first picture of the program itself comes at once */
            continue;
        }
        double tic = now();
        int frames = !got || e.type == PE_MOVE || e.type == PE_WAKE ? 1 : 2;     /* the second one shows what the first one changed */
        for (int i = 0; i < 4; i++) { frame(); if (i + 1 >= frames && !ui_again()) break; }
        plat_present(pixels, win_w, win_h);
        double done = now();
        shown = tic;
        cost = cost * 0.8 + (done - tic) * 0.2;
        auto_frame(tic, done);
        if (!got && !busy && ui_motion_wait() >= 0 && ui_motion_wait() < 0.02 && plat_vsync() && now() - tic > 0.006) shown = 0;     /* in step with the screen (when it really waited) */
        if (got && e.type == PE_KEY && e.key == KEY_F12) save_ppm();
    }
    viewer_settings_save();
    console_close();
    cancel_requested = 1;
    plat_close();
    return auto_run.code;
}
