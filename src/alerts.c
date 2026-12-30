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

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <netdb.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "bearssl.h"

#include "alerts.h"
#include "json.h"
#include "trust.h"

/* --- Metric lookup --- */

static double get_metric_value(const db_row_t *row, const char *m, int *valid)
{
    *valid = 1;

    if (!strcmp(m, "load_1m"))
        return row->load_1m;
    if (!strcmp(m, "load_5m"))
        return row->load_5m;
    if (!strcmp(m, "load_15m"))
        return row->load_15m;
    if (!strcmp(m, "cpu_user_percent")) {
        *valid = row->cpu_valid;
        return row->cpu_user_percent;
    }
    if (!strcmp(m, "cpu_system_percent")) {
        *valid = row->cpu_valid;
        return row->cpu_system_percent;
    }
    if (!strcmp(m, "cpu_total_percent")) {
        *valid = row->cpu_valid;
        return row->cpu_user_percent + row->cpu_system_percent + row->cpu_steal_percent;
    }
    if (!strcmp(m, "cpu_steal_percent")) {
        *valid = row->cpu_valid;
        return row->cpu_steal_percent;
    }
    if (!strcmp(m, "mem_available_mb"))
        return row->mem_available_mb;
    if (!strcmp(m, "mem_available_percent"))
        return row->mem_available_percent;
    if (!strcmp(m, "disk_available_gb"))
        return row->disk_available_gb;
    if (!strcmp(m, "disk_available_percent"))
        return row->disk_available_percent;
    if (!strcmp(m, "net_rx_bps")) {
        *valid = row->net_valid;
        return row->net_rx_bps;
    }
    if (!strcmp(m, "net_tx_bps")) {
        *valid = row->net_valid;
        return row->net_tx_bps;
    }
    if (!strcmp(m, "swap_free_mb")) {
        *valid = row->swap_valid;
        return row->swap_free_mb;
    }
    if (!strcmp(m, "swap_free_percent")) {
        *valid = row->swap_valid;
        return row->swap_free_percent;
    }
    if (!strcmp(m, "swap_in_bps")) {
        *valid = row->swap_io_valid;
        return row->swap_in_bps;
    }
    if (!strcmp(m, "swap_out_bps")) {
        *valid = row->swap_io_valid;
        return row->swap_out_bps;
    }
    if (!strcmp(m, "swap_in_ram")) {
        *valid = row->swap_io_valid;
        return row->swap_in_ram;
    }
    if (!strcmp(m, "swap_out_ram")) {
        *valid = row->swap_io_valid;
        return row->swap_out_ram;
    }

    /* Unreachable from a loaded config: config_load refuses any other name. */
    *valid = 0;
    return 0.0;
}

/* The temperature in cfg's scale: in degrees, or as a percent of `critical` (°C) counted from the
 * scale's zero. */
static double temp_metric_value(const db_row_t *row, const char *m, const config_t *cfg,
                                double critical, int *valid)
{
    int    f = cfg->temp_scale[0] == 'f';
    double t = f ? row->temp_celsius * 9.0 / 5.0 + 32.0 : row->temp_celsius;
    double crit = f ? critical * 9.0 / 5.0 + 32.0 : critical;

    *valid = row->temp_valid;

    if (!strcmp(m, "temp_degrees"))
        return t;

    *valid = *valid && crit > 0;

    if (!strcmp(m, "temp_percent"))
        return *valid ? t * 100.0 / crit : 0.0;

    *valid = 0;
    return 0.0;
}

/* The traffic as a percent of the link ceiling `ref` (bytes/s). */
static double net_metric_value(const db_row_t *row, const char *m, double ref, int *valid)
{
    *valid = row->net_valid && ref > 0;

    if (*valid && !strcmp(m, "net_rx_percent"))
        return row->net_rx_bps * 100.0 / ref;
    if (*valid && !strcmp(m, "net_tx_percent"))
        return row->net_tx_bps * 100.0 / ref;

    *valid = 0;
    return 0.0;
}

/* The load as a percent of the `cores` CPUs online. */
static double load_metric_value(const db_row_t *row, const char *m, int cores, int *valid)
{
    *valid = 1;

    if (!strcmp(m, "load_1m_percent"))
        return row->load_1m * 100.0 / cores;
    if (!strcmp(m, "load_5m_percent"))
        return row->load_5m * 100.0 / cores;
    if (!strcmp(m, "load_15m_percent"))
        return row->load_15m * 100.0 / cores;

    *valid = 0;
    return 0.0;
}

/* The temperature metrics also need the scale and the critical trip point, the network's percents
 * the link ceiling, and the load's the CPUs online. The uptime is not in the row. */
static double metric_value(const db_row_t *row, const char *m, const config_t *cfg,
                           double temp_critical, double net_ref, int cores, int uptime_valid,
                           long uptime, int *valid)
{
    if (!strcmp(m, "uptime_seconds")) {
        *valid = uptime_valid;
        return (double)uptime;
    }
    if (strncmp(m, "load_", 5) == 0 && strstr(m, "_percent"))
        return load_metric_value(row, m, cores, valid);
    if (strncmp(m, "temp_", 5) == 0)
        return temp_metric_value(row, m, cfg, temp_critical, valid);
    if (!strcmp(m, "net_rx_percent") || !strcmp(m, "net_tx_percent"))
        return net_metric_value(row, m, net_ref, valid);

    return get_metric_value(row, m, valid);
}

