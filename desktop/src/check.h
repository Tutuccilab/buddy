/* check.h - Spot tuning: the same threshold on other images of the experiment, see check.c */
#ifndef CHECK_H
#define CHECK_H
#include "stage.h"
typedef struct { char cfg[2048], image[2048], channel[48]; double sigma[3], scale[3], radius[3], threshold, bright; Color color; }      /* bright: where the contrast of the open image ends */ CheckSettings;
void check_start(const CheckSettings *s);                  /* takes up to three other images from the folder of `image` */
bool check_shows(const char *channel);                     /* they are there (or on their way) for this channel */
void check_threshold(const char *channel, double threshold);       /* what the slider says in this frame */
void check_end(void);
int check_height(Rect canvas);                             /* of the row below the image; 0: nothing to show */
void check_draw(Rect r);
u32 *tuning_counts_above(Arr log, Arr maxima, Peak **peak, int *peaks);     /* app_tuning.c: spots above every threshold, and the spots, the brightest first */
#endif
