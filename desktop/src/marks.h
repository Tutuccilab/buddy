/* marks.h - the boxes around cells that somebody should look at: what each kind means, in words and in colour. The names in the
   csv files stay as buddy writes them (the "flag"). */
#ifndef MARKS_H
#define MARKS_H
#include "viewer.h"

typedef struct { const char *flag, *name, *check; Color color; } Mark;
const Mark *mark_of(const char *flag);                     /* NULL: a kind this program does not know */
char *mark_tip(const char *flag);                          /* two short lines: what it is, what to check */
char *marks_about(const Layer *l);                         /* for the layer list: how many there are; NULL: not a layer of boxes */
#endif
