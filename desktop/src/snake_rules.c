/* snake_rules.c - see snake_rules.h */
#include <stdlib.h>
#include "snake_rules.h"

void snake_free(Snake *s) {
    mem_free(s->body); mem_free(s->on); mem_free(s->first); mem_free(s->bite); mem_free(s->eaten); mem_free(s->gain);
    memset(s, 0, sizeof *s);
}
static void lay(Snake *s, const Bite *bites, int n) {
    size_t tiles = (size_t)s->cols * (size_t)s->rows;
    mem_free(s->first); mem_free(s->bite);
    s->first = NEW(int, tiles + 2); s->bite = NEW(Bite, (size_t)n + 1);
    for (int i = 0; i < n; i++) s->first[bites[i].tile + 2]++;
    for (size_t i = 2; i < tiles + 2; i++) s->first[i] += s->first[i - 1];
    for (int i = 0; i < n; i++) s->bite[s->first[bites[i].tile + 1]++] = bites[i];
}
void snake_start(Snake *s, int cols, int rows, int foods, const int *gain, const Bite *bites, int n) {
    snake_free(s);
    s->cols = cols; s->rows = rows; s->foods = s->remain = foods;
    size_t tiles = (size_t)cols * (size_t)rows;
    s->body = NEW(Tile, tiles); s->on = NEW(u8, tiles); s->eaten = NEW(u8, (size_t)foods + 1);
    s->gain = NEW(int, (size_t)foods + 1);
    for (int i = 0; i < foods; i++) s->gain[i] = gain ? gain[i] : 10;
    lay(s, bites, n);
    /* to the right, with the head left of the middle: the place with the least food on it and just ahead, near the middle when equal */
    int by = rows / 2, bx = SNAKE_START - 1, best = 1 << 30;
    for (int y = 1; y < rows - 1; y++) for (int x = SNAKE_START; x <= cols / 2; x++) {
        int food = 0;
        for (int k = 1 - SNAKE_START; k <= 2 && x + k < cols; k++) food += s->first[y * cols + x + k + 1] - s->first[y * cols + x + k];
        int cost = food * 1000 + abs(2 * y - rows) + abs(3 * x - cols);
        if (cost < best) { best = cost; by = y; bx = x; }
    }
    s->n = MIN(SNAKE_START, bx + 1); s->dx = 1;
    for (int i = 0; i < s->n; i++) { s->body[i] = (Tile){ bx - i, by }; s->on[by * cols + bx - i] = 1; }
    s->left = s->body[s->n - 1];
}
bool snake_turn(Snake *s, int dx, int dy) {
    int was_x = s->turns ? s->turn[s->turns - 1].dx : s->dx;
    if (s->dead || s->turns == COUNT(s->turn) || (dx != 0) == (was_x != 0)) return false;
    s->turn[s->turns].dx = dx; s->turn[s->turns++].dy = dy;
    return true;
}
bool snake_step(Snake *s) {
    s->n_ate = 0;
    if (s->dead) return false;
    if (s->turns) { s->dx = s->turn[0].dx; s->dy = s->turn[0].dy; s->turn[0] = s->turn[1]; s->turns--; }
    Tile to = { s->body[0].x + s->dx, s->body[0].y + s->dy }, tail = s->body[s->n - 1];
    if (to.x < 0 || to.y < 0 || to.x >= s->cols || to.y >= s->rows) { s->dead = true; return false; }
    int at = to.y * s->cols + to.x, food = 0;
    for (int i = s->first[at], t = s->tenths; i < s->first[at + 1]; i++) if (!s->eaten[s->bite[i].food]) { t += s->gain[s->bite[i].food]; food += t / 10; t %= 10; }
    bool longer = (s->grow > 0 || food > 0) && s->n < s->cols * s->rows;
    if (s->on[at] && (longer || to.x != tail.x || to.y != tail.y)) { s->dead = true; return false; }
    for (int i = s->first[at]; i < s->first[at + 1]; i++) {
        int f = s->bite[i].food;
        if (s->eaten[f]) continue;
        int tenths = s->tenths + s->gain[f];
        s->eaten[f] = 1; s->remain--; s->score++; s->grow += tenths / 10; s->tenths = tenths % 10;
        if (s->n_ate < SNAKE_BITES) { s->ate[s->n_ate] = f; s->tiles[s->n_ate++] = tenths / 10; }
    }
    if (longer) s->grow--; else s->on[tail.y * s->cols + tail.x] = 0;
    memmove(s->body + 1, s->body, sizeof(Tile) * (size_t)(s->n - 1 + longer));
    s->n += longer;
    s->body[0] = to; s->on[at] = 1; s->left = tail;
    return true;
}
void snake_refill(Snake *s, const Bite *bites, int n) { lay(s, bites, n); memset(s->eaten, 0, (size_t)s->foods + 1); s->remain = s->foods; s->round++; }
