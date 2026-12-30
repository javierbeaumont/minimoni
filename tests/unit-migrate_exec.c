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

/* Unit tests for src/migrate/exec.c with faked system calls and no child process. */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "runner.h"

/* --- The system call seam --- */

#define CHILD_PID 4242

/* Wait statuses as Linux encodes them. */
#define EXITED(code) ((code) << 8)
#define DUMPED(signal_number) ((signal_number) | 0x80)

static int         g_pipes_left; /* pipes made before one fails */
static int         g_fds[6];     /* every descriptor fake_pipe made */
static size_t      g_fd_count;
static int         g_fcntl_fails;
static const char *g_child_stdout;
static const char *g_child_stderr; /* NULL: fork fails */
static int         g_exec_errno;   /* 0: exec succeeds */
static int         g_failing_pipe; /* index in g_fds of the read end that fails */
static int         g_poll_errno;   /* for the next poll; 0: it succeeds */
static int         g_read_errno;   /* the same for the last read of g_failing_pipe */
static int         g_wait_status;  /* -1: waitpid fails */
static int         g_waits;        /* calls to waitpid */

static int all_closed(void)
{
    for (size_t i = 0; i < g_fd_count; i++) {
        if (fcntl(g_fds[i], F_GETFD) >= 0 || errno != EBADF)
            return 0;
    }

    return 1;
}

static int fake_pipe(int fds[2])
{
    if (g_pipes_left == 0) {
        errno = EMFILE;
        return -1;
    }

    if (pipe(fds) != 0)
        return -1;

    g_pipes_left--;
    g_fds[g_fd_count++] = fds[0];
    g_fds[g_fd_count++] = fds[1];

    return 0;
}

static int fake_fcntl(int fd, int cmd, int arg)
{
    if (g_fcntl_fails) {
        errno = EINVAL;
        return -1;
    }

    return fcntl(fd, cmd, arg);
}

static pid_t fake_fork(void)
{
    if (!g_child_stderr) {
        errno = EAGAIN;
        return -1;
    }

    /* The write ends of migrate_exec's stdout_pipe, stderr_pipe and exec_pipe, in that order. */
    if (write(g_fds[1], g_child_stdout, strlen(g_child_stdout)) < 0)
        return -1;

    if (write(g_fds[3], g_child_stderr, strlen(g_child_stderr)) < 0)
        return -1;

    if (g_exec_errno && write(g_fds[5], &g_exec_errno, sizeof(g_exec_errno)) < 0)
        return -1;

    return CHILD_PID;
}

static int fake_poll(struct pollfd *fds, nfds_t count, int timeout)
{
    if (g_poll_errno) {
        errno = g_poll_errno;
        g_poll_errno = 0;

        return -1;
    }

    return poll(fds, count, timeout);
}

/* Short reads, each long enough for exec_pipe's errno. */
static ssize_t fake_read(int fd, void *buffer, size_t size)
{
    ssize_t got = read(fd, buffer, size < 4 ? size : 4);

    if (got == 0 && g_read_errno && fd == g_fds[g_failing_pipe]) {
        errno = g_read_errno;
        g_read_errno = 0;

        return -1;
    }

    return got;
}

static pid_t fake_waitpid(pid_t pid, int *status, int options)
{
    g_waits++;

    if (g_wait_status < 0 || pid != CHILD_PID || options != 0) {
        errno = ECHILD;
        return -1;
    }

    *status = g_wait_status;
    errno = 0; /* no longer the one an earlier call set */

    return pid;
}

#define fcntl fake_fcntl
#define fork fake_fork
#define pipe fake_pipe
#define poll fake_poll
#define read fake_read
#define waitpid fake_waitpid

#include "../src/migrate/exec.c"

/* --- Test infrastructure --- */

/* Resets the seam: every call succeeds and the program exits 0. */
static void fresh(void)
{
    g_pipes_left = 3;
    g_fd_count = 0;
    g_fcntl_fails = 0;
    g_child_stdout = "";
    g_child_stderr = "";
    g_exec_errno = 0;
    g_failing_pipe = 0;
    g_poll_errno = 0;
    g_read_errno = 0;
    g_wait_status = 0;
    g_waits = 0;
}

/* A hang ends the run with a reason. */
static void hung(int signal_number)
{
    (void)signal_number;
    static const char msg[] = "  migrate_exec did not return within 20 s\n";
    write(STDERR_FILENO, msg, sizeof(msg) - 1);
    _exit(1);
}

