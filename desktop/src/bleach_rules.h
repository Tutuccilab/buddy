/* bleach_rules.h - the rules of the break game Photobleach, without any drawing (that is bleach.c; tests/check_bleach.c plays them).

   Cells sink towards the glass at the bottom of the field. An objective below the glass moves left and right and sends flashes of
   light upwards; a flash that meets a cell takes one of its hits, and a cell without hits left is bleached. A cell that reaches the
   glass costs a chance, without chances the game is over. When no cell is left the next round begins, faster; a round in which none
   reached the glass gives a chance back. All sizes are in pixels of the field, y grows downwards, times in seconds. */
#ifndef BLEACH_RULES_H
#define BLEACH_RULES_H
#include "base.h"

enum { BLEACH_CELLS = 48, BLEACH_CHANCES = 3, BLEACH_HITS = 4, BLEACH_RAYS = 32, BLEACH_EVENTS = 32 };
#define BLEACH_LIFT 1.0                                    /* seconds in which the cells of the first round rise from their places */
#define BLEACH_RELOAD 0.22                                 /* between two flashes */
typedef struct {                                           /* given to bleach_start */
    int x, y, w, h;                                        /* its place in the image */
    int hits;                                              /* 1 .. BLEACH_HITS */
    const int *top, *low;                                  /* per column of the cell: its first row and the one below its last; top == low: nothing there */
} BleachShape;
typedef struct {
    bool in;                                               /* still in the field (or above it) */
    double x, y;                                           /* now */
    int left;                                              /* hits */
    double from_y, at_x, at_y, speed, sway, turn, phase;
} BleachCell;
enum { BLEACH_HIT, BLEACH_GONE, BLEACH_LANDED, BLEACH_ROUND };
typedef struct {
    double w, h, glass;                                    /* the cells land at y = glass */
    const BleachShape *shape; int shapes;                  /* belongs to the caller, as long as the game lasts */
    int pick[BLEACH_CELLS], n;                             /* the cells of this round: at most BLEACH_CELLS of the image */
    BleachCell cell[BLEACH_CELLS];
    int *seen;                                             /* per shape: in how many rounds it was */
    struct { double x, y; } ray[BLEACH_RAYS]; int rays;    /* the upper end of each flash */
    double x, v;                                           /* the objective */
    double t, reload;                                      /* of this round: < 0 while the cells rise; until the next flash */
    int round, chances, score, landed;                     /* round: from 1; landed: in this round */
    bool over;
    struct { int kind, cell; double x, y; } event[BLEACH_EVENTS]; int events;      /* of the last step; cell: number in the image */
    u64 dice;
} Bleach;

void bleach_start(Bleach *b, int w, int h, const BleachShape *shape, int shapes, u64 seed);
void bleach_free(Bleach *b);
/* dt at most 1/30 s. move: -1 .. 1; aim >= 0: go to this x instead (the mouse) */
void bleach_step(Bleach *b, double dt, double move, double aim, bool fire);
double bleach_pace(const Bleach *b);                       /* pixels per second of a usual cell in this round */
double bleach_ray_length(const Bleach *b);
#endif
