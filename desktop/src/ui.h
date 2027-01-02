/* ui.h - a small toolkit that draws everything itself into one pixel buffer.

   It is "immediate": there are no widget objects. Every frame the program calls one function per widget, giving the
   rectangle and the value; the function draws it and says what the user did with it:

       if (ui_button(row, "Save", 0)) save();
       ui_check(row, "remove cells at the edge", &settings.remove_edge);

   A frame is drawn only after an event, so an idle program does nothing. Sizes are given in pixels at 100 % through
   S(), which multiplies by the scale of the screen. */
#ifndef UI_H
#define UI_H
#include "base.h"
#include "plat.h"

typedef struct { int x, y, w, h; } Rect;
typedef u32 Id;                                /* of a widget */
static inline Rect rect(int x, int y, int w, int h) { Rect r = { x, y, w, h }; return r; }
static inline bool rect_has(Rect r, int x, int y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }
Rect rect_inset(Rect r, int d);
Rect rect_and(Rect a, Rect b);
/* cut a piece off a rectangle (the rectangle shrinks) - all layouts are made with these */
Rect cut_top(Rect *r, int h);
Rect cut_bottom(Rect *r, int h);
Rect cut_left(Rect *r, int w);
Rect cut_right(Rect *r, int w);

/* ---- colours: 0xAARRGGBB ---- */
typedef u32 Color;
typedef struct {
    Color window, panel, panel_alt, field, field_hover, border, border_strong, text, text_dim, text_off, accent, accent_hover,
          accent_text, button, button_hover, button_down, select, error, warn, ok, canvas, shadow;
} Theme;
extern Theme T;
Color color_mix(Color a, Color b, double t);
Color color_alpha(Color c, double alpha);

/* ---- drawing (ui_draw.c): everything is cut to the current clip rectangle ---- */
void draw_target(u32 *pixels, int w, int h);
u32 *ui_pixels(int *w);                                 /* the buffer that is drawn into, and its width */
void clip_push(Rect r);
void clip_pop(void);
Rect clip_now(void);
void draw_rect(Rect r, Color c);
void draw_frame(Rect r, int thick, Color c);
void draw_round(Rect r, int radius, Color c);
void draw_round_frame(Rect r, int radius, int thick, Color c);
void draw_line(double x0, double y0, double x1, double y1, double width, Color c);
void draw_disc(double cx, double cy, double radius, Color c);
void draw_ring(double cx, double cy, double radius, double width, Color c);
void draw_ellipse(double cx, double cy, double rx, double ry, double width, Color edge, Color face);
void draw_box(double x0, double y0, double x1, double y1, double width, Color c);       /* outline, sub-pixel position */
enum { ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT };
enum { FONT_NORMAL, FONT_SMALL, FONT_BIG, FONT_BOLD = 16 };
double font_px(int style);
int text_width(const char *s, int style);
int text_width_n(const char *s, int bytes, int style);
int line_height(int style);
void draw_text(int x, int y, const char *s, int style, Color c);                         /* y: top of the line */
void draw_text_n(int x, int y, const char *s, int bytes, int style, Color c);
void draw_text_in(Rect r, const char *s, int style, Color c, int align);                 /* one line, "..." when too long */
int draw_text_wrap(Rect r, const char *s, int style, Color c, bool draw);                /* returns the height used */
void draw_shadow(Rect r, int size);

/* ---- a frame ---- */
extern double ui_scale;
static inline int S(double v) { return (int)(v * ui_scale + 0.5); }
#define ROW S(26)                              /* height of a field, a button, a row */
#define GAP S(6)
void ui_init(double scale);
void ui_event(const PlatEvent *e);             /* feed the events, then draw a frame */
void ui_begin(u32 *pixels, int w, int h);
void ui_end(void);                             /* draws the open drop-down list and the tooltip */
bool ui_again(void);                           /* something changed while drawing: draw one more frame */
void ui_refresh(void);
double ui_next_wake(void);                     /* seconds until a frame is needed without an event (tooltip), < 0: never */

/* ---- movement ----
   A widget asks every frame for the value it moves; as long as one of them is under way the program keeps drawing, and
   when all have arrived it stops: an idle window still does nothing. Movement only shows what happens; what a click
   does happens at once, never after an animation. */
