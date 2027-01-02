/* plat_x11.c - the window on Linux, with Xlib only. */
#ifndef _WIN32
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/Xresource.h>
#include <X11/keysym.h>
#include <X11/cursorfont.h>
#include "plat.h"

static struct {
    Display *d;
    Window w;
    GC gc;
    Visual *visual;
    int depth, width, height;
    XIM im;
    XIC ic;
    Atom wm_delete, clipboard, utf8, targets, paste_prop, net_icon, net_name;
    int pipe_r, pipe_w;
    double scale;
    Cursor cursors[8];
    PlatCursor cursor;
    char *clip;                    /* what we offer to other programs */
    PlatEvent queue[8];            /* events made from one X event (key + text) */
    int queued;
    bool swap;                     /* the server wants the other byte order */
} X;

static double find_scale(void) {
    const char *e = getenv("BUDDY_SCALE");
    if (e && atof(e) >= 0.5 && atof(e) <= 4) return atof(e);
    const char *dpi = XGetDefault(X.d, "Xft", "dpi");
    double s = dpi && atof(dpi) > 0 ? atof(dpi) / 96.0 : 1.0;
    if (!dpi) {
        e = getenv("GDK_SCALE");
        if (e && atof(e) >= 1) s = atof(e);
    }
    s = (int)(s * 4 + 0.5) / 4.0;                       /* steps of 25 % */
    return CLAMP(s, 1.0, 4.0);
}

void plat_open(const char *title, int w, int h, int min_w, int min_h) {
    setlocale(LC_CTYPE, "");
    XInitThreads();
    X.d = XOpenDisplay(NULL);
    if (!X.d) fail("cannot open the display (is DISPLAY set?)");
    int screen = DefaultScreen(X.d);
    X.visual = DefaultVisual(X.d, screen);
    X.depth = DefaultDepth(X.d, screen);
    if (X.depth != 24 && X.depth != 32) fail("the display has %d-bit colour; 24-bit is needed", X.depth);
    X.swap = ImageByteOrder(X.d) != LSBFirst;
    X.scale = find_scale();
    int sw = DisplayWidth(X.d, screen), sh = DisplayHeight(X.d, screen);
    X.width = MIN((int)(w * X.scale), sw - 20);
    X.height = MIN((int)(h * X.scale), sh - 60);
    XSetWindowAttributes a = {0};
    a.background_pixmap = None;
    a.bit_gravity = NorthWestGravity;
    a.event_mask = ExposureMask | KeyPressMask | KeyReleaseMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask |
                   StructureNotifyMask | FocusChangeMask | LeaveWindowMask | PropertyChangeMask;
    X.w = XCreateWindow(X.d, RootWindow(X.d, screen), 0, 0, (unsigned)X.width, (unsigned)X.height, 0, X.depth, InputOutput, X.visual,
                        CWBackPixmap | CWBitGravity | CWEventMask, &a);
    X.gc = XCreateGC(X.d, X.w, 0, NULL);
    X.wm_delete = XInternAtom(X.d, "WM_DELETE_WINDOW", False);
    X.clipboard = XInternAtom(X.d, "CLIPBOARD", False);
    X.utf8 = XInternAtom(X.d, "UTF8_STRING", False);
    X.targets = XInternAtom(X.d, "TARGETS", False);
    X.paste_prop = XInternAtom(X.d, "BUDDY_PASTE", False);
    X.net_icon = XInternAtom(X.d, "_NET_WM_ICON", False);
    X.net_name = XInternAtom(X.d, "_NET_WM_NAME", False);
    XSetWMProtocols(X.d, X.w, &X.wm_delete, 1);
    XSizeHints *hints = XAllocSizeHints();
    hints->flags = PMinSize;
    hints->min_width = MIN((int)(min_w * X.scale), sw);
    hints->min_height = MIN((int)(min_h * X.scale), sh);
    XSetWMNormalHints(X.d, X.w, hints);
    XFree(hints);
    XClassHint *cls = XAllocClassHint();
    cls->res_name = "buddy"; cls->res_class = "Buddy";
    XSetClassHint(X.d, X.w, cls);
    XFree(cls);
    plat_title(title);
    XSetLocaleModifiers("");
    X.im = XOpenIM(X.d, NULL, NULL, NULL);
    if (!X.im) { XSetLocaleModifiers("@im=none"); X.im = XOpenIM(X.d, NULL, NULL, NULL); }
    if (X.im) X.ic = XCreateIC(X.im, XNInputStyle, XIMPreeditNothing | XIMStatusNothing, XNClientWindow, X.w, XNFocusWindow, X.w, NULL);
    static const unsigned shapes[] = { XC_left_ptr, XC_xterm, XC_hand2, XC_crosshair, XC_sb_h_double_arrow, XC_sb_v_double_arrow, XC_fleur };
    for (int i = 0; i < COUNT(shapes); i++) X.cursors[i] = XCreateFontCursor(X.d, shapes[i]);
    char none[1] = {0};
    Pixmap blank = XCreateBitmapFromData(X.d, X.w, none, 1, 1);
    XColor black = {0};
    X.cursors[CUR_NONE] = XCreatePixmapCursor(X.d, blank, blank, &black, &black, 0, 0);
    int fds[2];
    if (pipe(fds)) fail("cannot create a pipe");
    X.pipe_r = fds[0]; X.pipe_w = fds[1];
    fcntl(X.pipe_r, F_SETFL, O_NONBLOCK);
    fcntl(X.pipe_w, F_SETFL, O_NONBLOCK);
    XMapWindow(X.d, X.w);
    XFlush(X.d);
}

