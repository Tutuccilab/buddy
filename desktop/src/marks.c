/* marks.c - see marks.h. The colours are light tints with a dark edge: the channels are drawn in full colours, so a box
   does not look like part of one. */
#include <string.h>
#include "marks.h"

static const Mark marks[] = {
    { "close call", "Two possible mothers", "Two cells claim this bud almost equally strongly.",
      "See which cell the bud sits on. If the red line goes to the wrong one, draw a line from the bud to the right mother (tab Buds) and press Apply links.", 0xffff9d8a },
    { "bud without mother", "Bud without a mother", "It looks like a bud, but no cell was found that it belongs to.",
      "Draw a line from it to its mother (tab Buds) and press Apply links. If it is not a bud, leave it.", 0xffffc48a },
    { "weak pair", "Uncertain bud", "It is counted as a bud, but only just.",
      "If it is a bud, leave it. If not, correct it in the layers \"bud masks\" and \"DIC masks\".", 0xfff3e3b0 },
    { "possible missed bud", "Possibly missed bud", "It is not counted as a bud, but it was close.",
      "If it is a bud, draw a line from it to its mother (tab Buds) and press Apply links. If not, leave it.", 0xffffffff },
    { "late-M pair?", "Mother and daughter?", "Two neighbours without a bud, each with its own nucleus, and many ASH1/CLB2 molecules: about to divide, or just divided.",
      "If they still belong together, draw a line between them (tab Buds) and press Apply links. If they have divided, leave them.", 0xffa9d8ff },
    { "high ASH1/CLB2, no bud", "High ASH1/CLB2, no bud", "Many ASH1/CLB2 molecules for a cell without a bud: a newborn daughter, or its small bud was not found.",
      "Look for a small bud. If there is one, paint it (label 1) and draw a line to its mother (tab Buds). If not, leave it.", 0xffcdbbff },
    /* without the bud model: layers of shapes, found by the name of the layer */
    { "potential buds", "Small cell, marked as bud", "The bud model has not run for this image. Small cells are marked as buds by their size only.",
      "Run step 3, or check each one in the layer \"bud masks\".", 0xfff3e3b0 },
    { "potentially budded", "Cell that is not round", "The bud model has not run for this image. A cell that is not round may have a bud.",
      "Run step 3, or look for a bud and paint it (label 1).", 0xffa9d8ff } };

const Mark *mark_of(const char *flag) {
    for (int i = 0; flag && i < COUNT(marks); i++) if (str_eq(flag, marks[i].flag)) return &marks[i];
    return NULL;
}
char *mark_tip(const char *flag, const char *reason, const char *cell) {
    const Mark *m = mark_of(flag);
    Buf b = {0};
    buf_fmt(&b, "%s\n", m ? m->name : flag);
    if (*reason) {                                           /* the reason of this very cell, with its numbers */
        /* the csv file says what it may mean and what to do in the same sentence: here that has lines of its own */
        static const char *const said[] = { " - mother + daughter in late M, or just divided? Pair them if they belong together.", ", no bud: a newborn daughter, or a small bud that is not marked?" };
        const char *cut = NULL, *rest = "";
        for (int i = 0; m && i < COUNT(said) && !cut; i++) if ((cut = strstr(reason, said[i]))) rest = cut + strlen(said[i]);
        if (cut) buf_fmt(&b, "%s\n", m->means);
        char first[2] = { reason[0] >= 'a' && reason[0] <= 'z' ? (char)(reason[0] - 32) : reason[0], 0 };
        buf_fmt(&b, "Why: %s%.*s%s%s", first, cut ? (int)(cut - reason - 1) : (int)strlen(reason + 1), reason + 1, cut ? "." : "", rest);
    } else if (m) buf_fmt(&b, "Why: %s", m->means);
    if (m) buf_fmt(&b, "\nWhat to do: %s", m->todo);
    if (*cell) buf_fmt(&b, "\ncell %s", cell);
    return b.v;
}

/* for the layer list: which kinds are in this layer */
char *marks_about(const Layer *l) {
    int n[COUNT(marks)] = {0}, kinds = 0;
    for (int i = 0; i < COUNT(marks); i++) {
        if (l->kind == LAYER_SHAPES && str_eq(l->name, marks[i].flag)) n[i] = l->shapes.n;
        else if (l->kind == LAYER_POINTS && l->symbol == SYM_SQUARE)
            for (int k = 0; k < l->points.n; k++) n[i] += l->points.v[k].text && str_eq(l->points.v[k].text, marks[i].flag);
        kinds += n[i] > 0;
    }
    if (!kinds) return NULL;
    Buf b = {0};
    buf_str(&b, "Boxes around cells that are worth a look. The mouse on a box says why, and what to do.");
    for (int i = 0; i < COUNT(marks); i++) if (n[i]) buf_fmt(&b, "\n%d x %s", n[i], marks[i].name);
    return b.v;
}
