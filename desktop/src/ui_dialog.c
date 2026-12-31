/* ui_dialog.c - message boxes and the program's own file chooser (used where the system has none: Linux). */
#include <stdio.h>
#include <stdlib.h>
#include "ui.h"

typedef struct { char *title, *text, *details, *buttons; DialogDone done; void *ctx; } Message;
static struct { Message *v; int n, cap; } messages;

typedef struct { char *name; bool dir; } Entry;
static struct {
    bool open;
    PickMode mode;
    char title[128], dir[2048], typed_dir[2048], name[512], ext[32], error[256];
    struct { Entry *v; int n, cap; } entries;
    int selected;
    bool all_files, scroll_top;
    PickDone done;
    void *ctx;
    char *replace;                                  /* waiting for the answer to "replace this file?" */
} P;

void dialog_message(const char *title, const char *text, const char *details, const char *buttons, DialogDone done, void *ctx) {
    Message m = { str_dup(title), str_dup(text ? text : ""), details && *details ? str_dup(details) : NULL, str_dup(buttons ? buttons : "OK"), done, ctx };
    PUSH(messages, m);
    ui_refresh();
}
void dialog_error(const char *text, const char *details) { dialog_message("Error", text, details, "OK", NULL, NULL); }
bool dialog_open(void) { return messages.n > 0 || P.open; }
const char *dialog_text(void) { return messages.n ? messages.v[0].text : ""; }

static int rise;                                    /* how far below its place the dialog still is */
static void message_frame(Rect win) {
    Message m = messages.v[0];
    int w = MIN(S(m.details ? 560 : 460), win.w - S(40));
    int text_h = draw_text_wrap(rect(0, 0, w - S(40), 0), m.text, FONT_NORMAL, 0, false);
    int details_h = m.details ? MIN(S(180), win.h / 3) : 0;
    text_h = MIN(text_h, win.h - details_h - S(160));
    int h = S(20) + S(24) + S(10) + text_h + (m.details ? details_h + S(12) : 0) + S(16) + ROW + S(16);
    Rect r = rect(win.x + (win.w - w) / 2, win.y + MAX((win.h - h) * 2 / 5, 0) + rise, w, h);
    draw_shadow(r, S(14));
    draw_round(r, S(8), T.panel);
    draw_round_frame(r, S(8), 1, T.border_strong);
    Rect in = rect_inset(r, S(20));
    in.y -= S(4);
    draw_text_in(cut_top(&in, S(24)), m.title, FONT_BIG | FONT_BOLD, T.text, ALIGN_LEFT);
    cut_top(&in, S(10));
    Rect body = cut_top(&in, text_h);
    clip_push(body);
    draw_text_wrap(body, m.text, FONT_NORMAL, T.text, true);
    clip_pop();
    if (m.details) {
        cut_top(&in, S(12));
        Rect box = cut_top(&in, details_h);
        draw_round(box, S(4), T.field);
        Rect col = ui_scroll_begin("dialog details", rect_inset(box, S(6)));
        int dh = draw_text_wrap(col, m.details, FONT_SMALL, T.text_dim, true);
        cut_top(&col, dh);
        ui_scroll_end(col);
    }
    Rect row = cut_bottom(&in, ROW);
    int pressed = -2;
    /* the buttons, right aligned, the first (default) one leftmost */
    char names[6][64];
    int n = 0;
    for (const char *p = m.buttons; *p && n < 6;) {
        const char *e = strchr(p, '|');
        snprintf(names[n++], 64, "%.*s", e ? (int)(e - p) : 63, p);
        if (!e) break;
        p = e + 1;
    }
    for (int i = n - 1; i >= 0; i--) {
        int bw = MAX(text_width(names[i], FONT_NORMAL) + S(28), S(84));
        Rect b = cut_right(&row, bw);
        cut_right(&row, S(8));
        ui_push_id("dialog button", i);
        if (ui_button(b, names[i], i == 0 ? UI_PRIMARY : 0)) pressed = i;
        ui_pop_id();
    }
    if (m.details && ui_button(cut_left(&row, S(110)), "Copy details", 0)) plat_clipboard_set(m.details);
    if (ui_key_any(KEY_ENTER)) pressed = 0;
    if (ui_key_any(KEY_ESCAPE)) pressed = n == 1 ? 0 : -1;
    if (pressed != -2) {
        memmove(messages.v, messages.v + 1, sizeof(Message) * (size_t)--messages.n);
        if (m.done) m.done(pressed, m.ctx);
        mem_free(m.title); mem_free(m.text); mem_free(m.details); mem_free(m.buttons);
        ui_refresh();
    }
}

