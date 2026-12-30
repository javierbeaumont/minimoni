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

#ifndef MINIMONI_MIGRATE_MIGRATIONS_H
#define MINIMONI_MIGRATE_MIGRATIONS_H

#include <stddef.h>

/* One migration step in the user_version chain.
 *
 * `script` is SQL for `minimoni db exec`. It MUST start with `BEGIN` and end with `COMMIT`, so an
 * error before the `COMMIT` rolls the whole step back to the previous user_version. The last
 * statement before `COMMIT` sets `PRAGMA user_version` to `to_version`.
 *
 * `verify_source` (may be NULL) checks the database before any write when the run starts at this
 * step, unless --force is given. It compares the structure of the database (tables, columns with
 * their type and NOT NULL, indexes) with the canonical one of `from_version`, whatever the column
 * order and the whitespace of `CREATE TABLE`. It returns 0 when they match. When they do not, or
 * the structure cannot be read, it returns nonzero with the reason written to stderr. */
typedef struct migration {
    int from_version;
    int to_version;
    int (*verify_source)(const char *minimoni_exec, const char *db_path);
    const char *script;
} migration_t;

extern const migration_t MIGRATIONS[];
extern const size_t      NUM_MIGRATIONS;

/* Latest version known to this build of minimoni-migrate.
 * Derived from MIGRATIONS[NUM_MIGRATIONS-1].to_version. */
int migrations_latest_version(void);

/* Lookup a migration by its source version. Returns NULL if no migration
 * starts from `from`. */
const migration_t *migrations_find(int from);

#endif /* MINIMONI_MIGRATE_MIGRATIONS_H */
