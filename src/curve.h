/* curve: a piecewise-linear curve written as "t:v,t:v,..." (for example "0:0.1,60:0.5"). */
#ifndef CR_CURVE_H
#define CR_CURVE_H

#include <stdbool.h>
#include <stddef.h>

#include "util.h"

#define CR_CURVE_MAX 128

struct cr_curve {
    size_t n;
    double t[CR_CURVE_MAX]; /* strictly increasing */
    double v[CR_CURVE_MAX];
};

/* Parses "t:v,t:v". The times must increase. false with a reason. */
bool cr_curve_parse(const char *text, struct cr_curve *c, char err[CR_ERR]);
/* The value at t: linear between points, the first value before the first point, the last value
 * after the last point (0 for an empty curve). */
double cr_curve_at(const struct cr_curve *c, double t);

#endif
