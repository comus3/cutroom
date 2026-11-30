#include "curve.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

bool cr_curve_parse(const char *text, struct cr_curve *c, char err[CR_ERR])
{
    memset(c, 0, sizeof *c);
    const char *p = text;
    for (;;) {
        char *end = NULL;
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        double t = strtod(p, &end);
        while (end != p && (*end == ' ' || *end == '\t')) {
            end++;
        }
        if (end == p || *end != ':') {
            return CR_FAIL(err, "curve '%.80s': expected TIME:VALUE at '%.20s'", text, p);
        }
        p = end + 1;
        double v = strtod(p, &end);
        if (end == p) {
            return CR_FAIL(err, "curve '%.80s': no value after the colon at '%.20s'", text, p - 1);
        }
        p = end;
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p != ',' && *p != '\0') {
            return CR_FAIL(err, "curve '%.80s': unexpected '%.20s'", text, p);
        }
        if (!isfinite(t) || !isfinite(v)) {
            return CR_FAIL(err, "curve '%.80s': numbers must be finite", text);
        }
        if (c->n >= CR_CURVE_MAX) {
            return CR_FAIL(err, "curve '%.80s': more than %d points", text, CR_CURVE_MAX);
        }
        if (c->n > 0 && t <= c->t[c->n - 1]) {
            return CR_FAIL(err, "curve '%.80s': times must increase (%g after %g)", text, t, c->t[c->n - 1]);
        }
        c->t[c->n] = t;
        c->v[c->n] = v;
        c->n++;
        if (*p == ',') {
            p++;
        }
    }
    if (c->n == 0) {
        return CR_FAIL(err, "curve '%.80s': no points", text);
    }
    return true;
}

double cr_curve_at(const struct cr_curve *c, double t)
{
    if (c->n == 0) {
        return 0.0;
    }
    if (t <= c->t[0]) {
        return c->v[0];
    }
    for (size_t i = 1; i < c->n; i++) {
        if (t < c->t[i]) {
            double u = (t - c->t[i - 1]) / (c->t[i] - c->t[i - 1]);
            return c->v[i - 1] + u * (c->v[i] - c->v[i - 1]);
        }
    }
    return c->v[c->n - 1];
}