/* --- Condition evaluation --- */

static int eval_op(double value, const char *op, double threshold)
{
    if (!strcmp(op, ">"))
        return value > threshold;
    if (!strcmp(op, "<"))
        return value < threshold;
    if (!strcmp(op, ">="))
        return value >= threshold;
    if (!strcmp(op, "<="))
        return value <= threshold;
    return 0;
}

/* --- Webhook (HTTP and HTTPS) --- */

/* vsnprintf that returns -1 unless it all fit. */
[[nodiscard]] [[gnu::format(printf, 3, 0)]] static int fit_vprintf(char *buf, size_t cap,
                                                                   const char *fmt, va_list args)
{
    int len = vsnprintf(buf, cap, fmt, args);

    return len >= 0 && (size_t)len < cap ? len : -1;
}

[[nodiscard]] [[gnu::format(printf, 3, 4)]] static int fit_printf(char *buf, size_t cap,
                                                                  const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    int len = fit_vprintf(buf, cap, fmt, args);
    va_end(args);

    return len;
}

static int parse_url(const char *url, char *host, size_t hsz, char *port_str, size_t psz,
                     char *path, size_t pasz)
{
    int         https = 0;
    const char *start;

    if (strncmp(url, "https://", 8) == 0) {
        https = 1;
        start = url + 8;
    } else if (strncmp(url, "http://", 7) == 0) {
        start = url + 7;
    } else {
        fprintf(stderr, "alerts: webhook requires http:// or https:// (got: %.64s)\n", url);
        return -1;
    }

    const char *slash = strchr(start, '/');
    const char *colon = memchr(start, ':', slash ? (size_t)(slash - start) : strlen(start));

    int fits;
    if (colon) {
        int plen = slash ? (int)(slash - colon - 1) : (int)strlen(colon + 1);
        fits = fit_printf(host, hsz, "%.*s", (int)(colon - start), start) >= 0 &&
               fit_printf(port_str, psz, "%.*s", plen, colon + 1) >= 0;
    } else {
        int hlen = slash ? (int)(slash - start) : (int)strlen(start);
        fits = fit_printf(host, hsz, "%.*s", hlen, start) >= 0 &&
               fit_printf(port_str, psz, "%s", https ? "443" : "80") >= 0;
    }

    if (!fits || fit_printf(path, pasz, "%s", slash ? slash : "/") < 0) {
        fprintf(stderr, "alerts: webhook host, port or path does not fit (got: %.64s)\n", url);
        return -1;
    }

    return https;
}

/* Seconds a command or a webhook may take, the webhook's DNS lookup included. A webhook's wait
 * under way, at most 5 s, may run past it. */
#define DELIVERY_SECONDS 10

/* One context for the BearSSL callbacks: the socket and its deadline. */
typedef struct {
    int    fd;
    time_t deadline;
} conn_t;

static time_t mono_seconds(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);

    return ts.tv_sec;
}

static int in_time(const conn_t *c) { return mono_seconds() < c->deadline; }

/* MSG_NOSIGNAL: a write after the peer's reset raises SIGPIPE, which kills collect. */
static void write_all(const conn_t *c, const char *buf, size_t len)
{
    while (len > 0 && in_time(c)) {
        ssize_t n = send(c->fd, buf, len, MSG_NOSIGNAL);

        if (n <= 0)
            break;

        buf += (size_t)n;
        len -= (size_t)n;
    }
}

/* Encrypt without authenticating, for insecure_skip_verify. The real engine still parses the chain,
 * which is where the public key comes from. Passing no server name is how br_x509_minimal is told
 * to skip the name check; the SNI the engine sends is unaffected. */
static void xi_start_chain(const br_x509_class **ctx, const char *server_name)
{
    (void)server_name;
    br_x509_minimal_vtable.start_chain(ctx, NULL);
}

static unsigned xi_end_chain(const br_x509_class **ctx)
{
    unsigned err = br_x509_minimal_vtable.end_chain(ctx);
    return err == BR_ERR_X509_NOT_TRUSTED ? 0 : err;
}

/* The certificate failures an operator can act on; any other TLS error keeps only its number. */
static const char *tls_error_name(int err)
{
    switch (err) {
    case BR_ERR_X509_EXPIRED:
        return " (certificate expired or not yet valid)";
    case BR_ERR_X509_BAD_SERVER_NAME:
        return " (certificate does not match the host name)";
    case BR_ERR_X509_NOT_TRUSTED:
        return " (certificate not trusted)";
    default:
        return "";
    }
}

/* The anchors for a verified https webhook: ca_file when set, else the system store. Loaded for
 * each delivery and freed after, so they cost no memory between alerts. Returns 0, or -1 with the
 * reason reported. */
