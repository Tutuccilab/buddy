/* cells.h - the cells of the open image: what is known of each of them, and the light on the one under the mouse, the
   one chosen in the list, and what a correction or an undo changed. All of it is only shown; no mask is changed here. */
#ifndef CELLS_H
#define CELLS_H
#include "viewer.h"

enum { CELL_CHANNELS = 8 };
typedef struct {
    i32 label;
    int area, bud_area;            /* pixels; bud_area: those painted as bud */
    double cy, cx;                 /* middle of the pixels that are not bud (the mother) */
    int y0, x0, y1, x1;            /* bounding box, y1 / x1 not included */
    int spots[CELL_CHANNELS];      /* detected spots on the cell: the "spots" column of <channel>.csv */
    const char *phase, *flag;      /* "S", "G2", "M" / why the cell is to be checked; NULL: nothing. Kept by the layers */
    int flag_len;
    Color flag_color;
} Cell;
typedef struct {
    Cell *v; int n;                /* in order of label */
    int *at, top;                  /* at[label]: index in v, -1: no such cell; top: the highest label */
    struct { const char *name; Color color; } channel[CELL_CHANNELS];
    int channels, flagged;
} Cells;
const Cells *cells_of_view(Viewer *v);                     /* made again after a change; NULL without cell masks */
const Cell *cell_find(const Cells *c, i32 label);

void cells_hover(i32 label);                               /* light this cell in this frame (a row of the list is under the mouse) */
void cells_choose(Viewer *v, i32 label, bool go);          /* the chosen cell; go: the view glides to it. One soft pulse */
i32 cells_chosen(void);
void cells_dim(Viewer *v, Rect r);                          /* everything but the chosen cell steps back, as far as the focus is there */
void cells_outline_chosen(Viewer *v);                        /* its line of light once more, for a picture of the view */
void cells_forget(void);                                   /* another image */
void cells_canvas(Viewer *v, Rect r, bool hover, bool beside, i32 y, i32 x);     /* drawn over the layers; beside: with the card; y, x: the pixel under the mouse */
/* the same over the 3D view: at(x, y, level) gives the place in the window, level 0 = the floor, 1 = the upper edge of the walls */
void cells_canvas_3d(Viewer *v, Rect r, bool hover, bool beside, i32 y, i32 x, void (*at)(double x, double y, double level, double *sx, double *sy));
void cells_flash(const Layer *l, const int *idx, int n, Color c);   /* these pixels of a mask changed: their outline glows for a moment */
void cells_flash_line(const VShape *s, Color c);
#endif
