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

#define _POSIX_C_SOURCE 200809L

#include "consolidate.h"
#include "exec.h"
#include "migrations.h"
#include "preflight.h"
#include "snapshot.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void usage(const char *program)
{
    fprintf(stderr,
            "Usage:\n"
            "  %s [--dry-run] [--no-backup | --force] [--use PATH] <db_path>\n"
            "  %s --version\n"
            "  %s --help\n"
            "\n"
            "Options:\n"
            "  --dry-run     Rehearse the migration on a throwaway copy of the\n"
            "                database; never touch the original. Prints a\n"
            "                'status:' line to stdout (up-to-date, absent,\n"
            "                migration-pending, or blocked) and exits 0 when it\n"
            "                is safe to migrate or there is nothing to do, 1\n"
            "                otherwise.\n"
            "  --force       Skip the schema fingerprint check, for a schema you\n"
            "                have reviewed and know is safe to migrate. A backup\n"
            "                is mandatory, so this cannot be combined with\n"
            "                --no-backup.\n"
            "  --no-backup   Skip the backup made before migrating. A dry run never\n"
            "                makes one.\n"
            "  --use PATH    The minimoni to run: a path, or a name to look for on\n"
            "                $PATH. Default: if you start this binary by a path,\n"
            "                the one in the path's directory, if any; else, the\n"
            "                one on $PATH.\n"
            "\n"
            "Exit status, without --dry-run:\n"
            "  0  migrated, or nothing to do (up to date, or no database)\n"
            "  1  refused before any change: bad arguments, a failed check,\n"
            "     or a schema this build does not know\n"
            "  2  a migration step failed and was rolled back, or the closing\n"
            "     compaction failed after the migration was saved\n"
            "  3  the backup could not be made; nothing changed\n",
            program, program, program);
}

/* The minimoni to run: `use_path` (--use); else, when argv0 is a path, the executable in its
 * directory, if any, whose path fits in `colocated`; else "minimoni", which execvp looks for on
 * $PATH. */
static const char *resolve_minimoni_exec(const char *argv0, const char *use_path,
                                         char colocated[MAX_PATH_LEN + 1])
{
    if (use_path)
        return use_path;

    const char *slash = strrchr(argv0, '/');

    /* A bare name does not say where the program is. */
    if (!slash)
        return "minimoni";

    int dir_len = (int)(slash - argv0);

    if (snprintf(colocated, MAX_PATH_LEN + 1, "%.*s/minimoni", dir_len, argv0) > MAX_PATH_LEN)
        return "minimoni";

    struct stat info;
    if (stat(colocated, &info) == 0 && S_ISREG(info.st_mode) && access(colocated, X_OK) == 0)
        return colocated;

    return "minimoni";
}

/* Remove a dry run's copy and its -wal and -shm. */
static void remove_db_with_sidecars(const char *path)
{
    char sidecar[COPY_PATH_SIZE + sizeof("-wal")];

    unlink(path);
    snprintf(sidecar, sizeof(sidecar), "%s-wal", path);
    unlink(sidecar);
    snprintf(sidecar, sizeof(sidecar), "%s-shm", path);
    unlink(sidecar);
}

/* Run the migration chain and return the exit code. A dry run rehearses the steps on a throwaway
 * copy beside db_path: on its filesystem, unless db_path is a symlink to another. */
