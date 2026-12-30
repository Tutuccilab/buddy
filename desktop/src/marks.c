/* marks.c - see marks.h. The colours are light tints with a dark edge: the channels are drawn in full colours, so a box
   does not look like part of one. */
#include <string.h>
#include "marks.h"

/* two short lines each: they are read while correcting, more is too much */
static const Mark marks[] = {
    { "close call", "Two possible mothers", "Is the red line on the right one?", 0xffff9d8a },
    { "bud without mother", "Bud without a mother", "Is this a bud? Link it to its mother.", 0xffffc48a },
    { "weak pair", "Uncertain bud", "Counted as a bud. Is it one?", 0xfff3e3b0 },
    { "possible missed bud", "Possibly missed bud", "Is this a bud? Link it to its mother.", 0xffffdcae },
    { "late-M pair?", "Mother and daughter?", "Still together? Link the two.", 0xffa9d8ff },
    { "high ASH1/CLB2, no bud", "High ASH1/CLB2, no bud", "Is there a small bud? Paint it.", 0xffcdbbff },
    /* without the bud model: layers of shapes, found by the name of the layer */
    { "potential buds", "Small cell, marked as bud", "Is this a bud?", 0xfff3e3b0 },
    { "potentially budded", "Cell that is not round", "Does it have a bud?", 0xffa9d8ff } };

const Mark *mark_of(const char *flag) {
    for (int i = 0; flag && i < COUNT(marks); i++) if (str_eq(flag, marks[i].flag)) return &marks[i];
    return NULL;
}
char *mark_tip(const char *flag) {
    const Mark *m = mark_of(flag);
    return m ? str_fmt("%s\n%s", m->name, m->check) : str_dup(flag);
}

/* for the layer list: how many there are */
char *marks_about(const Layer *l) {
    int n = 0;
    for (int i = 0; i < COUNT(marks); i++) {
        if (l->kind == LAYER_SHAPES && str_eq(l->name, marks[i].flag)) n += l->shapes.n;
        else if (l->kind == LAYER_POINTS && l->symbol == SYM_SQUARE)
            for (int k = 0; k < l->points.n; k++) n += l->points.v[k].text && str_eq(l->points.v[k].text, marks[i].flag);
    }
    return n ? str_fmt("%d %s to check\nThe mouse on a cell says why.", n, n == 1 ? "cell" : "cells") : NULL;
}
