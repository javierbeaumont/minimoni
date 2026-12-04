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

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "alerts.h"
#include "config.h"
#include "db.h"
#include "db_cmd.h"
#include "http.h"
#include "metrics.h"
#include "units.h"

static volatile sig_atomic_t shutdown_flag = 0;

static void handle_signal(int sig)
{
    (void)sig;
    shutdown_flag = 1;
}

/* `db exec` is absent on purpose: it exists for minimoni-migrate (ADR-0006),
 * and listing it would offer arbitrary SQL on a live database as a command. */
static void usage(const char *prog)
{
    fprintf(stderr,
            "Usage:\n"
            "  %s serve    [--config PATH]\n"
            "  %s collect  [--config PATH]\n"
            "  %s db info  <db_path>\n"
            "  %s --version\n"
            "  %s --help, -h\n",
            prog, prog, prog, prog, prog);
}

/* Concatenate at compile time, so -Wformat still checks the callers. */
#define arg_error(prog, fmt, ...)                                                                  \
    (fprintf(stderr, "minimoni: " fmt "\n" __VA_OPT__(, ) __VA_ARGS__), usage(prog))

/* Consume `--config PATH` into *out (NULL when absent), rejecting anything else. */
[[nodiscard]] static int parse_config_flag(int argc, char **argv, const char **out)
{
    *out = NULL;
    /* Options start after argv[1] subcommand. */
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--config") != 0) {
            arg_error(argv[0], "unexpected argument '%s'", argv[i]);
            return -1;
        }
        if (i + 1 >= argc) {
            arg_error(argv[0], "--config requires a path");
            return -1;
        }

        *out = argv[++i];
    }

    return 0;
}

/* Convert a range string ("1d", "24h", "30m", ...) to days (ceiling).
 * Sub-day ranges (m, h<24) clamp to 1 day for retention purposes: the
 * dashboard tab still shows the sub-day range, but db_prune granularity
 * is days, so we keep at least one. */
static int range_to_days(const char *r)
{
    int  n = (int)strtol(r, NULL, 10);
    char u = r[strlen(r) - 1];
    if (u == 'd')
        return n;
    if (u == 'h')
        return (n + 23) / 24;
    if (u == 'm')
        return (n + 1439) / 1440;
    return 1;
}

static int retention_days(const config_t *cfg)
{
    if (cfg->range_count == 0)
        return 90;
    int max = 0;
    for (int i = 0; i < cfg->range_count; i++) {
        int d = range_to_days(cfg->ranges[i]);
        if (d > max)
            max = d;
    }
    return max > 0 ? max : 90;
}

/* --- collect: oneshot, seed the snapshots, sleep 250 ms, collect, insert --- */

static int run_collect(const char *config_path)
{
    config_t cfg;
    if (config_open(&cfg, config_path) != 0)
        return 1;

    db_t db;
    if (db_open(&db, cfg.db_path, cfg.interval_seconds) != 0)
        return 1;

    alerts_resolve_removed(&db, &cfg);

    metrics_t m;
    if (metrics_collect(&m, cfg.disk_path) != 0) {
        fprintf(stderr, "minimoni: metrics_collect failed\n");
        db_close(&db);

        return 1;
    }

    struct timespec ts = {0, 250000000L};
    nanosleep(&ts, NULL);

    if (metrics_collect(&m, cfg.disk_path) != 0) {
        fprintf(stderr, "minimoni: metrics_collect failed\n");
        db_close(&db);

        return 1;
    }

    double critical = 0;
    int    has_critical = metrics_temp_critical(&critical) == 0;
    double temp_critical = temp_ref(cfg.temp_critical, has_critical, critical);
    double net_ref = net_ref_bps(cfg.net_max_speed, metrics_link_speed_mbit());
    long   uptime = 0;
    int    uptime_valid = metrics_uptime(&uptime) == 0;

    int ret = 0;
    if (db_insert(&db, &m) != 0) {
        ret = 1;
    } else {
        db_consolidate(&db);
        db_prune(&db, retention_days(&cfg));

        db_row_t row;
        if (db_current(&db, &row) == 0)
            alerts_evaluate(&db, &cfg, &row, temp_critical, net_ref, metrics_num_cores(),
                            uptime_valid, uptime);
    }

    db_close(&db);

    return ret;
}

/* --- serve: daemon, HTTP server + drift-free collect loop --- */

