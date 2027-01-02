#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "json.h"

static Json *make(JType t) { Json *j = NEW(Json, 1); j->type = t; return j; }
Json *json_null(void) { return make(J_NULL); }
Json *json_bool(bool b) { Json *j = make(J_BOOL); j->b = b; return j; }
Json *json_int(double v) { Json *j = make(J_NUM); j->num = v; j->is_int = true; return j; }
Json *json_float(double v) { Json *j = make(J_NUM); j->num = v; return j; }
Json *json_str(const char *s) { if (!s) return json_null(); Json *j = make(J_STR); j->str = str_dup(s); return j; }
Json *json_list(void) { return make(J_LIST); }
Json *json_dict(void) { return make(J_DICT); }
Json *json_ints(const double *v, int n) {
    Json *l = json_list();
    for (int i = 0; i < n; i++) json_push(l, v[i] == floor(v[i]) ? json_int(v[i]) : json_float(v[i]));
    return l;
}
static void room(Json *j) {
    if (j->n < j->cap) return;
    int c = j->cap ? j->cap * 2 : 8;
    j->v = mem_grow(j->v, sizeof(Json *) * (size_t)j->cap, sizeof(Json *) * (size_t)c);
    if (j->type == J_DICT) j->keys = mem_grow(j->keys, sizeof(char *) * (size_t)j->cap, sizeof(char *) * (size_t)c);
    j->cap = c;
}
void json_push(Json *l, Json *v) { room(l); l->v[l->n++] = v; }
void json_set(Json *d, const char *key, Json *v) {
    for (int i = 0; i < d->n; i++) if (!strcmp(d->keys[i], key)) { d->v[i] = v; return; }
    room(d);
    d->keys[d->n] = str_dup(key); d->v[d->n++] = v;
}
void json_del(Json *d, const char *key) {
    for (int i = 0; i < d->n; i++) if (!strcmp(d->keys[i], key)) {
        for (int k = i + 1; k < d->n; k++) { d->keys[k - 1] = d->keys[k]; d->v[k - 1] = d->v[k]; }
        d->n--;
        return;
    }
}
Json *json_get(const Json *d, const char *key) {
    if (d && d->type == J_DICT) for (int i = 0; i < d->n; i++) if (!strcmp(d->keys[i], key)) return d->v[i];
    return NULL;
}
Json *json_copy(const Json *j) {
    if (!j) return NULL;
    Json *c = make(j->type);
    c->b = j->b; c->is_int = j->is_int; c->num = j->num; c->str = str_dup(j->str);
    for (int i = 0; i < j->n; i++) if (j->type == J_DICT) json_set(c, j->keys[i], json_copy(j->v[i])); else json_push(c, json_copy(j->v[i]));
    return c;
}
bool json_is_null(const Json *j) { return !j || j->type == J_NULL; }
bool json_equal(const Json *a, const Json *b) {
    if (!a || !b) return a == b;
    if ((a->type == J_NUM || a->type == J_BOOL) && (b->type == J_NUM || b->type == J_BOOL))
        return (a->type == J_BOOL ? a->b : a->num) == (b->type == J_BOOL ? b->b : b->num);
    if (a->type != b->type) return false;
    if (a->type == J_STR) return !strcmp(a->str, b->str);
    if (a->n != b->n) return false;
    for (int i = 0; i < a->n; i++) if (!json_equal(a->v[i], a->type == J_DICT ? json_get(b, a->keys[i]) : b->v[i])) return false;
    return true;
}
double json_num(const Json *j, double f) { return j && j->type == J_NUM ? j->num : j && j->type == J_BOOL ? j->b : f; }
bool json_true(const Json *j, bool f) {
    if (!j) return f;
    switch (j->type) { case J_BOOL: return j->b; case J_NUM: return j->num != 0; case J_STR: return *j->str; case J_NULL: return false; default: return j->n > 0; }
}
const char *json_text(const Json *j, const char *f) { return j && j->type == J_STR ? j->str : f; }