/* migrate_exec gives `want_result`, g_child_stdout and `want_stderr`, and closes every pipe. */
static int ends_with(int want_result, const char *want_stderr)
{
    char stdout_text[8] = "stale";
    char stderr_text[STDERR_SIZE];
    memset(stderr_text, 'x', sizeof(stderr_text));
    alarm(20);
    int result = migrate_exec("minimoni", "db", "SELECT 1", NULL, stdout_text, sizeof(stdout_text),
                              stderr_text);
    alarm(0);

    return result == want_result && strcmp(stdout_text, g_child_stdout) == 0 &&
           strcmp(stderr_text, want_stderr) == 0 && all_closed();
}

/* --- Tests: migrate_exec --- */

static int fails_after(int pipes)
{
    char want[256];
    snprintf(want, sizeof(want), "migrate: 'minimoni' not run: %s\n", strerror(EMFILE));
    fresh();
    g_pipes_left = pipes;

    return ends_with(-1, want) ? 0 : 1;
}

static int test_reports_why_the_first_pipe_failed(void) { return fails_after(0); }

static int test_reports_why_the_second_pipe_failed(void) { return fails_after(1); }

static int test_reports_why_the_third_pipe_failed(void) { return fails_after(2); }

/* With stdin closed, the first pipe takes descriptor 0. */
static int test_closes_a_pipe_end_on_descriptor_0(void)
{
    int saved_stdin = dup(STDIN_FILENO);
    close(STDIN_FILENO);
    int failed = fails_after(1) || g_fds[0] != STDIN_FILENO;

    if (saved_stdin >= 0) {
        dup2(saved_stdin, STDIN_FILENO);
        close(saved_stdin);
    }

    return failed;
}

static int test_reports_why_fcntl_failed(void)
{
    char want[256];
    snprintf(want, sizeof(want), "migrate: 'minimoni' not run: %s\n", strerror(EINVAL));
    fresh();
    g_fcntl_fails = 1;

    return ends_with(-1, want) ? 0 : 1;
}

static int test_reports_why_fork_failed(void)
{
    char want[256];
    snprintf(want, sizeof(want), "migrate: 'minimoni' not run: %s\n", strerror(EAGAIN));
    fresh();
    g_child_stderr = NULL;

    return ends_with(-1, want) ? 0 : 1;
}

/* The child is still waited for. */
static int test_reports_why_exec_failed(void)
{
    char want[256];
    snprintf(want, sizeof(want), "migrate: 'minimoni' not run: %s\n", strerror(ENOENT));
    fresh();
    g_exec_errno = ENOENT;
    g_wait_status = EXITED(127);

    return ends_with(-2, want) && g_waits == 1 ? 0 : 1;
}

static int test_reports_why_exec_failed_whatever_else_fails(void)
{
    char want[256];
    snprintf(want, sizeof(want), "migrate: 'minimoni' not run: %s\n", strerror(ENOENT));
    fresh();
    g_exec_errno = ENOENT;
    g_poll_errno = ENOMEM;
    g_wait_status = -1;

    return ends_with(-2, want) && g_waits == 1 ? 0 : 1;
}

static int test_returns_127_from_a_program_that_ran(void)
{
    fresh();
    g_child_stderr = "oops\n";
    g_wait_status = EXITED(127);

    return ends_with(127, "oops\n") ? 0 : 1;
}

/* A program still writing when its pipes close dies of SIGPIPE. */
static int test_reports_why_poll_failed(void)
{
    char want[256];
    snprintf(want, sizeof(want), "migrate: the output of 'minimoni' could not be read: %s\n",
             strerror(ENOMEM));
    fresh();
    g_child_stderr = "oops\n";
    g_poll_errno = ENOMEM;
    g_wait_status = SIGPIPE;

    return ends_with(-4, want) && g_waits == 1 ? 0 : 1;
}

static int test_reads_on_after_an_interrupted_poll(void)
{
    fresh();
    g_child_stderr = "oops\n";
    g_poll_errno = EINTR;

    return ends_with(0, "oops\n") ? 0 : 1;
}

