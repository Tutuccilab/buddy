/* intro.h - the start-up animation: one of twenty short films made from a real image, ending in the logo.

   Every frame depends on the time only. It is drawn into the window's pixel buffer while the program behind it is ready to
   use; any key or click ends it. */
#ifndef INTRO_H
#define INTRO_H
#include "base.h"
enum { INTRO_DIVE, INTRO_FISH, INTRO_ESCAPE, INTRO_COLONY, INTRO_STACK, INTRO_SCOPE, INTRO_DIVISION, INTRO_SEGMENTATION,
       INTRO_COUNT, INTRO_LANDSCAPE, INTRO_BURST, INTRO_CYCLE, INTRO_PETRI, INTRO_HUNT, INTRO_CATCH, INTRO_SCHOOL, INTRO_FIREWORKS,
       INTRO_CHASE, INTRO_LANTERN, INTRO_LOCK, INTRO_KINDS };
extern const char *const intro_names[INTRO_KINDS];         /* "dive", "fish", ...: also the words for --animation */
void intro_start(int kind);
void intro_stop(void);                                     /* at once */
void intro_skip(void);                                     /* with a quick fade */
bool intro_active(void);
bool intro_covers(void);                                   /* nothing of the program shows yet: its window need not be drawn */
void intro_draw(u32 *pixels, int w, int h, double scale);  /* over what is in pixels already; ends the animation when its time is up */
void intro_render(int kind, double t, u32 *pixels, int w, int h, double scale);      /* one frame, t seconds after the start (also used by tests/check_intro.c) */
/* for the break (snake.c): the cells of the example image on black, INTRO_FIELD x INTRO_FIELD; label: the number of the cell (from 1)
   on each pixel. Both must be 0. spots: how many mRNAs each cell has (room for 64). Returns how many cells there are */
enum { INTRO_FIELD = 512 };
int intro_field(u32 *px, i32 *label, int *spots);
double intro_length(void);                                 /* seconds until the program's window is there */
#endif