static int load_anchors(const char *ca_file, const char *host, trust_t *t)
{
    const char *path = ca_file[0] ? ca_file : trust_system_file();

    if (!path) {
        fprintf(stderr,
                "alerts: webhook to %s not delivered, no system CA store; set ca_file under "
                "[alerts]\n",
                host);
        return -1;
    }

    if (trust_load(t, path) > 0)
        return 0;

    fprintf(stderr, "alerts: webhook to %s not delivered, no usable certificate in %s\n", host,
            path);
    trust_free(t);

    return -1;
}

/* BearSSL wants -1 at end of stream: a 0 makes it call again, forever on a closed peer. */
static int tls_sock_read(void *ctx, unsigned char *buf, size_t len)
{
    const conn_t *c = ctx;
    if (!in_time(c))
        return -1;

    ssize_t n = read(c->fd, buf, len);

    return n > 0 ? (int)n : -1;
}

static int tls_sock_write(void *ctx, const unsigned char *buf, size_t len)
{
    const conn_t *c = ctx;
    if (!in_time(c))
        return -1;

    return (int)send(c->fd, buf, len, MSG_NOSIGNAL);
}

/* Each address in turn until one connects: the first may be of a family this host cannot reach.
 * Only the last failure is reported. Returns a blocking socket with 5 s send and receive timeouts,
 * or -1. */
static int connect_any(const struct addrinfo *res, const char *host, time_t deadline)
{
    const char *why = "failed";

    for (const struct addrinfo *ai = res; ai && mono_seconds() < deadline; ai = ai->ai_next) {
        int fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0)
            continue;

        int flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);

        int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);

        if (rc < 0 && errno == EINPROGRESS) {
            fd_set         wfds;
            struct timeval ctv = {5, 0};
            FD_ZERO(&wfds);
            FD_SET(fd, &wfds);

            int       err = 0;
            socklen_t errlen = sizeof(err);
            if (select(fd + 1, NULL, &wfds, NULL, &ctv) <= 0) {
                why = "timed out";
            } else {
                getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &errlen);
                why = "failed";
                rc = err == 0 ? 0 : -1;
            }
        } else if (rc < 0) {
            why = "failed";
        }

        if (rc == 0) {
            fcntl(fd, F_SETFL, flags);

            struct timeval tv = {5, 0};
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

            return fd;
        }

        close(fd);
    }

    if (mono_seconds() >= deadline)
        why = "timed out";

    fprintf(stderr, "alerts: webhook connect to %s %s\n", host, why);

    return -1;
}

/* The first bytes of a reply: enough for the status line. Zeroed at the start, and the last byte
 * is never written, so text always ends in '\0'. */
typedef struct {
    char   text[16];
    size_t len;
} head_t;

static void keep_head(head_t *h, const char *buf, size_t n)
{
    if (h->len >= sizeof(h->text) - 1)
        return;

    size_t take = sizeof(h->text) - 1 - h->len;
    if (n < take)
        take = n;

    memcpy(h->text + h->len, buf, take);
    h->len += take;
}

/* 1 when the status line says 2xx, as in "HTTP/1.1 204 No Content"; 0 otherwise. */
static int reply_ok(const head_t *h)
{
    const char *code = strchr(h->text, ' ');

    return strncmp(h->text, "HTTP/", 5) == 0 && code && code[1] == '2' &&
           isdigit((unsigned char)code[2]) && isdigit((unsigned char)code[3]);
}

/* Holds the longest body, grafana's, when the longest name, host and metric need no escaping. */
#define BODY_SIZE 3072

/* Holds each piece of a json, alertmanager or grafana body, even a name or a host whose every byte
 * JSON escapes to six. */
#define PIECE_SIZE 1024

static_assert(6 * sizeof(((alert_cfg_t *)0)->name) <= PIECE_SIZE &&
              6 * sizeof(((config_t *)0)->title) <= PIECE_SIZE);

/* A text being written: `len` bytes of `start` so far, or -1 once a piece did not fit. */
typedef struct {
    int    len;
    size_t size;
    char  *start;
} out_t;

/* Turns each ASCII control character in the `len` bytes of `line` into a space, so a name or a
 * host cannot split it into lines. */
static void one_line(char *line, int len)
{
    for (int i = 0; i < len; i++)
        if ((unsigned char)line[i] < 0x20 || line[i] == 0x7f)
            line[i] = ' ';
}

static void out_byte(out_t *out, char byte)
{
    if (out->len < 0)
        return;

    if ((size_t)out->len + 1 >= out->size) {
        out->len = -1;
        return;
    }

    out->start[out->len++] = byte;
    out->start[out->len] = '\0';
}

/* Appends `src`, escaped for a JSON string. */
static void out_json(out_t *out, const char *src)
{
    int piece_len = json_escape(out->start + out->len, out->size - (size_t)out->len, src);

    out->len = piece_len >= 0 ? out->len + piece_len : -1;
}

[[gnu::format(printf, 2, 3)]] static void out_printf(out_t *out, const char *fmt, ...)
{
    if (out->len < 0)
        return;

    va_list args;
    va_start(args, fmt);
    int piece_len = fit_vprintf(out->start + out->len, out->size - (size_t)out->len, fmt, args);
    va_end(args);

    out->len = piece_len >= 0 ? out->len + piece_len : -1;
}

