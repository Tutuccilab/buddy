/* plat.h - the window and everything else the program needs from the desktop: one window with a pixel buffer,
   mouse and keyboard events, the clipboard, system file choosers. plat_win.c (Win32) and plat_x11.c (Xlib). */
#ifndef PLAT_H
#define PLAT_H
#include "base.h"

typedef enum {
    PE_NONE, PE_MOVE, PE_DOWN, PE_UP, PE_WHEEL, PE_KEY, PE_TEXT, PE_RESIZE, PE_CLOSE, PE_WAKE, PE_REDRAW, PE_LEAVE, PE_BLUR,      /* PE_BLUR: another window has the keyboard now */
    PE_DROP                        /* a file was dropped on the window (Windows): path in plat_dropped() */
} PlatEventType;
enum { MOD_SHIFT = 1, MOD_CTRL = 2, MOD_ALT = 4 };
/* keys: letters and digits are their upper-case ASCII code, also ' ' [ ] - = , . / ; the others are below */
enum {
    KEY_ESCAPE = 256, KEY_ENTER, KEY_TAB, KEY_BACKSPACE, KEY_DELETE, KEY_LEFT, KEY_RIGHT, KEY_UP, KEY_DOWN,
    KEY_HOME, KEY_END, KEY_PAGEUP, KEY_PAGEDOWN, KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6, KEY_F7, KEY_F8,
    KEY_F9, KEY_F10, KEY_F11, KEY_F12
};
typedef struct {
    PlatEventType type;
    int x, y;                      /* mouse position, or the new window size for PE_RESIZE */
    int button;                    /* 0 left, 1 middle, 2 right */
    int key, mods;
    float wheel;                   /* > 0: away from the user */
    char text[16];                 /* PE_TEXT: one character, UTF-8 */
} PlatEvent;

typedef enum { CUR_ARROW, CUR_TEXT, CUR_HAND, CUR_CROSS, CUR_SIZE_H, CUR_SIZE_V, CUR_MOVE, CUR_NONE } PlatCursor;

void plat_open(const char *title, int w, int h, int min_w, int min_h);  /* sizes in pixels at 100 %, scaled by plat_scale() */
void plat_close(void);
void plat_fatal(const char *text);                     /* an error the program cannot go on after: a system message box, or stderr */
double plat_scale(void);                               /* 1.0 = 96 dpi; BUDDY_SCALE overrides what the system says */
void plat_size(int *w, int *h);                        /* the drawable area in pixels */
void plat_present(const u32 *pixels, int w, int h);    /* 0x00RRGGBB, top row first */
bool plat_vsync(void);                                 /* waits until the screen shows the picture; false: it cannot tell */
bool plat_event(PlatEvent *e, int wait_ms);            /* next event; waits at most wait_ms (-1: until one arrives) */
bool plat_key_held(int key);                            /* it is down at this moment (the events only tell when a key goes down) */
void plat_wake(void);                                  /* from any thread: plat_event returns PE_WAKE */
void plat_title(const char *title);
void plat_progress(double fraction);                   /* 0..1: shown on the button in the taskbar (Linux: in front of the title); < 0: nothing */
void plat_keep_awake(bool on);                         /* the computer does not go to sleep by itself (Windows; the screen may) */
void plat_attention(void);                             /* the button in the taskbar flashes, when the user is in another program */
void plat_icon(const u32 *argb, int size);             /* square, 0xAARRGGBB */
void plat_cursor(PlatCursor c);
void plat_clipboard_set(const char *text);
char *plat_clipboard_get(void);                        /* NULL when there is no text */
void plat_open_folder(const char *path);               /* in the file manager of the system */
i64 plat_file_time(const char *path);                  /* time of the last change in seconds, 0 when the file is absent */
void plat_live_redraw(void (*fn)(void));               /* called while the user drags the window border (Windows) */
const char *plat_dropped(void);

/* File choosers of the system. Returns false when the system has none (Linux): the program then shows its own. */
typedef enum { PICK_OPEN, PICK_SAVE, PICK_FOLDER } PickMode;
bool plat_pick(PickMode mode, const char *title, const char *start, const char *filter_ext, char **chosen);  /* chosen NULL: cancelled */
#endif
