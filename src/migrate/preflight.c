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

/* 0 when `minimoni db exec` ran the query, with its output in `stdout_text`; 1, with the reason
 * reported, otherwise. */
static int read_scalar(const char *minimoni_exec, const char *db_path, const char *sql,
                       char *stdout_text, size_t stdout_size, const char *action)
{
    if (migrate_exec(minimoni_exec, db_path, sql, NULL, stdout_text, stdout_size, action) != 0)
        return 1;

    chomp(stdout_text);

    return 0;
}

int migrate_preflight(const char *minimoni_exec, const char *db_path, int *out_version)
{
    char stdout_text[256];

    /* One problem is enough to refuse; the default lists up to 100, too many for stdout_text. */
    if (read_scalar(minimoni_exec, db_path, "PRAGMA integrity_check(1)", stdout_text,
                    sizeof(stdout_text), "check the database for damage") != 0)
        return 1;

    if (strcmp(stdout_text, "ok") != 0) {
        /* The problem can come after a line "*** in database main ***". */
        const char *newline = stdout_text[0] == '*' ? strchr(stdout_text, '\n') : NULL;
        const char *problem = newline ? newline + 1 : stdout_text;

        fprintf(stderr, "migrate: cannot migrate a damaged database; minimoni reports '%s'\n",
                problem);

        return 1;
    }

    /* 0 is refused too: minimoni has stamped its id on every database since v0.1. */
    if (read_scalar(minimoni_exec, db_path, "PRAGMA application_id", stdout_text,
                    sizeof(stdout_text), "read the application_id of the database") != 0)
        return 1;

    long application_id = strtol(stdout_text, NULL, 10);

    if (application_id != MONI_APPLICATION_ID) {
        fprintf(stderr, "migrate: application_id=%ld is not minimoni (expected %ld); refusing\n",
                application_id, MONI_APPLICATION_ID);
        return 1;
    }

    if (read_scalar(minimoni_exec, db_path,
                    "SELECT COUNT(*) FROM pragma_table_info('metrics') WHERE name='timestamp'",
                    stdout_text, sizeof(stdout_text),
                    "look for the table 'metrics' in the database") != 0)
        return 1;

    if (strtol(stdout_text, NULL, 10) != 1) {
        fprintf(
            stderr,
            "migrate: table 'metrics' or column 'timestamp' missing; this does not look like a minimoni database\n");
        return 1;
    }

    if (read_scalar(minimoni_exec, db_path, "PRAGMA user_version", stdout_text, sizeof(stdout_text),
                    "read the version of the database") != 0)
        return 1;

    *out_version = (int)strtol(stdout_text, NULL, 10);

    return 0;
}