void plat_close(void) {
    if (!X.d) return;
    if (X.ic) XDestroyIC(X.ic);
    if (X.im) XCloseIM(X.im);
    XDestroyWindow(X.d, X.w);
    XCloseDisplay(X.d);
    X.d = NULL;
}

double plat_scale(void) { return X.scale; }
void plat_size(int *w, int *h) { *w = X.width; *h = X.height; }

void plat_present(const u32 *pixels, int w, int h) {
    if (!X.d || w <= 0 || h <= 0) return;
    XImage *im = XCreateImage(X.d, X.visual, (unsigned)X.depth, ZPixmap, 0, (char *)pixels, (unsigned)w, (unsigned)h, 32, w * 4);
    if (!im) return;
    im->byte_order = LSBFirst;
    union { u32 v; u8 b[4]; } probe = { 1 };
    if (!probe.b[0]) im->byte_order = MSBFirst;
    XPutImage(X.d, X.w, X.gc, im, 0, 0, 0, 0, (unsigned)w, (unsigned)h);
    im->data = NULL;
    XDestroyImage(im);
    XFlush(X.d);
}

bool plat_vsync(void) { if (X.d) XSync(X.d, False); return false; }

static char own_title[600];
static int percent = -1;
static void show_title(void) {
    char t[640];
    if (percent >= 0) snprintf(t, sizeof t, "%d %% - %s", percent, own_title); else snprintf(t, sizeof t, "%s", own_title);
    XStoreName(X.d, X.w, t);
    XChangeProperty(X.d, X.w, X.net_name, X.utf8, 8, PropModeReplace, (const unsigned char *)t, (int)strlen(t));
}
void plat_title(const char *title) {
    if (!X.d) return;
    snprintf(own_title, sizeof own_title, "%s", title);
    show_title();
}
void plat_progress(double f) {
    int p = f < 0 ? -1 : (int)(CLAMP(f, 0, 1) * 100);
    if (!X.d || p == percent) return;
    percent = p;
    show_title();
}
void plat_keep_awake(bool on) { (void)on; }
void plat_attention(void) {
    Window has;
    int revert;
    if (!X.d) return;
    XGetInputFocus(X.d, &has, &revert);
    if (has == X.w) return;
    XEvent e = {0};
    e.xclient.type = ClientMessage; e.xclient.window = X.w; e.xclient.format = 32;
    e.xclient.message_type = XInternAtom(X.d, "_NET_WM_STATE", False);
    e.xclient.data.l[0] = 1;                                /* add; the window manager takes it away when the window is used */
    e.xclient.data.l[1] = (long)XInternAtom(X.d, "_NET_WM_STATE_DEMANDS_ATTENTION", False);
    XSendEvent(X.d, DefaultRootWindow(X.d), False, SubstructureNotifyMask | SubstructureRedirectMask, &e);
}