extern bool ui_motion;                         /* false: everything jumps to its end at once ("movement" in the settings) */
double ui_time(void);                          /* the time of this frame */
double ui_ease(Id id, double target, double seconds);   /* follows target; it is there after about `seconds`. The first time: at once */
void ui_ease_set(Id id, double value);         /* start from this value */
double ui_since(double start, double seconds); /* 0..1 in `seconds` from start on (draws on until 1); start 0: 1 */
double ui_smooth(double t);                    /* 0..1 to 0..1, slowing down at the end */
double ui_spring(double t);                    /* idem, a little beyond 1 on the way */
void ui_moving(void);                          /* something moves: the next frame as soon as the screen can show it */
void ui_ticking(void);                         /* something shows that work goes on: some 25 frames a second */
double ui_motion_wait(void);                   /* seconds between this frame and the next one, < 0: nothing moves */
void ui_wake_in(double seconds);               /* a frame is needed then, whatever happens */
void ui_spinner(double cx, double cy, double radius, Color c);          /* "working": a turning tail of dots */
void ui_tick(double cx, double cy, double size, double t, Color c);     /* a check mark, drawn as far as t (0..1) */
void ui_block(bool on);                        /* on: the widgets that follow do not react (a dialog is open above them) */
int ui_mouse_x(void);
int ui_mouse_y(void);
bool ui_mouse_down(int button);
bool ui_mouse_pressed(int button);
bool ui_mouse_released(int button);
bool ui_double_click(void);
double ui_wheel(void);
void ui_use_wheel(void);
int ui_mods(void);
bool ui_key(int key, int mods);                /* pressed in this frame, with exactly these modifiers; false while a text field has the keyboard */
bool ui_key_any(int key);                      /* idem, whatever the modifiers and also while typing (Escape, Enter in dialogs) */
void ui_use_key(int key);
bool ui_typing(void);                          /* a text field has the keyboard */
void ui_focus_none(void);
void ui_cursor(PlatCursor c);                 /* the mouse pointer of this frame */

/* ---- widgets ---- */
Id ui_id(const char *name);
void ui_push_id(const char *name, int n);      /* widgets with the same name in a loop: push the row number */
void ui_pop_id(void);
typedef struct { bool hover, held, pressed, clicked, right_clicked; } Touch;
Touch ui_touch(Id id, Rect r);                 /* the mouse behaviour of a clickable area */
bool ui_hovered(Rect r);                       /* the mouse is over it and nothing is in the way */
bool ui_is_active(Id id);
void ui_set_active(Id id);
enum { UI_DISABLED = 1, UI_PRIMARY = 2, UI_ON = 4, UI_FLAT = 8, UI_INVALID = 16, UI_LEFT = 32, UI_READONLY = 64 };
void ui_label(Rect r, const char *text, Color c);
void ui_label_style(Rect r, const char *text, int style, Color c, int align);
int ui_wrap(Rect *col, const char *text, Color c);                 /* a paragraph cut off the top of col; returns its height */
void ui_heading(Rect *col, const char *text);
bool ui_button(Rect r, const char *label, int flags);
bool ui_check(Rect r, const char *label, bool *value, int flags);
bool ui_tabs(Rect r, const char *const *names, int n, int *current);
bool ui_combo(Rect r, const char *name, const char *const *items, int n, int *current, int flags);
bool ui_text(Rect r, const char *name, char *buf, int cap, int flags);          /* true when the text changed */
bool ui_code(Rect r, const char *name, char *buf, int cap);                     /* several lines of Python; true when the text changed */
bool ui_code_run(void);                                                         /* Ctrl or Shift + Enter was pressed in the last ui_code */
void ui_focus(const char *name);                                                /* the next text field of this name gets the keyboard */
bool ui_text_committed(void);                                                   /* Enter was pressed in the last ui_text */
bool ui_number(Rect r, const char *name, double *value, double lo, double hi, double step, int decimals, int flags);
bool ui_slider(Rect r, const char *name, double *value, double lo, double hi, int flags);
bool ui_range(Rect r, const char *name, double *a, double *b, double lo, double hi, int flags);
void ui_progress(Rect r, double fraction, bool busy, const char *text);        /* busy: light runs along the bar */
bool ui_selectable(Rect r, const char *name, bool selected);                   /* a row of a list: background + click; draw the text yourself */
void ui_tooltip(Rect r, const char *text);                                     /* shown when the mouse rests on r */
void ui_tooltip_now(const char *text);                                         /* shown at the mouse in this frame */
void ui_separator(Rect *col);
void ui_panel(Rect r, Color c);
/* a scrolling area: lay the content out in the returned column (as tall as needed), then ui_scroll_end(col) */
Rect ui_scroll_begin(const char *name, Rect area);
void ui_scroll_end(Rect col);
void ui_scroll_to_end(const char *name);
void ui_scroll_show(const char *name, int height, int y, int h);               /* scroll so that y..y+h of what is in it can be seen */
int ui_count(const char *name, int value);     /* a number that counts up or down to its new value */
bool ui_splitter(const char *name, Rect r, int *value, int lo, int hi, int sign);  /* a bar that is dragged sideways */

/* ---- dialogs (ui_dialog.c): shown above everything else, one at a time (the others wait) ---- */
typedef void (*DialogDone)(int button, void *ctx);       /* button: 0 = the first, ...; -1 = closed with Escape */
void dialog_message(const char *title, const char *text, const char *details, const char *buttons, DialogDone done, void *ctx);
                                                         /* buttons: "OK" or "Yes|No" or "Save|Discard|Cancel"; the first is the default */
void dialog_error(const char *text, const char *details);
typedef void (*PickDone)(const char *path, void *ctx);   /* not called when the user cancels */
void dialog_pick(PickMode mode, const char *title, const char *start, const char *ext, PickDone done, void *ctx);
bool dialog_open(void);
const char *dialog_text(void);                         /* what the open message says */
void dialog_frame(Rect window);                          /* call last in the frame, after ui_block(false) */
#endif
