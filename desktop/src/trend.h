/* trend.h - the smooth line through a cloud of dots, with its 95 % band (trend.c) */
#ifndef TREND_H
#define TREND_H
#include "base.h"
enum { TREND = 79 };                                           /* 80 points along the line, as ggplot draws it */
typedef struct { double x0, x1, y[TREND + 1], half[TREND + 1]; } Trend;      /* from the smallest to the largest x; half: half the width of the band */
bool trend_fit(const double *x, const double *y, int n, Trend *t);           /* false: fewer than 10 different x, or fewer than 12 dots */
#endif