static int run_serve(const char *config_path)
{
    config_t cfg;
    if (config_open(&cfg, config_path) != 0)
        return 1;

    /* Two connections on purpose: SQLite serialises a connection on one mutex, so sharing one lets
     * a burst of range queries leave samples unstored. In WAL a writer and readers run concurrently
     * only across separate connections. */
    db_t db;
    if (db_open(&db, cfg.db_path, cfg.interval_seconds) != 0)
        return 1;

    alerts_resolve_removed(&db, &cfg);

    db_t db_ro;
    if (db_open_readonly(&db_ro, cfg.db_path) != 0) {
        db_close(&db);
        return 1;
    }

    http_ctx_t http;
    if (http_start(&http, &cfg, &db_ro) != 0) {
        db_close(&db_ro);
        db_close(&db);

        return 1;
    }

    /* Seed the delta snapshots before the first timed cycle. */
    metrics_t m;
    metrics_collect(&m, cfg.disk_path);

    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    next.tv_sec += cfg.interval_seconds;

    int           days = retention_days(&cfg);
    metrics_run_t run = {0};
    double        temp_critical =
        temp_ref(cfg.temp_critical, http.temp_critical_valid, http.temp_critical);

    while (!shutdown_flag) {
        int r = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);

        if (shutdown_flag)
            break;

        if (r != 0) /* EINTR: signal arrived; recheck flag */
            continue;

        next.tv_sec += cfg.interval_seconds;

        int rc = metrics_collect(&m, cfg.disk_path);
        metrics_run_note(&run, rc);

        /* A link can come up after start or renegotiate, and a CPU go online or offline. Read here
         * once a cycle, not per request: every open dashboard sends one each refresh seconds. */
        int link_mbit = metrics_link_speed_mbit();
        int cores = metrics_num_cores();
        atomic_store(&http.net_speed_mbit, link_mbit);
        atomic_store(&http.num_cores, cores);

        if (rc != 0)
            continue;

        if (db_insert(&db, &m) != 0)
            continue;

        db_consolidate(&db);
        db_prune(&db, days);

        long uptime = 0;
        int  uptime_valid = metrics_uptime(&uptime) == 0;

        db_row_t row;
        if (db_current(&db, &row) == 0)
            alerts_evaluate(&db, &cfg, &row, temp_critical,
                            net_ref_bps(cfg.net_max_speed, link_mbit), cores, uptime_valid, uptime);
    }

    http_stop(&http);
    db_close(&db_ro);
    db_close(&db);

    return 0;
}

/* --- main --- */

int main(int argc, char **argv)
{
    /* Ignored SIGCHLD survives exec: the kernel would reap the alert commands before they could be
     * waited for. */
    signal(SIGCHLD, SIG_DFL);

    if (argc < 2) {
        usage(argv[0]);
        return 1;
    }

    if (strcmp(argv[1], "--version") == 0) {
        printf("minimoni %s\n", MINIMONI_VERSION);
        return 0;
    }

    if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        usage(argv[0]);
        return 0;
    }

    if (strcmp(argv[1], "collect") == 0) {
        const char *cfg_path;

        if (parse_config_flag(argc, argv, &cfg_path) != 0)
            return 1;

        return run_collect(cfg_path);
    }

    if (strcmp(argv[1], "serve") == 0) {
        const char *cfg_path;

        if (parse_config_flag(argc, argv, &cfg_path) != 0)
            return 1;

        struct sigaction sa;

        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = handle_signal;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGINT, &sa, NULL);
        signal(SIGHUP, SIG_IGN);

        return run_serve(cfg_path);
    }

    if (strcmp(argv[1], "db") == 0) {
        if (argc < 3) {
            arg_error(argv[0], "'db' requires <action>");
            return 1;
        }
        const char *action = argv[2];

        if (strcmp(action, "info") == 0) {
            if (argc < 4) {
                arg_error(argv[0], "'db info' requires <db_path>");
                return 1;
            }

            return db_cmd_info(argv[3]);
        }

        if (strcmp(action, "exec") == 0) {
            if (argc != 5 && argc != 6) {
                arg_error(argv[0], "'db exec' requires <db_path> <SQL> [VALUE]");
                return 1;
            }

            return db_cmd_exec(argv[3], argv[4], argc == 6 ? argv[5] : NULL);
        }

        arg_error(argv[0], "unknown 'db' action '%s'", action);
        return 1;
    }

    arg_error(argv[0], "unknown subcommand '%s'", argv[1]);
    return 1;
}
