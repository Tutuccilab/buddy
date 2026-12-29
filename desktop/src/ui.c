/* ui.c - the widgets (see ui.h). */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "ui.h"
#include "font.h"

double ui_scale = 1;

typedef struct { int key, mods; bool used; } KeyPress;
static struct {
    /* input of this frame */
    int mx, my, mods;
    bool down[3], pressed[3], released[3], dbl, moved;
    double wheel, last_press;
    int last_px, last_py;
    KeyPress keys[32];
    int nkeys;
    char text[64];
    int ntext;
    /* widgets */
    Id active, focus, last_focus;
    bool blocked, again, focus_claimed, focus_fresh, committed;
    Id ids[16];
    int nids;
    Id order[512];                              /* the text fields of this frame, for Tab */
    int norder;
    int tab;                                    /* +1 / -1: Tab was pressed */
    int caret, anchor, text_scroll;
    char numbuf[64];
    Id num_id;
    int knob;                                   /* which end of a range slider is dragged */
    int grab;                                   /* where a scroll bar or splitter was taken */
    struct { Id id; int v; } store[1024];
    struct { Id id; Rect area; int off; } scroll[8];
    int nscroll;
    struct {
        bool open, seen, has_result;
        Id owner, result_id;
        Rect anchor;
        const char *const *items;
        int n, current, result, first;
    } pop;
    struct { char text[600], want[600]; bool seen, shown; double since; } tip;
    PlatCursor cursor;
} U;

void ui_init(double scale) { ui_scale = scale; memset(&U, 0, sizeof U); U.mx = U.my = -1000; }

void ui_event(const PlatEvent *e) {
    switch (e->type) {
    case PE_MOVE:
        if (e->x != U.mx || e->y != U.my) { U.moved = true; U.tip.since = now(); }
        U.mx = e->x; U.my = e->y; U.mods = e->mods; break;
    case PE_LEAVE:
        if (!U.down[0] && !U.down[1] && !U.down[2]) { U.mx = U.my = -1000; }
        break;
    case PE_DOWN: {
        U.mx = e->x; U.my = e->y; U.mods = e->mods;
        U.down[e->button] = U.pressed[e->button] = true;
        if (e->button == 0) {
            double t = now();
            U.dbl = t - U.last_press < 0.4 && abs(e->x - U.last_px) < S(4) && abs(e->y - U.last_py) < S(4);
            U.last_press = U.dbl ? 0 : t; U.last_px = e->x; U.last_py = e->y;
        }
        U.tip.since = now() + 1e9;                       /* no tooltip after a click until the mouse moves again */
        U.tip.shown = false;
        break;
    }
    case PE_UP:
        U.mx = e->x; U.my = e->y; U.mods = e->mods;
        U.down[e->button] = false; U.released[e->button] = true; break;
    case PE_WHEEL:
        U.mx = e->x; U.my = e->y; U.mods = e->mods;
        U.wheel += e->wheel; break;
    case PE_KEY:
        U.mods = e->mods;
        if (U.nkeys < COUNT(U.keys)) { U.keys[U.nkeys].key = e->key; U.keys[U.nkeys].mods = e->mods; U.keys[U.nkeys++].used = false; }
        break;
    case PE_TEXT: {
        int n = (int)strlen(e->text);
        if (U.ntext + n < (int)sizeof U.text) { memcpy(U.text + U.ntext, e->text, (size_t)n); U.ntext += n; U.text[U.ntext] = 0; }
        break;
    }
    default: break;
    }
}

void ui_begin(u32 *pixels, int w, int h) {
    draw_target(pixels, w, h);
    U.again = false; U.blocked = false; U.focus_claimed = false; U.committed = false;
    U.nids = 0; U.norder = 0; U.nscroll = 0; U.tab = 0;
    U.pop.seen = false; U.tip.seen = false; U.tip.want[0] = 0;
    U.cursor = CUR_ARROW;
    if (U.focus) for (int i = 0; i < U.nkeys; i++)
        if (U.keys[i].key == KEY_TAB && !U.keys[i].used && !(U.keys[i].mods & (MOD_CTRL | MOD_ALT))) {
            U.tab = U.keys[i].mods & MOD_SHIFT ? -1 : 1; U.keys[i].used = true;
        }
}

static void popup_frame(void);
static void tooltip_frame(void);