void plat_icon(const u32 *argb, int size) {
    if (!X.d) return;
    unsigned long *v = malloc(sizeof(unsigned long) * (size_t)(2 + size * size));       /* the format wants longs */
    v[0] = v[1] = (unsigned long)size;
    for (int i = 0; i < size * size; i++) v[2 + i] = argb[i];
    XChangeProperty(X.d, X.w, X.net_icon, XA_CARDINAL, 32, PropModeReplace, (unsigned char *)v, 2 + size * size);
    free(v);
}

void plat_cursor(PlatCursor c) {
    if (!X.d || c == X.cursor) return;
    X.cursor = c;
    XDefineCursor(X.d, X.w, X.cursors[c]);
}

void plat_wake(void) {
    char c = 1;
    if (X.pipe_w && write(X.pipe_w, &c, 1) < 0) { /* the pipe is full: a wake-up is already waiting */ }
}

bool plat_key_held(int key) {
    KeySym k = key == KEY_LEFT ? XK_Left : key == KEY_RIGHT ? XK_Right : key == KEY_UP ? XK_Up : key == KEY_DOWN ? XK_Down :
               key == ' ' ? XK_space : key >= 'A' && key <= 'Z' ? (KeySym)(XK_a + (key - 'A')) : 0;
    KeyCode c = k ? XKeysymToKeycode(X.d, k) : 0;
    char down[32];
    if (!c) return false;
    XQueryKeymap(X.d, down);
    return down[c / 8] >> (c % 8) & 1;
}
static int key_of(KeySym k) {
    if (k >= XK_a && k <= XK_z) return (int)(k - XK_a + 'A');
    if (k >= XK_A && k <= XK_Z) return (int)(k - XK_A + 'A');
    if (k >= XK_0 && k <= XK_9) return (int)(k - XK_0 + '0');
    if (k >= XK_KP_0 && k <= XK_KP_9) return (int)(k - XK_KP_0 + '0');
    if (k >= XK_F1 && k <= XK_F12) return (int)(KEY_F1 + (k - XK_F1));
    switch (k) {
    case XK_Escape: return KEY_ESCAPE;
    case XK_Return: case XK_KP_Enter: return KEY_ENTER;
    case XK_Tab: case XK_ISO_Left_Tab: return KEY_TAB;
    case XK_BackSpace: return KEY_BACKSPACE;
    case XK_Delete: case XK_KP_Delete: return KEY_DELETE;
    case XK_Left: case XK_KP_Left: return KEY_LEFT;
    case XK_Right: case XK_KP_Right: return KEY_RIGHT;
    case XK_Up: case XK_KP_Up: return KEY_UP;
    case XK_Down: case XK_KP_Down: return KEY_DOWN;
    case XK_Home: case XK_KP_Home: return KEY_HOME;
    case XK_End: case XK_KP_End: return KEY_END;
    case XK_Page_Up: case XK_KP_Page_Up: return KEY_PAGEUP;
    case XK_Page_Down: case XK_KP_Page_Down: return KEY_PAGEDOWN;
    case XK_space: return ' ';
    case XK_bracketleft: case XK_braceleft: return '[';
    case XK_bracketright: case XK_braceright: return ']';
    case XK_minus: case XK_underscore: case XK_KP_Subtract: return '-';
    case XK_equal: case XK_plus: case XK_KP_Add: return '=';
    case XK_comma: return ',';
    case XK_period: return '.';
    case XK_slash: return '/';
    default: return 0;
    }
}
static int mods_of(unsigned state) {
    return (state & ShiftMask ? MOD_SHIFT : 0) | (state & ControlMask ? MOD_CTRL : 0) | (state & Mod1Mask ? MOD_ALT : 0);
}
static void push(PlatEvent e) { if (X.queued < COUNT(X.queue)) X.queue[X.queued++] = e; }

