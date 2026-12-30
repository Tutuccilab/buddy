/* figure.h - "Figure": the view as it is, saved as a clean picture (PNG) with a scale bar and the names of the channels. */
#ifndef FIGURE_H
#define FIGURE_H
#include "viewer.h"
void figure_button(Viewer *v, Rect r);
void figure_scale_bar(const Viewer *v, Rect r, const char *more);      /* at the bottom left; more: text behind the length */
void figure_before_frame(Viewer *v);                       /* writes the figure that was asked for: the view is drawn a second time, larger */
void png_save(const char *path, const u32 *px, int w, int h);
#endif
