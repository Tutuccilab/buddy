#include "weights.h"

static u32 r32(const u8 *p) { u32 v; memcpy(&v, p, 4); return v; }
static u32 r16(const u8 *p) { return p[0] | (u32)p[1] << 8; }
static u64 r64(const u8 *p) { u64 v; memcpy(&v, p, 8); return v; }

/* ---- zip: the entries, stored uncompressed ---- */
typedef struct { char *name; const u8 *data; size_t n; } Entry;
typedef struct { const u8 *p; size_t size; Entry *v; int n, cap; } Zip;
static Zip zip_open(const char *path, const u8 *p, size_t size) {
    Zip z = { .p = p, .size = size };
    if (size < 22 || memcmp(p, "PK\3\4", 4)) fail("%s is not a PyTorch weights file (is the download complete?)", path);
    size_t e = size - 22;
    while (e && memcmp(p + e, "PK\5\6", 4)) e--;
    if (memcmp(p + e, "PK\5\6", 4)) fail("%s is cut short: download it again", path);
    u64 count = r16(p + e + 10), at = r32(p + e + 16);
    if ((count == 0xffff || at == 0xffffffff) && e >= 20 && !memcmp(p + e - 20, "PK\6\7", 4)) {
        u64 q = r64(p + e - 12);
        if (q + 56 > size) fail("%s is damaged", path);
        count = r64(p + q + 32); at = r64(p + q + 48);
    }
    for (u64 i = 0; i < count; i++) {
        if (at + 46 > size || memcmp(p + at, "PK\1\2", 4)) fail("%s is damaged", path);
        const u8 *c = p + at;
        u32 method = r16(c + 10), nl = r16(c + 28), xl = r16(c + 30), cl = r16(c + 32);
        u64 n = r32(c + 24), off = r32(c + 42), packed = r32(c + 20);
        if (at + 46 + nl + xl > size) fail("%s is damaged", path);
        for (const u8 *x = c + 46 + nl, *xe = x + xl; x + 4 <= xe; x += 4 + r16(x + 2)) if (r16(x) == 1) {     /* 64-bit sizes */
            const u8 *y = x + 4;
            if (n == 0xffffffff) { n = r64(y); y += 8; }
            if (packed == 0xffffffff) y += 8;
            if (off == 0xffffffff) off = r64(y);
        }
        if (method != 0) fail("%s: compressed weights are not supported", path);
        if (off + 30 > size) fail("%s is damaged", path);
        size_t d = (size_t)off + 30 + r16(p + off + 26) + r16(p + off + 28);
        if (d + n > size) fail("%s is damaged", path);
        Entry en = { str_dupn((const char *)c + 46, nl), p + d, (size_t)n };
        PUSH(z, en);
        at += 46 + nl + xl + cl;
    }
    return z;
}
static Entry *zip_find(Zip *z, const char *suffix) { for (int i = 0; i < z->n; i++) if (str_ends(z->v[i].name, suffix)) return &z->v[i]; return NULL; }

/* ---- pickle: only what a dictionary of tensors needs ---- */
typedef enum { P_MARK, P_NONE, P_INT, P_STR, P_TUPLE, P_DICT, P_STORAGE, P_TENSOR, P_OTHER } PK;
typedef struct Val Val;
struct Val { PK kind; i64 i; char *s; Val **v; int n, cap; };
static Val *val(PK k) { Val *v = NEW(Val, 1); v->kind = k; return v; }