/* ---- the file chooser ---- */
static void entries_clear(void) {
    for (int i = 0; i < P.entries.n; i++) mem_free(P.entries.v[i].name);
    P.entries.n = 0;
}
/* does the name end in one of the kinds, such as ".png .pdf .svg"? */
static bool of_kind(const char *name, const char *kinds) {
    for (const char *p = kinds; *p; ) {
        char one[16];
        int n = (int)strcspn(p, " ");
        snprintf(one, sizeof one, "%.*s", n, p);
        if (str_endsi(name, one)) return true;
        p += n + strspn(p + n, " ");
    }
    return false;
}
static void go_to(const char *dir) {
    Guard g;
    char *volatile full = NULL;
    StrList names = {0};
    volatile bool ok = false;
    if (TRY(&g)) {
        full = path_full(dir);
        if (!dir_exists(full)) fail("%s is not a folder", dir);
        names = dir_list(full);
        guard_ok(&g);
        ok = true;
    } else snprintf(P.error, sizeof P.error, "%s", g.message);
    if (!ok) return;
    P.error[0] = 0;
    entries_clear();
    snprintf(P.dir, sizeof P.dir, "%s", full);
    snprintf(P.typed_dir, sizeof P.typed_dir, "%s", full);
    for (int pass = 0; pass < 2; pass++)                                   /* folders first */
        for (int i = 0; i < names.n; i++) {
            if (names.v[i][0] == '.') continue;
            char *p = path_join(full, names.v[i]);
            bool is_dir = dir_exists(p);
            mem_free(p);
            if (is_dir != (pass == 0)) continue;
            if (!is_dir && P.mode == PICK_FOLDER) continue;
            if (!is_dir && P.ext[0] && !P.all_files && !of_kind(names.v[i], P.ext)) continue;
            Entry e = { str_dup(names.v[i]), is_dir };
            PUSH(P.entries, e);
        }
    for (int i = 0; i < names.n; i++) mem_free(names.v[i]);
    mem_free(names.v);
    mem_free(full);
    P.selected = -1;
    P.scroll_top = true;
    ui_refresh();
}

void dialog_pick(PickMode mode, const char *title, const char *start, const char *ext, PickDone done, void *ctx) {
    char *chosen = NULL;
    if (!getenv("BUDDY_OWN_DIALOGS") && plat_pick(mode, title, start, ext, &chosen)) {
        if (chosen) { done(chosen, ctx); mem_free(chosen); }
        ui_refresh();
        return;
    }
    memset(P.title, 0, sizeof P.title);
    P.open = true; P.mode = mode; P.done = done; P.ctx = ctx; P.all_files = false; P.name[0] = 0; P.error[0] = 0;
    snprintf(P.title, sizeof P.title, "%s", title);
    snprintf(P.ext, sizeof P.ext, "%s", ext ? ext : "");
    /* start in the folder of what the field holds now, else the home folder */
    char *dir = NULL;
    if (start && *start) {
        if (dir_exists(start)) dir = str_dup(start);
        else {
            dir = path_dir(start);
            if (mode != PICK_FOLDER) snprintf(P.name, sizeof P.name, "%s", path_name(start));
            if (!dir_exists(dir)) { mem_free(dir); dir = NULL; P.name[0] = 0; }
        }
    }
    if (!dir) dir = home_dir();
    P.dir[0] = 0;
    go_to(dir);
    if (!P.dir[0]) { char *h = home_dir(); go_to(h); mem_free(h); }
    if (!P.dir[0]) go_to("/");
    mem_free(dir);
    ui_focus_none();
    ui_refresh();
}

