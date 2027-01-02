/* check_bleach.c - plays the rules of the break game Photobleach (src/bleach_rules.c) without a window.
   gcc -std=gnu11 -O2 -Wall -Wextra -fsanitize=address,undefined -o check_bleach tests/check_bleach.c src/bleach_rules.c src/base.c -lm -lpthread
   ./check_bleach       prints what went wrong, or "all good", and how far three players get */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "../src/bleach_rules.h"
static int bad;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad++; } } while (0)
enum { W = 800, SIZE = 90 };
static int top[SIZE], low[SIZE];
static void shapes(BleachShape *s, int n, int hits) {      /* round cells */
    for (int i = 0; i < SIZE; i++) { double d = i + 0.5 - SIZE / 2.0, h = sqrt(SIZE * SIZE / 4.0 - d * d); top[i] = (int)(SIZE / 2.0 - h); low[i] = (int)ceil(SIZE / 2.0 + h); }
    for (int i = 0; i < n; i++) s[i] = (BleachShape){ rand() % (W - SIZE), rand() % (W - SIZE), SIZE, SIZE, hits ? hits : 1 + rand() % BLEACH_HITS, top, low };
}
/* goes below the lowest cell; late: looks only every so many seconds and aims a little beside it */
static int play(const BleachShape *s, int n, u64 seed, double late, int rounds, double *seconds) {
    Bleach b = {0};
    bleach_start(&b, W, W, s, n, seed);
    double aim = W / 2.0, t = 0, look = 0;
    int cells = 0, landed = 0;
    while (!b.over && b.round <= rounds && t < 3600) {
        if (t >= look) {
            look = t + late;
            int k = -1;
            for (int i = 0; i < b.n; i++) if (b.cell[i].in && (k < 0 || b.cell[i].y > b.cell[k].y)) k = i;
            if (k >= 0) aim = b.cell[k].x + SIZE / 2.0 + late * 60 * (rand() % 200 - 100) / 100.0;
        }
        double d = aim - b.x;
        int before = b.score;
        bleach_step(&b, 1 / 60.0, fabs(d) < 8 ? 0 : d > 0 ? 1 : -1, -1, true);
        t += 1 / 60.0;
        for (int i = 0; i < b.events; i++) { cells += b.event[i].kind == BLEACH_GONE; landed += b.event[i].kind == BLEACH_LANDED; CHECK(b.event[i].cell < n); }
        CHECK(b.score - before <= 4 && b.score == cells && b.chances >= 0 && b.chances <= BLEACH_CHANCES && b.rays <= BLEACH_RAYS);
        CHECK(b.x >= 0 && b.x <= W);
        for (int i = 0; i < b.n; i++) CHECK(!b.cell[i].in || (b.cell[i].left >= 1 && b.cell[i].x >= 0 && b.cell[i].x + SIZE <= W && (b.t < 0 || b.cell[i].y + SIZE < b.glass + 1e-9)));
    }
    CHECK(!b.over || landed >= BLEACH_CHANCES);
    *seconds = t;
    int score = b.score;
    bleach_free(&b);
    return score;
}
int main(void) {
    BleachShape s[200];
    Bleach b = {0};
    srand(3);
    /* nobody shoots: three cells reach the glass and it is over; nothing happens after that */
    shapes(s, 20, 0);
    bleach_start(&b, W, W, s, 20, 5);
    CHECK(b.n == 20 && b.round == 1 && b.chances == 3);
    for (int i = 0; i < 20; i++) CHECK(b.cell[i].x == s[b.pick[i]].x && b.cell[i].y == s[b.pick[i]].y);      /* they begin where they are in the image */
    int landed = 0, steps = 0;
    while (!b.over && steps++ < 20000) { bleach_step(&b, 1 / 60.0, 0, -1, false); for (int i = 0; i < b.events; i++) landed += b.event[i].kind == BLEACH_LANDED; }
    CHECK(b.over && landed == 3 && b.score == 0 && b.chances == 0);
    double at = b.x; bleach_step(&b, 1 / 60.0, 1, -1, true); CHECK(b.x == at && !b.events && !b.rays);
    /* one cell with three hits right above the objective: two flashes dim it, the third ends it, then the next round comes */
    s[0] = (BleachShape){ W / 2 - SIZE / 2, 600, SIZE, SIZE, 3, top, low };
    bleach_start(&b, W, W, s, 1, 5);
    int hit = 0, gone = 0, round = 0;
    for (steps = 0; steps < 600 && !round; steps++) { bleach_step(&b, 1 / 60.0, 0, b.cell[0].x + SIZE / 2.0, true); for (int i = 0; i < b.events; i++) { hit += b.event[i].kind == BLEACH_HIT; gone += b.event[i].kind == BLEACH_GONE; round += b.event[i].kind == BLEACH_ROUND; } }
    CHECK(hit == 2 && gone == 1 && round == 1 && b.round == 2 && b.score == 1 && b.chances == 3);
    /* a flash beside the cell passes; the objective stays in the field */
    bleach_start(&b, W, W, s, 1, 5);
    for (steps = 0; steps < 300; steps++) { bleach_step(&b, 1 / 60.0, -1, -1, true); CHECK(b.cell[0].left == 3); }
    CHECK(b.x > 0 && b.x < 0.05 * W);
    /* many cells: never more than BLEACH_CELLS at once, and all have had their turn after a few rounds */
    shapes(s, 200, 1);
    bleach_start(&b, W, W, s, 200, 9);
    CHECK(b.n == BLEACH_CELLS);
    for (int r = 1; r < 5; r++) { for (int i = 0; i < b.n; i++) b.cell[i].in = false; bleach_step(&b, 1 / 60.0, 0, -1, false); }
    CHECK(b.round == 5);
    for (int i = 0; i < 200; i++) CHECK(b.seen[i] >= 1 && b.seen[i] <= 2);
    /* no cells at all */
    bleach_start(&b, W, W, s, 0, 9);
    for (steps = 0; steps < 100; steps++) bleach_step(&b, 1 / 60.0, 1, -1, true);
    CHECK(!b.over && b.round == 1);
    bleach_free(&b);
    static const struct { const char *name; double late; } who[] = { { "quick", 0.05 }, { "usual", 0.35 }, { "slow", 0.7 } };
    for (int k = 0; k < COUNT(who); k++) {
        double sum = 0, time = 0, sec;
        for (int g = 0; g < 40; g++) { shapes(s, 20, 0); sum += play(s, 20, (u64)g + 1, who[k].late, 40, &sec); time += sec; }
        printf("%s player: %.0f cells, %.0f s\n", who[k].name, sum / 40, time / 40);
    }
    puts(bad ? "NOT good" : "all good");
    return bad != 0;
}
