/* json.h - JSON values that remember the order of the keys, and whether a number was written as 50 or 50.0. */
#ifndef JSON_H
#define JSON_H
#include "base.h"
typedef enum { J_NULL, J_BOOL, J_NUM, J_STR, J_LIST, J_DICT } JType;
typedef struct Json Json;
struct Json {
    JType type;
    bool b, is_int;
    double num;
    char *str;
    int n, cap;
    char **keys;               /* J_DICT */
    Json **v;                  /* J_LIST, J_DICT */
};
Json *json_parse(const char *text, const char *what);
Json *json_load(const char *path);
Json *json_null(void);
Json *json_bool(bool b);
Json *json_int(double v);
Json *json_float(double v);
Json *json_str(const char *s);                     /* NULL -> null */
Json *json_list(void);
Json *json_dict(void);
Json *json_ints(const double *v, int n);           /* whole numbers as ints, others as floats */
Json *json_copy(const Json *j);
void json_push(Json *list, Json *v);
void json_set(Json *dict, const char *key, Json *v);          /* replaces or appends */
void json_del(Json *dict, const char *key);
Json *json_get(const Json *dict, const char *key);            /* NULL when absent (or not a dict) */
bool json_equal(const Json *a, const Json *b);
bool json_is_null(const Json *j);                             /* NULL counts as null */
double json_num(const Json *j, double fallback);
bool json_true(const Json *j, bool fallback);
const char *json_text(const Json *j, const char *fallback);
void json_scalar(Buf *b, const Json *j, bool ascii);
char *json_dump(const Json *j, int indent, bool ascii);       /* as Python's json.dump(indent=...) */
char *json_config(const Json *j);                             /* the readable layout of buddy's config files */
void json_python(Buf *b, const Json *j);                      /* as Python prints it: {'a': None} */
#endif
