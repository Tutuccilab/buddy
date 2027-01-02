/* marks.h - the cells that somebody should look at: what each kind means, in words. The names in the
   csv files stay as buddy writes them (the "flag"). */
#ifndef MARKS_H
#define MARKS_H
#include "viewer.h"

#define CHECK_COLOR 0xff3fd8ff                             /* one colour for all of them, that nothing else in the image has */

typedef struct { const char *flag, *name, *check; Color color; } Mark;
const Mark *mark_of(const char *flag);                     /* NULL: a kind this program does not know */
char *mark_tip(const char *flag);                          /* two short lines: what it is, what to check */
char *marks_about(Viewer *v, const Layer *l);                       /* for the layer list: how many there are; NULL: not a layer of marks */
#endif
