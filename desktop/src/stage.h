/* stage.h - Spot tuning at work: see stage.c */
#ifndef STAGE_H
#define STAGE_H
#include "app.h"

typedef struct { float z, y, x, v; } Peak;                  /* a candidate: where, and its LoG value or Glint's score */
EngineLook *stage_start(bool glint, const char *channel, Color c, Area part);      /* a detection starts; NULL: nothing is shown (movement off).
                                                              The detection has its own hold on it: engine_look_release when it is ready */
void stage_result(const Peak *peak, int n, double cut);    /* it is ready; peak: the highest first, stays the caller's and must stay there until the next start or end */
void stage_end(void);
bool stage_level(const char *channel, double *level);      /* the cut is on its way to its place: where it is now */
int stage_count(const Peak *peak, int n, double level);    /* how many are at least that high */
#define STAGE_ADDED 0xffffffff
#define STAGE_DROPPED 0xffff3b30
Color stage_kept_color(Color channel);                     /* a threshold that is being tried: the spots that stay */
void stage_try(const Peak *peak, int n, double set, double level, Color c);           /* show in this frame which spots another threshold adds or takes away */
void stage_draw(Viewer *v, Rect r);
void stage_histogram(Rect r, const char *name, const double *count, int n, double lo, double hi, double cut, Color c, const char *unit);
#endif
