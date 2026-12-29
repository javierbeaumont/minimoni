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

/* Unit tests for src/migrate/main.c, with access() and every module it calls faked. */

#define _XOPEN_SOURCE 700

#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "runner.h"

/* --- The seam --- */

static int g_access_fails;

static int fake_access(const char *path, int mode)
{
    if (g_access_fails) {
        errno = EACCES;
        return -1;
    }

    return access(path, mode);
}

#define MINIMONI_VERSION "test"
#define access fake_access
#define main migrate_main
#include "../src/migrate/main.c"
#undef main

/* For main.c to link; no test calls them. */
int migrate_consolidate_and_vacuum(const char *minimoni_exec, const char *db_path)
{
    (void)minimoni_exec;
    (void)db_path;

    return -1;
}

int migrate_exec(const char *minimoni_exec, const char *db_path, const char *sql, const char *value,
                 char *stdout_text, size_t stdout_size, char *stderr_text, size_t stderr_size)
{
    (void)minimoni_exec;
    (void)db_path;
    (void)sql;
    (void)value;
    (void)stdout_text;
    (void)stdout_size;
    (void)stderr_text;
    (void)stderr_size;

    return -1;
}

int migrate_preflight(const char *minimoni_exec, const char *db_path, int *out_version)
{
    (void)minimoni_exec;
    (void)db_path;
    (void)out_version;

    return -1;
}

int migrate_snapshot(const char *minimoni_exec, const char *src_path, const char *dst_path)
{
    (void)minimoni_exec;
    (void)src_path;
    (void)dst_path;

    return -1;
}

const migration_t *migrations_find(int from)
{
    (void)from;

    return NULL;
}

int migrations_latest_version(void) { return -1; }

/* --- Test infrastructure --- */

static char g_dir[64];

static void fail(const char *what)
{
    printf("%s: %s\n", what, strerror(errno));
    exit(1);
}

/* A fresh directory and a reset seam for each test. */
static void fresh(void)
{
    g_access_fails = 0;
    snprintf(g_dir, sizeof(g_dir), "/tmp/minimoni-unit-migrate_main-XXXXXX");

    if (!mkdtemp(g_dir))
        fail("mkdtemp");
}

static int remove_entry(const char *path, const struct stat *info, int flag, struct FTW *ftw)
{
    (void)info;
    (void)flag;
    (void)ftw;

    return remove(path);
}

static void drop(void) { nftw(g_dir, remove_entry, 8, FTW_DEPTH | FTW_PHYS); }

static void create_file(const char *name, mode_t mode)
{
    char path[96];
    snprintf(path, sizeof(path), "%s/%s", g_dir, name);
    int file = open(path, O_WRONLY | O_CREAT | O_EXCL, mode);

    if (file < 0)
        fail(path);

    close(file);
}

/* resolve_minimoni_exec gives `want` for a program started by its path in the test's directory. */
static int started_by_path_gives(const char *want)
{
    char argv0[96];
    char colocated[1024];
    snprintf(argv0, sizeof(argv0), "%s/minimoni-migrate", g_dir);

    return strcmp(resolve_minimoni_exec(argv0, NULL, colocated, sizeof(colocated)), want) == 0;
}

/* As started_by_path_gives, for a program started as `argv0` from the test's directory. */
static int started_there_gives(const char *argv0, const char *want)
{
    int previous_dir = open(".", O_RDONLY | O_DIRECTORY);

    if (previous_dir < 0 || chdir(g_dir) != 0)
        fail(g_dir);

    char colocated[1024];
    int  ok = strcmp(resolve_minimoni_exec(argv0, NULL, colocated, sizeof(colocated)), want) == 0;

    if (fchdir(previous_dir) != 0)
        fail("fchdir");

    close(previous_dir);

    return ok;
}

/* --- Tests: resolve_minimoni_exec --- */

static int test_runs_the_minimoni_given_with_use(void)
{
    fresh();
    create_file("minimoni", 0700);
    char argv0[96];
    char colocated[1024];
    snprintf(argv0, sizeof(argv0), "%s/minimoni-migrate", g_dir);

    const char *by_path = resolve_minimoni_exec(argv0, "./other", colocated, sizeof(colocated));
    const char *by_name =
        resolve_minimoni_exec("minimoni-migrate", "./other", colocated, sizeof(colocated));

    int ok = strcmp(by_path, "./other") == 0 && strcmp(by_name, "./other") == 0;
    drop();

    return ok ? 0 : 1;
}

static int test_started_by_name_runs_the_one_on_path(void)
{
    fresh();
    create_file("minimoni", 0700);

    int ok = started_there_gives("minimoni-migrate", "minimoni");
    drop();

    return ok ? 0 : 1;
}

static int test_started_by_path_runs_the_one_beside_it(void)
{
    fresh();
    create_file("minimoni", 0700);
    char want[96];
    snprintf(want, sizeof(want), "%s/minimoni", g_dir);

    int ok = started_by_path_gives(want) && started_there_gives("./minimoni-migrate", "./minimoni");
    drop();

    return ok ? 0 : 1;
}

static int test_follows_a_symlink_beside_it(void)
{
    fresh();
    create_file("program", 0700);
    char want[96];
    snprintf(want, sizeof(want), "%s/minimoni", g_dir);

    if (symlink("program", want) != 0)
        fail(want);

    int ok = started_by_path_gives(want);
    drop();

    return ok ? 0 : 1;
}

static int test_skips_what_is_not_an_executable_file(void)
{
    fresh();

    int ok = started_by_path_gives("minimoni");
    create_file("minimoni", 0600);
    ok = ok && started_by_path_gives("minimoni");
    drop();

    fresh();
    char path[96];
    snprintf(path, sizeof(path), "%s/minimoni", g_dir);

    if (mkdir(path, 0700) != 0)
        fail(path);

    ok = ok && started_by_path_gives("minimoni");
    drop();

    return ok ? 0 : 1;
}

static int test_skips_one_this_user_cannot_run(void)
{
    fresh();
    create_file("minimoni", 0755);
    g_access_fails = 1;

    int ok = started_by_path_gives("minimoni");
    drop();

    return ok ? 0 : 1;
}

/* Cut to fit, each path would lead to a program in the test's directory. */
static int test_skips_a_path_that_does_not_fit(void)
{
    fresh();
    create_file("minimoni", 0700);
    create_file("minimon", 0700);

    char argv0[2048];
    char colocated[1024];
    snprintf(argv0, sizeof(argv0), "%s/%01024d", g_dir, 0);

    int ok =
        strcmp(resolve_minimoni_exec(argv0, NULL, colocated, sizeof(colocated)), "minimoni") == 0;

    snprintf(argv0, sizeof(argv0), "%s/minimoni-migrate", g_dir);
    size_t too_small = strlen(g_dir) + sizeof("/minimoni") - 1;

    ok = ok && strcmp(resolve_minimoni_exec(argv0, NULL, colocated, too_small), "minimoni") == 0;
    drop();

    return ok ? 0 : 1;
}

/* --- Runner --- */

static const struct test ALL_TESTS[] = {
    T(runs_the_minimoni_given_with_use),       T(started_by_name_runs_the_one_on_path),
    T(started_by_path_runs_the_one_beside_it), T(follows_a_symlink_beside_it),
    T(skips_what_is_not_an_executable_file),   T(skips_one_this_user_cannot_run),
    T(skips_a_path_that_does_not_fit),
};

int main(void) { return run_tests(ALL_TESTS, sizeof(ALL_TESTS) / sizeof(ALL_TESTS[0])); }
