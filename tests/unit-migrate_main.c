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

static char g_calls[512]; /* every call given a database, in order, each path without g_dir */
static int  g_compact_result;
static char g_dir[64];
static char g_failing_step[8]; /* the script that ends with g_step_result */
static int  g_missing_version; /* the version whose step is missing; -1 for none */
static int  g_preflight_result;
static int  g_removals_to_failure; /* which removal fails, 1 being the next; 0 for none */
static int  g_snapshot_result;
static int  g_step_result;
static int  g_verify_result;
static int  g_version; /* the user_version preflight reports */

static void record(const char *minimoni_exec, const char *call, const char *path)
{
    if (strcmp(minimoni_exec, "minimoni") != 0)
        call = "another program";

    size_t      len = strlen(g_calls);
    size_t      dir_len = strlen(g_dir);
    const char *name = path;
    if (strncmp(path, g_dir, dir_len) == 0)
        name += dir_len + strspn(path + dir_len, "/");

    snprintf(g_calls + len, sizeof(g_calls) - len, "%s %s\n", call, name);
}

static int verify_source(const char *minimoni_exec, const char *db_path)
{
    record(minimoni_exec, "verify", db_path);

    if (g_verify_result != 0)
        fprintf(stderr, "cannot verify\n");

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

    if (g_compact_result != 0)
        fprintf(stderr, "cannot compact\n");

    return g_compact_result;
}

int migrate_exec(const char *minimoni_exec, const char *db_path, const char *sql, const char *value,
                 char *stdout_text, size_t stdout_size, const char *action)
{
    (void)value;
    record(minimoni_exec, sql, db_path);
    int fails = strcmp(sql, g_failing_step) == 0;

    if (stdout_size > 0)
        stdout_text[0] = '\0';

    if (fails)
        fprintf(stderr, "cannot %s\n", action);

    return fails ? g_step_result : 0;
}

int migrate_preflight(const char *minimoni_exec, const char *db_path, int *out_version)
{
    record(minimoni_exec, "preflight", db_path);

    if (g_preflight_result == 0)
        *out_version = g_version;

    return g_preflight_result;
}

int migrate_remove_copy(const char *path)
{
    record("minimoni", "remove", path);

    if (--g_removals_to_failure != 0)
        return 0;

    fprintf(stderr, "cannot remove\n");

    return -1;
}

int migrate_snapshot(const char *minimoni_exec, const char *src_path, const char *dst_path)
{
    record(minimoni_exec, "snapshot", src_path);
    record(minimoni_exec, "to", dst_path);

    if (g_snapshot_result != 0)
        fprintf(stderr, "cannot copy\n");

    return g_snapshot_result;
}

