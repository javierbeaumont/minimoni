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

/* Unit tests for src/migrate/main.c, with access(), getpid() and every module it calls faked. */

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

static pid_t fake_getpid(void) { return 7; }

#define MINIMONI_VERSION "test"
#define access fake_access
#define getpid fake_getpid
#define main migrate_main
#include "../src/migrate/main.c"
#undef main

static char g_calls[512]; /* every call given a database, in order, each path without g_dir */
static char g_dir[64];
static int  g_verify_result;
static int  g_version; /* the user_version preflight reports */

static void record(const char *minimoni_exec, const char *call, const char *path)
{
    if (strcmp(minimoni_exec, "minimoni") != 0)
        call = "another program";

    size_t      len = strlen(g_calls);
    size_t      dir_len = strlen(g_dir);
    const char *name = strncmp(path, g_dir, dir_len) == 0 ? path + dir_len + 1 : path;
    snprintf(g_calls + len, sizeof(g_calls) - len, "%s %s\n", call, name);
}

static int verify_source(const char *minimoni_exec, const char *db_path)
{
    record(minimoni_exec, "verify", db_path);

    return g_verify_result;
}

static int verify_step_2(const char *minimoni_exec, const char *db_path)
{
    record(minimoni_exec, "verify step 2", db_path);

    return 0;
}

static const struct migration STEPS[] = {
    {0, 1, verify_source, "step 1"},
    {1, 2, verify_step_2, "step 2"},
    {2, 3, NULL, "step 3"},
};

int migrate_consolidate_and_vacuum(const char *minimoni_exec, const char *db_path)
{
    record(minimoni_exec, "compact", db_path);

    return 0;
}

int migrate_exec(const char *minimoni_exec, const char *db_path, const char *sql, const char *value,
                 char *stdout_text, size_t stdout_size, char *stderr_text, size_t stderr_size)
{
    (void)value;
    record(minimoni_exec, sql, db_path);

    if (stdout_size > 0)
        stdout_text[0] = '\0';
    if (stderr_size > 0)
        stderr_text[0] = '\0';

    return 0;
}

int migrate_preflight(const char *minimoni_exec, const char *db_path, int *out_version)
{
    record(minimoni_exec, "preflight", db_path);
    *out_version = g_version;

    return 0;
}

int migrate_snapshot(const char *minimoni_exec, const char *src_path, const char *dst_path)
{
    record(minimoni_exec, "snapshot", src_path);
    record(minimoni_exec, "to", dst_path);

    return 0;
}

const struct migration *migrations_find(int from)
{
    for (size_t i = 0; i < sizeof(STEPS) / sizeof(STEPS[0]); i++) {
        if (STEPS[i].from_version == from)
            return &STEPS[i];
    }

    return NULL;
}

int migrations_latest_version(void)
{
    return STEPS[sizeof(STEPS) / sizeof(STEPS[0]) - 1].to_version;
}

/* --- Test infrastructure --- */

static char g_db[96];
static int  g_saved[3] = {-1, -1, -1}; /* copies of stdout and stderr, indexed by descriptor */
static char g_stderr_text[2048];
static char g_stdout_text[256];

static void fail(const char *what)
{
    printf("%s: %s\n", what, strerror(errno));
    exit(1);
}

/* A reset seam and a fresh directory holding an empty database file. */
static void fresh(void)
{
    g_access_fails = 0;
    snprintf(g_dir, sizeof(g_dir), "/tmp/minimoni-unit-migrate_main-XXXXXX");

    if (!mkdtemp(g_dir))
        fail("mkdtemp");

    snprintf(g_db, sizeof(g_db), "%s/metrics.db", g_dir);
    FILE *db = fopen(g_db, "w");

    if (!db)
        fail(g_db);

    fclose(db);

    g_calls[0] = '\0';
    g_verify_result = 0;
    g_version = 0;
}

static int remove_entry(const char *path, const struct stat *info, int flag, struct FTW *ftw)
{
    (void)info;
    (void)flag;
    (void)ftw;

    return remove(path);
}

static void drop(void) { nftw(g_dir, remove_entry, 8, FTW_DEPTH | FTW_PHYS); }

/* stdout and stderr go to files in the test's directory until captured() puts them back. Stderr
 * goes first, so that fail() still prints to the terminal. */
static void capture(void)
{
    fflush(stdout);
    fflush(stderr);

    for (int fd = STDERR_FILENO; fd >= STDOUT_FILENO; fd--) {
        char path[96];
        snprintf(path, sizeof(path), "%s/fd%d", g_dir, fd);

        int file = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        g_saved[fd] = dup(fd);

        if (file < 0 || g_saved[fd] < 0 || dup2(file, fd) < 0)
            fail("capture");

        close(file);
    }
}

/* What went to descriptor `fd` since capture(), as a string in `text`. */
static void read_back(int fd, char *text, size_t capacity)
{
    char path[96];
    snprintf(path, sizeof(path), "%s/fd%d", g_dir, fd);
    FILE *file = fopen(path, "r");

    if (!file)
        fail(path);

    size_t len = fread(text, 1, capacity - 1, file);
    text[len] = '\0';
    fclose(file);
}

/* Puts stdout and stderr back and reads what went to them into g_stdout_text and g_stderr_text. */
static void captured(void)
{
    fflush(stdout);
    fflush(stderr);

    for (int fd = STDOUT_FILENO; fd <= STDERR_FILENO; fd++) {
        if (dup2(g_saved[fd], fd) < 0)
            fail("captured");

        close(g_saved[fd]);
    }

    read_back(STDOUT_FILENO, g_stdout_text, sizeof(g_stdout_text));
    read_back(STDERR_FILENO, g_stderr_text, sizeof(g_stderr_text));
}

