/* plat_win.c - the window on Windows, with user32, gdi32, comdlg32 and shell32 only. */
#ifdef _WIN32
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0601
#include <windows.h>
#include <windowsx.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <objbase.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#undef MOD_SHIFT                                           /* windows.h has its own (for hot keys), ours are in plat.h */
#undef MOD_ALT
#include "plat.h"

#define WM_BUDDY_WAKE (WM_APP + 1)
enum { QUEUE = 256 };

static struct {
    HWND w;
    bool own_icon;                 /* the window uses the icon linked into the program */
    int width, height, min_w, min_h;
    double scale;
    PlatEvent queue[QUEUE];        /* events made by the window procedure, read by plat_event */
    int head, count;
    HCURSOR cursors[8];
    PlatCursor cursor;
    bool tracking;                 /* asked for WM_MOUSELEAVE */
    bool sizing;                   /* the user drags the border: Windows runs its own loop, so we draw from WM_SIZE */
    void (*live)(void);
    LONG woken;                    /* a wake message is on its way */
    WCHAR high;                    /* first half of a character outside the basic plane */
    char dropped[4096];
    HICON icon;
    int buttons;                   /* mouse buttons that are down, for the capture */
} W;

/* ---- text: the program uses UTF-8, Windows UTF-16 ---- */
static WCHAR *wide_text(const char *s) {
    if (!s) s = "";
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    WCHAR *w = calloc((size_t)n + 2, sizeof(WCHAR));
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}
static WCHAR *wide_path(const char *s) {                    /* with \ as Windows dialogs want it */
    WCHAR *w = wide_text(s);
    for (WCHAR *p = w; *p; p++) if (*p == L'/') *p = L'\\';
    return w;
}
static char *utf8_text(const WCHAR *w) {                    /* from mem: freed with mem_free */
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s = NEW(char, n + 1);
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
    return s;
}

static void push(PlatEvent e) {
    if (W.count == QUEUE) {                                  /* full: a new move replaces the newest event if that is a move too */
        PlatEvent *last = &W.queue[(W.head + W.count - 1) % QUEUE];
        if (e.type == PE_MOVE && last->type == PE_MOVE) *last = e;
        return;
    }
    if (e.type == PE_MOVE && W.count) {                      /* only the latest position matters */
        PlatEvent *last = &W.queue[(W.head + W.count - 1) % QUEUE];
        if (last->type == PE_MOVE) { *last = e; return; }
    }
    W.queue[(W.head + W.count++) % QUEUE] = e;
}
static int mods_now(void) {
    return (GetKeyState(VK_SHIFT) < 0 ? MOD_SHIFT : 0) | (GetKeyState(VK_CONTROL) < 0 ? MOD_CTRL : 0) | (GetKeyState(VK_MENU) < 0 ? MOD_ALT : 0);
}
bool plat_key_held(int key) {
    int vk = key == KEY_LEFT ? VK_LEFT : key == KEY_RIGHT ? VK_RIGHT : key == KEY_UP ? VK_UP : key == KEY_DOWN ? VK_DOWN : key == ' ' || (key >= 'A' && key <= 'Z') ? key : 0;
    return vk && GetKeyState(vk) < 0;
}
static int key_of(WPARAM vk) {
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return (int)vk;
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return '0' + (int)(vk - VK_NUMPAD0);
    if (vk >= VK_F1 && vk <= VK_F12) return KEY_F1 + (int)(vk - VK_F1);
    switch (vk) {
    case VK_ESCAPE: return KEY_ESCAPE;
    case VK_RETURN: return KEY_ENTER;
    case VK_TAB: return KEY_TAB;
    case VK_BACK: return KEY_BACKSPACE;
    case VK_DELETE: return KEY_DELETE;
    case VK_LEFT: return KEY_LEFT;
    case VK_RIGHT: return KEY_RIGHT;
    case VK_UP: return KEY_UP;
    case VK_DOWN: return KEY_DOWN;
    case VK_HOME: return KEY_HOME;
    case VK_END: return KEY_END;
    case VK_PRIOR: return KEY_PAGEUP;
    case VK_NEXT: return KEY_PAGEDOWN;
    case VK_SPACE: return ' ';
    case VK_OEM_4: return '[';
    case VK_OEM_6: return ']';
    case VK_OEM_MINUS: case VK_SUBTRACT: return '-';
    case VK_OEM_PLUS: case VK_ADD: return '=';
    case VK_OEM_COMMA: return ',';
    case VK_OEM_PERIOD: case VK_DECIMAL: return '.';
    case VK_OEM_2: case VK_DIVIDE: return '/';
    case VK_OEM_1: return ';';
    }
    return 0;
}

