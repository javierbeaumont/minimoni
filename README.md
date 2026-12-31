# <img src="dashboard/favicon.svg" alt="" width="18" height="18"> minimoni

![Dependencies: 0][b-deps]
![Binary ~1.2 MB][b-size]
[![Tests][b-tests]][w-tests]
[![Security analysis][b-sec]][w-sec]
[![Latest release][b-rel]][rel]
[![License: GPLv3][b-lic]][lic]

Zero-dependency system monitoring in a single C binary. Collects CPU, memory, swap, disk,
temperature, and network metrics into SQLite and serves an interactive canvas dashboard.

Try the [live demo][demo]: a Raspberry Pi 3B monitoring itself.

Designed for resource-constrained Linux systems (small VPS, single-board computers,
and homelab servers) where every MB counts.

- Single static binary (~1.2 MB), zero runtime dependencies, no package manager
- CPU load and usage, memory, swap use and I/O, disk, temperature, network throughput, and uptime
- Interactive canvas dashboard, responsive, accessible, dark/light theme, live updates via SSE
- SQLite storage with configurable retention
- Webhook and command alerts, sent when a condition starts to hold and when it stops
- TOML configuration, sensible defaults, works with zero config
- Runs comfortably on small arm64 boards (a Raspberry Pi 3B, or a 512 MB Pi Zero 2 W); 32-bit
  ARMv7 and ARMv6 binaries are published too, down to the original Pi Zero

![minimoni dashboard, dark theme (7d range)](docs/screenshot-dark.webp)

<details>
<summary>Light theme</summary>

![minimoni dashboard, light theme (30d range)](docs/screenshot-light.webp)

</details>

## How it works

```
minimoni serve   -->  collect metrics  -->  SQLite  -->  HTTP server  -->  dashboard :8080
minimoni collect -->  collect metrics  -->  SQLite     (oneshot, for systemd timer / cron)
```

Metrics are read from `/proc/` and `/sys/`. The dashboard HTML is embedded in the binary
at build time, so there are no files to deploy alongside the binary.

## How minimoni compares

|                    | minimoni            | [Beszel][b]           | [Netdata][n]       |
|--------------------|---------------------|-----------------------|--------------------|
| RAM (daemon)       | ~1.7 MB [1]         | ~5-10 MB + ~75 MB hub | ~150-200 MB        |
| Architecture       | single binary       | agent + hub           | agent (complex)    |
| Runtime deps       | none                | none                  | many               |
| Dashboard          | yes (canvas)        | yes (web UI)          | yes (web UI)       |
| Persistent history | yes (SQLite)        | yes (SQLite)          | yes                |
| Alerts             | yes (webhook + cmd) | yes                   | yes                |
| License            | GPLv3+              | MIT                   | GPLv3+ / NCUL1 [2] |

[1] Measured on a Raspberry Pi 3B (Raspberry Pi OS, kernel 6.18, arm64): ~1.7 MB PSS, with little
difference between an idle daemon and one serving queries. The static musl build never touches
swap.
[2] Netdata agent is GPLv3+; the v2 dashboard is under NCUL1, a proprietary licence.

RAM sources. Beszel: [HowToGeek (2026)][s1], [instapods (2026)][s2].
Netdata: [official docs][s3], [instapods (2026)][s2].

[b]: https://github.com/henrygd/beszel
[n]: https://github.com/netdata/netdata
[s1]: https://www.howtogeek.com/the-server-monitor-i-run-on-everything-is-5mb-and-tracks-every-metric-i-need/
[s2]: https://instapods.com/apps/beszel/vs/netdata/
[s3]: https://learn.netdata.cloud/docs/netdata-agent/resource-utilization/ram

## Performance

Measured on a Raspberry Pi 3B (Cortex-A53, 1 GB RAM, Raspberry Pi OS, kernel 6.18, arm64) with the
static musl binary (`-Os -flto`), against a copy of a live production database (23 769 rows over
90 days, 23 MB), after letting the daemon settle for two hours:

| Metric                          |                                                         Value |
|---------------------------------|--------------------------------------------------------------:|
| Binary size                     |                                                       1.23 MB |
| PSS (idle and under query load) |                             ~1.7 MB, little change under load |
| CPU per collect cycle           | ~15 ms (excl. the 250 ms intentional sleep for the CPU delta) |
| Disk writes per 1-min cycle     |                                          ~30 KiB (SQLite WAL) |
| `/api/metrics?range=1d`         |                                                        ~60 ms |
| `/api/metrics?range=7d`         |                                                       ~155 ms |
| `/api/metrics?range=30d`        |                                                       ~285 ms |
| `/api/metrics?range=90d`        |                                                       ~450 ms |
| `/api/current`, `/api/health`   |                                                  ~2 ms, ~1 ms |

Serving queries barely moves PSS, and repeated bursts do not move it further; Swap stays at 0
throughout. Disk writes track the database's own maintenance rather than the traffic served: the
WAL checkpoints about every five hours, which amortises to roughly 1 KiB per cycle on top of the
baseline above. Tiered write-time consolidation keeps 30d and 90d queries flat in the hundreds of
ms rather than scaling with the row count.

## Installation

### Prebuilt binary