void ui_end(void) {
    popup_frame();
    tooltip_frame();
    /* Tab: to the next text field */
    if (U.tab && U.norder) {
        int at = -1;
        for (int i = 0; i < U.norder; i++) if (U.order[i] == U.focus) at = i;
        at = at < 0 ? 0 : (at + U.tab + U.norder) % U.norder;
        U.focus = U.order[at]; U.focus_fresh = true; U.again = true;
    }
    if (U.pressed[0] && !U.focus_claimed && U.focus) { U.focus = 0; U.again = true; }
    if (U.focus != U.last_focus) { U.last_focus = U.focus; U.again = true; }
    if (!U.down[0] && !U.down[1] && !U.down[2]) U.active = 0;
    memset(U.pressed, 0, sizeof U.pressed);
    memset(U.released, 0, sizeof U.released);
    U.wheel = 0; U.nkeys = 0; U.ntext = 0; U.text[0] = 0; U.dbl = false; U.moved = false;
    plat_cursor(U.cursor);
}
bool ui_again(void) { return U.again; }
void ui_refresh(void) { U.again = true; }
void ui_block(bool on) { U.blocked = on; }
void ui_cursor(PlatCursor c) { U.cursor = c; }
int ui_mouse_x(void) { return U.mx; }
int ui_mouse_y(void) { return U.my; }
bool ui_mouse_down(int b) { return U.down[b]; }
bool ui_mouse_pressed(int b) { return U.pressed[b] && !U.blocked && !U.pop.open; }
bool ui_mouse_released(int b) { return U.released[b]; }
bool ui_double_click(void) { return U.dbl; }
double ui_wheel(void) { return U.blocked || U.pop.open ? 0 : U.wheel; }
void ui_use_wheel(void) { U.wheel = 0; }
int ui_mods(void) { return U.mods; }
bool ui_typing(void) { return U.focus != 0; }
void ui_focus_none(void) { U.focus = 0; }
bool ui_key(int key, int mods) {
    if (U.focus || U.blocked || U.pop.open) return false;
    for (int i = 0; i < U.nkeys; i++)
        if (U.keys[i].key == key && U.keys[i].mods == mods && !U.keys[i].used) { U.keys[i].used = true; return true; }
    return false;
}
bool ui_key_any(int key) {
    if (U.blocked) return false;
    for (int i = 0; i < U.nkeys; i++) if (U.keys[i].key == key && !U.keys[i].used) { U.keys[i].used = true; return true; }
    return false;
}
void ui_use_key(int key) { for (int i = 0; i < U.nkeys; i++) if (U.keys[i].key == key) U.keys[i].used = true; }
static bool key_take(int key, int mods_mask, int mods) {
    for (int i = 0; i < U.nkeys; i++)
        if (U.keys[i].key == key && (U.keys[i].mods & mods_mask) == mods && !U.keys[i].used) { U.keys[i].used = true; return true; }
    return false;
}

/* ---- ids and remembered numbers ---- */
Id ui_id(const char *name) {
    u32 h = U.nids ? U.ids[U.nids - 1] : 2166136261u;
    for (const u8 *p = (const u8 *)name; *p; p++) h = (h ^ *p) * 16777619u;
    return h ? h : 1;
}
void ui_push_id(const char *name, int n) {
    char t[32];
    snprintf(t, sizeof t, "#%d", n);
    Id a = ui_id(name);
    if (U.nids < COUNT(U.ids)) U.ids[U.nids++] = a;
    U.ids[U.nids - 1] = ui_id(t);
}
void ui_pop_id(void) { if (U.nids) U.nids--; }
static int *stored(Id id) {
    u32 n = COUNT(U.store);
    for (u32 i = id % n, k = 0; k < n; i = (i + 1) % n, k++) {
        if (U.store[i].id == id) return &U.store[i].v;
        if (!U.store[i].id) { U.store[i].id = id; return &U.store[i].v; }
    }
    return &U.store[id % n].v;
}

bool ui_hovered(Rect r) {
    if (U.blocked || U.pop.open) return false;
    return rect_has(rect_and(r, clip_now()), U.mx, U.my);
}
bool ui_is_active(Id id) { return U.active == id; }
void ui_set_active(Id id) { U.active = id; }
Touch ui_touch(Id id, Rect r) {
    Touch t = {0};
    bool over = ui_hovered(r);
    t.hover = over && (!U.active || U.active == id);
    if (t.hover && U.pressed[0] && !U.active) { U.active = id; t.pressed = true; }
    if (t.hover && U.pressed[2] && !U.active) t.right_clicked = true;
    t.held = U.active == id && U.down[0];
    if (U.active == id && U.released[0]) { t.clicked = over; U.active = 0; U.again = true; }
    return t;
}

/* ---- simple widgets ---- */
void ui_panel(Rect r, Color c) { draw_rect(r, c); }
void ui_label(Rect r, const char *text, Color c) { draw_text_in(r, text, FONT_NORMAL, c, ALIGN_LEFT); }
void ui_label_style(Rect r, const char *text, int style, Color c, int align) { draw_text_in(r, text, style, c, align); }
int ui_wrap(Rect *col, const char *text, Color c) {
    if (!text || !*text) return 0;
    int h = draw_text_wrap(*col, text, FONT_NORMAL, c, false);
    Rect r = cut_top(col, h);
    if (r.y < clip_now().y + clip_now().h && r.y + h > clip_now().y) draw_text_wrap(r, text, FONT_NORMAL, c, true);
    return h;
}
void ui_heading(Rect *col, const char *text) {
    cut_top(col, S(4));
    Rect r = cut_top(col, S(22));
    draw_text_in(r, text, FONT_NORMAL | FONT_BOLD, T.text, ALIGN_LEFT);
    cut_top(col, S(2));
}
void ui_separator(Rect *col) {
    cut_top(col, S(5));
    draw_rect(cut_top(col, 1), T.border);
    cut_top(col, S(5));
}