/* alerts_evaluate checks only values from 0 to below it. */
#define VALUE_LIMIT 1e12
static_assert(WHEN_DIGITS == 12, "VALUE_LIMIT is 10 to the WHEN_DIGITS");

/* Holds any threshold, and any value below VALUE_LIMIT with two decimals more than a threshold. */
#define NUMBER_SIZE (WHEN_DIGITS + 1 + WHEN_DECIMALS + 2 + 1)

static void write_threshold(char text[static NUMBER_SIZE], const alert_cfg_t *alert)
{
    snprintf(text, NUMBER_SIZE, "%.*f", alert->threshold_decimals, alert->threshold);
}

/* Writes the value with at most two decimals more than the threshold, rounded, and one step away
 * from the threshold where rounding would make the two read as equal. */
static void write_value(char text[static NUMBER_SIZE], const alert_cfg_t *alert, double value)
{
    int decimals = alert->threshold_decimals + 2;

    snprintf(text, NUMBER_SIZE, "%.*f", decimals, value);

    double rounded = strtod(text, NULL);

    if (rounded == alert->threshold && value != alert->threshold) {
        double step = 1.0;

        for (int i = 0; i < decimals; i++)
            step /= 10.0;

        snprintf(text, NUMBER_SIZE, "%.*f", decimals,
                 value < alert->threshold ? rounded - step : rounded + step);
    }

    char *end = text + strlen(text);

    while (end[-1] == '0')
        *--end = '\0';
    if (end[-1] == '.')
        *--end = '\0';
}

/* Appends what the metric did: "disk_available_percent 7.7 < 10", with "12.3, no longer < 10" on
 * a resolve. */
static void out_condition(out_t *out, const alert_cfg_t *alert, const char *status, double value)
{
    int  resolved = strcmp(status, "resolved") == 0;
    char threshold_text[NUMBER_SIZE], value_text[NUMBER_SIZE];

    write_threshold(threshold_text, alert);
    write_value(value_text, alert, value);
    out_printf(out, "%s %s%s %s %s", alert->metric, value_text, resolved ? ", no longer" : "",
               alert->op, threshold_text);
}

/* Appends an alert's line without its status: "disk_available_percent 7.7 < 10 on my-server",
 * with the alert's name first when the config gave one. */
static void out_summary(out_t *out, const alert_cfg_t *alert, const char *status, double value,
                        const char *hostname)
{
    int from = out->len;

    if (alert->named)
        out_printf(out, "%s: ", alert->name);
    out_condition(out, alert, status, value);
    out_printf(out, " on %s", hostname);

    if (out->len >= 0)
        one_line(out->start + from, out->len - from);
}

/* The line the text format sends: "[firing] disk_available_percent 7.7 < 10 on my-server". Returns
 * its length, or -1 when it does not fit. */
static int alert_line(const alert_cfg_t *alert, const char *status, double value,
                      const char *hostname, char *line, size_t size)
{
    out_t out = {.size = size, .start = line};

    out_printf(&out, "[%s] ", status);
    out_summary(&out, alert, status, value, hostname);

    return out.len;
}

/* Alertmanager's fingerprint of a label set: FNV-1a, 64 bits, over each name and value, each
 * followed by a 0xff byte. `labels` holds `count` name and value pairs, sorted by name. */
static uint64_t fingerprint(const char *const labels[][2], int count)
{
    uint64_t hash = UINT64_C(14695981039346656037);

    for (int i = 0; i < count; i++)
        for (int j = 0; j < 2; j++) {
            for (const unsigned char *byte = (const unsigned char *)labels[i][j]; *byte; byte++)
                hash = (hash ^ *byte) * UINT64_C(1099511628211);
            hash = (hash ^ 0xff) * UINT64_C(1099511628211);
        }

    return hash;
}

/* `instant` in the form alert_log stores. */
static void iso_time(time_t instant, char *out, size_t size)
{
    struct tm utc;

    gmtime_r(&instant, &utc);
    strftime(out, size, "%Y-%m-%dT%H:%M:%SZ", &utc);
}

/* A template's {{mark}} and its value. A NULL value refuses the template that uses it. */
typedef struct {
    const char *mark;
    const char *value;
} mark_t;

/* Appends `template` without the whitespace outside its strings, each {{mark}} replaced by its
 * value in `marks`, escaped for a JSON string. A mark not in `marks` refuses it. */
static void out_template(out_t *out, const char *template, const mark_t *marks, size_t count)
{
    int in_string = 0;

    for (const char *at = template; *at && out->len >= 0; at++) {
        if (at[0] == '{' && at[1] == '{') {
            const char *name = at + 2;
            const char *end = strstr(name, "}}");
            const char *value = NULL;

            for (size_t i = 0; end && i < count; i++)
                if (strlen(marks[i].mark) == (size_t)(end - name) &&
                    strncmp(marks[i].mark, name, (size_t)(end - name)) == 0)
                    value = marks[i].value;

            if (!value) {
                out->len = -1;
                return;
            }

            out_json(out, value);
            at = end + 1;
        } else if (in_string && at[0] == '\\' && at[1]) {
            out_byte(out, at[0]);
            out_byte(out, *++at);
        } else if (*at == '"') {
            in_string = !in_string;
            out_byte(out, *at);
        } else if (in_string || !isspace((unsigned char)*at)) {
            out_byte(out, *at);
        }
    }
}