/* do_migrate's exit code on g_db, with do_backup set and its output captured. */
static int migrate(int dry_run, int force)
{
    capture();
    int exit_code = do_migrate("minimoni", g_db, 1, dry_run, force);
    captured();

    return exit_code;
}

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

/* --- Tests: do_migrate --- */

/* Only the first step's check runs. */
static int test_migrates_when_the_fingerprint_check_passes(void)
{
    fresh();
    int exit_code = migrate(0, 0);

    int ok = exit_code == 0 && g_stdout_text[0] == '\0' &&
             strcmp(g_calls, "preflight metrics.db\n"
                             "verify metrics.db\n"
                             "snapshot metrics.db\n"
                             "to metrics.db.backup-pre-migrate-v0\n"
                             "step 1 metrics.db\n"
                             "step 2 metrics.db\n"
                             "step 3 metrics.db\n"
                             "compact metrics.db\n") == 0 &&
             strstr(g_stderr_text, "migrate: success, database at user_version=3\n");
    drop();

    return ok ? 0 : 1;
}

static int test_refuses_when_the_fingerprint_check_fails(void)
{
    fresh();
    g_verify_result = 1;
    int migration_exit_code = migrate(0, 0);

    int refused = migration_exit_code == 1 && g_stdout_text[0] == '\0' &&
                  strcmp(g_calls, "preflight metrics.db\nverify metrics.db\n") == 0;
    drop();

    fresh();
    g_verify_result = 1;
    int dry_run_exit_code = migrate(1, 0);

    int blocked = dry_run_exit_code == 1 && strcmp(g_stdout_text, "status: blocked\n") == 0 &&
                  strcmp(g_calls, "preflight metrics.db\nverify metrics.db\n") == 0;
    drop();

    return refused && blocked ? 0 : 1;
}

static int test_migrates_from_a_version_without_a_check(void)
{
    fresh();
    g_version = 2;
    int exit_code = migrate(0, 0);

    int ok = exit_code == 0 && g_stdout_text[0] == '\0' &&
             strcmp(g_calls, "preflight metrics.db\n"
                             "snapshot metrics.db\n"
                             "to metrics.db.backup-pre-migrate-v2\n"
                             "step 3 metrics.db\n"
                             "compact metrics.db\n") == 0 &&
             strstr(g_stderr_text, "migrate: success, database at user_version=3\n");
    drop();

    return ok ? 0 : 1;
}

static int test_force_skips_the_fingerprint_check(void)
{
    fresh();
    g_verify_result = 1;
    int exit_code = migrate(0, 1);

    int ok =
        exit_code == 0 && g_stdout_text[0] == '\0' &&
        strcmp(g_calls, "preflight metrics.db\n"
                        "snapshot metrics.db\n"
                        "to metrics.db.backup-pre-migrate-v0\n"
                        "step 1 metrics.db\n"
                        "step 2 metrics.db\n"
                        "step 3 metrics.db\n"
                        "compact metrics.db\n") == 0 &&
        strstr(g_stderr_text, "migrate: --force given, skipping the schema fingerprint check\n");
    drop();

    return ok ? 0 : 1;
}

static int test_dry_run_accepts_force_or_no_backup(void)
{
    fresh();
    g_verify_result = 1; /* only --force gets past it */
    char *forced[] = {"minimoni-migrate", "--dry-run", "--force", g_db, NULL};

    capture();
    int forced_exit_code = migrate_main(4, forced);
    captured();

    int force_taken = forced_exit_code == 0 && access(g_db, F_OK) == 0 &&
                      strcmp(g_stdout_text, "status: migration-pending\n") == 0 &&
                      strcmp(g_calls, "preflight metrics.db\n"
                                      "snapshot metrics.db\n"
                                      "to metrics.db.dry-run-7\n"
                                      "step 1 metrics.db.dry-run-7\n"
                                      "step 2 metrics.db.dry-run-7\n"
                                      "step 3 metrics.db.dry-run-7\n") == 0;
    drop();

    fresh();
    char *without_backup[] = {"minimoni-migrate", "--dry-run", "--no-backup", g_db, NULL};

    capture();
    int unbacked_exit_code = migrate_main(4, without_backup);
    captured();

    int no_backup_taken = unbacked_exit_code == 0 && access(g_db, F_OK) == 0 &&
                          strcmp(g_stdout_text, "status: migration-pending\n") == 0 &&
                          strcmp(g_calls, "preflight metrics.db\n"
                                          "verify metrics.db\n"
                                          "snapshot metrics.db\n"
                                          "to metrics.db.dry-run-7\n"
                                          "step 1 metrics.db.dry-run-7\n"
                                          "step 2 metrics.db.dry-run-7\n"
                                          "step 3 metrics.db.dry-run-7\n") == 0;
    drop();

    return force_taken && no_backup_taken ? 0 : 1;
}

/* --- Runner --- */

static const struct test ALL_TESTS[] = {
    /* resolve_minimoni_exec */
    T(runs_the_minimoni_given_with_use),
    T(started_by_name_runs_the_one_on_path),
    T(started_by_path_runs_the_one_beside_it),
    T(follows_a_symlink_beside_it),
    T(skips_what_is_not_an_executable_file),
    T(skips_one_this_user_cannot_run),
    T(skips_a_path_that_does_not_fit),
    /* do_migrate */
    T(migrates_when_the_fingerprint_check_passes),
    T(refuses_when_the_fingerprint_check_fails),
    T(migrates_from_a_version_without_a_check),
    T(force_skips_the_fingerprint_check),
    T(dry_run_accepts_force_or_no_backup),
};

int main(void) { return run_tests(ALL_TESTS, sizeof(ALL_TESTS) / sizeof(ALL_TESTS[0])); }
