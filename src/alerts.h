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

#ifndef MINIMONI_ALERTS_H
#define MINIMONI_ALERTS_H

#include "config.h"
#include "db.h"

/* Evaluate all configured alerts against the current metrics snapshot. An alert whose condition
 * starts to hold, and whose last firing was at least its cooldown ago, sends "firing"; a firing
 * alert whose condition stops holding sends "resolved"; one whose metric has no value keeps its
 * state, and so does one whose value is negative or at least 1e12, logged once until its value is
 * back in range. Sending:
 *   - POSTs the webhook (if configured), the status in its body
 *   - runs the command through /bin/sh with MINIMONI_ALERT_* env vars set, waiting up to 10 s
 *     for it to exit; one still running then counts as failed and is killed with its process
 *     group, except what runs as another user
 *   - when the webhook or the command succeeded, records the change in alert_log; otherwise the
 *     next call sends it again
 * `temp_critical` is the critical trip point in °C that temp_ref resolves: `temp_percent` is
 * measured against it. `net_ref` is the link ceiling in bytes/s that net_ref_bps resolves:
 * `net_rx_percent` and `net_tx_percent` are measured against it. `cores` is the CPUs online that
 * metrics_num_cores counts, at least 1: the `load_*_percent` are measured against them. `uptime`
 * is what metrics_uptime reads, and `uptime_valid` 0 when that read fails: `uptime_seconds` then
 * has no value. Individual failures are logged to stderr; the function always returns 0. */
int alerts_evaluate(db_t *db, const config_t *cfg, const db_row_t *row, double temp_critical,
                    double net_ref, int cores, int uptime_valid, long uptime);

/* Resolve, with no message, the firing alerts that are not in cfg: removed or renamed since they
 * fired. Call once, after opening the database; failures are logged to stderr. */
void alerts_resolve_removed(db_t *db, const config_t *cfg);

#endif /* MINIMONI_ALERTS_H */
