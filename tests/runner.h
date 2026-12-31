/*
 * minimoni: zero-dependency system monitoring
 *
 * Copyright (C) 2026 Javier Beaumont <noreply@javier.beaumont.eus>
 *
 * This file is part of minimoni.
 *
 * minimoni is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * minimoni is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with minimoni. If not, see <https://www.gnu.org/licenses/>.
 */

/* The runner the C test suites share. Each suite is a program of its own: its tests return 0 on
 * pass and 1 on failure, and T() lists them in ALL_TESTS. A helper that only one suite needs lives
 * in that suite. */

#ifndef MINIMONI_TEST_RUNNER_H
#define MINIMONI_TEST_RUNNER_H

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct test {
    const char *name;
    int (*fn)(void);
} test_t;

/* Build a test_t entry whose function is `test_<n>`. */
#define T(n) {#n, test_##n}

/* Prints why `what` failed, from errno, and ends the suite. */
static inline void fail(const char *what)
{
    printf("%s: %s\n", what, strerror(errno));
    exit(1);
}

/* Runs each test and prints whether it passed. Returns 0 if all did, 1 if any failed. From main():
 *
 *   int main(void) {
 *       freopen("/dev/null", "w", stderr);   // optional
 *       return run_tests(ALL_TESTS, sizeof(ALL_TESTS) / sizeof(ALL_TESTS[0]));
 *   } */
static inline int run_tests(const test_t *tests, size_t n)
{
    int failed = 0;
    for (size_t i = 0; i < n; i++) {
        printf("  %-45s ", tests[i].name);
        fflush(stdout);
        int r = tests[i].fn();
        if (r) {
            failed++;
            printf("FAIL\n");
        } else {
            printf("ok\n");
        }
    }
    printf("\n  %zu/%zu tests passed\n", n - failed, n);
    return failed ? 1 : 0;
}

#endif /* MINIMONI_TEST_RUNNER_H */