static void mouse_at(PlatEventType type, int button, LPARAM lp) {
    PlatEvent e = { .type = type, .x = GET_X_LPARAM(lp), .y = GET_Y_LPARAM(lp), .button = button, .mods = mods_now() };
    push(e);
}
static void button_event(HWND w, bool down, int button, LPARAM lp) {
    /* the capture keeps a drag alive when the mouse leaves the window */
    if (down) { if (!W.buttons) SetCapture(w); W.buttons |= 1 << button; }
    else { W.buttons &= ~(1 << button); if (!W.buttons) ReleaseCapture(); }
    mouse_at(down ? PE_DOWN : PE_UP, button, lp);
}

static LRESULT CALLBACK window_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CLOSE: push((PlatEvent){ .type = PE_CLOSE }); return 0;      /* the program decides (unsaved changes) */
    case WM_ERASEBKGND: return 1;                                        /* we fill every pixel ourselves: no flicker */
    case WM_PAINT:
        ValidateRect(w, NULL);
        if (W.sizing && W.live) W.live();
        else push((PlatEvent){ .type = PE_REDRAW });
        return 0;
    case WM_SIZE:
        if (wp == SIZE_MINIMIZED) return 0;
        W.width = LOWORD(lp); W.height = HIWORD(lp);
        if (W.sizing && W.live) W.live();
        else push((PlatEvent){ .type = PE_RESIZE, .x = W.width, .y = W.height });
        return 0;
    case WM_ENTERSIZEMOVE: W.sizing = true; return 0;
    case WM_EXITSIZEMOVE:
        W.sizing = false;
        push((PlatEvent){ .type = PE_RESIZE, .x = W.width, .y = W.height });
        return 0;
    case WM_GETMINMAXINFO: {
        RECT r = { 0, 0, W.min_w, W.min_h };
        AdjustWindowRectEx(&r, (DWORD)GetWindowLongPtrW(w, GWL_STYLE), FALSE, (DWORD)GetWindowLongPtrW(w, GWL_EXSTYLE));
        MINMAXINFO *m = (MINMAXINFO *)lp;
        m->ptMinTrackSize.x = r.right - r.left;
        m->ptMinTrackSize.y = r.bottom - r.top;
        return 0;
    }
    case WM_MOUSEMOVE:
        if (!W.tracking) {
            TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, w, 0 };
            TrackMouseEvent(&t);
            W.tracking = true;
        }
        mouse_at(PE_MOVE, 0, lp);
        return 0;
    case WM_KILLFOCUS: push((PlatEvent){ .type = PE_BLUR }); return 0;
    case WM_MOUSELEAVE: W.tracking = false; push((PlatEvent){ .type = PE_LEAVE }); return 0;
    case WM_LBUTTONDOWN: button_event(w, true, 0, lp); return 0;
    case WM_LBUTTONUP: button_event(w, false, 0, lp); return 0;
    case WM_MBUTTONDOWN: button_event(w, true, 1, lp); return 0;
    case WM_MBUTTONUP: button_event(w, false, 1, lp); return 0;
    case WM_RBUTTONDOWN: button_event(w, true, 2, lp); return 0;
    case WM_RBUTTONUP: button_event(w, false, 2, lp); return 0;
    case WM_CAPTURECHANGED: W.buttons = 0; return 0;
    case WM_MOUSEWHEEL: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };                /* screen coordinates */
        ScreenToClient(w, &p);
        PlatEvent e = { .type = PE_WHEEL, .x = p.x, .y = p.y, .mods = mods_now(), .wheel = (float)GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA };
        push(e);
        return 0;
    }
    case WM_KEYDOWN: case WM_SYSKEYDOWN: {
        int key = key_of(wp);
        if (key) push((PlatEvent){ .type = PE_KEY, .key = key, .mods = mods_now() });
        if (msg == WM_SYSKEYDOWN && wp != VK_F10) break;                 /* Alt+F4 and the window menu keep working */
        return 0;
    }
    case WM_CHAR: {
        WCHAR c = (WCHAR)wp;
        if (c >= 0xd800 && c < 0xdc00) { W.high = c; return 0; }         /* the second half follows */
        WCHAR pair[3] = { 0, 0, 0 };
        if (c >= 0xdc00 && c < 0xe000 && W.high) { pair[0] = W.high; pair[1] = c; }
        else pair[0] = c;
        W.high = 0;
        if (pair[0] < 32 || pair[0] == 127) return 0;                    /* Enter, Backspace, Ctrl+letter: these are keys */
        PlatEvent e = { .type = PE_TEXT };
        WideCharToMultiByte(CP_UTF8, 0, pair, -1, e.text, sizeof e.text - 1, NULL, NULL);
        push(e);
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) { SetCursor(W.cursors[W.cursor]); return TRUE; }
        break;
    case WM_DROPFILES: {
        HDROP drop = (HDROP)wp;
        WCHAR name[2048];
        if (DragQueryFileW(drop, 0, name, 2048)) {
            WideCharToMultiByte(CP_UTF8, 0, name, -1, W.dropped, sizeof W.dropped - 1, NULL, NULL);
            push((PlatEvent){ .type = PE_DROP });
        }
        DragFinish(drop);
        return 0;
    }
    case WM_BUDDY_WAKE:
        InterlockedExchange(&W.woken, 0);
        push((PlatEvent){ .type = PE_WAKE });
        return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