/* The alertmanager or grafana body, from `template`, holding this one alert. Its labels, alertname
 * and instance, are its group's too, so its firing and its resolve share a groupKey and a
 * fingerprint. `started` is when a resolved alert started firing; if "", it starts at its end.
 * Returns its length, or -1 when it does not fit. */
static int group_body(const alert_cfg_t *alert, const char *status, double value,
                      const char *hostname, const char *started, time_t now, const char *template,
                      char *body, size_t size)
{
    char              condition[PIECE_SIZE];
    out_t             condition_out = {.size = sizeof(condition), .start = condition};
    char              fingerprint_hex[17];
    int               firing = strcmp(status, "firing") == 0;
    char              json_host[PIECE_SIZE], json_name[PIECE_SIZE], now_iso[24];
    out_t             out = {.size = size, .start = body};
    const char *const pairs[][2] = {{"alertname", alert->name}, {"instance", hostname}};
    char              summary[PIECE_SIZE];
    out_t             summary_out = {.size = sizeof(summary), .start = summary};
    char              title[PIECE_SIZE], value_text[NUMBER_SIZE];

    iso_time(now, now_iso, sizeof(now_iso));
    snprintf(fingerprint_hex, sizeof(fingerprint_hex), "%016" PRIx64, fingerprint(pairs, 2));
    write_value(value_text, alert, value);
    out_condition(&condition_out, alert, status, value);
    out_summary(&summary_out, alert, status, value, hostname);

    int title_len = fit_printf(title, sizeof(title), "%s on %s", alert->name, hostname);

    if (summary_out.len < 0 || title_len < 0 ||
        json_escape(json_host, sizeof(json_host), hostname) < 0 ||
        json_escape(json_name, sizeof(json_name), alert->name) < 0)
        return -1;

    one_line(title, title_len);

    /* For a printable name and host, the group key is Alertmanager's for its root route: "{}:"
     * and the group's labels, whose values it quotes, hence escaped twice. A firing alert's endsAt
     * is Go's zero time, and notification_reason is what Alertmanager says for a group of one
     * alert. */
    const mark_t marks[] = {
        {"ends", firing ? "0001-01-01T00:00:00Z" : now_iso},
        {"fingerprint", fingerprint_hex},
        {"host", hostname},
        {"host_in_key", json_host},
        {"message", condition},
        {"metric", alert->metric},
        {"name", alert->name},
        {"name_in_key", json_name},
        {"reason", firing ? "first notification" : "all alerts resolved"},
        {"starts", firing || !started[0] ? now_iso : started},
        {"state", firing ? "alerting" : "ok"},
        {"status", status},
        {"summary", summary},
        {"title", title},
        {"value", value_text},
    };

    out_template(&out, template, marks, sizeof(marks) / sizeof(marks[0]));

    return out.len;
}

/* Alertmanager's webhook body, version 4, in the order Alertmanager writes it. */
static const char ALERTMANAGER_TEMPLATE[] = {
#embed "alertmanager.json.j2" suffix(, 0)
};

/* Grafana Alerting's webhook body, version 1, in the order Grafana writes it. */
static const char GRAFANA_TEMPLATE[] = {
#embed "grafana.json.j2" suffix(, 0)
};

static int alertmanager_body(const alert_cfg_t *alert, const char *status, double value,
                             const char *hostname, const char *started, time_t now, char *body,
                             size_t size)
{
    return group_body(alert, status, value, hostname, started, now, ALERTMANAGER_TEMPLATE, body,
                      size);
}

static int grafana_body(const alert_cfg_t *alert, const char *status, double value,
                        const char *hostname, const char *started, time_t now, char *body,
                        size_t size)
{
    return group_body(alert, status, value, hostname, started, now, GRAFANA_TEMPLATE, body, size);
}

/* The json format's body. Returns its length, or -1 when it does not fit. */
static int json_body(const alert_cfg_t *alert, const char *status, double value,
                     const char *hostname, const char *timestamp, char *body, size_t size)
{
    /* The name and the host are free-form; the metric and the operator are checked at load. */
    char json_host[PIECE_SIZE], json_name[PIECE_SIZE];
    char threshold_text[NUMBER_SIZE], value_text[NUMBER_SIZE];

    if (json_escape(json_host, sizeof(json_host), hostname) < 0 ||
        json_escape(json_name, sizeof(json_name), alert->name) < 0)
        return -1;

    write_threshold(threshold_text, alert);
    write_value(value_text, alert, value);

    return fit_printf(body, size,
                      "{\"alert\":\"%s\",\"status\":\"%s\",\"metric\":\"%s\","
                      "\"value\":%s,\"threshold\":%s,\"operator\":\"%s\","
                      "\"timestamp\":\"%s\",\"hostname\":\"%s\"}",
                      json_name, status, alert->metric, value_text, threshold_text, alert->op,
                      timestamp, json_host);
}

