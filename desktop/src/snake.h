/* snake.h - the break: the window turns into the game Snake, and the cells of the open image are what there is to eat. See snake.c. */
#ifndef SNAKE_H
#define SNAKE_H
#include "app.h"

void snake_button(Rect r);                                 /* below the image */
void snake_toggle(void);                                   /* start or end the break; takes effect with the next frame */
void snake_before_frame(void);
double snake_share(void);                                  /* 0: the program, 1: the game, in between: the panels are sliding */
void snake_canvas(Rect r);
void snake_bar(Rect r);                                    /* the line below it: what was eaten, the buttons */
void snake_keys(void);
void snake_rest(void);                                     /* the window is not in front any more: the game waits */
#endif