static double find_scale(void) {
    const char *e = getenv("BUDDY_SCALE");
    if (e && atof(e) >= 0.5 && atof(e) <= 4) return atof(e);
    HDC dc = GetDC(NULL);
    double s = GetDeviceCaps(dc, LOGPIXELSX) / 96.0;
    ReleaseDC(NULL, dc);
    s = (int)(s * 4 + 0.5) / 4.0;                           /* steps of 25 % */
    return CLAMP(s, 1.0, 4.0);
}

void plat_open(const char *title, int w, int h, int min_w, int min_h) {
    /* We draw at the scale of the screen ourselves; without this Windows would stretch the window (blurred text). */
    SetProcessDPIAware();
    W.scale = find_scale();
    HINSTANCE inst = GetModuleHandleW(NULL);
    W.cursors[CUR_ARROW] = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    W.cursors[CUR_TEXT] = LoadCursorW(NULL, (LPCWSTR)IDC_IBEAM);
    W.cursors[CUR_HAND] = LoadCursorW(NULL, (LPCWSTR)IDC_HAND);
    W.cursors[CUR_CROSS] = LoadCursorW(NULL, (LPCWSTR)IDC_CROSS);
    W.cursors[CUR_SIZE_H] = LoadCursorW(NULL, (LPCWSTR)IDC_SIZEWE);
    W.cursors[CUR_SIZE_V] = LoadCursorW(NULL, (LPCWSTR)IDC_SIZENS);
    W.cursors[CUR_MOVE] = LoadCursorW(NULL, (LPCWSTR)IDC_SIZEALL);
    W.cursors[CUR_NONE] = NULL;
    WNDCLASSEXW c = { .cbSize = sizeof c, .lpfnWndProc = window_proc, .hInstance = inst, .lpszClassName = L"buddy_window",
                      .hCursor = W.cursors[CUR_ARROW], .hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION) };
    /* the icon linked into the program (assets/buddy.ico, resource 1): Windows picks the size that fits each place */
    HICON big = LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0);
    HICON small = LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    if (big) { c.hIcon = big; c.hIconSm = small ? small : big; W.own_icon = true; }
    if (!RegisterClassExW(&c)) fail("cannot make the window (RegisterClassEx failed)");
    W.min_w = (int)(min_w * W.scale); W.min_h = (int)(min_h * W.scale);
    /* not larger than the work area of the screen (1366 x 768 laptops) */
    RECT area = { 0, 0, 1280, 720 };
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    DWORD style = WS_OVERLAPPEDWINDOW;
    RECT r = { 0, 0, (int)(w * W.scale), (int)(h * W.scale) };
    AdjustWindowRectEx(&r, style, FALSE, 0);
    int ww = MIN(r.right - r.left, area.right - area.left), wh = MIN(r.bottom - r.top, area.bottom - area.top);
    int x = area.left + (area.right - area.left - ww) / 2, y = area.top + (area.bottom - area.top - wh) / 2;
    WCHAR *t = wide_text(title);
    W.w = CreateWindowExW(0, L"buddy_window", t, style, x, y, ww, wh, NULL, NULL, inst, NULL);
    free(t);
    if (!W.w) fail("cannot make the window (CreateWindowEx failed)");
    RECT client;
    GetClientRect(W.w, &client);
    W.width = client.right; W.height = client.bottom;
    DragAcceptFiles(W.w, TRUE);
    ShowWindow(W.w, SW_SHOWNORMAL);
    UpdateWindow(W.w);
}

