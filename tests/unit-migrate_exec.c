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

/* Unit tests for src/migrate/exec.c without a child process: pipe, fcntl, fork and waitpid are
 * faked. */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "runner.h"

/* --- The system call seam --- */

#define CHILD_PID 4242

/* Wait statuses as Linux encodes them. */
#define EXITED(code) ((code) << 8)
#define KILLED(signal_number) (signal_number)

static int         g_pipes_left; /* pipes made before one fails */
static int         g_fds[6];     /* every descriptor fake_pipe made */
static size_t      g_fd_count;
static int         g_fcntl_fails;
static const char *g_child_stdout;
static const char *g_child_stderr; /* NULL: fork fails */
static int         g_exec_errno;   /* 0: exec succeeds */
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

static pid_t fake_waitpid(pid_t pid, int *status, int options)
{
    g_waits++;

    if (g_wait_status < 0 || pid != CHILD_PID || options != 0) {
        errno = ECHILD;
        return -1;
    }

    *status = g_wait_status;

    return pid;
}

#define fcntl fake_fcntl
#define fork fake_fork
#define pipe fake_pipe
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

/* migrate_exec returns `want_result`, captures only `want_stderr` and closes every pipe. */
static int ends_with(int want_result, const char *want_stderr)
{
    char stdout_text[64] = "stale";
    char stderr_text[STDERR_SIZE] = "stale";
    alarm(20);
    int result = migrate_exec("minimoni", "db", "SELECT 1", NULL, stdout_text, sizeof(stdout_text),
                              stderr_text);
    alarm(0);

    return result == want_result && stdout_text[0] == '\0' &&
           strcmp(stderr_text, want_stderr) == 0 && all_closed();
}

/* --- Tests --- */

static int fails_after(int pipes)
{
    fresh();
    g_pipes_left = pipes;

    return ends_with(-1, "") ? 0 : 1;
}

static int test_fails_when_the_first_pipe_fails(void) { return fails_after(0); }

static int test_fails_when_the_second_pipe_fails(void) { return fails_after(1); }

static int test_fails_when_the_third_pipe_fails(void) { return fails_after(2); }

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

static int test_fails_when_fcntl_fails(void)
{
    fresh();
    g_fcntl_fails = 1;

    return ends_with(-1, "") ? 0 : 1;
}

static int test_fails_when_fork_fails(void)
{
    fresh();
    g_child_stderr = NULL;

    return ends_with(-1, "") ? 0 : 1;
}

/* The child is still waited for. */
static int test_returns_minus_2_when_exec_fails(void)
{
    fresh();
    g_exec_errno = ENOENT;
    g_wait_status = EXITED(127);

    return ends_with(-2, "") && g_waits == 1 ? 0 : 1;
}

static int test_returns_minus_2_when_exec_and_waitpid_fail(void)
{
    fresh();
    g_exec_errno = ENOENT;
    g_wait_status = -1;

    return ends_with(-2, "") && g_waits == 1 ? 0 : 1;
}

static int test_returns_127_from_a_program_that_ran(void)
{
    fresh();
    g_child_stderr = "oops\n";
    g_wait_status = EXITED(127);

    return ends_with(127, "oops\n") ? 0 : 1;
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

static int test_fails_when_waitpid_fails(void)
{
    fresh();
    g_wait_status = -1;

    return ends_with(-1, "") ? 0 : 1;
}

static int test_returns_minus_3_when_a_signal_kills_the_child(void)
{
    fresh();
    g_wait_status = KILLED(SIGKILL);

    return ends_with(-3, "") ? 0 : 1;
}

/* --- Runner --- */

static const struct test ALL_TESTS[] = {
    T(fails_when_the_first_pipe_fails),
    T(fails_when_the_second_pipe_fails),
    T(fails_when_the_third_pipe_fails),
    T(closes_a_pipe_end_on_descriptor_0),
    T(fails_when_fcntl_fails),
    T(fails_when_fork_fails),
    T(returns_minus_2_when_exec_fails),
    T(returns_minus_2_when_exec_and_waitpid_fail),
    T(returns_127_from_a_program_that_ran),
    T(cuts_a_long_stdout),
    T(fails_when_waitpid_fails),
    T(returns_minus_3_when_a_signal_kills_the_child),
};

int main(void)
{
    signal(SIGALRM, hung);

    return run_tests(ALL_TESTS, sizeof(ALL_TESTS) / sizeof(ALL_TESTS[0]));
}
