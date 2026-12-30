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

/* Integration tests for src/migrate/exec.c with a real child process standing in for minimoni:
 * what migrate_exec does with the pipes it opens, and what it reports about the child. */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "runner.h"

#include "../src/migrate/exec.c"

static char g_child[64];

/* Where hung() writes: a copy of stderr, since a test closes 2. */
static int g_stderr = -1;

/* Write the shell script migrate_exec runs in minimoni's place. Returns 0, or -1. */
static int write_child(const char *body)
{
    FILE *f = fopen(g_child, "w");
    if (!f)
        return -1;
    fprintf(f, "#!/bin/sh\n%s\n", body);
    fclose(f);

    return chmod(g_child, 0700);
}

/* This process's descriptors below 64 that survive exec, as a bit set. */
static uint64_t inheritable_fds(void)
{
    uint64_t fds = 0;

    for (int fd = 0; fd < 64; fd++) {
        int flags = fcntl(fd, F_GETFD);

        if (flags >= 0 && !(flags & FD_CLOEXEC))
            fds |= UINT64_C(1) << fd;
    }

    return fds;
}

/* A hang ends the run with a reason. */
static void hung(int signal_number)
{
    (void)signal_number;
    static const char msg[] = "  migrate_exec did not return within 20 s\n";
    write(g_stderr, msg, sizeof(msg) - 1);
    _exit(1);
}

/* The child fills the stderr pipe while its stdout stays open: both pipes are read at once, so
 * neither side waits on the other. 128 KiB is twice the default Linux pipe capacity. */
static int test_reads_both_pipes_at_once(void)
{
    if (write_child("echo row\nhead -c 131072 /dev/zero | tr '\\000' x >&2\nexit 1") != 0)
        return 1;

    char stdout_text[64];
    char stderr_text[STDERR_SIZE];
    alarm(20);
    int result = migrate_exec(g_child, "db", "SELECT 1", NULL, stdout_text, sizeof(stdout_text),
                              stderr_text);
    alarm(0);

    return result == 1 && strcmp(stdout_text, "row\n") == 0 &&
                   strlen(stderr_text) == sizeof(stderr_text) - 1 && stderr_text[0] == 'x'
               ? 0
               : 1;
}

/* A child that fills the stdout pipe blocks until migrate_exec reads it. */
static int test_reads_the_stdout_it_drops(void)
{
    if (write_child("head -c 131072 /dev/zero\nexit 1") != 0)
        return 1;

    char stderr_text[STDERR_SIZE];
    alarm(20);
    int result = migrate_exec(g_child, "db", "SELECT 1", NULL, NULL, 0, stderr_text);
    alarm(0);

    return result == 1 && stderr_text[0] == '\0' ? 0 : 1;
}

/* Returns 0 if the program's stderr is captured and its descriptors below 64 are this process's
 * inheritable ones, the pipes on 1 and 2, and the lowest free one, which ls opens to list them. */
static int check_program_fds(void)
{
    if (write_child("echo oops >&2\nexec ls /proc/self/fd") != 0)
        return 1;

    uint64_t want =
        inheritable_fds() | (UINT64_C(1) << STDOUT_FILENO) | (UINT64_C(1) << STDERR_FILENO);
    want |= want + 1;

    char stdout_text[4096];
    char stderr_text[STDERR_SIZE];
    alarm(20);
    int result = migrate_exec(g_child, "db", "SELECT 1", NULL, stdout_text, sizeof(stdout_text),
                              stderr_text);
    alarm(0);

    uint64_t seen = 0;
    for (char *line = strtok(stdout_text, "\n"); line; line = strtok(NULL, "\n")) {
        char *end;
        long  fd = strtol(line, &end, 10);

        if (*end || fd < 0)
            return 1;

        if (fd < 64)
            seen |= UINT64_C(1) << fd;
    }

    return result == 0 && seen == want && strcmp(stderr_text, "oops\n") == 0 ? 0 : 1;
}

