/* snake_rules.h - the rules of the game Snake on a grid, without any drawing (that is snake.c; tests/check_snake.c plays them).

   The snake moves one tile per step. It dies at the edge of the grid and on its own body; the tile its tail leaves in the same
   step is free. Food lies on one or more tiles; the head on any of them eats it. A piece makes the snake longer by its own number of
   tiles, in tenths: what is left of a tile is kept for the next piece. The snake grows one tile per step. */
#ifndef SNAKE_RULES_H
#define SNAKE_RULES_H
#include "base.h"

typedef struct { int x, y; } Tile;
typedef struct { int tile, food; } Bite;                   /* this food can be eaten on this tile (y * cols + x); each pair once */
enum { SNAKE_START = 4, SNAKE_BITES = 32 };
typedef struct {
    int cols, rows;
    Tile *body; int n;                                     /* body[0] is the head */
    Tile left;                                             /* the tile the tail was on before the last step (the same as the tail when it grew) */
    u8 *on;                                                /* per tile: the snake is on it */
    int dx, dy;                                            /* the direction of the last step */
    struct { int dx, dy; } turn[2]; int turns;             /* asked for, one per step: two quick keys make a U-turn of two steps */
    int grow, tenths;                                      /* still to grow: tiles, and the tenths of a tile that are left over */
    bool dead;
    int *first; Bite *bite;                                /* the bites of tile i: first[i] .. first[i + 1] - 1 */
    u8 *eaten; int *gain; int foods, remain;               /* gain: tenths of a tile per food */
    int score, round;                                      /* eaten in all; how often all food was eaten */
    int ate[SNAKE_BITES], tiles[SNAKE_BITES], n_ate;       /* in the last step: the food, and how many tiles it gives */
} Snake;

/* a new game; bites and gain (NULL: one tile each) are copied. The snake starts where it finds little food under it and room ahead */
void snake_start(Snake *s, int cols, int rows, int foods, const int *gain, const Bite *bites, int n);
void snake_free(Snake *s);
bool snake_turn(Snake *s, int dx, int dy);                 /* false: not possible (straight on or straight back) */
bool snake_step(Snake *s);                                 /* false: it is dead */
void snake_refill(Snake *s, const Bite *bites, int n);     /* all food is back, on these tiles; the snake stays as it is */
#endif