Weights *weights_load(const char *path) {
    size_t size;
    u8 *file = file_read(path, &size);
    Zip z = zip_open(path, file, size);
    Entry *pk = zip_find(&z, "/data.pkl");
    if (!pk) fail("%s is not a PyTorch weights file", path);
    Weights *w = NEW(Weights, 1);
    w->path = str_dup(path);
    struct { Val **v; int n, cap; } st = {0}, memo = {0};
    const u8 *p = pk->data, *end = p + pk->n;
#define NEED(k) do { if (st.n < (k)) goto bad; } while (0)
#define POP() (st.v[--st.n])
    for (bool done = false; !done;) {
        if (p >= end) goto bad;
        int op = *p++;
        Val *v;
        switch (op) {
        case 0x80: p++; break;                                           /* PROTO */
        case 0x95: p += 8; break;                                        /* FRAME */
        case '.': done = true; break;
        case '(': v = val(P_MARK); PUSH(st, v); break;
        case 'N': case 0x88: case 0x89: v = val(op == 'N' ? P_NONE : P_INT); v->i = op == 0x88; PUSH(st, v); break;
        case 'J': v = val(P_INT); v->i = (i32)r32(p); p += 4; PUSH(st, v); break;
        case 'K': v = val(P_INT); v->i = *p++; PUSH(st, v); break;
        case 'M': v = val(P_INT); v->i = r16(p); p += 2; PUSH(st, v); break;
        case 0x8a: { int k = *p++; v = val(P_INT); if (k > 8) goto bad; for (int i = 0; i < k; i++) v->i |= (i64)p[i] << (8 * i); if (k && k < 8 && p[k - 1] & 0x80) v->i -= (i64)1 << (8 * k); p += k; PUSH(st, v); break; }
        case 'G': v = val(P_OTHER); p += 8; PUSH(st, v); break;
        case 'X': case 0x8c: { size_t n = op == 'X' ? r32(p) : *p; p += op == 'X' ? 4 : 1; if (n > (size_t)(end - p)) goto bad; v = val(P_STR); v->s = str_dupn((const char *)p, n); p += n; PUSH(st, v); break; }
        case 'c': {                                                       /* GLOBAL module\nname\n */
            const u8 *a = memchr(p, '\n', (size_t)(end - p)); if (!a) goto bad;
            const u8 *b = memchr(a + 1, '\n', (size_t)(end - a - 1)); if (!b) goto bad;
            v = val(P_OTHER); v->s = str_dupn((const char *)a + 1, (size_t)(b - a - 1)); p = b + 1; PUSH(st, v); break;
        }
        case 0x93: NEED(2); v = val(P_OTHER); v->s = st.v[st.n - 1]->s; st.n -= 2; PUSH(st, v); break;
        case 'q': case 'r': case 0x94: {
            NEED(1);
            u32 k = op == 'q' ? *p : op == 'r' ? r32(p) : (u32)memo.n;
            p += op == 'q' ? 1 : op == 'r' ? 4 : 0;
            if (k > 1000000) goto bad;
            while (memo.n <= (int)k) PUSH(memo, NULL);
            memo.v[k] = st.v[st.n - 1];
            break;
        }
        case 'h': case 'j': { u32 k = op == 'h' ? *p : r32(p); p += op == 'h' ? 1 : 4; if (k >= (u32)memo.n || !memo.v[k]) goto bad; PUSH(st, memo.v[k]); break; }
        case '}': v = val(P_DICT); PUSH(st, v); break;
        case ']': case ')': v = val(P_TUPLE); PUSH(st, v); break;
        case 0x85: case 0x86: case 0x87: case 't': case 'e': case 'u': {
            int k = op == 0x85 ? 1 : op == 0x86 ? 2 : op == 0x87 ? 3 : 0;
            if (!k) { while (k < st.n && st.v[st.n - 1 - k]->kind != P_MARK) k++; NEED(k + 1); }
            NEED(k);
            Val **a = st.v + st.n - k;
            if (op == 'e' || op == 'u') {
                NEED(k + 2);
                v = st.v[st.n - k - 2];
                for (int i = 0; i < k; i++) PUSH(*v, a[i]);
                st.n -= k + 1;
            } else {
                v = val(P_TUPLE);
                for (int i = 0; i < k; i++) PUSH(*v, a[i]);
                st.n -= k + (op == 't');
                PUSH(st, v);
            }
            break;
        }
        case 's': case 'a': { int k = op == 's' ? 2 : 1; NEED(k + 1); v = st.v[st.n - k - 1]; for (int i = 0; i < k; i++) PUSH(*v, st.v[st.n - k + i]); st.n -= k; break; }
        case 'Q': {                                                       /* ('storage', type, key, device, count) */
            NEED(1);
            Val *t = POP();
            if (t->kind != P_TUPLE || t->n < 3 || !t->v[2]->s) goto bad;
            v = val(P_STORAGE); v->s = t->v[2]->s; v->i = str_eq(t->v[1]->s, "FloatStorage"); PUSH(st, v); break;
        }
        case 'R': {
            NEED(2);
            Val *args = POP(), *f = POP();
            if (str_eq(f->s, "_rebuild_tensor_v2") || str_eq(f->s, "_rebuild_tensor")) {
                if (args->n < 4 || args->v[0]->kind != P_STORAGE) goto bad;
                v = val(P_TENSOR); for (int i = 0; i < 4; i++) PUSH(*v, args->v[i]);
            } else if (str_eq(f->s, "_rebuild_parameter") && args->n) v = args->v[0];
            else v = val(P_DICT);                                        /* OrderedDict() */
            PUSH(st, v); break;
        }
        case 'b': NEED(2); st.n--; break;                                 /* BUILD: attributes of the dict, unused */
        case '0': NEED(1); st.n--; break;
        default: fail("%s: unexpected content in the weights file (code %d)", path, op);
        }
    }
    if (st.n != 1 || st.v[0]->kind != P_DICT) goto bad;
    Val *d = st.v[0];
    for (int i = 0; i + 1 < d->n; i += 2)                                /* a checkpoint: the tensors are one level down, under "state" */
        if (str_eq(d->v[i]->s, "state") && d->v[i + 1]->kind == P_DICT) { d = d->v[i + 1]; break; }
    for (int i = 0; i + 1 < d->n; i += 2) {
        Val *t = d->v[i + 1];
        if (t->kind != P_TENSOR || !t->v[0]->i || !d->v[i]->s) continue;      /* counters are whole numbers, not needed */
        char *key = str_fmt("/data/%s", t->v[0]->s);
        Entry *e = zip_find(&z, key);
        Tensor x = { .name = str_dup(d->v[i]->s), .ndim = t->v[2]->n, .n = 1 };
        if (!e || x.ndim > 5) goto bad;
        for (int k = 0; k < x.ndim; k++) { x.shape[k] = (int)t->v[2]->v[k]->i; if (x.shape[k] <= 0 || x.shape[k] > 1 << 20) goto bad; x.n *= (size_t)x.shape[k]; }
        i64 expect = 1;
        for (int k = x.ndim - 1; k >= 0; k--) { if (x.shape[k] > 1 && t->v[3]->v[k]->i != expect) goto bad; expect *= x.shape[k]; }
        size_t off = (size_t)t->v[1]->i;
        if ((off + x.n) * 4 > e->n) goto bad;
        x.v = NEW_RAW(float, x.n);
        memcpy(x.v, e->data + off * 4, x.n * 4);
        PUSH(*w, x);
    }
    if (!w->n) goto bad;
    mem_free(file);
    return w;
bad:
    fail("%s is not a weights file this program can read", path);
}
bool weights_has(Weights *w, const char *name) { for (int i = 0; i < w->n; i++) if (!strcmp(w->v[i].name, name)) return true; return false; }
Tensor *weights_get(Weights *w, const char *name) {
    for (int i = 0; i < w->n; i++) if (!strcmp(w->v[i].name, name)) return &w->v[i];
    fail("%s: this is not the expected network (no %s in it)", w->path, name);
}
void weights_free(Weights *w) { for (int i = 0; i < w->n; i++) { mem_free(w->v[i].v); mem_free(w->v[i].name); } mem_free(w->v); mem_free(w); }