bool ui_button(Rect r, const char *label, int flags) {
    Id id = ui_id(label);
    bool off = flags & UI_DISABLED;
    Touch t = off ? (Touch){0} : ui_touch(id, r);
    Color bg = flags & UI_PRIMARY ? T.accent : flags & UI_ON ? T.select : T.button;
    if (t.held && t.hover) bg = flags & UI_PRIMARY ? color_mix(T.accent, 0xff000000, 0.2) : T.button_down;
    else if (t.hover) bg = flags & UI_PRIMARY ? T.accent_hover : flags & UI_ON ? color_mix(T.select, 0xffffffff, 0.08) : T.button_hover;
    if (off) bg = color_mix(T.button, T.panel, 0.6);
    if (!(flags & UI_FLAT) || t.hover || (flags & UI_ON)) {
        draw_round(r, S(6), bg);
        /* a hairline edge lifts the button off the panel; the main action gets none, it is bright enough */
        if (!(flags & (UI_PRIMARY | UI_ON | UI_FLAT)) && !off) draw_round_frame(r, S(6), 1, color_mix(bg, 0xffffffff, 0.07));
    }
    if (flags & UI_ON) draw_round_frame(r, S(6), 1, T.accent);
    Color fg = off ? T.text_off : flags & UI_PRIMARY ? T.accent_text : T.text;
    const char *hash = strstr(label, "##");                     /* "text##id": the part after ## only makes the id unique */
    char shown[256];
    snprintf(shown, sizeof shown, "%.*s", hash ? (int)(hash - label) : 255, label);
    draw_text_in(text_width(shown, FONT_NORMAL) > r.w - S(12) ? rect_inset(r, S(1)) : rect_inset(r, S(6)), shown, FONT_NORMAL, fg, flags & UI_LEFT ? ALIGN_LEFT : ALIGN_CENTER);
    return t.clicked;
}

bool ui_check(Rect r, const char *label, bool *value, int flags) {
    Id id = ui_id(label);
    bool off = flags & UI_DISABLED;
    int box = S(16);
    int tw = text_width(label, FONT_NORMAL);
    Rect hit = rect(r.x, r.y, MIN(r.w, box + S(8) + tw), r.h);
    Touch t = off ? (Touch){0} : ui_touch(id, hit);
    Rect b = rect(r.x, r.y + (r.h - box) / 2, box, box);
    if (*value) {
        draw_round(b, S(3), off ? T.border_strong : t.hover ? T.accent_hover : T.accent);
        double x = b.x, y = b.y, k = box / 16.0;
        draw_line(x + 3.6 * k, y + 8.4 * k, x + 6.8 * k, y + 11.4 * k, 1.8 * k, T.accent_text);
        draw_line(x + 6.8 * k, y + 11.4 * k, x + 12.4 * k, y + 4.8 * k, 1.8 * k, T.accent_text);
    } else {
        draw_round(b, S(3), t.hover ? T.field_hover : T.field);
        draw_round_frame(b, S(3), 1, t.hover ? T.border_strong : T.border);
    }
    const char *hash = strstr(label, "##");
    char shown[256];
    snprintf(shown, sizeof shown, "%.*s", hash ? (int)(hash - label) : 255, label);
    draw_text_in(rect(r.x + box + S(8), r.y, r.w - box - S(8), r.h), shown, FONT_NORMAL, off ? T.text_off : T.text, ALIGN_LEFT);
    if (t.clicked) { *value = !*value; return true; }
    return false;
}

bool ui_tabs(Rect r, const char *const *names, int n, int *current) {
    bool changed = false;
    draw_round(r, S(7), T.field);
    Rect in = rect_inset(r, S(2));
    /* equal widths when every name fits, else each tab gets the room its name needs plus an equal share of the rest */
    int tw[16], total = 0;
    bool fits = true;
    n = MIN(n, 16);
    for (int i = 0; i < n; i++) {
        tw[i] = text_width(names[i], FONT_NORMAL);
        total += tw[i];
        if (tw[i] + S(10) > in.w / n) fits = false;
    }
    int x = in.x;
    for (int i = 0; i < n; i++) {
        int x0 = fits ? in.x + in.w * i / n : x, x1 = fits ? in.x + in.w * (i + 1) / n : x + tw[i] + (in.w - total) / n;
        if (i == n - 1) x1 = in.x + in.w;
        x = x1;
        Rect seg = rect(x0, in.y, x1 - x0, in.h);
        ui_push_id("tab", i);
        Touch t = ui_touch(ui_id(names[i]), seg);
        ui_pop_id();
        if (i == *current) { draw_round(seg, S(5), T.button_hover); draw_rect(rect(seg.x + S(10), seg.y + seg.h - S(2), seg.w - S(20), S(2)), T.accent); }
        else if (t.hover) draw_round(seg, S(5), T.panel_alt);
        draw_text_in(rect_inset(seg, S(2)), names[i], i == *current ? FONT_NORMAL | FONT_BOLD : FONT_NORMAL, i == *current ? T.text : T.text_dim, ALIGN_CENTER);
        if (t.pressed && i != *current) { *current = i; changed = true; U.again = true; }
    }
    return changed;
}

