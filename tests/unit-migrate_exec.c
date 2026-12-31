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

static FILE *g_report;      /* where stderr goes while migrate_exec runs */
static int   g_stderr = -1; /* a copy of stderr */

/* A hang ends the run with a reason. */
static void hung(int signal_number)
{
    (void)signal_number;
    static const char msg[] = "  migrate_exec did not return within 20 s\n";
    write(g_stderr, msg, sizeof(msg) - 1);
    _exit(1);
}

/* migrate_exec gives `want_result` and `want_stdout`, reports only `want_report` and closes every
 * pipe. */
static int gives(int want_result, const char *want_stdout, const char *want_report)
{
    char stdout_text[8] = "stale";
    char report[STDERR_SIZE * 2];
    rewind(g_report);

    if (ftruncate(fileno(g_report), 0) != 0 || dup2(fileno(g_report), STDERR_FILENO) < 0)
        fail("stderr not captured");

    alarm(20);
    int result = migrate_exec("minimoni", "db", "SELECT 1", NULL, stdout_text, sizeof(stdout_text),
                              "read the schema");
    alarm(0);

    dup2(g_stderr, STDERR_FILENO);
    rewind(g_report);
    size_t len = fread(report, 1, sizeof(report) - 1, g_report);
    report[len] = '\0';

    return result == want_result && strcmp(stdout_text, want_stdout) == 0 &&
           strcmp(report, want_report) == 0 && all_closed();
}

/* The same for a failure of the system, whose errno is `error_number`. */
static int system_fails(int want_result, const char *what, int error_number)
{
    char want[256];
    snprintf(want, sizeof(want), "migrate: cannot %s 'minimoni'; the system reports '%s'\n", what,
             strerror(error_number));

    return gives(want_result, g_child_stdout, want);
}

/* --- Tests: a failure of the system --- */

static int fails_after(int pipes)
{
    fresh();
    g_pipes_left = pipes;

    return system_fails(-1, "run", EMFILE) ? 0 : 1;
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
    fresh();
    g_fcntl_fails = 1;

    return system_fails(-1, "run", EINVAL) ? 0 : 1;
}

static int test_reports_why_fork_failed(void)
{
    fresh();
    g_child_stderr = NULL;

    return system_fails(-1, "run", EAGAIN) ? 0 : 1;
}

/* The child is still waited for. */
static int test_reports_why_exec_failed(void)
{
    fresh();
    g_exec_errno = ENOENT;
    g_wait_status = EXITED(127);

    return system_fails(-2, "run", ENOENT) && g_waits == 1 ? 0 : 1;
}

static int test_reports_why_exec_failed_whatever_else_fails(void)
{
    fresh();
    g_exec_errno = ENOENT;
    g_poll_errno = ENOMEM;
    g_wait_status = -1;

    return system_fails(-2, "run", ENOENT) && g_waits == 1 ? 0 : 1;
}

/* A program still writing when its pipes close dies of SIGPIPE. */
static int test_reports_why_poll_failed(void)
{
    fresh();
    g_child_stderr = "oops\n";
    g_poll_errno = ENOMEM;
    g_wait_status = SIGPIPE;

    return system_fails(-4, "read the output of", ENOMEM) && g_waits == 1 ? 0 : 1;
}

/* The program exits 0, but its output may not be whole. */
static int test_reports_why_a_read_failed(void)
{
    int ok = 1;

    /* stdout_pipe, then stderr_pipe. */
    for (int failing_pipe = 0; failing_pipe <= 2; failing_pipe += 2) {
        fresh();
        g_child_stdout = "row\n";
        g_child_stderr = "oops";
        g_failing_pipe = failing_pipe;
        g_read_errno = EIO;

        ok = ok && system_fails(-4, "read the output of", EIO) && g_waits == 1;
    }

    return ok ? 0 : 1;
}

static int test_reports_why_waitpid_failed(void)
{
    fresh();
    g_child_stderr = "oops\n";
    g_wait_status = -1;

    return system_fails(-4, "wait for", ECHILD) ? 0 : 1;
}

/* --- Tests: what the program did --- */

/* The program writes `child_stderr` and ends with `wait_status`: migrate_exec gives `want_result`
 * and reports a line that ends with `want`. */
static int program_fails(const char *child_stderr, int wait_status, int want_result,
                         const char *want)
{
    char want_report[STDERR_SIZE * 2];
    snprintf(want_report, sizeof(want_report), "migrate: cannot read the schema; minimoni %s\n",
             want);
    fresh();
    g_child_stderr = child_stderr;
    g_wait_status = wait_status;

    return gives(want_result, "", want_report);
}

