/* bleach_rules.c - see bleach_rules.h */
#include <math.h>
#include "bleach_rules.h"

static double chance(Bleach *b) { u64 x = b->dice; x ^= x << 13; x ^= x >> 7; x ^= x << 17; b->dice = x; return (double)(x >> 11) / 9007199254740992.0; }
static void tell(Bleach *b, int kind, int cell, double x, double y) {
    if (b->events == BLEACH_EVENTS) return;
    b->event[b->events].kind = kind; b->event[b->events].cell = cell; b->event[b->events].x = x; b->event[b->events++].y = y;
}
static double smooth(double t) { t = CLAMP(t, 0, 1); return t * t * (3 - 2 * t); }

double bleach_ray_length(const Bleach *b) { return 0.035 * b->h; }
/* The cells of a round lie over about 1.7 times the height of the field. They pass in half a minute, or in as long as it takes to
   bleach them all with the light on for 40 % of the time. Every round is a tenth faster, up to 2.2 times. */
double bleach_pace(const Bleach *b) {
    int hits = 0;
    for (int i = 0; i < b->n; i++) hits += b->shape[b->pick[i]].hits;
    return 1.7 * b->h / MAX(30, hits * BLEACH_RELOAD / 0.4) * MIN(pow(1.1, b->round - 1), 2.2);
}
/* which cells: those that were in the fewest rounds so far, by chance among equals */
static void choose(Bleach *b) {
    b->n = 0;
    u8 *in = NEW(u8, (size_t)b->shapes + 1);
    while (b->n < MIN(b->shapes, BLEACH_CELLS)) {
        int best = -1, equals = 0;
        for (int i = 0; i < b->shapes; i++) {
            if (in[i]) continue;
            if (best < 0 || b->seen[i] < b->seen[best]) { best = i; equals = 1; }
            else if (b->seen[i] == b->seen[best] && chance(b) * ++equals < 1) best = i;
        }
        in[best] = 1; b->seen[best]++; b->pick[b->n++] = best;
    }
    mem_free(in);
}
static void next_round(Bleach *b) {
    b->round++; b->landed = 0;
    b->t = b->round == 1 ? -BLEACH_LIFT : 0;
    choose(b);
    double pace = bleach_pace(b), wild = MIN(0.012 + 0.008 * (b->round - 1), 0.05) * b->w;
    for (int i = 0; i < b->n; i++) {
        const BleachShape *s = &b->shape[b->pick[i]];
        BleachCell *c = &b->cell[i];
        *c = (BleachCell){ .in = true, .left = s->hits, .from_y = s->y, .at_x = s->x, .at_y = s->y - 0.72 * b->h };
        if (b->round > 1) {                                /* places by chance above the field, where it is least crowded */
            double least = 1e30;
            for (int go = 0; go < 60 && least > 0; go++) {
                double x = chance(b) * (b->w - s->w), y = -s->h - chance(b) * b->h, over = 0;
                for (int k = 0; k < i; k++) {
                    const BleachShape *o = &b->shape[b->pick[k]];
                    double ox = MIN(x + s->w, b->cell[k].at_x + o->w) - MAX(x, b->cell[k].at_x), oy = MIN(y + s->h, b->cell[k].at_y + o->h) - MAX(y, b->cell[k].at_y);
                    if (ox > 0 && oy > 0) over += ox * oy;
                }
                if (over < least) { least = over; c->at_x = x; c->at_y = y; }
            }
            c->from_y = c->at_y;
        }
        c->speed = pace * (0.9 + 0.2 * chance(b));
        c->sway = wild * (0.5 + chance(b)); c->turn = 6.2831853 / (3 + 3 * chance(b)); c->phase = 6.2831853 * chance(b);
        c->x = s->x; c->y = c->from_y;
        if (b->round > 1) c->x = c->at_x;
    }
}
void bleach_start(Bleach *b, int w, int h, const BleachShape *shape, int shapes, u64 seed) {
    bleach_free(b);
    *b = (Bleach){ .w = w, .h = h, .glass = 0.915 * h, .shape = shape, .shapes = shapes, .chances = BLEACH_CHANCES, .x = w / 2.0, .dice = seed | 1 };
    b->seen = NEW(int, (size_t)shapes + 1);
    for (int i = 0; i < 8; i++) chance(b);
    next_round(b);
}
void bleach_free(Bleach *b) { mem_free(b->seen); b->seen = NULL; }