/* `src` with `&`, `<` and `>` written `&amp;`, `&lt;` and `&gt;`, since Slack reads a `<...>` as a
 * link or a mention. Returns the length written, or -1 when it does not fit. */
static int slack_escape(char *dst, size_t size, const char *src)
{
    size_t len = 0;

    for (; *src; src++) {
        const char *entity = *src == '&'   ? "&amp;"
                             : *src == '<' ? "&lt;"
                             : *src == '>' ? "&gt;"
                                           : NULL;
        size_t      piece_len = entity ? strlen(entity) : 1;

        if (len + piece_len >= size)
            return -1;

        if (entity)
            memcpy(dst + len, entity, piece_len);
        else
            dst[len] = *src;
        len += piece_len;
    }
    dst[len] = '\0';

    return (int)len;
}

/* The slack format's body: the text format's line as its "text". Returns its length, or -1 when
 * it does not fit. */
static int slack_body(const alert_cfg_t *alert, const char *status, double value,
                      const char *hostname, char *body, size_t size)
{
    /* As big as post_webhook's body: a step that outgrows its buffer could not fit there either. */
    char json_text[BODY_SIZE], line[BODY_SIZE], slack_text[BODY_SIZE];

    if (alert_line(alert, status, value, hostname, line, sizeof(line)) < 0 ||
        slack_escape(slack_text, sizeof(slack_text), line) < 0 ||
        json_escape(json_text, sizeof(json_text), slack_text) < 0)
        return -1;

    return fit_printf(body, size, "{\"text\":\"%s\"}", json_text);
}

/* The longest media type a body is sent as. */
static const char TEXT_MEDIA_TYPE[] = "text/plain; charset=utf-8";

/* The seven conversions take more room than the ':' and the Content-Length digits they become. */
#define POST_REQUEST                                                                               \
    "POST %s HTTP/1.0\r\n"                                                                         \
    "Host: %s%s%s\r\n"                                                                             \
    "Content-Type: %s\r\n"                                                                         \
    "Content-Length: %d\r\n"                                                                       \
    "Connection: close\r\n"                                                                        \
    "\r\n"                                                                                         \
    "%s"

/* Returns 1 when the endpoint answered 2xx. Any failure returns 0 and is reported in a single
 * line. */
static int post_webhook(const config_t *cfg, const alert_cfg_t *alert, const char *status,
                        double value, const char *timestamp, const char *started, time_t now)
{
    char host[256], port_str[8], path[512];
    int  scheme = parse_url(alert->webhook, host, sizeof(host), port_str, sizeof(port_str), path,
                            sizeof(path));

    if (scheme < 0)
        return 0;

    int         blen = -1;
    char        body[BODY_SIZE];
    const char *media_type = "application/json";

    switch (alert->format) {
    case ALERT_FORMAT_JSON:
        blen = json_body(alert, status, value, cfg->title, timestamp, body, sizeof(body));
        break;
    case ALERT_FORMAT_ALERTMANAGER:
        blen =
            alertmanager_body(alert, status, value, cfg->title, started, now, body, sizeof(body));
        break;
    case ALERT_FORMAT_GRAFANA:
        blen = grafana_body(alert, status, value, cfg->title, started, now, body, sizeof(body));
        break;
    case ALERT_FORMAT_SLACK:
        blen = slack_body(alert, status, value, cfg->title, body, sizeof(body));
        break;
    case ALERT_FORMAT_TEXT:
        media_type = TEXT_MEDIA_TYPE;
        blen = alert_line(alert, status, value, cfg->title, body, sizeof(body));
        break;
    }

    /* RFC 9110: the port goes in Host unless it is the scheme's default. */
    int port_shown = strcmp(port_str, scheme == 1 ? "443" : "80") != 0;

    /* Only a body that does not fit fails here. */
    char req[sizeof(POST_REQUEST) + sizeof(path) + sizeof(host) + sizeof(port_str) +
             sizeof(TEXT_MEDIA_TYPE) + sizeof(body)];
    int  rlen = blen < 0
                    ? -1
                    : fit_printf(req, sizeof(req), POST_REQUEST, path, host, port_shown ? ":" : "",
                                 port_shown ? port_str : "", media_type, blen, body);

    if (rlen < 0) {
        fprintf(stderr, "alerts: '%.32s' webhook body does not fit in %zu bytes; skipped\n",
                alert->name, sizeof(body));
        return 0;
    }

    trust_t trust = {NULL, 0};

    if (scheme == 1 && !cfg->insecure_skip_verify && load_anchors(cfg->ca_file, host, &trust) != 0)
        return 0;

    time_t deadline = mono_seconds() + DELIVERY_SECONDS;

    struct addrinfo hints, *res;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    if (getaddrinfo(host, port_str, &hints, &res) != 0) {
        fprintf(stderr, "alerts: webhook dns failed for %s\n", host);
        trust_free(&trust);

        return 0;
    }

    int fd = connect_any(res, host, deadline);
    freeaddrinfo(res);

    if (fd < 0) {
        trust_free(&trust);
        return 0;
    }

    conn_t  conn = {fd, deadline};
    head_t  head = {"", 0};
    int     tls_failed = 0;
    char    buf[256];
    ssize_t read_len;

    if (scheme == 0) {
        write_all(&conn, req, (size_t)rlen);

        while (in_time(&conn) && (read_len = read(fd, buf, sizeof(buf))) > 0)
            keep_head(&head, buf, (size_t)read_len);
    } else {
        br_ssl_client_context   sc;
        br_x509_minimal_context xc;
        unsigned char           iobuf[BR_SSL_BUFSIZE_BIDI];
        br_sslio_context        ioc;

        /* Not a constant expression, so this cannot be a static initialiser. */
        br_x509_class insecure_vt = br_x509_minimal_vtable;
        insecure_vt.start_chain = xi_start_chain;
        insecure_vt.end_chain = xi_end_chain;

        br_ssl_client_init_full(&sc, &xc, trust.anchors, trust.count);
        if (cfg->insecure_skip_verify)
            xc.vtable = &insecure_vt;
        br_ssl_engine_set_buffer(&sc.eng, iobuf, sizeof(iobuf), 1);
        br_ssl_client_reset(&sc, host, 0);
        br_sslio_init(&ioc, &sc.eng, tls_sock_read, &conn, tls_sock_write, &conn);

        /* Only delivery is checked: plenty of endpoints close without close_notify, which BearSSL
         * reports as an error even though the POST did arrive. */
        if (br_sslio_write_all(&ioc, req, (size_t)rlen) != 0 || br_sslio_flush(&ioc) != 0) {
            tls_failed = 1;

            int err = br_ssl_engine_last_error(&sc.eng);

            if (in_time(&conn))
                fprintf(stderr, "alerts: webhook to %s not delivered, TLS error %d%s\n", host, err,
                        tls_error_name(err));
        } else {
            int got;

            while ((got = br_sslio_read(&ioc, buf, sizeof(buf))) > 0)
                keep_head(&head, buf, (size_t)got);

            /* Not br_sslio_close: it loops forever when our close_notify fails after the peer's. */
            br_ssl_engine_close(&sc.eng);
            br_sslio_flush(&ioc);
        }
    }

    close(fd);
    trust_free(&trust);

    int ok = reply_ok(&head);

    if (ok || tls_failed)
        return ok;

    if (!in_time(&conn))
        fprintf(stderr, "alerts: webhook to %s timed out after %d s\n", host, DELIVERY_SECONDS);
    else if (strncmp(head.text, "HTTP/", 5) == 0 && strchr(head.text, ' '))
        fprintf(stderr, "alerts: webhook to %s answered HTTP %.3s\n", host,
                strchr(head.text, ' ') + 1);
    else
        fprintf(stderr, "alerts: webhook to %s sent no HTTP reply\n", host);

    return 0;
}

