/* console.c - Python under the plot. The program itself has no Python: it talks to one that is installed (buddy's own, or any with
   seaborn), which gets the table of all cells, runs the lines and hands its figure back. tools/console.py is the other end.

   Untouched, the lines are those of the plot in view and follow it; once they are edited they are run by hand. */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "plots.h"

extern const char console_py[];
enum { CODE = 16000 };
static struct {
    bool open, follow, read;
    char code[CODE], ran[CODE];
    long ran_version;                                      /* of the conditions, with the last run */
    int ran_w, ran_h;
    double settled;
    /* the picture */
    u32 *px; int w, h;
    char text[6200], python[2048], version[80];
    bool error, missing;
    Rect view;
    double began;
} C = { .follow = true };

/* ---- the thread that talks to Python: one request at a time ---- */
typedef struct { char *request, *cells, *chosen; } Ask;
typedef struct { bool ended, no_python; char *line, *python, *note; } Answer;
static struct { Mutex *lock; Proc *proc; bool busy, stopped, there; Answer a; char files[3][2200]; bool sent; long sent_version; } W;      /* files: the request, the table, the picture */
static char *twin(const char *s) { size_t n = strlen(s) + 1; char *c = malloc(n); memcpy(c, s, n); return c; }

/* where a Python with seaborn may be. The folders of buddy's installer, beside this program and in the home folder; conda; then the PATH.
   Other drives are not searched. */
