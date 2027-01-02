/* font.c - see font.h. The outlines are TrueType ones (lines and quadratic curves); a character is filled by adding up,
   per pixel, the area its outline covers (the "signed area" method), which gives smooth edges without a second pass. */
#include <math.h>
#include "font.h"

u32 utf8_next(const char **s) {
    const u8 *p = (const u8 *)*s;
    u32 c = *p;
    int n = c < 0x80 ? 0 : c >= 0xf0 && c < 0xf8 ? 3 : c >= 0xe0 && c < 0xf0 ? 2 : c >= 0xc2 && c < 0xe0 ? 1 : -1;
    if (n < 0) { *s += 1; return 0xfffd; }
    if (n) c &= 0x3fu >> n;
    for (int i = 1; i <= n; i++) {
        if ((p[i] & 0xc0) != 0x80) { *s += i; return 0xfffd; }
        c = c << 6 | (p[i] & 0x3f);
    }
    *s += n + 1;
    return c;
}
int utf8_put(u32 c, char out[5]) {
    int n;
    if (c < 0x80) { out[0] = (char)c; n = 1; }
    else if (c < 0x800) { out[0] = (char)(0xc0 | c >> 6); out[1] = (char)(0x80 | (c & 0x3f)); n = 2; }
    else if (c < 0x10000) { out[0] = (char)(0xe0 | c >> 12); out[1] = (char)(0x80 | (c >> 6 & 0x3f)); out[2] = (char)(0x80 | (c & 0x3f)); n = 3; }
    else { out[0] = (char)(0xf0 | c >> 18); out[1] = (char)(0x80 | (c >> 12 & 0x3f)); out[2] = (char)(0x80 | (c >> 6 & 0x3f)); out[3] = (char)(0x80 | (c & 0x3f)); n = 4; }
    out[n] = 0;
    return n;
}

static int find(u32 code) {
    int lo = 0, hi = font_glyph_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (font_codes[mid] == code) return mid;
        if (font_codes[mid] < code) lo = mid + 1; else hi = mid - 1;
    }
    return -1;
}
bool font_has(u32 code) { return find(code) >= 0; }

double font_size_snap(double size) {
    double x = floor(size * font_xheight / font_units + 0.5);
    if (x < 4) x = 4;
    return x * font_units / font_xheight;
}
int font_ascent_px(double size) { return (int)ceil(size * font_ascent / font_units); }
int font_descent_px(double size) { return (int)ceil(size * font_descent / font_units); }

#define BOX_ADVANCE 1229                                   /* the box drawn for a character the font does not have */
double font_advance(u32 code, double size) {
    if (code == '\t') code = ' ';
    int g = find(code);
    return (g < 0 ? BOX_ADVANCE : font_points[font_offsets[g]]) * size / font_units;
}
double font_text_width(const char *text, int bytes, double size) {
    const char *end = bytes < 0 ? text + strlen(text) : text + bytes;
    double w = 0;
    while (text < end && *text) w += font_advance(utf8_next(&text), size);
    return w;
}

/* ---- filling ---- */
typedef struct { float *acc; int w, h; } Fill;