/* another program asks for the text we copied */
static void answer_selection(XSelectionRequestEvent *r) {
    XSelectionEvent s = {0};
    s.type = SelectionNotify; s.requestor = r->requestor; s.selection = r->selection; s.target = r->target; s.time = r->time;
    s.property = None;
    Atom prop = r->property ? r->property : r->target;
    if (X.clip && r->target == X.targets) {
        Atom list[] = { X.targets, X.utf8, XA_STRING };
        XChangeProperty(X.d, r->requestor, prop, XA_ATOM, 32, PropModeReplace, (unsigned char *)list, 3);
        s.property = prop;
    } else if (X.clip && (r->target == X.utf8 || r->target == XA_STRING)) {
        XChangeProperty(X.d, r->requestor, prop, r->target, 8, PropModeReplace, (unsigned char *)X.clip, (int)strlen(X.clip));
        s.property = prop;
    }
    XSendEvent(X.d, r->requestor, False, 0, (XEvent *)&s);
}

static bool translate(XEvent *xe, PlatEvent *e) {
    memset(e, 0, sizeof *e);
    switch (xe->type) {
    case Expose:
        if (xe->xexpose.count) return false;
        e->type = PE_REDRAW; return true;
    case ConfigureNotify:
        if (xe->xconfigure.width == X.width && xe->xconfigure.height == X.height) return false;
        X.width = xe->xconfigure.width; X.height = xe->xconfigure.height;
        e->type = PE_RESIZE; e->x = X.width; e->y = X.height; return true;
    case ClientMessage:
        if ((Atom)xe->xclient.data.l[0] != X.wm_delete) return false;
        e->type = PE_CLOSE; return true;
    case MotionNotify:
        e->type = PE_MOVE; e->x = xe->xmotion.x; e->y = xe->xmotion.y; e->mods = mods_of(xe->xmotion.state); return true;
    case LeaveNotify:
        if (xe->xcrossing.mode != NotifyNormal) return false;
        e->type = PE_LEAVE; return true;
    case ButtonPress: case ButtonRelease: {
        int b = (int)xe->xbutton.button;
        e->x = xe->xbutton.x; e->y = xe->xbutton.y; e->mods = mods_of(xe->xbutton.state);
        if (b >= 4 && b <= 7) {
            if (xe->type == ButtonRelease || b > 5) return false;
            e->type = PE_WHEEL; e->wheel = b == 4 ? 1 : -1; return true;
        }
        if (b < 1 || b > 3) return false;
        e->type = xe->type == ButtonPress ? PE_DOWN : PE_UP;
        e->button = b - 1; return true;
    }
    case KeyPress: {
        char text[32] = {0};
        KeySym sym = 0;
        int n;
        if (X.ic) {
            Status st;
            n = Xutf8LookupString(X.ic, &xe->xkey, text, sizeof text - 1, &sym, &st);
            if (st == XBufferOverflow) n = 0;
        } else {
            n = XLookupString(&xe->xkey, text, sizeof text - 1, &sym, NULL);
            if (n == 1 && (u8)text[0] >= 0x80) { u8 c = (u8)text[0]; text[0] = (char)(0xc0 | (c >> 6)); text[1] = (char)(0x80 | (c & 0x3f)); n = 2; }
        }
        text[n > 0 ? n : 0] = 0;
        int mods = mods_of(xe->xkey.state);
        int key = key_of(XLookupKeysym(&xe->xkey, 0));
        if (!key) key = key_of(sym);
        bool have = false;
        if (key) { e->type = PE_KEY; e->key = key; e->mods = mods; have = true; }
        if (n > 0 && n < (int)sizeof e->text && (u8)text[0] >= 0x20 && text[0] != 0x7f && !(mods & (MOD_CTRL | MOD_ALT))) {
            PlatEvent t = {0};
            t.type = PE_TEXT; t.mods = mods;
            memcpy(t.text, text, (size_t)n);
            if (have) push(t); else { *e = t; have = true; }
        }
        return have;
    }
    case SelectionRequest:
        answer_selection(&xe->xselectionrequest); return false;
    case SelectionClear:
        free(X.clip); X.clip = NULL; return false;
    case MappingNotify:
        XRefreshKeyboardMapping(&xe->xmapping); return false;
    case FocusIn:
        if (X.ic) XSetICFocus(X.ic);
        return false;
    case FocusOut:
        if (X.ic) XUnsetICFocus(X.ic);
        if (xe->xfocus.mode != NotifyNormal) return false;      /* only for a moment: a shortcut of the desktop */
        e->type = PE_BLUR; return true;
    default: return false;
    }
}