/* With descriptors 0 to 2 open or closed in every combination: pipe() hands out the closed ones. */
static int test_gives_the_program_only_its_pipe_ends(void)
{
    int saved[3];
    int failed = 0;

    for (int fd = 0; fd < 3; fd++) {
        saved[fd] = fcntl(fd, F_DUPFD_CLOEXEC, 10);

        if (saved[fd] < 0) {
            printf("descriptor %d not saved: %s\n", fd, strerror(errno));
            return 1;
        }
    }

    for (int closed = 0; closed < 8 && !failed; closed++) {
        for (int fd = 0; fd < 3; fd++) {
            if (closed & (1 << fd))
                close(fd);
        }

        failed = check_program_fds();

        for (int fd = 0; fd < 3; fd++) {
            if (closed & (1 << fd))
                dup2(saved[fd], fd);
        }

        if (failed)
            printf("closed descriptors, as a bit set: %d. ", closed);
    }

    for (int fd = 0; fd < 3; fd++)
        close(saved[fd]);

    return failed;
}

/* A child that outlived its failed exec would print the rest of this suite into stdout_text. */
static int test_reports_why_exec_failed(void)
{
    const char *missing = "/nonexistent/minimoni";
    char        stdout_text[64];
    char        stderr_text[STDERR_SIZE];
    char        want[256];
    alarm(20);
    int result = migrate_exec(missing, "db", "SELECT 1", NULL, stdout_text, sizeof(stdout_text),
                              stderr_text);
    alarm(0);
    snprintf(want, sizeof(want), "migrate: '%s' not run: %s\n", missing, strerror(ENOENT));

    return result == -2 && stdout_text[0] == '\0' && strcmp(stderr_text, want) == 0 ? 0 : 1;
}

/* A shell exits 127 for a command it cannot find. */
static int test_returns_127_from_a_program_that_ran(void)
{
    if (write_child("exit 127") != 0)
        return 1;

    char stdout_text[64];
    char stderr_text[STDERR_SIZE];
    alarm(20);
    int result = migrate_exec(g_child, "db", "SELECT 1", NULL, stdout_text, sizeof(stdout_text),
                              stderr_text);
    alarm(0);

    return result == 127 ? 0 : 1;
}

/* With SIGCHLD ignored, the kernel reaps the child before waitpid can. */
static int test_reports_why_waitpid_failed(void)
{
    if (write_child("echo oops >&2") != 0)
        return 1;

    char stdout_text[64];
    char stderr_text[STDERR_SIZE];
    char want[256];
    signal(SIGCHLD, SIG_IGN);
    alarm(20);
    int result = migrate_exec(g_child, "db", "SELECT 1", NULL, stdout_text, sizeof(stdout_text),
                              stderr_text);
    alarm(0);
    signal(SIGCHLD, SIG_DFL);
    snprintf(want, sizeof(want), "oops\nmigrate: '%s' could not be waited for: %s\n", g_child,
             strerror(ECHILD));

    return result == -4 && strcmp(stderr_text, want) == 0 ? 0 : 1;
}

static int test_reports_the_signal_that_killed_the_child(void)
{
    if (write_child("echo oops >&2\nkill -KILL $$") != 0)
        return 1;

    char stdout_text[64];
    char stderr_text[STDERR_SIZE];
    char want[256];
    alarm(20);
    int result = migrate_exec(g_child, "db", "SELECT 1", NULL, stdout_text, sizeof(stdout_text),
                              stderr_text);
    alarm(0);
    snprintf(want, sizeof(want), "oops\nmigrate: '%s' killed by signal %d\n", g_child, SIGKILL);

    return result == -3 && strcmp(stderr_text, want) == 0 ? 0 : 1;
}

/* --- Runner --- */

static const struct test ALL_TESTS[] = {
    T(reads_both_pipes_at_once),
    T(reads_the_stdout_it_drops),
    T(gives_the_program_only_its_pipe_ends),
    T(reports_why_exec_failed),
    T(returns_127_from_a_program_that_ran),
    T(reports_why_waitpid_failed),
    T(reports_the_signal_that_killed_the_child),
};

int main(void)
{
    snprintf(g_child, sizeof(g_child), "/tmp/minimoni-int-migrate-%d.sh", getpid());
    g_stderr = fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, 10);

    if (g_stderr < 0)
        fail("stderr not saved");

    signal(SIGALRM, hung);

    int result = run_tests(ALL_TESTS, sizeof(ALL_TESTS) / sizeof(ALL_TESTS[0]));
    unlink(g_child);

    return result;
}
