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

#ifndef MINIMONI_MIGRATE_PREFLIGHT_H
#define MINIMONI_MIGRATE_PREFLIGHT_H

/* Read-only checks that gate every migration:
 *   - PRAGMA integrity_check returns "ok"
 *   - PRAGMA application_id is the moni magic 0x6D6F6E69 (1836019305)
 *   - The `metrics` table exists with a `timestamp` column
 *
 * Returns 0 and writes user_version to *out_version for the caller to judge, or non-zero, with the
 * reason printed to stderr and *out_version left untouched. */
int migrate_preflight(const char *minimoni_exec, const char *db_path, int *out_version);

#endif /* MINIMONI_MIGRATE_PREFLIGHT_H */