/* ---- reading ---- */
typedef struct { const char *p, *start, *what; int depth; } P;
static _Noreturn void bad(P *s, const char *msg) {
    int line = 1;
    for (const char *q = s->start; q < s->p; q++) line += *q == '\n';
    fail("%s, line %d: %s", s->what, line, msg);
}
static void ws(P *s) { while (*s->p == ' ' || *s->p == '\n' || *s->p == '\r' || *s->p == '\t') s->p++; }
static void utf8(Buf *b, unsigned c) {
    char o[4]; int n;
    if (c < 0x80) { o[0] = (char)c; n = 1; }
    else if (c < 0x800) { o[0] = (char)(0xC0 | c >> 6); o[1] = (char)(0x80 | (c & 63)); n = 2; }
    else if (c < 0x10000) { o[0] = (char)(0xE0 | c >> 12); o[1] = (char)(0x80 | (c >> 6 & 63)); o[2] = (char)(0x80 | (c & 63)); n = 3; }
    else { o[0] = (char)(0xF0 | c >> 18); o[1] = (char)(0x80 | (c >> 12 & 63)); o[2] = (char)(0x80 | (c >> 6 & 63)); o[3] = (char)(0x80 | (c & 63)); n = 4; }
    buf_add(b, o, (size_t)n);
}
static unsigned hex4(P *s) {
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        char c = *s->p++;
        int d = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
        if (d < 0) { s->p--; bad(s, "bad \\u escape"); }
        v = v << 4 | (unsigned)d;
    }
    return v;
}
static char *string(P *s) {
    Buf b = {0};
    buf_add(&b, "", 0);
    for (s->p++; *s->p != '"';) {
        if (!*s->p || *s->p == '\n') bad(s, "a text is missing its closing quote");
        if (*s->p != '\\') { size_t n = strcspn(s->p, "\"\\\n"); buf_add(&b, s->p, n); s->p += n; continue; }
        char c = s->p[1];
        s->p += 2;
        switch (c) {
        case 'n': buf_add(&b, "\n", 1); break;
        case 't': buf_add(&b, "\t", 1); break;
        case 'r': buf_add(&b, "\r", 1); break;
        case 'b': buf_add(&b, "\b", 1); break;
        case 'f': buf_add(&b, "\f", 1); break;
        case '"': case '\\': case '/': buf_add(&b, &c, 1); break;
        case 'u': {
            unsigned u = hex4(s);
            if (u >= 0xD800 && u < 0xDC00 && s->p[0] == '\\' && s->p[1] == 'u') { s->p += 2; unsigned v = hex4(s); u = 0x10000 + ((u - 0xD800) << 10) + (v - 0xDC00); }
            utf8(&b, u);
            break;
        }
        default: s->p--; bad(s, "bad escape in a text (a Windows path needs \\\\ or /)");
        }
    }
    s->p++;
    return b.v;
}
static Json *value(P *s) {
    ws(s);
    if (++s->depth > 200) bad(s, "nested too deeply");
    Json *j;
    char c = *s->p;
    if (c == '{') {
        j = json_dict(); s->p++; ws(s);
        if (*s->p == '}') s->p++;
        else for (;;) {
            ws(s);
            if (*s->p != '"') bad(s, "expected a \"name\"");
            char *k = string(s);
            ws(s);
            if (*s->p != ':') bad(s, "expected :");
            s->p++;
            json_set(j, k, value(s));
            ws(s);
            if (*s->p == ',') { s->p++; continue; }
            if (*s->p != '}') bad(s, "expected , or }");
            s->p++;
            break;
        }
    } else if (c == '[') {
        j = json_list(); s->p++; ws(s);
        if (*s->p == ']') s->p++;
        else for (;;) {
            json_push(j, value(s));
            ws(s);
            if (*s->p == ',') { s->p++; continue; }
            if (*s->p != ']') bad(s, "expected , or ]");
            s->p++;
            break;
        }
    } else if (c == '"') { j = make(J_STR); j->str = string(s); }
    else if (!strncmp(s->p, "true", 4)) { j = json_bool(true); s->p += 4; }
    else if (!strncmp(s->p, "false", 5)) { j = json_bool(false); s->p += 5; }
    else if (!strncmp(s->p, "null", 4)) { j = json_null(); s->p += 4; }
    else if (!strncmp(s->p, "NaN", 3)) { j = json_float(NAN); s->p += 3; }
    else if (!strncmp(s->p, "Infinity", 8)) { j = json_float(INFINITY); s->p += 8; }
    else if (!strncmp(s->p, "-Infinity", 9)) { j = json_float(-INFINITY); s->p += 9; }
    else if (c == '-' || (c >= '0' && c <= '9')) {
        size_t n = strspn(s->p, "-+0123456789.eE");
        char *e;
        j = json_float(strtod(s->p, &e));
        j->is_int = !memchr(s->p, '.', n) && !memchr(s->p, 'e', n) && !memchr(s->p, 'E', n);
        s->p = e;
    } else bad(s, "expected a value");
    s->depth--;
    return j;
}
Json *json_parse(const char *text, const char *what) {
    if (!strncmp(text, "\xEF\xBB\xBF", 3)) text += 3;
    P s = { text, text, what, 0 };
    Json *j = value(&s);
    ws(&s);
    if (*s.p) bad(&s, "text after the end");
    return j;
}
Json *json_load(const char *path) { char *t = (char *)file_read(path, NULL); Json *j = json_parse(t, path); mem_free(t); return j; }

