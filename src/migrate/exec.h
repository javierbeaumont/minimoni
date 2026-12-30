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

#ifndef MINIMONI_MIGRATE_EXEC_H
#define MINIMONI_MIGRATE_EXEC_H

#include <stddef.h>

/* The longest <db_path> and --use PATH, in bytes: what minimoni takes for collect.db. */
#define MAX_PATH_LEN 255

/* Invoke `<minimoni_exec> db exec <db_path> <sql> [value]` as a child process. SQL is passed as a
 * single argv element (no shell), so no quoting is needed. `value`, when not NULL, is what the
 * SQL's ?1 takes.
 *
 * The child's stdout is captured, NUL-terminated and silently cut to fit its buffer. With
 * stdout_text NULL and stdout_size 0, it is dropped.
 *
 * Returns the child's exit status (0/1/2 per `minimoni db exec`) or one of the values below. Unless
 * it is 0, one line on stderr has said why; for an exit status or -3, the line names `action`, such
 * as "read the schema of the database".
 *   -1 pipe, fcntl or fork failed
 *   -2 exec failed (binary not found, not executable, etc.)
 *   -3 the child was killed by a signal
 *   -4 reading the child's output or waitpid failed
 * After -3 or -4 the SQL may have run. */
int migrate_exec(const char *minimoni_exec, const char *db_path, const char *sql, const char *value,
                 char *stdout_text, size_t stdout_size, const char *action);

#endif /* MINIMONI_MIGRATE_EXEC_H */