static void candidates(StrList *l, const char *chosen) {
#ifdef _WIN32
    static const char *const exe = "python.exe", *const env_exe = "python.exe";
#else
    static const char *const exe = "python3", *const env_exe = "bin/python";
#endif
    if (*chosen) PUSH(*l, str_dup(chosen));
    char *home = home_dir(), *dir = exe_dir();
    StrList roots = {0};
    PUSH(roots, path_join(home, "buddy-app"));
    for (int up = 0; up < 8; up++) {                           /* beside the program, and beside the folders it is in, up to its drive */
        PUSH(roots, path_join(dir, "buddy-app"));
        char *next = path_dir(dir);
        if (!strcmp(next, dir)) break;
        dir = next;
    }
    for (int i = 0; i < roots.n; i++) PUSH(*l, str_fmt("%s/.pixi/envs/default/%s", roots.v[i], env_exe));
    static const char *const condas[] = { "anaconda3", "miniconda3", "miniforge3", "mambaforge", "AppData/Local/anaconda3", "AppData/Local/miniconda3", "AppData/Local/miniforge3" };
    for (int k = 0; k < 2; k++) for (int i = 0; i < COUNT(condas); i++) PUSH(*l, str_fmt("%s/%s/%s%s", home, condas[i], k ? "" : "envs/buddy/", env_exe));
    int n = 0;
    for (int i = 0; i < l->n; i++) if (file_exists(l->v[i])) l->v[n++] = l->v[i];
    l->n = n;
    PUSH(*l, str_dup(exe));
#ifdef _WIN32
    PUSH(*l, str_dup("py.exe"));
#endif
}
static bool start_python(const char *chosen, Answer *a) {
    StrList l = {0};
    candidates(&l, chosen);
    for (int i = 0; i < l.n && !W.stopped; i++) {
        char *script = str_fmt("%s.py", W.files[0]);
        const char *const argv[] = { l.v[i], "-u", script, W.files[0], NULL };
        Proc *p = proc_start(argv);
        if (!p) continue;
        mutex_lock(W.lock); W.proc = p; mutex_unlock(W.lock);
        char *line = proc_line(p);
        if (line && strstr(line, "\"ready\"")) { a->python = twin(l.v[i]); a->note = line; return true; }
        if (line && !a->note) { a->note = line; a->python = twin(l.v[i]); } else free(line);      /* a Python, but without seaborn: the next one may have it */
        mutex_lock(W.lock); W.proc = NULL; mutex_unlock(W.lock);
        proc_free(p);
    }
    a->no_python = true;
    return false;
}
static void talk(void *arg) {
    Ask *q = arg;
    static Answer a;                                           /* static: one request at a time, and it lives through an error */
    memset(&a, 0, sizeof a);
    Guard g;
    if (TRY(&g)) {
        if (W.proc || start_python(q->chosen, &a)) {
            if (q->cells) file_write(W.files[1], q->cells, strlen(q->cells));
            file_write(W.files[0], q->request, strlen(q->request));
            if (proc_say(W.proc, "go\n")) a.line = proc_line(W.proc);
            if (!a.line) { a.ended = true; Proc *p = W.proc; mutex_lock(W.lock); W.proc = NULL; mutex_unlock(W.lock); proc_free(p); }
        }
        guard_ok(&g);
    } else {
        Json *j = json_dict();
        json_set(j, "text", json_str(g.message)); json_set(j, "error", json_bool(true));
        a.line = twin(json_dump(j, 0, true));
    }
    free(q->request); free(q->cells); free(q->chosen); free(q);
    mutex_lock(W.lock);
    W.a = a; W.there = true;
    mutex_unlock(W.lock);
    plat_wake();
}
static bool prepare(void) {
    if (W.lock) return true;
    Guard g;
    if (!TRY(&g)) { snprintf(C.text, sizeof C.text, "%s", g.message); C.error = true; return false; }
    char *home = home_dir(), *dir = path_join(home, ".buddy-desktop/console");
    make_dirs(dir);
    unsigned id = (unsigned)((u64)time(NULL) * 1000 + (u64)(now() * 1000) % 1000);      /* two windows at once do not share them */
    static const char *const names[3] = { "request", "cells", "picture" };
    for (int i = 0; i < 3; i++) snprintf(W.files[i], sizeof W.files[i], "%s/%s_%x", dir, names[i], id);
    char *script = str_fmt("%s.py", W.files[0]);
    file_write(script, console_py, strlen(console_py));
    guard_ok(&g);
    W.lock = mutex_new();
    return true;
}
void console_close(void) {
    if (!W.lock) return;
    W.stopped = true;
    mutex_lock(W.lock);
    if (W.proc) proc_kill(W.proc);
    mutex_unlock(W.lock);
    for (int i = 0; i < 3; i++) file_delete(W.files[i]);
    char *script = str_fmt("%s.py", W.files[0]);
    file_delete(script);
}
static void ask(Json *request, bool with_cells) {
    if (W.busy || !prepare()) return;
    Ask *q = calloc(1, sizeof *q);
    if (with_cells) {
        char *t = plots_table(true);
        q->cells = twin(t);
        mem_free(t);
        json_set(request, "cells", json_str(W.files[1]));
        json_set(request, "order", plots_order());
    }
    json_set(request, "picture", json_str(W.files[2]));
    char *t = json_dump(request, 0, true);
    q->request = twin(t);
    q->chosen = twin(json_text(viewer_setting("python"), ""));
    mem_free(t);
    W.busy = true; W.stopped = false; W.there = false;
    C.began = now();
    thread_start(talk, q);
}
static void run(void) {
    if (W.busy || !*C.code || C.view.w < 50) return;
    Json *r = json_dict();
    double dpi = 100 * ui_scale;
    json_set(r, "code", json_str(C.code));
    json_set(r, "w", json_int(C.view.w)); json_set(r, "h", json_int(C.view.h)); json_set(r, "dpi", json_int(dpi));
    snprintf(C.ran, sizeof C.ran, "%s", C.code);
    C.ran_version = plots_labels_version(); C.ran_w = C.view.w; C.ran_h = C.view.h;
    bool send = !W.sent || W.sent_version != plots_version();
    W.sent = true; W.sent_version = plots_version();
    if (!C.follow) { viewer_setting_set("console_code", json_str(C.code)); viewer_settings_save(); }
    ask(r, send);
}
static char saving[2048];
bool console_save(const char *path) {
    if (!C.px || W.busy) return false;
    Json *r = json_dict();
    json_set(r, "save", json_str(path));
    snprintf(saving, sizeof saving, "%s", path);
    ask(r, false);
    return true;
}
static void take_answer(void) {
    if (!W.lock || !W.busy) return;
    mutex_lock(W.lock);
    bool there = W.there;
    Answer a = W.a;
    if (there) { W.there = false; memset(&W.a, 0, sizeof W.a); }
    mutex_unlock(W.lock);
    if (!there) return;
    W.busy = false;
    C.missing = false;
    Guard g;
    if (TRY(&g)) {
        Json *note = a.note ? json_parse(a.note, "Python") : NULL;
        if (a.python) snprintf(C.python, sizeof C.python, "%s", a.python);
        if (json_get(note, "ready")) snprintf(C.version, sizeof C.version, "Python %s, seaborn %s", json_text(json_get(note, "ready"), ""), json_text(json_get(note, "seaborn"), ""));
        if (W.stopped || a.ended) {
            C.error = true; W.sent = false;                    /* a new one knows nothing yet */
            snprintf(C.text, sizeof C.text, "%s", W.stopped ? "Stopped." : "Python ended by itself. Run starts it again.");
        } else if (a.no_python) {
            C.error = C.missing = true; W.sent = false;
            if (note) snprintf(C.text, sizeof C.text, "%s has no %s.\nChoose a Python that has seaborn, for example the one of buddy (buddy-app).", a.python, json_text(json_get(note, "missing"), "seaborn"));
            else snprintf(C.text, sizeof C.text, "No Python found. Choose one that has seaborn, for example the one of buddy (buddy-app).");
        } else if (a.line) {
            Json *j = json_parse(a.line, "Python");
            C.error = json_true(json_get(j, "error"), false);
            snprintf(C.text, sizeof C.text, "%s", json_text(json_get(j, "text"), ""));
            if (*saving && !C.error) app_toast(false, "Figure saved: %s", path_name(saving));
            const Json *size = json_get(j, "picture"), *rows = json_get(j, "select");
            if (size && size->type == J_LIST && size->n == 2) {
                int w = (int)json_num(size->v[0], 0), h = (int)json_num(size->v[1], 0);
                size_t n = 0;
                u8 *raw = file_read(W.files[2], &n);
                if (w > 0 && h > 0 && n >= 4 * (size_t)w * (size_t)h) {
                    u32 *px = malloc(4 * (size_t)w * (size_t)h);
                    for (size_t i = 0; px && i < (size_t)w * (size_t)h; i++) {      /* on white where it is see-through */
                        const u8 *p = raw + 4 * i;
                        u32 a_ = p[3], rest = 255 - a_;
                        px[i] = 0xff000000 | (p[0] * a_ / 255 + rest) << 16 | (p[1] * a_ / 255 + rest) << 8 | (p[2] * a_ / 255 + rest);
                    }
                    free(C.px); C.px = px; C.w = w; C.h = h;
                }
                mem_free(raw);
            }
            if (rows && rows->type == J_LIST) {
                int *v = NEW(int, rows->n + 1);
                for (int i = 0; i < rows->n; i++) v[i] = (int)json_num(rows->v[i], -1);
                plots_select_rows(v, rows->n);
                mem_free(v);
                size_t k = strlen(C.text);
                snprintf(C.text + k, sizeof C.text - k, "%d cells selected.", rows->n);
            }
        }
        guard_ok(&g);
    } else { C.error = true; snprintf(C.text, sizeof C.text, "%s", g.message); }
    saving[0] = 0;
    free(a.line); free(a.note); free(a.python);
    ui_refresh();
}

