#ifndef PARENDB_TEST_HARNESS_H
#define PARENDB_TEST_HARNESS_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int t_failed = 0;
static int t_total = 0;

#define CHECK(cond)                                                                \
    do {                                                                           \
        t_total++;                                                                 \
        if (!(cond)) {                                                             \
            t_failed++;                                                            \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                          \
    } while (0)

#define CHECK_STR(actual, expected)                                                \
    do {                                                                           \
        const char *a_ = (actual);                                                 \
        const char *e_ = (expected);                                               \
        t_total++;                                                                 \
        if (strcmp(a_, e_) != 0) {                                                 \
            t_failed++;                                                            \
            fprintf(stderr, "  FAIL %s:%d\n    expected: %s\n    actual:   %s\n",  \
                    __FILE__, __LINE__, e_, a_);                                   \
        }                                                                          \
    } while (0)

#define CHECK_INT(actual, expected)                                                \
    do {                                                                           \
        long long a_ = (long long)(actual);                                        \
        long long e_ = (long long)(expected);                                      \
        t_total++;                                                                 \
        if (a_ != e_) {                                                            \
            t_failed++;                                                            \
            fprintf(stderr, "  FAIL %s:%d\n    expected: %lld\n    actual:   %lld\n", \
                    __FILE__, __LINE__, e_, a_);                                   \
        }                                                                          \
    } while (0)

#define RUN_TEST(fn)                                                               \
    do {                                                                           \
        int before_ = t_failed;                                                    \
        fn();                                                                      \
        printf("  %s %s\n", t_failed == before_ ? "ok  " : "FAIL", #fn);           \
    } while (0)

static int test_report(void) {
    printf("%d checks, %d failed\n", t_total, t_failed);
    return t_failed ? 1 : 0;
}

#endif