void ui_progress(Rect r, double f, const char *text) {
    draw_round(r, S(4), T.field);
    f = CLAMP(f, 0, 1);
    int w = (int)(r.w * f + 0.5);
    if (w > S(4)) draw_round(rect(r.x, r.y, w, r.h), S(4), T.accent);
    if (text && *text) draw_text_in(rect_inset(r, S(4)), text, FONT_SMALL, T.text, ALIGN_CENTER);
}

bool ui_selectable(Rect r, const char *name, bool selected) {
    Touch t = ui_touch(ui_id(name), r);
    if (selected) draw_rect(r, T.select);
    else if (t.hover) draw_rect(r, T.panel_alt);
    return t.pressed;
}

/* ---- sliders ---- */
static void knob(int x, int cy, bool hot) {
    draw_disc(x, cy, S(7), hot ? T.accent_hover : T.accent);
    draw_disc(x, cy, S(3), T.accent_text);
}
bool ui_slider(Rect r, const char *name, double *value, double lo, double hi, int flags) {
    Id id = ui_id(name);
    bool off = flags & UI_DISABLED;
    Touch t = off ? (Touch){0} : ui_touch(id, r);
    int pad = S(8), x0 = r.x + pad, x1 = r.x + r.w - pad, cy = r.y + r.h / 2;
    bool changed = false;
    if (t.held && x1 > x0 && hi > lo) {
        double v = lo + (hi - lo) * CLAMP((double)(U.mx - x0) / (x1 - x0), 0, 1);
        if (v != *value) { *value = v; changed = true; }
    }
    double f = hi > lo ? CLAMP((*value - lo) / (hi - lo), 0, 1) : 0;
    int kx = x0 + (int)((x1 - x0) * f + 0.5);
    draw_round(rect(x0, cy - S(2), x1 - x0, S(4)), S(2), T.field);
    draw_round(rect(x0, cy - S(2), kx - x0, S(4)), S(2), off ? T.border_strong : T.accent);
    if (off) draw_disc(kx, cy, S(6), T.border_strong); else knob(kx, cy, t.hover || t.held);
    return changed;
}
bool ui_range(Rect r, const char *name, double *a, double *b, double lo, double hi, int flags) {
    Id id = ui_id(name);
    bool off = flags & UI_DISABLED;
    Touch t = off ? (Touch){0} : ui_touch(id, r);
    int pad = S(8), x0 = r.x + pad, x1 = r.x + r.w - pad, cy = r.y + r.h / 2;
    bool changed = false;
    double span = hi > lo ? hi - lo : 1;
    int ka = x0 + (int)((x1 - x0) * CLAMP((*a - lo) / span, 0, 1) + 0.5), kb = x0 + (int)((x1 - x0) * CLAMP((*b - lo) / span, 0, 1) + 0.5);
    if (t.pressed) U.knob = abs(U.mx - ka) < abs(U.mx - kb) || (abs(U.mx - ka) == abs(U.mx - kb) && U.mx < ka) ? 0 : 1;
    if (t.held && x1 > x0) {
        double v = lo + span * CLAMP((double)(U.mx - x0) / (x1 - x0), 0, 1);
        if (U.knob == 0) { v = MIN(v, *b); if (v != *a) { *a = v; changed = true; } }
        else { v = MAX(v, *a); if (v != *b) { *b = v; changed = true; } }
        ka = x0 + (int)((x1 - x0) * CLAMP((*a - lo) / span, 0, 1) + 0.5); kb = x0 + (int)((x1 - x0) * CLAMP((*b - lo) / span, 0, 1) + 0.5);
    }
    draw_round(rect(x0, cy - S(2), x1 - x0, S(4)), S(2), T.field);
    draw_rect(rect(ka, cy - S(2), kb - ka, S(4)), off ? T.border_strong : T.accent);
    knob(ka, cy, (t.hover || t.held) && U.knob == 0);
    knob(kb, cy, (t.hover || t.held) && U.knob == 1);
    return changed;
}

/* ---- text fields ---- */
static int prev_char(const char *s, int i) { if (i > 0) i--; while (i > 0 && ((u8)s[i] & 0xc0) == 0x80) i--; return i; }
static int next_char(const char *s, int i) { if (s[i]) i++; while (((u8)s[i] & 0xc0) == 0x80) i++; return i; }
static int caret_at(const char *s, int x) {             /* x: pixels from the start of the text */
    double size = font_px(FONT_NORMAL), w = 0;
    const char *p = s;
    while (*p) {
        const char *q = p;
        double adv = font_advance(utf8_next(&q), size);
        if (w + adv / 2 > x) break;
        w += adv; p = q;
    }
    return (int)(p - s);
}
static void erase(char *buf, int a, int b) { memmove(buf + a, buf + b, strlen(buf + b) + 1); }
static bool insert(char *buf, int cap, int at, const char *s, int n) {
    int len = (int)strlen(buf);
    while (n > 0 && len + n >= cap) { n--; while (n > 0 && ((u8)s[n] & 0xc0) == 0x80) n--; }    /* whole characters only */
    if (n <= 0) return false;
    memmove(buf + at + n, buf + at, (size_t)(len - at + 1));
    memcpy(buf + at, s, (size_t)n);
    return true;
}
bool ui_text_committed(void) { return U.committed; }