/* --- Command execution --- */

/* Under _POSIX_C_SOURCE no header declares it. */
extern char **environ;

/* How long run_command sleeps between checks on whether the command has exited. */
static const struct timespec COMMAND_POLL = {0, 10000000};

static int run_command(const struct alert_cfg *alert, const char *status, double value)
{
    char threshold_text[NUMBER_SIZE];
    char value_text[NUMBER_SIZE];

    write_threshold(threshold_text, alert);
    write_value(value_text, alert, value);

    setenv("MINIMONI_ALERT_NAME", alert->name, 1);
    setenv("MINIMONI_ALERT_STATUS", status, 1);
    setenv("MINIMONI_ALERT_METRIC", alert->metric, 1);
    setenv("MINIMONI_ALERT_VALUE", value_text, 1);
    setenv("MINIMONI_ALERT_THRESHOLD", threshold_text, 1);
    setenv("MINIMONI_ALERT_OPERATOR", alert->op, 1);

    /* alert->command is a static value from the operator's config; the alert's data reaches it
     * only through the MINIMONI_ALERT_* env vars above. A process group of its own lets the time
     * limit kill what the command started too. SIGHUP and SIGPIPE start at their default even where
     * minimoni ignores them: a shell cannot undo an ignore it starts with. */
    char *const       argv[] = {"sh", "-c", (char *)alert->command, NULL};
    posix_spawnattr_t attributes;
    sigset_t          defaults;
    pid_t             pid = 0;

    sigemptyset(&defaults);
    sigaddset(&defaults, SIGHUP);
    sigaddset(&defaults, SIGPIPE);
    posix_spawnattr_init(&attributes);
    posix_spawnattr_setsigdefault(&attributes, &defaults);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGDEF);

    int spawn_error = posix_spawn(&pid, "/bin/sh", NULL, &attributes, argv, environ);
    posix_spawnattr_destroy(&attributes);

    unsetenv("MINIMONI_ALERT_NAME");
    unsetenv("MINIMONI_ALERT_STATUS");
    unsetenv("MINIMONI_ALERT_METRIC");
    unsetenv("MINIMONI_ALERT_VALUE");
    unsetenv("MINIMONI_ALERT_THRESHOLD");
    unsetenv("MINIMONI_ALERT_OPERATOR");

    if (spawn_error != 0) {
        fprintf(stderr,
                "alerts: cannot run /bin/sh for the command of '%s'; the system reports '%s'\n",
                alert->name, strerror(spawn_error));
        return 0;
    }

    time_t deadline = mono_seconds() + DELIVERY_SECONDS;
    pid_t  waited_pid;
    int    wait_status = 0;

    while ((waited_pid = waitpid(pid, &wait_status, WNOHANG)) == 0 && mono_seconds() < deadline)
        nanosleep(&COMMAND_POLL, NULL);

    if (waited_pid == 0) {
        kill(-pid, SIGKILL);

        /* kill(pid, 0) fails only on a process of another user (doas), which the kill missed:
         * waiting for it would undo the limit. */
        int killed = kill(pid, 0) == 0;

        if (killed)
            waitpid(pid, NULL, 0);

        fprintf(stderr, "alerts: cannot send '%s' with its command; it timed out after %d s%s\n",
                alert->name, DELIVERY_SECONDS, killed ? "" : " and could not be killed");

        return 0;
    }

    if (waited_pid != pid) {
        fprintf(stderr, "alerts: cannot wait for the command of '%s'; the system reports '%s'\n",
                alert->name, strerror(errno));
        return 0;
    }

    if (WIFSIGNALED(wait_status)) {
        fprintf(stderr, "alerts: cannot send '%s' with its command; it was killed by signal %d\n",
                alert->name, WTERMSIG(wait_status));
        return 0;
    }

    if (WEXITSTATUS(wait_status) != 0) {
        fprintf(stderr, "alerts: cannot send '%s' with its command; it exited with code %d\n",
                alert->name, WEXITSTATUS(wait_status));
        return 0;
    }

    return 1;
}