const struct migration *migrations_find(int from)
{
    for (size_t i = 0; i < sizeof(STEPS) / sizeof(STEPS[0]); i++) {
        if (STEPS[i].from_version == from && from != g_missing_version)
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
    g_compact_result = 0;
    g_failing_step[0] = '\0';
    g_missing_version = -1;
    g_preflight_result = 0;
    g_removals_to_failure = 0;
    g_snapshot_result = 0;
    g_step_result = 0;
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

static int ends_with(const char *text, const char *end)
{
    size_t text_len = strlen(text);
    size_t end_len = strlen(end);

    return text_len >= end_len && strcmp(text + text_len - end_len, end) == 0;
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
    char colocated[MAX_PATH_LEN + 1];
    snprintf(argv0, sizeof(argv0), "%s/minimoni-migrate", g_dir);

    return strcmp(resolve_minimoni_exec(argv0, NULL, colocated), want) == 0;
}

/* As started_by_path_gives, for a program started as `argv0` from the test's directory. */
static int started_there_gives(const char *argv0, const char *want)
{
    int previous_dir = open(".", O_RDONLY | O_DIRECTORY);

    if (previous_dir < 0 || chdir(g_dir) != 0)
        fail(g_dir);

    char colocated[MAX_PATH_LEN + 1];
    int  ok = strcmp(resolve_minimoni_exec(argv0, NULL, colocated), want) == 0;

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
    char colocated[MAX_PATH_LEN + 1];
    snprintf(argv0, sizeof(argv0), "%s/minimoni-migrate", g_dir);

    const char *by_path = resolve_minimoni_exec(argv0, "./other", colocated);
    const char *by_name = resolve_minimoni_exec("minimoni-migrate", "./other", colocated);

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

/* Writes to `path` the path of `name` in the test's directory, padded with slashes to `len`
 * bytes. */
static void pad_path(char *path, size_t len, const char *name)
{
    size_t dir_len = strlen(g_dir);
    size_t name_at = len - strlen(name);
    memcpy(path, g_dir, dir_len);
    memset(path + dir_len, '/', name_at - dir_len);
    snprintf(path + name_at, strlen(name) + 1, "%s", name);
}

/* Cut to fit, the longer path would lead to the program `minimon`. */
static int test_skips_a_path_that_does_not_fit(void)
{
    fresh();
    create_file("minimoni", 0700);
    create_file("minimon", 0700);

    char argv0[MAX_PATH_LEN + sizeof("-migrate") + 1];
    char colocated[MAX_PATH_LEN + 1];
    char want[MAX_PATH_LEN + 1];
    pad_path(want, MAX_PATH_LEN, "minimoni");
    pad_path(argv0, MAX_PATH_LEN + strlen("-migrate"), "minimoni-migrate");

    int ok = strcmp(resolve_minimoni_exec(argv0, NULL, colocated), want) == 0;

    pad_path(argv0, MAX_PATH_LEN + strlen("-migrate") + 1, "minimoni-migrate");
    ok = ok && strcmp(resolve_minimoni_exec(argv0, NULL, colocated), "minimoni") == 0;
    drop();

    return ok ? 0 : 1;
}

/* --- Tests: do_migrate --- */

static int test_finds_no_database(void)
{
    int ok = 1;

    for (int dry_run = 0; dry_run <= 1; dry_run++) {
        fresh();

        if (remove(g_db) != 0)
            fail(g_db);

        int exit_code = migrate(dry_run, 0);

        ok = ok && exit_code == 0 && g_calls[0] == '\0' &&
             strcmp(g_stdout_text, dry_run ? "status: absent\n" : "") == 0 &&
             ends_with(g_stderr_text, "/metrics.db does not exist; nothing to migrate\n");
        drop();
    }

    return ok ? 0 : 1;
}

/* With or without a backup, --dry-run and --force, do_migrate stops after preflight and returns
 * `want_exit_code`. Its stderr ends with `reason`, and only a dry run prints `status`. */
static int stops_after_preflight(int preflight_result, int version, int want_exit_code,
                                 const char *status, const char *reason)
{
    int ok = 1;

    for (int do_backup = 0; do_backup <= 1; do_backup++) {
        for (int dry_run = 0; dry_run <= 1; dry_run++) {
            for (int force = 0; force <= 1; force++) {
                fresh();
                g_preflight_result = preflight_result;
                g_version = version;
                capture();
                int exit_code = do_migrate("minimoni", g_db, do_backup, dry_run, force);
                captured();

                ok = ok && exit_code == want_exit_code && ends_with(g_stderr_text, reason) &&
                     strcmp(g_stdout_text, dry_run ? status : "") == 0 &&
                     strcmp(g_calls, "preflight metrics.db\n") == 0;
                drop();
            }
        }
    }

    return ok;
}

static int test_finds_an_up_to_date_database(void)
{
    int ok = stops_after_preflight(0, 3, 0, "status: up-to-date\n",
                                   "migrate: already at the latest version, nothing to do\n");

    return ok ? 0 : 1;
}

/* do_migrate leaves the reason to preflight. */
static int test_refuses_what_preflight_refuses(void)
{
    int ok = stops_after_preflight(1, 0, 1, "status: blocked\n",
                                   "migrate: running minimoni from $PATH\n");

    return ok ? 0 : 1;
}

static int test_refuses_a_version_newer_than_the_latest(void)
{
    int ok = stops_after_preflight(
        0, 4, 1, "status: blocked\n",
        "migrate: database is at user_version=4, but this build only knows up to 3; refusing\n");

    return ok ? 0 : 1;
}

static int test_refuses_a_version_no_migration_starts_from(void)
{
    int ok = stops_after_preflight(0, -1, 1, "status: blocked\n",
                                   "migrate: no migration starts from user_version=-1; refusing\n");

    return ok ? 0 : 1;
}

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
                  strcmp(g_calls, "preflight metrics.db\nverify metrics.db\n") == 0 &&
                  ends_with(g_stderr_text, "latest=3\ncannot verify\n");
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

/* On an up-to-date database, do_migrate given `minimoni_exec` prints `line`. */
static int says_it_runs(const char *minimoni_exec, const char *line)
{
    fresh();
    g_version = 3;
    capture();
    int exit_code = do_migrate(minimoni_exec, g_db, 1, 0, 0);
    captured();

    int ok = exit_code == 0 && strstr(g_stderr_text, line);
    drop();

    return ok;
}

static int test_says_which_minimoni_runs(void)
{
    int ok = says_it_runs("minimoni", "migrate: running minimoni from $PATH\n") &&
             says_it_runs("./minimoni", "migrate: running ./minimoni\n");

    return ok ? 0 : 1;
}

static int test_names_the_copies_of_the_longest_path(void)
{
    static const char *const CALLS[2] = {
        "preflight metrics.db\nverify metrics.db\nsnapshot metrics.db\n"
        "to metrics.db.backup-pre-migrate-v0\n",
        "preflight metrics.db\nverify metrics.db\nremove metrics.db.dry-run\n"
        "snapshot metrics.db\nto metrics.db.dry-run\n"};
    int ok = 1;

    for (int dry_run = 0; dry_run <= 1; dry_run++) {
        fresh();
        char db_path[MAX_PATH_LEN + 1];
        pad_path(db_path, MAX_PATH_LEN, "metrics.db");
        g_snapshot_result = 1;

        capture();
        do_migrate("minimoni", db_path, 1, dry_run, 0);
        captured();

        ok = ok && access(db_path, F_OK) == 0 && strcmp(g_calls, CALLS[dry_run]) == 0;
        drop();
    }

    return ok ? 0 : 1;
}

static int test_runs_no_step_when_the_copy_fails(void)
{
    fresh();
    g_snapshot_result = 1;
    int migration_exit_code = migrate(0, 0);

    int refused = migration_exit_code == 3 && g_stdout_text[0] == '\0' &&
                  strcmp(g_calls, "preflight metrics.db\n"
                                  "verify metrics.db\n"
                                  "snapshot metrics.db\n"
                                  "to metrics.db.backup-pre-migrate-v0\n") == 0 &&
                  ends_with(g_stderr_text, ".backup-pre-migrate-v0\ncannot copy\n");
    drop();

    fresh();
    g_snapshot_result = 1;
    int dry_run_exit_code = migrate(1, 0);

    int blocked = dry_run_exit_code == 1 && strcmp(g_stdout_text, "status: blocked\n") == 0 &&
                  strcmp(g_calls, "preflight metrics.db\n"
                                  "verify metrics.db\n"
                                  "remove metrics.db.dry-run\n"
                                  "snapshot metrics.db\n"
                                  "to metrics.db.dry-run\n") == 0 &&
                  ends_with(g_stderr_text, ".dry-run\ncannot copy\n");
    drop();

    return refused && blocked ? 0 : 1;
}

static int test_makes_no_copy_when_an_old_one_stays(void)
{
    fresh();
    g_removals_to_failure = 1;
    int exit_code = migrate(1, 0);

    int ok = exit_code == 1 && strcmp(g_stdout_text, "status: blocked\n") == 0 &&
             strcmp(g_calls, "preflight metrics.db\n"
                             "verify metrics.db\n"
                             "remove metrics.db.dry-run\n") == 0 &&
             ends_with(g_stderr_text, ".dry-run\ncannot remove\n");
    drop();

    return ok ? 0 : 1;
}

/* The rehearsal passed, and migrate_remove_copy reports why the copy stays. */
static int test_dry_run_passes_when_its_copy_stays(void)
{
    fresh();
    g_removals_to_failure = 2;
    int exit_code = migrate(1, 0);

    int ok = exit_code == 0 && strcmp(g_stdout_text, "status: migration-pending\n") == 0 &&
             strstr(g_calls, "step 3 metrics.db.dry-run\nremove metrics.db.dry-run\n") &&
             strstr(g_stderr_text, "migrate: dry-run OK, no data changed in ");
    drop();

    return ok ? 0 : 1;
}

/* When `step` ends with `result`, do_migrate from `version` exits 2 and runs nothing after it. Its
 * stderr ends with `report` and the snapshot's path. */
static int stops_with(int version, const char *step, int result, const char *report)
{
    fresh();
    g_version = version;
    g_step_result = result;
    snprintf(g_failing_step, sizeof(g_failing_step), "%s", step);
    int exit_code = migrate(0, 0);

    char last_call[32];
    char end[512];
    snprintf(last_call, sizeof(last_call), "%s metrics.db\n", step);
    snprintf(end, sizeof(end),
             "%s"
             "migrate: the database as this run found it is at %s.backup-pre-migrate-v%d\n",
             report, g_db, version);
    int ok = exit_code == 2 && ends_with(g_calls, last_call) && ends_with(g_stderr_text, end);
    drop();

    return ok;
}

/* An SQL error, a database that does not open and a minimoni that did not run. */
static int test_says_a_failed_step_was_not_applied(void)
{
    const int results[] = {1, 2, -1, -2};
    int       ok = 1;

    for (size_t i = 0; i < sizeof(results) / sizeof(results[0]); i++)
        ok = ok && stops_with(0, "step 1", results[i],
                              "cannot upgrade the database from v0 to v1\n"
                              "migrate: v0 -> v1 was not applied\n");

    return ok ? 0 : 1;
}

/* A minimoni killed, one whose result was lost, and an exit code db exec never returns. */
static int test_says_a_step_may_have_been_applied(void)
{
    const int results[] = {-3, -4, 137};
    int       ok = 1;

    for (size_t i = 0; i < sizeof(results) / sizeof(results[0]); i++)
        ok = ok && stops_with(0, "step 1", results[i],
                              "cannot upgrade the database from v0 to v1\n"
                              "migrate: v0 -> v1 may have been applied\n");

    return ok ? 0 : 1;
}

static int test_says_which_steps_were_applied(void)
{
    int ok = stops_with(0, "step 3", 1,
                        "cannot upgrade the database from v2 to v3\n"
                        "migrate: v0 -> v2 was applied\n"
                        "migrate: v2 -> v3 was not applied\n") &&
             stops_with(1, "step 2", 1,
                        "cannot upgrade the database from v1 to v2\n"
                        "migrate: v1 -> v2 was not applied\n") &&
             stops_with(1, "step 3", 1,
                        "cannot upgrade the database from v2 to v3\n"
                        "migrate: v1 -> v2 was applied\n"
                        "migrate: v2 -> v3 was not applied\n");

    return ok ? 0 : 1;
}

static int test_says_what_was_applied_before_a_missing_step(void)
{
    fresh();
    g_missing_version = 1;
    int exit_code = migrate(0, 0);

    int ok =
        exit_code == 2 && ends_with(g_calls, "step 1 metrics.db\n") &&
        strstr(g_stderr_text,
               "migrate: no migration registered for user_version=1; this build cannot continue\n"
               "migrate: v0 -> v1 was applied\n"
               "migrate: the database as this run found it is at ");
    drop();

    return ok ? 0 : 1;
}

static int test_no_backup_skips_the_snapshot(void)
{
    fresh();
    g_step_result = 1;
    snprintf(g_failing_step, sizeof(g_failing_step), "step 1");
    capture();
    int exit_code = do_migrate("minimoni", g_db, 0, 0, 0);
    captured();

    int ok = exit_code == 2 &&
             strcmp(g_calls, "preflight metrics.db\nverify metrics.db\nstep 1 metrics.db\n") == 0 &&
             ends_with(g_stderr_text, "migrate: v0 -> v1 was not applied\n");
    drop();

    return ok ? 0 : 1;
}

static int test_dry_run_is_blocked_when_a_step_fails(void)
{
    fresh();
    g_step_result = 1;
    snprintf(g_failing_step, sizeof(g_failing_step), "step 2");
    int exit_code = migrate(1, 0);

    int ok = exit_code == 1 && strcmp(g_stdout_text, "status: blocked\n") == 0 &&
             ends_with(g_calls, "step 2 metrics.db.dry-run\nremove metrics.db.dry-run\n") &&
             ends_with(g_stderr_text, "cannot upgrade the database from v1 to v2\n");
    drop();

    return ok ? 0 : 1;
}

/* A failed compaction may return any nonzero value. */
static int test_exits_2_when_the_closing_compaction_fails(void)
{
    fresh();
    g_compact_result = 1;
    g_version = 1;
    int exit_code = migrate(0, 0);

    int ok = exit_code == 2 && strstr(g_calls, "step 3 metrics.db\ncompact metrics.db\n") &&
             ends_with(g_stderr_text, "applying v2 -> v3\n"
                                      "cannot compact\n"
                                      "migrate: v1 -> v3 was applied\n");
    drop();

    return ok ? 0 : 1;
}

/* --- Tests: main --- */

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
                                      "remove metrics.db.dry-run\n"
                                      "snapshot metrics.db\n"
                                      "to metrics.db.dry-run\n"
                                      "step 1 metrics.db.dry-run\n"
                                      "step 2 metrics.db.dry-run\n"
                                      "step 3 metrics.db.dry-run\n"
                                      "remove metrics.db.dry-run\n") == 0;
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
                                          "remove metrics.db.dry-run\n"
                                          "snapshot metrics.db\n"
                                          "to metrics.db.dry-run\n"
                                          "step 1 metrics.db.dry-run\n"
                                          "step 2 metrics.db.dry-run\n"
                                          "step 3 metrics.db.dry-run\n"
                                          "remove metrics.db.dry-run\n") == 0;
    drop();

    return force_taken && no_backup_taken ? 0 : 1;
}