bool ui_text(Rect r, const char *name, char *buf, int cap, int flags) {
    Id id = ui_id(name);
    bool off = flags & UI_DISABLED, readonly = flags & UI_READONLY, changed = false;
    Touch t = off ? (Touch){0} : ui_touch(id, r);
    int pad = S(6), len = (int)strlen(buf);
    U.committed = false;
    if (!off && U.norder < COUNT(U.order)) U.order[U.norder++] = id;
    if (t.hover || t.held) U.cursor = CUR_TEXT;
    bool focus = U.focus == id && !off;
    int scroll = focus ? U.text_scroll : 0;
    if (t.pressed) {
        if (!focus) { U.text_scroll = scroll = 0; U.anchor = 0; }
        U.focus = id; U.focus_claimed = true; focus = true; U.focus_fresh = false;
        U.caret = caret_at(buf, U.mx - r.x - pad + scroll);
        if (!(U.mods & MOD_SHIFT)) U.anchor = U.caret;
        if (U.dbl) { U.anchor = 0; U.caret = len; }
    } else if (t.held && focus && U.moved) {
        U.caret = caret_at(buf, U.mx - r.x - pad + scroll);
    }
    if (focus) {
        if (U.focus_fresh) { U.anchor = 0; U.caret = len; U.text_scroll = 0; U.focus_fresh = false; }
        U.caret = CLAMP(U.caret, 0, len); U.anchor = CLAMP(U.anchor, 0, len);
        for (int i = 0; i < U.nkeys; i++) {
            KeyPress *k = &U.keys[i];
            if (k->used) continue;
            bool shift = k->mods & MOD_SHIFT, ctrl = k->mods & MOD_CTRL, used = true;
            int a = MIN(U.caret, U.anchor), b = MAX(U.caret, U.anchor);
            switch (k->key) {
            case KEY_LEFT:
                if (a != b && !shift) U.caret = a;
                else do U.caret = prev_char(buf, U.caret); while (ctrl && U.caret > 0 && !(buf[U.caret - 1] == ' ' || buf[U.caret - 1] == '/' || buf[U.caret - 1] == '\\'));
                if (!shift) U.anchor = U.caret;
                break;
            case KEY_RIGHT:
                if (a != b && !shift) U.caret = b;
                else do U.caret = next_char(buf, U.caret); while (ctrl && buf[U.caret] && !(buf[U.caret] == ' ' || buf[U.caret] == '/' || buf[U.caret] == '\\'));
                if (!shift) U.anchor = U.caret;
                break;
            case KEY_HOME: U.caret = 0; if (!shift) U.anchor = 0; break;
            case KEY_END: U.caret = len; if (!shift) U.anchor = len; break;
            case KEY_BACKSPACE: case KEY_DELETE:
                if (readonly) break;
                if (a == b) { if (k->key == KEY_BACKSPACE) a = prev_char(buf, a); else b = next_char(buf, b); }
                if (a != b) { erase(buf, a, b); changed = true; }
                U.caret = U.anchor = a;
                break;
            case KEY_ENTER: U.committed = true; break;
            case KEY_ESCAPE: U.focus = 0; focus = false; break;
            case 'A': if (ctrl) { U.anchor = 0; U.caret = len; } else used = false; break;
            case 'C': case 'X':
                if (!ctrl) { used = false; break; }
                if (a != b) {
                    char *sel = str_dupn(buf + a, (size_t)(b - a));
                    plat_clipboard_set(sel);
                    mem_free(sel);
                    if (k->key == 'X' && !readonly) { erase(buf, a, b); U.caret = U.anchor = a; changed = true; }
                }
                break;
            case 'V': {
                if (!ctrl) { used = false; break; }
                char *clip = readonly ? NULL : plat_clipboard_get();
                if (clip) {
                    for (char *p = clip; *p; p++) if (*p == '\n' || *p == '\r' || *p == '\t') *p = ' ';
                    int n = (int)strlen(clip);
                    while (n > 0 && clip[n - 1] == ' ') n--;
                    if (a != b) erase(buf, a, b);
                    int before = (int)strlen(buf);
                    insert(buf, cap, a, clip, n);
                    U.caret = U.anchor = a + (int)strlen(buf) - before;
                    changed = true;
                    mem_free(clip);
                }
                break;
            }
            default: used = false;
            }
            if (used) k->used = true;
            len = (int)strlen(buf);
        }
        if (U.ntext && !readonly && focus) {
            int a = MIN(U.caret, U.anchor), b = MAX(U.caret, U.anchor);
            if (a != b) erase(buf, a, b);
            int before = (int)strlen(buf);
            insert(buf, cap, a, U.text, U.ntext);
            U.caret = U.anchor = a + (int)strlen(buf) - before;
            U.ntext = 0;
            changed = true;
        }
        len = (int)strlen(buf);
        U.caret = CLAMP(U.caret, 0, len); U.anchor = CLAMP(U.anchor, 0, len);
        /* keep the caret in view */
        int cx = text_width_n(buf, U.caret, FONT_NORMAL), room = r.w - 2 * pad;
        if (cx - U.text_scroll > room) U.text_scroll = cx - room;
        if (cx - U.text_scroll < 0) U.text_scroll = cx;
        int full = text_width(buf, FONT_NORMAL);
        if (full - U.text_scroll < room) U.text_scroll = MAX(full - room, 0);
        scroll = U.text_scroll;
        if (changed) U.again = true;
    }
    Color bg = off ? color_mix(T.field, T.panel, 0.5) : t.hover || focus ? T.field_hover : T.field;
    draw_round(r, S(6), bg);
    draw_round_frame(r, S(6), 1, flags & UI_INVALID ? T.error : focus ? T.accent : t.hover ? T.border_strong : T.border);
    Rect in = rect(r.x + pad, r.y + 1, r.w - 2 * pad, r.h - 2);
    clip_push(in);
    int ty = r.y + (r.h - line_height(FONT_NORMAL)) / 2;
    if (focus && U.caret != U.anchor) {
        int a = MIN(U.caret, U.anchor), b = MAX(U.caret, U.anchor);
        int xa = text_width_n(buf, a, FONT_NORMAL), xb = text_width_n(buf, b, FONT_NORMAL);
        draw_rect(rect(in.x + xa - scroll, r.y + S(4), xb - xa, r.h - S(8)), T.select);
    }
    if (focus || text_width(buf, FONT_NORMAL) <= in.w) draw_text(in.x - scroll, ty, buf, FONT_NORMAL, off ? T.text_off : T.text);
    else {                                           /* a long path: its end is what matters */
        if (flags & UI_LEFT) draw_text_in(in, buf, FONT_NORMAL, T.text, ALIGN_LEFT);
        else {
            const char *p = buf;
            int dots = text_width("\xe2\x80\xa6", FONT_NORMAL);
            while (*p && text_width(p, FONT_NORMAL) + dots > in.w) utf8_next(&p);
            draw_text(in.x, ty, "\xe2\x80\xa6", FONT_NORMAL, off ? T.text_off : T.text_dim);
            draw_text(in.x + dots, ty, p, FONT_NORMAL, off ? T.text_off : T.text);
        }
    }
    if (focus && !readonly) {
        int cx = in.x + text_width_n(buf, U.caret, FONT_NORMAL) - scroll;
        draw_rect(rect(cx, r.y + S(4), MAX(S(1), 1), r.h - S(8)), T.text);
    }
    clip_pop();
    return changed;
}