/* ---- writing ---- */
static void quote(Buf *b, const char *s, bool ascii) {
    buf_str(b, "\"");
    for (const u8 *p = (const u8 *)s; *p;) {
        if (*p == '"') { buf_str(b, "\\\""); p++; }
        else if (*p == '\\') { buf_str(b, "\\\\"); p++; }
        else if (*p == '\n') { buf_str(b, "\\n"); p++; }
        else if (*p == '\r') { buf_str(b, "\\r"); p++; }
        else if (*p == '\t') { buf_str(b, "\\t"); p++; }
        else if (*p < 32) buf_fmt(b, "\\u%04x", *p++);
        else if (*p < 0x80 || !ascii) buf_add(b, p++, 1);
        else {
            int n = *p >= 0xF0 ? 3 : *p >= 0xE0 ? 2 : 1;
            unsigned c = *p++ & (0x3Fu >> n);
            while (n-- && (*p & 0xC0) == 0x80) c = c << 6 | (*p++ & 63);
            if (c >= 0x10000) { c -= 0x10000; buf_fmt(b, "\\u%04x\\u%04x", 0xD800 + (c >> 10), 0xDC00 + (c & 0x3FF)); }
            else buf_fmt(b, "\\u%04x", c);
        }
    }
    buf_str(b, "\"");
}
void json_scalar(Buf *b, const Json *j, bool ascii) {
    char t[40];
    switch (j->type) {
    case J_NULL: buf_str(b, "null"); break;
    case J_BOOL: buf_str(b, j->b ? "true" : "false"); break;
    case J_STR: quote(b, j->str, ascii); break;
    case J_NUM:
        if (isnan(j->num)) buf_str(b, "NaN");
        else if (isinf(j->num)) buf_str(b, j->num < 0 ? "-Infinity" : "Infinity");
        else if (j->is_int) buf_fmt(b, "%.0f", j->num);
        else buf_str(b, py_repr(j->num, t));
        break;
    default: break;
    }
}
static void dump(Buf *b, const Json *j, int indent, int level, bool ascii) {
    if (j->type != J_LIST && j->type != J_DICT) { json_scalar(b, j, ascii); return; }
    bool d = j->type == J_DICT;
    if (!j->n) { buf_str(b, d ? "{}" : "[]"); return; }
    buf_str(b, d ? "{\n" : "[\n");
    for (int i = 0; i < j->n; i++) {
        buf_fmt(b, "%*s", indent * (level + 1), "");
        if (d) { quote(b, j->keys[i], ascii); buf_str(b, ": "); }
        dump(b, j->v[i], indent, level + 1, ascii);
        buf_str(b, i + 1 < j->n ? ",\n" : "\n");
    }
    buf_fmt(b, "%*s%s", indent * level, "", d ? "}" : "]");
}
char *json_dump(const Json *j, int indent, bool ascii) { Buf b = {0}; dump(&b, j, indent, 0, ascii); return b.v; }

static int text_len(const char *s) { int n = 0; for (; *s; s++) n += (*s & 0xC0) != 0x80; return n; }
static bool block(const Json *j) { return j->type == J_LIST || j->type == J_DICT; }
static char *config(const Json *j, int level) {
    Buf b = {0};
    int pad = 2 * level;
    if (!block(j)) { json_scalar(&b, j, false); return b.v; }
    bool d = j->type == J_DICT, flat = level > 0 || !d;
    if (!j->n) return str_dup(d ? "{}" : "[]");
    char **items = NEW(char *, j->n);
    for (int i = 0; i < j->n; i++) {
        items[i] = config(j->v[i], level + 1);
        if (strchr(items[i], '\n') || (!d && block(j->v[i]))) flat = false;
    }
    buf_str(&b, d ? "{" : "[");
    for (int i = 0; i < j->n; i++) {
        if (i) buf_str(&b, ", ");
        if (d) { quote(&b, j->keys[i], false); buf_str(&b, ": "); }
        buf_str(&b, items[i]);
    }
    buf_str(&b, d ? "}" : "]");
    if (flat && text_len(b.v) + pad <= 110) return b.v;
    b.n = 0;
    buf_str(&b, d ? "{\n" : "[\n");
    bool prev = false;
    for (int i = 0; i < j->n; i++) {
        bool bl = block(j->v[i]);
        if (d && level == 0 && i && (bl || prev)) buf_str(&b, "\n");
        prev = bl;
        buf_fmt(&b, "%*s", pad + 2, "");
        if (d) { quote(&b, j->keys[i], false); buf_str(&b, ": "); }
        buf_str(&b, items[i]);
        buf_str(&b, i + 1 < j->n ? ",\n" : "\n");
    }
    buf_fmt(&b, "%*s%s", pad, "", d ? "}" : "]");
    return b.v;
}
char *json_config(const Json *j) { return config(j, 0); }

void json_python(Buf *b, const Json *j) {
    char t[40];
    if (!j) { buf_str(b, "-"); return; }
    switch (j->type) {
    case J_NULL: buf_str(b, "None"); break;
    case J_BOOL: buf_str(b, j->b ? "True" : "False"); break;
    case J_NUM: if (j->is_int) buf_fmt(b, "%.0f", j->num); else buf_str(b, py_repr(j->num, t)); break;
    case J_STR: buf_fmt(b, "'%s'", j->str); break;
    default:
        buf_str(b, j->type == J_DICT ? "{" : "[");
        for (int i = 0; i < j->n; i++) {
            if (i) buf_str(b, ", ");
            if (j->type == J_DICT) buf_fmt(b, "'%s': ", j->keys[i]);
            json_python(b, j->v[i]);
        }
        buf_str(b, j->type == J_DICT ? "}" : "]");
    }
}