/* migrate_main exits 1 with `reason` in its error, and touches no database. */
static int refuses_the_arguments(int count, char **arguments, const char *reason)
{
    fresh();
    capture();
    int exit_code = migrate_main(count, arguments);
    captured();

    int ok = exit_code == 1 && g_stdout_text[0] == '\0' && g_calls[0] == '\0' &&
             strstr(g_stderr_text, reason);
    drop();

    return ok;
}

/* An empty path is what a script passes when its variable is unset. */
static int test_refuses_a_missing_or_empty_path(void)
{
    char *no_db_path[] = {"minimoni-migrate", NULL};
    char *empty_db_path[] = {"minimoni-migrate", "--dry-run", "", NULL};
    char *no_use[] = {"minimoni-migrate", "--use", NULL};
    char *empty_use[] = {"minimoni-migrate", "--use", "", "metrics.db", NULL};

    int ok = refuses_the_arguments(1, no_db_path, "migrate: <db_path> required\n") &&
             refuses_the_arguments(3, empty_db_path, "migrate: <db_path> required\n") &&
             refuses_the_arguments(2, no_use, "migrate: --use requires PATH\n") &&
             refuses_the_arguments(4, empty_use, "migrate: --use requires PATH\n");

    return ok ? 0 : 1;
}

static int test_refuses_a_path_longer_than_255_bytes(void)
{
    char longest[256];
    char too_long[257];
    snprintf(longest, sizeof(longest), "%0255d", 0);
    snprintf(too_long, sizeof(too_long), "%0256d", 0);
    char *accepted[] = {"minimoni-migrate", "--use", longest, longest, NULL};
    char *long_db_path[] = {"minimoni-migrate", "--dry-run", too_long, NULL};
    char *long_use[] = {"minimoni-migrate", "--use", too_long, "metrics.db", NULL};

    fresh();
    capture();
    int exit_code = migrate_main(4, accepted);
    captured();

    int ok = exit_code == 0 && strstr(g_stderr_text, "does not exist; nothing to migrate\n");
    drop();

    const char *reason = "migrate: <db_path> or --use PATH is longer than 255 bytes\n";
    ok = ok && refuses_the_arguments(3, long_db_path, reason) &&
         refuses_the_arguments(4, long_use, reason);

    return ok ? 0 : 1;
}