bool plat_event(PlatEvent *e, int wait_ms) {
    double until = wait_ms < 0 ? 0 : now() + wait_ms / 1000.0;
    for (;;) {
        if (X.queued) { *e = X.queue[0]; memmove(X.queue, X.queue + 1, sizeof(PlatEvent) * (size_t)--X.queued); return true; }
        while (XPending(X.d)) {
            XEvent xe;
            XNextEvent(X.d, &xe);
            if (XFilterEvent(&xe, None)) continue;
            if (xe.type == MotionNotify) {                           /* only the latest position matters */
                XEvent next;
                while (XPending(X.d)) {
                    XPeekEvent(X.d, &next);
                    if (next.type != MotionNotify) break;
                    XNextEvent(X.d, &xe);
                }
            }
            if (translate(&xe, e)) return true;
            if (X.queued) break;
        }
        if (X.queued) continue;
        char buf[64];
        if (read(X.pipe_r, buf, sizeof buf) > 0) { memset(e, 0, sizeof *e); e->type = PE_WAKE; return true; }
        double left = wait_ms < 0 ? 3600 : until - now();
        if (wait_ms >= 0 && left <= 0) return false;
        fd_set set;
        FD_ZERO(&set);
        int xfd = ConnectionNumber(X.d);
        FD_SET(xfd, &set); FD_SET(X.pipe_r, &set);
        struct timeval tv = { (time_t)left, (suseconds_t)((left - (double)(time_t)left) * 1e6) };
        XFlush(X.d);
        select(MAX(xfd, X.pipe_r) + 1, &set, NULL, NULL, &tv);
    }
}

void plat_clipboard_set(const char *text) {
    if (!X.d) return;
    free(X.clip);
    X.clip = strdup(text);
    XSetSelectionOwner(X.d, X.clipboard, X.w, CurrentTime);
    XFlush(X.d);
}

char *plat_clipboard_get(void) {
    if (!X.d) return NULL;
    if (XGetSelectionOwner(X.d, X.clipboard) == X.w) return X.clip ? str_dup(X.clip) : NULL;
    XConvertSelection(X.d, X.clipboard, X.utf8, X.paste_prop, X.w, CurrentTime);
    XFlush(X.d);
    double until = now() + 0.5;
    while (now() < until) {
        XEvent xe;
        if (!XCheckTypedWindowEvent(X.d, X.w, SelectionNotify, &xe)) { sleep_ms(5); continue; }
        if (xe.xselection.property == None) return NULL;
        Atom type; int format; unsigned long n, left; unsigned char *data = NULL;
        XGetWindowProperty(X.d, X.w, X.paste_prop, 0, 1 << 20, True, AnyPropertyType, &type, &format, &n, &left, &data);
        char *out = data && format == 8 ? str_dupn((char *)data, n) : NULL;
        if (data) XFree(data);
        return out;
    }
    return NULL;
}

void plat_open_folder(const char *path) {
    pid_t p = fork();                                    /* twice: the file manager stays open and is not our child */
    if (p == 0) {
        if (fork() == 0) { execlp("xdg-open", "xdg-open", path, (char *)NULL); _exit(127); }
        _exit(0);
    }
    if (p > 0) waitpid(p, NULL, 0);
}

i64 plat_file_time(const char *path) {
    struct stat s;
    return stat(path, &s) ? 0 : (i64)s.st_mtime;
}
void plat_fatal(const char *text) { fprintf(stderr, "buddy: %s\n", text); }
void plat_live_redraw(void (*fn)(void)) { (void)fn; }
const char *plat_dropped(void) { return NULL; }
bool plat_pick(PickMode mode, const char *title, const char *start, const char *filter_ext, char **chosen) {
    (void)mode; (void)title; (void)start; (void)filter_ext; (void)chosen;
    return false;
}
#endif
