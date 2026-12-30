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

#ifndef MINIMONI_CONFIG_H
#define MINIMONI_CONFIG_H

#define MAX_ALERTS 16
#define MAX_CHARTS 16
#define MAX_CARDS 16
#define MAX_RANGES 8

/* What an alert may watch; alerts.c must give each one a value. */
#define ALERT_METRICS                                                                              \
    "load_1m", "load_5m", "load_15m", "load_1m_percent", "load_5m_percent", "load_15m_percent",    \
        "cpu_total_percent", "cpu_user_percent", "cpu_system_percent", "cpu_steal_percent",        \
        "mem_available_mb", "mem_available_percent", "disk_available_gb",                          \
        "disk_available_percent", "temp_degrees", "temp_percent", "net_rx_bps", "net_tx_bps",      \
        "net_rx_percent", "net_tx_percent", "uptime_seconds", "swap_free_mb", "swap_free_percent", \
        "swap_in_bps", "swap_out_bps", "swap_in_ram", "swap_out_ram"

/* The body POSTed to an alert's webhook. */
typedef enum {
    ALERT_FORMAT_JSON,
    ALERT_FORMAT_ALERTMANAGER,
    ALERT_FORMAT_GRAFANA,
    ALERT_FORMAT_SLACK,
    ALERT_FORMAT_TEXT
} alert_format_t;

/* The most digits a `when` number may have, and the most decimals among them: enough for any
 * metric. With more, a value moved one step away from the threshold could read as equal to it. */
#define WHEN_DIGITS 12
#define WHEN_DECIMALS 3

typedef struct alert_cfg {
    char           name[64];
    int            named; /* 1 when the config gave the name, 0 when it is the condition */
    char           metric[32];
    char           op[4];
    double         threshold;
    int            threshold_decimals; /* as written in `when` */
    char           command[256];
    char           webhook[512];
    long           cooldown_seconds;
    alert_format_t format; /* default: ALERT_FORMAT_JSON */
} alert_cfg_t;

typedef struct config {
    /* [server] */
    char listen[64];            /* default: "0.0.0.0:8080" */
    int  max_dashboards;        /* live dashboards allowed at once, default: 4, min: 1 */
    int  sse_keepalive_seconds; /* SSE keepalive interval, default: 1; inactive if >= refresh */

    /* [collect] */
    long  interval_seconds; /* default: 60 */
    char  db_path[256];     /* default: "./metrics.db" */
    char  disk_path[256];   /* default: "/" */
    char  temp_scale[16];   /* "celsius" | "fahrenheit", default: "celsius" */
    float temp_critical;    /* critical trip point in °C, wins over the sensor's; 0: unset */
    int   net_max_speed;    /* link ceiling in Mbit/s, wins over the detected link; 0: unset */

    /* [alerts] */
    int  insecure_skip_verify; /* 1 = POST https webhooks unverified, default: 0 */
    char ca_file[256];         /* PEM CA certificates; default: "" (the system store) */

    /* [dashboard] */
    char title[128];             /* default: the hostname, else "minimoni" */
    char theme[8];               /* "auto" | "light" | "dark", default: "auto" */
    int  show_footer;            /* 1 = show project footer, 0 = hide, default: 1 */
    int  refresh_seconds;        /* default: 30 */
    char memory_card_unit[16];   /* "%" | "auto", default: "%" */
    char memory_chart_unit[16];  /* "%" | "auto", default: "auto" */
    char swap_card_unit[16];     /* "%" | "auto", default: "%" */
    char swap_chart_unit[16];    /* "%" | "auto", default: "auto" */
    char swap_io_card_unit[16];  /* "bytes" | "ram", default: "bytes" */
    char swap_io_chart_unit[16]; /* "bytes" | "ram", default: "bytes" */
    char disk_card_unit[16];     /* "%" | "auto", default: "%" */
    char disk_chart_unit[16];    /* "%" | "auto", default: "auto" */
    char temp_card_unit[8];      /* "degrees" | "%", in temp_scale, default: "degrees" */
    char temp_chart_unit[8];     /* "degrees" | "%", in temp_scale, default: "degrees" */
    char cpu_load_card_unit[4];  /* "abs" | "%", default: "abs" */
    char cpu_load_chart_unit[4]; /* "abs" | "%", default: "abs" */
    char net_card_unit[8];       /* "%" | "bytes" | "bits", default: "bytes" */
    char net_chart_unit[8];      /* "%" | "bytes" | "bits", default: "bytes" */
    char uptime_unit[8];         /* "h"|"d"|"auto", default: "auto" */
    /* charts/cards: count=0 means show all in default order */
    char charts[MAX_CHARTS][16]; /* cpu_load, cpu_usage, memory, swap, swap_io, disk, temp, net */
    int  chart_count;
    char cards[MAX_CARDS][16]; /* same as charts plus "uptime" */
    int  card_count;
    /* ranges: display tabs + retention (largest value); count=0 uses defaults */
    char ranges[MAX_RANGES][8]; /* e.g. "1d", "7d"; units: m, h, d */
    int  range_count;

    /* [[alert]] */
    int         alert_count;
    alert_cfg_t alerts[MAX_ALERTS];
} config_t;

/* Fill cfg with built-in defaults except the title, left empty for config_load or config_open to
 * set. Always call before config_load. */
void config_defaults(config_t *cfg);

/* Load the TOML values at path into cfg, which must come straight from config_defaults(). An
 * unset or empty title becomes the hostname, or "minimoni" when there is none or, with a warning,
 * when it is not valid UTF-8. Returns 0 on success, -1 if the file cannot be opened or parsed or a
 * value is refused, such as one too long for its field (each reason written to stderr). */
int config_load(config_t *cfg, const char *path);

/* Apply config_defaults then find and load a config file. If explicit_path is non-NULL it is used
 * as-is. Otherwise tries "./config.toml", then "/etc/minimoni/config.toml", then keeps the
 * defaults, with the title config_load would set. Returns config_load's result for the file it
 * finds, 0 when there is none. */
[[nodiscard]] int config_open(config_t *cfg, const char *explicit_path);

/* Membership test for the charts/cards visibility lists: 1 if `name` is
 * configured (or the list is the default show-all, count==0), 0 otherwise
 * (including count<0, an explicit empty list = hide all). */
int config_has(const char list[][16], int count, const char *name);

#endif /* MINIMONI_CONFIG_H */