Prebuilt static binaries for `linux-amd64`, `linux-arm64`, `linux-armv7`, and `linux-armv6`
are available on the [releases page](https://github.com/javierbeaumont/minimoni/releases).

```sh
ARCH=$(uname -m)
case $ARCH in
  x86_64)  ARCH=amd64 ;;
  aarch64) ARCH=arm64 ;;
  armv7l)  ARCH=armv7 ;;
  armv6l)  ARCH=armv6 ;;
esac

BASE=https://github.com/javierbeaumont/minimoni/releases/latest/download
curl -fsSL $BASE/minimoni-linux-$ARCH -o /usr/local/bin/minimoni
chmod +x /usr/local/bin/minimoni
```

Supported platforms (all static musl, no runtime dependencies): `linux-amd64` (x86\_64),
`linux-arm64` (Raspberry Pi 3/4/5 and other 64-bit AArch64 boards), `linux-armv7` (32-bit
ARMv7, e.g. a Pi 2 or a Pi 3/4 on a 32-bit OS), and `linux-armv6` (ARMv6: Raspberry Pi 1
and the original Pi Zero / Zero W). The armv6 build is published for completeness but has
not been tested on real ARMv6 hardware.

The release binaries carry SLSA build provenance (SLSA Build Level 2): each is built on
GitHub-hosted runners with a signed, verifiable attestation. Verifying a download is
optional; to check the binary you installed:

```sh
gh attestation verify /usr/local/bin/minimoni --repo javierbeaumont/minimoni
```

Every release also ships a `checksums.txt` manifest. Without `gh`, check your binary
against the line for your architecture (`sha256sum` reports `OK` or `FAILED`):

```sh
curl -fsSL $BASE/checksums.txt -o checksums.txt
grep " minimoni-linux-$ARCH$" checksums.txt \
  | sed "s|minimoni-linux-$ARCH|/usr/local/bin/minimoni|" \
  | sha256sum -c
```

Releases are immutable (assets and the tag are locked once published), and each ships a
CycloneDX SBOM (`sbom.cdx.json`) listing the vendored dependencies compiled into the binary.

## Building

### Prerequisites

Building from source needs **GCC 15 or newer**: minimoni is C23 and uses `#embed`. With an older
GCC, `make release-linux` builds in Docker instead. Fedora 44 and Ubuntu 26.04 are checked before
each release, with either C library:

```sh
# Ubuntu 26.04, glibc
sudo apt-get install gcc make xxd git

# Ubuntu 26.04, musl
sudo apt-get install gcc make xxd git musl-tools

# Fedora 44, glibc
sudo dnf install gcc make git vim-common # xxd is in vim-common

# Fedora 44, musl
sudo dnf install gcc make git vim-common musl-gcc musl-libc-static

# Alpine (already included in the make release-linux Docker image)
apk add gcc musl-dev make xxd git
```

### Build

```sh
make embed   # bundle dashboard into build/embed.h (once, or after editing the dashboard)
make         # compile with -O2 (development)
make release # compile with -Os -flto, strip
```

`build/embed.h` is generated by `xxd -i` and is not tracked in git; run `make embed` before
your first build or after editing any file under `dashboard/`.

With musl, build with `make release CC=musl-gcc`: a static binary, like the prebuilt ones. A glibc
build links against the system's glibc instead. The figures in this README are measured on the
prebuilt musl binaries; glibc's allocator keeps several times more memory under dashboard load
([ADR-0008](docs/adr/0008-musl-static-pie.md)).

To produce a release binary identical to the prebuilt ones (Alpine musl, static):

```sh
make release-linux # builds inside an Alpine Docker container
```

## Running

```sh
minimoni serve             # start HTTP server + background collector
minimoni collect           # collect once and exit (for systemd timer or cron)
minimoni db info <db_path> # inspect a database file (read-only)
minimoni --version
minimoni --help            # usage summary (also -h)
```

`serve` binds to `0.0.0.0:8080` by default. Open `http://<host>:8080` in a browser.

To use a config file:

```sh
minimoni serve --config /etc/minimoni/config.toml
```

`db info` takes the path to a database file (not the config file) and prints a read-only report: the
file size (plus any WAL/SHM sidecars), the format identifier (minimoni's schema version, or a hex id
when the file is not a minimoni database), the row count with the oldest and newest timestamps and
the time span they cover, the per-tier row distribution (or a note when the database uses an older
schema without tiered consolidation), and a summary of the alert log. It opens the file read-only,
so it is safe to run against the database of a live daemon. It needs read access to the file: for
the database of the systemd service, under `/var/lib/minimoni`, run it with `sudo`.

## Upgrading

minimoni versions the database schema (`PRAGMA user_version`). When you move to a release that
changes it (v0.2 added tiered consolidation, v0.3 the swap metrics), the daemon refuses to start
against the old database rather than corrupt it. Migrate it first with `minimoni-migrate`, published
alongside `minimoni` on the [releases page][rel] (one build per architecture). It runs `minimoni`,
so both must come from the same release. Download the two matching your system to a new directory:

```sh
ARCH=$(uname -m)
case $ARCH in
  x86_64)  ARCH=amd64 ;;
  aarch64) ARCH=arm64 ;;
  armv7l)  ARCH=armv7 ;;
  armv6l)  ARCH=armv6 ;;
esac

BASE=https://github.com/javierbeaumont/minimoni/releases/latest/download
cd "$(mktemp -d)"
curl -fsSL $BASE/minimoni-linux-$ARCH -o minimoni &&
  curl -fsSL $BASE/minimoni-migrate-linux-$ARCH -o minimoni-migrate &&
  chmod +x minimoni minimoni-migrate
```

Rehearse the migration there, with the service still running:

```sh
sudo ./minimoni-migrate --dry-run /var/lib/minimoni/metrics.db
```

Once it prints `status: migration-pending` or `status: up-to-date`, migrate the database and install
both binaries with the service stopped:

```sh
sudo systemctl stop minimoni
sudo ./minimoni-migrate /var/lib/minimoni/metrics.db &&
  sudo install -m 755 minimoni minimoni-migrate /usr/local/bin/
sudo systemctl start minimoni
```

In oneshot mode, stop `minimoni-collect.timer` and `minimoni-collect.service` instead, and start
only the timer.

If the migration fails, nothing is installed and the block starts the old version again. If the
output says that a step was applied, or may have been, the old version may refuse the database: run
the block again. If that fails too, restore the old database: stop the service, delete
`metrics.db-journal`, `metrics.db-shm` and `metrics.db-wal` if they exist, `cp` the backup named in
the first run's output over `metrics.db`, and start the service.

`minimoni-migrate` runs with `sudo` because the systemd units keep the database where only root can
reach it. Started by a path, it uses the executable `minimoni` in the path's directory, if any;
otherwise, the one on `$PATH`. `--use PATH` gives another. The output says which one runs.
`<db_path>` and `--use PATH` take at most 255 bytes each; a `minimoni` beside `minimoni-migrate`
with a longer path is skipped.

`--dry-run` prints `status: up-to-date | absent | migration-pending | blocked` and changes no data.
It rehearses on a copy, `<db>.dry-run`, which replaces any earlier one and is removed at the end. A
database that does not exist is `absent`, since minimoni creates it at the latest version. A real
run first copies the database to `<db>.backup-pre-migrate-vN`, replacing an earlier one (opt out:
`--no-backup`). The backup holds the same data in a compacted file, so it can be smaller than the
original.

A real run exits `0` once migrated or when there is nothing to do (up to date, or no database); `1`
when it refuses before changing anything (bad arguments, a failed check, a schema this build does
not know); `2` when a migration step fails or is missing from this build, or when the closing
compaction fails after the migration was saved; and `3` when the backup cannot be made, leaving the
database as it was.

If migrate refuses with a schema-fingerprint mismatch, the database structure
diverges from the canonical schema (e.g. a hand-added column or a different
type). Review the reported diff, then either re-run with `--force` to accept the
divergence (a backup is still taken), or restore the canonical schema by hand:
inside a transaction, rename the table aside, recreate it with the canonical
`CREATE TABLE` text, copy the rows back with an explicit column list, drop the
old table, recreate the indexes, and commit. Re-run migrate afterwards; all rows
are preserved.

## HTTP endpoints

| Endpoint           | Response                                     | Purpose        |
|--------------------|----------------------------------------------|----------------|
| `GET /`            | Embedded HTML dashboard                      | Browser        |
| `GET /api/current` | JSON: latest collected values + config       | Snapshot       |
| `GET /api/metrics` | JSON: history grouped into ~`points` buckets | Charts         |
| `GET /api/health`  | `{"status":"ok","version":"..."}`            | Liveness probe |
| `GET /stream`      | SSE: live push every `refresh` seconds       | Live updates   |

`/api/metrics` takes two query parameters, e.g. `GET /api/metrics?range=1d&points=480`:

- **`range`**: one of `[dashboard].ranges` (default `1d`, `7d`, `30d`, `90d`).
- **`points`**: optional; how many buckets to group the history into. The server caps it
  at `1440` (one point per minute over a 24h window, the design point of the tiered
  consolidation ladder; see [ADR-0005](docs/adr/0005-tiered-consolidation.md)) and
  defaults to `240` when omitted. The bundled dashboard computes it from the canvas
  width (1 point per 4 backing pixels, clamped to `[120, 1440]`).

## Systemd setup

Ready-to-use unit files are in [`contrib/systemd/`](contrib/systemd/). Both services run
under `DynamicUser=yes` with a strict sandbox (LockPersonality, MemoryDenyWriteExecute,
NoNewPrivileges, ProtectSystem strict, restricted syscall filter, etc.); see the files for
the full list.

Both read only `/etc/minimoni/config.toml`, and neither starts without it (`systemctl status`
reports the unmet condition), so create it first; each release ships `config.example.toml`:

```sh
sudo mkdir -p /etc/minimoni
sudo cp config.example.toml /etc/minimoni/config.toml
```

`StateDirectory=minimoni` creates `/var/lib/minimoni/`, which is also their working directory, so
a relative `db`, such as the default `./metrics.db`, lands there.

### Daemon mode

```sh
sudo cp contrib/systemd/minimoni.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now minimoni
```

### Oneshot mode (timer)

For scheduled collection without a persistent process:

```sh
sudo cp contrib/systemd/minimoni-collect.service /etc/systemd/system/
sudo cp contrib/systemd/minimoni-collect.timer   /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now minimoni-collect.timer
```

The timer fires every minute (`OnCalendar=*:0/1`) and runs the oneshot service. Adjust the
cadence by editing the `.timer` file.

To upgrade to a release that changes the database schema, see [Upgrading](#upgrading).

## Configuration

minimoni works with zero config. To customize, create `config.toml` in the working directory
(or pass `--config /path/to/config.toml`). Search order: `--config` flag -> `./config.toml` ->
`/etc/minimoni/config.toml` -> built-in defaults.

A value past its limit is never cut or dropped: the config fails to load, and the error names the
key and the limit.

- **String length**, in bytes: `listen` 63, `db` and `disk_path` 255, `title` 127, each `charts` or
  `cards` entry 15, each `ranges` entry 7, `ca_file` 255, `webhook` 511, `command` 255 and an
  alert's `name` 63.
- **No NUL**: a string or a key that holds a NUL (`\u0000`) fails the load rather than lose the text
  after it. The error names the string's key, or the key's table.
- **UTF-8**: a file that is not valid UTF-8 fails the load, and the error gives the line.
- **List size**: at most 16 `[[alert]]` blocks and 8 `ranges`.
- **Alerts are an array of tables**: each one starts with `[[alert]]`, and a single `[alert]` table
  is an error rather than no alerts. What they share goes in `[alerts]`.

### Collection

```toml
[collect]
db        = "/var/lib/minimoni/metrics.db"
interval  = 60
disk_path = "/"
# temp_scale    = "celsius" # "celsius" | "fahrenheit"
# temp_critical = 80        # in temp_scale; wins over the sensor's (default: sensor's, else 85 °C)
# net_max_speed = 300       # link ceiling in Mbit/s; wins over sysfs (default: sysfs, else 1000)
```

**`db`**: path to the SQLite database. Default: `./metrics.db`. For a persistent installation, use
`/var/lib/minimoni/metrics.db` (create the directory first). A new database is created readable by
its owner only, so another user needs `sudo` to read it, with `db info` for instance. One that every
user on the host can write is reported at startup, since any of them could change its data.

**`interval`**: how often to collect, in seconds (integer). Range: `1` to `3600`. Default: `60`.
Values below 1 abort with an error; values above 3600 emit a warning and clamp to 3600.
Lower intervals give finer granularity; higher intervals reduce database growth:

| Interval (s) | 90-day database |
|--------------|-----------------|
| `30`         | ~75 MB          |
| `60`         | ~25 MB          |
| `300`        | ~5 MB           |

**`disk_path`**: filesystem path passed to `statvfs()`. Default: `/`. To monitor a volume mounted at
`/data`, set `disk_path = "/data"`. It must exist when minimoni starts, or the config fails to load.
If it or `/proc` stops being readable later, `serve` logs it once and keeps running, storing no
sample until it recovers, and logs the recovery.

**`temp_scale`**: `"celsius"` (default) or `"fahrenheit"`: the scale of every temperature, on the
dashboard, in the `temp_*` alert thresholds and in `temp_critical`, so changing it changes what
those numbers mean. Any other value fails the load.

**`temp_critical`**: the critical trip point the temperature is measured against, in `temp_scale`.
It is the 100 % of the `temp_percent` alert and of the dashboard's `"%"` unit, and sets the
dashboard's colors: yellow from 80 % of it and red from 90 %, counted from the scale's zero. When
set, it wins over the one the sensor reports, which may mean something else: a Raspberry Pi 4, for
example, reports 110 °C, where the kernel shuts it down, but its firmware slows it down from 80 °C,
so `temp_critical = 80` measures against that. Unset, the sensor's applies, or 85 °C (185 °F) when
it reports none. It must be above 0 °C (32 °F) and at most 1000 °C (1832 °F); any other number
fails the load.

**`net_max_speed`**: the link ceiling in Mbit/s. It is the 100 % of the `net_rx_percent` and
`net_tx_percent` alerts and of the dashboard's net `"%"` units, and anchors its semaphore: yellow at
85% of it, red at 98%, both levels drawn on the chart once traffic reaches them. Set your real
ceiling, because sysfs reports the NIC and not the uplink behind it: a 1 GbE card on a 300 Mbit line
reads 1000, and every value then looks three times healthier than it is. With neither this key nor
sysfs, minimoni assumes 1 GbE.

The traffic and the sysfs speed are those of the physical interfaces, so what a bridge or a
container's veth passes on is not counted twice; with none physical, as in a container without the
host's network, those of every interface but `lo`. The speed is read again every `interval`.

### Server

```toml
[server]
listen         = "0.0.0.0:8080"
max_dashboards = 4
sse_keepalive  = 1
```

**`listen`**: address and port to bind. Use `0.0.0.0:8080` to accept from any interface, or
`127.0.0.1:8080` to restrict to localhost (e.g. when running minimoni behind a reverse proxy).

**`max_dashboards`**: how many dashboards may receive live updates at the same time. Each open
tab holds one server-sent-events connection for as long as it stays open, so this is the number
that matters in practice. Beyond it, `/stream` answers `503 Service Unavailable`: that tab still
loads the page and keeps retrying, it just does not update live, and every other route keeps
answering normally. Raising it costs memory in proportion: each extra dashboard adds a worker
thread, measured on a Pi 3B at ~13 kB idle and ~38 kB while queries are being served. Values below
`1` are rejected with an error. Values above `256` fall back to the default with a warning.
Range: 1-256.

**`sse_keepalive`**: how often (in seconds) a keepalive comment is sent over each SSE connection
between data pushes. Allows the server to detect a closed browser tab and free its thread without
waiting up to `refresh` seconds. Default: `1`. Valid range: `1` to `refresh - 1`. If set to a
value outside this range, keepalive is inactive (logged as a warning at startup) and thread
recovery falls back to the next data push.

### Dashboard

```toml
[dashboard]
title        = "My Server" # browser tab and header (default: the hostname)
theme        = "auto"      # "auto" | "light" | "dark"; "auto" follows OS preference
show_footer  = true        # show version footer (default: true)
refresh      = 30          # SSE push interval in seconds (default: 30)

ranges = ["1d", "7d", "30d", "90d"] # time range tabs; largest sets retention

charts = ["cpu_load", "cpu_usage", "memory", "swap", "swap_io", "disk", "temp", "net"]
cards  = ["cpu_load", "cpu_usage", "memory", "swap", "swap_io", "disk", "temp", "net", "uptime"]

cpu_load_card_unit     = "abs"  # status card: "%" | "abs" (% = normalized by core count)
cpu_load_chart_unit    = "abs"  # chart Y-axis: "%" | "abs"
memory_card_unit       = "%"    # status card: "%" | "auto"
memory_chart_unit      = "auto" # chart Y-axis: "%" | "auto"
swap_card_unit         = "%"    # status card: "%" | "auto"
swap_chart_unit        = "auto" # chart Y-axis: "%" | "auto"
swap_io_card_unit      = "bytes" # status card: "bytes" | "ram"
swap_io_chart_unit     = "bytes" # chart Y-axis: "bytes" | "ram"
disk_card_unit         = "%"    # status card: "%" | "auto"
disk_chart_unit        = "auto" # chart Y-axis: "%" | "auto"
temp_card_unit         = "degrees" # status card: "%" | "degrees"
temp_chart_unit        = "degrees" # chart Y-axis: "%" | "degrees"
net_card_unit          = "bytes" # status card: "%" | "bytes" | "bits"
net_chart_unit         = "bytes" # chart Y-axis: "%" | "bytes" | "bits"
uptime_unit            = "auto" # uptime display: "auto" | "h" | "d"
```

All keys are optional. The values above are the defaults, with three exceptions: `title` defaults
to the hostname, and `charts` and `cards` are unset by default, which shows every metric in the
order listed above.

**`title`**: browser tab text, dashboard header, and the host named in webhook alerts (`json`'s
`hostname` field, the `instance` label of `alertmanager` and `grafana`, the end of `text`'s line).
If omitted or empty, it is the hostname from `gethostname()`, or `minimoni` when there is none or,
with a warning, when it is not valid UTF-8.
Set it when several hosts share a hostname, such as `raspberrypi`, so their alerts tell them apart.

**`theme`**: when set to `"light"` or `"dark"`, the theme is fixed and the toggle button is
hidden. `"auto"` (default) follows the OS preference and shows the toggle.

**`charts`** and **`cards`** control visibility and order **in the dashboard UI**. When not set, all
metrics are shown in the default order. Set to `[]` to hide everything. Set to a list to show only
those metrics in the listed order, e.g. `charts = ["memory", "disk"]` shows only those two charts,
with Memory first. A name not in the example above (`uptime` is a card only) is reported at startup
and skipped; if none is left, the list counts as not set. The API follows the same lists:
`/api/current` and `/stream` send only the fields of the listed cards, `/api/metrics` only those of
the listed charts (plus each point's time). `/stream` sends the uptime only in each connection's
first message, and the dashboard keeps counting from it. Every metric is still collected and
available to alerts, and every chart's metrics are still stored.

**On a host without a temperature sensor or without swap**, those cards and charts are still shown
when `cards` and `charts` include them, as they do by default. The API sends `null` for them: the
card shows a dash and the chart stays empty.

**`refresh`**: how often the dashboard receives a live data push over SSE, in seconds. Must not
exceed `collect.interval`: a push more frequent than collection would send stale data and waste
bandwidth. If `refresh` is set higher than `interval`, minimoni clamps it to `interval` and logs
a warning. Default: `30`.

**`ranges`**: time range tabs shown in the dashboard, in the listed order. The **largest value
sets the retention period** (regardless of position): rows older than that are deleted after
each collect cycle. Units and per-unit caps: `m` (max 120), `h` (max 72), `d` (max 10 years).
Values shorter than `collect.interval` are skipped with a warning; if every value is invalid
or skipped, the daemon aborts at config load (instead of silently falling back to defaults).
Repeats and custom ordering are valid (e.g. `["4h", "2d", "45d", "2d"]` shows four tabs in
that order with 45-day retention). Sub-day ranges round up to 1 day for retention purposes
(prune granularity is days). Default: `["1d", "7d", "30d", "90d"]`.

**`cpu_load_card_unit`** / **`cpu_load_chart_unit`**: `"abs"` shows the load average as the kernel
reports it; `"%"` shows it as a percent of the CPUs online, counted again every `interval`. The
load counts the tasks waiting on disk or NFS as well as those running or ready to run, so a load
above the CPU count can be I/O with the CPUs idle. In a container, both the load and the CPU count
are the host's. The semaphore turns yellow at 0.75 per CPU and red at 1, the same in both units: 75
and 100 % in `"%"`. The card takes the color of the value it shows large, the other two their own.

**`memory_card_unit`** / **`memory_chart_unit`** / **`swap_card_unit`** / **`swap_chart_unit`** /
**`disk_card_unit`** / **`disk_chart_unit`**: `"%"` shows the share of capacity in use; `"auto"`
shows the amount itself. Each card key is independent of its chart key: a percentage card next to an
absolute chart is fine. Under `"auto"` the magnitude is not configurable, see **Automatic
magnitudes** below.

**`net_card_unit`** / **`net_chart_unit`**: `"%"` measures throughput against the link ceiling (see
`collect.net_max_speed`); `"bytes"` counts in KB/s, MB/s and GB/s, and `"bits"` in Kbps, Mbps and
Gbps, the form link speeds are usually quoted in. Bytes climb in steps of 1024, bits in steps of
1000, as each convention has it. As with memory, swap and disk, the magnitude itself is automatic.

**`swap_io_card_unit`** / **`swap_io_chart_unit`**: `"bytes"` counts what goes in and out of swap in
KB/s, MB/s and GB/s, with the magnitude picked automatically; `"ram"` shows it as % of the RAM per
minute, which reads the same on any host. It is not a share of a total: it passes 100 when the same
pages go back and forth. Both units draw the same line, the RAM being fixed. The semaphore turns
yellow at 1 % of the RAM per minute and red at 5 %, in either unit.

**`temp_card_unit`** / **`temp_chart_unit`**: `"degrees"` shows the temperature in
`collect.temp_scale`; `"%"` shows it as a percent of the critical trip point (see
`collect.temp_critical`), counted from the scale's zero, as the `temp_percent` alert does.

**Automatic magnitudes.** Under `"auto"`, `"bytes"` or `"bits"` you choose what is measured, never
the magnitude: the server picks that from the largest value in the window on screen, and a card and
its chart always read in the same one. It takes the smallest unit whose reading still fits the five
integer digits a card can display, so numbers stay whole (`1748 MB`, not `1.707 GB`), and it steps
up an order of magnitude early so a value arriving after the choice still fits. With nothing on
screen there is nothing to infer a unit from, and none is shown. Explicit magnitudes (`"mb"`,
`"gb"`, `"tb"`, `"kbps"`...) are not accepted: they warn at startup and fall back to the default.

The number of data points per chart is no longer a per-install setting: the dashboard
JS asks for what it can render, via the `points` query parameter on `/api/metrics`
(see [HTTP endpoints](#http-endpoints)). The server caps it at `1440`: one point per
minute over a 24h window, which is also the design point of the tiered consolidation
ladder (see [ADR-0005](docs/adr/0005-tiered-consolidation.md)), and defaults to `240`
if the parameter is missing.

### Alerts

Alerts are evaluated after every collect cycle. An alert sends `firing` when its condition starts
to hold and `resolved` when it stops, and nothing in between. Each `[[alert]]` block is one alert,
and `[alerts]` holds their defaults and the webhook TLS keys.

```toml
[alerts]
command  = "/usr/local/bin/notify.sh"  # execute this command when an alert fires or resolves
cooldown = "1h"                        # least time between two firings of an alert
format   = "grafana"                   # body: json (default), alertmanager, grafana, slack or text
# POST to this URL when an alert fires or resolves
webhook  = "https://ntfy.sh/my-server?template=grafana"

[[alert]]
when = "disk_available_percent < 10"   # metric, operator and number

[[alert]]
name    = "hot"                        # names it in logs and messages (default: the condition)
when    = "temp_degrees > 80"
webhook = ""                           # "" clears the default
```

Every alert needs `when` and a `command` or `webhook` (or both), its own or from `[alerts]`;
`cooldown`, `format` and `name` are optional. A `command`, `cooldown`, `format` or `webhook` in an
alert replaces the one in `[alerts]`, and an empty `command`, `cooldown` or `webhook` clears it.

`when` is a metric from the table below, an operator (`>`, `<`, `>=` or `<=`) and a threshold (a
plain decimal number, 0 or more, of at most 12 digits, up to 3 of them decimals) in the metric's own
unit; spaces around the operator are optional. An alert whose `name` is missing, empty or not a
string (which warns) is named after its condition, with one space on each side of the operator. Two
alerts with one name fail the load, since an alert's state is kept by name.

A missing or malformed `when`, an unknown metric or operator, `< 0` (it never holds), a `command` or
`webhook` that is not a string, a `format` other than `json`, `alertmanager`, `grafana`, `slack` or
`text`, or an entry that is not a table fails the load, and the error says which alert. So does any
unknown key in an alert or in `[alerts]`, such as `webhok`. `when` and `name` go only in an alert:
in `[alerts]` they fail the load.

**Available metrics** (any other name fails the load):

| Metric                   | Unit      | Description                                       |
|--------------------------|-----------|---------------------------------------------------|
| `load_1m`                | load avg  | 1-minute load average                             |
| `load_5m`                | load avg  | 5-minute load average                             |
| `load_15m`               | load avg  | 15-minute load average                            |
| `load_1m_percent`        | %         | 1-minute load as percent of the CPUs online       |
| `load_5m_percent`        | %         | 5-minute load as percent of the CPUs online       |
| `load_15m_percent`       | %         | 15-minute load as percent of the CPUs online      |
| `cpu_total_percent`      | %         | User, system and steal, I/O wait excluded         |
| `cpu_user_percent`       | %         | User-space CPU time, nice included                |
| `cpu_system_percent`     | %         | Kernel CPU time, interrupts included              |
| `cpu_steal_percent`      | %         | CPU time the hypervisor gave to other machines    |
| `mem_available_mb`       | MB        | Memory available without swapping                 |
| `mem_available_percent`  | %         | Available memory as percent of total              |
| `disk_available_gb`      | GB        | Disk space available to users other than root     |
| `disk_available_percent` | %         | Available disk space as percent of total          |
| `temp_degrees`           | °C or °F  | CPU temperature (skipped if no sensor is present) |
| `temp_percent`           | %         | Temperature as percent of the critical trip point |
| `net_rx_bps`             | bytes/s   | Receive throughput                                |
| `net_tx_bps`             | bytes/s   | Transmit throughput                               |
| `net_rx_percent`         | %         | Receive throughput as percent of link ceiling     |
| `net_tx_percent`         | %         | Transmit throughput as percent of link ceiling    |
| `uptime_seconds`         | s         | Seconds since boot, time suspended included       |
| `swap_free_mb`           | MB        | Free swap                                         |
| `swap_free_percent`      | %         | Free swap as percent of total                     |
| `swap_in_bps`            | bytes/s   | Swap I/O in, read back from swap                  |
| `swap_out_bps`           | bytes/s   | Swap I/O out, written to swap                     |
| `swap_in_ram`            | % RAM/min | Swap I/O in, in % of the RAM per minute           |
| `swap_out_ram`           | % RAM/min | Swap I/O out, in % of the RAM per minute          |

Thresholds are compared against the raw metric value, in the unit named by its suffix: `_mb` is
megabytes, `_gb` is gigabytes, `_percent` is a percentage, `_degrees` is degrees in
`collect.temp_scale`, `_bps` is bytes per second, `_ram` is swap I/O as a percent of the RAM per
minute (past 100 when the same pages go back and forth). `_bps`, `_ram`, `net_*_percent` and
`cpu_*_percent` are averages over the collect interval: a longer interval smooths out short bursts.
A threshold of 70 or 90 on any `cpu_*_percent` matches its yellow or red on the CPU Usage card.
`cpu_steal_percent` stays at 0 unless the hypervisor reports it (KVM, Xen and VMware can; Hyper-V
does not). `load_1m`, `load_5m` and `load_15m` are raw load averages, and `load_*_percent` are the
same averages as a percent of the CPUs online, so a threshold of 75 or 100 matches the load
semaphore's yellow or red (see `cpu_load_card_unit`); `uptime_seconds` is in seconds. `temp_percent`
counts from the scale's zero (0 °C or 0 °F) up to the critical trip point (see
`collect.temp_critical`). `net_rx_percent` and `net_tx_percent` are measured against the link
ceiling the dashboard's net semaphore uses (see `collect.net_max_speed`), so a threshold of 85 or 98
matches its yellow or its red.
Dashboard unit settings do not affect alert thresholds: alerts work from the database, never in the
dashboard's units. The `swap_*` metrics are skipped on a host without swap.

When `webhook` is set, minimoni sends a POST request whose body is the one `format` names. The
`json` body, below, is sent as `application/json`. `text` sends one line as `text/plain`, which an
ntfy topic URL shows as the message: `[firing] disk_available_percent 7.7 < 10 on my-server`, or
`[firing] hot: temp_degrees 81.5 > 80 on my-server` for an alert with `name = "hot"`. A resolve
reads `[resolved] disk_available_percent 12.3, no longer < 10 on my-server`. `slack` sends that line
as the body of a [Slack incoming webhook][sw], `{"text":"..."}`, with `&`, `<` and `>` written
`&amp;`, `&lt;` and `&gt;` as [Slack asks][se]. Google Chat and Mattermost incoming webhooks take it
too, and Discord's at its webhook URL plus `/slack`.

```json
{
    "alert":     "disk_available_percent < 10",
    "status":    "firing",
    "metric":    "disk_available_percent",
    "value":     7.7,
    "threshold": 10,
    "operator":  "<",
    "timestamp": "2000-01-01T00:00:00Z",
    "hostname":  "my-server"
}
```

`alert` is the alert's name, `status` is `firing` or `resolved`, `value` is the metric's value and
`timestamp` when it was collected, and `hostname` is the `title` (see Dashboard).

`alertmanager` sends the version 4 webhook body of Prometheus's Alertmanager
([`<webhook_config>`][am]), holding the one alert: its labels are `alertname` (the alert's name) and
`instance` (the host), and its `summary` annotation is `text`'s line without the leading `[firing]`
or `[resolved]`. Alertmanager sends this body to its receivers; neither Prometheus nor Alertmanager
takes it. Services with a Prometheus Alertmanager integration take it: Better Stack, Grafana IRM,
ilert, ntfy with `?template=alertmanager` in its topic URL, SIGNL4 and Zenduty; SIGNL4 closes the
alert on `resolved` only when its URL ends in
`?ExtIDParam=groupKey&ExtStatusParam=status&ResolvedStatus=resolved`. The body has no `severity`, so
the URL sets the priority: ntfy 2.32.0 or later reads its `priority` parameter as a template, and
`{{if eq .status "resolved"}}low{{else}}high{{end}}`, percent-encoded, sends `resolved` at low
priority. ntfy shows this body with a `Severity: <no value>` line; `grafana` looks better there.

`grafana` sends the body of a Grafana Alerting webhook contact point ([webhook notifier][gw]): the
`alertmanager` body with `version` `"1"` and Grafana's own fields, without `notification_reason`.
Its `message` is what the metric did (`temp_degrees 81.5 > 80`), its `state` `alerting` or `ok`, its
`title` the alert's name and the host (`hot on my-server`), and the alert's `values` hold the
metric's value. Grafana sends this body to its contact points and does not take it. ntfy with
`?template=grafana` in its topic URL and SIGNL4 show the title and the message, which SIGNL4 lacks
with `alertmanager`; Better Stack and Grafana IRM take it too. ntfy's `priority` and SIGNL4's URL
ending work as with `alertmanager`. ntfy's `alertmanager` and `grafana` templates need ntfy 2.14.0
or later.

Every format, the command's variables and the log write the threshold with the decimals written in
`when`, and the value with at most two decimals more, never with an exponent. The value is rounded,
and moved away from the threshold when rounding would make the two read as equal: 9.99993 against
`< 10` reads `9.99 < 10`. Only values from 0 to below 1e12 are checked; any other, such as a
temperature below 0 degrees, is skipped, and the log says so once until the value is back in range.

A webhook needs outbound HTTP access from the server. Connecting to one of the host's addresses, and
each wait for the reply, is given up after 5 s; after 10 s, DNS included, no new wait starts, so a
delivery can take up to 15 s, unless the DNS lookup alone takes longer: only the resolver's own
limits end it. A name or a `title` full of characters to escape can make a body too long to send.
The log reports both.

[am]: https://prometheus.io/docs/alerting/latest/configuration/#webhook_config
[gw]: https://grafana.com/docs/grafana/latest/alerting/configure-notifications/manage-contact-points/integrations/webhook-notifier/
[se]: https://docs.slack.dev/messaging/formatting-message-text/#escaping
[sw]: https://docs.slack.dev/messaging/sending-messages-using-incoming-webhooks/#posting_with_webhooks

When `command` is set, minimoni runs it through `/bin/sh -c` with its own user and privileges, on
`firing` and on `resolved` alike, and waits up to 10 s for it to exit, which delays the next collect
cycle. A command still running then is killed with its process group and counts as failed; what runs
as another user, through `sudo` or `doas`, can outlive the kill. What the command and the shell
print goes to the log. The command gets the alert only in these environment variables:

| Variable                   | Value                                        |
|----------------------------|----------------------------------------------|
| `MINIMONI_ALERT_METRIC`    | The metric, such as `disk_available_percent` |
| `MINIMONI_ALERT_NAME`      | The alert's name                             |
| `MINIMONI_ALERT_OPERATOR`  | `>`, `<`, `>=` or `<=`                       |
| `MINIMONI_ALERT_STATUS`    | `firing` or `resolved`                       |
| `MINIMONI_ALERT_THRESHOLD` | The condition's threshold                    |
| `MINIMONI_ALERT_VALUE`     | The metric's value                           |

A name can hold spaces, so a script quotes it: `"$MINIMONI_ALERT_NAME"`.

To try an alert, give it a condition that always holds and a command that saves what it gets, then
collect once:

```sh
mkdir -p /tmp/alert-test && cd /tmp/alert-test
cat > config.toml <<'EOF'
[collect]
db = "metrics.db"

[[alert]]
name    = "test"
when    = "load_1m >= 0"
command = "env | grep ^MINIMONI_ALERT_ | sort > alert.txt"
EOF
minimoni collect --config config.toml
cat alert.txt
```

```
alerts: firing 'test' (0.42 >= 0)
MINIMONI_ALERT_METRIC=load_1m
MINIMONI_ALERT_NAME=test
MINIMONI_ALERT_OPERATOR=>=
MINIMONI_ALERT_STATUS=firing
MINIMONI_ALERT_THRESHOLD=0
MINIMONI_ALERT_VALUE=0.42
```

Change `when` to `load_1m > 1000` and collect again: `alert.txt` then says `resolved`. Without
`name`, changing `when` would rename the alert, which resolves it with no message.

A message counts only when at least one of the alert's actions succeeds: a webhook that gets a 2xx
reply, or a command that exits 0. If none succeeds, the message is sent again on the next cycle. An
alert's state is stored in the database by its name (`alert_log` table) and survives restarts: an
alert whose condition stopped holding while minimoni was down sends `resolved` on the first cycle.
An alert whose metric has no value keeps its state, and a firing alert that leaves the config, or
is renamed, is resolved with no message.

`cooldown` is the least time between two firings of an alert, counted from the check that sent the
first: if its condition holds again sooner, the alert sends nothing until the cooldown ends, and
fires then if the condition still holds. `resolved` is never held back. `cooldown` takes a positive
whole number and a unit, `s`, `m`, `h` or `d` (`30s`, `90m`, `1d`), up to 10 years, or `""` for
none. Any other value is reported at startup, and the alert keeps the cooldown in `[alerts]`; with
none there, a condition that comes and goes sends a `firing` and a `resolved` each time. A resolved
firing older than the retention period (see `ranges`) is deleted with the metrics, so a longer
cooldown ends there.

#### Webhook TLS

```toml
[alerts]
ca_file              = "/etc/minimoni/ca.pem"
insecure_skip_verify = false
```

Both apply to every webhook: in an `[[alert]]` they fail the load. A `ca_file` that is not a string
fails the load too, and an `insecure_skip_verify` that is not a boolean warns and leaves
certificates verified.

minimoni verifies the certificate of every `https://` webhook: it must chain to a trusted CA, be
within its validity dates and name the URL's host. A webhook that fails any of these is not sent,
and the reason is logged.

**`ca_file`**: a PEM file with the CA certificates to trust (string). Default: unset, which uses the
host's CA store, looked up at the usual Linux paths. Set it when the endpoint's certificate comes
from a private CA, or on a system with no CA store, such as a minimal container image. For a
self-signed endpoint, it can be the endpoint's own certificate. A file that cannot be read, or that
holds no certificate, fails the load.

The certificate is matched against the host's DNS name, never against an IP address, so the URL
must name the host: `https://hooks.example.com/...`, not `https://192.0.2.10/...`.

**`insecure_skip_verify`**: deliver `https://` webhooks without checking the server's certificate
(boolean). Default: `false`. The payload is still encrypted in transit; what is missing is proof
that the endpoint is who it claims to be. It overrides `ca_file`, which is then ignored with a
warning.

An expired certificate is refused even with this set: the option drops the trust check, not the
validity dates.

### Public access

minimoni has no built-in authentication or TLS. **Do not expose it directly to the internet.**

The recommended setup is to bind minimoni to localhost and front it with a reverse proxy that
handles TLS and authentication:

```toml
# config.toml
[server]
listen = "127.0.0.1:8080"
```

Working configurations for **Caddy, nginx, Tailscale, Traefik, and Apache** are in
[`docs/reverse-proxy.md`](docs/reverse-proxy.md), including the per-proxy gotcha for
streaming the SSE live-update endpoint without buffering.

### Example configurations

**Minimal (Raspberry Pi or homelab):**

```toml
[collect]
db = "/var/lib/minimoni/metrics.db"
```

Omitting all other keys uses: port 8080, 1-minute interval, `/` filesystem, 90-day retention.

**VPS bound to localhost (behind nginx or Caddy):**

```toml
[server]
listen = "127.0.0.1:8080"
```

**Multiple alerts (disk, CPU load, and temperature):**

```toml
[alerts]
format  = "grafana"
webhook = "https://ntfy.sh/my-server?template=grafana"

[[alert]]
when     = "disk_available_percent < 15"
cooldown = "6h"

[[alert]]
when     = "load_5m_percent >= 100"
cooldown = "30m"

[[alert]]
name     = "overheating"
when     = "temp_degrees > 80"
webhook  = ""
command  = "/usr/local/bin/thermal-alert.sh"
cooldown = "15m"
```

See `config.example.toml` for a fully annotated reference.

## Vendored dependencies

All four compile directly into the binary; no runtime dependencies, no package manager.

| Library              | Version | Purpose                                 | License       |
|----------------------|---------|-----------------------------------------|---------------|
| [SQLite][SQLite]     | 3.53.3  | Single-file metric database             | Public domain |
| [civetweb][civetweb] | 1.16    | Embedded HTTP server, JSON API          | MIT           |
| [tomlc17][tomlc17]   | R261116 | TOML configuration parser               | MIT           |
| [BearSSL][BearSSL]   | 0.6     | TLS client for HTTPS webhook delivery   | MIT           |

[SQLite]: https://www.sqlite.org/
[civetweb]: https://github.com/civetweb/civetweb
[tomlc17]: https://github.com/cktan/tomlc17
[BearSSL]: https://bearssl.org/

## Architecture Decision Records

Significant technology choices are documented as ADRs in [`docs/adr/`](docs/adr/). Each
record captures the context, the alternatives considered, the decision made, and its
consequences, so future contributors understand not just what was chosen but why.

| ADR                                                | Decision                               |
|----------------------------------------------------|----------------------------------------|
| [0001](docs/adr/0001-sqlite.md)                    | SQLite as the metric store             |
| [0002](docs/adr/0002-civetweb.md)                  | civetweb as the HTTP server            |
| [0003](docs/adr/0003-tomlc17.md)                   | tomlc17 as the TOML parser             |
| [0004](docs/adr/0004-bearssl.md)                   | BearSSL for HTTPS webhook delivery     |
| [0005](docs/adr/0005-tiered-consolidation.md)      | Tiered write-time consolidation        |
| [0006](docs/adr/0006-minimoni-migrate.md)          | Separate minimoni-migrate binary       |
| [0007](docs/adr/0007-html-minification.md)         | Optional HTML minification             |
| [0008](docs/adr/0008-musl-static-pie.md)           | Static musl-PIE build toolchain        |
| [0009](docs/adr/0009-webhook-certificate-trust.md) | Certificate trust for webhook delivery |

## Roadmap

**v0.3.0 (Bellrock)**: swap and memory-pressure metrics to surface memory thrashing
before it shows up as unexplained load spikes.

## Contributing

Contributions are welcome. See [CONTRIBUTING.md](CONTRIBUTING.md) for build, style,
and commit conventions, and the [Code of Conduct](CODE_OF_CONDUCT.md).

To report a security issue privately, see [SECURITY.md](SECURITY.md) (please do not
open a public issue for vulnerabilities).

## License

GPL-3.0-or-later. See [LICENSE](LICENSE) for the full text.

[demo]: https://javier.beaumont.eus/minimoni/live/

<!-- Badge definitions. The URLs below exceed 100 columns; a URL cannot be wrapped. -->
[b-deps]: https://img.shields.io/badge/Dependencies-0-brightgreen
[b-size]: https://img.shields.io/badge/Binary-~1.2_MB-blue
[b-tests]: https://github.com/javierbeaumont/minimoni/actions/workflows/tests.yml/badge.svg
[w-tests]: https://github.com/javierbeaumont/minimoni/actions/workflows/tests.yml
[b-sec]: https://github.com/javierbeaumont/minimoni/actions/workflows/security-analysis.yml/badge.svg
[w-sec]: https://github.com/javierbeaumont/minimoni/actions/workflows/security-analysis.yml
[b-rel]: https://img.shields.io/github/v/release/javierbeaumont/minimoni?label=Release
[rel]: https://github.com/javierbeaumont/minimoni/releases/latest
[b-lic]: https://img.shields.io/badge/License-GPLv3-blue
[lic]: https://github.com/javierbeaumont/minimoni/blob/main/LICENSE
