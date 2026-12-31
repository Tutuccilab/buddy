/* check.h - Spot tuning: the same threshold on other images of the experiment, see check.c */
#ifndef CHECK_H
#define CHECK_H
#include "stage.h"
typedef struct { char cfg[2048], image[2048], channel[48]; double sigma[3], scale[3], radius[3], threshold, bright; Color color;
                 bool glint; int part; } CheckSettings;    /* bright: where the contrast of the open image ends; part: Glint looks at the busiest part x part pixels of each image, 0: at all of it */
void check_start(const CheckSettings *s);                  /* takes up to three other images from the folder of `image` */
bool check_shows(const char *channel, bool glint);                     /* they are there (or on their way) for this channel */
void check_threshold(const char *channel, double threshold);       /* what the slider says in this frame */
void check_end(void);
bool check_ready(void);                                    /* all images are done (or there were none) */
bool check_report(Buf *b);                                 /* for --test-glint; false: something went wrong */
int check_height(Rect canvas);                             /* of the row below the image; 0: nothing to show */
void check_draw(Rect r);
typedef struct { Peak *spot; int spots; double cut; bool no_valley; } GlintAnswer;
GlintAnswer tuning_glint(const Arr *stacks, int n, int target, Area area);      /* app_tuning.c: what Run does with Glint, on that area */
u32 *tuning_counts_above(Arr log, Arr maxima, Peak **peak, int *peaks);     /* app_tuning.c: spots above every threshold, and the spots, the brightest first */
#endif