/* ---- in the window ---- */
bool console_open(void) { return C.open; }
void console_toggle(void) {
    C.open = !C.open;
    if (!C.read) {
        C.read = true;
        const char *kept = json_text(viewer_setting("console_code"), "");
        if (*kept) { snprintf(C.code, sizeof C.code, "%s", kept); C.follow = false; }
    }
    ui_refresh();
}
int console_height(Rect canvas) { return CLAMP(S(206), S(120), canvas.h / 2); }
bool console_picture(Rect r) {
    C.view = r;
    if (!C.px) return false;
    draw_rect(r, T.canvas);
    double k = MIN(1, MIN((double)r.w / C.w, (double)r.h / C.h));
    int w = MAX((int)(C.w * k), 1), h = MAX((int)(C.h * k), 1), x0 = r.x + (r.w - w) / 2, y0 = r.y + (r.h - h) / 2, pw;
    u32 *px = ui_pixels(&pw);
    for (int y = 0; y < h; y++) {
        const u32 *from = C.px + (size_t)(k == 1 ? y : (int)((y + 0.5) / k)) * (size_t)C.w;
        u32 *to = px + (size_t)(y0 + y) * (size_t)pw + x0;
        if (k == 1) memcpy(to, from, 4 * (size_t)w);
        else for (int x = 0; x < w; x++) to[x] = from[(int)((x + 0.5) / k)];
    }
    return true;
}
static void python_picked(const char *path, void *ctx) {
    (void)ctx;
    viewer_setting_set("python", json_str(path));
    viewer_settings_save();
    C.missing = false; C.text[0] = 0;
    run();
}
static void code_opened(const char *path, void *ctx) {
    (void)ctx;
    Guard g;
    if (TRY(&g)) {
        size_t n = 0;
        char *t = (char *)file_read(path, &n);
        if (n >= CODE) fail("%s is too long for the console", path_name(path));
        int k = 0;
        for (size_t i = 0; i < n; i++) if (t[i] != '\r') C.code[k++] = t[i];
        C.code[k] = 0;
        C.follow = false;
        mem_free(t);
        guard_ok(&g);
    } else app_toast(true, "%s", g.message);
}
static void code_saved(const char *path, void *ctx) {
    (void)ctx;
    Guard g;
    if (TRY(&g)) { file_write(path, C.code, strlen(C.code)); guard_ok(&g); app_toast(false, "Saved: %s", path_name(path)); }
    else app_toast(true, "%s", g.message);
}
void console_draw(Rect r) {
    take_answer();
    draw_rect(r, T.panel);
    draw_rect(rect(r.x, r.y, r.w, 1), T.border);
    Rect in = rect_inset(r, S(10)), right = cut_right(&in, MIN((int)(in.w * 0.4), S(420)));
    cut_right(&in, S(10));
    if (C.follow) {                                            /* the lines of the plot in view */
        char *t = plots_code();
        if (strcmp(t, C.code)) snprintf(C.code, sizeof C.code, "%s", t);
        mem_free(t);
        bool new_ = strcmp(C.code, C.ran) || C.ran_version != plots_labels_version() || C.view.w != C.ran_w || C.view.h != C.ran_h;
        static char last[CODE]; static long version; static Rect size;
        if (strcmp(last, C.code) || version != plots_labels_version() || size.w != C.view.w || size.h != C.view.h) { snprintf(last, sizeof last, "%s", C.code); version = plots_labels_version(); size = C.view; C.settled = now(); }
        if (new_ && !W.busy && !C.missing) { double wait = C.settled + 0.25 - now(); if (wait > 0 || ui_typing() || C.view.w < 50) ui_wake_in(MAX(wait, 0.1)); else run(); }
    }
    if (ui_code(in, "code", C.code, CODE)) C.follow = false;
    bool go = ui_code_run();
    Rect row = cut_top(&right, ROW), b = cut_left(&row, S(64));
    if (W.busy) { if (ui_button(b, "Stop", 0) && W.lock) { W.stopped = true; mutex_lock(W.lock); if (W.proc) proc_kill(W.proc); mutex_unlock(W.lock); } }
    else if (ui_button(b, "Run", UI_PRIMARY)) go = true;
    ui_tooltip(b, W.busy ? "Stop Python" : "Run these lines (Ctrl + Enter)");
    if (go) run();
    cut_left(&row, S(6));
    b = cut_left(&row, S(84));
    if (ui_button(b, "From plot", C.follow ? UI_DISABLED : 0)) { C.follow = true; C.ran[0] = 0; ui_focus_none(); }
    ui_tooltip(b, "Start again with the lines of the plot as it is set on the left");
    cut_left(&row, S(6));
    b = cut_left(&row, S(58));
    if (ui_button(b, "Open", 0)) dialog_pick(PICK_OPEN, "Open lines of Python", A.outputdir, ".py", code_opened, NULL);
    cut_left(&row, S(6));
    b = cut_left(&row, S(58));
    if (ui_button(b, "Save", 0)) { char *p = path_join(A.outputdir, "plot.py"); dialog_pick(PICK_SAVE, "Save these lines", p, ".py", code_saved, NULL); mem_free(p); }
    cut_top(&right, S(8));
    if (W.busy) {
        ui_spinner(right.x + S(8), right.y + S(10), 6 * ui_scale, T.accent_hover);
        draw_text_in(rect(right.x + S(24), right.y, right.w - S(24), S(20)), *C.version || now() - C.began < 0.6 ? "Drawing\xe2\x80\xa6" : "Starting Python (once)\xe2\x80\xa6", FONT_NORMAL, T.text_dim, ALIGN_LEFT);
        return;
    }
    if (C.missing) {
        Rect foot = cut_bottom(&right, ROW);
        if (ui_button(cut_left(&foot, S(140)), "Choose Python\xe2\x80\xa6", UI_PRIMARY)) dialog_pick(PICK_OPEN, "Choose python.exe of an environment with seaborn", *C.python ? C.python : NULL,
#ifdef _WIN32
            ".exe",
#else
            NULL,
#endif
            python_picked, NULL);
        cut_bottom(&right, S(6));
    }
    Rect col = ui_scroll_begin("console text", right);
    if (*C.text) ui_wrap(&col, C.text, C.error ? T.error : T.text);
    else {
        char *names = plots_column_names();
        ui_wrap(&col, names, T.text_dim);
        mem_free(names);
        cut_top(&col, S(4));
        ui_wrap(&col, "select(cells[cells.budded]) selects those cells, also in the images.", T.text_dim);
        cut_top(&col, S(4));
        if (*C.version) ui_wrap(&col, C.version, T.text_off);
    }
    ui_scroll_end(col);
}