/* What an alert does on this check, from whether its condition holds, whether it is firing, and
 * whether a cooldown holds back a new firing. */
typedef enum { ALERT_KEEP, ALERT_FIRE, ALERT_RESOLVE } alert_step_t;

static alert_step_t alert_step(int holds, int firing, int cooling)
{
    if (holds && !firing && !cooling)
        return ALERT_FIRE;

    if (!holds && firing)
        return ALERT_RESOLVE;

    return ALERT_KEEP;
}

/* --- Public API --- */

void alerts_resolve_removed(db_t *db, const config_t *cfg)
{
    const char *names[MAX_ALERTS];
    for (int i = 0; i < cfg->alert_count; i++)
        names[i] = cfg->alerts[i].name;

    db_alert_resolve_others(db, names, cfg->alert_count, time(NULL));
}

int alerts_evaluate(db_t *db, const config_t *cfg, const db_row_t *row, double temp_critical,
                    double net_ref, int cores, int uptime_valid, long uptime)
{
    if (cfg->alert_count == 0)
        return 0;

    static unsigned char out_of_range[MAX_ALERTS]; /* 1 once logged, until a value in range */
    time_t               now = time(NULL);

    for (int i = 0; i < cfg->alert_count; i++) {
        const alert_cfg_t *alert = &cfg->alerts[i];

        int    valid;
        double value = metric_value(row, alert->metric, cfg, temp_critical, net_ref, cores,
                                    uptime_valid, uptime, &valid);

        if (!valid)
            continue;

        if (!(value >= 0 && value < VALUE_LIMIT)) {
            if (!out_of_range[i])
                fprintf(stderr,
                        "alerts: '%s': the value is out of range; skipped until it is back\n",
                        alert->name);

            out_of_range[i] = 1;
            continue;
        }

        out_of_range[i] = 0;

        int  holds = eval_op(value, alert->op, alert->threshold);
        char started[24] = "";
        int  firing = db_alert_firing(db, alert->name, started, sizeof(started));
        int  cooling = holds && firing == 0
                           ? db_alert_on_cooldown(db, alert->name, alert->cooldown_seconds, now)
                           : 0;

        if (firing < 0 || cooling < 0)
            continue;

        alert_step_t step = alert_step(holds, firing, cooling);

        if (step == ALERT_KEEP)
            continue;

        const char *status = step == ALERT_FIRE ? "firing" : "resolved";
        char        threshold_text[NUMBER_SIZE], value_text[NUMBER_SIZE];

        write_threshold(threshold_text, alert);
        write_value(value_text, alert, value);

        if (step == ALERT_FIRE)
            fprintf(stderr, "alerts: firing '%s' (%s %s %s)\n", alert->name, value_text, alert->op,
                    threshold_text);
        else
            fprintf(stderr, "alerts: resolved '%s' (%s, no longer %s %s)\n", alert->name,
                    value_text, alert->op, threshold_text);

        /* The state changes only if an action succeeded; otherwise the message is sent again next
         * cycle. */
        int delivered = 0;
        if (alert->webhook[0])
            delivered |= post_webhook(cfg, alert, status, value, row->timestamp, started, now);
        if (alert->command[0])
            delivered |= run_command(alert, status, value);

        if (!delivered)
            continue;

        int recorded = step == ALERT_FIRE ? db_alert_log_fire(db, alert->name, now)
                                          : db_alert_log_resolve(db, alert->name, now);

        if (recorded != 0)
            fprintf(stderr,
                    "alerts: sent %s for '%s' but did not record it; it is sent again next "
                    "cycle\n",
                    status, alert->name);
    }

    return 0;
}