/* The program exits 0, but its output may not be whole. */
static int test_reports_why_a_read_failed(void)
{
    char want[256];
    snprintf(want, sizeof(want), "oops\nmigrate: the output of 'minimoni' could not be read: %s\n",
             strerror(EIO));
    int ok = 1;

    /* stdout_pipe, then stderr_pipe. */
    for (int failing_pipe = 0; failing_pipe <= 2; failing_pipe += 2) {
        fresh();
        g_child_stdout = "row\n";
        g_child_stderr = "oops";
        g_failing_pipe = failing_pipe;
        g_read_errno = EIO;

        ok = ok && ends_with(-4, want) && g_waits == 1;
    }

    return ok ? 0 : 1;
}

static int test_cuts_a_long_stdout(void)
{
    char stdout_text[8];
    char stderr_text[STDERR_SIZE];
    fresh();
    g_child_stdout = "123456789";
    alarm(20);
    int result = migrate_exec("minimoni", "db", "SELECT 1", NULL, stdout_text, sizeof(stdout_text),
                              stderr_text);
    alarm(0);

    return result == 0 && strcmp(stdout_text, "1234567") == 0 && all_closed() ? 0 : 1;
}

static int test_reports_why_waitpid_failed(void)
{
    char want[256];
    snprintf(want, sizeof(want), "oops\nmigrate: 'minimoni' could not be waited for: %s\n",
             strerror(ECHILD));
    fresh();
    g_child_stderr = "oops\n";
    g_wait_status = -1;

    return ends_with(-4, want) ? 0 : 1;
}

static int test_reports_the_signal_that_killed_the_child(void)
{
    fresh();
    g_child_stderr = "oops\n";
    g_wait_status = DUMPED(SIGSEGV);

    return ends_with(-3, "oops\nmigrate: 'minimoni' killed by signal 11\n") ? 0 : 1;
}

/* --- Tests: report --- */

#define REASON "migrate: 'minimoni' killed by signal 9\n"

/* report() turns `before` into `want`. */
static int report_gives(const char *before, const char *want)
{
    char text[STDERR_SIZE];
    snprintf(text, sizeof(text), "%s", before);
    report(text, strlen(text), "%s", REASON);

    return strcmp(text, want) == 0;
}

static int test_report_puts_the_reason_on_a_line_of_its_own(void)
{
    return report_gives("x", "x\n" REASON) ? 0 : 1;
}

static int test_report_adds_no_blank_line(void)
{
    return report_gives("oops\n", "oops\n" REASON) ? 0 : 1;
}

/* With the longest path and any errno, the longest reason stays whole after 128 bytes of text. */
static int test_report_cuts_the_text_to_fit_the_reason(void)
{
    char path[MAX_PATH_LEN + 1];
    char before[STDERR_SIZE];
    memset(path, 'p', sizeof(path) - 1);
    path[sizeof(path) - 1] = '\0';
    memset(before, 'x', sizeof(before) - 1);
    before[sizeof(before) - 1] = '\0';

    for (int number = 1; number <= EHWPOISON; number++) {
        char text[STDERR_SIZE];
        char want[STDERR_SIZE * 2];
        memcpy(text, before, sizeof(text));
        report(text, strlen(text), "migrate: the output of '%s' could not be read: %s\n", path,
               strerror(number));
        snprintf(want, sizeof(want), "%.128s\nmigrate: the output of '%s' could not be read: %s\n",
                 before, path, strerror(number));

        if (strcmp(text, want) != 0)
            return 1;
    }

    return 0;
}

/* --- Runner --- */

static const struct test ALL_TESTS[] = {
    /* migrate_exec */
    T(reports_why_the_first_pipe_failed),
    T(reports_why_the_second_pipe_failed),
    T(reports_why_the_third_pipe_failed),
    T(closes_a_pipe_end_on_descriptor_0),
    T(reports_why_fcntl_failed),
    T(reports_why_fork_failed),
    T(reports_why_exec_failed),
    T(reports_why_exec_failed_whatever_else_fails),
    T(returns_127_from_a_program_that_ran),
    T(reports_why_poll_failed),
    T(reads_on_after_an_interrupted_poll),
    T(reports_why_a_read_failed),
    T(cuts_a_long_stdout),
    T(reports_why_waitpid_failed),
    T(reports_the_signal_that_killed_the_child),
    /* report */
    T(report_puts_the_reason_on_a_line_of_its_own),
    T(report_adds_no_blank_line),
    T(report_cuts_the_text_to_fit_the_reason),
};

int main(void)
{
    signal(SIGALRM, hung);

    return run_tests(ALL_TESTS, sizeof(ALL_TESTS) / sizeof(ALL_TESTS[0]));
}