static void format_number(char *out, size_t cap, double v, int decimals) {
    if (decimals >= 0) snprintf(out, cap, "%.*f", decimals, v);
    else {
        snprintf(out, cap, "%.6g", v);
    }
}
bool ui_number(Rect r, const char *name, double *value, double lo, double hi, double step, int decimals, int flags) {
    Id id = ui_id(name);
    bool changed = false, off = flags & UI_DISABLED;
    char shown[64];
    Rect field = r;
    Rect steps = {0};
    if (step > 0) { steps = cut_right(&field, S(36)); field.w -= S(3); }
    bool editing = U.num_id == id;
    if (editing && U.focus != id) {                         /* the field was left: take what was typed */
        char *end;
        double v = strtod(U.numbuf, &end);
        while (*end == ' ') end++;
        if (end != U.numbuf && !*end && v == v) { v = CLAMP(v, lo, hi); if (v != *value) { *value = v; changed = true; } }
        U.num_id = 0; editing = false;
    }
    if (!editing) format_number(shown, sizeof shown, *value, decimals);
    ui_text(field, name, editing ? U.numbuf : shown, 64, flags);
    if (U.focus == id && !editing) { U.num_id = id; snprintf(U.numbuf, sizeof U.numbuf, "%s", shown); U.again = true; }
    if (U.focus == id && U.committed) { U.focus = 0; U.again = true; }
    if (step > 0) {
        ui_push_id(name, 0);
        Rect minus = cut_left(&steps, steps.w / 2 - 1);
        steps.x += 2; steps.w -= 2;
        double v = *value;
        if (ui_button(minus, "\xe2\x88\x92", off ? UI_DISABLED : 0)) v -= step;
        if (ui_button(steps, "+", off ? UI_DISABLED : 0)) v += step;
        ui_pop_id();
        if (v != *value) {
            v = floor(v / step + 0.5) * step;
            *value = CLAMP(v, lo, hi); changed = true; U.num_id = 0; if (U.focus == id) U.focus = 0;
        }
    }
    if (changed) U.again = true;
    return changed;
}