static void finish(const char *path) {
    P.open = false;
    PickDone done = P.done;
    char *copy = str_dup(path);
    if (done) done(copy, P.ctx);
    mem_free(copy);
    ui_refresh();
}
static void replace_answer(int button, void *ctx) {
    (void)ctx;
    char *path = P.replace;
    P.replace = NULL;
    if (button == 0) finish(path);
    mem_free(path);
}
static void accept(void) {
    if (P.mode == PICK_FOLDER) { finish(P.dir); return; }
    if (!P.name[0]) return;
    char *name = str_trim(P.name);
    if (P.mode == PICK_SAVE && P.ext[0] && !of_kind(name, P.ext)) { char *n = str_fmt("%s%.*s", name, (int)strcspn(P.ext, " "), P.ext); mem_free(name); name = n; }
    char *path = path_is_abs(name) ? str_dup(name) : path_join(P.dir, name);
    mem_free(name);
    if (dir_exists(path)) { go_to(path); P.name[0] = 0; }
    else if (P.mode == PICK_OPEN && !file_exists(path)) snprintf(P.error, sizeof P.error, "%s does not exist", path_name(path));
    else if (P.mode == PICK_SAVE && file_exists(path)) {
        char *q = str_fmt("%s exists already. Replace it?", path_name(path));
        P.replace = str_dup(path);
        dialog_message("Replace the file?", q, NULL, "Replace|Cancel", replace_answer, NULL);
        mem_free(q);
    } else finish(path);
    mem_free(path);
}

