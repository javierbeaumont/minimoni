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
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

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

/* Fits the longest reason report() writes, with the longest path. */
#define REASON_SIZE (MAX_PATH_LEN + 128)

/* Writes the reason, a whole line, after the `len` bytes `text` holds, cutting their end to make
 * room. */
[[gnu::format(printf, 3, 4)]] static void report(char text[STDERR_SIZE], size_t len,
                                                 const char *fmt, ...)
{
    if (len > STDERR_SIZE - REASON_SIZE - 1)
        len = STDERR_SIZE - REASON_SIZE - 1;

    if (len > 0 && text[len - 1] != '\n')
        text[len++] = '\n';

    va_list args;
    va_start(args, fmt);
    vsnprintf(text + len, STDERR_SIZE - len, fmt, args);
    va_end(args);
}

int migrate_exec(const char *minimoni_exec, const char *db_path, const char *sql, const char *value,
                 char *stdout_text, size_t stdout_size, char stderr_text[STDERR_SIZE])
{
    if (stdout_size > 0)
        stdout_text[0] = '\0';

    stderr_text[0] = '\0';

    /* A successful exec closes exec_pipe's write end; a failed one writes its errno there. */
    int stdout_pipe[2] = {-1, -1};
    int stderr_pipe[2] = {-1, -1};
    int exec_pipe[2] = {-1, -1};

    if (pipe(stdout_pipe) != 0 || pipe(stderr_pipe) != 0 || pipe(exec_pipe) != 0 ||
        fcntl(exec_pipe[1], F_SETFD, FD_CLOEXEC) != 0) {
        report(stderr_text, 0, "migrate: '%s' not run: %s\n", minimoni_exec, strerror(errno));
        close_pipe(stdout_pipe);
        close_pipe(stderr_pipe);
        close_pipe(exec_pipe);

        return -1;
    }

    pid_t pid = fork();

    if (pid < 0) {
        report(stderr_text, 0, "migrate: '%s' not run: %s\n", minimoni_exec, strerror(errno));
        close_pipe(stdout_pipe);
        close_pipe(stderr_pipe);
        close_pipe(exec_pipe);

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

        char *argv[7];
        int   argc = 0;
        argv[argc++] = (char *)minimoni_exec;
        argv[argc++] = (char *)"db";
        argv[argc++] = (char *)"exec";
        argv[argc++] = (char *)db_path;
        argv[argc++] = (char *)sql;
        if (value)
            argv[argc++] = (char *)value;
        argv[argc] = NULL;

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
    struct sink stderr_sink = {.text = stderr_text, .capacity = STDERR_SIZE};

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
        report(stderr_text, stderr_sink.len, "migrate: '%s' not run: %s\n", minimoni_exec,
               strerror(exec_errno));
        return -2;
    }

    /* Checked before the signal: closing a pipe not read to its end can kill the child. */
    if (read_errno != 0) {
        report(stderr_text, stderr_sink.len, "migrate: the output of '%s' could not be read: %s\n",
               minimoni_exec, strerror(read_errno));
        return -4;
    }

    if (waited_pid < 0) {
        report(stderr_text, stderr_sink.len, "migrate: '%s' could not be waited for: %s\n",
               minimoni_exec, strerror(wait_errno));
        return -4;
    }

    if (!WIFEXITED(status)) {
        report(stderr_text, stderr_sink.len, "migrate: '%s' killed by signal %d\n", minimoni_exec,
               WTERMSIG(status));
        return -3;
    }

    return WEXITSTATUS(status);
}