/* ---- drop-down lists ---- */
bool ui_combo(Rect r, const char *name, const char *const *items, int n, int *current, int flags) {
    Id id = ui_id(name);
    bool off = flags & UI_DISABLED, changed = false;
    if (U.pop.has_result && U.pop.result_id == id) {
        U.pop.has_result = false;
        if (U.pop.result >= 0 && U.pop.result < n && U.pop.result != *current) { *current = U.pop.result; changed = true; }
    }
    bool open = U.pop.open && U.pop.owner == id;
    if (open) { U.pop.seen = true; U.pop.items = items; U.pop.n = n; U.pop.anchor = r; }
    Touch t = off ? (Touch){0} : ui_touch(id, r);
    draw_round(r, S(6), off ? color_mix(T.field, T.panel, 0.5) : t.hover || open ? T.button_hover : T.button);
    Rect in = rect_inset(r, S(6));
    Rect arrow = cut_right(&in, S(12));
    draw_text_in(in, *current >= 0 && *current < n ? items[*current] : "", FONT_NORMAL, off ? T.text_off : T.text, ALIGN_LEFT);
    double ax = arrow.x + arrow.w / 2.0, ay = arrow.y + arrow.h / 2.0, k = ui_scale;
    draw_line(ax - 3.5 * k, ay - 1.5 * k, ax, ay + 2 * k, 1.5 * k, off ? T.text_off : T.text_dim);
    draw_line(ax, ay + 2 * k, ax + 3.5 * k, ay - 1.5 * k, 1.5 * k, off ? T.text_off : T.text_dim);
    if (t.clicked && n > 0) {
        U.pop.open = true; U.pop.seen = true; U.pop.owner = id; U.pop.items = items; U.pop.n = n; U.pop.anchor = r; U.pop.current = *current;
        U.pop.first = 0; U.again = true; U.focus = 0;
    }
    return changed;
}
static void popup_frame(void) {
    if (!U.pop.open) return;
    if (!U.pop.seen) { U.pop.open = false; return; }              /* its combo box is gone */
    Rect win = clip_now();
    int rows = MIN(U.pop.n, 12), h = rows * ROW + S(8), w = U.pop.anchor.w;
    for (int i = 0; i < U.pop.n; i++) w = MAX(w, text_width(U.pop.items[i], FONT_NORMAL) + S(24));
    w = MIN(w, win.w - S(8));
    int x = MIN(U.pop.anchor.x, win.x + win.w - w - S(4)), y = U.pop.anchor.y + U.pop.anchor.h + S(2);
    if (y + h > win.y + win.h - S(4)) y = MAX(U.pop.anchor.y - h - S(2), win.y + S(4));
    Rect r = rect(x, y, w, h);
    draw_shadow(r, S(8));
    draw_round(r, S(5), T.panel_alt);
    draw_round_frame(r, S(5), 1, T.border_strong);
    bool inside = rect_has(r, U.mx, U.my);
    if (inside && U.wheel != 0) U.pop.first = CLAMP(U.pop.first - (int)U.wheel * 2, 0, U.pop.n - rows);
    for (int i = 0; i < rows; i++) {
        int item = U.pop.first + i;
        Rect row = rect(r.x + S(4), r.y + S(4) + i * ROW, r.w - S(8), ROW);
        bool hover = rect_has(row, U.mx, U.my);
        if (hover) draw_round(row, S(3), T.accent);
        else if (item == U.pop.current) draw_round(row, S(3), T.select);
        draw_text_in(rect_inset(row, S(6)), U.pop.items[item], FONT_NORMAL, hover ? T.accent_text : T.text, ALIGN_LEFT);
        if (hover && U.released[0]) {
            U.pop.result = item; U.pop.result_id = U.pop.owner; U.pop.has_result = true; U.pop.open = false; U.again = true;
        }
    }
    if (U.pop.n > rows) {
        int track = h - S(8), bar = MAX(track * rows / U.pop.n, S(12));
        draw_round(rect(r.x + r.w - S(5), r.y + S(4) + (track - bar) * U.pop.first / (U.pop.n - rows), S(3), bar), S(1), T.border_strong);
    }
    if ((U.pressed[0] || U.pressed[2]) && !inside && !rect_has(U.pop.anchor, U.mx, U.my)) { U.pop.open = false; U.again = true; }
    else if (U.pressed[0] && rect_has(U.pop.anchor, U.mx, U.my) && U.pop.seen && !U.again) { U.pop.open = false; U.again = true; }
    for (int i = 0; i < U.nkeys; i++) if (U.keys[i].key == KEY_ESCAPE) { U.pop.open = false; U.again = true; U.keys[i].used = true; }
    (void)key_take;
}

