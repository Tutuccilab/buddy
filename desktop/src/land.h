/* land.h - the decomposition of dense regions as a landscape: see land.c */
#ifndef LAND_H
#define LAND_H
#include "app.h"

/* takes the hold on the land; spots: z, y, x, those of the regions last, region after region (decompose_spots); regions: z,
   y, x, nb_rna, area; both in pixels of the image, copied; oy, ox: where the land lies in the image */
void land_show(EngineLand *land, Table spots, Table regions, int oy, int ox, Color c);
void land_end(void);
bool land_draw(Viewer *v, Rect r);                          /* false: there is none */
#endif