void plat_close(void) {
    if (W.w) DestroyWindow(W.w);
    W.w = NULL;
    if (W.icon) DestroyIcon(W.icon);
    W.icon = NULL;
}
void plat_fatal(const char *text) {
    WCHAR *w = wide_text(text);
    MessageBoxW(W.w, w, L"buddy", MB_OK | MB_ICONERROR);
    free(w);
}
double plat_scale(void) { return W.scale > 0 ? W.scale : 1.0; }
void plat_size(int *w, int *h) { *w = W.width; *h = W.height; }

void plat_present(const u32 *pixels, int w, int h) {
    if (!W.w || w <= 0 || h <= 0) return;
    BITMAPINFO bi = {0};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;                             /* top row first */
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    HDC dc = GetDC(W.w);
    SetDIBitsToDevice(dc, 0, 0, (DWORD)w, (DWORD)h, 0, 0, 0, (UINT)h, pixels, &bi, DIB_RGB_COLORS);
    ReleaseDC(W.w, dc);
}

bool plat_vsync(void) {                                     /* the desktop compositor of Windows: waits for its next picture */
    static HRESULT (WINAPI *flush)(void);
    static bool looked;
    if (!looked) {
        looked = true;
        HMODULE dll = LoadLibraryExW(L"dwmapi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (dll) flush = (HRESULT (WINAPI *)(void))(void *)GetProcAddress(dll, "DwmFlush");
    }
    return flush && flush() == S_OK;
}

static bool pop(PlatEvent *e) {
    if (!W.count) return false;
    *e = W.queue[W.head];
    W.head = (W.head + 1) % QUEUE;
    W.count--;
    return true;
}
bool plat_event(PlatEvent *e, int wait_ms) {
    /* a plain wait on Windows ends on the next tick of its clock, 15.6 ms apart: 1 ms can become 16, and movement would show
       every second picture only. A precise timer (Windows 10 and later) wakes us on time, without a faster clock for all. */
    static HANDLE timer;
    static bool looked;
    if (!looked) { looked = true; timer = CreateWaitableTimerExW(NULL, NULL, 0x2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS); }
    LARGE_INTEGER hz, at, start;
    QueryPerformanceFrequency(&hz); QueryPerformanceCounter(&start);
    for (;;) {
        if (pop(e)) return true;
        MSG m;
        while (W.count < QUEUE / 2 && PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        if (pop(e)) return true;
        DWORD left = INFINITE;
        DWORD timers = 0;
        if (wait_ms >= 0) {
            QueryPerformanceCounter(&at);
            double ms = wait_ms - (double)(at.QuadPart - start.QuadPart) * 1000 / (double)hz.QuadPart;
            if (ms <= 0) return false;
            left = (DWORD)ms + 1;
            LARGE_INTEGER due = { .QuadPart = -(LONGLONG)(ms * 10000) - 1 };    /* in 100 ns, below zero: from now */
            if (timer && ms < 100 && SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) timers = 1;
        }
        MsgWaitForMultipleObjects(timers, &timer, FALSE, left, QS_ALLINPUT);   /* sleeps: no processor time while idle */
    }
}
void plat_wake(void) {
    /* one message is enough however often we are called before it is read */
    if (W.w && !InterlockedExchange(&W.woken, 1)) {
        if (!PostMessageW(W.w, WM_BUDDY_WAKE, 0, 0)) InterlockedExchange(&W.woken, 0);
    }
}

/* the taskbar (Windows 7 and later); without it these do nothing */
static ITaskbarList3 *taskbar(void) {
    static ITaskbarList3 *t;
    static bool tried;
    if (tried) return t;
    tried = true;
    static const GUID list = { 0x56fdf344, 0xfd6d, 0x11d0, { 0x95, 0x8a, 0x00, 0x60, 0x97, 0xc9, 0xa0, 0x90 } };
    static const GUID list3 = { 0xea1afb91, 0x9e28, 0x4b86, { 0x90, 0xe9, 0x9e, 0x9f, 0x8a, 0x5e, 0xef, 0xaf } };
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(CoCreateInstance(&list, NULL, CLSCTX_INPROC_SERVER, &list3, (void **)&t))) t = NULL;
    else if (FAILED(t->lpVtbl->HrInit(t))) { t->lpVtbl->Release(t); t = NULL; }
    return t;
}
void plat_progress(double f) {
    ITaskbarList3 *t = W.w ? taskbar() : NULL;
    if (!t) return;
    if (f < 0) { t->lpVtbl->SetProgressState(t, W.w, TBPF_NOPROGRESS); return; }
    t->lpVtbl->SetProgressState(t, W.w, TBPF_NORMAL);
    t->lpVtbl->SetProgressValue(t, W.w, (ULONGLONG)(CLAMP(f, 0, 1) * 1000), 1000);
}
void plat_keep_awake(bool on) { SetThreadExecutionState(on ? ES_CONTINUOUS | ES_SYSTEM_REQUIRED : ES_CONTINUOUS); }
void plat_attention(void) {
    if (!W.w || GetForegroundWindow() == W.w) return;
    FLASHWINFO f = { sizeof f, W.w, FLASHW_TRAY, 1, 0 };
    FlashWindowEx(&f);
}
void plat_title(const char *title) {
    if (!W.w) return;
    WCHAR *t = wide_text(title);
    SetWindowTextW(W.w, t);
    free(t);
}

void plat_icon(const u32 *argb, int size) {
    if (!W.w || size <= 0 || W.own_icon) return;              /* the linked icon has every size, this picture only one */
    BITMAPV5HEADER bh = {0};
    bh.bV5Size = sizeof bh;
    bh.bV5Width = size;
    bh.bV5Height = -size;
    bh.bV5Planes = 1;
    bh.bV5BitCount = 32;
    bh.bV5Compression = BI_BITFIELDS;
    bh.bV5RedMask = 0x00ff0000; bh.bV5GreenMask = 0x0000ff00; bh.bV5BlueMask = 0x000000ff; bh.bV5AlphaMask = 0xff000000;
    void *bits = NULL;
    HDC dc = GetDC(NULL);
    HBITMAP colour = CreateDIBSection(dc, (BITMAPINFO *)&bh, DIB_RGB_COLORS, &bits, NULL, 0);
    ReleaseDC(NULL, dc);
    HBITMAP mask = CreateBitmap(size, size, 1, 1, NULL);
    if (colour && mask && bits) {
        memcpy(bits, argb, sizeof(u32) * (size_t)size * (size_t)size);
        ICONINFO info = { TRUE, 0, 0, mask, colour };
        HICON icon = CreateIconIndirect(&info);
        if (icon) {
            SendMessageW(W.w, WM_SETICON, ICON_BIG, (LPARAM)icon);
            SendMessageW(W.w, WM_SETICON, ICON_SMALL, (LPARAM)icon);
            if (W.icon) DestroyIcon(W.icon);
            W.icon = icon;
        }
    }
    if (colour) DeleteObject(colour);
    if (mask) DeleteObject(mask);
}

void plat_cursor(PlatCursor c) {
    if (c == W.cursor) return;
    W.cursor = c;
    POINT p;
    RECT r;
    if (GetCursorPos(&p) && GetClientRect(W.w, &r) && ScreenToClient(W.w, &p) && PtInRect(&r, p)) SetCursor(W.cursors[c]);
}

void plat_clipboard_set(const char *text) {
    if (!W.w || !OpenClipboard(W.w)) return;
    EmptyClipboard();
    WCHAR *w = wide_text(text);
    size_t bytes = (wcslen(w) + 1) * sizeof(WCHAR);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (h) {
        void *p = GlobalLock(h);
        if (p) { memcpy(p, w, bytes); GlobalUnlock(h); }
        if (!p || !SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h);   /* on success Windows owns the memory */
    }
    free(w);
    CloseClipboard();
}
char *plat_clipboard_get(void) {
    if (!W.w || !IsClipboardFormatAvailable(CF_UNICODETEXT) || !OpenClipboard(W.w)) return NULL;
    char *out = NULL;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    const WCHAR *w = h ? GlobalLock(h) : NULL;
    if (w) { out = utf8_text(w); GlobalUnlock(h); }
    CloseClipboard();
    return out;
}

void plat_open_folder(const char *path) {
    WCHAR *w = wide_path(path);
    ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL);
    free(w);
}
i64 plat_file_time(const char *path) {
    WCHAR *w = wide_path(path);
    struct _stat64 s;
    i64 t = _wstat64(w, &s) ? 0 : (i64)s.st_mtime;
    free(w);
    return t;
}
void plat_live_redraw(void (*fn)(void)) { W.live = fn; }
const char *plat_dropped(void) { return W.dropped[0] ? W.dropped : NULL; }