/* ---- tooltips ---- */
void ui_tooltip(Rect r, const char *text) {
    if (!text || !*text || !ui_hovered(r) || U.active) return;
    snprintf(U.tip.want, sizeof U.tip.want, "%s", text);
    U.tip.seen = true;
}
void ui_tooltip_now(const char *text) {
    if (!text || !*text) return;
    snprintf(U.tip.want, sizeof U.tip.want, "%s", text);
    U.tip.seen = true; U.tip.shown = true;
    snprintf(U.tip.text, sizeof U.tip.text, "%s", text);
}
static void tooltip_frame(void) {
    if (!U.tip.seen) { U.tip.shown = false; U.tip.text[0] = 0; return; }
    if (strcmp(U.tip.want, U.tip.text)) {
        if (!U.tip.shown) { snprintf(U.tip.text, sizeof U.tip.text, "%s", U.tip.want); }
        else { snprintf(U.tip.text, sizeof U.tip.text, "%s", U.tip.want); }
    }
    if (!U.tip.shown && now() - U.tip.since >= 0.55) U.tip.shown = true;
    if (!U.tip.shown) return;
    Rect win = clip_now();
    int w = MIN(S(340), win.w - S(16));
    int tw = 0;
    {   /* the widest line, when all of it fits on one */
        const char *p = U.tip.text;
        while (*p) {
            const char *e = strchr(p, '\n');
            int n = e ? (int)(e - p) : (int)strlen(p);
            tw = MAX(tw, text_width_n(p, n, FONT_SMALL));
            p += n + (e ? 1 : 0);
        }
    }
    w = MIN(w, tw + 2);
    int h = draw_text_wrap(rect(0, 0, w, 0), U.tip.text, FONT_SMALL, 0, false);
    Rect r = rect(U.mx + S(14), U.my + S(18), w + S(16), h + S(10));
    if (r.x + r.w > win.x + win.w - S(4)) r.x = MAX(win.x + win.w - S(4) - r.w, win.x);
    if (r.y + r.h > win.y + win.h - S(4)) r.y = MAX(U.my - S(10) - r.h, win.y);
    draw_shadow(r, S(6));
    draw_round(r, S(4), 0xff14161a);
    draw_round_frame(r, S(4), 1, T.border_strong);
    draw_text_wrap(rect(r.x + S(8), r.y + S(5), w, h), U.tip.text, FONT_SMALL, T.text, true);
}
double ui_next_wake(void) {
    if (U.tip.seen && !U.tip.shown) { double left = 0.55 - (now() - U.tip.since); return left > 1e6 || left < -1e6 ? -1 : MAX(left, 0.01); }
    return -1;
}

/* ---- scrolling ---- */
Rect ui_scroll_begin(const char *name, Rect area) {
    Id id = ui_id(name);
    int off = *stored(id), content = *stored(id ^ 0x5bd1e995u);
    int max = MAX(content - area.h, 0);
    if (off > max) { off = max; *stored(id) = off; }
    if (U.nscroll < COUNT(U.scroll)) { U.scroll[U.nscroll].id = id; U.scroll[U.nscroll].area = area; U.scroll[U.nscroll].off = off; }
    U.nscroll++;
    clip_push(area);
    return rect(area.x, area.y - off, area.w - (content > area.h ? S(10) : 0), 1 << 24);
}
void ui_scroll_end(Rect col) {
    if (U.nscroll <= 0) return;
    U.nscroll--;
    if (U.nscroll >= COUNT(U.scroll)) { clip_pop(); return; }
    Id id = U.scroll[U.nscroll].id;
    Rect area = U.scroll[U.nscroll].area;
    int off = U.scroll[U.nscroll].off;
    int content = col.y - (area.y - off);
    int *keep = stored(id ^ 0x5bd1e995u);
    if (*keep != content) { *keep = content; U.again = true; }
    int max = MAX(content - area.h, 0), new_off = off;
    if (max > 0) {
        Rect track = rect(area.x + area.w - S(8), area.y + S(2), S(6), area.h - S(4));
        int bar = MAX(track.h * area.h / content, S(24));
        int by = track.y + (int)((double)(track.h - bar) * off / max);
        Rect thumb = rect(track.x, by, track.w, bar);
        Touch t = ui_touch(id, rect(track.x - S(2), track.y, track.w + S(4), track.h));
        if (t.pressed) U.grab = rect_has(thumb, U.mx, U.my) ? U.my - by : bar / 2;
        if (t.held && track.h > bar) new_off = (int)((double)(U.my - U.grab - track.y) * max / (track.h - bar));
        draw_round(thumb, S(3), t.held ? T.text_dim : t.hover ? T.border_strong : T.border);
        if (ui_hovered(area) && U.wheel != 0) { new_off -= (int)(U.wheel * S(60)); U.wheel = 0; }
    }
    new_off = CLAMP(new_off, 0, max);
    if (new_off != off) { *stored(id) = new_off; U.again = true; }
    clip_pop();
}
void ui_scroll_to_end(const char *name) { *stored(ui_id(name)) = 1 << 28; U.again = true; }

bool ui_splitter(const char *name, Rect r, int *value, int lo, int hi, int sign) {
    Id id = ui_id(name);
    Touch t = ui_touch(id, r);
    if (t.hover || t.held) U.cursor = CUR_SIZE_H;
    if (t.pressed) U.grab = U.mx - sign * *value;
    bool changed = false;
    if (t.held) {
        int v = CLAMP(sign * (U.mx - U.grab), lo, hi);
        if (v != *value) { *value = v; changed = true; U.again = true; }
    }
    draw_rect(rect(r.x + r.w / 2, r.y, 1, r.h), t.hover || t.held ? T.accent : T.border);
    return changed;
}
