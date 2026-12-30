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

#include "exec.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* Fits an error of `minimoni db exec` about the longest path. */
#define STDERR_SIZE 512

/* One captured stream: up to capacity - 1 bytes are kept, the rest is read and dropped. */
struct sink {
    char  *text;
    size_t capacity;
    size_t len;
};

/* Closes the ends pipe() opened; the others still hold -1. */
static void close_pipe(const int fds[2])
{
    for (int i = 0; i < 2; i++) {
        if (fds[i] >= 0)
            close(fds[i]);
    }
}

static ssize_t sink_read(int fd, struct sink *sink)
{
    char    scratch[256];
    int     keep = sink->len + 1 < sink->capacity;
    ssize_t got = keep ? read(fd, sink->text + sink->len, sink->capacity - 1 - sink->len)
                       : read(fd, scratch, sizeof(scratch));

    if (keep && got > 0)
        sink->len += (size_t)got;

    return got;
}

/* Both pipes at once, each until its end of stream: reading one to the end first deadlocks when
 * the child fills the other and blocks writing to it. Returns 0, or the errno of a failed poll or
 * read. */
static int drain_both(int stdout_fd, struct sink *stdout_sink, int stderr_fd,
                      struct sink *stderr_sink)
{
    struct pollfd pipes[2] = {{stdout_fd, POLLIN, 0}, {stderr_fd, POLLIN, 0}};
    struct sink  *sinks[2] = {stdout_sink, stderr_sink};
    int           failed_errno = 0;

    /* poll skips an fd set to -1, which is how a finished stream leaves the loop. */
    while (failed_errno == 0 && (pipes[0].fd >= 0 || pipes[1].fd >= 0)) {
        if (poll(pipes, 2, -1) < 0) {
            if (errno != EINTR)
                failed_errno = errno;

            continue;
        }

        for (int i = 0; i < 2; i++) {
            if (!pipes[i].revents)
                continue;

            ssize_t got = sink_read(pipes[i].fd, sinks[i]);

            if (got < 0)
                failed_errno = errno;

            if (got <= 0)
                pipes[i].fd = -1;
        }
    }

    for (int i = 0; i < 2; i++) {
        if (sinks[i]->capacity > 0)
            sinks[i]->text[sinks[i]->len] = '\0';
    }

    return failed_errno;
}

static const char *skip_prefix(const char *text, const char *prefix)
{
    size_t len = strlen(prefix);

    return strncmp(text, prefix, len) == 0 ? text + len : text;
}

/* Reports in one line why the child could not do `action`. `text` is what it wrote to stderr; the
 * number of the statement that failed is kept only past the first. */
static void report_child(const char *action, int status, char *text)
{
    size_t len = strlen(text);

    while (len > 0 && text[len - 1] == '\n')
        text[--len] = '\0';

    for (char *newline = strchr(text, '\n'); newline; newline = strchr(newline, '\n'))
        *newline = ' ';

    const char *error = skip_prefix(skip_prefix(text, "db exec: "), "error at statement 1: ");

    if (WIFEXITED(status) && error[0] != '\0')
        fprintf(stderr, "migrate: cannot %s; minimoni reports '%s'\n", action, error);
    else if (WIFEXITED(status))
        fprintf(stderr, "migrate: cannot %s; minimoni exited with code %d and no message\n", action,
                WEXITSTATUS(status));
    else if (error[0] != '\0')
        fprintf(stderr,
                "migrate: cannot %s; minimoni was killed by signal %d after reporting '%s'\n",
                action, WTERMSIG(status), error);
    else
        fprintf(stderr, "migrate: cannot %s; minimoni was killed by signal %d\n", action,
                WTERMSIG(status));
}

int migrate_exec(const char *minimoni_exec, const char *db_path, const char *sql, const char *value,
                 char *stdout_text, size_t stdout_size, const char *action)
{
    if (stdout_size > 0)
        stdout_text[0] = '\0';

    /* A successful exec closes exec_pipe's write end; a failed one writes its errno there. */
    int stdout_pipe[2] = {-1, -1};
    int stderr_pipe[2] = {-1, -1};
    int exec_pipe[2] = {-1, -1};

    pid_t pid = -1;

    if (pipe(stdout_pipe) == 0 && pipe(stderr_pipe) == 0 && pipe(exec_pipe) == 0 &&
        fcntl(exec_pipe[1], F_SETFD, FD_CLOEXEC) == 0)
        pid = fork();

    if (pid < 0) {
        int run_errno = errno;
        close_pipe(stdout_pipe);
        close_pipe(stderr_pipe);
        close_pipe(exec_pipe);
        fprintf(stderr, "migrate: cannot run '%s'; the system reports '%s'\n", minimoni_exec,
                strerror(run_errno));

        return -1;
    }

    if (pid == 0) {
        /* Stdout first: when migrate starts with 2 closed, stdout_pipe's write end can be 2, while
         * stderr_pipe, opened later, never gets 1. */
        dup2(stdout_pipe[1], STDOUT_FILENO);
        dup2(stderr_pipe[1], STDERR_FILENO);

        /* An end numbered 1 or 2 is by now the child's stdout or stderr. */
        int ends[] = {stdout_pipe[0], stdout_pipe[1], stderr_pipe[0], stderr_pipe[1], exec_pipe[0]};

        for (size_t i = 0; i < sizeof(ends) / sizeof(ends[0]); i++) {
            if (ends[i] != STDOUT_FILENO && ends[i] != STDERR_FILENO)
                close(ends[i]);
        }

        /* A NULL `value` ends the arguments. */
        char *argv[] = {
            (char *)minimoni_exec, (char *)"db",  (char *)"exec", (char *)db_path,
            (char *)sql,           (char *)value, NULL,
        };

        execvp(minimoni_exec, argv);

        int     exec_errno = errno;
        ssize_t written = write(exec_pipe[1], &exec_errno, sizeof(exec_errno));
        (void)written;

        _exit(127);
    }

    close(stdout_pipe[1]);
    close(stderr_pipe[1]);
    close(exec_pipe[1]);

    struct sink stdout_sink = {.text = stdout_text, .capacity = stdout_size};
    char        stderr_text[STDERR_SIZE] = "";
    struct sink stderr_sink = {.text = stderr_text, .capacity = sizeof(stderr_text)};

    int read_errno = drain_both(stdout_pipe[0], &stdout_sink, stderr_pipe[0], &stderr_sink);

    int     exec_errno = 0;
    ssize_t errno_len = read(exec_pipe[0], &exec_errno, sizeof(exec_errno));

    close(stdout_pipe[0]);
    close(stderr_pipe[0]);
    close(exec_pipe[0]);

    int   status = 0;
    pid_t waited_pid = waitpid(pid, &status, 0);
    int   wait_errno = errno;

    if (errno_len == (ssize_t)sizeof(exec_errno)) {
        fprintf(stderr, "migrate: cannot run '%s'; the system reports '%s'\n", minimoni_exec,
                strerror(exec_errno));
        return -2;
    }

    /* Checked before the signal: closing a pipe not read to its end can kill the child. */
    if (read_errno != 0) {
        fprintf(stderr, "migrate: cannot read the output of '%s'; the system reports '%s'\n",
                minimoni_exec, strerror(read_errno));
        return -4;
    }

    if (waited_pid < 0) {
        fprintf(stderr, "migrate: cannot wait for '%s'; the system reports '%s'\n", minimoni_exec,
                strerror(wait_errno));
        return -4;
    }

    int result = WIFEXITED(status) ? WEXITSTATUS(status) : -3;

    if (result != 0)
        report_child(action, status, stderr_text);

    return result;
}
