/* marks.h - the boxes around cells that somebody should look at: what each kind means, in words and in colour. The names in the
   csv files stay as buddy writes them (the "flag"). */
#ifndef MARKS_H
#define MARKS_H
#include "viewer.h"

typedef struct { const char *flag, *name, *means, *todo; Color color; } Mark;
const Mark *mark_of(const char *flag);                     /* NULL: a kind this program does not know */
char *mark_tip(const char *flag, const char *reason, const char *cell);          /* what it is, why, what to do */
char *marks_about(const Layer *l);                         /* for the layer list: the kinds in this layer; NULL: not a layer of boxes */
#endif
