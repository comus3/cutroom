/* check.h: the tests' whole framework. CHECK(cond) records a failure and goes on;
 * main returns check_result(). */
#ifndef CBASE_CHECK_H
#define CBASE_CHECK_H

#include <stdio.h>

static int check_failures;
static int check_count;

#define CHECK(cond) \
    do { \
        check_count++; \
        if (!(cond)) { \
            check_failures++; \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

static inline int check_result(const char *name)
{
    if (check_failures != 0) {
        fprintf(stderr, "%s: %d of %d checks FAILED\n", name, check_failures, check_count);
        return 1;
    }
    printf("%s: %d checks ok\n", name, check_count);
    return 0;
}

#endif