static void fill_line(Fill *f, float x0, float y0, float x1, float y1) {
    if (y0 == y1) return;
    float dir = 1;
    if (y0 > y1) { float t = x0; x0 = x1; x1 = t; t = y0; y0 = y1; y1 = t; dir = -1; }
    float dxdy = (x1 - x0) / (y1 - y0);
    float x = x0;
    if (y0 < 0) { x -= y0 * dxdy; y0 = 0; }
    int ya = (int)y0, yb = (int)ceilf(y1);
    if (yb > f->h) yb = f->h;
    for (int y = ya; y < yb; y++) {
        float *a = f->acc + (size_t)y * (size_t)(f->w + 2);
        float dy = (y + 1 < y1 ? (float)(y + 1) : y1) - (y > y0 ? (float)y : y0);
        float xn = x + dxdy * dy;
        float d = dy * dir;
        float xa = x < xn ? x : xn, xb = x < xn ? xn : x;
        if (xa < 0) xa = 0;
        if (xb > (float)f->w) xb = (float)f->w;
        if (xb < xa) xb = xa;
        float xaf = floorf(xa);
        int xai = (int)xaf, xbi = (int)ceilf(xb);
        if (xbi <= xai + 1) {
            float m = 0.5f * (xa + xb) - xaf;
            a[xai] += d - d * m;
            a[xai + 1] += d * m;
        } else {
            float s = 1 / (xb - xa);
            float fa = xa - xaf;
            float a0 = 0.5f * s * (1 - fa) * (1 - fa);
            float fb = xb - (float)xbi + 1;
            float am = 0.5f * s * fb * fb;
            a[xai] += d * a0;
            if (xbi == xai + 2) a[xai + 1] += d * (1 - a0 - am);
            else {
                float a1 = s * (1.5f - fa);
                a[xai + 1] += d * (a1 - a0);
                for (int xi = xai + 2; xi < xbi - 1; xi++) a[xi] += d * s;
                float a2 = a1 + (float)(xbi - xai - 3) * s;
                a[xbi - 1] += d * (1 - a2 - am);
            }
            a[xbi] += d * am;
        }
        x = xn;
    }
}
static void fill_curve(Fill *f, float x0, float y0, float cx, float cy, float x1, float y1) {
    float ddx = x0 - 2 * cx + x1, ddy = y0 - 2 * cy + y1;
    float dev = ddx * ddx + ddy * ddy;
    int n = dev < 0.4f ? 1 : 1 + (int)sqrtf(sqrtf(dev) * 1.5f);
    float px = x0, py = y0;
    for (int i = 1; i <= n; i++) {
        float t = (float)i / (float)n, u = 1 - t;
        float x = u * u * x0 + 2 * u * t * cx + t * t * x1, y = u * u * y0 + 2 * u * t * cy + t * t * y1;
        fill_line(f, px, py, x, y);
        px = x; py = y;
    }
}

/* ---- the made characters are kept ---- */
typedef struct { u32 code; int size4, phase; bool used; FontGlyph g; } Slot;
static Slot *slots;
static int slot_cap, slot_n;
static u8 gamma_lut[256];

static Slot *lookup(u32 code, int size4, int phase) {
    if (!slot_cap) return NULL;
    u32 h = (code * 2654435761u) ^ ((u32)size4 * 40503u) ^ ((u32)phase * 977u);
    for (u32 i = h & (u32)(slot_cap - 1);; i = (i + 1) & (u32)(slot_cap - 1)) {
        Slot *s = &slots[i];
        if (!s->used || (s->code == code && s->size4 == size4 && s->phase == phase)) return s;
    }
}
static Slot *slot_for(u32 code, int size4, int phase) {
    if (slot_n * 2 >= slot_cap) {
        Slot *old = slots;
        int old_cap = slot_cap;
        slot_cap = slot_cap ? slot_cap * 2 : 1024;
        slots = NEW(Slot, slot_cap);
        for (int i = 0; i < old_cap; i++) if (old[i].used) *lookup(old[i].code, old[i].size4, old[i].phase) = old[i];
        mem_free(old);
    }
    return lookup(code, size4, phase);
}

static const short box_outline[] = { BOX_ADVANCE, 2, 4, 205 * 2 + 1, 0, 205 * 2 + 1, 1493, 1024 * 2 + 1, 1493, 1024 * 2 + 1, 0,
                                     4, 328 * 2 + 1, 123, 901 * 2 + 1, 123, 901 * 2 + 1, 1370, 328 * 2 + 1, 1370 };