/* does a flash between y0 (upper end) and y1, a little wide, meet the cell? */
static bool meets(const Bleach *b, int i, double x, double y0, double y1) {
    const BleachShape *s = &b->shape[b->pick[i]];
    const BleachCell *c = &b->cell[i];
    double wide = 0.004 * b->w;
    if (x + wide < c->x || x - wide >= c->x + s->w || y1 < c->y || y0 > c->y + s->h) return false;
    int a = MAX((int)floor(x - wide - c->x), 0), e = MIN((int)floor(x + wide - c->x), s->w - 1);
    for (int k = a; k <= e; k++) if (s->low[k] > s->top[k] && y0 <= c->y + s->low[k] && y1 >= c->y + s->top[k]) return true;
    return false;
}
void bleach_step(Bleach *b, double dt, double move, double aim, bool fire) {
    b->events = 0;
    if (b->over) return;
    b->t += dt;
    /* the objective: at full speed after a tenth of a second, and it stops as quickly */
    double top = 0.75 * b->w;
    if (aim >= 0) {
        double way = CLAMP(aim, 0, b->w) - b->x, most = 2.2 * top * dt;
        b->x += CLAMP(way, -most, most); b->v = 0;
    } else {
        double want = CLAMP(move, -1, 1) * top, change = top * dt / 0.1;
        b->v += CLAMP(want - b->v, -change, change);
        b->x += b->v * dt;
    }
    double edge = 0.03 * b->w;
    if (b->x < edge || b->x > b->w - edge) { b->x = CLAMP(b->x, edge, b->w - edge); b->v = 0; }
    /* the cells */
    for (int i = 0; i < b->n; i++) {
        BleachCell *c = &b->cell[i];
        const BleachShape *s = &b->shape[b->pick[i]];
        if (!c->in) continue;
        double run = MAX(b->t, 0);
        c->y = (b->t < 0 ? c->from_y + (c->at_y - c->from_y) * smooth(1 + b->t / BLEACH_LIFT) : c->at_y) + c->speed * run;
        c->x = CLAMP(c->at_x + c->sway * (sin(c->turn * run + c->phase) - sin(c->phase)), 0, MAX(b->w - s->w, 0));
        if (b->t >= 0 && c->y + s->h >= b->glass) {
            c->in = false; b->landed++; b->chances--;
            tell(b, BLEACH_LANDED, b->pick[i], c->x, c->y);
            if (b->chances <= 0) { b->chances = 0; b->over = true; return; }
        }
    }
    /* the light */
    double fly = 1.5 * b->h * dt, length = bleach_ray_length(b);
    for (int r = 0; r < b->rays; r++) {
        double y1 = b->ray[r].y + length;
        b->ray[r].y -= fly;
        int met = -1;
        double low = -1e30;
        for (int i = 0; i < b->n; i++) {                   /* the lowest of those in its way */
            double bottom = b->cell[i].y + b->shape[b->pick[i]].h;
            if (b->cell[i].in && bottom > low && bottom > 0 && meets(b, i, b->ray[r].x, b->ray[r].y, y1)) { met = i; low = bottom; }
        }
        if (met >= 0) {
            BleachCell *c = &b->cell[met];
            c->left--;
            tell(b, c->left ? BLEACH_HIT : BLEACH_GONE, b->pick[met], c->left ? b->ray[r].x : c->x, c->left ? MAX(b->ray[r].y, c->y) : c->y);
            if (!c->left) { c->in = false; b->score++; }
        }
        if (met >= 0 || b->ray[r].y + length < 0) { b->ray[r] = b->ray[--b->rays]; r--; }
    }
    b->reload = MAX(b->reload - dt, 0);
    if (fire && b->t >= 0 && b->reload <= 0 && b->rays < BLEACH_RAYS) {
        b->ray[b->rays].x = b->x; b->ray[b->rays++].y = b->glass - length;
        b->reload = BLEACH_RELOAD;
    }
    bool any = false;
    for (int i = 0; i < b->n; i++) any |= b->cell[i].in;
    if (!any && b->shapes) {
        if (!b->landed && b->chances < BLEACH_CHANCES) b->chances++;
        next_round(b);
        tell(b, BLEACH_ROUND, -1, 0, 0);
    }
}
