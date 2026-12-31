/* reel.h - the images of a run side by side: see reel.c */
#ifndef REEL_H
#define REEL_H
#include "ui.h"
void reel_step(int step, int steps, int images, int engine_step);           /* step `step` (from 0) of a run of `steps` starts, with so many images */
void reel_image(const char *name);                         /* the step goes on to this image */
void reel_failed(const char *text);                        /* a message of the running step: it can say that an image failed */
void reel_end(int engine_step, bool stopped_short);                            /* the step is over: which images have it is read from the output folder */
int reel_size(void);                                       /* side of the small picture that is wanted of the image at work; 0: none */
void reel_picture(u32 *pic, int size, int cells, const char *counts);       /* takes pic over (malloc); cells -1: not known yet */
void reel_clear(void);
int reel_height(void);                                     /* 0: nothing to show */
void reel_draw(Rect r);
#endif