static int test_refuses_force_without_a_backup(void)
{
    char *arguments[] = {"minimoni-migrate", "--force", "--no-backup", "metrics.db", NULL};

    return refuses_the_arguments(4, arguments,
                                 "migrate: --force cannot be combined with --no-backup")
               ? 0
               : 1;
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
    T(finds_no_database),
    T(finds_an_up_to_date_database),
    T(refuses_what_preflight_refuses),
    T(refuses_a_version_newer_than_the_latest),
    T(refuses_a_version_no_migration_starts_from),
    T(migrates_when_the_fingerprint_check_passes),
    T(refuses_when_the_fingerprint_check_fails),
    T(migrates_from_a_version_without_a_check),
    T(force_skips_the_fingerprint_check),
    T(says_which_minimoni_runs),
    T(names_the_copies_of_the_longest_path),
    T(runs_no_step_when_the_copy_fails),
    T(makes_no_copy_when_an_old_one_stays),
    T(dry_run_passes_when_its_copy_stays),
    T(says_a_failed_step_was_not_applied),
    T(says_a_step_may_have_been_applied),
    T(says_which_steps_were_applied),
    T(says_what_was_applied_before_a_missing_step),
    T(no_backup_skips_the_snapshot),
    T(dry_run_is_blocked_when_a_step_fails),
    T(exits_2_when_the_closing_compaction_fails),
    /* main */
    T(dry_run_accepts_force_or_no_backup),
    T(refuses_a_missing_or_empty_path),
    T(refuses_a_path_longer_than_255_bytes),
    T(refuses_force_without_a_backup),
};

int main(void) { return run_tests(ALL_TESTS, sizeof(ALL_TESTS) / sizeof(ALL_TESTS[0])); }
