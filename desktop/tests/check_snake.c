/* check_snake.c - plays the rules of the break game (src/snake_rules.c) without a window.
   gcc -std=gnu11 -O2 -Wall -Wextra -fsanitize=address,undefined -o check_snake tests/check_snake.c src/snake_rules.c src/base.c -lm -lpthread
   ./check_snake        prints what went wrong, or "all good" */
#include <stdio.h>
#include <stdlib.h>
#include "../src/snake_rules.h"
static int bad;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad++; } } while (0)

static void sound(const Snake *s) {                        /* the body is one chain without a tile used twice */
    int on = 0;
    for (int i = 0; i < s->cols * s->rows; i++) on += s->on[i];
    CHECK(on == s->n);
    for (int i = 1; i < s->n; i++) CHECK(abs(s->body[i].x - s->body[i - 1].x) + abs(s->body[i].y - s->body[i - 1].y) == 1);
}
int main(void) {
    Snake s = {0};
    /* walls: straight on from the start */
    snake_start(&s, 20, 10, 0, NULL, NULL, 0);
    CHECK(s.n == SNAKE_START && s.dx == 1);
    int steps = 0, room = 19 - s.body[0].x;
    while (snake_step(&s)) steps++;
    CHECK(steps == room && s.dead && s.score == 0 && s.n == SNAKE_START);
    CHECK(!snake_step(&s));
    /* straight back and straight on are no turns; two quick keys are kept, a third is not */
    snake_start(&s, 20, 10, 0, NULL, NULL, 0);
    CHECK(!snake_turn(&s, -1, 0) && !snake_turn(&s, 1, 0));
    CHECK(snake_turn(&s, 0, -1) && !snake_turn(&s, 0, 1) && snake_turn(&s, -1, 0) && !snake_turn(&s, 0, 1));
    Tile a = s.body[0];
    CHECK(snake_step(&s) && s.body[0].x == a.x && s.body[0].y == a.y - 1);
    CHECK(snake_step(&s) && s.body[0].x == a.x - 1 && s.body[0].y == a.y - 1);
    /* a snake of 4 may follow its own tail in a square of 2 x 2, for ever */
    for (int i = 0; i < 40; i++) {
        int dx = s.dx, dy = s.dy;
        CHECK(snake_turn(&s, dy, -dx));
        CHECK(snake_step(&s));
        sound(&s);
    }
    /* food: one on two tiles counts once, two on one tile count twice; the snake grows one tile per step */
    snake_start(&s, 20, 10, 0, NULL, NULL, 0);
    int x = s.body[0].x, y = s.body[0].y;
    Bite b[] = { { y * 20 + x + 3, 0 }, { y * 20 + x + 4, 0 }, { y * 20 + x + 5, 1 }, { y * 20 + x + 5, 2 } };
    snake_start(&s, 20, 10, 3, NULL, b, 4);
    /* it may start elsewhere now: lead it there along the free row of the food */
    while (s.body[0].y != y) { snake_turn(&s, 0, s.body[0].y < y ? 1 : -1); CHECK(snake_step(&s)); }
    snake_turn(&s, 1, 0);
    int n = s.n;
    while (s.body[0].x < x + 3) CHECK(snake_step(&s));
    CHECK(s.score == 1 && s.n == n + 1 && s.n_ate == 1 && s.ate[0] == 0);
    CHECK(snake_step(&s) && s.score == 1 && s.n == n + 1);
    CHECK(snake_step(&s) && s.score == 3 && s.n == n + 2 && s.n_ate == 2 && s.remain == 0);
    CHECK(snake_step(&s) && s.n == n + 3);
    CHECK(snake_step(&s) && s.n == n + 3);
    sound(&s);
    snake_refill(&s, b, 4);
    CHECK(s.remain == 3 && s.round == 1 && s.score == 3);
    /* on its own body: long enough for a square it dies */
    snake_turn(&s, 0, 1); CHECK(snake_step(&s)); snake_turn(&s, -1, 0); CHECK(snake_step(&s)); snake_turn(&s, 0, -1);
    CHECK(!snake_step(&s) && s.dead);
    /* tenths: 1.4 + 1.4 + 2.5 tiles are 1, then 1, then 3 (5.3 in all), one tile per step */
    int tenths[] = { 14, 14, 25 };
    Bite c[] = { { 5 * 20 + 10, 0 }, { 5 * 20 + 11, 1 }, { 5 * 20 + 12, 2 } };
    snake_start(&s, 20, 10, 3, tenths, c, 3);
    while (s.body[0].y != 5) { snake_turn(&s, 0, s.body[0].y < 5 ? 1 : -1); CHECK(snake_step(&s)); }
    snake_turn(&s, 1, 0);
    while (s.body[0].x < 9) CHECK(snake_step(&s));
    for (int i = 0; i < 3; i++) { CHECK(snake_step(&s) && s.n_ate == 1 && s.tiles[0] == (i == 2 ? 3 : 1) && s.n == SNAKE_START + 1 + i); }
    CHECK(s.grow == 2 && s.tenths == 3 && snake_step(&s) && snake_step(&s) && snake_step(&s) && s.n == SNAKE_START + 5 && !s.grow);
    /* many random games: the chain stays sound, and eaten + remaining is always all food */
    srand(1);
    long eaten = 0;
    for (int game = 0; game < 2000; game++) {
        int cols = 8 + rand() % 30, rows = 8 + rand() % 30, foods = rand() % 60, m = 0;
        Bite many[240];
        int gain[60], got = 0;
        for (int f = 0; f < foods; f++) { int at = rand() % (cols * rows - 4); gain[f] = 10 + rand() % 91; for (int k = 0; k < 1 + rand() % 4; k++) many[m++] = (Bite){ at + k, f }; }
        snake_start(&s, cols, rows, foods, gain, many, m);
        for (int i = 0; i < 3000 && !s.dead; i++) {
            /* any way that is free, rather straight on */
            for (int t = 0; t < 4; t++) {
                int dx = t || rand() % 6 == 0 ? (rand() % 3) - 1 : s.dx, dy = dx ? 0 : rand() % 2 * 2 - 1;
                if (dx == s.dx && !t) dy = s.dy;
                int qx = s.body[0].x + dx, qy = s.body[0].y + dy;
                if (qx < 0 || qy < 0 || qx >= cols || qy >= rows || s.on[qy * cols + qx]) continue;
                snake_turn(&s, dx, dy);
                break;
            }
            int was = s.remain;
            if (snake_step(&s)) CHECK(was - s.remain == s.n_ate);
            for (int k = 0; k < s.n_ate; k++) got += gain[s.ate[k]];
            if (foods && !s.remain) snake_refill(&s, many, m);
        }
        CHECK(s.score == s.round * foods + foods - s.remain);
        CHECK(10 * (s.n + s.grow - SNAKE_START) + s.tenths == got && s.grow >= 0);
        sound(&s);
        eaten += s.score;
    }
    snake_free(&s);
    printf(bad ? "%d checks failed\n" : "all good (%d failures, %ld pieces of food eaten in the random games)\n", bad, eaten);
    return bad != 0;
}
