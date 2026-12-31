# Contributing to minimoni

Thanks for considering a contribution.

## Scope

The project's core constraint is **zero runtime dependencies and minimal
resource use** on systems as small as a Raspberry Pi Zero 2 W. Any change that
adds a runtime dependency, a build dependency that isn't already vendored,
or a non-trivial RSS / binary-size increase will be rejected.

Feature requests outside the current scope are unlikely to be merged
regardless of quality. Open an issue first to discuss fit before sending
a non-trivial PR.

## Reporting bugs

Use the GitHub issue templates. Include `minimoni --version`, your OS, and
the config (with secrets redacted).

For security-sensitive issues, see [SECURITY.md](SECURITY.md).

## Pull requests

- Discuss in an issue before sending non-trivial PRs.
- Keep commits small and focused. Format: `<module>: <imperative>` subject;
  keep the body minimal: subject-only unless it adds what the diff doesn't show.
- Code must compile cleanly with `-Wall -Wextra` (`make`) and pass `make test` (unit, integration
  and end to end).
- New functionality with testable logic should come with a test: add it under `tests/` so it runs as
  part of `make test`.
- Follow the existing K&R/Linux style (4-space indent, 100-col limit). A `.clang-format` is
  provided. In C, keep each printed line in one string, even past the limit, so `grep` finds it.
- Sign your commits if possible (`git commit -S`).

## Building and testing

```sh
make embed   # bundle dashboard into build/embed.h
make         # development build (-O2)
make release # release build (-Os -flto, stripped)
make test    # all tests (unit, integration, end to end) in Docker
```

The filename prefix says which tier a suite belongs to. A `unit-*` suite links no vendored code. An
`integration-*` suite wires real components together in process. An `e2e-*` suite drives the built
binary, with real ports and real peers.

These files under `tests/` are not a test tier, so they take no prefix:

- `capture.h`: how a suite reads what the code logs.
- `config-helpers.h`: the fixtures the config suites share.
- `contract-units.c`: the reference values the JS mirror of `src/units.c` is checked against.
- `embed.h`: a stand-in for the generated dashboard bundle.
- `ignore-sigchld.c`: a launcher that runs a program with SIGCHLD ignored.
- `mirror-consolidate.sh`: a check that two copies of one function, duplicated on purpose, match.
- `runner.h`: the harness the C suites share.

Some checks run before each release rather than on every push, and a failure blocks it; run them
by hand after changing what they cover. The source builds on Fedora 44 and Ubuntu 26.04 run
`make release`, check the binaries are PIE (static with musl, dynamic with glibc), then run the
`e2e-*` suites. All of them run in Docker:

```sh
make check-glibc   # source builds with the system gcc and glibc
make check-musl    # source builds with musl (CC=musl-gcc)
make check-systemd # contrib/systemd under systemd, in a privileged container
```

For release-equivalent binaries identical to the published ones, use the
Alpine Docker target:

```sh
make release-linux
```

## Linting

Formatting and static checks run through [pre-commit](https://pre-commit.com), which
[uv](https://docs.astral.sh/uv/) installs at its locked version. Install the hooks once and they run
on every commit and push, clang-tidy only on push:

```sh
make hooks
```

After `tools/pre-commit/uv.lock` changes, `make lint` updates pre-commit.

To run the checks on demand:

```sh
make check-secrets   # secrets in the branch's history
make lint            # codespell, eslint, format, shellcheck, ...
make tidy            # clang-tidy over src/ in Docker
```

## Continuous integration

Every push and pull request to `main` runs three workflows: **Lint and static
analysis** (the pre-commit checks above), **Tests** (`make test`), and **Security
analysis** (CodeQL). A fourth, **Supply-chain analysis** (OpenSSF Scorecard),
runs on pushes to `main` and weekly to score the repository's security posture.

## Vendored dependencies

The dependencies (SQLite, civetweb, tomlc17, BearSSL) are vendored as source
under `vendor/` and compiled into the binary. After bumping a vendored copy,
regenerate the SBOM so it stays in sync:

```sh
node tools/gen-sbom.js > sbom.cdx.json
```

SQLite and civetweb versions are read from their headers automatically; update
the pinned `tomlc17` / `bearssl` versions in `tools/gen-sbom.js` when those
change. A `sbom-sync` pre-commit hook (and CI) fails if `sbom.cdx.json` drifts.

The license of every file is declared in `REUSE.toml` ([REUSE](https://reuse.software)), and a
`reuse` pre-commit hook (and CI) checks it. A new vendored file needs its own entry there, with its
license and copyright, and its license text in `LICENSES/`. A new file of our own needs nothing
there, since the default entry covers it; the `insert-license` hook adds the notice from
`tools/license-header.txt` to it.

## Dashboard development

To iterate on `dashboard/` without recompiling, run the mock dev server. It
serves the dashboard files directly (no build needed):

```sh
node tools/devserver/             # http://localhost:9090
```

It serves `dashboard/index.html` with mocked metrics, taking the presentation
settings (units, theme, charts/cards, etc.) from a real minimoni config so unit
and layout changes show on reload.

Full options:

```
node tools/devserver/ [port] [config] [--scenario {normal,warn,critical,cycle}] [-v]
```

`--scenario` drives the values so the warning/critical states can be exercised:
`cycle` (default) sweeps good -> warning -> critical over time; `warn` and
`critical` pin a band; `normal` stays healthy. `-v` logs every request.