static int test_reports_nothing_when_the_program_exits_0(void)
{
    fresh();
    g_child_stdout = "row\n";
    g_child_stderr = "a warning\n";

    return gives(0, "row\n", "") ? 0 : 1;
}

static int test_cuts_a_long_stdout(void)
{
    fresh();
    g_child_stdout = "123456789";

    return gives(0, "1234567", "") ? 0 : 1;
}

static int test_reads_on_after_an_interrupted_poll(void)
{
    fresh();
    g_child_stdout = "row\n";
    g_poll_errno = EINTR;

    return gives(0, "row\n", "") ? 0 : 1;
}

static int test_reports_an_error_of_db_exec(void)
{
    int ok = program_fails("db exec: cannot open 'db': unable to open database file\n", EXITED(2),
                           2, "reports 'cannot open 'db': unable to open database file'") &&
             program_fails("db exec: error at statement 1: disk full\n", EXITED(1), 1,
                           "reports 'disk full'") &&
             program_fails("db exec: error at statement 12: disk full\n", EXITED(1), 1,
                           "reports 'error at statement 12: disk full'");

    return ok ? 0 : 1;
}

static int test_reports_a_whole_error_about_the_longest_path(void)
{
    static const char FORMAT[] = "%scannot open '%0*d': unable to open database file%s";
    char              child_stderr[STDERR_SIZE];
    char              want[STDERR_SIZE];
    snprintf(child_stderr, sizeof(child_stderr), FORMAT, "db exec: ", MAX_PATH_LEN, 0, "\n");
    snprintf(want, sizeof(want), FORMAT, "reports '", MAX_PATH_LEN, 0, "'");

    return program_fails(child_stderr, EXITED(2), 2, want) ? 0 : 1;
}

static int test_reports_an_error_of_another_program(void)
{
    return program_fails("oops", EXITED(127), 127, "reports 'oops'") ? 0 : 1;
}

static int test_reports_several_lines_in_one(void)
{
    return program_fails("one\ntwo\nthree\n", EXITED(1), 1, "reports 'one two three'") ? 0 : 1;
}

static int test_cuts_a_long_error(void)
{
    char child_stderr[STDERR_SIZE + 2];
    char want[STDERR_SIZE + 32];
    snprintf(child_stderr, sizeof(child_stderr), "%0*d\n", STDERR_SIZE, 0);
    snprintf(want, sizeof(want), "reports '%0*d'", STDERR_SIZE - 1, 0);

    return program_fails(child_stderr, EXITED(1), 1, want) ? 0 : 1;
}

static int test_reports_the_code_of_a_silent_exit(void)
{
    int ok = program_fails("", EXITED(5), 5, "exited with code 5 and no message") &&
             program_fails("\n\n", EXITED(5), 5, "exited with code 5 and no message");

    return ok ? 0 : 1;
}

static int test_reports_the_signal_that_killed_the_program(void)
{
    int ok = program_fails("", DUMPED(SIGSEGV), -3, "was killed by signal 11") &&
             program_fails("oops\n", SIGKILL, -3, "was killed by signal 9 after reporting 'oops'");

    return ok ? 0 : 1;
}

/* --- Runner --- */

static const struct test ALL_TESTS[] = {
    /* a failure of the system */
    T(reports_why_the_first_pipe_failed),
    T(reports_why_the_second_pipe_failed),
    T(reports_why_the_third_pipe_failed),
    T(closes_a_pipe_end_on_descriptor_0),
    T(reports_why_fcntl_failed),
    T(reports_why_fork_failed),
    T(reports_why_exec_failed),
    T(reports_why_exec_failed_whatever_else_fails),
    T(reports_why_poll_failed),
    T(reports_why_a_read_failed),
    T(reports_why_waitpid_failed),
    /* what the program did */
    T(reports_nothing_when_the_program_exits_0),
    T(cuts_a_long_stdout),
    T(reads_on_after_an_interrupted_poll),
    T(reports_an_error_of_db_exec),
    T(reports_a_whole_error_about_the_longest_path),
    T(reports_an_error_of_another_program),
    T(reports_several_lines_in_one),
    T(cuts_a_long_error),
    T(reports_the_code_of_a_silent_exit),
    T(reports_the_signal_that_killed_the_program),
};

int main(void)
{
    g_report = tmpfile();
    g_stderr = fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, 10);

    if (!g_report || g_stderr < 0)
        fail("stderr cannot be captured");

    signal(SIGALRM, hung);

    return run_tests(ALL_TESTS, sizeof(ALL_TESTS) / sizeof(ALL_TESTS[0]));
}