static int do_migrate(const char *minimoni_exec, const char *db_path, int do_backup, int dry_run,
                      int force)
{
    /* minimoni creates a missing database at the latest version. */
    struct stat info;
    if (stat(db_path, &info) != 0 && errno == ENOENT) {
        fprintf(stderr, "migrate: %s does not exist; nothing to migrate\n", db_path);
        if (dry_run)
            printf("status: absent\n");

        return 0;
    }

    int current = -1;

    if (migrate_preflight(minimoni_exec, db_path, &current) != 0) {
        if (dry_run)
            printf("status: blocked\n");

        return 1; /* preflight already printed the reason */
    }

    int latest = migrations_latest_version();
    fprintf(stderr, "migrate: database at user_version=%d, latest=%d\n", current, latest);

    if (current == latest) {
        fprintf(stderr, "migrate: already at the latest version, nothing to do\n");
        if (dry_run)
            printf("status: up-to-date\n");

        return 0;
    }

    if (current > latest) {
        fprintf(
            stderr,
            "migrate: database is at user_version=%d, but this build only knows up to %d; refusing\n",
            current, latest);
        if (dry_run)
            printf("status: blocked\n");

        return 1;
    }

    /* Only the first step's source schema is checked: each later step starts from what the previous
     * one produced. The check comes before anything is copied or written. */
    if (force) {
        fprintf(stderr, "migrate: --force given, skipping the schema fingerprint check\n");
    } else {
        const struct migration *first = migrations_find(current);

        if (first && first->verify_source && first->verify_source(minimoni_exec, db_path) != 0) {
            if (dry_run)
                printf("status: blocked\n");

            return 1; /* verify_source already printed the reason */
        }
    }

    const char *target = db_path;
    char        dry_path[COPY_PATH_SIZE];

    if (dry_run) {
        snprintf(dry_path, sizeof(dry_path), "%s.dry-run-%d", db_path, (int)getpid());
        remove_db_with_sidecars(dry_path); /* clear any stale leftover */
        fprintf(stderr, "migrate: dry-run, rehearsing on copy %s\n", dry_path);

        if (migrate_snapshot(minimoni_exec, db_path, dry_path) != 0) {
            fprintf(stderr, "migrate: dry-run copy failed\n");
            printf("status: blocked\n");

            return 1;
        }

        target = dry_path;
    } else if (do_backup) {
        char backup_path[COPY_PATH_SIZE];
        snprintf(backup_path, sizeof(backup_path), "%s.backup-pre-migrate-v%d", db_path, current);
        fprintf(stderr, "migrate: snapshotting to %s\n", backup_path);

        if (migrate_snapshot(minimoni_exec, db_path, backup_path) != 0)
            return 3;
    } else {
        fprintf(stderr, "migrate: --no-backup specified, skipping snapshot\n");
    }

    int exit_code = 0;

    while (current < latest) {
        const struct migration *migration = migrations_find(current);

        if (!migration) {
            fprintf(
                stderr,
                "migrate: no migration registered for user_version=%d; this build cannot continue\n",
                current);

            exit_code = 2;
            break;
        }

        fprintf(stderr, "migrate: %sapplying v%d -> v%d\n", dry_run ? "dry-run, " : "",
                migration->from_version, migration->to_version);

        char stdout_text[256];
        char stderr_text[1024];
        int  result = migrate_exec(minimoni_exec, target, migration->script, NULL, stdout_text,
                                   sizeof(stdout_text), stderr_text, sizeof(stderr_text));

        if (result != 0) {
            fprintf(stderr, "migrate: v%d -> v%d failed (db exec rc=%d)\n", migration->from_version,
                    migration->to_version, result);
            if (stderr_text[0])
                fputs(stderr_text, stderr);

            if (!dry_run && do_backup) {
                fprintf(
                    stderr,
                    "migrate: transaction was rolled back. The snapshot at %s.backup-pre-migrate-v%d is intact if you need to restore manually.\n",
                    db_path, migration->from_version);
            }

            exit_code = 2;
            break;
        }

        current = migration->to_version;
    }

    if (dry_run) {
        remove_db_with_sidecars(dry_path);

        if (exit_code == 0) {
            fprintf(stderr, "migrate: dry-run OK, no changes written to %s\n", db_path);
            printf("status: migration-pending\n");

            return 0;
        }

        fprintf(stderr, "migrate: dry-run found the migration would fail\n");
        printf("status: blocked\n");

        return 1;
    }

    if (exit_code != 0)
        return exit_code;

    /* A v0.1 database holds only raw rows: minimoni's first consolidation would delete the old ones
     * and leave the freed pages in the file. */
    int compact_result = migrate_consolidate_and_vacuum(minimoni_exec, db_path);

    if (compact_result != 0)
        return compact_result;

    fprintf(stderr, "migrate: success, database at user_version=%d\n", current);

    return 0;
}

int main(int argc, char **argv)
{
    /* Ignored SIGCHLD survives exec: the kernel would reap each `minimoni db exec` before it could
     * be waited for. */
    signal(SIGCHLD, SIG_DFL);

    int         do_backup = 1;
    int         dry_run = 0;
    int         force = 0;
    const char *db_path = NULL;
    const char *use_path = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 0;
        }

        if (strcmp(argv[i], "--version") == 0) {
            printf("minimoni-migrate %s\n", MINIMONI_VERSION);
            return 0;
        }

        if (strcmp(argv[i], "--no-backup") == 0) {
            do_backup = 0;
            continue;
        }

        if (strcmp(argv[i], "--dry-run") == 0) {
            dry_run = 1;
            continue;
        }

        if (strcmp(argv[i], "--force") == 0) {
            force = 1;
            continue;
        }

        if (strcmp(argv[i], "--use") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "migrate: --use requires PATH\n");
                return 1;
            }

            use_path = argv[++i];
            continue;
        }

        if (argv[i][0] == '-') {
            fprintf(stderr, "migrate: unknown flag '%s'\n", argv[i]);
            usage(argv[0]);

            return 1;
        }

        if (db_path) {
            fprintf(stderr, "migrate: unexpected argument '%s'\n", argv[i]);
            usage(argv[0]);

            return 1;
        }

        db_path = argv[i];
    }

    if (!db_path) {
        fprintf(stderr, "migrate: <db_path> required\n");
        usage(argv[0]);

        return 1;
    }

    if (force && !do_backup) {
        fprintf(
            stderr,
            "migrate: --force cannot be combined with --no-backup (a backup is mandatory when forcing past the fingerprint)\n");
        return 1;
    }

    if (strlen(db_path) > MAX_PATH_LEN || (use_path && strlen(use_path) > MAX_PATH_LEN)) {
        fprintf(stderr, "migrate: <db_path> or --use PATH is longer than %d bytes\n", MAX_PATH_LEN);
        return 1;
    }

    char        colocated[MAX_PATH_LEN + 1];
    const char *minimoni_exec = resolve_minimoni_exec(argv[0], use_path, colocated);

    return do_migrate(minimoni_exec, db_path, do_backup, dry_run, force);
}