/* ---- the file choosers of Windows ---- */
static int CALLBACK browse_start(HWND w, UINT msg, LPARAM lp, LPARAM data) {
    (void)lp;
    if (msg == BFFM_INITIALIZED && data) SendMessageW(w, BFFM_SETSELECTIONW, TRUE, data);   /* open at the start folder */
    return 0;
}
/* After a system dialog the mouse state we remember can be stale (a button released over the dialog). */
static void after_dialog(void) {
    W.buttons = 0;
    W.tracking = false;
    push((PlatEvent){ .type = PE_LEAVE });
    push((PlatEvent){ .type = PE_REDRAW });
}
bool plat_pick(PickMode mode, const char *title, const char *start, const char *filter_ext, char **chosen) {
    *chosen = NULL;
    WCHAR *wtitle = wide_text(title);
    WCHAR *wstart = wide_path(start && *start ? start : "");
    DWORD attr = *wstart ? GetFileAttributesW(wstart) : INVALID_FILE_ATTRIBUTES;
    bool start_is_dir = attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
    if (mode == PICK_FOLDER) {
        HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);    /* the new-style folder dialog needs it */
        WCHAR *dir = wstart;
        WCHAR parent[2048];
        if (*wstart && !start_is_dir) {                                  /* a file (or a folder that is gone): its folder */
            snwprintf(parent, 2048, L"%ls", wstart);
            WCHAR *slash = wcsrchr(parent, L'\\');
            if (slash) *slash = 0;
            dir = parent;
        }
        BROWSEINFOW bi = { .hwndOwner = W.w, .lpszTitle = wtitle, .ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE,
                           .lpfn = browse_start, .lParam = *dir ? (LPARAM)dir : 0 };
        LPITEMIDLIST item = SHBrowseForFolderW(&bi);
        if (item) {
            WCHAR path[MAX_PATH + 1];
            if (SHGetPathFromIDListW(item, path)) *chosen = utf8_text(path);
            CoTaskMemFree(item);
        }
        if (SUCCEEDED(com)) CoUninitialize();
    } else {
        WCHAR file[2048] = L"", dir[2048] = L"", filter[256] = L"", ext[32] = L"";
        if (start_is_dir) snwprintf(dir, 2048, L"%ls", wstart);
        else if (*wstart) {                                              /* folder + file name */
            snwprintf(dir, 2048, L"%ls", wstart);
            WCHAR *slash = wcsrchr(dir, L'\\');
            if (slash) { snwprintf(file, 2048, L"%ls", slash + 1); *slash = 0; }
            else { snwprintf(file, 2048, L"%ls", wstart); dir[0] = 0; }
            if (mode == PICK_OPEN) file[0] = 0;
        }
        if (filter_ext && *filter_ext) {                                 /* ".json" becomes "*.json\0*.json\0All files\0*.*\0\0" */
            /* several kinds, ".png .pdf": "*.png;*.pdf"; the first is the one a name without any gets */
            WCHAR *we = wide_text(filter_ext), kinds[64] = L"";
            size_t m = 0;
            for (const WCHAR *p = we; *p && m < 48; ) {
                size_t len = wcscspn(p, L" ");
                m += (size_t)snwprintf(kinds + m, 64 - m, L"%ls*%.*ls", m ? L";" : L"", (int)MIN(len, 10), p);
                p += len + wcsspn(p + len, L" ");
            }
            snwprintf(ext, 32, L"%.*ls", (int)wcscspn(we + 1, L" "), we + 1);
            size_t n = (size_t)snwprintf(filter, 200, L"%ls", kinds) + 1;
            n += (size_t)snwprintf(filter + n, 200 - n, L"%ls", kinds) + 1;
            n += (size_t)snwprintf(filter + n, 200 - n, L"All files") + 1;
            n += (size_t)snwprintf(filter + n, 200 - n, L"*.*") + 1;
            filter[n] = 0;
            free(we);
        }
        OPENFILENAMEW of = { .lStructSize = sizeof of, .hwndOwner = W.w, .lpstrFile = file, .nMaxFile = 2048, .lpstrTitle = wtitle,
                             .lpstrInitialDir = dir[0] ? dir : NULL, .lpstrFilter = filter[0] ? filter : NULL,
                             .lpstrDefExt = ext[0] ? ext : NULL };
        of.Flags = OFN_NOCHANGEDIR | OFN_HIDEREADONLY | OFN_EXPLORER;
        BOOL ok;
        if (mode == PICK_OPEN) { of.Flags |= OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST; ok = GetOpenFileNameW(&of); }
        else { of.Flags |= OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST; ok = GetSaveFileNameW(&of); }
        if (ok) *chosen = utf8_text(file);
    }
    free(wtitle); free(wstart);
    after_dialog();
    return true;
}
#else
typedef int plat_win_not_used;                             /* this file is for Windows only */
#endif
