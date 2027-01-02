/* bleach.h - Photobleach, the second game of the break: the cells of the image sink towards the objective, which bleaches them with
   flashes of light. snake.c runs the break (the picture, the way in and out, the bar) and calls these. See bleach.c. */
#ifndef BLEACH_H
#define BLEACH_H
#include "ui.h"

enum { READY, PLAYING, PAUSED, OVER };                     /* of both games */
typedef struct { int w, h; const u32 *cell; const i32 *of; const u8 *cover; } BreakPicture;      /* the cells at their own places: colour, number + 1 and how much of the pixel it covers */
typedef struct { Color color; Rect box; int spots; } BreakCell;                                   /* in pixels of that picture */
typedef struct { double x, y, zoom; } BreakMap;            /* pixel p of the picture lies at x + p * zoom in the window */

void bleach_new(const BreakPicture *p, const BreakCell *cells, int n);      /* ready to play, every cell at its place; the picture stays the caller's */
void bleach_end(void);
int bleach_state(void);
bool bleach_bare(void);                                    /* the cells have left their places: they are drawn by bleach_draw, not by the caller */
void bleach_draw(Rect r, BreakMap m, double alpha, bool open);      /* open: the break is not on its way out */
void bleach_keys(Rect field);
void bleach_go(void);                                      /* start, pause, go on or play again */
void bleach_rest(void);
int bleach_score(void);
void bleach_line(char *out, size_t cap);                   /* for the bar: the round and the chances that are left */
void break_card(Rect c, double y, const char *title, const char *text, double alpha);             /* snake.c */
#endif