static void pick_frame(Rect win) {
    int w = MIN(S(680), win.w - S(40)), h = MIN(S(520), win.h - S(40));
    Rect r = rect(win.x + (win.w - w) / 2, win.y + (win.h - h) / 2 + rise, w, h);
    draw_shadow(r, S(14));
    draw_round(r, S(8), T.panel);
    draw_round_frame(r, S(8), 1, T.border_strong);
    Rect in = rect_inset(r, S(16));
    draw_text_in(cut_top(&in, S(24)), P.title, FONT_BIG | FONT_BOLD, T.text, ALIGN_LEFT);
    cut_top(&in, S(8));
    /* where we are */
    Rect row = cut_top(&in, ROW);
    if (ui_button(cut_left(&row, S(34)), "\xe2\x86\x91##up", 0)) { char *up = path_dir(P.dir); go_to(up); mem_free(up); }
    ui_tooltip(rect(row.x - S(34), row.y, S(34), ROW), "To the folder above");
    cut_left(&row, GAP);
    if (ui_button(cut_left(&row, S(58)), "Home", 0)) { char *home = home_dir(); go_to(home); mem_free(home); }
    cut_left(&row, GAP);
    ui_text(row, "pick dir", P.typed_dir, sizeof P.typed_dir, 0);
    if (ui_text_committed()) { go_to(P.typed_dir); ui_focus_none(); }
    cut_top(&in, GAP);
    /* buttons and the name at the bottom */
    Rect bottom = cut_bottom(&in, ROW);
    cut_bottom(&in, GAP);
    Rect name_row = {0};
    if (P.mode != PICK_FOLDER) { name_row = cut_bottom(&in, ROW); cut_bottom(&in, GAP); }
    if (P.error[0]) { draw_text_in(cut_bottom(&in, S(20)), P.error, FONT_NORMAL, T.error, ALIGN_LEFT); }
    /* the list */
    draw_round(in, S(4), T.field);
    Rect list = rect_inset(in, S(3));
    if (P.scroll_top) { P.scroll_top = false; }
    Rect col = ui_scroll_begin(P.dir, list);
    Rect clip = clip_now();
    bool enter_dir = false;
    int chosen = -1;
    for (int i = 0; i < P.entries.n; i++) {
        Rect item = cut_top(&col, S(24));
        if (item.y + item.h < clip.y || item.y > clip.y + clip.h) continue;
        Entry *e = &P.entries.v[i];
        ui_push_id("entry", i);
        if (ui_selectable(item, e->name, i == P.selected)) {
            P.selected = i;
            if (!e->dir) snprintf(P.name, sizeof P.name, "%s", e->name);
            if (ui_double_click()) { chosen = i; enter_dir = e->dir; }
        }
        ui_pop_id();
        Rect icon = cut_left(&item, S(26));
        int ix = icon.x + S(7), iy = icon.y + S(6);
        if (e->dir) {                                               /* a small folder */
            draw_round(rect(ix, iy, S(6), S(4)), S(1), T.warn);
            draw_round(rect(ix, iy + S(2), S(14), S(10)), S(2), T.warn);
        } else {
            draw_round(rect(ix + S(2), iy - S(1), S(10), S(13)), S(1), T.text_dim);
            draw_rect(rect(ix + S(4), iy + S(3), S(6), 1), T.field);
            draw_rect(rect(ix + S(4), iy + S(6), S(6), 1), T.field);
        }
        draw_text_in(item, e->name, FONT_NORMAL, T.text, ALIGN_LEFT);
    }
    if (!P.entries.n) draw_text_in(cut_top(&col, S(40)), P.mode == PICK_FOLDER ? "  (no folders in here)" : "  (nothing to show in this folder)", FONT_NORMAL, T.text_off, ALIGN_LEFT);
    ui_scroll_end(col);
    if (P.mode != PICK_FOLDER) {
        ui_label(cut_left(&name_row, S(80)), P.mode == PICK_SAVE ? "Save as" : "File", T.text_dim);
        if (P.ext[0]) {
            char label[64];
            snprintf(label, sizeof label, "all files (not only %s)", P.ext);
            Rect cb = cut_right(&name_row, text_width(label, FONT_NORMAL) + S(36));
            cut_left(&cb, S(10));
            if (ui_check(cb, label, &P.all_files, 0)) go_to(P.dir);
        }
        ui_text(name_row, "pick name", P.name, sizeof P.name, UI_LEFT);
        if (ui_text_committed()) accept();
    }
    const char *ok = P.mode == PICK_FOLDER ? "Choose this folder" : P.mode == PICK_SAVE ? "Save" : "Open";
    bool can = P.mode == PICK_FOLDER || P.name[0];
    if (ui_button(cut_right(&bottom, S(90)), "Cancel", 0) || ui_key_any(KEY_ESCAPE)) { P.open = false; ui_refresh(); }
    cut_right(&bottom, S(8));
    if (ui_button(cut_right(&bottom, MAX(text_width(ok, FONT_NORMAL) + S(28), S(90))), ok, UI_PRIMARY | (can ? 0 : UI_DISABLED))) accept();
    if (P.mode != PICK_OPEN && ui_button(cut_left(&bottom, S(110)), "New folder", 0)) {
        /* made with the typed name (save mode: the name field; folder mode: "new folder") */
        Guard g;
        if (TRY(&g)) {
            char *p = NULL;
            for (int k = 1; k < 100; k++) {
                char *n = k == 1 ? str_dup("new folder") : str_fmt("new folder %d", k);
                p = path_join(P.dir, n);
                mem_free(n);
                if (!dir_exists(p) && !file_exists(p)) break;
                mem_free(p); p = NULL;
            }
            if (p) { make_dirs(p); go_to(p); mem_free(p); }
            guard_ok(&g);
        } else snprintf(P.error, sizeof P.error, "%s", g.message);
    }
    if (P.mode == PICK_FOLDER) {
        cut_left(&bottom, S(10));
        draw_text_in(bottom, "Double-click a folder to go into it", FONT_SMALL, T.text_off, ALIGN_LEFT);
    }
    if (chosen >= 0 && chosen < P.entries.n) {
        if (enter_dir) { char *p = path_join(P.dir, P.entries.v[chosen].name); go_to(p); mem_free(p); }
        else accept();
    }
}

static bool shown_before;
static double dark_since;
void dialog_frame(Rect win) {
    if (!dialog_open()) { shown_before = false; return; }
    /* a new dialog comes up a little from below while the window behind it goes dark */
    const void *top = messages.n ? (const void *)messages.v[0].title : (const void *)&P;
    static const void *was;
    static double born;
    if (!shown_before) { was = NULL; dark_since = ui_time(); }
    if (top != was) { was = top; born = ui_time(); }
    shown_before = true;
    double t = ui_smooth(ui_since(born, 0.18));
    rise = (int)(S(14) * (1 - t) + 0.5);
    draw_rect(win, color_alpha(0x90000000, ui_smooth(ui_since(dark_since, 0.18))));
    if (messages.n) {
        if (P.open) { ui_block(true); pick_frame(win); ui_block(false); draw_rect(win, 0x60000000); }
        message_frame(win);
    } else pick_frame(win);
}
