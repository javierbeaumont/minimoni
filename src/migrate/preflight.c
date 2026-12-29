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

#include "preflight.h"
#include "exec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MONI_APPLICATION_ID 1836019305L /* 0x6D6F6E69 */

/* Trim a trailing newline (only one, since these are single-row outputs). */
static void chomp(char *s)
{
    size_t n = strlen(s);
    if (n > 0 && s[n - 1] == '\n')
        s[n - 1] = '\0';
}

/* Run a single read-only query via `minimoni db exec` and copy the result
 * into `out`. Returns the exit code from migrate_exec (0 on SQL success).
 * On non-zero, the corresponding stderr is forwarded to our stderr so the
 * user sees the SQLite error verbatim. */
static int read_scalar(const char *minimoni_exec, const char *db_path, const char *sql, char *out,
                       size_t out_size)
{
    char err[512];
    int  rc = migrate_exec(minimoni_exec, db_path, sql, NULL, out, out_size, err, sizeof(err));
    if (rc == 0) {
        chomp(out);
        return 0;
    }
    if (rc < 0) {
        fprintf(stderr, "migrate: failed to invoke '%s': ", minimoni_exec);
        if (rc == -1)
            fprintf(stderr, "fork failed\n");
        else if (rc == -2)
            fprintf(stderr, "exec failed (binary not found or not executable)\n");
        else
            fprintf(stderr, "child terminated abnormally\n");
        return rc;
    }
    /* rc > 0: minimoni db exec exit code 1 (SQL error) or 2 (open error) */
    if (err[0])
        fputs(err, stderr);
    return rc;
}

int migrate_preflight(const char *minimoni_exec, const char *db_path, int *out_version)
{
    char stdout_text[256];

    /* One problem is enough to refuse; the default lists up to 100, too many for stdout_text. */
    if (read_scalar(minimoni_exec, db_path, "PRAGMA integrity_check(1)", stdout_text,
                    sizeof(stdout_text)) != 0)
        return 1;

    if (strcmp(stdout_text, "ok") != 0) {
        fprintf(
            stderr,
            "migrate: PRAGMA integrity_check failed (first problem: '%s'); refusing to migrate a damaged database\n",
            stdout_text);
        return 1;
    }

    /* 0 is refused too: minimoni has stamped its id on every database since v0.1. */
    if (read_scalar(minimoni_exec, db_path, "PRAGMA application_id", stdout_text,
                    sizeof(stdout_text)) != 0)
        return 1;

    long application_id = strtol(stdout_text, NULL, 10);

    if (application_id != MONI_APPLICATION_ID) {
        fprintf(stderr, "migrate: application_id=%ld is not minimoni (expected %ld); refusing\n",
                application_id, MONI_APPLICATION_ID);
        return 1;
    }

    if (read_scalar(minimoni_exec, db_path,
                    "SELECT COUNT(*) FROM pragma_table_info('metrics') WHERE name='timestamp'",
                    stdout_text, sizeof(stdout_text)) != 0)
        return 1;

    if (strtol(stdout_text, NULL, 10) != 1) {
        fprintf(
            stderr,
            "migrate: table 'metrics' or column 'timestamp' missing; this does not look like a minimoni database\n");
        return 1;
    }

    if (read_scalar(minimoni_exec, db_path, "PRAGMA user_version", stdout_text,
                    sizeof(stdout_text)) != 0)
        return 1;

    *out_version = (int)strtol(stdout_text, NULL, 10);

    return 0;
}