const FontGlyph *font_glyph(u32 code, double size, int phase) {
    if (code == '\t') code = ' ';
    int size4 = (int)(size * 4 + 0.5);
    Slot *s = slot_for(code, size4, phase);
    if (s->used) return &s->g;
    if (!gamma_lut[255]) for (int i = 0; i < 256; i++) gamma_lut[i] = (u8)(255 * pow(i / 255.0, 0.80) + 0.5);
    s->used = true; s->code = code; s->size4 = size4; s->phase = phase;
    slot_n++;
    size = size4 / 4.0;
    int gi = find(code);
    const short *p = gi < 0 ? box_outline : font_points + font_offsets[gi];
    int contours = p[1];
    p += 2;
    /* the box around the outline */
    int minx = 32767, maxx = -32768, miny = 32767, maxy = -32768;
    const short *q = p;
    for (int c = 0; c < contours; c++) {
        int n = *q++;
        for (int i = 0; i < n; i++, q += 2) {
            int x = q[0] >> 1, y = q[1];
            minx = MIN(minx, x); maxx = MAX(maxx, x); miny = MIN(miny, y); maxy = MAX(maxy, y);
        }
    }
    if (!contours || maxx < minx) return &s->g;                    /* a space */
    double k = size / font_units, shift = phase / 4.0;
    int left = (int)floor(minx * k + shift) - 1, right = (int)ceil(maxx * k + shift) + 1;
    int top = (int)ceil(maxy * k) + 1, bottom = (int)floor(miny * k) - 1;
    Fill f = { NULL, right - left, top - bottom };
    f.acc = NEW(float, (size_t)(f.w + 2) * (size_t)(f.h + 1));
#define PX(v) (float)((v) * k + shift - left)
#define PY(v) (float)(top - (v) * k)
    for (int c = 0; c < contours; c++) {
        int n = *p++;
        /* a TrueType contour: points on the curve and control points; two control points in a row have a point on the curve between them */
        float sx, sy;
        int first = 0;
        bool on0 = p[0] & 1, on_last = p[(n - 1) * 2] & 1;
        if (on0) { sx = PX(p[0] >> 1); sy = PY(p[1]); first = 1; }
        else if (on_last) { sx = PX(p[(n - 1) * 2] >> 1); sy = PY(p[(n - 1) * 2 + 1]); }
        else { sx = (PX(p[0] >> 1) + PX(p[(n - 1) * 2] >> 1)) / 2; sy = (PY(p[1]) + PY(p[(n - 1) * 2 + 1])) / 2; }
        float x = sx, y = sy, cx = 0, cy = 0;
        bool have_c = false;
        for (int j = 0; j < n; j++) {
            int i = (first + j) % n;
            float px = PX(p[i * 2] >> 1), py = PY(p[i * 2 + 1]);
            if (p[i * 2] & 1) {
                if (have_c) fill_curve(&f, x, y, cx, cy, px, py); else fill_line(&f, x, y, px, py);
                x = px; y = py; have_c = false;
            } else {
                if (have_c) {
                    float mx = (cx + px) / 2, my = (cy + py) / 2;
                    fill_curve(&f, x, y, cx, cy, mx, my);
                    x = mx; y = my;
                }
                cx = px; cy = py; have_c = true;
            }
        }
        if (have_c) fill_curve(&f, x, y, cx, cy, sx, sy); else fill_line(&f, x, y, sx, sy);
        p += n * 2;
    }
    s->g.w = f.w; s->g.h = f.h; s->g.left = left; s->g.top = top;
    s->g.cov = NEW(u8, (size_t)f.w * (size_t)f.h);
    for (int y = 0; y < f.h; y++) {
        float sum = 0;
        const float *a = f.acc + (size_t)y * (size_t)(f.w + 2);
        for (int x = 0; x < f.w; x++) {
            sum += a[x];
            float v = fabsf(sum);
            s->g.cov[(size_t)y * (size_t)f.w + (size_t)x] = gamma_lut[v >= 1 ? 255 : (int)(v * 255 + 0.5f)];
        }
    }
    mem_free(f.acc);
    return &s->g;
}
