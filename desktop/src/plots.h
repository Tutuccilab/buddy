/* plots.h - the other side of the image: the counts of all cells as a plot, see plots.c. console.c adds Python to it. */
#ifndef PLOTS_H
#define PLOTS_H
#include "app.h"

bool plots_open(void);                                     /* the plot is in view, in the place of the image */
void plots_flip(void);                                     /* turn over; takes effect with the next frame */
void plots_before_frame(void);
void plots_turn(Rect r);                                   /* after everything in r is drawn: the turning itself */
void plots_button(Rect r);                                 /* "Plots", below the image */
int plots_strip_height(void);                              /* the line above the image that says which cells are selected; 0: none are */
void plots_strip(Rect r);
void plots_left(Rect r);                                   /* in the place of the layers: what is plotted, the conditions of the images */
void plots_canvas(Rect r);
void plots_bar(Rect r);                                    /* below the plot */
void plots_results_changed(void);                          /* the tables may have changed: they are read again */

/* ---- for the console ---- */
typedef struct { Color back, text, dim, grid; bool paper; } Ink;
long plots_version(void);                                  /* another number when the cells, their conditions or the selection changed */
long plots_labels_version(void);                           /* the same without the selection */
Json *plots_order(void);                                   /* {column: its values in order} for the columns that hold a condition or the phase */
char *plots_column_names(void);                            /* one sentence for the user */
char *plots_table(bool for_python);                        /* all cells as one table (csv) */
char *plots_code(void);                                    /* the plot in view, as lines of Python */
void plots_select_rows(const int *rows, int n);            /* rows of that table */

/* ---- console.c ---- */
void console_close(void);                                  /* the program ends */
bool console_open(void);
void console_toggle(void);
int console_height(Rect canvas);
void console_draw(Rect r);
bool console_picture(Rect r);                              /* draws what Python drew; false: nothing yet */
bool console_save(const char *path);                       /* writes Python's figure there (PNG, PDF, SVG) */
#endif
